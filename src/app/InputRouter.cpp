#include "app/InputRouter.h"
#include "util/Win32.h"
#include <cstdio>
#include <cstring>
#include <cctype>

static bool IsExplicitlyUnbound(const char *combo)
{
    return combo && std::strcmp(combo, "(null)") == 0;
}

static bool IsUntouchedBind(const char *combo)
{
    return !combo || !combo[0] || std::strcmp(combo, "Not set") == 0;
}

bool Input::Assigned(const char *combo)
{
    return combo && combo[0] && !IsUntouchedBind(combo) && !IsExplicitlyUnbound(combo);
}

static bool KeyName(int vk, char *out, size_t outSize)
{
    if (!out || outSize == 0)
        return false;
    out[0] = '\0';
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9'))
    {
        std::snprintf(out, outSize, "%c", (char)vk);
        return true;
    }
    if (vk >= VK_F1 && vk <= VK_F24)
    {
        std::snprintf(out, outSize, "F%d", vk - VK_F1 + 1);
        return true;
    }
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9)
    {
        std::snprintf(out, outSize, "NUM %d", vk - VK_NUMPAD0);
        return true;
    }

    const char *name = nullptr;
    switch (vk)
    {
    case VK_SPACE:
        name = "SPACE";
        break;
    case VK_RETURN:
        name = "ENTER";
        break;
    case VK_TAB:
        name = "TAB";
        break;
    case VK_BACK:
        name = "BACKSPACE";
        break;
    case VK_INSERT:
        name = "INSERT";
        break;
    case VK_DELETE:
        name = "DELETE";
        break;
    case VK_HOME:
        name = "HOME";
        break;
    case VK_END:
        name = "END";
        break;
    case VK_PRIOR:
        name = "PAGEUP";
        break;
    case VK_NEXT:
        name = "PAGEDOWN";
        break;
    case VK_UP:
        name = "UP";
        break;
    case VK_DOWN:
        name = "DOWN";
        break;
    case VK_LEFT:
        name = "LEFT";
        break;
    case VK_RIGHT:
        name = "RIGHT";
        break;
    case VK_ADD:
        name = "NUM +";
        break;
    case VK_SUBTRACT:
        name = "NUM -";
        break;
    case VK_MULTIPLY:
        name = "NUM *";
        break;
    case VK_DIVIDE:
        name = "NUM /";
        break;
    case VK_DECIMAL:
        name = "NUM .";
        break;
    case VK_OEM_1:
        name = ";";
        break;
    case VK_OEM_PLUS:
        name = "=";
        break;
    case VK_OEM_COMMA:
        name = ",";
        break;
    case VK_OEM_MINUS:
        name = "-";
        break;
    case VK_OEM_PERIOD:
        name = ".";
        break;
    case VK_OEM_2:
        name = "/";
        break;
    case VK_OEM_3:
        name = "`";
        break;
    case VK_OEM_4:
        name = "[";
        break;
    case VK_OEM_5:
        name = "\\";
        break;
    case VK_OEM_6:
        name = "]";
        break;
    case VK_OEM_7:
        name = "'";
        break;
    default:
        break;
    }
    if (name)
    {
        std::snprintf(out, outSize, "%s", name);
        return true;
    }

    char fallback[32] = {};
    const UINT sc = MapVirtualKeyA((UINT)vk, MAPVK_VK_TO_VSC);
    if (sc == 0 || GetKeyNameTextA((LONG)(sc << 16), fallback, sizeof(fallback)) <= 0)
        return false;
    for (char &c : fallback)
        c = (char)std::toupper((unsigned char)c);
    std::snprintf(out, outSize, "%s", fallback);
    return out[0] != '\0';
}

static bool IsModifierOrMouse(int vk)
{
    switch (vk)
    {
    case VK_CONTROL:
    case VK_SHIFT:
    case VK_MENU:
    case VK_LCONTROL:
    case VK_RCONTROL:
    case VK_LSHIFT:
    case VK_RSHIFT:
    case VK_LMENU:
    case VK_RMENU:
    case VK_LBUTTON:
    case VK_RBUTTON:
    case VK_MBUTTON:
    case VK_XBUTTON1:
    case VK_XBUTTON2:
        return true;
    default:
        return false;
    }
}

