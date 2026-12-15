#include "MapAssist.h"
#include <algorithm>

namespace
{
    constexpr double kTimeout = 3.0;
    constexpr double kStableSeconds = 0.20;
    constexpr double kReadbackSeconds = 0.22;
    constexpr double kConfirmSeconds = 0.18;
    constexpr float kCenterTolerancePx = 32.f;
    constexpr float kMovementPx = 1.f;
    constexpr float kAssistPanSafety = 0.70f; // aim ~70% of remaining error per drag -> undershoot, monotonic, no oscillation
    constexpr float kAssistGainSmoothing = 0.35f;
    constexpr float kAssistMinGain = 0.04f; // low floor so gain can compensate GW2's high map-drag sensitivity (~8x observed)
    constexpr float kAssistMaxGain = 1.20f;
    constexpr float kAssistFineGainScale = 0.82f;
    constexpr float kAssistProbeDrag = 44.f;

    static void UpdateMeasuredPanGain(float requested, float actual, float &gain, bool &calibrated)
    {
        if (std::fabs(requested) < 24.f || std::fabs(actual) < 2.f || requested * actual <= 0.f)
            return;
        const float effectiveness = std::fabs(actual / requested);
        if (effectiveness < 0.04f || effectiveness > 30.f)
            return; // accept GW2's high drag sensitivity so the gain can damp it

        const float measuredGain = std::clamp(kAssistPanSafety / effectiveness, kAssistMinGain, kAssistMaxGain);
        // SNAP to the first valid measurement (full weight) so the very next drag is correctly sized -- a slow
        // EMA from the default left the early drags 4-6x too large, which is what flung the map up and down.
        // EMA only smooths refinements after that first calibration.
        const float w = calibrated ? kAssistGainSmoothing : 1.0f;
        gain = std::clamp(gain * (1.f - w) + measuredGain * w, kAssistMinGain, kAssistMaxGain);
        calibrated = true;
    }
}

void MapAssistTarget::Advance(Phase next, double now, double delay, const char *reason)
{
    phase = next;
    if (next == Phase::RecenterReadback)
        InvalidateView();
    nextPanTime = now + delay;
    if (!awaitingResponse)
        expires = now + kTimeout;
    panStatus = reason;
}

// A replacement request can arrive between sending the toggle and seeing
// MapOpen. Keep waiting for the same opening without toggling the map shut.
bool MapAssistTarget::Start(double now, bool open, bool alreadyOpening, bool recenter, bool autoClick)
{
    probe = recenter ? Probe::Pending : Probe::Off;
    clickArmed = autoClick && mode == MapAssistMode::Travel && waypointKnown && !waypointStepId.empty();
    waypointClickStatus = mode == MapAssistMode::ShowOnly ? "show only" : clickArmed ? "armed"
                                                                                     : "manual";
    awaitingResponse = false;
    Advance(open ? Phase::Pan : Phase::Opening, now, 0.04, open ? "queued" : "opening");
    if (open && alreadyOpening)
        BeginSettling(now);
    return !open && !alreadyOpening;
}

void MapAssistTarget::BeginSettling(double now)
{
    Advance(Phase::Settling, now, 0, "settling");
    awaitingResponse = true;
    stableSamples = 0;
}

void MapAssistTarget::Observe(double now, bool enabled, bool open, uint32_t currentMap,
                              const std::string &currentChar, bool completed, bool live)
{
    if (!Active())
        return;
    if (!enabled || mapId != currentMap || character != currentChar || (completed && !stepConfirmedAtStart) ||
        (!open && phase != Phase::Opening) || (phase == Phase::Opening && now >= expires) ||
        (!live && !AwaitingMap(now)))
    {
        *this = {};
        return;
    }
    if (phase == Phase::Opening && open)
        BeginSettling(now);
    if (!live)
        InvalidateView();
    if (Assisting() && now >= expires)
        Manual(awaitingResponse ? "map not responding" : "timed out");
}

bool MapAssistTarget::UpdateView(double now, View view)
{
    if (!Assisting() || phase == Phase::Opening || now >= expires)
        return false;
    if (!std::isfinite(view.x) || !std::isfinite(view.y) || !std::isfinite(view.scale) || view.scale <= 0)
    {
        InvalidateView();
        return false;
    }
    if (phase == Phase::Readback)
    {
        if (now < nextPanTime || view.tick == baseline.tick)
            return false;
        ReadDrag(now, view);
        if (!Assisting())
            return false;
    }
    if (!awaitingResponse || phase == Phase::RecenterReadback)
        return true;

    // Compare to the start of the window so slow accumulated drift is
    // detected even when each individual frame moves less than a pixel.
    if (stableSamples && lastTick == view.tick)
        return false;
    lastTick = view.tick;
    if (!stableSamples || view.scale != baseline.scale ||
        std::hypot(view.x - baseline.x, view.y - baseline.y) > kMovementPx * view.scale)
    {
        BeginSettling(now);
        baseline = view;
        stableSince = now;
    }
    if (++stableSamples < 3 || now - stableSince < kStableSeconds)
        return false;
    if (phase == Phase::Settling)
        Advance(Phase::Pan, now, 0, "map stable");
    return true;
}

