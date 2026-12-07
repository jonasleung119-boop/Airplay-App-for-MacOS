#pragma once

#include <windows.h>
#include <stdint.h>
#include <atomic>

struct WinVideoStats {
    uint64_t frames_total = 0;
    uint64_t dropped_packets = 0;
    uint64_t bytes_interval = 0;
    uint64_t frames_interval = 0;
    double decode_ms_ema = 0.0;
    double net_latency_ms_ema = -1.0;
    int last_frame_bytes = 0;
    int width = 0;
    int height = 0;
    bool is_h265 = false;
    bool hardware_mft = false;
};

class WinVideoRenderer {
public:
    WinVideoRenderer();
    ~WinVideoRenderer();

    bool initialize(HWND hwnd);
    void shutdown();
    void resize(int width, int height);
    void clearScreen();

    void updateCodecAndSize(bool is_h265, int width, int height);
    void enqueueAnnexBFrame(const uint8_t *data, int len, bool is_h265, uint64_t ntp_local, uint64_t local_now_ns);
    void flush(bool remove_image);

    WinVideoStats consumeStats();
    void resetStats();

private:
    struct Impl;
    Impl *impl_;
};
