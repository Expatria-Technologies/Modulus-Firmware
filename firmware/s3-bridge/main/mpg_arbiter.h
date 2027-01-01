/*
 * MPG arbiter — lets two pendants share grblHAL's single MPG stream.
 *
 * grblHAL cannot tell the pendants apart, so the bridge decides which one owns
 * the stream. Rules:
 *   - 0x8B (MPG toggle) claims or releases ownership. A claim is refused while
 *     the other pendant is the owner.
 *   - Ownership follows |MPG: in grblHAL's status reports, a claim is never
 *     assumed to have worked.
 *   - Everything from grblHAL goes to both. The one difference: a pendant that
 *     is not the owner gets |MPG:0 where grblHAL sent |MPG:1.
 *   - All other realtime bytes pass from either pendant at any time.
 *   - A jog cancel from the pendant in control also drops its queued lines, a
 *     reset (Halt) from either pendant those of both.
 *   - Lines pass whole. While MPG mode is on only the owner's lines pass, the
 *     other pendant gets error:78 (access denied).
 *   - During a tool change grblHAL refuses MPG mode, so there the bridge gives
 *     control of jogging by itself: 0x8B is not forwarded and the holder gets
 *     |MPG:1 where grblHAL sent |MPG:0. grblHAL is not in MPG mode, so lines
 *     still pass from either pendant. A pendant only jogs while it has |MPG:1.
 *     Control ends when the tool change does.
 *   - When the owner disconnects MPG mode is switched off once the machine is
 *     at rest.
 *
 * No ESP-IDF dependencies: test/host has tests that run on a PC. Not thread
 * safe, see pendant_link.cpp for the locking.
 */
#pragma once

#include <stdint.h>
#include <stddef.h>

enum class Pendant : uint8_t { None, Tab5, Jog3k };

/* Output to grblHAL. */
class MpgHost {
public:
    virtual ~MpgHost() = default;
    /* Overtakes queued lines. */
    virtual void realtime(uint8_t c) = 0;
    /* A complete line including its newline. False if there is no room for it. */
    virtual bool line(const uint8_t *data, size_t len) = 0;
    /* 0x8B in order after the queued lines, so that a line grblHAL has read in
     * part is completed before its input is switched over. */
    virtual void mpgToggle() = 0;
    /* Drop lines that grblHAL has not read. With keep_started a line it has
     * read in part is kept. */
    virtual void discardLines(bool keep_started) = 0;
    /* Drop all of them, and end a line it has read in part so that it is
     * refused. For use when grblHAL would keep the start of it. */
    virtual void spoilLines() = 0;
};

class MpgArbiter {
public:
    static constexpr size_t   kMaxLine          = 257;   /* grblHAL's 256 + newline */
    static constexpr uint32_t kQueryAfterMs     = 400;   /* no |MPG: after a toggle: ask */
    static constexpr uint32_t kClaimTimeoutMs   = 1000;
    static constexpr uint32_t kReleaseTimeoutMs = 3000;
    static constexpr uint32_t kLateGrantMs      = 3000;  /* a grant is still the claimer's */
    static constexpr uint32_t kRestMs           = 1000;  /* at rest this long: a macro has short pauses */
    static constexpr uint32_t kPollMs           = 500;   /* status poll while waiting for that */

    explicit MpgArbiter(MpgHost &host) : host_(host) {}

    /* Bytes from a pendant, in any chunks. */
    void fromPendant(Pendant p, const uint8_t *data, size_t len, uint32_t now_ms);

    /* Bytes from grblHAL. Writes the copies for the pendants, each len bytes. */
    void fromHost(const uint8_t *data, size_t len, uint8_t *tab5, uint8_t *jog3k, uint32_t now_ms);

    void disconnected(Pendant p, uint32_t now_ms);

    /* Call at least every 100 ms. */
    void poll(uint32_t now_ms);

    /* True if p has to be sent an error:78 now. Only true between two lines
     * from grblHAL. Call until it returns false. */
    bool takeDenied(Pendant p);

    Pendant owner() const { return tool_owner_ != Pendant::None ? tool_owner_ : owner_; }
    bool mpgOn() const { return mpg_ == Mpg::On; }

private:
    enum class Mpg : uint8_t { Unknown, Off, On };
    enum class Toggle : uint8_t { None, Claim, Release };

    struct Input {
        uint8_t line[kMaxLine];
        size_t  len = 0;
        bool    too_long = false;
        uint8_t denied = 0;
    };

    Input &input(Pendant p) { return in_[p == Pendant::Jog3k ? 1 : 0]; }
    void onToggle(Pendant p, uint32_t now_ms);
    void onLine(Pendant p, Input &in);
    void onJogCancel(Pendant p);
    void onReset();
    void sendToggle(Toggle kind, uint32_t now_ms);
    void onMpgReport(bool on, uint32_t now_ms);
    void onState(uint32_t now_ms);
    void onToolToggle(Pendant p);
    void stopToolJog();
    void endToolChange();
    void askAll();

    MpgHost &host_;
    Input    in_[2];

    Mpg      mpg_ = Mpg::Unknown;
    Pendant  owner_ = Pendant::None;

    Toggle   toggle_ = Toggle::None;    /* sent, result not known yet */
    bool     toggle_asked_ = false;
    bool     on_confirmed_ = false;     /* |MPG:1 seen since the last toggle was settled */
    uint32_t toggle_ms_ = 0;
    Pendant  claimer_ = Pendant::None;

    bool     tool_change_ = false;      /* in Tool, or a state entered from it */
    Pendant  tool_owner_ = Pendant::None;   /* control given by the bridge */
    bool     tool_shown_ = false;       /* and reported to that pendant */

    bool     abandoned_ = false;        /* owner lost, MPG mode still on */
    bool     resting_ = false;
    uint32_t rest_ms_ = 0;
    uint32_t poll_ms_ = 0;

    /* Scanner for grblHAL's output. */
    bool     line_start_ = true;
    bool     report_ = false;           /* inside <...> */
    bool     state_done_ = false;
    char     state_[8] = {};
    size_t   state_len_ = 0;
    char     last_state_[8] = {};
    size_t   tag_ = 0;                  /* matched characters of "|MPG:" */
    size_t   banner_ = 0;               /* matched characters of "Grbl" */
    bool     need_query_ = true;        /* state unknown: ask once grblHAL talks */
};