bool MapAssistTarget::ShouldDrag(double now, float distancePx)
{
    if ((phase != Phase::Pan && phase != Phase::Confirm) || now < nextPanTime)
        return false;
    if (distancePx <= kCenterTolerancePx)
    {
        if (phase == Phase::Confirm)
            Center(now, "centered");
        else
            Advance(Phase::Confirm, now, kConfirmSeconds, "confirming");
        return false;
    }
    if (phase == Phase::Confirm)
        phase = Phase::Pan;
    if (fineAttempts >= MaxFineAttempts && distancePx <= CloseEnoughPx)
    {
        Center(now, "close enough");
        return false;
    }
    return true;
}

MapAssistTarget::Drag MapAssistTarget::PlanDrag(float dx, float dy, bool fine, float limit) const
{
    if (limit < MinDragPx)
        return {};
    // No full-sized drags until the first small drag moves the opening map.
    if (awaitingResponse)
        limit = std::min(limit, kAssistProbeDrag);
    if (!fine && panAttempts == 0)
    {
        const float factor = std::min(limit, kAssistProbeDrag) / std::max(1.f, std::hypot(dx, dy));
        return {dx * factor, dy * factor};
    }
    const auto gain = [fine](float g)
    {
        return fine ? std::clamp(g * kAssistFineGainScale, kAssistMinGain, kAssistMaxGain)
                    : std::clamp(g, kAssistMinGain, kAssistMaxGain);
    };
    dx *= gain(panGainX);
    dy *= gain(panGainY);
    // A damped correction just outside the center tolerance can be smaller
    // than a safe drag. Leave room for both endpoints rounding to pixels.
    const float length = std::hypot(dx, dy);
    if (length <= 0)
        return {};
    const float minimum = std::min(limit, MinDragPx + 1.5f);
    const float factor = std::clamp(length, minimum, limit) / length;
    return {dx * factor, dy * factor};
}

void MapAssistTarget::DragSent(double now, View view, Drag drag, bool fine)
{
    baseline = view;
    lastRequestedX = drag.x;
    lastRequestedY = drag.y;
    pendingFine = fine;
    if (awaitingResponse)
        ++openingChecks;
    Advance(Phase::Readback, now, kReadbackSeconds, awaitingResponse ? "checking map response" : "drag sent");
}

void MapAssistTarget::ReadDrag(double now, View view)
{
    lastMovedX = (view.x - baseline.x) / view.scale;
    lastMovedY = (view.y - baseline.y) / view.scale;
    const float moved = std::hypot(lastMovedX, lastMovedY);
    const float requested = std::hypot(lastRequestedX, lastRequestedY);
    if (awaitingResponse)
    {
        // A successful SendInput only confirms delivery to Windows. GW2 can
        // report a stationary center throughout the opening animation.
        const float along = lastMovedX * lastRequestedX + lastMovedY * lastRequestedY;
        if (view.scale != baseline.scale || along <= kMovementPx * requested)
        {
            BeginSettling(now);
            return;
        }
        awaitingResponse = false;
    }

    ++panAttempts;
    if (pendingFine)
        ++fineAttempts;
    const bool zero = requested >= 10.f && moved <= kMovementPx;
    if (zero)
    {
        ++zeroMoveReadbacks;
        ++consecutiveZeroMoveReadbacks;
    }
    else
        consecutiveZeroMoveReadbacks = 0;
    UpdateMeasuredPanGain(lastRequestedX, lastMovedX, panGainX, panCalX);
    UpdateMeasuredPanGain(lastRequestedY, lastMovedY, panGainY, panCalY);

    // Convergence is measured once per acknowledged pan, never per frame.
    const float error = std::hypot(cx - view.x, cy - view.y);
    if (lastErrorLen < 0.f || error < lastErrorLen - 8.f)
        divergeReadbacks = 0;
    else
        ++divergeReadbacks;
    lastErrorLen = error;
    Advance(Phase::Pan, now, 0, zero ? "zero move" : "readback");
    if (divergeReadbacks >= 3 || consecutiveZeroMoveReadbacks >= 3)
        Manual("lost target");
}
