#ifndef UXPLAY_BRIDGE_H
#define UXPLAY_BRIDGE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ux_server_s ux_server_t;

typedef struct ux_server_config_s {
    const char *server_name;
    uint8_t hw_addr[6];
    const char *device_id;       // e.g. "AA:BB:CC:DD:EE:FF"
    unsigned short port;         // 0 for ephemeral port
    unsigned short mirror_port;  // 0 for ephemeral port
    unsigned short udp_ports[3]; // {timing, control, data}, 0 for ephemeral
    unsigned short width;        // 0 for default
    unsigned short height;       // 0 for default
    unsigned short refresh_rate; // 0 for default (60)
    unsigned short max_fps;      // 0 for default (60)
    bool h265_support;
    bool legacy_pairing;
    bool peer_to_peer;
    int nohold;
    int pin_code;                // -1 to disable PIN, or 0..9999
    int log_level;               // 0=none..7=debug
    int audio_delay_micros;      // -1 for default (250000), or e.g. 50000 for low latency
} ux_server_config_t;

typedef struct ux_callbacks_s {
    void (*on_log)(void *user_data, int level, const char *msg);
    void (*on_conn_init)(void *user_data);
    void (*on_conn_destroy)(void *user_data);
    void (*on_conn_reset)(void *user_data, int reason);
    void (*on_client_request)(void *user_data, const char *device_id, const char *model, const char *name, bool *admit);
    void (*on_display_pin)(void *user_data, const char *pin);
    int  (*on_video_codec_and_size)(void *user_data, int is_h265,
                                    unsigned short width_source, unsigned short height_source,
                                    unsigned short x_offset, unsigned short y_offset,
                                    unsigned short width, unsigned short height);
    void (*on_video_frame)(void *user_data, int is_h265,
                           const unsigned char *data, int data_len, int nal_count,
                           uint64_t ntp_local, uint64_t ntp_remote);
    void (*on_video_pause)(void *user_data);
    void (*on_video_resume)(void *user_data);
    void (*on_video_flush)(void *user_data);
    void (*on_video_reset)(void *user_data, int reset_type);
    void (*on_audio_format)(void *user_data, unsigned char ct, unsigned short spf,
                            bool using_screen, bool is_media, uint64_t audio_format);
    void (*on_audio_packet)(void *user_data, unsigned char ct,
                            const unsigned char *data, int data_len,
                            uint64_t ntp_local, uint64_t ntp_remote,
                            uint32_t rtp_time, unsigned short seqnum);
    void (*on_audio_flush)(void *user_data);
    void (*on_audio_set_volume)(void *user_data, float db_volume);
    void (*on_mirror_running)(void *user_data, bool is_running);
} ux_callbacks_t;

ux_server_t *ux_server_start(const ux_server_config_t *config,
                             const ux_callbacks_t *callbacks,
                             void *user_data,
                             unsigned short *out_port,
                             int *out_error);

void ux_server_stop(ux_server_t *server);
void ux_server_disconnect(ux_server_t *server);
void ux_server_set_log_level(ux_server_t *server, int level);
int ux_server_get_dnssd_fd(ux_server_t *server, int service);
int ux_server_process_dnssd(ux_server_t *server, int service);
const char *ux_server_get_pk(ux_server_t *server);
uint64_t ux_server_get_features(ux_server_t *server);
uint64_t ux_get_local_time_ns(void);

#ifdef __cplusplus
}
#endif

#endif
