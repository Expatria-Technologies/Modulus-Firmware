#include "mpg_arbiter.h"

#include <cstdio>
#include <string>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { printf("%s:%d: %s\n", __func__, __LINE__, #c); failures++; } } while (0)

static const char TOGGLE[] = "\x8B";
static const Pendant TAB = Pendant::Tab5, JOG = Pendant::Jog3k;

/* Records what grblHAL gets: T = toggle, A = 0x87, C = jog cancel, D/d = discard
 * all / keep the started line, S = spoil it, other bytes and lines as they are. */
struct Bridge : MpgHost {
    std::string sent, tab5, jog3k;
    bool full = false;
    uint32_t now = 100000;
    MpgArbiter arb{*this};

    void realtime(uint8_t c) override { sent += c == 0x87 ? 'A' : c == 0x85 ? 'C' : (char)c; }
    bool line(const uint8_t *d, size_t n) override {
        if (!full) sent.append((const char *)d, n);
        return !full;
    }
    void mpgToggle() override { sent += 'T'; }
    void discardLines(bool keep) override { sent += keep ? 'd' : 'D'; }
    void spoilLines() override { sent += 'S'; }

    void from(Pendant p, const std::string &s) { arb.fromPendant(p, (const uint8_t *)s.data(), s.size(), now); }
    void host(const std::string &s) {
        std::string a(s.size(), 0), b(s.size(), 0);
        arb.fromHost((const uint8_t *)s.data(), s.size(), (uint8_t *)&a[0], (uint8_t *)&b[0], now);
        tab5 += a;
        jog3k += b;
    }
    void run(uint32_t ms) { for (; ms >= 10; ms -= 10) { now += 10; arb.poll(now); } }
    std::string take() { std::string s = sent; sent.clear(); return s; }
    void off() { host("<Idle|MPG:0>\r\n"); take(); tab5.clear(); jog3k.clear(); }
    void own(Pendant p) { off(); from(p, TOGGLE); host("<Idle|MPG:1>\r\n"); take(); tab5.clear(); jog3k.clear(); }
};

static void claim_and_masking()
{
    for (const Pendant p : {TAB, JOG}) {
        Bridge b;
        b.off();
        b.from(p, TOGGLE);
        CHECK(b.take() == "T");
        CHECK(b.arb.owner() == Pendant::None);
        b.host("<Idle|MPos:0,0,0|M");       /* the field split over two batches */
        b.host("PG:1|H:1>\r\n");
        CHECK(b.arb.owner() == p);
        CHECK((p == TAB ? b.tab5 : b.jog3k) == "<Idle|MPos:0,0,0|MPG:1|H:1>\r\n");
        CHECK((p == TAB ? b.jog3k : b.tab5) == "<Idle|MPos:0,0,0|MPG:0|H:1>\r\n");
        b.host("[MSG:|MPG:1]\r\n");          /* not a report */
        CHECK(b.tab5.substr(b.tab5.size() - 14) == "[MSG:|MPG:1]\r\n");
    }
}

static void second_claim()
{
    Bridge b;
    b.off();
    b.from(TAB, TOGGLE);
    b.from(JOG, TOGGLE);                    /* pending: must not undo the first */
    CHECK(b.take() == "T");
    b.host("<Idle|MPG:0>\r\n<Idle|MPG:1>\r\n"); /* first one is from before the switch */
    CHECK(b.arb.owner() == TAB);
    b.from(JOG, TOGGLE);                    /* refused */
    CHECK(b.take() == "A");
    b.jog3k.clear();
    b.host("<Idle|MPG:1>\r\n");
    CHECK(b.jog3k == "<Idle|MPG:0>\r\n");
    CHECK(b.arb.owner() == TAB);
}

static void release()
{
    Bridge b;
    b.own(TAB);
    b.from(TAB, TOGGLE);
    CHECK(b.take() == "dT");
    b.from(TAB, TOGGLE);
    CHECK(b.take() == "");
    b.host("<Idle|MPG:0>\r\n");
    CHECK(b.arb.owner() == Pendant::None);
    b.from(JOG, TOGGLE);
    CHECK(b.take() == "T");
}

