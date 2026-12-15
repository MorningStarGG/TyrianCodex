#include "app/AddonLifecycle.h"
#include "app/InputRouter.h"
#include "world/MapAssist.h"
#include "world/MapInput.h"

// This target builds without the addon's /DNOMINMAX, as standalone editors do.
#if defined(min) || defined(max)
#error "MapInput.h exposed Windows min/max macros to its callers"
#endif

#include <atomic>
#include <cstring>
#include <thread>
#include <cstdio>
#include <cstdlib>

#define CHECK(expr)                                                        \
    do                                                                     \
    {                                                                      \
        if (!(expr))                                                       \
        {                                                                  \
            std::fprintf(stderr, "Failed line %d: %s\n", __LINE__, #expr); \
            std::abort();                                                  \
        }                                                                  \
    } while (false)

static void CheckUnload()
{
    AddonLifecycle life;
    CHECK(life.Start());
    life.Ready(false);
    bool running = true;
    CHECK(!AddonLifecycle::Callback(life) && life.Stop(&running) && !running);
    life.Finish();
    for (int i = 0; i < 100; ++i)
    {
        CHECK(life.Start());
        CHECK(!life.Start());
        CHECK(!AddonLifecycle::Callback(life));
        life.Ready();
        std::atomic<bool> drained{false};
        std::thread unload;
        {
            AddonLifecycle::Callback render(life);
            CHECK(render);
            unload = std::thread([&]
                                 {
                CHECK(life.Stop());
                life.Drain();
                drained = true;
                CHECK(life.AwaitRenderCleanup() == (i % 2 == 0));
                life.Finish(); });
            while (life.Inspect().phase != AddonLifecycle::Phase::Stopping)
                std::this_thread::yield();
            CHECK(!drained && !AddonLifecycle::Callback(life));
        }
        std::thread duplicate([&]
                              { CHECK(!life.Stop()); });
        if (i % 2)
            life.WindowDestroyed();
        else
        {
            while (!life.TakeCleanup())
                std::this_thread::yield();
            CHECK(drained && !life.TakeCleanup());
            if (i % 4 == 0)
                life.WindowDestroyed(); // already executing, still must finish
            life.Acknowledge();
        }
        unload.join();
        duplicate.join();
        CHECK(life.Inspect().active == 0 && !AddonLifecycle::Callback(life));
    }
}

static void CheckKeys()
{
    Input::Router router;
    Input::Policy p;
    p.probe = true;
    std::strcpy(p.keys[0].data(), "ctrl+a");
    for (int i = 0; i < 500; ++i)
    {
        p.typing = true;
        router.Publish(p);
        CHECK(!router.Press('A', true, false, false, true));
        CHECK(!router.Press('A', true, false, false, false));
        router.NoteCharacter();
        router.NoteMouse(true);
        router.NoteMouse(false);
        p.typing = false;
        p.popup = true;
        router.Publish(p);
        CHECK(!router.Press('A', true, false, false, false));
        p.popup = false;
        router.Publish(p);
        CHECK(router.Press('A', true, false, false, false));
        CHECK(router.Press('A', true, false, false, true));
        CHECK(router.Tray());
        auto batch = router.Take();
        CHECK(batch.count == 2 && batch.commands[0].action == Input::Action::Settings);
        CHECK(batch.commands[1].action == Input::Action::Panel);
    }
    auto stats = router.Inspect();
    CHECK(stats.delivered == 1000 && stats.characters == 500 && stats.downs == stats.ups && stats.dropped == 0);
    // Switching owners while a held key repeats must leave text input alone.
    CHECK(router.Press('A', true, false, false, false));
    p.typing = true;
    router.Publish(p);
    CHECK(!router.Press('A', true, false, false, true));
    CHECK(router.Take().count == 1);
    p.typing = false;
    p.closeOwner = 99;
    p.captureOwner = 12;
    router.Publish(p);
    CHECK(router.Press('A', true, false, false, false));
    auto cmd = router.Take().commands[0];
    CHECK(cmd.action == Input::Action::Assign && cmd.owner == 12 && Input::Equal(cmd.combo.data(), "CTRL+A"));
    CHECK(router.Press(VK_ESCAPE, false, false, false, false));
    CHECK(router.Take().commands[0].owner == 99);
    CHECK(!router.Press(VK_ESCAPE, false, false, false, false));
    for (int i = 0; i < 64; ++i)
        CHECK(router.Tray());
    CHECK(!router.Press('A', true, false, false, false));
    router.Reset();
    router.Publish(p); // a stale render snapshot raced a focus loss
    CHECK(!router.Press('A', true, false, false, false));
    auto batch = router.Take();
    CHECK(batch.reset && !batch.count);
}

static void CheckMap()
{
    using Phase = MapAssistTarget::Phase;
    MapAssistTarget a;
    a.mapId = 24;
    a.character = "Test";
    CHECK(!a.ValidDestination());
    a.cx = NAN;
    CHECK(!a.ValidDestination());
    a.cx = 42;
    CHECK(a.ValidDestination());
    a.waypointKnown = true;
    a.waypointStepId = "24:waypoint:2";
    CHECK(a.Start(0, false, false, false, true));
    CHECK(!a.Start(0, false, true, false, true));
    a.Observe(0.1, true, true, 24, "Test", false);
    CHECK(a.phase == Phase::Settling && a.Assisting());
    a.Center(0.2, "ok");
    CHECK(!a.Assisting() && !a.CanClick(1, true, true, true));
    a.mode = MapAssistMode::Travel;
    CHECK(!a.Start(1, true, false, true, true));
    CHECK(a.probe == MapAssistTarget::Probe::Pending);
    auto interrupted = a;
    interrupted.Manual("manual input");
    CHECK(!interrupted.Assisting() && !interrupted.clickArmed && interrupted.probe == MapAssistTarget::Probe::Off);
    auto unknown = a;
    unknown.waypointStepId.clear();
    unknown.Start(1, true, false, false, true);
    unknown.Center(1, "ok");
    CHECK(!unknown.CanClick(2, true, true, true));
    a.Advance(Phase::Readback, 2, 0.22, "waiting");
    a.Observe(3.9, true, true, 24, "Test", false);
    CHECK(a.Assisting());
    a.Center(4, "ok");
    CHECK(!a.CanClick(4.1, true, true, true));
    CHECK(a.CanClick(4.2, true, true, true));
    for (int i = 0; i < 4; ++i)
    {
        auto b = a;
        CHECK(!b.CanClick(i == 3 ? 8 : 4.2, i != 0, i != 1, i != 2));
        CHECK(!b.Assisting() && !b.clickArmed);
    }
    for (int i = 0; i < 6; ++i)
    {
        auto b = a;
        b.Observe(i == 5 ? 7 : 4.2, i != 0, i != 1, i == 2 ? 25 : 24, i == 3 ? "Other" : "Test", i == 4);
        CHECK(!b.Assisting() && !b.clickArmed);
    }
    a.Start(0, false, false, false, true);
    a.Observe(3, true, false, 24, "Test", false);
    CHECK(!a.Active());
}

// Reproduce the Dredgehaunt Cliffs report. The opening animation can
// publish a fixed center at full frame rate but ignore three entire drags.
static void CheckMapOpening(int fps, bool fine)
{
    using Phase = MapAssistTarget::Phase;
    MapAssistTarget a(26, 53933.f, fine ? 33600.f : 32128.f, "Target");
    MapAssistTarget::View view{1, 54164.6f, 33766.1f, 0.6414f};
    CHECK(a.Start(0, false, false, false, false));
    a.Observe(0.05, true, false, 26, "", false);
    CHECK(a.phase == Phase::Opening);
    double now = 0.1;
    for (int i = 0; i < fps * 3; ++i)
    {
        now = 0.1 + double(i) / fps;
        ++view.tick;
        a.Observe(now, true, true, 26, "", false);
        CHECK(a.Assisting());
        if (!a.UpdateView(now, view))
            continue;
        if (a.panAttempts)
            break;
        CHECK(now >= 0.3 && a.phase == Phase::Pan && a.AwaitingMap(now));
        CHECK(!a.panCalX && !a.panCalY && a.lastErrorLen < 0.f);
        CHECK(!a.zeroMoveReadbacks && !a.divergeReadbacks && !a.fineAttempts);
        auto drag = a.PlanDrag((a.cx - view.x) / view.scale, (a.cy - view.y) / view.scale, fine, 450.f);
        CHECK(std::hypot(drag.x, drag.y) <= 44.01f);
        a.DragSent(now, view, drag, fine);
        CHECK(a.phase == Phase::Readback && a.expires == 3.1);
        if (a.openingChecks == 4)
        {
            view.x += 8.f * drag.x * view.scale;
            view.y += 8.f * drag.y * view.scale;
        }
    }
    CHECK(a.openingChecks == 4 && a.panAttempts == 1 && a.fineAttempts == int(fine));
    CHECK(!a.AwaitingMap(now) && a.phase == Phase::Pan && !a.zeroMoveReadbacks);
    CHECK((fine ? a.panCalX : a.panCalY) && a.expires > 3.1);
    CHECK(std::fabs((fine ? a.panGainX : a.panGainY) - 0.0875f) < 0.001f);

    // Let the same controller finish the pan. Simulate an 8x map response
    // and whole-pixel input coordinates, including the last fine correction.
    auto finish = a;
    auto frame = view;
    for (int i = 1; i <= 3 * fps && finish.Assisting(); ++i)
    {
        const double time = now + double(i) / fps;
        ++frame.tick;
        finish.Observe(time, true, true, 26, "", false);
        if (!finish.UpdateView(time, frame))
            continue;
        const float dx = (finish.cx - frame.x) / frame.scale;
        const float dy = (finish.cy - frame.y) / frame.scale;
        if (!finish.ShouldDrag(time, std::hypot(dx, dy)))
            continue;
        const bool nearTarget = std::fabs(dx) < 820.f && std::fabs(dy) < 400.f;
        const auto drag = finish.PlanDrag(dx, dy, nearTarget, nearTarget ? 64.f : 450.f);
        CHECK(std::hypot(drag.x, drag.y) >= MapAssistTarget::MinDragPx);
        finish.DragSent(time, frame, drag, nearTarget);
        frame.x += 8.f * std::round(drag.x) * frame.scale;
        frame.y += 8.f * std::round(drag.y) * frame.scale;
    }
    CHECK(finish.phase == Phase::Centered && !finish.clickArmed);
    CHECK(std::hypot(finish.cx - frame.x, finish.cy - frame.y) <= MapAssistTarget::CloseEnoughPx * frame.scale);

    // Once responsive, the normal runaway guard must still stop the pan.
    for (int i = 1; i <= 3; ++i)
    {
        a.DragSent(now, view, {0, -40.f}, false);
        now += 0.25;
        CHECK(!a.UpdateView(now, view)); // no fresh telemetry yet
        ++view.tick;
        CHECK(a.UpdateView(now, view) == (i < 3));
        CHECK(a.consecutiveZeroMoveReadbacks == i && a.panAttempts == i + 1);
    }
    CHECK(!a.Assisting() && a.panStatus == "lost target");
}

static void CheckMapSettling()
{
    using Phase = MapAssistTarget::Phase;
    MapAssistTarget a(26, 100, 700, "Waypoint");
    a.mode = MapAssistMode::Travel;
    a.waypointKnown = true;
    a.waypointStepId = "waypoint";
    CHECK(a.Start(0, false, false, true, true));
    a.Observe(0.1, true, true, 26, "", false);
    CHECK(!a.CanClick(0.1, true, true, true));
    auto waiting = a;
    for (int i = 0; i < 5; ++i)
    {
        auto cancelled = waiting;
        cancelled.Observe(0.2, i != 0, i != 1, i == 2 ? 27 : 26, i == 3 ? "Other" : "", i == 4);
        CHECK(!cancelled.Active() && !cancelled.clickArmed);
    }
    MapAssistTarget replacement(26, 120, 750, "Other");
    CHECK(!replacement.Start(0.2, true, a.AwaitingMap(0.2), false, false));
    CHECK(replacement.phase == Phase::Settling);
    CHECK(!a.UpdateView(0.1, {1, 100, 100, 1}));
    CHECK(!a.UpdateView(0.2, {1, 100, 100, 1}));
    CHECK(!a.UpdateView(0.4, {2, 100, 100, 1})); // only two distinct samples
    CHECK(!a.UpdateView(0.5, {3, 100, 101.5f, 1}));
    CHECK(!a.UpdateView(0.6, {4, 100, 101.5f, 1}));
    CHECK(!a.UpdateView(0.8, {5, 100, 101.5f, 2})); // zoom changed
    CHECK(!a.UpdateView(0.9, {6, 100, 101.5f, 2}));
    a.Observe(1.0, true, true, 26, "", false, false); // stale link
    CHECK(!a.UpdateView(1.1, {7, 100, 101.5f, 2}));
    CHECK(!a.UpdateView(1.2, {8, 100, 101.5f, 2}));
    CHECK(a.UpdateView(1.4, {9, 100, 101.5f, 2}));
    CHECK(a.probe == MapAssistTarget::Probe::Pending && a.phase == Phase::Pan);
    a.Advance(Phase::RecenterReadback, 1.4, 0.18, "focus sent");
    a.Advance(Phase::Pan, 1.6, 0.1, "focus readback");
    CHECK(!a.UpdateView(1.7, {10, 100, 102, 1}));
    CHECK(!a.UpdateView(1.8, {11, 100, 102, 1}));
    CHECK(a.UpdateView(2, {12, 100, 102, 1}));
    a.DragSent(2, {12, 100, 102, 1}, {0, 44}, false);
    CHECK(!a.UpdateView(2.3, {13, 100, 400, 2})); // zoom during drag
    CHECK(!a.panAttempts && !a.panCalY && !a.zeroMoveReadbacks);
    CHECK(!a.UpdateView(2.4, {14, 100, 400, 2}));
    CHECK(a.UpdateView(2.6, {15, 100, 400, 2}));
    a.DragSent(2.6, {15, 100, 400, 2}, {0, 44}, false);
    CHECK(!a.UpdateView(2.9, {16, 100, 330, 2})); // still drifting away
    CHECK(!a.panAttempts && !a.divergeReadbacks && a.expires == 3.1);
    a.Observe(3.1, true, true, 26, "", false);
    CHECK(a.phase == Phase::Manual && !a.clickArmed && a.panStatus == "map not responding");

    // A target already inside the tolerance needs no drag. Confirm it
    // again on a fresh, stable view before allowing the travel delay.
    auto centered = waiting;
    centered.probe = MapAssistTarget::Probe::Off;
    CHECK(!centered.UpdateView(0.1, {1, 100, 700, 1}));
    CHECK(!centered.UpdateView(0.2, {2, 100, 700, 1}));
    CHECK(!centered.UpdateView(0.31, {3, 100, 700, NAN}));
    CHECK(!centered.UpdateView(0.4, {4, 100, 700, 1}));
    CHECK(!centered.UpdateView(0.5, {5, 100, 700, 1}));
    CHECK(centered.UpdateView(0.61, {6, 100, 700, 1}));
    CHECK(!centered.ShouldDrag(0.61, 0) && centered.phase == Phase::Confirm);
    CHECK(!centered.UpdateView(0.82, {6, 100, 700, 1}));
    CHECK(!centered.CanClick(0.82, true, true, true));
    CHECK(!centered.UpdateView(0.83, {7, 100, 720, 1}));
    CHECK(centered.phase == Phase::Settling && !centered.openingChecks);
    CHECK(!centered.UpdateView(0.93, {8, 100, 720, 1}));
    CHECK(centered.UpdateView(1.04, {9, 100, 720, 1}));
    CHECK(!centered.ShouldDrag(1.04, 20) && centered.phase == Phase::Confirm);
    CHECK(centered.UpdateView(1.24, {10, 100, 720, 1}));
    CHECK(!centered.ShouldDrag(1.24, 20) && centered.phase == Phase::ClickDelay);
    CHECK(!centered.CanClick(1.3, true, true, true));
    CHECK(centered.CanClick(1.5, true, true, true));

    MapAssistTarget open(26, 10, 20, "Already open");
    CHECK(!open.Start(0, true, false, false, false));
    CHECK(open.phase == Phase::Pan && open.nextPanTime == 0.04 && open.UpdateView(0.04, {1, 50, 60, 1}));
    CHECK(open.ShouldDrag(0.04, 40));
    const auto correction = open.PlanDrag(0, -40, true, 60);
    CHECK(-correction.y >= MapAssistTarget::MinDragPx && -correction.y < 7);
    open.DragSent(0.04, {1, 50, 60, 1}, correction, true);
    CHECK(open.UpdateView(0.3, {2, 50, 60, 1}));
    CHECK(open.panAttempts == 1 && open.fineAttempts == 1 && !open.openingChecks);
}

static void CheckBatches()
{
    MapInput::Desktop bounds{{0, 0, 800, 600}, {-1920, 0, 1920, 1080}, {-900, 200}};
    POINT a{}, b{};
    CHECK(!bounds.Point(NAN, 0, a) && !bounds.Point(800, 0, a) && !bounds.Point(799.8f, 0, a));
    CHECK(bounds.Point(0, 0, a) && bounds.Point(799, 599, b) && a.x == -900);
    for (bool drag : {false, true})
    {
        unsigned attempts = 0;
        auto failure = MapInput::Submit(bounds, a, b, drag, [&](INPUT *, unsigned)
                                        { return attempts++ == 0 ? 2u : 0u; }, []
                                        { return false; });
        CHECK(attempts == 2 && !failure.Complete() && !failure.released && !failure.restored);
        const unsigned n = drag ? 9 : 3;
        for (unsigned prefix = 0; prefix <= n; ++prefix)
        {
            unsigned calls = 0, restores = 0;
            auto result = MapInput::Submit(bounds, a, b, drag, [&](INPUT *in, unsigned count)
                                           {
                if (calls++)
                {
                    CHECK(count == 1 && in[0].mi.dwFlags == MOUSEEVENTF_LEFTUP);
                    return 1u;
                }
                CHECK(count == n && (in[0].mi.dwFlags & MOUSEEVENTF_VIRTUALDESK));
                CHECK(in[1].mi.dwFlags == MOUSEEVENTF_LEFTDOWN && in[n-1].mi.dwFlags == MOUSEEVENTF_LEFTUP);
                return prefix; }, [&]
                                           { ++restores; return true; });
            CHECK(calls == 1 + (prefix >= 2 && prefix < n));
            CHECK(restores == (prefix != 0) && result.Complete() == (prefix == n));
        }
    }
}

int main()
{
    CheckUnload();
    CheckKeys();
    CheckMap();
    for (int fps : {30, 60, 144})
        for (bool fine : {false, true})
            CheckMapOpening(fps, fine);
    CheckMapSettling();
    CheckBatches();
}
