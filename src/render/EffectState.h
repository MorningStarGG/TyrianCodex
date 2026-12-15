#pragma once

#include "util/Win32.h"
#include <d3d11_1.h>
#include <cassert>

// ImGui 1.80 restores its own pipeline, including PS t0 and sampler 0.
// Codex also changes PS b0 and t1. Preserve those at draw execution time.
class EffectState
{
public:
    void Save(ID3D11DeviceContext *context)
    {
        assert(!saved);
        saved = true;
        ID3D11DeviceContext1 *ranged = nullptr;
        if (SUCCEEDED(context->QueryInterface(IID_PPV_ARGS(&ranged))))
        {
            ranged->PSGetConstantBuffers1(0, 1, &constant, &offset, &count);
            ranged->Release();
        }
        else
            context->PSGetConstantBuffers(0, 1, &constant);
        context->PSGetShaderResources(1, 1, &view);
    }

    void Restore(ID3D11DeviceContext *context)
    {
        if (!saved)
            return;
        ID3D11DeviceContext1 *ranged = nullptr;
        if (constant && count && SUCCEEDED(context->QueryInterface(IID_PPV_ARGS(&ranged))))
        {
            ranged->PSSetConstantBuffers1(0, 1, &constant, &offset, &count);
            ranged->Release();
        }
        else
            context->PSSetConstantBuffers(0, 1, &constant);
        context->PSSetShaderResources(1, 1, &view);
        if (constant)
            constant->Release();
        if (view)
            view->Release();
        *this = {};
    }

private:
    ID3D11Buffer *constant = nullptr;
    ID3D11ShaderResourceView *view = nullptr;
    UINT offset = 0, count = 0;
    bool saved = false;
};