static void refused_by_grblhal()
{
    Bridge b;
    b.off();
    b.from(JOG, TOGGLE);
    b.host("<Run|MPG:0>\r\n");
    b.run(1100);
    CHECK(b.take() == "TA");
    CHECK(b.arb.owner() == Pendant::None);
    b.from(TAB, TOGGLE);
    CHECK(b.take() == "T");
}

static void late_grant()
{
    Bridge b;
    b.off();
    b.from(JOG, TOGGLE);
    b.run(1500);
    b.host("<Idle|MPG:1>\r\n");
    CHECK(b.arb.owner() == JOG);
}

static void lines()
{
    Bridge b;
    b.off();
    b.from(TAB, "$J=G91");                  /* chunks of two lines, realtime in between */
    b.from(JOG, "$J=Y");
    b.from(JOG, "!");
    b.from(TAB, "X1F100\r\n");
    b.from(JOG, "2F9\n");
    CHECK(b.take() == "!$J=G91X1F100\n$J=Y2F9\n");

    b.own(JOG);
    b.from(TAB, "$J=X1\n?");
    CHECK(b.take() == "?");
    CHECK(!b.arb.takeDenied(JOG));
    b.host("<Id");
    CHECK(!b.arb.takeDenied(TAB));          /* not inside a line */
    b.host("le>\r\n");
    CHECK(b.arb.takeDenied(TAB));
    CHECK(!b.arb.takeDenied(TAB));
    b.from(JOG, "$J=X1\n");
    CHECK(b.take() == "$J=X1\n");

    b.full = true;
    b.from(JOG, "$J=X1\n");
    CHECK(b.arb.takeDenied(JOG));
    b.full = false;
    b.from(JOG, std::string(300, 'x') + "\nG4\n");
    CHECK(b.arb.takeDenied(JOG));
    CHECK(b.take() == "G4\n");
    b.from(JOG, std::string(256, 'x') + "\n");
    CHECK(b.take().size() == 257);
}

static void realtime_from_both()
{
    Bridge b;
    b.own(TAB);
    for (const Pendant p : {TAB, JOG}) {
        b.from(p, "!~\x18\x85\x90?");
        CHECK(b.take() == (p == TAB ? "!~D\x18" "DC\x90?" : "!~D\x18" "C\x90?"));
    }
}

static void owner_lost_idle()
{
    Bridge b;
    b.own(JOG);
    b.arb.disconnected(JOG, b.now);
    CHECK(b.take() == "d");
    b.run(2000);
    CHECK(b.take().find('T') == std::string::npos); /* nothing known about the state yet */
    for (int i = 0; i < 12; i++) { b.host("<Idle>\r\n"); b.run(100); }
    const std::string s = b.take();
    CHECK(s.find('T') != std::string::npos);
    CHECK(s.find('?') != std::string::npos);
    b.host("<Idle|MPG:0>\r\n");
    b.run(3000);
    CHECK(b.take() == "");
    CHECK(!b.arb.mpgOn());
}

static void owner_lost_running()
{
    Bridge b;
    b.own(TAB);
    b.host("<Run>\r\n");
    b.arb.disconnected(TAB, b.now);
    b.take();
    for (int i = 0; i < 100; i++) {         /* a macro, idle for 500 ms at times */
        b.host(i % 10 < 5 ? "<Idle>\r\n" : "<Run>\r\n");
        b.run(100);
    }
    CHECK(b.take().find('T') == std::string::npos);
    b.from(JOG, TOGGLE);                    /* the other one can take over */
    CHECK(b.take() == "A");
    b.host("<Run|MPG:1>\r\n");
    CHECK(b.arb.owner() == JOG);
    for (int i = 0; i < 30; i++) { b.host("<Idle>\r\n"); b.run(100); }
    CHECK(b.take() == "");
}

static void owner_lost_jogging()
{
    Bridge b;
    b.own(JOG);
    b.host("<Jog|MPos:0,0,0>\r\n");
    b.arb.disconnected(JOG, b.now);
    CHECK(b.take() == "DC");
}

/* The last line can reach grblHAL just before its owner is gone. */
static void owner_lost_before_jog()
{
    Bridge b;
    b.own(JOG);
    b.arb.disconnected(JOG, b.now);
    CHECK(b.take() == "d");
    b.host("<Jog|MPos:0,0,0>\r\n<Jog|MPos:1,0,0>\r\n");
    CHECK(b.take() == "C");
}

