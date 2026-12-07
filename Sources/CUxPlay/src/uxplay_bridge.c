#include "../include/uxplay_bridge.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dnssd.h"
#include "logger.h"
#include "netutils.h"
#include "raop.h"
#include "raop_ntp.h"
#include "srp.h"
#include "stream.h"

struct ux_server_s {
    raop_t *raop;
    dnssd_t *dnssd;
    ux_callbacks_t callbacks;
    void *user_data;
    double current_volume;
    int pin_pw;
    int log_level;
    char pk_hex[128];
};

static pthread_once_t g_ux_once = PTHREAD_ONCE_INIT;

static void ux_global_init_once(void) {
#ifdef _WIN32
    netutils_init();
#endif
    ntp_global_init();
    srp_random_seed(NULL, 0);
}

static void bridge_log_cb(void *cls, int level, const char *msg) {
    ux_server_t *server = (ux_server_t *) cls;
    if (server && level <= server->log_level && server->callbacks.on_log) {
        server->callbacks.on_log(server->user_data, level, msg ? msg : "");
    }
}

static void bridge_conn_init(void *cls) {
    ux_server_t *server = (ux_server_t *) cls;
    if (server && server->callbacks.on_conn_init) {
        server->callbacks.on_conn_init(server->user_data);
    }
}

static void bridge_conn_destroy(void *cls) {
    ux_server_t *server = (ux_server_t *) cls;
    if (server && server->callbacks.on_conn_destroy) {
        server->callbacks.on_conn_destroy(server->user_data);
    }
}

static void bridge_conn_reset(void *cls, int reason) {
    ux_server_t *server = (ux_server_t *) cls;
    if (server && server->callbacks.on_conn_reset) {
        server->callbacks.on_conn_reset(server->user_data, reason);
    }
}

static void bridge_conn_feedback(void *cls) {
    (void) cls;
}

static void bridge_report_client_request(void *cls, char *deviceid, char *model, char *name, bool *admit) {
    ux_server_t *server = (ux_server_t *) cls;
    if (admit) {
        *admit = true;
    }
    if (server && server->callbacks.on_client_request) {
        server->callbacks.on_client_request(
            server->user_data,
            deviceid ? deviceid : "",
            model ? model : "",
            name ? name : "",
            admit
        );
    }
}

static void bridge_display_pin(void *cls, char *pin) {
    ux_server_t *server = (ux_server_t *) cls;
    if (server && server->callbacks.on_display_pin) {
        server->callbacks.on_display_pin(server->user_data, pin ? pin : "");
    }
}

static const char *bridge_passwd(void *cls, int *len) {
    ux_server_t *server = (ux_server_t *) cls;
    if (!len) {
        return NULL;
    }
    if (server && server->pin_pw == 1) {
        *len = -2;
    } else {
        *len = 0;
    }
    return NULL;
}

static int bridge_video_set_codec_and_size(void *cls,
                                           video_codec_t codec,
                                           unsigned short width_source,
                                           unsigned short height_source,
                                           unsigned short x_offset,
                                           unsigned short y_offset,
                                           unsigned short width,
                                           unsigned short height) {
    ux_server_t *server = (ux_server_t *) cls;
    if (server && server->callbacks.on_video_codec_and_size) {
        int is_h265 = (codec == VIDEO_CODEC_H265) ? 1 : 0;
        return server->callbacks.on_video_codec_and_size(
            server->user_data,
            is_h265,
            width_source,
            height_source,
            x_offset,
            y_offset,
            width,
            height
        );
    }
    return 0;
}

static void bridge_video_process(void *cls, raop_ntp_t *ntp, video_decode_struct *data) {
    (void) ntp;
    ux_server_t *server = (ux_server_t *) cls;
    if (server && server->callbacks.on_video_frame && data && data->data && data->data_len > 0) {
        server->callbacks.on_video_frame(
            server->user_data,
            data->is_h265 ? 1 : 0,
            data->data,
            data->data_len,
            data->nal_count,
            data->ntp_time_local,
            data->ntp_time_remote
        );
    }
}

static void bridge_video_pause(void *cls) {
    ux_server_t *server = (ux_server_t *) cls;
    if (server && server->callbacks.on_video_pause) {
        server->callbacks.on_video_pause(server->user_data);
    }
}

