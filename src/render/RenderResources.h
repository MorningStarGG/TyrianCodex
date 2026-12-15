#pragma once

struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11ShaderResourceView;

namespace RenderResources
{
    // The DX11 backend's font SRV belongs to the renderer's current device.
    // Never keep the SRV itself across atlas rebuilds.
    bool BeginFrame();
    bool Bind(ID3D11ShaderResourceView *rendererView);
    void EndFrame();
    // Only the serialized render and post-render entry points may follow
    // the host onto a different thread, and only on a multithreaded device.
    bool Shutdown();
    ID3D11Device *Device();
    ID3D11DeviceContext *Context();
    struct Status
    {
        unsigned thread, flags, generation;
    };
    Status Inspect();
}
