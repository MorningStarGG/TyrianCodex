#include "Shared.h"
#include "render/RenderResources.h"
#include "ui/Effect.h"
#include "util/OwnedTex.h"
#include "util/Textures.h"
#include <backends/imgui_impl_dx11.h>
#include <d3d11_1.h>
#include <wrl/client.h>
#include <cstdio>
#include <cstdlib>
#include <set>
#include <thread>

using Microsoft::WRL::ComPtr;
#define CHECK(expr)                                                        \
    do                                                                     \
    {                                                                      \
        if (!(expr))                                                       \
        {                                                                  \
            std::fprintf(stderr, "Failed line %d: %s\n", __LINE__, #expr); \
            std::abort();                                                  \
        }                                                                  \
    } while (false)

AddonAPI_t *APIDefs = nullptr;
namespace Tex
{
    const Texture_t *GetLocalOrAsset(const char *, uint32_t) { return OwnedTex::Get("test"); }
}

// One opaque white TGA pixel. Exercise real decode, upload and deferred eviction.
static const unsigned char image[] = {
    0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 1, 0, 32, 8, 255, 255, 255, 255};

static void RunDevice(unsigned generation)
{
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> ctx;
    CHECK(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_SINGLETHREADED,
                                      nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &ctx)));
    CHECK(ImGui_ImplDX11_Init(device.Get(), ctx.Get()));
    ImGui_ImplDX11_NewFrame();
    CHECK(RenderResources::BeginFrame());
    CHECK(RenderResources::Device() == device.Get() && RenderResources::Inspect().generation == generation);
    CHECK(!OwnedTex::Has("test") && !RenderResources::Bind(nullptr));
    auto *view = static_cast<ID3D11ShaderResourceView *>(ImGui::GetIO().Fonts->TexID);
    std::thread worker([view]
                       {
                           OwnedTex::SubmitEncoded("test", image, sizeof(image), true);
                           CHECK(!RenderResources::Shutdown());
                           CHECK(!RenderResources::Bind(view)); // renderer rejects a different owner
                       });
    worker.join();
    CHECK(OwnedTex::Mem().pending == 1);
    OwnedTex::Tick(1);
    const auto *texture = OwnedTex::Get("test");
    CHECK(texture && texture->Resource);

    D3D11_TEXTURE2D_DESC td{};
    td.Width = td.Height = 64;
    td.ArraySize = td.MipLevels = td.SampleDesc.Count = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.BindFlags = D3D11_BIND_RENDER_TARGET;
    ComPtr<ID3D11Texture2D> target;
    ComPtr<ID3D11RenderTargetView> rtv;
    CHECK(SUCCEEDED(device->CreateTexture2D(&td, nullptr, &target)));
    CHECK(SUCCEEDED(device->CreateRenderTargetView(target.Get(), nullptr, &rtv)));
    ctx->OMSetRenderTargets(1, rtv.GetAddressOf(), nullptr);
    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = 1024;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    ComPtr<ID3D11Buffer> sentinel;
    CHECK(SUCCEEDED(device->CreateBuffer(&bd, nullptr, &sentinel)));
    auto *atlas = static_cast<ID3D11ShaderResourceView *>(ImGui::GetIO().Fonts->TexID);
    ctx->PSSetShaderResources(1, 1, &atlas);
    ComPtr<ID3D11DeviceContext1> ranged;
    const UINT offset = 16, length = 32;
    if (SUCCEEDED(ctx.As(&ranged)))
        ranged->PSSetConstantBuffers1(0, 1, sentinel.GetAddressOf(), &offset, &length);
    else
        ctx->PSSetConstantBuffers(0, 1, sentinel.GetAddressOf());

    ImGui::NewFrame();
    auto *dl = ImGui::GetForegroundDrawList();
    const ImVec2 lo(0, 0), hi(32, 32);
    CHECK(Fx::ZoneSheenReady() && Fx::DissolveReady() && Fx::BurnReady());
    for (int i = 0; i < 512; ++i)
        Fx::ScrollingHighlight(dl, lo, hi, .5f);
    Fx::ZoneSheen(dl, lo, hi, .5f, .5f, 1.f, .05f);
    Fx::Dissolve(dl, atlas, lo, hi, lo, ImVec2(1, 1), .5f, IM_COL32_WHITE, IM_COL32_WHITE, .5f, 1.f);
    Fx::DissolveGlyph(dl, atlas, lo, hi, lo, ImVec2(1, 1), IM_COL32_WHITE, .5f, 1, 1, ImVec4(0, 0, 1, 1));
    const float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    Fx::TrailVert verts[3]{};
    for (int i = 0; i < 2; ++i)
    {
        verts[0].x = float(i);
        Fx::DrawTrail3D(dl, verts, 3, identity, texture->Resource, 0, 0, 0, false);
    }
    std::set<void *> payloads;
    for (const auto &cmd : dl->CmdBuffer)
        if (cmd.UserCallbackData)
            CHECK(payloads.insert(cmd.UserCallbackData).second);
    CHECK(payloads.size() == 517);
    OwnedTex::Evict("test");
    CHECK(!OwnedTex::Has("test") && OwnedTex::Mem().retiring == 1 && texture->Resource);
    ImGui::Render();
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    ComPtr<ID3D11Buffer> actual;
    ComPtr<ID3D11ShaderResourceView> actualView;
    if (ranged)
    {
        UINT first = 0, count = 0;
        ranged->PSGetConstantBuffers1(0, 1, &actual, &first, &count);
        CHECK(first == offset && count == length);
    }
    else
        ctx->PSGetConstantBuffers(0, 1, &actual);
    ctx->PSGetShaderResources(1, 1, &actualView);
    CHECK(actual.Get() == sentinel.Get() && actualView.Get() == atlas);
    RenderResources::EndFrame();
    CHECK(OwnedTex::Mem().retiring == 0);
    CHECK(OwnedTex::CreateNow("test", image, sizeof(image), true));
    ctx->ClearState();
    ImGui_ImplDX11_Shutdown();
}

int main()
{
    ImGui::CreateContext();
    auto &io = ImGui::GetIO();
    io.IniFilename = io.LogFilename = nullptr;
    io.DisplaySize = ImVec2(64, 64);
    CHECK(!RenderResources::BeginFrame());
    RunDevice(1);
    RunDevice(2);
    CHECK(RenderResources::Shutdown());
    CHECK(!OwnedTex::Ready() && !OwnedTex::Has("test"));
    ImGui::DestroyContext();
}