static void bridge_video_resume(void *cls) {
    ux_server_t *server = (ux_server_t *) cls;
    if (server && server->callbacks.on_video_resume) {
        server->callbacks.on_video_resume(server->user_data);
    }
}

static void bridge_video_flush(void *cls) {
    ux_server_t *server = (ux_server_t *) cls;
    if (server && server->callbacks.on_video_flush) {
        server->callbacks.on_video_flush(server->user_data);
    }
}

static void bridge_video_reset(void *cls, reset_type_t reset_type) {
    ux_server_t *server = (ux_server_t *) cls;
    if (server && server->callbacks.on_video_reset) {
        server->callbacks.on_video_reset(server->user_data, (int) reset_type);
    }
}

static void bridge_audio_get_format(void *cls,
                                    unsigned char *ct,
                                    unsigned short *spf,
                                    bool *usingScreen,
                                    bool *isMedia,
                                    uint64_t *audioFormat) {
    ux_server_t *server = (ux_server_t *) cls;
    if (server && server->callbacks.on_audio_format) {
        server->callbacks.on_audio_format(
            server->user_data,
            ct ? *ct : 0,
            spf ? *spf : 0,
            usingScreen ? *usingScreen : false,
            isMedia ? *isMedia : false,
            audioFormat ? *audioFormat : 0
        );
    }
}

static void bridge_audio_process(void *cls, raop_ntp_t *ntp, audio_decode_struct *data) {
    (void) ntp;
    ux_server_t *server = (ux_server_t *) cls;
    if (server && server->callbacks.on_audio_packet && data && data->data && data->data_len > 0) {
        server->callbacks.on_audio_packet(
            server->user_data,
            data->ct,
            data->data,
            data->data_len,
            data->ntp_time_local,
            data->ntp_time_remote,
            data->rtp_time,
            data->seqnum
        );
    }
}

static void bridge_audio_flush(void *cls) {
    ux_server_t *server = (ux_server_t *) cls;
    if (server && server->callbacks.on_audio_flush) {
        server->callbacks.on_audio_flush(server->user_data);
    }
}

static double bridge_audio_set_client_volume(void *cls) {
    ux_server_t *server = (ux_server_t *) cls;
    return server ? server->current_volume : 0.0;
}

static void bridge_audio_set_volume(void *cls, float volume) {
    ux_server_t *server = (ux_server_t *) cls;
    if (server) {
        server->current_volume = (double) volume;
        if (server->callbacks.on_audio_set_volume) {
            server->callbacks.on_audio_set_volume(server->user_data, volume);
        }
    }
}

static void bridge_mirror_video_running(void *cls, bool is_running) {
    ux_server_t *server = (ux_server_t *) cls;
    if (server && server->callbacks.on_mirror_running) {
        server->callbacks.on_mirror_running(server->user_data, is_running);
    }
}

