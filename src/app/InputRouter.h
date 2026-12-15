#pragma once
#include <array>
#include <cstdint>
#include <mutex>

// The window thread supplies key transitions. The renderer publishes value
// snapshots and is the only consumer allowed to mutate application state.
namespace Input
{
    enum class Action
    {
        Settings,
        Panel,
        Guide,
        Done,
        Back,
        Copy,
        Cycle,
        Slot1,
        Slot2,
        Slot3,
        Reannounce,
        Markers,
        Trail,
        Count,
        Close,
        Assign
    };
    using Combo = std::array<char, 64>;
    bool Assigned(const char *text);
    bool Equal(const char *a, const char *b);
    bool Format(int vk, bool ctrl, bool shift, bool alt, Combo &out);
    struct Policy
    {
        std::array<Combo, static_cast<size_t>(Action::Count)> keys{};
        unsigned closeOwner = 0, captureOwner = 0;
        bool typing = false, popup = false, probe = false;
    };
    struct Command
    {
        Action action;
        unsigned owner = 0;
        Combo combo{};
    };
    struct Batch
    {
        std::array<Command, 64> commands{};
        size_t count = 0;
        bool reset = false;
    };
    struct Stats
    {
        unsigned keys = 0, accepted = 0, consumed = 0, delivered = 0, dropped = 0;
        unsigned downs = 0, ups = 0, characters = 0;
    };
    class Router
    {
    public:
        void Publish(const Policy &snapshot);
        bool Press(int vk, bool ctrl, bool shift, bool alt, bool repeat);
        bool Tray();
        void NoteMouse(bool down);
        void NoteCharacter();
        void Reset();
        Batch Take();
        Stats Inspect();

    private:
        bool Queue(Command command);
        std::mutex mutex;
        Policy policy;
        Batch pending;
        Stats stats;
        int consumedKey = 0;
    };
}
