#pragma once

#include <stdint.h>

struct WinAudioStats {
    uint8_t compression_type = 0;
    uint64_t packets_total = 0;
    uint64_t packets_interval = 0;
    uint64_t bytes_interval = 0;
    uint64_t dropped_backlog = 0;
    uint32_t padding_frames = 0;
    float airplay_db = 0.0f;
};

class WinAudioRenderer {
public:
    WinAudioRenderer();
    ~WinAudioRenderer();

    void setLowLatencyMode(bool enabled);
    void setAirPlayVolumeDB(float db);
    void setUserVolume(float volume, bool muted);

    void configureFormat(uint8_t ct);
    void enqueuePacket(uint8_t ct, const uint8_t *data, int len);
    void flush();
    void stop();

    WinAudioStats consumeStats();
    void resetStats();

private:
    struct Impl;
    Impl *impl_;
};
