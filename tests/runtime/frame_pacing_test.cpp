// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// `tb32-frame-pacing-test`
//
// The guest's frame rate on panels that do not obey (armbat/frame_pacing.h,
// runtime/src/hle/frame_pacing_rules.h).
// Three kinds of game run for a minute of simulated time on simulated panels,
// with and without the runtime's pacing:
//
//   plain   draws and swaps, and lets the full buffer queue hold it back: it
//           steps its world once per shown frame, so its speed is its fps;
//   Swappy  waits for as many refreshes as cover 16.7 ms, counted in the
//           refresh period it is told (Helix Jump);
//   Unity   is told 60 Hz and draws on the first refresh at which 16.7 ms have
//           passed (Stack Ball).
//
// Without pacing the model shows what a OnePlus 13 at 90 Hz showed: 90 for the
// first and 45 for the other two. With it all show 60 on every faster panel,
// never more, and on a panel that obeys not one frame moves.
//
// Needs no guest, no Android and no clock, so the result is the same on every
// run, and it also builds alone on the host:
//   g++ -std=c++20 -O2 -I runtime/src/hle tests/runtime/frame_pacing_test.cpp
//
// Exit status 0 when every check passed.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

#include "frame_pacing_rules.h"

namespace {

using namespace armbat::pacing;
using Time = std::int64_t;

constexpr Time kMs = 1'000'000;
constexpr Time kStart = 1000 * kSecondNs;  // a phone has been up for a while
constexpr Time kRun = 60 * kSecondNs;

int g_failures = 0;

void Check(bool ok, const std::string& what) {
    if (!ok) {
        ++g_failures;
        std::printf("FAIL %s\n", what.c_str());
    }
}

// A panel whose rate can change. `real` is what it does, `told` what the
// platform says it does (a "60 Hz" panel really runs at 60.3).
struct Panel {
    struct Phase {
        Time from;
        double real;
        double told;
    };
    std::vector<Phase> phases;

    explicit Panel(double real, double told = 0) : phases{{0, real, told == 0 ? real : told}} {}

    const Phase& At(Time now) const {
        const Phase* found = &phases.front();
        for (const Phase& phase : phases) {
            if (phase.from <= now) {
                found = &phase;
            }
        }
        return *found;
    }
    // The first refresh after `now`.
    Time Refresh(Time now) const {
        const Phase& phase = At(now);
        const double period = static_cast<double>(kSecondNs) / phase.real;
        const double count = std::floor(static_cast<double>(now - phase.from) / period + 1e-6) + 1;
        const Time next = phase.from + static_cast<Time>(std::llround(count * period));
        for (const Phase& later : phases) {
            if (later.from > now && later.from < next) {
                return later.from;
            }
        }
        return next;
    }
    Time Told(Time now) const { return PeriodOf(static_cast<float>(At(now).told)); }
};

// The buffers between the game and the panel: one leaves per refresh, and a
// swap returns once no more than one other waits.
struct Screen {
    const Panel& panel;
    std::vector<Time> shown;

    // Returns when the swap of a frame handed over at `now` returns.
    Time Swap(Time now) {
        shown.push_back(panel.Refresh(shown.empty() ? now : std::max(now, shown.back())));
        return shown.size() < 3 ? now : std::max(now, shown[shown.size() - 3]);
    }
};

struct Run {
    std::vector<Time> shown;
    Time waited = 0;  // in the gate

    double Fps() const { return static_cast<double>(shown.size()) * kSecondNs / static_cast<double>(kRun); }
    // The most frames shown within any second.
    std::size_t Busiest() const {
        std::size_t most = 0;
        for (std::size_t first = 0, last = 0; last < shown.size(); ++last) {
            while (shown[last] - shown[first] >= kSecondNs) {
                ++first;
            }
            most = std::max(most, last - first + 1);
        }
        return most;
    }
};

struct Game {
    enum Kind { kPlain, kSwappy, kUnity } kind;
    Time work = 5 * kMs;       // to draw a frame
    Time jitter = 2 * kMs;     // more, at random
    Time stall_at = -1;        // one frame takes 300 ms
    int swap_interval = 1;

