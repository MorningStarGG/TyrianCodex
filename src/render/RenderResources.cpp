#include "render/RenderResources.h"
#include "ui/Effect.h"
#include "ui/wiki/WikiQuoteFont.h"
#include "util/OwnedTex.h"
#include "util/Win32.h"
#include <d3d11.h>
#include <imgui.h>
#include <cassert>
#include <cstring>

namespace
{
    // Only the renderer owns COM references. In particular there must be no
    // static COM destructors running under the loader lock on process exit.
    ID3D11Device *device = nullptr;
    ID3D11DeviceContext *context = nullptr;
    RenderResources::Status status{};

    bool Owner()
    {
        return !status.thread || status.thread == GetCurrentThreadId();
    }

    bool OnRendererThread()
    {
        if (Owner())
            return true;
        if (status.flags & D3D11_CREATE_DEVICE_SINGLETHREADED)
            return false;
        status.thread = GetCurrentThreadId();
        return true;
    }
}

ID3D11Device *RenderResources::Device()
{
    assert(Owner());
    return device;
}
ID3D11DeviceContext *RenderResources::Context()
{
    assert(Owner());
    return context;
}
RenderResources::Status RenderResources::Inspect() { return status; }

bool RenderResources::BeginFrame()
{
    if (!OnRendererThread())
        return false;
    const auto &io = ImGui::GetIO();
    if (!io.BackendRendererName || std::strcmp(io.BackendRendererName, "imgui_impl_dx11") || !io.Fonts)
        return false;
    return Bind(static_cast<ID3D11ShaderResourceView *>(io.Fonts->TexID));
}

bool RenderResources::Bind(ID3D11ShaderResourceView *view)
{
    if (!view || !Owner())
        return false;
    ID3D11Device *next = nullptr;
    view->GetDevice(&next);
    if (!next)
        return false;
    if (device == next)
    {
        next->Release();
        return true;
    }
    if (device)
        Shutdown();
    device = next;
    device->GetImmediateContext(&context);
    status = {GetCurrentThreadId(), device->GetCreationFlags(), status.generation + 1};
    return context != nullptr;
}

void RenderResources::EndFrame()
{
    if (!Owner())
        return;
    Fx::EndFrame();
    OwnedTex::EndFrame();
}

bool RenderResources::Shutdown()
{
    if (!OnRendererThread())
        return false;
    EndFrame();
    Fx::Shutdown();
    Wiki::ShutdownQuoteFont();
    OwnedTex::ReleaseAll();
    if (context)
        context->Release();
    if (device)
        device->Release();
    context = nullptr;
    device = nullptr;
    status.thread = status.flags = 0;
    return true;
}
