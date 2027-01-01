/* MPG arbiter — see mpg_arbiter.h. */
#include "mpg_arbiter.h"

#include <string.h>

static constexpr uint8_t kStatus     = '?';
static constexpr uint8_t kStatusAll  = 0x87;
static constexpr uint8_t kJogCancel  = 0x85;
static constexpr uint8_t kMpgToggle  = 0x8B;
static constexpr uint8_t kReset      = 0x18;

static bool is_realtime(uint8_t c)
{
    return c == '?' || c == '!' || c == '~' || c == 0x18 || c >= 0x80;
}

void MpgArbiter::askAll()
{
    host_.realtime(kStatusAll);
}

void MpgArbiter::sendToggle(Toggle kind, uint32_t now_ms)
{
    toggle_ = kind;
    toggle_asked_ = false;
    toggle_ms_ = now_ms;
    host_.mpgToggle();
}

/* Stop the jog of the pendant that loses control in a tool change. A line that
 * grblHAL has read in part is completed, it keeps the start of it. */
void MpgArbiter::stopToolJog()
{
    host_.discardLines(true);
    if (strcmp(last_state_, "Jog") == 0) host_.realtime(kJogCancel);
}

void MpgArbiter::onToolToggle(Pendant p)
{
    if (tool_owner_ == Pendant::None) {
        tool_owner_ = p;
        tool_shown_ = false;
    } else if (tool_owner_ == p && tool_shown_) {
        tool_owner_ = Pendant::None;
        stopToolJog();
    }
    askAll();                                   /* shows both pendants the result */
}

void MpgArbiter::endToolChange()
{
    tool_change_ = false;
    if (tool_owner_ == Pendant::None) return;
    tool_owner_ = Pendant::None;
    host_.discardLines(true);
    askAll();
}

void MpgArbiter::onToggle(Pendant p, uint32_t now_ms)
{
    if (toggle_ != Toggle::None) return;        /* a second one would undo the first */

    if (tool_change_ && mpg_ == Mpg::Off) {
        onToolToggle(p);
        return;
    }

    switch (mpg_) {
    case Mpg::Unknown:
        askAll();                               /* 0x8B could switch it either way */
        break;

    case Mpg::Off:
        claimer_ = p;
        sendToggle(Toggle::Claim, now_ms);
        break;

    case Mpg::On:
        if (owner_ == p && !on_confirmed_) {
            askAll();                           /* the last release got no answer */
        } else if (owner_ == p) {
            host_.discardLines(true);
            sendToggle(Toggle::Release, now_ms);
        } else {
            if (owner_ == Pendant::None) {      /* on without an owner: hand it over */
                owner_ = p;
                abandoned_ = false;
            }
            askAll();                           /* shows both pendants the result */
        }
        break;
    }
}

/* The cancel overtakes queued lines, which would then still run after it. */
void MpgArbiter::onJogCancel(Pendant p)
{
    if (tool_owner_ == p)
        host_.discardLines(true);       /* outside MPG mode grblHAL keeps the start of a line */
    else if (owner_ == p && toggle_ == Toggle::None)    /* a toggle is queued with the lines */
        host_.discardLines(false);
    host_.realtime(kJogCancel);
}

/* Nothing sent before a Halt may run after it. */
void MpgArbiter::onReset()
{
    for (Input &in : in_) {
        if (in.len) in.too_long = true;     /* refused when the rest of it arrives */
    }
    if (mpg_ == Mpg::On)
        host_.discardLines(false);          /* the reset clears grblHAL's input */
    else
        host_.spoilLines();                 /* and here it does not */
    host_.realtime(kReset);
}

void MpgArbiter::onLine(Pendant p, Input &in)
{
    const bool releasing = toggle_ == Toggle::Release;
    const bool allowed = !in.too_long && (mpg_ != Mpg::On || (p == owner_ && !releasing));
    if ((!allowed || !host_.line(in.line, in.len)) && in.denied < UINT8_MAX) in.denied++;
}

void MpgArbiter::fromPendant(Pendant p, const uint8_t *data, size_t len, uint32_t now_ms)
{
    if (p == Pendant::None) return;
    Input &in = input(p);

    for (size_t i = 0; i < len; i++) {
        const uint8_t c = data[i];
        if (c == kMpgToggle) {
            onToggle(p, now_ms);
        } else if (c == kJogCancel) {
            onJogCancel(p);
        } else if (c == kReset) {
            onReset();
        } else if (is_realtime(c)) {
            host_.realtime(c);
        } else if (c == '\n' || c == '\r') {
            if (in.len || in.too_long) {        /* also skips the LF of CRLF */
                in.line[in.len++] = '\n';
                onLine(p, in);
            }
            in.len = 0;
            in.too_long = false;
        } else if (in.len < kMaxLine - 1) {
            in.line[in.len++] = c;
        } else {
            in.too_long = true;
        }
    }
}

void MpgArbiter::onMpgReport(bool on, uint32_t now_ms)
{
    need_query_ = false;

    if (on) {
        on_confirmed_ = true;
        if (mpg_ != Mpg::On) {
            mpg_ = Mpg::On;
            tool_owner_ = Pendant::None;
            /* Switched on by something else, or after a restart: no owner. */
            if (claimer_ != Pendant::None && now_ms - toggle_ms_ < kLateGrantMs) owner_ = claimer_;
        }
        if (toggle_ == Toggle::Claim) toggle_ = Toggle::None;
        /* While releasing this can be a report from before the switch. */
    } else {
        mpg_ = Mpg::Off;
        owner_ = Pendant::None;
        abandoned_ = false;
        if (toggle_ == Toggle::Release) toggle_ = Toggle::None;
        /* While claiming, likewise: poll() times the claim out. */
    }
    if (toggle_ == Toggle::None && on) claimer_ = Pendant::None;
}

