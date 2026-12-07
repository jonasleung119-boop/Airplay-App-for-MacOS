#include "win_audio.h"

#include <windows.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mftransform.h>

#ifdef HAVE_FDK_AAC
#include <fdk-aac/aacdecoder_lib.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>
#include <vector>

namespace {

const GUID kCLSID_MMDeviceEnumerator = {0xbcde0395, 0xe52f, 0x467c, {0x8e, 0x3d, 0xc4, 0x57, 0x92, 0x91, 0x69, 0x2e}};
const GUID kIID_IMMDeviceEnumerator = {0xa95664d2, 0x9614, 0x4f35, {0xa7, 0x46, 0xde, 0x8d, 0xb6, 0x36, 0x17, 0xe6}};
const GUID kIID_IAudioClient = {0x1cb9ad4c, 0xdbfa, 0x4c32, {0xb1, 0x78, 0xc2, 0xf5, 0x68, 0xa7, 0x03, 0xb2}};
const GUID kIID_IAudioRenderClient = {0xf294acfc, 0x3146, 0x4483, {0xa7, 0xbf, 0xad, 0xdc, 0xa7, 0xc2, 0x60, 0xe2}};

const GUID kMFMediaType_Audio = {0x73647561, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
const GUID kMFAudioFormat_PCM = {0x00000001, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
const GUID kMFAudioFormat_ALAC = {0x00006C61, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
const GUID kMFAudioFormat_AAC = {0x00001610, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
const GUID kMFTCategory_AudioDecoder = {0x9ea73fb4, 0xef7a, 0x4559, {0x8d, 0x5d, 0x71, 0x9d, 0x8f, 0x04, 0x26, 0xc7}};

const GUID kMF_MT_MAJOR_TYPE_A = {0x48eba18e, 0xf8c9, 0x4687, {0xbf, 0x11, 0x0a, 0x74, 0xc9, 0xf9, 0x6a, 0x8f}};
const GUID kMF_MT_SUBTYPE_A = {0xf7e34c9a, 0x42e8, 0x4714, {0xb7, 0x4b, 0xcb, 0x29, 0xd7, 0x2c, 0x35, 0xe5}};
const GUID kMF_MT_AUDIO_NUM_CHANNELS = {0x37e48bf5, 0x645e, 0x4c5b, {0x89, 0xde, 0xad, 0xa9, 0xe2, 0x9b, 0x69, 0x6a}};
const GUID kMF_MT_AUDIO_SAMPLES_PER_SECOND = {0x5faeeae7, 0x0290, 0x4c31, {0x9e, 0x8a, 0xc5, 0x34, 0xf6, 0x8d, 0x9d, 0xba}};
const GUID kMF_MT_AUDIO_BITS_PER_SAMPLE = {0xf2deb57f, 0x40fa, 0x4764, {0xaa, 0x33, 0xed, 0x4f, 0x2d, 0x1f, 0xf6, 0x69}};
const GUID kMF_MT_USER_DATA = {0xb6bc765f, 0x4c3b, 0x40a4, {0xbd, 0x51, 0x25, 0x35, 0xb6, 0x6f, 0xe0, 0x9d}};

#ifndef AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM
#define AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM 0x80000000
#endif
#ifndef AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY
#define AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY 0x08000000
#endif

template <typename T>
void SafeRelease(T *&ptr) {
    if (ptr) {
        ptr->Release();
        ptr = nullptr;
    }
}

} // namespace

struct WinAudioRenderer::Impl {
    std::mutex mu;
    bool com_initialized = false;

    IAudioClient *audio_client = nullptr;
    IAudioRenderClient *render_client = nullptr;
    UINT32 buffer_frames = 0;
    bool wasapi_started = false;

    uint8_t current_ct = 0;
#ifdef HAVE_FDK_AAC
    HANDLE_AACDECODER fdk_dec = nullptr;
#endif
    IMFTransform *mf_dec = nullptr;

    bool low_latency = true;
    float airplay_vol = 1.0f;
    float user_vol = 1.0f;
    bool muted = false;

    std::vector<int16_t> pcm_scratch;
    WinAudioStats stats;

    void ensureCOM() {
        if (!com_initialized) {
            CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            com_initialized = true;
        }
    }

    bool ensureWASAPI() {
        if (audio_client && render_client) {
            return true;
        }
        ensureCOM();

        IMMDeviceEnumerator *enumerator = nullptr;
        IMMDevice *device = nullptr;
        HRESULT hr = CoCreateInstance(kCLSID_MMDeviceEnumerator, nullptr, CLSCTX_ALL, kIID_IMMDeviceEnumerator, (void **) &enumerator);
        if (FAILED(hr) || !enumerator) return false;

        hr = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device);
        SafeRelease(enumerator);
        if (FAILED(hr) || !device) return false;

        hr = device->Activate(kIID_IAudioClient, CLSCTX_ALL, nullptr, (void **) &audio_client);
        SafeRelease(device);
        if (FAILED(hr) || !audio_client) return false;

        WAVEFORMATEX wfx{};
        wfx.wFormatTag = WAVE_FORMAT_PCM;
        wfx.nChannels = 2;
        wfx.nSamplesPerSec = 44100;
        wfx.wBitsPerSample = 16;
        wfx.nBlockAlign = 4;
        wfx.nAvgBytesPerSec = 44100 * 4;

        REFERENCE_TIME buffer_duration = 1000000; // 100ms ring buffer
        DWORD flags = AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
        hr = audio_client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, buffer_duration, 0, &wfx, nullptr);
        if (FAILED(hr)) {
            SafeRelease(audio_client);
            return false;
        }

        audio_client->GetBufferSize(&buffer_frames);
        hr = audio_client->GetService(kIID_IAudioRenderClient, (void **) &render_client);
        if (FAILED(hr) || !render_client) {
            SafeRelease(audio_client);
            return false;
        }

        hr = audio_client->Start();
        wasapi_started = SUCCEEDED(hr);
        return wasapi_started;
    }

    void teardownDecoder() {
#ifdef HAVE_FDK_AAC
        if (fdk_dec) {
            aacDecoder_Close(fdk_dec);
            fdk_dec = nullptr;
        }
#endif
        if (mf_dec) {
            mf_dec->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
            mf_dec->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
            SafeRelease(mf_dec);
        }
        current_ct = 0;
    }

    void teardownWASAPI() {
        if (audio_client && wasapi_started) {
            audio_client->Stop();
            audio_client->Reset();
            wasapi_started = false;
        }
        SafeRelease(render_client);
        SafeRelease(audio_client);
        buffer_frames = 0;
    }

    bool ensureDecoder(uint8_t ct) {
        if (current_ct == ct && (ct == 1 ||
#ifdef HAVE_FDK_AAC
            fdk_dec != nullptr ||
#endif
            mf_dec != nullptr)) {
            return true;
        }

        teardownDecoder();
        current_ct = ct;
        stats.compression_type = ct;

        if (ct == 1) {
            return true;
        }

#ifdef HAVE_FDK_AAC
        if (ct == 4 || ct == 8) {
            fdk_dec = aacDecoder_Open(TT_MP4_RAW, 1);
            if (!fdk_dec) return false;
            const UCHAR asc_lc[2] = {0x12, 0x10};
            const UCHAR asc_eld[4] = {0xF8, 0xE8, 0x50, 0x00};
            UCHAR *conf[1] = {(UCHAR *) (ct == 8 ? asc_eld : asc_lc)};
            UINT conf_len[1] = {(UINT) (ct == 8 ? sizeof(asc_eld) : sizeof(asc_lc))};
            if (aacDecoder_ConfigRaw(fdk_dec, conf, conf_len) != AAC_DEC_OK) {
                aacDecoder_Close(fdk_dec);
                fdk_dec = nullptr;
                return false;
            }
            return true;
        }
#endif

        // Media Foundation fallback (ALAC ct=2, or AAC-LC ct=4)
        ensureCOM();
        GUID sub = (ct == 2) ? kMFAudioFormat_ALAC : kMFAudioFormat_AAC;
        MFT_REGISTER_TYPE_INFO in_info{kMFMediaType_Audio, sub};
        IMFActivate **acts = nullptr;
        UINT32 cnt = 0;
        if (FAILED(MFTEnumEx(kMFTCategory_AudioDecoder, MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_ASYNCMFT | MFT_ENUM_FLAG_SORTANDFILTER, &in_info, nullptr, &acts, &cnt)) || cnt == 0 || !acts) {
            return false;
        }
        for (UINT32 i = 0; i < cnt; ++i) {
            IMFTransform *cand = nullptr;
            if (SUCCEEDED(acts[i]->ActivateObject(IID_PPV_ARGS(&cand))) && cand) {
                mf_dec = cand;
                break;
            }
        }
        for (UINT32 i = 0; i < cnt; ++i) acts[i]->Release();
        CoTaskMemFree(acts);
        if (!mf_dec) return false;

        IMFMediaType *in_mt = nullptr;
        if (FAILED(MFCreateMediaType(&in_mt))) {
            SafeRelease(mf_dec);
            return false;
        }
        in_mt->SetGUID(kMF_MT_MAJOR_TYPE_A, kMFMediaType_Audio);
        in_mt->SetGUID(kMF_MT_SUBTYPE_A, sub);
        in_mt->SetUINT32(kMF_MT_AUDIO_NUM_CHANNELS, 2);
        in_mt->SetUINT32(kMF_MT_AUDIO_SAMPLES_PER_SECOND, 44100);
        in_mt->SetUINT32(kMF_MT_AUDIO_BITS_PER_SAMPLE, 16);
        if (ct == 2) {
            const uint8_t alac_cookie[36] = {
                0x00, 0x00, 0x00, 0x24, 0x61, 0x6C, 0x61, 0x63,
                0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x60,
                0x00, 0x10, 0x28, 0x0A, 0x0E, 0x02, 0x00, 0xFF,
                0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                0x00, 0x00, 0xAC, 0x44
            };
            in_mt->SetBlob(kMF_MT_USER_DATA, alac_cookie, sizeof(alac_cookie));
        }
        HRESULT hr = mf_dec->SetInputType(0, in_mt, 0);
        SafeRelease(in_mt);
        if (FAILED(hr)) {
            SafeRelease(mf_dec);
            return false;
        }

        // Choose 16-bit PCM output
        bool set_out = false;
        for (DWORD idx = 0;; ++idx) {
            IMFMediaType *out_mt = nullptr;
            if (FAILED(mf_dec->GetOutputAvailableType(0, idx, &out_mt)) || !out_mt) {
                SafeRelease(out_mt);
                break;
            }
            GUID out_sub{};
            UINT32 bps = 0;
            if (SUCCEEDED(out_mt->GetGUID(kMF_MT_SUBTYPE_A, &out_sub)) &&
                out_sub == kMFAudioFormat_PCM &&
                SUCCEEDED(out_mt->GetUINT32(kMF_MT_AUDIO_BITS_PER_SAMPLE, &bps)) &&
                bps == 16) {
                if (SUCCEEDED(mf_dec->SetOutputType(0, out_mt, 0))) {
                    set_out = true;
                    SafeRelease(out_mt);
                    break;
                }
            }
            SafeRelease(out_mt);
        }
        if (!set_out) {
            SafeRelease(mf_dec);
            return false;
        }
        mf_dec->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
        mf_dec->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
        return true;
    }

    void writePCMToWASAPI(const int16_t *samples, int frame_count) {
        if (!samples || frame_count <= 0) return;
        if (!ensureWASAPI()) return;

        UINT32 padding = 0;
        if (FAILED(audio_client->GetCurrentPadding(&padding))) return;
        stats.padding_frames = padding;

        UINT32 max_backlog = low_latency ? 2600 : 8820; // ~59ms vs ~200ms
        if (padding > max_backlog) {
            stats.dropped_backlog += 1;
            return;
        }

        UINT32 avail = buffer_frames > padding ? (buffer_frames - padding) : 0;
        UINT32 to_write = std::min<UINT32>((UINT32) frame_count, avail);
        if (to_write == 0) return;

        BYTE *dst_bytes = nullptr;
        if (SUCCEEDED(render_client->GetBuffer(to_write, &dst_bytes)) && dst_bytes) {
            float gain = muted ? 0.0f : (airplay_vol * user_vol);
            int16_t *dst = (int16_t *) dst_bytes;
            if (std::abs(gain - 1.0f) < 0.001f) {
                memcpy(dst, samples, (size_t) to_write * 4);
            } else if (gain <= 0.0001f) {
                memset(dst, 0, (size_t) to_write * 4);
            } else {
                int total_samples = (int) to_write * 2;
                for (int i = 0; i < total_samples; ++i) {
                    int v = (int) ((float) samples[i] * gain);
                    dst[i] = (int16_t) std::clamp(v, -32768, 32767);
                }
            }
            render_client->ReleaseBuffer(to_write, 0);
        }
    }
};

WinAudioRenderer::WinAudioRenderer() : impl_(new Impl()) {}

WinAudioRenderer::~WinAudioRenderer() {
    stop();
    if (impl_->com_initialized) {
        CoUninitialize();
        impl_->com_initialized = false;
    }
    delete impl_;
}

void WinAudioRenderer::setLowLatencyMode(bool enabled) {
    std::lock_guard<std::mutex> lock(impl_->mu);
    impl_->low_latency = enabled;
}

void WinAudioRenderer::setAirPlayVolumeDB(float db) {
    std::lock_guard<std::mutex> lock(impl_->mu);
    impl_->stats.airplay_db = db;
    if (db <= -144.0f) {
        impl_->airplay_vol = 0.0f;
    } else {
        double lin = std::pow(10.0, (double) db / 20.0);
        impl_->airplay_vol = (float) std::clamp(lin, 0.0, 1.0);
    }
}

void WinAudioRenderer::setUserVolume(float volume, bool muted) {
    std::lock_guard<std::mutex> lock(impl_->mu);
    impl_->user_vol = std::clamp(volume, 0.0f, 1.0f);
    impl_->muted = muted;
}

void WinAudioRenderer::configureFormat(uint8_t ct) {
    std::lock_guard<std::mutex> lock(impl_->mu);
    impl_->ensureDecoder(ct);
}

void WinAudioRenderer::enqueuePacket(uint8_t ct, const uint8_t *data, int len) {
    if (!data || len <= 0) return;
    std::lock_guard<std::mutex> lock(impl_->mu);

    impl_->stats.bytes_interval += (uint64_t) len;
    if (!impl_->ensureDecoder(ct)) return;

    if (ct == 1) {
        int frames = len / 4;
        impl_->writePCMToWASAPI((const int16_t *) data, frames);
        impl_->stats.packets_total += 1;
        impl_->stats.packets_interval += 1;
        return;
    }

#ifdef HAVE_FDK_AAC
    if ((ct == 4 || ct == 8) && impl_->fdk_dec) {
        UCHAR *in_ptr = (UCHAR *) data;
        UINT in_size = (UINT) len;
        UINT valid = in_size;
        if (aacDecoder_Fill(impl_->fdk_dec, &in_ptr, &in_size, &valid) != AAC_DEC_OK) {
            return;
        }
        impl_->pcm_scratch.resize(2048 * 2);
        AAC_DECODER_ERROR err = aacDecoder_DecodeFrame(impl_->fdk_dec, (INT_PCM *) impl_->pcm_scratch.data(), (INT) impl_->pcm_scratch.size(), 0);
        if (err == AAC_DEC_OK) {
            CStreamInfo *info = aacDecoder_GetStreamInfo(impl_->fdk_dec);
            int frames = info ? info->frameSize : (ct == 8 ? 480 : 1024);
            impl_->writePCMToWASAPI(impl_->pcm_scratch.data(), frames);
            impl_->stats.packets_total += 1;
            impl_->stats.packets_interval += 1;
        }
        return;
    }
#endif

    if (impl_->mf_dec) {
        IMFSample *in_s = nullptr;
        IMFMediaBuffer *in_b = nullptr;
        if (FAILED(MFCreateSample(&in_s)) || FAILED(MFCreateMemoryBuffer((DWORD) len, &in_b))) {
            SafeRelease(in_b);
            SafeRelease(in_s);
            return;
        }
        BYTE *dst = nullptr;
        if (SUCCEEDED(in_b->Lock(&dst, nullptr, nullptr)) && dst) {
            memcpy(dst, data, (size_t) len);
            in_b->Unlock();
            in_b->SetCurrentLength((DWORD) len);
        }
        in_s->AddBuffer(in_b);
        HRESULT hr = impl_->mf_dec->ProcessInput(0, in_s, 0);
        SafeRelease(in_b);
        SafeRelease(in_s);
        if (FAILED(hr)) return;

        for (;;) {
            MFT_OUTPUT_STREAM_INFO osi{};
            if (FAILED(impl_->mf_dec->GetOutputStreamInfo(0, &osi))) break;
            bool mft_alloc = (osi.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) != 0;
            MFT_OUTPUT_DATA_BUFFER out_d{};
            IMFSample *out_s = nullptr;
            IMFMediaBuffer *out_b = nullptr;
            if (!mft_alloc) {
                if (FAILED(MFCreateSample(&out_s)) || FAILED(MFCreateMemoryBuffer(std::max<DWORD>(osi.cbSize, 16384), &out_b))) {
                    SafeRelease(out_b);
                    SafeRelease(out_s);
                    break;
                }
                out_s->AddBuffer(out_b);
                out_d.pSample = out_s;
            }
            DWORD st = 0;
            hr = impl_->mf_dec->ProcessOutput(0, 1, &out_d, &st);
            if (out_d.pEvents) out_d.pEvents->Release();
            if (FAILED(hr)) {
                SafeRelease(out_b);
                SafeRelease(out_s);
                if (out_d.pSample && mft_alloc) out_d.pSample->Release();
                break;
            }
            if (out_d.pSample) {
                IMFMediaBuffer *mb = nullptr;
                if (SUCCEEDED(out_d.pSample->ConvertToContiguousBuffer(&mb)) && mb) {
                    BYTE *p = nullptr;
                    DWORD cl = 0;
                    if (SUCCEEDED(mb->Lock(&p, nullptr, &cl)) && p && cl >= 4) {
                        impl_->writePCMToWASAPI((const int16_t *) p, (int) (cl / 4));
                        impl_->stats.packets_total += 1;
                        impl_->stats.packets_interval += 1;
                        mb->Unlock();
                    }
                    SafeRelease(mb);
                }
                if (mft_alloc) out_d.pSample->Release();
            }
            SafeRelease(out_b);
            SafeRelease(out_s);
        }
    }
}

void WinAudioRenderer::flush() {
    std::lock_guard<std::mutex> lock(impl_->mu);
    if (impl_->audio_client && impl_->wasapi_started) {
        impl_->audio_client->Stop();
        impl_->audio_client->Reset();
        impl_->audio_client->Start();
    }
    if (impl_->mf_dec) {
        impl_->mf_dec->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
    }
}

void WinAudioRenderer::stop() {
    std::lock_guard<std::mutex> lock(impl_->mu);
    impl_->teardownDecoder();
    impl_->teardownWASAPI();
}

WinAudioStats WinAudioRenderer::consumeStats() {
    std::lock_guard<std::mutex> lock(impl_->mu);
    WinAudioStats copy = impl_->stats;
    impl_->stats.bytes_interval = 0;
    impl_->stats.packets_interval = 0;
    return copy;
}

void WinAudioRenderer::resetStats() {
    std::lock_guard<std::mutex> lock(impl_->mu);
    impl_->stats = WinAudioStats{};
}
