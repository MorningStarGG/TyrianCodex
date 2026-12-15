#pragma once
#include <chrono>
#include <cmath>
#include <cstdint>
#include <string>

enum class MapAssistMode
{
    ShowOnly,
    Travel
};
enum class MapAssistTransport
{
    None,
    SendInput,
    Blocked
};
// One map-assist request. Its destination may be a nearby waypoint
// while the guide keeps the original objective selected.
struct MapAssistTarget
{
    enum class Phase
    {
        Idle,
        Opening,
        Settling,
        Pan,
        RecenterReadback,
        Readback,
        Confirm,
        ClickDelay,
        Centered,
        Clicked,
        Manual
    };
    enum class Probe
    {
        Off,
        Pending,
        Waiting,
        Done,
        Unavailable
    };
    struct View
    {
        uint32_t tick;
        float x, y, scale; // continent center and continent units per screen pixel
    };
    struct Drag
    {
        float x, y;
    };
    static constexpr float CloseEnoughPx = 52.f;
    static constexpr float MinDragPx = 5.f;
    static constexpr int MaxFineAttempts = 2;

    Phase phase = Phase::Idle;
    Probe probe = Probe::Off;
    bool clickArmed = false;
    std::string character, waypointStepId;
    unsigned sent = 0, expected = 0;
    double expires = 0;
    MapAssistMode mode = MapAssistMode::ShowOnly;
    bool waypointKnown = false;
    int panAttempts = 0;
    int panBudget = 0; // attempts allowed for THIS pan, sized to its distance (0 = not sized yet)
    int fineAttempts = 0;
    double nextPanTime = 0.0;

    uint32_t mapId = 0;
    float cx = 0.f, cy = 0.f;
    float panGainX = 0.10f, panGainY = 0.10f; // conservative default; snap-calibrated from the first probe (see panCal*)
    bool panCalX = false, panCalY = false;
    int openingChecks = 0;
    float lastRequestedX = 0.f, lastRequestedY = 0.f;
    float lastMovedX = 0.f, lastMovedY = 0.f;
    float lastErrorX = 0.f, lastErrorY = 0.f;
    MapAssistTransport lastTransport = MapAssistTransport::None;
    int zeroMoveReadbacks = 0;
    int consecutiveZeroMoveReadbacks = 0;
    // Runaway detection, measured against the TARGET: distance to it at the previous readback, and how many
    // readbacks in a row have failed to close that distance. Leaving the active zone is normal for a
    // cross-zone pan; genuinely losing the target is not.
    float lastErrorLen = -1.f;
    int divergeReadbacks = 0;
    bool lastGameFocus = false;
    bool lastTextboxFocus = false;
    bool lastWantCaptureMouse = false;
    bool stepConfirmedAtStart = false;
    float focusProbeBeforeX = 0.f, focusProbeBeforeY = 0.f;
    float focusProbeAfterX = 0.f, focusProbeAfterY = 0.f;
    float focusProbePlayerX = 0.f, focusProbePlayerY = 0.f;
    std::string panStatus;
    std::string waypointClickStatus;
    std::string stepId;
    std::string waypointLink;
    std::string label;

    MapAssistTarget() = default;
    MapAssistTarget(uint32_t map, float x, float y, const std::string &name)
        : mapId(map), cx(x), cy(y), label(name) {}

    bool ValidDestination() const
    {
        // An unresolved objective has the continent origin as its coordinates.
        return mapId != 0 && std::isfinite(cx) && std::isfinite(cy) && (cx != 0 || cy != 0);
    }

    bool Active() const { return phase != Phase::Idle; }
    bool Assisting() const
    {
        return Active() && phase != Phase::Manual && phase != Phase::Centered && phase != Phase::Clicked;
    }

    const char *TransportLabel() const
    {
        return lastTransport == MapAssistTransport::SendInput ? "sendinput" : lastTransport == MapAssistTransport::Blocked ? "blocked"
                                                                                                                           : "none";
    }

    const char *ProbeLabel() const
    {
        switch (probe)
        {
        case Probe::Pending:
            return "pending";
        case Probe::Waiting:
            return "waiting";
        case Probe::Done:
            return "done";
        case Probe::Unavailable:
            return "unavailable";
        default:
            return "off";
        }
    }

    static double Now()
    {
        return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    }

    // An open map can report a valid projection before it accepts input.
    bool AwaitingMap(double now) const { return (phase == Phase::Opening || awaitingResponse) && now < expires; }
    void Advance(Phase next, double now, double delay, const char *reason);
    bool Start(double now, bool open, bool alreadyOpening, bool recenter, bool autoClick);
    void Observe(double now, bool enabled, bool open, uint32_t currentMap, const std::string &currentChar,
                 bool completed, bool live = true);

    // Evaluate one published view before issuing any gesture. Only a new game
    // tick can establish stability or acknowledge a previous drag.
    void InvalidateView() { stableSamples = 0; }
    bool UpdateView(double now, View view);
    bool ShouldDrag(double now, float distancePx);
    Drag PlanDrag(float dx, float dy, bool fine, float limit) const;
    void DragSent(double now, View view, Drag drag, bool fine);

    void Manual(const char *reason)
    {
        awaitingResponse = false;
        phase = Phase::Manual;
        panStatus = reason;
        if (clickArmed)
            waypointClickStatus = "manual";
        clickArmed = false;
        if (probe == Probe::Waiting || probe == Probe::Pending)
            probe = Probe::Off;
    }

    void Center(double now, const char *reason)
    {
        awaitingResponse = false;
        Advance(clickArmed ? Phase::ClickDelay : Phase::Centered, now, 0.16, reason);
        if (clickArmed)
            waypointClickStatus = "delay";
    }

    bool CanClick(double now, bool enabled, bool confirmed, bool inRange)
    {
        if (phase != Phase::ClickDelay)
            return false;
        if (!enabled || !confirmed || !inRange || !clickArmed || mode != MapAssistMode::Travel ||
            waypointStepId.empty() || now >= expires)
        {
            Manual("waypoint no longer eligible");
            return false;
        }
        return now >= nextPanTime;
    }

private:
    // The opening deadline is fixed until the map actually responds. The
    // optional recenter bind and unacknowledged drags cannot extend it.
    bool awaitingResponse = false;
    View baseline{};
    uint32_t lastTick = 0;
    int stableSamples = 0;
    double stableSince = 0;
    bool pendingFine = false;

    void BeginSettling(double now);
    void ReadDrag(double now, View view);
};
