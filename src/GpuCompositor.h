#pragma once

#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi1_2.h>
#include <dxgi1_3.h>
#include <dcomp.h>
#include <winrt/base.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <vector>

namespace focusglass
{
    namespace detail
    {
        inline void CheckHresult(HRESULT hr, const char* expression)
        {
            if (SUCCEEDED(hr))
                return;

            char code[16]{};
            std::snprintf(code, sizeof(code), "0x%08X", static_cast<unsigned int>(hr));
            throw std::runtime_error(std::string(expression) +
                " failed with HRESULT " + code + ".");
        }
    }

#define FOCUSGLASS_CHECK_HRESULT(expression) \
    ::focusglass::detail::CheckHresult((expression), #expression)

    class GpuCompositor
    {
    public:
        GpuCompositor(ID3D11Device* device, ID3D11DeviceContext* context,
            HWND targetWindow, int outputWidth, int outputHeight)
            : m_outputWidth(outputWidth), m_outputHeight(outputHeight)
        {
            if (!device || !context || !targetWindow || outputWidth <= 0 || outputHeight <= 0)
                throw std::invalid_argument("GPU compositor received invalid initialization parameters.");

            m_device.copy_from(device);
            m_context.copy_from(context);

            CreateShaders();
            CreateSampler();
            CreateConstantBuffers();
            CreateCompositionSwapChain(targetWindow);
            CreateCompositionVisual(targetWindow);
        }

        GpuCompositor(const GpuCompositor&) = delete;
        GpuCompositor& operator=(const GpuCompositor&) = delete;

        void Render(ID3D11Texture2D* capturedFrame, const RECT& monitorBounds,
            const std::vector<RECT>& clearRegions, int blurLevel,
            const std::vector<RECT>& blurRegions = {})
        {
            if (!capturedFrame || clearRegions.empty())
                return;

            EnsureFrameResources(capturedFrame);
            m_context->CopyResource(m_sourceCopy.get(), capturedFrame);
            UpdateBlurKernelConstants(blurLevel);

            DrawPass(m_downsamplePixelShader.get(), m_sourceSrv.get(), m_downsampleTarget.rtv.get(),
                m_blurWidth, m_blurHeight, nullptr, true);

            // Horizontal pass: downsampled source -> horizontal intermediate.
            DrawPass(m_blurPixelShader.get(), m_downsampleTarget.srv.get(), m_horizontalTarget.rtv.get(),
                m_blurWidth, m_blurHeight, m_horizontalBlurConstants.get(), false);

            // Vertical pass: horizontal intermediate -> final blurred texture.
            DrawPass(m_blurPixelShader.get(), m_horizontalTarget.srv.get(), m_blurTarget.rtv.get(),
                m_blurWidth, m_blurHeight, m_verticalBlurConstants.get(), false);

            CompositeConstants composite{};
            composite.outputParams[0] = static_cast<float>(m_outputWidth);
            composite.outputParams[1] = static_cast<float>(m_outputHeight);
            composite.outputParams[2] = 0.93f; // Keep the restrained backdrop brightness from v0.1.x.
            composite.outputParams[3] = 10.0f;  // Rounded foreground cutout corner radius.
            const bool overlapOnly = !blurRegions.empty();
            composite.overlapOnly = overlapOnly ? 1U : 0U;

            if (!clearRegions.empty())
                composite.foregroundRect = ToLocalRect(clearRegions.front(), monitorBounds);

            // shadowParams: vertical offset, Gaussian sigma, opacity, reserved.
            composite.shadowParams[0] = 6.0f;
            composite.shadowParams[1] = 16.0f;
            composite.shadowParams[2] = 0.27f;
            composite.shadowParams[3] = 0.0f;

            if (overlapOnly)
            {
                composite.clearCount = static_cast<UINT>(std::min<size_t>(
                    clearRegions.size(), static_cast<size_t>(kMaxClearRects)));
                for (UINT i = 0; i < composite.clearCount; ++i)
                    composite.clearRects[i] = ToLocalRect(clearRegions[i], monitorBounds);

                composite.blurCount = static_cast<UINT>(std::min<size_t>(
                    blurRegions.size(), static_cast<size_t>(kMaxBlurRects)));
                for (UINT i = 0; i < composite.blurCount; ++i)
                    composite.blurRects[i] = ToLocalRect(blurRegions[i], monitorBounds);
            }
            else
            {
                const size_t availableClearRects = clearRegions.size() > 1 ? clearRegions.size() - 1 : 0;
                composite.clearCount = static_cast<UINT>(std::min<size_t>(
                    availableClearRects, static_cast<size_t>(kMaxFullModeClearRects)));
                for (UINT i = 0; i < composite.clearCount; ++i)
                    composite.clearRects[i] = ToLocalRect(clearRegions[i + 1], monitorBounds);
            }

            m_context->UpdateSubresource(m_compositeConstants.get(), 0, nullptr, &composite, 0, 0);

            // Create each flip-model back-buffer RTV lazily on first use. This
            // avoids per-frame COM object creation while retaining the startup
            // path that avoids bulk RTV allocation on machines with strict drivers.
            const UINT currentBackBufferIndex = m_swapChain3->GetCurrentBackBufferIndex();
            if (currentBackBufferIndex >= static_cast<UINT>(m_swapChainRtvs.size()))
                throw std::runtime_error("The composition swap chain returned an invalid back-buffer index.");

            auto& currentBackBufferRtv = m_swapChainRtvs[currentBackBufferIndex];
            if (!currentBackBufferRtv)
            {
                winrt::com_ptr<ID3D11Texture2D> currentBackBuffer;
                FOCUSGLASS_CHECK_HRESULT(m_swapChain->GetBuffer(
                    currentBackBufferIndex, __uuidof(ID3D11Texture2D), currentBackBuffer.put_void()));
                FOCUSGLASS_CHECK_HRESULT(m_device->CreateRenderTargetView(
                    currentBackBuffer.get(), nullptr, currentBackBufferRtv.put()));
            }
            ID3D11RenderTargetView* target = currentBackBufferRtv.get();
            m_context->OMSetRenderTargets(1, &target, nullptr);
            D3D11_VIEWPORT viewport{};
            viewport.Width = static_cast<float>(m_outputWidth);
            viewport.Height = static_cast<float>(m_outputHeight);
            viewport.MinDepth = 0.0f;
            viewport.MaxDepth = 1.0f;
            m_context->RSSetViewports(1, &viewport);
            m_context->IASetInputLayout(nullptr);
            m_context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            m_context->VSSetShader(m_vertexShader.get(), nullptr, 0);
            m_context->PSSetShader(m_compositePixelShader.get(), nullptr, 0);

            ID3D11ShaderResourceView* sourceView = m_blurTarget.srv.get();
            m_context->PSSetShaderResources(0, 1, &sourceView);
            ID3D11SamplerState* sampler = m_sampler.get();
            m_context->PSSetSamplers(0, 1, &sampler);
            ID3D11Buffer* constants = m_compositeConstants.get();
            m_context->PSSetConstantBuffers(0, 1, &constants);
            m_context->Draw(3, 0);

            ID3D11ShaderResourceView* nullView = nullptr;
            m_context->PSSetShaderResources(0, 1, &nullView);
            m_context->OMSetRenderTargets(0, nullptr, nullptr);

            const HRESULT presentResult = m_swapChain->Present(1, 0);
            if (FAILED(presentResult))
                FOCUSGLASS_CHECK_HRESULT(presentResult);
        }

    private:
        static constexpr UINT kMaxClearRects = 128;
        static constexpr UINT kMaxFullModeClearRects = 128;
        static constexpr UINT kMaxBlurRects = 128;

        struct RenderTarget
        {
            winrt::com_ptr<ID3D11Texture2D> texture;
            winrt::com_ptr<ID3D11ShaderResourceView> srv;
            winrt::com_ptr<ID3D11RenderTargetView> rtv;
        };

        struct BlurConstants
        {
            float texelStep[2]{};
            float totalWeight{};
            float padding{};
            float weights[13]{};
            float weightPadding[3]{};
        };
        static_assert(sizeof(BlurConstants) == 80,
            "BlurConstants must match the 80-byte HLSL constant-buffer layout.");

        struct CompositeConstants
        {
            float outputParams[4]{};
            std::array<float, 4> foregroundRect{};
            float shadowParams[4]{};
            UINT clearCount{};
            float padding[3]{};
            std::array<std::array<float, 4>, kMaxClearRects> clearRects{};
            UINT blurCount{};
            UINT overlapOnly{};
            float blurPadding[2]{};
            std::array<std::array<float, 4>, kMaxBlurRects> blurRects{};
        };

        static std::array<float, 4> ToLocalRect(const RECT& rect, const RECT& monitor)
        {
            return {
                static_cast<float>(rect.left - monitor.left),
                static_cast<float>(rect.top - monitor.top),
                static_cast<float>(rect.right - monitor.left),
                static_cast<float>(rect.bottom - monitor.top)
            };
        }

        static constexpr const char* ShaderSource()
        {
            return R"(
Texture2D SourceTexture : register(t0);
SamplerState LinearSampler : register(s0);

struct VertexOutput
{
    float4 position : SV_POSITION;
    float2 uv : TEXCOORD0;
};

VertexOutput VSMain(uint vertexId : SV_VertexID)
{
    VertexOutput output;
    if (vertexId == 0)
    {
        output.position = float4(-1.0,  1.0, 0.0, 1.0);
        output.uv = float2(0.0, 0.0);
    }
    else if (vertexId == 1)
    {
        output.position = float4( 3.0,  1.0, 0.0, 1.0);
        output.uv = float2(2.0, 0.0);
    }
    else
    {
        output.position = float4(-1.0, -3.0, 0.0, 1.0);
        output.uv = float2(0.0, 2.0);
    }
    return output;
}

float4 PSDownsample(VertexOutput input) : SV_TARGET
{
    uint sourceWidth, sourceHeight;
    SourceTexture.GetDimensions(sourceWidth, sourceHeight);
    float2 texel = 1.0 / float2(sourceWidth, sourceHeight);
    float4 accumulated = 0.0;

    // A 3x3 prefilter reduces shimmer before downsampling the monitor image.
    [unroll]
    for (int y = -1; y <= 1; ++y)
    {
        [unroll]
        for (int x = -1; x <= 1; ++x)
            accumulated += SourceTexture.SampleLevel(LinearSampler, input.uv + texel * float2(x, y), 0);
    }

    return accumulated / 9.0;
}

cbuffer BlurParams : register(b0)
{
    float2 texelStep;
    float totalWeight;
    float blurPadding;
    float weight0;
    float weight1;
    float weight2;
    float weight3;
    float weight4;
    float weight5;
    float weight6;
    float weight7;
    float weight8;
    float weight9;
    float weight10;
    float weight11;
    float weight12;
    float3 weightPadding;
};

float4 PSBlur(VertexOutput input) : SV_TARGET
{
    // Symmetric bilinear pairing combines adjacent Gaussian taps into one
    // sample on each side. The kernel is precomputed on the CPU when its
    // strength or texture dimensions change, avoiding per-pixel exp() work.
    float4 accumulated = SourceTexture.SampleLevel(LinearSampler, input.uv, 0) * weight0;

    float pairWeight = weight1 + weight2;
    float pairOffset = (weight1 + 2.0 * weight2) / max(pairWeight, 0.0001);
    float2 pairDelta = texelStep * pairOffset;
    accumulated += (SourceTexture.SampleLevel(LinearSampler, input.uv + pairDelta, 0) +
        SourceTexture.SampleLevel(LinearSampler, input.uv - pairDelta, 0)) * pairWeight;

    pairWeight = weight3 + weight4;
    pairOffset = (3.0 * weight3 + 4.0 * weight4) / max(pairWeight, 0.0001);
    pairDelta = texelStep * pairOffset;
    accumulated += (SourceTexture.SampleLevel(LinearSampler, input.uv + pairDelta, 0) +
        SourceTexture.SampleLevel(LinearSampler, input.uv - pairDelta, 0)) * pairWeight;

    pairWeight = weight5 + weight6;
    pairOffset = (5.0 * weight5 + 6.0 * weight6) / max(pairWeight, 0.0001);
    pairDelta = texelStep * pairOffset;
    accumulated += (SourceTexture.SampleLevel(LinearSampler, input.uv + pairDelta, 0) +
        SourceTexture.SampleLevel(LinearSampler, input.uv - pairDelta, 0)) * pairWeight;

    pairWeight = weight7 + weight8;
    pairOffset = (7.0 * weight7 + 8.0 * weight8) / max(pairWeight, 0.0001);
    pairDelta = texelStep * pairOffset;
    accumulated += (SourceTexture.SampleLevel(LinearSampler, input.uv + pairDelta, 0) +
        SourceTexture.SampleLevel(LinearSampler, input.uv - pairDelta, 0)) * pairWeight;

    pairWeight = weight9 + weight10;
    pairOffset = (9.0 * weight9 + 10.0 * weight10) / max(pairWeight, 0.0001);
    pairDelta = texelStep * pairOffset;
    accumulated += (SourceTexture.SampleLevel(LinearSampler, input.uv + pairDelta, 0) +
        SourceTexture.SampleLevel(LinearSampler, input.uv - pairDelta, 0)) * pairWeight;

    pairWeight = weight11 + weight12;
    pairOffset = (11.0 * weight11 + 12.0 * weight12) / max(pairWeight, 0.0001);
    pairDelta = texelStep * pairOffset;
    accumulated += (SourceTexture.SampleLevel(LinearSampler, input.uv + pairDelta, 0) +
        SourceTexture.SampleLevel(LinearSampler, input.uv - pairDelta, 0)) * pairWeight;

    return accumulated / max(totalWeight, 0.0001);
}

cbuffer CompositeParams : register(b0)
{
    float4 outputParams;       // width, height, brightness, foreground corner radius
    float4 foregroundRect;     // left, top, right, bottom in monitor-local pixels
    float4 shadowParams;       // vertical offset, sigma, opacity, reserved
    uint clearCount;
    float3 compositePadding;
    float4 clearRects[128];
    uint blurCount;
    uint overlapOnly;
    float2 compositeBlurPadding;
    float4 blurRects[128];
};

float RoundedRectDistance(float2 samplePosition, float4 boundsRect, float radius)
{
    float2 center = (boundsRect.xy + boundsRect.zw) * 0.5;
    float2 halfSize = max((boundsRect.zw - boundsRect.xy) * 0.5, float2(0.0, 0.0));
    float2 q = abs(samplePosition - center) - (halfSize - radius);
    return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - radius;
}

float4 PSComposite(VertexOutput input) : SV_TARGET
{
    float2 pixel = input.uv * outputParams.xy;

    if (overlapOnly != 0)
    {
        // In overlap-only mode, transparent pixels everywhere except the
        // rectangles of app windows covered by another app window.
        bool insideBlurTarget = false;
        [loop]
        for (uint index = 0; index < blurCount; ++index)
        {
            float4 rect = blurRects[index];
            if (pixel.x >= rect.x && pixel.x < rect.z && pixel.y >= rect.y && pixel.y < rect.w)
            {
                insideBlurTarget = true;
                break;
            }
        }
        if (!insideBlurTarget)
            return float4(0.0, 0.0, 0.0, 0.0);
    }
    else
    {
        // Existing full-desktop mode: the foreground window stays sharp and keeps its shadow.
        float foregroundDistance = RoundedRectDistance(pixel, foregroundRect, outputParams.w);
        if (foregroundDistance <= 0.0)
            return float4(0.0, 0.0, 0.0, 0.0);
    }

    // Cut out all windows and system surfaces that must remain sharp.
    [loop]
    for (uint index = 0; index < clearCount; ++index)
    {
        float4 rect = clearRects[index];
        if (pixel.x >= rect.x && pixel.x < rect.z && pixel.y >= rect.y && pixel.y < rect.w)
            return float4(0.0, 0.0, 0.0, 0.0);
    }

    float4 color = SourceTexture.SampleLevel(LinearSampler, input.uv, 0);

    if (overlapOnly == 0)
    {
        // Preserve the existing medium soft shadow in full-desktop mode only.
        float4 shadowRect = foregroundRect + float4(0.0, shadowParams.x, 0.0, shadowParams.x);
        float shadowDistance = max(0.0, RoundedRectDistance(pixel, shadowRect, outputParams.w));
        float shadow = shadowParams.z * exp(
            -0.5 * (shadowDistance * shadowDistance) /
            max(1.0, shadowParams.y * shadowParams.y));
        color.rgb *= (1.0 - shadow);
    }

    color.rgb *= outputParams.z;
    return float4(color.rgb, 1.0);
}
)";
        }

        void CompileShader(const char* entryPoint, const char* profile,
            winrt::com_ptr<ID3DBlob>& bytecode)
        {
            winrt::com_ptr<ID3DBlob> diagnostics;
            const char* source = ShaderSource();
            const HRESULT hr = D3DCompile(source, std::strlen(source), "FocusGlassGpu.hlsl",
                nullptr, nullptr, entryPoint, profile, D3DCOMPILE_ENABLE_STRICTNESS,
                0, bytecode.put(), diagnostics.put());

            if (FAILED(hr))
            {
                std::string message = std::string("Could not compile GPU shader ") + entryPoint + ".";
                if (diagnostics && diagnostics->GetBufferPointer())
                {
                    message += " ";
                    message.append(static_cast<const char*>(diagnostics->GetBufferPointer()),
                        diagnostics->GetBufferSize());
                }
                throw std::runtime_error(message);
            }
        }

        void CreateShaders()
        {
            winrt::com_ptr<ID3DBlob> bytecode;
            CompileShader("VSMain", "vs_4_0", bytecode);
            FOCUSGLASS_CHECK_HRESULT(m_device->CreateVertexShader(bytecode->GetBufferPointer(),
                bytecode->GetBufferSize(), nullptr, m_vertexShader.put()));

            bytecode = nullptr;
            CompileShader("PSDownsample", "ps_4_0", bytecode);
            FOCUSGLASS_CHECK_HRESULT(m_device->CreatePixelShader(bytecode->GetBufferPointer(),
                bytecode->GetBufferSize(), nullptr, m_downsamplePixelShader.put()));

            bytecode = nullptr;
            CompileShader("PSBlur", "ps_4_0", bytecode);
            FOCUSGLASS_CHECK_HRESULT(m_device->CreatePixelShader(bytecode->GetBufferPointer(),
                bytecode->GetBufferSize(), nullptr, m_blurPixelShader.put()));

            bytecode = nullptr;
            CompileShader("PSComposite", "ps_4_0", bytecode);
            FOCUSGLASS_CHECK_HRESULT(m_device->CreatePixelShader(bytecode->GetBufferPointer(),
                bytecode->GetBufferSize(), nullptr, m_compositePixelShader.put()));
        }

        void CreateSampler()
        {
            D3D11_SAMPLER_DESC desc{};
            desc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
            // Mirror pixels beyond the texture boundary instead of repeating the
            // outermost texel. This keeps the Gaussian blur radius consistent right
            // up to the physical edges of the captured monitor.
            desc.AddressU = D3D11_TEXTURE_ADDRESS_MIRROR;
            desc.AddressV = D3D11_TEXTURE_ADDRESS_MIRROR;
            desc.AddressW = D3D11_TEXTURE_ADDRESS_MIRROR;
            desc.ComparisonFunc = D3D11_COMPARISON_NEVER;
            desc.MinLOD = 0.0f;
            desc.MaxLOD = D3D11_FLOAT32_MAX;
            FOCUSGLASS_CHECK_HRESULT(m_device->CreateSamplerState(&desc, m_sampler.put()));
        }

        void CreateConstantBuffers()
        {
            D3D11_BUFFER_DESC desc{};
            desc.ByteWidth = sizeof(BlurConstants);
            desc.Usage = D3D11_USAGE_DEFAULT;
            desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
            FOCUSGLASS_CHECK_HRESULT(m_device->CreateBuffer(&desc, nullptr, m_horizontalBlurConstants.put()));
            FOCUSGLASS_CHECK_HRESULT(m_device->CreateBuffer(&desc, nullptr, m_verticalBlurConstants.put()));

            desc.ByteWidth = sizeof(CompositeConstants);
            FOCUSGLASS_CHECK_HRESULT(m_device->CreateBuffer(&desc, nullptr, m_compositeConstants.put()));
        }

        void CreateCompositionSwapChain(HWND targetWindow)
        {
            winrt::com_ptr<IDXGIDevice> dxgiDevice;
            FOCUSGLASS_CHECK_HRESULT(m_device->QueryInterface(__uuidof(IDXGIDevice), dxgiDevice.put_void()));

            winrt::com_ptr<IDXGIAdapter> adapter;
            FOCUSGLASS_CHECK_HRESULT(dxgiDevice->GetAdapter(adapter.put()));

            winrt::com_ptr<IDXGIFactory2> factory;
            FOCUSGLASS_CHECK_HRESULT(adapter->GetParent(__uuidof(IDXGIFactory2), factory.put_void()));

            DXGI_SWAP_CHAIN_DESC1 desc{};
            desc.Width = static_cast<UINT>(m_outputWidth);
            desc.Height = static_cast<UINT>(m_outputHeight);
            desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            desc.Stereo = FALSE;
            desc.SampleDesc.Count = 1;
            desc.SampleDesc.Quality = 0;
            desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
            desc.BufferCount = 2;
            desc.Scaling = DXGI_SCALING_STRETCH;
            desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
            desc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
            desc.Flags = 0;

            FOCUSGLASS_CHECK_HRESULT(factory->CreateSwapChainForComposition(
                m_device.get(), &desc, nullptr, m_swapChain.put()));

            // IDXGISwapChain3 exposes the current writable back-buffer index on Windows 10+.
            FOCUSGLASS_CHECK_HRESULT(m_swapChain->QueryInterface(__uuidof(IDXGISwapChain3),
                m_swapChain3.put_void()));

            // Keep the default DXGI frame queue. SetMaximumFrameLatency requires
            // DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT, which this composition
            // swap chain intentionally does not enable.
            winrt::com_ptr<ID3D11Texture2D> backBuffer;
            FOCUSGLASS_CHECK_HRESULT(m_swapChain->GetBuffer(
                0, __uuidof(ID3D11Texture2D), backBuffer.put_void()));
            FOCUSGLASS_CHECK_HRESULT(m_device->CreateRenderTargetView(
                backBuffer.get(), nullptr, m_swapChainTarget.put()));
            const float transparent[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
            m_context->ClearRenderTargetView(m_swapChainTarget.get(), transparent);
            FOCUSGLASS_CHECK_HRESULT(m_swapChain->Present(1, 0));
            m_swapChainTarget = nullptr;

            (void)targetWindow;
        }

        void CreateCompositionVisual(HWND targetWindow)
        {
            winrt::com_ptr<IDXGIDevice> dxgiDevice;
            FOCUSGLASS_CHECK_HRESULT(m_device->QueryInterface(__uuidof(IDXGIDevice), dxgiDevice.put_void()));
            FOCUSGLASS_CHECK_HRESULT(DCompositionCreateDevice(dxgiDevice.get(),
                __uuidof(IDCompositionDevice), m_compositionDevice.put_void()));
            FOCUSGLASS_CHECK_HRESULT(m_compositionDevice->CreateTargetForHwnd(
                targetWindow, TRUE, m_compositionTarget.put()));
            FOCUSGLASS_CHECK_HRESULT(m_compositionDevice->CreateVisual(m_visual.put()));
            FOCUSGLASS_CHECK_HRESULT(m_visual->SetContent(m_swapChain.get()));
            FOCUSGLASS_CHECK_HRESULT(m_compositionTarget->SetRoot(m_visual.get()));
            FOCUSGLASS_CHECK_HRESULT(m_compositionDevice->Commit());
        }

        void CreateRenderTarget(UINT width, UINT height, RenderTarget& target)
        {
            D3D11_TEXTURE2D_DESC desc{};
            desc.Width = width;
            desc.Height = height;
            desc.MipLevels = 1;
            desc.ArraySize = 1;
            desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            desc.SampleDesc.Count = 1;
            desc.Usage = D3D11_USAGE_DEFAULT;
            desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
            FOCUSGLASS_CHECK_HRESULT(m_device->CreateTexture2D(&desc, nullptr, target.texture.put()));
            FOCUSGLASS_CHECK_HRESULT(m_device->CreateShaderResourceView(target.texture.get(), nullptr, target.srv.put()));
            FOCUSGLASS_CHECK_HRESULT(m_device->CreateRenderTargetView(target.texture.get(), nullptr, target.rtv.put()));
        }

        void EnsureFrameResources(ID3D11Texture2D* capturedFrame)
        {
            D3D11_TEXTURE2D_DESC sourceDesc{};
            capturedFrame->GetDesc(&sourceDesc);
            if (sourceDesc.Width == 0 || sourceDesc.Height == 0 ||
                sourceDesc.ArraySize != 1 || sourceDesc.SampleDesc.Count != 1)
                throw std::runtime_error("Captured desktop texture has an unsupported size or sample layout.");

            const bool sourceChanged = !m_sourceCopy ||
                m_sourceWidth != sourceDesc.Width ||
                m_sourceHeight != sourceDesc.Height ||
                m_sourceFormat != sourceDesc.Format;

            if (sourceChanged)
            {
                m_sourceCopy = nullptr;
                m_sourceSrv = nullptr;

                D3D11_TEXTURE2D_DESC copyDesc = sourceDesc;
                copyDesc.MipLevels = 1;
                copyDesc.ArraySize = 1;
                copyDesc.Usage = D3D11_USAGE_DEFAULT;
                copyDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                copyDesc.CPUAccessFlags = 0;
                copyDesc.MiscFlags = 0;
                copyDesc.SampleDesc.Count = 1;
                copyDesc.SampleDesc.Quality = 0;
                FOCUSGLASS_CHECK_HRESULT(m_device->CreateTexture2D(&copyDesc, nullptr, m_sourceCopy.put()));

                D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
                srvDesc.Format = sourceDesc.Format;
                srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
                srvDesc.Texture2D.MostDetailedMip = 0;
                srvDesc.Texture2D.MipLevels = 1;
                FOCUSGLASS_CHECK_HRESULT(m_device->CreateShaderResourceView(m_sourceCopy.get(), &srvDesc, m_sourceSrv.put()));

                m_sourceWidth = sourceDesc.Width;
                m_sourceHeight = sourceDesc.Height;
                m_sourceFormat = sourceDesc.Format;

                const double scale = std::min(1.0, 640.0 / static_cast<double>(m_sourceWidth));
                m_blurWidth = std::max(1u, static_cast<UINT>(m_sourceWidth * scale));
                m_blurHeight = std::max(1u, static_cast<UINT>(m_sourceHeight * scale));

                m_downsampleTarget = {};
                m_horizontalTarget = {};
                m_blurTarget = {};
                CreateRenderTarget(m_blurWidth, m_blurHeight, m_downsampleTarget);
                CreateRenderTarget(m_blurWidth, m_blurHeight, m_horizontalTarget);
                CreateRenderTarget(m_blurWidth, m_blurHeight, m_blurTarget);
            }
        }

        void UpdateBlurKernelConstants(int blurLevel)
        {
            const int level = std::clamp(blurLevel, 1, 5);
            if (m_cachedBlurLevel == level &&
                m_cachedBlurWidth == m_blurWidth &&
                m_cachedBlurHeight == m_blurHeight)
                return;

            const float sigma = 1.2f + static_cast<float>(level - 1) * 0.64f;
            BlurConstants horizontal{};
            BlurConstants vertical{};
            horizontal.texelStep[0] = 1.0f / static_cast<float>(m_blurWidth);
            vertical.texelStep[1] = 1.0f / static_cast<float>(m_blurHeight);

            float totalWeight = 0.0f;
            for (UINT tap = 0; tap <= 12; ++tap)
            {
                const float position = static_cast<float>(tap);
                const float weight = std::exp(
                    -0.5f * position * position / (sigma * sigma));
                horizontal.weights[tap] = weight;
                vertical.weights[tap] = weight;
                totalWeight += tap == 0 ? weight : 2.0f * weight;
            }

            horizontal.totalWeight = totalWeight;
            vertical.totalWeight = totalWeight;
            m_context->UpdateSubresource(m_horizontalBlurConstants.get(), 0, nullptr,
                &horizontal, 0, 0);
            m_context->UpdateSubresource(m_verticalBlurConstants.get(), 0, nullptr,
                &vertical, 0, 0);

            m_cachedBlurLevel = level;
            m_cachedBlurWidth = m_blurWidth;
            m_cachedBlurHeight = m_blurHeight;
        }

        void DrawPass(ID3D11PixelShader* pixelShader, ID3D11ShaderResourceView* source,
            ID3D11RenderTargetView* target, UINT width, UINT height,
            ID3D11Buffer* constants, bool useDownsampleShader)
        {
            ID3D11ShaderResourceView* nullView = nullptr;
            m_context->PSSetShaderResources(0, 1, &nullView);

            ID3D11RenderTargetView* targetView = target;
            m_context->OMSetRenderTargets(1, &targetView, nullptr);
            D3D11_VIEWPORT viewport{};
            viewport.Width = static_cast<float>(width);
            viewport.Height = static_cast<float>(height);
            viewport.MinDepth = 0.0f;
            viewport.MaxDepth = 1.0f;
            m_context->RSSetViewports(1, &viewport);
            m_context->IASetInputLayout(nullptr);
            m_context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            m_context->VSSetShader(m_vertexShader.get(), nullptr, 0);
            m_context->PSSetShader(useDownsampleShader ? m_downsamplePixelShader.get() : pixelShader, nullptr, 0);

            ID3D11ShaderResourceView* sourceView = source;
            m_context->PSSetShaderResources(0, 1, &sourceView);
            ID3D11SamplerState* sampler = m_sampler.get();
            m_context->PSSetSamplers(0, 1, &sampler);
            if (constants)
            {
                ID3D11Buffer* buffer = constants;
                m_context->PSSetConstantBuffers(0, 1, &buffer);
            }
            m_context->Draw(3, 0);

            m_context->PSSetShaderResources(0, 1, &nullView);
            m_context->OMSetRenderTargets(0, nullptr, nullptr);
        }

        winrt::com_ptr<ID3D11Device> m_device;
        winrt::com_ptr<ID3D11DeviceContext> m_context;
        int m_outputWidth{};
        int m_outputHeight{};

        winrt::com_ptr<ID3D11VertexShader> m_vertexShader;
        winrt::com_ptr<ID3D11PixelShader> m_downsamplePixelShader;
        winrt::com_ptr<ID3D11PixelShader> m_blurPixelShader;
        winrt::com_ptr<ID3D11PixelShader> m_compositePixelShader;
        winrt::com_ptr<ID3D11SamplerState> m_sampler;
        winrt::com_ptr<ID3D11Buffer> m_horizontalBlurConstants;
        winrt::com_ptr<ID3D11Buffer> m_verticalBlurConstants;
        winrt::com_ptr<ID3D11Buffer> m_compositeConstants;

        winrt::com_ptr<IDXGISwapChain1> m_swapChain;
        winrt::com_ptr<IDXGISwapChain3> m_swapChain3;
        std::array<winrt::com_ptr<ID3D11RenderTargetView>, 2> m_swapChainRtvs;
        winrt::com_ptr<ID3D11RenderTargetView> m_swapChainTarget;
        winrt::com_ptr<IDCompositionDevice> m_compositionDevice;
        winrt::com_ptr<IDCompositionTarget> m_compositionTarget;
        winrt::com_ptr<IDCompositionVisual> m_visual;

        winrt::com_ptr<ID3D11Texture2D> m_sourceCopy;
        winrt::com_ptr<ID3D11ShaderResourceView> m_sourceSrv;
        UINT m_sourceWidth{};
        UINT m_sourceHeight{};
        DXGI_FORMAT m_sourceFormat{ DXGI_FORMAT_UNKNOWN };
        UINT m_blurWidth{};
        UINT m_blurHeight{};
        RenderTarget m_downsampleTarget;
        RenderTarget m_horizontalTarget;
        RenderTarget m_blurTarget;
        int m_cachedBlurLevel{};
        UINT m_cachedBlurWidth{};
        UINT m_cachedBlurHeight{};
    };
#undef FOCUSGLASS_CHECK_HRESULT
}