ux_server_t *ux_server_start(const ux_server_config_t *config,
                             const ux_callbacks_t *callbacks,
                             void *user_data,
                             unsigned short *out_port,
                             int *out_error) {
    if (out_error) *out_error = 0;
    if (out_port) *out_port = 0;
    if (!config || !callbacks || !config->server_name || !config->device_id) {
        if (out_error) *out_error = -1;
        return NULL;
    }

    pthread_once(&g_ux_once, ux_global_init_once);

    ux_server_t *server = (ux_server_t *) calloc(1, sizeof(ux_server_t));
    if (!server) {
        if (out_error) *out_error = -2;
        return NULL;
    }

    memcpy(&server->callbacks, callbacks, sizeof(ux_callbacks_t));
    server->user_data = user_data;
    server->pin_pw = (config->pin_code >= 0) ? 1 : 0;
    server->log_level = config->log_level;

    int dnssd_error = 0;
    const char *name = config->server_name;
    server->dnssd = dnssd_init(name, (int) strlen(name), (const char *) config->hw_addr, 6, (unsigned char) server->pin_pw, &dnssd_error);
    if (!server->dnssd || dnssd_error != 0) {
        if (out_error) *out_error = dnssd_error ? dnssd_error : -3;
        free(server);
        return NULL;
    }

#if defined(__APPLE__) && defined(UXPLAY_HAVE_APPLE_P2P)
    dnssd_set_peer_to_peer(server->dnssd, config->peer_to_peer ? 1 : 0);
#endif

    // Match UxPlay's proven feature bitmask for macOS / iOS mirroring
    dnssd_set_airplay_features(server->dnssd, 0, 0);
    dnssd_set_airplay_features(server->dnssd, 1, 1);
    dnssd_set_airplay_features(server->dnssd, 2, 1);
    dnssd_set_airplay_features(server->dnssd, 3, 0);
    dnssd_set_airplay_features(server->dnssd, 4, 0);
    dnssd_set_airplay_features(server->dnssd, 5, 1);
    dnssd_set_airplay_features(server->dnssd, 6, 1);
    dnssd_set_airplay_features(server->dnssd, 7, 1);
    dnssd_set_airplay_features(server->dnssd, 8, 0);
    dnssd_set_airplay_features(server->dnssd, 9, 1);
    dnssd_set_airplay_features(server->dnssd, 10, 1);
    dnssd_set_airplay_features(server->dnssd, 11, 1);
    dnssd_set_airplay_features(server->dnssd, 12, 1);
    dnssd_set_airplay_features(server->dnssd, 13, 1);
    dnssd_set_airplay_features(server->dnssd, 14, 1);
    dnssd_set_airplay_features(server->dnssd, 15, 1);
    dnssd_set_airplay_features(server->dnssd, 16, 1);
    dnssd_set_airplay_features(server->dnssd, 17, 1);
    dnssd_set_airplay_features(server->dnssd, 18, 1);
    dnssd_set_airplay_features(server->dnssd, 19, 1);
    dnssd_set_airplay_features(server->dnssd, 20, 1);
    dnssd_set_airplay_features(server->dnssd, 21, 1);
    dnssd_set_airplay_features(server->dnssd, 22, 1);
    dnssd_set_airplay_features(server->dnssd, 23, 0);
    dnssd_set_airplay_features(server->dnssd, 24, 0);
    dnssd_set_airplay_features(server->dnssd, 25, 1);
    dnssd_set_airplay_features(server->dnssd, 26, 0);
    dnssd_set_airplay_features(server->dnssd, 27, config->legacy_pairing ? 1 : 0);
    dnssd_set_airplay_features(server->dnssd, 28, 1);
    dnssd_set_airplay_features(server->dnssd, 29, 0);
    dnssd_set_airplay_features(server->dnssd, 30, 1);
    dnssd_set_airplay_features(server->dnssd, 31, 0);
    dnssd_set_airplay_features(server->dnssd, 42, config->h265_support ? 1 : 0);

    raop_callbacks_t raop_cbs;
    memset(&raop_cbs, 0, sizeof(raop_cbs));
    raop_cbs.cls = server;
    raop_cbs.conn_init = bridge_conn_init;
    raop_cbs.conn_destroy = bridge_conn_destroy;
    raop_cbs.conn_reset = bridge_conn_reset;
    raop_cbs.conn_feedback = bridge_conn_feedback;
    raop_cbs.audio_process = bridge_audio_process;
    raop_cbs.video_process = bridge_video_process;
    raop_cbs.audio_flush = bridge_audio_flush;
    raop_cbs.video_flush = bridge_video_flush;
    raop_cbs.video_pause = bridge_video_pause;
    raop_cbs.video_resume = bridge_video_resume;
    raop_cbs.video_reset = bridge_video_reset;
    raop_cbs.video_set_codec_and_size = bridge_video_set_codec_and_size;
    raop_cbs.audio_get_format = bridge_audio_get_format;
    raop_cbs.audio_set_client_volume = bridge_audio_set_client_volume;
    raop_cbs.audio_set_volume = bridge_audio_set_volume;
    raop_cbs.report_client_request = bridge_report_client_request;
    raop_cbs.display_pin = bridge_display_pin;
    raop_cbs.passwd = bridge_passwd;
    raop_cbs.mirror_video_running = bridge_mirror_video_running;

    server->raop = raop_init(&raop_cbs);
    if (!server->raop) {
        dnssd_destroy(server->dnssd);
        free(server);
        if (out_error) *out_error = -4;
        return NULL;
    }

    raop_set_log_callback(server->raop, bridge_log_cb, server);
    raop_set_log_level(server->raop, config->log_level);

    if (raop_init2(server->raop, config->nohold, config->device_id, "") != 0) {
        raop_destroy(server->raop);
        dnssd_destroy(server->dnssd);
        free(server);
        if (out_error) *out_error = -5;
        return NULL;
    }

    unsigned short w = config->width ? config->width : (config->h265_support ? 3840 : 1920);
    unsigned short h = config->height ? config->height : (config->h265_support ? 2160 : 1080);
    unsigned short rr = config->refresh_rate ? config->refresh_rate : 60;
    unsigned short fps = config->max_fps ? config->max_fps : 60;

    raop_set_plist(server->raop, "width", (int) w);
    raop_set_plist(server->raop, "height", (int) h);
    raop_set_plist(server->raop, "refreshRate", (int) rr);
    raop_set_plist(server->raop, "maxFPS", (int) fps);
    raop_set_plist(server->raop, "overscanned", 0);

    if (config->audio_delay_micros >= 0) {
        raop_set_plist(server->raop, "audio_delay_micros", config->audio_delay_micros);
    }

    if (config->pin_code >= 0) {
        raop_set_plist(server->raop, "pin", config->pin_code);
    }

    unsigned short tcp_ports[2] = { config->mirror_port, config->port };
    unsigned short udp_ports[3] = { config->udp_ports[0], config->udp_ports[1], config->udp_ports[2] };
    raop_set_tcp_ports(server->raop, tcp_ports);
    raop_set_udp_ports(server->raop, udp_ports);

    unsigned short bound_port = config->port;
    if (raop_start_httpd(server->raop, &bound_port) < 0) {
        raop_destroy(server->raop);
        dnssd_destroy(server->dnssd);
        free(server);
        if (out_error) *out_error = -6;
        return NULL;
    }

    raop_set_port(server->raop, bound_port);
    raop_set_dnssd(server->raop, server->dnssd);
    if (server->dnssd->pk) {
        snprintf(server->pk_hex, sizeof(server->pk_hex), "%s", server->dnssd->pk);
    }

    int reg_err = dnssd_register_raop(server->dnssd, bound_port);
    if (reg_err != 0) {
        raop_destroy(server->raop);
        dnssd_destroy(server->dnssd);
        free(server);
        if (out_error) *out_error = reg_err;
        return NULL;
    }

    reg_err = dnssd_register_airplay(server->dnssd, bound_port);
    if (reg_err != 0) {
        dnssd_unregister_raop(server->dnssd);
        raop_destroy(server->raop);
        dnssd_destroy(server->dnssd);
        free(server);
        if (out_error) *out_error = reg_err;
        return NULL;
    }

    if (out_port) {
        *out_port = bound_port;
    }
    return server;
}

