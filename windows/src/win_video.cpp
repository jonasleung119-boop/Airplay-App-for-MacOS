#include "win_video.h"

#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mftransform.h>
#include <propvarutil.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <mutex>
#include <vector>

namespace {

// Explicit GUID definitions for MinGW-w64 compatibility across SDK versions
const GUID kMFMediaType_Video = {0x73646976, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
const GUID kMFVideoFormat_H264 = {0x34363248, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
const GUID kMFVideoFormat_HEVC = {0x43564548, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
const GUID kMFVideoFormat_NV12 = {0x3231564E, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
const GUID kMFTCategory_VideoDecoder = {0xd6c02d4b, 0x6833, 0x45b4, {0x97, 0x1a, 0x05, 0xa4, 0xb0, 0x4b, 0xab, 0x91}};
const GUID kCODECAPI_AVLowLatencyMode = {0x9c27891a, 0xed7a, 0x40e1, {0x88, 0xe8, 0xb2, 0x27, 0x27, 0xa0, 0x24, 0xee}};
const GUID kMF_MT_MAJOR_TYPE = {0x48eba18e, 0xf8c9, 0x4687, {0xbf, 0x11, 0x0a, 0x74, 0xc9, 0xf9, 0x6a, 0x8f}};
const GUID kMF_MT_SUBTYPE = {0xf7e34c9a, 0x42e8, 0x4714, {0xb7, 0x4b, 0xcb, 0x29, 0xd7, 0x2c, 0x35, 0xe5}};
const GUID kMF_MT_FRAME_SIZE = {0x1652c33d, 0xd6b2, 0x4012, {0xb8, 0x34, 0x72, 0x03, 0x08, 0x49, 0xa3, 0x7d}};
const GUID kMF_MT_INTERLACE_MODE = {0xe2724bb8, 0xe676, 0x4806, {0xb4, 0xb2, 0xa8, 0xd6, 0xef, 0xb4, 0x4c, 0xcd}};
const GUID kMF_MT_DEFAULT_STRIDE = {0x644b4e48, 0x1e02, 0x4516, {0xb0, 0xeb, 0x6f, 0xd9, 0xc9, 0x16, 0x46, 0x7b}};

template <typename T>
void SafeRelease(T *&ptr) {
    if (ptr) {
        ptr->Release();
        ptr = nullptr;
    }
}

const char *kNV12VertexShader = R"(
struct VSOut {
    float4 pos : SV_POSITION;
    float2 uv  : TEXCOORD0;
};
VSOut main(uint id : SV_VertexID) {
    VSOut o;
    float2 pos[4] = {
        float2(-1.0,  1.0),
        float2( 1.0,  1.0),
        float2(-1.0, -1.0),
        float2( 1.0, -1.0)
    };
    float2 uv[4] = {
        float2(0.0, 0.0),
        float2(1.0, 0.0),
        float2(0.0, 1.0),
        float2(1.0, 1.0)
    };
    o.pos = float4(pos[id], 0.0, 1.0);
    o.uv = uv[id];
    return o;
}
)";

const char *kNV12PixelShader = R"(
Texture2D<float>  texY  : register(t0);
Texture2D<float2> texUV : register(t1);
SamplerState      samp  : register(s0);

struct PSIn {
    float4 pos : SV_POSITION;
    float2 uv  : TEXCOORD0;
};

float4 main(PSIn i) : SV_TARGET {
    float y = texY.Sample(samp, i.uv).r;
    float2 uv = texUV.Sample(samp, i.uv).rg;

    // BT.709 limited-range NV12 -> RGB
    float yn = (y - 16.0 / 255.0) * (255.0 / 219.0);
    float u = uv.x - 0.5;
    float v = uv.y - 0.5;

    float r = yn + 1.5748 * v;
    float g = yn - 0.1873 * u - 0.4681 * v;
    float b = yn + 1.8556 * u;
    return float4(saturate(float3(r, g, b)), 1.0);
}
)";

} // namespace

struct WinVideoRenderer::Impl {
    std::mutex mu;
    HWND hwnd = nullptr;
    int view_w = 1;
    int view_h = 1;

    ID3D11Device *device = nullptr;
    ID3D11DeviceContext *ctx = nullptr;
    IDXGISwapChain *swapchain = nullptr;
    ID3D11RenderTargetView *rtv = nullptr;
    ID3D11VertexShader *vs = nullptr;
    ID3D11PixelShader *ps = nullptr;
    ID3D11SamplerState *sampler = nullptr;

    ID3D11Texture2D *tex_y = nullptr;
    ID3D11Texture2D *tex_uv = nullptr;
    ID3D11ShaderResourceView *srv_y = nullptr;
    ID3D11ShaderResourceView *srv_uv = nullptr;
    int tex_w = 0;
    int tex_h = 0;

    IMFTransform *mft = nullptr;
    bool mft_streaming = false;
    bool current_is_h265 = false;
    int stream_w = 1920;
    int stream_h = 1080;
    int output_stride = 0;
    std::vector<uint8_t> staging_nv12;

    WinVideoStats stats;

    bool initD3D(HWND target_hwnd) {
        hwnd = target_hwnd;
        RECT rc{};
        GetClientRect(hwnd, &rc);
        view_w = std::max<int>(1, rc.right - rc.left);
        view_h = std::max<int>(1, rc.bottom - rc.top);

        DXGI_SWAP_CHAIN_DESC scd{};
        scd.BufferCount = 2;
        scd.BufferDesc.Width = (UINT) view_w;
        scd.BufferDesc.Height = (UINT) view_h;
        scd.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        scd.OutputWindow = hwnd;
        scd.SampleDesc.Count = 1;
        scd.Windowed = TRUE;
        scd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

        D3D_FEATURE_LEVEL fl;
        HRESULT hr = D3D11CreateDeviceAndSwapChain(
            nullptr,
            D3D_DRIVER_TYPE_HARDWARE,
            nullptr,
            0,
            nullptr,
            0,
            D3D11_SDK_VERSION,
            &scd,
            &swapchain,
            &device,
            &fl,
            &ctx
        );
        if (FAILED(hr)) {
            hr = D3D11CreateDeviceAndSwapChain(
                nullptr,
                D3D_DRIVER_TYPE_WARP,
                nullptr,
                0,
                nullptr,
                0,
                D3D11_SDK_VERSION,
                &scd,
                &swapchain,
                &device,
                &fl,
                &ctx
            );
            if (FAILED(hr)) {
                return false;
            }
        }

        if (!createRenderTarget()) {
            return false;
        }

        ID3DBlob *vs_blob = nullptr;
        ID3DBlob *ps_blob = nullptr;
        ID3DBlob *err_blob = nullptr;

        hr = D3DCompile(kNV12VertexShader, strlen(kNV12VertexShader), nullptr, nullptr, nullptr, "main", "vs_4_0", 0, 0, &vs_blob, &err_blob);
        SafeRelease(err_blob);
        if (FAILED(hr)) {
            SafeRelease(vs_blob);
            return false;
        }
        hr = device->CreateVertexShader(vs_blob->GetBufferPointer(), vs_blob->GetBufferSize(), nullptr, &vs);
        SafeRelease(vs_blob);
        if (FAILED(hr)) {
            return false;
        }

        hr = D3DCompile(kNV12PixelShader, strlen(kNV12PixelShader), nullptr, nullptr, nullptr, "main", "ps_4_0", 0, 0, &ps_blob, &err_blob);
        SafeRelease(err_blob);
        if (FAILED(hr)) {
            SafeRelease(ps_blob);
            return false;
        }
        hr = device->CreatePixelShader(ps_blob->GetBufferPointer(), ps_blob->GetBufferSize(), nullptr, &ps);
        SafeRelease(ps_blob);
        if (FAILED(hr)) {
            return false;
        }

        D3D11_SAMPLER_DESC samp_desc{};
        samp_desc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        samp_desc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
        samp_desc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
        samp_desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        hr = device->CreateSamplerState(&samp_desc, &sampler);
        if (FAILED(hr)) {
            return false;
        }

        clearLocked();
        return true;
    }

    bool createRenderTarget() {
        SafeRelease(rtv);
        if (!swapchain || !device) return false;
        ID3D11Texture2D *back_buffer = nullptr;
        HRESULT hr = swapchain->GetBuffer(0, __uuidof(ID3D11Texture2D), (void **) &back_buffer);
        if (FAILED(hr) || !back_buffer) return false;
        hr = device->CreateRenderTargetView(back_buffer, nullptr, &rtv);
        SafeRelease(back_buffer);
        return SUCCEEDED(hr);
    }

    void releaseVideoTextures() {
        SafeRelease(srv_y);
        SafeRelease(srv_uv);
        SafeRelease(tex_y);
        SafeRelease(tex_uv);
        tex_w = 0;
        tex_h = 0;
    }

    bool ensureVideoTextures(int w, int h) {
        if (w <= 0 || h <= 0) return false;
        if (tex_y && tex_uv && tex_w == w && tex_h == h) return true;
        releaseVideoTextures();

        D3D11_TEXTURE2D_DESC yd{};
        yd.Width = (UINT) w;
        yd.Height = (UINT) h;
        yd.MipLevels = 1;
        yd.ArraySize = 1;
        yd.Format = DXGI_FORMAT_R8_UNORM;
        yd.SampleDesc.Count = 1;
        yd.Usage = D3D11_USAGE_DYNAMIC;
        yd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        yd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;

        if (FAILED(device->CreateTexture2D(&yd, nullptr, &tex_y))) {
            releaseVideoTextures();
            return false;
        }
        if (FAILED(device->CreateShaderResourceView(tex_y, nullptr, &srv_y))) {
            releaseVideoTextures();
            return false;
        }

        D3D11_TEXTURE2D_DESC uvd = yd;
        uvd.Width = (UINT) std::max(1, w / 2);
        uvd.Height = (UINT) std::max(1, h / 2);
        uvd.Format = DXGI_FORMAT_R8G8_UNORM;
        if (FAILED(device->CreateTexture2D(&uvd, nullptr, &tex_uv))) {
            releaseVideoTextures();
            return false;
        }
        if (FAILED(device->CreateShaderResourceView(tex_uv, nullptr, &srv_uv))) {
            releaseVideoTextures();
            return false;
        }

        tex_w = w;
        tex_h = h;
        return true;
    }

    void teardownMFT() {
        if (mft) {
            mft->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
            mft->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
            SafeRelease(mft);
        }
        mft_streaming = false;
        output_stride = 0;
    }

    bool ensureMFT(bool is_h265, int w, int h) {
        if (mft && current_is_h265 == is_h265) {
            return true;
        }
        teardownMFT();
        current_is_h265 = is_h265;
        stream_w = w > 0 ? w : 1920;
        stream_h = h > 0 ? h : 1080;

        MFT_REGISTER_TYPE_INFO in_type{};
        in_type.guidMajorType = kMFMediaType_Video;
        in_type.guidSubtype = is_h265 ? kMFVideoFormat_HEVC : kMFVideoFormat_H264;

        IMFActivate **activates = nullptr;
        UINT32 count = 0;
        HRESULT hr = MFTEnumEx(
            kMFTCategory_VideoDecoder,
            MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_ASYNCMFT | MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER,
            &in_type,
            nullptr,
            &activates,
            &count
        );
        if (FAILED(hr) || count == 0 || !activates) {
            return false;
        }

        for (UINT32 i = 0; i < count; ++i) {
            IMFTransform *cand = nullptr;
            if (SUCCEEDED(activates[i]->ActivateObject(IID_PPV_ARGS(&cand))) && cand) {
                mft = cand;
                break;
            }
        }
        for (UINT32 i = 0; i < count; ++i) {
            activates[i]->Release();
        }
        CoTaskMemFree(activates);

        if (!mft) return false;

        // Enable low-latency decoding if supported by this MFT
        ICodecAPI *codec_api = nullptr;
        if (SUCCEEDED(mft->QueryInterface(IID_PPV_ARGS(&codec_api))) && codec_api) {
            VARIANT var;
            VariantInit(&var);
            var.vt = VT_BOOL;
            var.boolVal = VARIANT_TRUE;
            codec_api->SetValue(&kCODECAPI_AVLowLatencyMode, &var);
            SafeRelease(codec_api);
        }

        // Unlock async MFT if needed
        IMFAttributes *attrs = nullptr;
        if (SUCCEEDED(mft->GetAttributes(&attrs)) && attrs) {
            UINT32 is_async = 0;
            if (SUCCEEDED(attrs->GetUINT32(MF_TRANSFORM_ASYNC, &is_async)) && is_async) {
                attrs->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, TRUE);
            }
            SafeRelease(attrs);
        }

        IMFMediaType *in_mt = nullptr;
        if (FAILED(MFCreateMediaType(&in_mt))) {
            teardownMFT();
            return false;
        }
        in_mt->SetGUID(kMF_MT_MAJOR_TYPE, kMFMediaType_Video);
        in_mt->SetGUID(kMF_MT_SUBTYPE, is_h265 ? kMFVideoFormat_HEVC : kMFVideoFormat_H264);
        in_mt->SetUINT32(kMF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        MFSetAttributeSize(in_mt, kMF_MT_FRAME_SIZE, (UINT32) stream_w, (UINT32) stream_h);
        hr = mft->SetInputType(0, in_mt, 0);
        SafeRelease(in_mt);
        if (FAILED(hr)) {
            teardownMFT();
            return false;
        }

        if (!configureOutputType()) {
            teardownMFT();
            return false;
        }

        mft->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
        mft->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
        mft_streaming = true;
        stats.hardware_mft = true;
        stats.is_h265 = is_h265;
        return true;
    }

    bool configureOutputType() {
        if (!mft) return false;
        for (DWORD idx = 0;; ++idx) {
            IMFMediaType *out_mt = nullptr;
            HRESULT hr = mft->GetOutputAvailableType(0, idx, &out_mt);
            if (hr == MF_E_NO_MORE_TYPES || FAILED(hr) || !out_mt) {
                SafeRelease(out_mt);
                break;
            }
            GUID subtype{};
            if (SUCCEEDED(out_mt->GetGUID(kMF_MT_SUBTYPE, &subtype)) && subtype == kMFVideoFormat_NV12) {
                hr = mft->SetOutputType(0, out_mt, 0);
                if (SUCCEEDED(hr)) {
                    UINT32 w = 0, h = 0;
                    if (SUCCEEDED(MFGetAttributeSize(out_mt, kMF_MT_FRAME_SIZE, &w, &h)) && w > 0 && h > 0) {
                        stream_w = (int) w;
                        stream_h = (int) h;
                        stats.width = stream_w;
                        stats.height = stream_h;
                    }
                    UINT32 stride_u32 = 0;
                    if (SUCCEEDED(out_mt->GetUINT32(kMF_MT_DEFAULT_STRIDE, &stride_u32))) {
                        output_stride = (int) (int32_t) stride_u32;
                    } else {
                        output_stride = stream_w;
                    }
                    SafeRelease(out_mt);
                    return true;
                }
            }
            SafeRelease(out_mt);
        }
        return false;
    }

    void renderNV12(const uint8_t *nv12, int w, int h, int stride) {
        if (!device || !ctx || !swapchain || !rtv || !nv12 || w <= 0 || h <= 0) return;
        if (!ensureVideoTextures(w, h)) return;

        int src_stride = stride > 0 ? stride : w;

        // Upload Y plane
        D3D11_MAPPED_SUBRESOURCE map_y{};
        if (SUCCEEDED(ctx->Map(tex_y, 0, D3D11_MAP_WRITE_DISCARD, 0, &map_y))) {
            uint8_t *dst = (uint8_t *) map_y.pData;
            for (int row = 0; row < h; ++row) {
                memcpy(dst + row * (int) map_y.RowPitch, nv12 + row * src_stride, (size_t) w);
            }
            ctx->Unmap(tex_y, 0);
        }

        // Upload interleaved UV plane
        const uint8_t *src_uv = nv12 + src_stride * h;
        int uv_h = std::max(1, h / 2);
        int uv_bytes = std::max(1, (w / 2) * 2);
        D3D11_MAPPED_SUBRESOURCE map_uv{};
        if (SUCCEEDED(ctx->Map(tex_uv, 0, D3D11_MAP_WRITE_DISCARD, 0, &map_uv))) {
            uint8_t *dst = (uint8_t *) map_uv.pData;
            for (int row = 0; row < uv_h; ++row) {
                memcpy(dst + row * (int) map_uv.RowPitch, src_uv + row * src_stride, (size_t) uv_bytes);
            }
            ctx->Unmap(tex_uv, 0);
        }

        const float clear_col[4] = {0.0f, 0.0f, 0.0f, 1.0f};
        ctx->OMSetRenderTargets(1, &rtv, nullptr);
        ctx->ClearRenderTargetView(rtv, clear_col);

        // Compute aspect-fit viewport
        float src_aspect = (float) w / (float) h;
        float dst_aspect = (float) view_w / (float) std::max(1, view_h);
        D3D11_VIEWPORT vp{};
        vp.MinDepth = 0.0f;
        vp.MaxDepth = 1.0f;
        if (dst_aspect > src_aspect) {
            vp.Height = (float) view_h;
            vp.Width = vp.Height * src_aspect;
            vp.TopLeftY = 0.0f;
            vp.TopLeftX = ((float) view_w - vp.Width) * 0.5f;
        } else {
            vp.Width = (float) view_w;
            vp.Height = vp.Width / src_aspect;
            vp.TopLeftX = 0.0f;
            vp.TopLeftY = ((float) view_h - vp.Height) * 0.5f;
        }
        ctx->RSSetViewports(1, &vp);

        ctx->IASetInputLayout(nullptr);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
        ctx->VSSetShader(vs, nullptr, 0);
        ctx->PSSetShader(ps, nullptr, 0);
        ID3D11ShaderResourceView *srvs[2] = {srv_y, srv_uv};
        ctx->PSSetShaderResources(0, 2, srvs);
        ctx->PSSetSamplers(0, 1, &sampler);

        ctx->Draw(4, 0);
        ID3D11ShaderResourceView *null_srvs[2] = {nullptr, nullptr};
        ctx->PSSetShaderResources(0, 2, null_srvs);

        swapchain->Present(0, 0);
    }

    void clearLocked() {
        if (!ctx || !swapchain || !rtv) return;
        const float clear_col[4] = {0.04f, 0.05f, 0.08f, 1.0f};
        ctx->OMSetRenderTargets(1, &rtv, nullptr);
        ctx->ClearRenderTargetView(rtv, clear_col);
        swapchain->Present(1, 0);
    }

    void drainMFTOutputs() {
        if (!mft) return;
        for (;;) {
            MFT_OUTPUT_STREAM_INFO osi{};
            if (FAILED(mft->GetOutputStreamInfo(0, &osi))) {
                break;
            }
            bool mft_provides = (osi.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) != 0;

            MFT_OUTPUT_DATA_BUFFER out_buf{};
            out_buf.dwStreamID = 0;

            IMFSample *alloc_sample = nullptr;
            IMFMediaBuffer *alloc_mem = nullptr;
            if (!mft_provides) {
                DWORD req_size = std::max<DWORD>(osi.cbSize, (DWORD) (stream_w * stream_h * 2));
                if (FAILED(MFCreateSample(&alloc_sample)) ||
                    FAILED(MFCreateMemoryBuffer(req_size, &alloc_mem))) {
                    SafeRelease(alloc_mem);
                    SafeRelease(alloc_sample);
                    break;
                }
                alloc_sample->AddBuffer(alloc_mem);
                out_buf.pSample = alloc_sample;
            }

            DWORD status = 0;
            HRESULT hr = mft->ProcessOutput(0, 1, &out_buf, &status);
            if (out_buf.pEvents) {
                out_buf.pEvents->Release();
            }

            if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
                SafeRelease(alloc_mem);
                SafeRelease(alloc_sample);
                if (out_buf.pSample && mft_provides) {
                    out_buf.pSample->Release();
                }
                configureOutputType();
                continue;
            }
            if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT || FAILED(hr)) {
                SafeRelease(alloc_mem);
                SafeRelease(alloc_sample);
                if (out_buf.pSample && mft_provides) {
                    out_buf.pSample->Release();
                }
                break;
            }

            IMFSample *sample = out_buf.pSample;
            if (sample) {
                IMFMediaBuffer *buf = nullptr;
                if (SUCCEEDED(sample->ConvertToContiguousBuffer(&buf)) && buf) {
                    BYTE *ptr = nullptr;
                    DWORD cur_len = 0;
                    if (SUCCEEDED(buf->Lock(&ptr, nullptr, &cur_len)) && ptr && cur_len > 0) {
                        int stride = output_stride > 0 ? output_stride : stream_w;
                        if ((int) cur_len >= stride * stream_h * 3 / 2) {
                            renderNV12(ptr, stream_w, stream_h, stride);
                            stats.frames_total += 1;
                            stats.frames_interval += 1;
                        }
                        buf->Unlock();
                    }
                    SafeRelease(buf);
                }
                if (mft_provides) {
                    sample->Release();
                }
            }
            SafeRelease(alloc_mem);
            SafeRelease(alloc_sample);
        }
    }
};

