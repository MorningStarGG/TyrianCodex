#pragma once

#include <condition_variable>
#include <mutex>

// Owns admission for one loaded DLL. The callbacks themselves outlive App.
// No Nexus calls, rendering or worker joins while holding this mutex.
class AddonLifecycle
{
public:
    enum class Phase
    {
        Starting,
        Running,
        Failed,
        Stopping,
        Stopped
    };
    struct Status
    {
        Phase phase;
        unsigned active;
        bool exiting;
    };

    class Callback
    {
        AddonLifecycle *owner;

    public:
        explicit Callback(AddonLifecycle &life) : owner(life.Enter() ? &life : nullptr) {}
        Callback(const Callback &) = delete;
        Callback &operator=(const Callback &) = delete;
        explicit operator bool() const { return owner != nullptr; }
        ~Callback()
        {
            if (owner)
                owner->Leave();
        }
    };

    bool Start()
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (phase != Phase::Stopped)
            return false;
        phase = Phase::Starting;
        exiting = false;
        cleanup = Cleanup::Idle;
        return true;
    }

    void Ready(bool success = true)
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (phase == Phase::Starting)
            phase = success ? Phase::Running : Phase::Failed;
        changed.notify_all();
    }

    Status Inspect()
    {
        std::lock_guard<std::mutex> lock(mutex);
        return {phase, active, exiting};
    }

    bool Stop(bool *wasRunning = nullptr)
    {
        std::unique_lock<std::mutex> lock(mutex);
        changed.wait(lock, [&]
                     { return phase != Phase::Starting; });
        if (phase == Phase::Stopping)
        {
            changed.wait(lock, [&]
                         { return phase != Phase::Stopping; });
            return false;
        }
        if (phase != Phase::Running && phase != Phase::Failed)
            return false;
        if (wasRunning)
            *wasRunning = phase == Phase::Running;
        phase = Phase::Stopping;
        return true;
    }

    void Drain()
    {
        std::unique_lock<std::mutex> lock(mutex);
        changed.wait(lock, [&]
                     { return active == 0; });
    }

    // WM_DESTROY precedes Nexus shutting off Present. Wake even a suspended hot unload.
    void WindowDestroyed()
    {
        std::lock_guard<std::mutex> lock(mutex);
        exiting = true;
        changed.notify_all();
    }

    bool AwaitRenderCleanup()
    {
        std::unique_lock<std::mutex> lock(mutex);
        cleanup = Cleanup::Requested;
        // WM_DESTROY can cancel a pending request, never a callback that
        // already owns the resources. Wait for its acknowledgement in full.
        changed.wait(lock, [&]
                     { return cleanup == Cleanup::Done || (exiting && cleanup == Cleanup::Requested); });
        return cleanup == Cleanup::Done;
    }

    bool TakeCleanup()
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (cleanup != Cleanup::Requested || exiting)
            return false;
        cleanup = Cleanup::Executing;
        return true;
    }

    void Acknowledge()
    {
        std::lock_guard<std::mutex> lock(mutex);
        cleanup = Cleanup::Done;
        changed.notify_all();
    }

    void Finish()
    {
        std::lock_guard<std::mutex> lock(mutex);
        phase = Phase::Stopped;
        changed.notify_all();
    }

private:
    bool Enter()
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (phase != Phase::Running || exiting)
            return false;
        ++active;
        return true;
    }
    void Leave()
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (--active == 0 && phase == Phase::Stopping)
            changed.notify_all();
    }
    std::mutex mutex;
    std::condition_variable changed;
    Phase phase = Phase::Stopped;
    unsigned active = 0;
    enum class Cleanup
    {
        Idle,
        Requested,
        Executing,
        Done
    };
    Cleanup cleanup = Cleanup::Idle;
    bool exiting = false;
};