/* A cancel overtakes queued lines, so they have to go. */
static void jog_cancel()
{
    Bridge b;
    b.own(JOG);
    b.from(JOG, "$J=X1\n\x85");
    CHECK(b.take() == "$J=X1\nDC");
    b.from(TAB, "\x85");                     /* the lines are not its own */
    CHECK(b.take() == "C");
    b.from(JOG, TOGGLE);
    b.from(JOG, "\x85");                     /* must not drop the queued toggle */
    CHECK(b.take() == "dTC");

    Bridge t;
    t.off();
    t.host("<Tool>\r\n");
    t.from(JOG, TOGGLE);
    t.take();
    t.from(JOG, "$J=X1\n\x85");
    CHECK(t.take() == "$J=X1\ndC");
}

/* Halt drops the lines of both pendants, whoever sends it. */
static void halt()
{
    for (const Pendant p : {TAB, JOG}) {
        Bridge b;
        b.own(TAB);
        b.from(TAB, "$J=X1\nG0X");
        b.from(p, "\x18");
        CHECK(b.take() == "$J=X1\nD\x18");
        b.from(TAB, "5\n$X\n");             /* the rest of a line from before it */
        CHECK(b.take() == "$X\n" && b.arb.takeDenied(TAB));

        Bridge t;
        t.off();
        t.host("<Tool>\r\n");
        t.from(p, "$J=X1\n\x18");
        CHECK(t.take() == "$J=X1\nS\x18");
    }
}

static void release_retried()
{
    Bridge b;
    b.own(JOG);
    b.arb.disconnected(JOG, b.now);
    int toggles = 0;
    for (int i = 0; i < 100; i++) { b.host("<Idle|MPG:1>\r\n"); b.run(100); }
    for (const char c : b.take()) toggles += c == 'T';
    CHECK(toggles == 3 || toggles == 4);    /* after 1 s at rest, then every 3 s */

    /* No answer at all: a second toggle could switch it on again. */
    Bridge c;
    c.own(JOG);
    c.arb.disconnected(JOG, c.now);
    for (int i = 0; i < 100; i++) { c.host("<Idle>\r\n"); c.run(100); }
    toggles = 0;
    for (const char ch : c.take()) toggles += ch == 'T';
    CHECK(toggles == 1);
}

static void other_lost()
{
    Bridge b;
    b.own(JOG);
    b.arb.disconnected(TAB, b.now);
    CHECK(b.arb.owner() == JOG);
    CHECK(b.take() == "");
}

static void claimer_lost()
{
    Bridge b;
    b.off();
    b.from(JOG, TOGGLE);
    b.arb.disconnected(JOG, b.now);
    b.host("<Idle|MPG:1>\r\n");
    CHECK(b.arb.owner() == Pendant::None);
    b.take();
    for (int i = 0; i < 12; i++) { b.host("<Idle>\r\n"); b.run(100); }
    CHECK(b.take().find('T') != std::string::npos);
}

static void bridge_restart()
{
    Bridge b;
    b.from(TAB, TOGGLE);                    /* state unknown: could switch it off */
    CHECK(b.take() == "A");
    b.host("<Idle>\r\n");
    CHECK(b.take() == "A");
    b.host("<Idle|MPG:1>\r\n");
    CHECK(b.arb.owner() == Pendant::None);
    b.from(TAB, "G0X1\n");
    CHECK(b.take() == "");
    b.from(TAB, TOGGLE);
    CHECK(b.take() == "A");
    CHECK(b.arb.owner() == TAB);
}

static void grblhal_restart()
{
    Bridge b;
    b.own(TAB);
    b.host("\r\nGrblHAL 1.1f ['$' or '$HELP' for help]\r\n");
    CHECK(b.take() == "A");
    b.host("<Idle|MPG:0>\r\n");
    CHECK(b.arb.owner() == Pendant::None);
}