void ux_server_stop(ux_server_t *server) {
    if (!server) {
        return;
    }
    if (server->dnssd) {
        dnssd_unregister_raop(server->dnssd);
        dnssd_unregister_airplay(server->dnssd);
    }
    if (server->raop) {
        raop_destroy(server->raop);
        server->raop = NULL;
    }
    if (server->dnssd) {
        dnssd_destroy(server->dnssd);
        server->dnssd = NULL;
    }
    free(server);
}

void ux_server_disconnect(ux_server_t *server) {
    if (server && server->raop) {
        raop_remove_known_connections(server->raop);
    }
}

void ux_server_set_log_level(ux_server_t *server, int level) {
    if (server && server->raop) {
        server->log_level = level;
        raop_set_log_level(server->raop, level);
    }
}

int ux_server_get_dnssd_fd(ux_server_t *server, int service) {
#ifdef EXTERNAL_DNS_SD
    if (!server || !server->dnssd) {
        return -1;
    }
    return dnssd_get_service_fd(server->dnssd, service);
#else
    (void) server;
    (void) service;
    return -1;
#endif
}

int ux_server_process_dnssd(ux_server_t *server, int service) {
#ifdef EXTERNAL_DNS_SD
    if (!server || !server->dnssd) {
        return -1;
    }
    return dnssd_process_service(server->dnssd, service);
#else
    (void) server;
    (void) service;
    return 0;
#endif
}

const char *ux_server_get_pk(ux_server_t *server) {
    if (!server) {
        return "";
    }
    return server->pk_hex;
}

uint64_t ux_server_get_features(ux_server_t *server) {
    if (!server || !server->dnssd) {
        return 0;
    }
    return dnssd_get_airplay_features(server->dnssd);
}

uint64_t ux_get_local_time_ns(void) {
    return get_local_time();
}