WinVideoRenderer::WinVideoRenderer() : impl_(new Impl()) {}

WinVideoRenderer::~WinVideoRenderer() {
    shutdown();
    delete impl_;
}

bool WinVideoRenderer::initialize(HWND hwnd) {
    std::lock_guard<std::mutex> lock(impl_->mu);
    return impl_->initD3D(hwnd);
}

void WinVideoRenderer::shutdown() {
    std::lock_guard<std::mutex> lock(impl_->mu);
    impl_->teardownMFT();
    impl_->releaseVideoTextures();
    SafeRelease(impl_->sampler);
    SafeRelease(impl_->ps);
    SafeRelease(impl_->vs);
    SafeRelease(impl_->rtv);
    SafeRelease(impl_->swapchain);
    SafeRelease(impl_->ctx);
    SafeRelease(impl_->device);
}

void WinVideoRenderer::resize(int width, int height) {
    std::lock_guard<std::mutex> lock(impl_->mu);
    if (!impl_->swapchain || width <= 0 || height <= 0) return;
    impl_->view_w = width;
    impl_->view_h = height;
    SafeRelease(impl_->rtv);
    impl_->swapchain->ResizeBuffers(0, (UINT) width, (UINT) height, DXGI_FORMAT_UNKNOWN, 0);
    impl_->createRenderTarget();
    impl_->clearLocked();
}