bool Input::Format(int vk, bool ctrl, bool shift, bool alt, Combo &combo)
{
    char *out = combo.data();
    const size_t outSize = combo.size();
    out[0] = 0;
    if (vk == VK_ESCAPE || IsModifierOrMouse(vk))
        return false;

    char keyName[32] = {};
    if (!KeyName(vk, keyName, sizeof(keyName)))
        return false;
    std::snprintf(out, outSize, "%s%s%s%s",
                  ctrl ? "CTRL+" : "", shift ? "SHIFT+" : "", alt ? "ALT+" : "", keyName);
    return out[0] != '\0';
}

bool Input::Equal(const char *a, const char *b)
{
    return Assigned(a) && Assigned(b) && _stricmp(a, b) == 0;
}

void Input::Router::Publish(const Policy &snapshot)
{
    std::lock_guard<std::mutex> lock(mutex);
    // A focus-loss message may have arrived after Take() on this frame.
    if (pending.reset)
        return;
    policy = snapshot;
    // Keep counters monotonic across probe toggles. The readout stores a reset baseline.
}

bool Input::Router::Queue(Command command)
{
    if (pending.count == pending.commands.size())
    {
        if (policy.probe)
            ++stats.dropped;
        return false;
    }
    pending.commands[pending.count++] = command;
    if (policy.probe)
        ++stats.accepted;
    return true;
}

bool Input::Router::Press(int vk, bool ctrl, bool shift, bool alt, bool repeat)
{
    std::lock_guard<std::mutex> lock(mutex);
    if (policy.probe)
        ++stats.keys;
    if (policy.typing || policy.popup)
    {
        consumedKey = 0;
        return false;
    }
    if (repeat)
        return consumedKey != 0 && vk == consumedKey;
    consumedKey = 0;
    Command cmd{Action::Assign, policy.captureOwner};
    if (vk == VK_ESCAPE)
    {
        if (!cmd.owner)
        {
            if (!policy.closeOwner)
                return false;
            cmd = {Action::Close, policy.closeOwner};
        }
    }
    else
    {
        if (!Format(vk, ctrl, shift, alt, cmd.combo))
            return false;
        if (!cmd.owner)
        {
            size_t i = 0;
            while (i < policy.keys.size() && !Equal(policy.keys[i].data(), cmd.combo.data()))
                ++i;
            if (i == policy.keys.size())
                return false;
            cmd.action = static_cast<Action>(i);
        }
    }
    if (!Queue(cmd))
        return false;
    if (cmd.action == Action::Assign)
        policy.captureOwner = 0;
    if (cmd.action == Action::Close)
        policy.closeOwner = 0;
    if (policy.probe)
        ++stats.consumed;
    consumedKey = vk;
    return true;
}

bool Input::Router::Tray()
{
    std::lock_guard<std::mutex> lock(mutex);
    return Queue({Action::Panel});
}

void Input::Router::NoteMouse(bool down)
{
    std::lock_guard<std::mutex> lock(mutex);
    if (policy.probe)
        ++(down ? stats.downs : stats.ups);
}

void Input::Router::NoteCharacter()
{
    std::lock_guard<std::mutex> lock(mutex);
    if (policy.probe)
        ++stats.characters;
}

void Input::Router::Reset()
{
    std::lock_guard<std::mutex> lock(mutex);
    if (policy.probe)
        stats.dropped += static_cast<unsigned>(pending.count);
    policy = {};
    consumedKey = 0;
    pending.count = 0;
    pending.reset = true;
}

Input::Batch Input::Router::Take()
{
    std::lock_guard<std::mutex> lock(mutex);
    Batch batch = pending;
    if (policy.probe)
        stats.delivered += static_cast<unsigned>(batch.count);
    pending.count = 0;
    pending.reset = false;
    return batch;
}

Input::Stats Input::Router::Inspect()
{
    std::lock_guard<std::mutex> lock(mutex);
    return stats;
}
