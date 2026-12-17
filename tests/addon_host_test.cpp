// Exercise the shipped DLL, including its workers, callback table and DllMain.
// The stand-in for Nexus never dispatches a saved pointer after FreeLibrary.
#include "Shared.h"
#include "Version.h"
#include <imgui.h>
#include <imgui_internal.h>
#include <backends/imgui_impl_dx11.h>
#include <d3d11.h>
#include <wrl/client.h>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <nlohmann/json.hpp>
#include <mutex>
#include <string>
#include <thread>

#define CHECK(expr)                                                        \
    do                                                                     \
    {                                                                      \
        if (!(expr))                                                       \
        {                                                                  \
            std::fprintf(stderr, "Failed line %d: %s\n", __LINE__, #expr); \
            std::abort();                                                  \
        }                                                                  \
    } while (false)

namespace fs = std::filesystem;
using Microsoft::WRL::ComPtr;
namespace
{
    std::string root;
    NexusLinkData_t nexus{};
    std::mutex ui;
    GUI_RENDER render, post, menu;
    std::atomic<INPUTBINDS_PROCESS> tray;
    std::atomic<WNDPROC_CALLBACK> wnd;
    std::map<std::string, FONTS_RECEIVECALLBACK> fonts;
    DWORD owner;
    bool shortcut, failMenu, rolledBack;
    std::atomic<bool> stopping, done;
    constexpr char bridge[] = "TC_TOGGLE_PANEL_QA";

    AddonAPI_t Host()
    {
        AddonAPI_t api{};
        api.ImguiContext = ImGui::GetCurrentContext();
        api.ImguiMalloc = reinterpret_cast<void *>(+[](size_t n, void *)
                                                   { return std::malloc(n); });
        api.ImguiFree = reinterpret_cast<void *>(+[](void *p, void *)
                                                 { std::free(p); });
        api.Paths_GetAddonDirectory = [](const char *)
        { return root.c_str(); };
        api.DataLink_Get = [](const char *id) -> void *
        {
            return std::strcmp(id, DL_NEXUS_LINK) == 0 ? &nexus : nullptr;
        };
        api.Log = [](ELogLevel level, const char *, const char *message)
        {
            if (level == LOGL_CRITICAL && failMenu && std::strstr(message, "Startup failed"))
            {
                rolledBack = true;
                return;
            }
            if (level == LOGL_CRITICAL)
            {
                std::fprintf(stderr, "%s\n", message);
                std::abort();
            }
        };
        api.GUI_Register = [](ERenderType type, GUI_RENDER cb)
        {
            std::lock_guard<std::mutex> lock(ui);
            CHECK(type == RT_Render || type == RT_PostRender);
            auto &slot = type == RT_Render ? render : post;
            CHECK(cb && !slot);
            slot = cb;
        };
        api.GUI_Deregister = [](GUI_RENDER cb)
        {
            std::lock_guard<std::mutex> lock(ui);
            CHECK(cb && (cb == render || cb == post));
            if (cb == render)
            {
                render = nullptr;
                stopping = true;
            }
            else
            {
                CHECK(!render);
                post = nullptr;
            }
        };
        api.WndProc_Register = [](WNDPROC_CALLBACK cb)
        { CHECK(!wnd.exchange(cb)); };
        api.WndProc_Deregister = [](WNDPROC_CALLBACK cb)
        { CHECK(wnd.exchange(nullptr) == cb); };
        api.InputBinds_RegisterWithString = [](const char *id, INPUTBINDS_PROCESS cb, const char *)
        {
            CHECK(!std::strcmp(id, bridge) && !tray.exchange(cb));
        };
        api.InputBinds_Deregister = [](const char *id)
        {
            CHECK(!std::strcmp(id, bridge) && tray.exchange(nullptr));
        };
        api.QuickAccess_Add = [](const char *, const char *, const char *, const char *key, const char *)
        {
            CHECK(!shortcut && !std::strcmp(key, bridge));
            shortcut = true;
        };
        api.QuickAccess_Remove = [](const char *)
        { CHECK(shortcut); shortcut = false; };
        api.QuickAccess_AddContextMenu = [](const char *, const char *, GUI_RENDER cb)
        {
            CHECK(!menu);
            if (failMenu)
                throw 1; // simulate interrupted registration after workers and tray bind started
            menu = cb;
        };
        api.QuickAccess_RemoveContextMenu = [](const char *)
        { CHECK(menu); menu = nullptr; };
        api.Textures_GetOrCreateFromFile = [](const char *, const char *) -> Texture_t *
        { return nullptr; };
        api.Fonts_AddFromFile = [](const char *id, float, const char *, FONTS_RECEIVECALLBACK cb, void *)
        {
            CHECK(owner == GetCurrentThreadId() && fonts.emplace(id, cb).second);
        };
        api.Fonts_Release = [](const char *id, FONTS_RECEIVECALLBACK cb)
        {
            CHECK(owner == GetCurrentThreadId() && fonts.at(id) == cb);
            fonts.erase(id);
        };
        return api;
    }

    void Frame()
    {
        ImGui_ImplDX11_NewFrame();
        ImGui::NewFrame();
        render();
        ImGui::Render();
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        post();
    }

    float expectedHeight = 777.f;
    void ResizeDashboard()
    {
        // Exercise the real handle, scroll child and grip at 60%, without moving the system cursor.
        auto &io = ImGui::GetIO();
        auto *handle = ImGui::FindWindowByName("##tcDashHandle");
        CHECK(handle && handle->Active);
        io.MousePos = handle->Rect().GetCenter();
        Frame();
        io.MouseDown[0] = true;
        Frame();
        io.MouseDown[0] = false;
        for (int i = 0; i < 12; ++i)
            Frame();
        auto *panel = ImGui::FindWindowByName("##tcDashPanel");
        CHECK(panel && panel->Active && panel->Size.y == 466.f);
        const auto corner = panel->Rect().Max;
        // Hover in the window padding. The grip must reach the actual corner.
        io.MousePos = {corner.x - 1.f, corner.y - 1.f};
        Frame();
        CHECK(ImGui::GetMouseCursor() == ImGuiMouseCursor_ResizeNWSE);
        io.MousePos = {corner.x - 10.f, corner.y - 10.f};
        Frame();
        CHECK(ImGui::GetCurrentContext()->HoveredWindow == panel);
        io.MouseDown[0] = true;
        Frame();
        io.MousePos.y -= 30.f;
        Frame();
        io.MouseDown[0] = false;
        Frame();
        CHECK(panel->Size.y == 406.f && panel->Size.x == 360.f);
        expectedHeight = panel->Size.y / .6f;
        io.MousePos = {-FLT_MAX, -FLT_MAX};
    }

    void Run(const char *path, int index)
    {
        auto module = LoadLibraryA(path);
        CHECK(module);
        auto get = reinterpret_cast<AddonDefinition_t *(*)()>(GetProcAddress(module, "GetAddonDef"));
        CHECK(get);
        auto *def = get();
        CHECK(def->APIVersion == NEXUS_API_VERSION);
        auto api = Host();
        nexus.Scaling = 1.f;
        nexus.IsGameplay = true;
        done = stopping = false;
        failMenu = index < 0;
        def->Load(&api);
        if (failMenu)
        {
            failMenu = false;
            CHECK(rolledBack && !render && !post && !menu && !shortcut && !wnd && !tray && fonts.empty());
            def->Unload(); // host may still request unload after Load returns
            CHECK(FreeLibrary(module));
            return;
        }
        CHECK(wnd && tray && render && post && shortcut && menu);
        const auto key = tray.load();
        auto input = wnd.load();
        const bool exitBeforeRender = index % 10 == 9;
        if (exitBeforeRender)
            input(nullptr, WM_DESTROY, 0, 0);
        else
        {
            std::lock_guard<std::mutex> lock(ui);
            Frame();
            auto *bar = ImGui::FindWindowByName("##tcInfoPanel1");
            CHECK(bar && bar->Active && bar->Size.x == 400.f && bar->Size.y < 64.f);
            CHECK(bar->Flags & ImGuiWindowFlags_NoMouseInputs);
            CHECK(bar->DC.ChildWindows.Size == 1);
            CHECK(!(bar->DC.ChildWindows[0]->Flags & ImGuiWindowFlags_NoMouseInputs));
            const auto *passive = ImGui::FindWindowByName("##tcInfoPanel2");
            CHECK(passive && passive->Active && (passive->Flags & ImGuiWindowFlags_NoMouseInputs));
            CHECK(passive->DC.ChildWindows.empty());
            const auto *legacy = ImGui::FindWindowByName("##tcInfoPanel3");
            CHECK(legacy && legacy->Active && !(legacy->Flags & ImGuiWindowFlags_NoMouseInputs));
            if (index == 0)
                ResizeDashboard();
            // Avoid depending on the tester's physical modifier keys.
            if (GetKeyState(VK_CONTROL) >= 0 && GetKeyState(VK_SHIFT) >= 0 && GetKeyState(VK_MENU) >= 0)
                CHECK(input(nullptr, WM_KEYDOWN, VK_F10, 0) == 0);
            CHECK(input(nullptr, WM_CHAR, 'x', 0) == WM_CHAR);
            CHECK(input(nullptr, WM_LBUTTONDOWN, 0, 0) == WM_LBUTTONDOWN);
            CHECK(input(nullptr, WM_LBUTTONUP, 0, 0) == WM_LBUTTONUP);
            CHECK(input(nullptr, WM_KILLFOCUS, 0, 0) == WM_KILLFOCUS);
            CHECK(input(nullptr, WM_KEYDOWN, VK_F10, 0) == WM_KEYDOWN);
            CHECK(fonts.size() == 24);
            for (const auto &f : fonts)
                f.second(f.first.c_str(), nullptr);
            post(); // hidden UI, no Render
        }
        std::thread click([key]
                          {
            for (int j = 0; j < 128; ++j)
            {
                key(bridge, false);
                key(bridge, true);
                std::this_thread::yield();
            } });
        std::thread unload([&]
                           { def->Unload(); done = true; });
        while (!stopping)
            std::this_thread::yield();
        // A host worker retained a handler before deregistration.
        key(bridge, false);
        click.join();
        while (!done)
        {
            {
                std::lock_guard<std::mutex> lock(ui);
                if (post)
                    post();
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        unload.join();
        CHECK(!render && !post && !menu && !shortcut && !wnd && !tray && fonts.empty());
        CHECK(FreeLibrary(module));
        std::ifstream saved(fs::path(root) / "settings.json");
        const auto settings = nlohmann::json::parse(saved);
        CHECK(settings.at("uiScale").get<float>() == .6f);
        CHECK(settings.at("settingsWindowW") == 620 && settings.at("wikiWindowW") == 680);
        CHECK(settings.at("wikiRailW") == 180);
        CHECK(settings.at("wikiInheritScale").get<bool>());
        CHECK(settings.at("wikiContentScale").get<float>() == 1.1f);
        const auto &info = settings.at("infoProfilesByChar").at("default").at("profiles").at(0).at("data");
        CHECK(info.at("infoOverride") == 3);
        const auto &bars = info.at("infoBars");
        CHECK(bars.size() == 5 && bars[1].at("interaction") == 1 && bars[2].at("interaction") == 2);
        CHECK(bars[3].at("interaction") == 0 && bars[4].at("interaction") == 0);
        const auto &panel = settings.at("dashProfilesByChar").at("default").at("profiles").at(0).at("data");
        CHECK(panel.at("dashHeight").get<float>() == expectedHeight && !panel.at("dashAutoHeight").get<bool>());
    }
}

int main(int argc, char **argv)
{
    CHECK(argc >= 2);
    owner = GetCurrentThreadId();
    const auto temp = fs::current_path() / ("host-test-" + std::to_string(GetCurrentProcessId()));
    CHECK(fs::create_directory(temp));
    root = temp.string();
    fs::create_directories(temp / "data/textures/ui");
    std::ofstream(temp / "bootstrap_url.txt") << root;
    std::ofstream(temp / "data/.coreversion") << TC_DATA_VERSION;
    std::ofstream(temp / "settings.json") << R"({
        "onboardedV1":true,"dashEnabled":true,"uiScale":0.6,"wikiInheritScale":true,"wikiContentScale":1.1,
        "settingsWindowW":620,"wikiWindowW":680,"wikiRailW":180,
        "dashProfilesByChar":{"default":{"profiles":[{"name":"Test","data":{"dashHeight":777,"dashAutoHeight":false}}]}},
        "settingsProfilesByChar":{"default":{"profiles":[{"name":"Test","data":{"keyTogglePanel":"F10"}}]}},
        "hudProfilesByChar":{"default":{"profiles":[{"name":"Test","data":{"hudEnabled":false}}]}},
        "infoProfilesByChar":{"default":{"profiles":[{"name":"Test","data":{"infoEnabled":true,"infoOverride":3,"infoBars":[
            {"enabled":false},
            {"enabled":true,"widthPct":50,"interaction":1,"opacity":0,"texts":{"items":[{"key":"fps","zone":0}]}},
            {"enabled":true,"offsetY":60,"interaction":2,"texts":{"items":[{"key":"fps","zone":0}]}},
            {"enabled":true,"offsetY":120,"texts":{"items":[{"key":"fps","zone":0}]}},
            {"enabled":false,"interaction":99}
        ]}}]}}
    })";
    for (const char *file : {"156071.png", "156072.png"})
        std::ofstream(temp / "data/textures/ui" / file) << "local fixture";

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> ctx;
    CHECK(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_SINGLETHREADED,
                                      nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &ctx)));
    ImGui::CreateContext();
    auto &io = ImGui::GetIO();
    io.IniFilename = io.LogFilename = nullptr;
    io.DisplaySize = {800, 600};
    CHECK(ImGui_ImplDX11_Init(device.Get(), ctx.Get()));
    const int cycles = argc >= 3 ? std::atoi(argv[2]) : 10;
    Run(argv[1], -1);
    for (int i = 0; i < cycles; ++i)
        Run(argv[1], i);
    ImGui_ImplDX11_Shutdown();
    ImGui::DestroyContext();
    fs::remove_all(temp);
    std::printf("%d DLL load / unload cycles passed\n", cycles);
}