void WinVideoRenderer::clearScreen() {
    std::lock_guard<std::mutex> lock(impl_->mu);
    impl_->clearLocked();
}

void WinVideoRenderer::updateCodecAndSize(bool is_h265, int width, int height) {
    std::lock_guard<std::mutex> lock(impl_->mu);
    if (width > 0 && height > 0) {
        impl_->stream_w = width;
        impl_->stream_h = height;
        impl_->stats.width = width;
        impl_->stats.height = height;
    }
    impl_->stats.is_h265 = is_h265;
    if (impl_->current_is_h265 != is_h265) {
        impl_->teardownMFT();
    }
}

void WinVideoRenderer::enqueueAnnexBFrame(const uint8_t *data, int len, bool is_h265, uint64_t ntp_local, uint64_t local_now_ns) {
    auto t0 = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> lock(impl_->mu);

    impl_->stats.bytes_interval += (uint64_t) std::max(0, len);
    impl_->stats.last_frame_bytes = len;

    if (ntp_local > 0 && local_now_ns >= ntp_local) {
        uint64_t delta_ns = local_now_ns - ntp_local;
        if (delta_ns <= 2000000000ULL) {
            double ms = (double) delta_ns / 1000000.0;
            if (impl_->stats.net_latency_ms_ema < 0) {
                impl_->stats.net_latency_ms_ema = ms;
            } else {
                impl_->stats.net_latency_ms_ema = impl_->stats.net_latency_ms_ema * 0.85 + ms * 0.15;
            }
        }
    }

    if (!data || len < 5) {
        impl_->stats.dropped_packets += 1;
        return;
    }
    // UxPlay marks bad decryption by setting byte[0] = 1
    if (!(data[0] == 0 && data[1] == 0 && ((data[2] == 0 && data[3] == 1) || data[2] == 1))) {
        impl_->stats.dropped_packets += 1;
        return;
    }

    if (!impl_->ensureMFT(is_h265, impl_->stream_w, impl_->stream_h)) {
        impl_->stats.dropped_packets += 1;
        return;
    }

    IMFSample *in_sample = nullptr;
    IMFMediaBuffer *in_buf = nullptr;
    if (FAILED(MFCreateSample(&in_sample)) || FAILED(MFCreateMemoryBuffer((DWORD) len, &in_buf))) {
        SafeRelease(in_buf);
        SafeRelease(in_sample);
        impl_->stats.dropped_packets += 1;
        return;
    }

    BYTE *dst = nullptr;
    if (SUCCEEDED(in_buf->Lock(&dst, nullptr, nullptr)) && dst) {
        memcpy(dst, data, (size_t) len);
        in_buf->Unlock();
        in_buf->SetCurrentLength((DWORD) len);
    }
    in_sample->AddBuffer(in_buf);
    in_sample->SetSampleTime((LONGLONG) (impl_->stats.frames_total * 166666));
    in_sample->SetSampleDuration(166666);

    HRESULT hr = impl_->mft->ProcessInput(0, in_sample, 0);
    if (hr == MF_E_NOTACCEPTING) {
        impl_->drainMFTOutputs();
        hr = impl_->mft->ProcessInput(0, in_sample, 0);
    }

    SafeRelease(in_buf);
    SafeRelease(in_sample);

    if (FAILED(hr)) {
        impl_->stats.dropped_packets += 1;
        return;
    }

    impl_->drainMFTOutputs();

    auto t1 = std::chrono::steady_clock::now();
    double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    impl_->stats.decode_ms_ema = impl_->stats.decode_ms_ema == 0.0
        ? ms
        : (impl_->stats.decode_ms_ema * 0.85 + ms * 0.15);
}

void WinVideoRenderer::flush(bool remove_image) {
    std::lock_guard<std::mutex> lock(impl_->mu);
    if (impl_->mft) {
        impl_->mft->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
    }
    if (remove_image) {
        impl_->teardownMFT();
        impl_->clearLocked();
        impl_->stats.net_latency_ms_ema = -1.0;
        impl_->stats.decode_ms_ema = 0.0;
    }
}

WinVideoStats WinVideoRenderer::consumeStats() {
    std::lock_guard<std::mutex> lock(impl_->mu);
    WinVideoStats copy = impl_->stats;
    impl_->stats.bytes_interval = 0;
    impl_->stats.frames_interval = 0;
    return copy;
}

void WinVideoRenderer::resetStats() {
    std::lock_guard<std::mutex> lock(impl_->mu);
    impl_->stats = WinVideoStats{};
}