/* In a tool change the bridge gives control, grblHAL does not see 0x8B. */
static void tool_change()
{
    for (const Pendant p : {TAB, JOG}) {
        const Pendant other = p == TAB ? JOG : TAB;
        Bridge b;
        std::string &mine = p == TAB ? b.tab5 : b.jog3k, &others = p == TAB ? b.jog3k : b.tab5;
        const auto report = [&](const std::string &s) { b.tab5.clear(); b.jog3k.clear(); b.host(s); };
        b.off();
        b.host("<Tool|MPos:0,0,0>\r\n");
        b.from(p, TOGGLE);
        CHECK(b.take() == "A");
        b.from(p, TOGGLE);                  /* result not seen yet: must not undo the first */
        CHECK(b.take() == "A");
        report("<Tool|MPG:0>\r\n");
        CHECK(mine == "<Tool|MPG:1>\r\n" && others == "<Tool|MPG:0>\r\n");
        CHECK(b.arb.owner() == p && !b.arb.mpgOn());

        b.from(other, TOGGLE);              /* refused */
        CHECK(b.take() == "A");
        CHECK(b.arb.owner() == p);

        b.from(p, "$J=X1\n");
        b.from(other, "$J=Y1\n\x85");       /* no filter: grblHAL decides */
        CHECK(b.take() == "$J=X1\n$J=Y1\nC");
        CHECK(!b.arb.takeDenied(other));

        report("<Jog|MPG:0>\r\n");
        CHECK(mine == "<Jog|MPG:1>\r\n");
        b.from(p, TOGGLE);                  /* hand over, stops the jog */
        CHECK(b.take() == "dCA");
        b.from(other, TOGGLE);
        report("<Tool|MPG:0>\r\n");
        CHECK(mine == "<Tool|MPG:0>\r\n" && others == "<Tool|MPG:1>\r\n");
        CHECK(b.arb.owner() == other);
        b.take();

        report("<Hold:0|MPG:0>\r\n");       /* paused */
        CHECK(b.arb.owner() == other);
        report("<Run|MPG:0>\r\n");
        CHECK(others == "<Run|MPG:0>\r\n");
        CHECK(b.take() == "dA");
        CHECK(b.arb.owner() == Pendant::None);
        b.from(p, TOGGLE);                  /* grblHAL decides again */
        CHECK(b.take() == "T");
    }
}

static void tool_change_ends()
{
    for (const char *end : {"<Idle>\r\n", "<Alarm:1>\r\n", "\r\nGrblHAL 1.1f\r\n"}) {
        Bridge b;
        b.off();
        b.host("<Tool>\r\n");
        b.from(JOG, TOGGLE);
        b.host("<Tool|MPG:0>\r\n");
        CHECK(b.arb.owner() == JOG);
        b.host(end);
        CHECK(b.arb.owner() == Pendant::None);
    }
    Bridge b;                               /* Jog that was not entered from Tool */
    b.off();
    b.host("<Jog>\r\n");
    b.from(JOG, TOGGLE);
    CHECK(b.take() == "T");
}

static void tool_change_holder_lost()
{
    Bridge b;
    b.off();
    b.host("<Tool>\r\n");
    b.from(TAB, TOGGLE);
    b.host("<Tool|MPG:0>\r\n<Jog>\r\n");
    b.take();
    b.arb.disconnected(JOG, b.now);
    CHECK(b.take() == "" && b.arb.owner() == TAB);
    b.arb.disconnected(TAB, b.now);
    CHECK(b.take() == "dC" && b.arb.owner() == Pendant::None);
    b.run(3000);
    CHECK(b.take() == "");
}

/* A pendant with grblHAL's own MPG control starts the change: nothing added. */
static void tool_change_in_mpg_mode()
{
    Bridge b;
    b.own(JOG);
    b.host("<Tool>\r\n");
    b.from(TAB, TOGGLE);
    CHECK(b.take() == "A" && b.arb.owner() == JOG);
    b.from(JOG, TOGGLE);
    CHECK(b.take() == "dT");
    b.host("<Tool|MPG:0>\r\n");
    b.from(TAB, TOGGLE);
    b.host("<Tool|MPG:0>\r\n");
    CHECK(b.arb.owner() == TAB);
}

int main()
{
    tool_change(); tool_change_ends(); tool_change_holder_lost(); tool_change_in_mpg_mode();
    claim_and_masking(); second_claim(); release(); refused_by_grblhal(); late_grant(); lines();
    realtime_from_both(); owner_lost_idle(); owner_lost_running(); owner_lost_jogging();
    owner_lost_before_jog(); jog_cancel(); halt(); release_retried(); other_lost(); claimer_lost(); bridge_restart(); grblhal_restart();
    puts(failures ? "FAILED" : "all passed");
    return failures != 0;
}