void MpgArbiter::onState(uint32_t now_ms)
{
    const bool rest = strcmp(state_, "Idle") == 0 || strcmp(state_, "Alarm") == 0 ||
                      strcmp(state_, "Sleep") == 0;
    if (rest && !resting_) rest_ms_ = now_ms;
    /* Started by the last line of an owner that is gone. */
    if (abandoned_ && mpg_ == Mpg::On && strcmp(state_, "Jog") == 0 && strcmp(last_state_, "Jog") != 0)
        host_.realtime(kJogCancel);
    memcpy(last_state_, state_, sizeof(last_state_));
    resting_ = rest;

    /* grblHAL also reports Tool while it moves by itself to complete the change. */
    if (strcmp(state_, "Tool") == 0)
        tool_change_ = true;
    else if (tool_change_ && strcmp(state_, "Jog") != 0 && strcmp(state_, "Hold") != 0 &&
             strcmp(state_, "Door") != 0)
        endToolChange();
}

void MpgArbiter::fromHost(const uint8_t *data, size_t len, uint8_t *tab5, uint8_t *jog3k, uint32_t now_ms)
{
    static const char tag[] = "|MPG:";
    static const char banner[] = "Grbl";

    if (len && need_query_) {
        need_query_ = false;
        askAll();
    }

    for (size_t i = 0; i < len; i++) {
        const uint8_t c = data[i];
        tab5[i] = jog3k[i] = c;

        if (c == '\n' || c == '\r') {
            line_start_ = true;
            report_ = false;
            continue;
        }

        if (line_start_) {
            line_start_ = false;
            report_ = c == '<';
            state_done_ = false;
            state_len_ = tag_ = banner_ = 0;
            if (report_) continue;
        }

        if (!report_) {
            /* "GrblHAL 1.1f ...": it has restarted, and need not report |MPG:0. */
            if (banner_ < sizeof(banner) - 1 && c == static_cast<uint8_t>(banner[banner_])) {
                if (++banner_ == sizeof(banner) - 1) {
                    endToolChange();
                    askAll();
                }
            } else {
                banner_ = sizeof(banner);
            }
            continue;
        }

        if (tag_ == sizeof(tag) - 1) {
            const bool on = c == '1';
            onMpgReport(on, now_ms);
            if (on) {
                if (owner_ != Pendant::Tab5) tab5[i] = '0';
                if (owner_ != Pendant::Jog3k) jog3k[i] = '0';
            } else if (tool_owner_ != Pendant::None) {
                (tool_owner_ == Pendant::Tab5 ? tab5 : jog3k)[i] = '1';
                tool_shown_ = true;
            }
            tag_ = 0;
        } else if (c == static_cast<uint8_t>(tag[tag_])) {
            tag_++;
        } else {
            tag_ = c == '|' ? 1 : 0;
        }

        if (!state_done_) {
            if (c == '|' || c == ':' || c == ',' || c == '>') {
                state_[state_len_] = '\0';
                state_done_ = true;
                onState(now_ms);
            } else if (state_len_ < sizeof(state_) - 1) {
                state_[state_len_++] = static_cast<char>(c);
            }
        }
    }
}

void MpgArbiter::disconnected(Pendant p, uint32_t now_ms)
{
    if (p == Pendant::None) return;

    input(p).len = 0;
    input(p).too_long = false;
    input(p).denied = 0;
    if (tool_owner_ == p) {
        tool_owner_ = Pendant::None;
        stopToolJog();
    }
    if (claimer_ == p) claimer_ = Pendant::None;    /* a late grant has no owner, see poll() */
    if (owner_ != p) {
        if (toggle_ == Toggle::Claim && claimer_ == Pendant::None) abandoned_ = true;
        return;
    }

    owner_ = Pendant::None;
    abandoned_ = true;
    resting_ = false;                               /* only believe reports from now on */
    poll_ms_ = now_ms - kPollMs;
    if (strcmp(last_state_, "Jog") == 0) {
        /* grblHAL drops the start of a line it has read in part, so drop the rest. */
        host_.discardLines(false);
        host_.realtime(kJogCancel);
    } else {
        host_.discardLines(true);
    }
}

void MpgArbiter::poll(uint32_t now_ms)
{
    if (toggle_ != Toggle::None) {
        const uint32_t waited = now_ms - toggle_ms_;
        if (waited >= kQueryAfterMs && !toggle_asked_) {
            toggle_asked_ = true;
            on_confirmed_ = false;              /* a report from before the switch */
            askAll();
        } else if (waited >= (toggle_ == Toggle::Claim ? kClaimTimeoutMs : kReleaseTimeoutMs)) {
            toggle_ = Toggle::None;
        }
    }

    if (!abandoned_) return;
    if (mpg_ != Mpg::On) {
        if (toggle_ == Toggle::None) abandoned_ = false;
        return;
    }
    if (toggle_ != Toggle::None) return;

    if (now_ms - poll_ms_ >= kPollMs) {
        poll_ms_ = now_ms;
        host_.realtime(on_confirmed_ ? kStatus : kStatusAll);
    }
    if (on_confirmed_ && resting_ && now_ms - rest_ms_ >= kRestMs) {
        resting_ = false;                           /* wait again if this one fails */
        sendToggle(Toggle::Release, now_ms);
    }
}

bool MpgArbiter::takeDenied(Pendant p)
{
    if (p == Pendant::None || !line_start_) return false;
    Input &in = input(p);
    if (!in.denied) return false;
    in.denied--;
    return true;
}