    const char* Name() const { return kind == kPlain ? "plain" : kind == kSwappy ? "Swappy" : "Unity"; }
};

// SwappyCommon.cpp, calculateSwapInterval: whole refreshes, rounded up.
int RefreshesFor(Time frame, Time refresh) {
    if (frame < refresh) {
        return 1;
    }
    constexpr Time kMargin = 500;
    return static_cast<int>(frame / refresh) + (frame % refresh <= kMargin ? 0 : 1);
}

Run Play(const Game& game, const Panel& panel, float rate, bool paced) {
    const Time guest = PeriodOf(rate);
    const Time target = PeriodOf(rate);
    Screen screen{panel, {}};
    SwapPacer pacer;
    pacer.SetInterval(game.swap_interval);
    TickQueue<int> ticks;
    std::uint32_t random = 1;
    Run run;
    Time now = kStart + 3 * kMs;
    Time last_drawn = 0;  // frame time of the last frame
    bool stalled = false;

    // The next refresh the game is woken for, with its frame time.
    const auto next_tick = [&]() -> Time {
        if (paced && Outruns(panel.Told(now), guest)) {
            now = ticks.Post(now, 0, guest, 0);
            Check(ticks.Take(now - 1).empty() && ticks.Take(now).size() == 1, "a post runs on its refresh");
            Check(ticks.Next() == 0, "nothing waits after it");
            return TickAt(now, guest);
        }
        return now = panel.Refresh(now);
    };

    while (now < kStart + kRun) {
        if (game.kind == Game::kSwappy) {
            const Time told = panel.Told(now);
            const Time refresh = paced && Outruns(told, guest) ? guest : told;
            // Counted from the refresh the last frame was drawn at.
            const Time wait = refresh * RefreshesFor(target, refresh) - refresh / 2;
            Time frame_time = next_tick();
            while (frame_time - last_drawn < wait) {
                frame_time = next_tick();
            }
            last_drawn = frame_time;
        } else if (game.kind == Game::kUnity) {
            Time frame_time = next_tick();
            while (frame_time - last_drawn < target - kMs) {
                frame_time = next_tick();
            }
            last_drawn = frame_time;
        }
        random = random * 1664525 + 1013904223;
        now += game.work + static_cast<Time>(random >> 8) % (game.jitter + 1);
        if (game.stall_at >= 0 && now >= game.stall_at && !stalled) {
            stalled = true;
            now += 300 * kMs;
        }
        if (paced) {
            const Time go = pacer.Offer(now, guest, Outruns(panel.Told(now), guest));
            run.waited += go - now;
            now = go;
        }
        now = game.swap_interval == 0 ? now + 1 : screen.Swap(now);
        if (game.swap_interval == 0) {
            screen.shown.push_back(now);
        }
    }
    run.shown = std::move(screen.shown);
    return run;
}

std::string Label(const Game& game, double panel, float rate) {
    char text[96];
    std::snprintf(text, sizeof(text), "%s, %.2f Hz panel, %.0f Hz game", game.Name(), panel, rate);
    return text;
}

void CheckFps(const Run& run, double fps, const std::string& what) {
    char text[64];
    std::snprintf(text, sizeof(text), ": %.2f fps, wanted %.2f", run.Fps(), fps);
    Check(std::abs(run.Fps() - fps) <= fps * 0.01, what + text);
}

void CheckNeverMore(const Run& run, float rate, const std::string& what) {
    char text[64];
    std::snprintf(text, sizeof(text), ": %zu frames within one second", run.Busiest());
    Check(run.Fps() <= rate + 0.05 && run.Busiest() <= static_cast<std::size_t>(rate) + 1, what + text);
}

void CheckUntouched(const Game& game, const Panel& panel, float rate, const std::string& what) {
    const Run with = Play(game, panel, rate, true);
    const Run without = Play(game, panel, rate, false);
    Check(with.waited == 0 && with.shown == without.shown, what + ": pacing changed something");
}

const Game kGames[] = {{Game::kPlain}, {Game::kSwappy}, {Game::kUnity}};

// The fault itself, so the model is known to have it.
void OldBehaviour() {
    struct {
        Game::Kind kind;
        double panel;
        double fps;
    } const known[] = {
        {Game::kPlain, 90, 90},  {Game::kPlain, 120, 120}, {Game::kSwappy, 90, 45},
        {Game::kSwappy, 165, 55}, {Game::kUnity, 90, 45},   {Game::kUnity, 165, 55},
    };
    for (const auto& now : known) {
        const Game game{now.kind};
        CheckFps(Play(game, Panel(now.panel), 60, false), now.fps, "unpaced " + Label(game, now.panel, 60));
    }
}

void PanelThatIgnoresTheRequest() {
    for (const Game& game : kGames) {
        for (const double panel : {90.0, 90.4, 120.0, 144.0, 165.0}) {
            const std::string what = Label(game, panel, 60);
            const Run run = Play(game, Panel(panel), 60, true);
            CheckFps(run, 60, what);
            CheckNeverMore(run, 60, what);
            // One frame per 16.7 ms, shown on the panel's nearest refreshes.
            const auto most = static_cast<Time>(2.0 * static_cast<double>(kSecondNs) / panel) + PeriodOf(60) / 2;
            Time widest = 0;
            for (std::size_t i = 10; i < run.shown.size(); ++i) {
                widest = std::max(widest, run.shown[i] - run.shown[i - 1]);
            }
            Check(widest <= most, what + ": a frame stayed for " + std::to_string(widest / 1000) + " us");
        }
        // A stall is not made up for by a burst.
        Game stalling = game;
        stalling.stall_at = kStart + 10 * kSecondNs;
        CheckNeverMore(Play(stalling, Panel(120), 60, true), 60, Label(game, 120, 60) + ", a stall");
    }
}

void PanelThatObeys() {
    for (const Game& game : kGames) {
        // As the platform says it, as a OnePlus 13 does it, and slower ones.
        for (const auto& [real, told] : {std::pair{60.0, 60.0}, {60.3, 60.000004}, {59.94, 59.94}, {48.0, 48.0}}) {
            CheckUntouched(game, Panel(real, told), 60, Label(game, real, 60));
        }
        CheckFps(Play(game, Panel(60), 60, true), 60, Label(game, 60, 60));
        Game stalling = game;
        stalling.stall_at = kStart + 10 * kSecondNs;
        CheckUntouched(stalling, Panel(60), 60, Label(game, 60, 60) + ", a stall");
    }
    // Interval 0 is free on a 60 Hz panel, and stays so.
    CheckUntouched({Game::kPlain, 5 * kMs, 2 * kMs, -1, 0}, Panel(60), 60, "interval 0");
}

// Hill Climb Racing keeps its own time; its user may pick a faster rate.
void FasterRatePicked() {
    for (const Game& game : kGames) {
        CheckUntouched(game, Panel(90), 90, Label(game, 90, 90));
        CheckUntouched(game, Panel(120), 120, Label(game, 120, 120));
        CheckUntouched(game, Panel(90), 120, Label(game, 90, 120));
        CheckUntouched(game, Panel(60), 90, Label(game, 60, 90));
        const Run run = Play(game, Panel(120), 90, true);
        CheckFps(run, 90, Label(game, 120, 90));
        CheckNeverMore(run, 90, Label(game, 120, 90));
    }
}

// Launch at 90, obeys after a resume, another app's 120, back to 60.
void PanelThatChanges() {
    for (const Game& game : kGames) {
        Panel panel(90);
        panel.phases.push_back({kStart + 15 * kSecondNs + 123'457, 60.3, 60.000004});
        panel.phases.push_back({kStart + 30 * kSecondNs + 7'654'321, 120, 120});
        panel.phases.push_back({kStart + 45 * kSecondNs + 1'234'567, 60, 60});
        const std::string what = Label(game, 0, 60) + ", changing panel";
        const Run run = Play(game, panel, 60, true);
        CheckFps(run, 60, what);
        // 60.3 while the panel sets the pace, and the frames still in the
        // buffers when it gets faster go out faster, once.
        Check(run.Fps() <= 60.15 && run.Busiest() <= 64, what + ": " + std::to_string(run.Busiest()));
    }
}

// The platform says 60 (or nothing) and shows 120: only a loop that lives on
// the panel can run too fast then, and the gate holds it.
void PanelThatLies() {
    for (const double told : {60.0, 1.0}) {
        const Run run = Play({Game::kPlain}, Panel(120, told), 60, true);
        Check(run.Fps() > 59 && run.Fps() < 62, "a 120 Hz panel said to be " + std::to_string(told) + ": " +
                                                    std::to_string(run.Fps()) + " fps");
    }
}

void Ticks() {
    const Time period = PeriodOf(60);
    const Time base = period * 1000;
    TickQueue<int> ticks;
    Check(ticks.Post(base, 0, period, 1) == base + period, "a post on a refresh waits for the next");
    Check(ticks.Post(base + period - 1, 0, period, 2) == base + period, "a late post still gets it");
    Check(ticks.Post(base, 20 * kMs, period, 3) == base + 2 * period, "a delayed post: the refresh after it");
    Check(ticks.Next() == base + period, "the earliest is next");
    Check(ticks.Take(base + period) == std::vector<int>({1, 2}), "both run, in order");
    Check(ticks.Next() == base + 2 * period, "the delayed one waits on");
    // A thread that comes 40 ms late gets the newest refresh, and its next post
    // a later one.
    const Time late = base + 2 * period + 40 * kMs;
    Check(ticks.Take(late) == std::vector<int>({3}) && TickAt(late, period) == base + 4 * period, "a late thread");
    Check(ticks.Post(late, 0, period, 4) == base + 5 * period, "the post after it");
}

}  // namespace

int main() {
    Ticks();
    OldBehaviour();
    PanelThatIgnoresTheRequest();
    PanelThatObeys();
    FasterRatePicked();
    PanelThatChanges();
    PanelThatLies();
    if (g_failures == 0) {
        std::printf("%-8s%10s%10s%10s\n", "panel", "plain", "Swappy", "Unity");
        for (const double panel : {60.0, 90.0, 120.0, 165.0}) {
            std::printf("%-8.0f", panel);
            for (const Game& game : kGames) {
                std::printf("%4.0f ->%3.0f", Play(game, Panel(panel), 60, false).Fps(),
                            Play(game, Panel(panel), 60, true).Fps());
            }
            std::printf("  fps, before -> with pacing\n");
        }
        std::printf("frame pacing: ok\n");
    }
    return g_failures == 0 ? 0 : 1;
}
