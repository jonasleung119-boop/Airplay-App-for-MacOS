#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>

#include "../Sources/CUxPlay/src/compat.h"
#include "../Sources/CUxPlay/src/dnssdint.h"
#include "../Sources/CUxPlay/src/netutils.h"
#include "../Sources/CUxPlay/src/utils.h"
#include "../Sources/CUxPlay/src/mdnsd/mdnsd.h"
#include "bridge_protocol.h"

#ifdef _WIN32
typedef SOCKET sock_t;
#define INVALID_SOCK INVALID_SOCKET
#else
typedef int sock_t;
#define INVALID_SOCK (-1)
#endif

#define MAX_CHANNELS 64

typedef struct {
    sock_t sock;
    uint32_t chan_id;
    int active;
} bridge_chan_t;

typedef struct {
    sock_t tunnel_sock;
    mutex_handle_t send_mu;
    mutex_handle_t chan_mu;
    bridge_chan_t channels[MAX_CHANNELS];
    uint32_t next_chan_id;
    volatile int running;

    sock_t ctrl_listen;
    sock_t mirror_listen;
    sock_t udp_socks[3];
    mdnsd_t *mdnsd;
} bridge_session_t;

static int send_all(sock_t s, const uint8_t *buf, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        int r = (int) send(s, (const char *) (buf + sent), (int) (len - sent), 0);
        if (r <= 0) return -1;
        sent += (size_t) r;
    }
    return 0;
}

static int recv_all(sock_t s, uint8_t *buf, size_t len) {
    size_t got = 0;
    while (got < len) {
        int r = (int) recv(s, (char *) (buf + got), (int) (len - got), 0);
        if (r <= 0) return -1;
        got += (size_t) r;
    }
    return 0;
}

static int send_frame(bridge_session_t *sess, uint8_t type, uint8_t flags, uint32_t chan_id, const uint8_t *payload, uint32_t len) {
    uint8_t *pkt = (uint8_t *) malloc(sizeof(bridge_frame_hdr_t) + len);
    if (!pkt) return -1;
    bridge_frame_hdr_t hdr;
    hdr.type = type;
    hdr.flags = flags;
    hdr.reserved = 0;
    hdr.channel_id = htonl(chan_id);
    hdr.length = htonl(len);
    memcpy(pkt, &hdr, sizeof(hdr));
    if (len > 0 && payload) {
        memcpy(pkt + sizeof(hdr), payload, len);
    }
    MUTEX_LOCK(sess->send_mu);
    int rc = send_all(sess->tunnel_sock, pkt, sizeof(hdr) + len);
    MUTEX_UNLOCK(sess->send_mu);
    free(pkt);
    return rc;
}

static sock_t bind_tcp_port(uint16_t port) {
    sock_t s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCK) return INVALID_SOCK;
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char *) &one, sizeof(one));
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(port);
    if (bind(s, (struct sockaddr *) &addr, sizeof(addr)) != 0 || listen(s, 16) != 0) {
        CLOSESOCKET(s);
        return INVALID_SOCK;
    }
    return s;
}

static sock_t bind_udp_port(uint16_t port) {
    sock_t s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCK) return INVALID_SOCK;
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char *) &one, sizeof(one));
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(port);
    if (bind(s, (struct sockaddr *) &addr, sizeof(addr)) != 0) {
        CLOSESOCKET(s);
        return INVALID_SOCK;
    }
    return s;
}

typedef struct {
    bridge_session_t *sess;
    sock_t client_sock;
    uint32_t chan_id;
} chan_thread_arg_t;

static THREAD_RETVAL chan_reader_thread(void *arg) {
    chan_thread_arg_t *cta = (chan_thread_arg_t *) arg;
    bridge_session_t *sess = cta->sess;
    sock_t s = cta->client_sock;
    uint32_t chan_id = cta->chan_id;
    free(cta);

    uint8_t *buf = (uint8_t *) malloc(65536);
    if (buf) {
        while (sess->running) {
            int r = (int) recv(s, (char *) buf, 65536, 0);
            if (r <= 0) break;
            if (send_frame(sess, BRIDGE_MSG_TCP_DATA, 0, chan_id, buf, (uint32_t) r) != 0) {
                break;
            }
        }
        free(buf);
    }

    send_frame(sess, BRIDGE_MSG_TCP_CLOSE, 0, chan_id, NULL, 0);
    MUTEX_LOCK(sess->chan_mu);
    for (int i = 0; i < MAX_CHANNELS; i++) {
        if (sess->channels[i].active && sess->channels[i].chan_id == chan_id) {
            CLOSESOCKET(sess->channels[i].sock);
            sess->channels[i].sock = INVALID_SOCK;
            sess->channels[i].active = 0;
            break;
        }
    }
    MUTEX_UNLOCK(sess->chan_mu);
    return 0;
}

static void accept_into_tunnel(bridge_session_t *sess, sock_t listen_sock, uint8_t kind) {
    sock_t c = accept(listen_sock, NULL, NULL);
    if (c == INVALID_SOCK) return;
    int one = 1;
    setsockopt(c, IPPROTO_TCP, TCP_NODELAY, (const char *) &one, sizeof(one));

    uint32_t chan_id = 0;
    MUTEX_LOCK(sess->chan_mu);
    for (int i = 0; i < MAX_CHANNELS; i++) {
        if (!sess->channels[i].active) {
            chan_id = ++sess->next_chan_id;
            sess->channels[i].active = 1;
            sess->channels[i].chan_id = chan_id;
            sess->channels[i].sock = c;
            break;
        }
    }
    MUTEX_UNLOCK(sess->chan_mu);

    if (chan_id == 0) {
        CLOSESOCKET(c);
        return;
    }

    if (send_frame(sess, BRIDGE_MSG_TCP_OPEN, 0, chan_id, &kind, 1) != 0) {
        MUTEX_LOCK(sess->chan_mu);
        for (int i = 0; i < MAX_CHANNELS; i++) {
            if (sess->channels[i].active && sess->channels[i].chan_id == chan_id) {
                sess->channels[i].active = 0;
                sess->channels[i].sock = INVALID_SOCK;
            }
        }
        MUTEX_UNLOCK(sess->chan_mu);
        CLOSESOCKET(c);
        return;
    }

    chan_thread_arg_t *cta = (chan_thread_arg_t *) calloc(1, sizeof(chan_thread_arg_t));
    if (!cta) {
        CLOSESOCKET(c);
        return;
    }
    cta->sess = sess;
    cta->client_sock = c;
    cta->chan_id = chan_id;
    thread_handle_t th;
    THREAD_CREATE(th, chan_reader_thread, cta);
#ifndef _WIN32
    if (th) pthread_detach(th);
#else
    if (th) pthread_detach(th);
#endif
}

static THREAD_RETVAL listener_thread(void *arg) {
    bridge_session_t *sess = (bridge_session_t *) arg;
    uint8_t udp_buf[4096];

    while (sess->running) {
        fd_set rfds;
        FD_ZERO(&rfds);
        int maxfd = 0;

        if (sess->ctrl_listen != INVALID_SOCK) {
            FD_SET(sess->ctrl_listen, &rfds);
            if ((int) sess->ctrl_listen + 1 > maxfd) maxfd = (int) sess->ctrl_listen + 1;
        }
        if (sess->mirror_listen != INVALID_SOCK) {
            FD_SET(sess->mirror_listen, &rfds);
            if ((int) sess->mirror_listen + 1 > maxfd) maxfd = (int) sess->mirror_listen + 1;
        }
        for (int i = 0; i < 3; i++) {
            if (sess->udp_socks[i] != INVALID_SOCK) {
                FD_SET(sess->udp_socks[i], &rfds);
                if ((int) sess->udp_socks[i] + 1 > maxfd) maxfd = (int) sess->udp_socks[i] + 1;
            }
        }

        struct timeval tv = {0, 100000};
        int r = select(maxfd, &rfds, NULL, NULL, &tv);
        if (r <= 0) continue;

        if (sess->ctrl_listen != INVALID_SOCK && FD_ISSET(sess->ctrl_listen, &rfds)) {
            accept_into_tunnel(sess, sess->ctrl_listen, 0);
        }
        if (sess->mirror_listen != INVALID_SOCK && FD_ISSET(sess->mirror_listen, &rfds)) {
            accept_into_tunnel(sess, sess->mirror_listen, 1);
        }
        for (int i = 0; i < 3; i++) {
            if (sess->udp_socks[i] != INVALID_SOCK && FD_ISSET(sess->udp_socks[i], &rfds)) {
                int n = (int) recvfrom(sess->udp_socks[i], (char *) (udp_buf + 1), sizeof(udp_buf) - 1, 0, NULL, NULL);
                if (n > 0) {
                    udp_buf[0] = (uint8_t) i;
                    send_frame(sess, BRIDGE_MSG_UDP_PACKET, 0, 0, udp_buf, (uint32_t) (n + 1));
                }
            }
        }
    }
    return 0;
}

static uint16_t read_be16(const uint8_t *buf, size_t *off) {
    uint16_t v;
    memcpy(&v, buf + *off, 2);
    *off += 2;
    return ntohs(v);
}

static uint32_t read_be32(const uint8_t *buf, size_t *off) {
    uint32_t v;
    memcpy(&v, buf + *off, 4);
    *off += 4;
    return ntohl(v);
}

static void run_tunnel_session(sock_t tunnel_sock) {
    int one = 1;
    setsockopt(tunnel_sock, IPPROTO_TCP, TCP_NODELAY, (const char *) &one, sizeof(one));

    bridge_frame_hdr_t hdr;
    if (recv_all(tunnel_sock, (uint8_t *) &hdr, sizeof(hdr)) != 0 || hdr.type != BRIDGE_MSG_HELLO) {
        CLOSESOCKET(tunnel_sock);
        return;
    }

    uint32_t len = ntohl(hdr.length);
    if (len < 29 || len > 4096) {
        CLOSESOCKET(tunnel_sock);
        return;
    }
    uint8_t *hello = (uint8_t *) malloc(len);
    if (!hello || recv_all(tunnel_sock, hello, len) != 0) {
        free(hello);
        CLOSESOCKET(tunnel_sock);
        return;
    }

    size_t off = 0;
    uint16_t ctrl_port = read_be16(hello, &off);
    uint16_t mirror_port = read_be16(hello, &off);
    uint16_t udp_ports[3];
    udp_ports[0] = read_be16(hello, &off);
    udp_ports[1] = read_be16(hello, &off);
    udp_ports[2] = read_be16(hello, &off);
    uint32_t feat_hi = read_be32(hello, &off);
    uint32_t feat_lo = read_be32(hello, &off);
    uint8_t pin_pw = hello[off++];
    uint8_t hw_addr[6];
    memcpy(hw_addr, hello + off, 6);
    off += 6;
    uint16_t name_len = read_be16(hello, &off);
    if (off + name_len + 2 > len) {
        free(hello);
        CLOSESOCKET(tunnel_sock);
        return;
    }
    char name[256] = {0};
    memcpy(name, hello + off, name_len < 255 ? name_len : 255);
    off += name_len;
    uint16_t pk_len = read_be16(hello, &off);
    char pk[128] = {0};
    if (off + pk_len <= len) {
        memcpy(pk, hello + off, pk_len < 127 ? pk_len : 127);
    }
    free(hello);

    printf("[bridge] Client connected: '%s' ctrl=%u mirror=%u udp=(%u,%u,%u)\n",
           name, ctrl_port, mirror_port, udp_ports[0], udp_ports[1], udp_ports[2]);
    fflush(stdout);

    bridge_session_t *sess = (bridge_session_t *) calloc(1, sizeof(bridge_session_t));
    sess->tunnel_sock = tunnel_sock;
    sess->running = 1;
    MUTEX_CREATE(sess->send_mu);
    MUTEX_CREATE(sess->chan_mu);
    for (int i = 0; i < MAX_CHANNELS; i++) sess->channels[i].sock = INVALID_SOCK;

    sess->ctrl_listen = bind_tcp_port(ctrl_port);
    sess->mirror_listen = mirror_port ? bind_tcp_port(mirror_port) : INVALID_SOCK;
    for (int i = 0; i < 3; i++) {
        sess->udp_socks[i] = udp_ports[i] ? bind_udp_port(udp_ports[i]) : INVALID_SOCK;
    }

    if (sess->ctrl_listen == INVALID_SOCK) {
        fprintf(stderr, "[bridge] Failed to bind local ctrl port %u\n", ctrl_port);
        CLOSESOCKET(tunnel_sock);
        free(sess);
        return;
    }

    // Advertise AirPlay + RAOP on this local LAN via mdnsd
    char host[128] = {0};
    if (gethostname(host, sizeof(host)) != 0 || !host[0]) strcpy(host, "AirPlayBridge");
    char host_fqdn[256];
    snprintf(host_fqdn, sizeof(host_fqdn), "%s.local", host);

    sess->mdnsd = mdnsd_init(host_fqdn);
    if (sess->mdnsd) {
        char hw_raop[32] = {0};
        char dev_id[32] = {0};
        char feat_str[32] = {0};
        utils_hwaddr_raop(hw_raop, sizeof(hw_raop), (const char *) hw_addr, 6);
        utils_hwaddr_airplay(dev_id, sizeof(dev_id), (const char *) hw_addr, 6);
        snprintf(feat_str, sizeof(feat_str), "0x%X,0x%X", feat_lo, feat_hi);

        mdnsd_service_t airplay;
        memset(&airplay, 0, sizeof(airplay));
        snprintf(airplay.type, sizeof(airplay.type), "%s", "_airplay._tcp.local");
        snprintf(airplay.name, sizeof(airplay.name), "%s._airplay._tcp.local", name);
        airplay.port = ctrl_port;
        airplay.registered = 1;
        mdnsd_txt_add(&airplay.txt, "deviceid", dev_id);
        mdnsd_txt_add(&airplay.txt, "features", feat_str);
        mdnsd_txt_add(&airplay.txt, "pw", pin_pw ? "true" : "false");
        mdnsd_txt_add(&airplay.txt, "flags", "0x4");
        mdnsd_txt_add(&airplay.txt, "model", GLOBAL_MODEL);
        mdnsd_txt_add(&airplay.txt, "pk", pk);
        mdnsd_txt_add(&airplay.txt, "pi", AIRPLAY_PI);
        mdnsd_txt_add(&airplay.txt, "srcvers", AIRPLAY_SRCVERS);
        mdnsd_txt_add(&airplay.txt, "vv", AIRPLAY_VV);

        mdnsd_service_t raop;
        memset(&raop, 0, sizeof(raop));
        snprintf(raop.type, sizeof(raop.type), "%s", "_raop._tcp.local");
        snprintf(raop.name, sizeof(raop.name), "%s@%s._raop._tcp.local", hw_raop, name);
        raop.port = ctrl_port;
        raop.registered = 1;
        mdnsd_txt_add(&raop.txt, "ch", RAOP_CH);
        mdnsd_txt_add(&raop.txt, "cn", RAOP_CN);
        mdnsd_txt_add(&raop.txt, "da", RAOP_DA);
        mdnsd_txt_add(&raop.txt, "et", RAOP_ET);
        mdnsd_txt_add(&raop.txt, "vv", RAOP_VV);
        mdnsd_txt_add(&raop.txt, "ft", feat_str);
        mdnsd_txt_add(&raop.txt, "am", GLOBAL_MODEL);
        mdnsd_txt_add(&raop.txt, "md", RAOP_MD);
        mdnsd_txt_add(&raop.txt, "rhd", RAOP_RHD);
        mdnsd_txt_add(&raop.txt, "pw", pin_pw ? "true" : "false");
        mdnsd_txt_add(&raop.txt, "sr", RAOP_SR);
        mdnsd_txt_add(&raop.txt, "ss", RAOP_SS);
        mdnsd_txt_add(&raop.txt, "sv", RAOP_SV);
        mdnsd_txt_add(&raop.txt, "tp", RAOP_TP);
        mdnsd_txt_add(&raop.txt, "txtvers", RAOP_TXTVERS);
        mdnsd_txt_add(&raop.txt, "sf", pin_pw ? "0x8c" : RAOP_SF);
        mdnsd_txt_add(&raop.txt, "vs", RAOP_VS);
        mdnsd_txt_add(&raop.txt, "vn", RAOP_VN);
        mdnsd_txt_add(&raop.txt, "pk", pk);

        mdnsd_set_services(sess->mdnsd, &airplay, &raop);
        mdnsd_start(sess->mdnsd);
        mdnsd_announce(sess->mdnsd, MDNSD_TTL_SERVICE);
    }

    thread_handle_t lth;
    THREAD_CREATE(lth, listener_thread, sess);

    while (sess->running) {
        if (recv_all(tunnel_sock, (uint8_t *) &hdr, sizeof(hdr)) != 0) break;
        uint32_t chan_id = ntohl(hdr.channel_id);
        uint32_t dlen = ntohl(hdr.length);
        if (dlen > 8 * 1024 * 1024) break;
        uint8_t *data = dlen ? (uint8_t *) malloc(dlen) : NULL;
        if (dlen && (!data || recv_all(tunnel_sock, data, dlen) != 0)) {
            free(data);
            break;
        }

        if (hdr.type == BRIDGE_MSG_TCP_DATA) {
            sock_t cs = INVALID_SOCK;
            MUTEX_LOCK(sess->chan_mu);
            for (int i = 0; i < MAX_CHANNELS; i++) {
                if (sess->channels[i].active && sess->channels[i].chan_id == chan_id) {
                    cs = sess->channels[i].sock;
                    break;
                }
            }
            MUTEX_UNLOCK(sess->chan_mu);
            if (cs != INVALID_SOCK && data && dlen > 0) {
                send_all(cs, data, dlen);
            }
        } else if (hdr.type == BRIDGE_MSG_TCP_CLOSE) {
            MUTEX_LOCK(sess->chan_mu);
            for (int i = 0; i < MAX_CHANNELS; i++) {
                if (sess->channels[i].active && sess->channels[i].chan_id == chan_id) {
                    shutdown(sess->channels[i].sock, SHUT_RDWR);
                    CLOSESOCKET(sess->channels[i].sock);
                    sess->channels[i].sock = INVALID_SOCK;
                    sess->channels[i].active = 0;
                    break;
                }
            }
            MUTEX_UNLOCK(sess->chan_mu);
        }
        free(data);
    }

    printf("[bridge] Session ended for '%s'\n", name);
    fflush(stdout);

    sess->running = 0;
    THREAD_JOIN(lth);
    if (sess->mdnsd) {
        mdnsd_stop(sess->mdnsd);
        mdnsd_destroy(sess->mdnsd);
    }
    if (sess->ctrl_listen != INVALID_SOCK) CLOSESOCKET(sess->ctrl_listen);
    if (sess->mirror_listen != INVALID_SOCK) CLOSESOCKET(sess->mirror_listen);
    for (int i = 0; i < 3; i++) {
        if (sess->udp_socks[i] != INVALID_SOCK) CLOSESOCKET(sess->udp_socks[i]);
    }
    MUTEX_LOCK(sess->chan_mu);
    for (int i = 0; i < MAX_CHANNELS; i++) {
        if (sess->channels[i].active && sess->channels[i].sock != INVALID_SOCK) {
            CLOSESOCKET(sess->channels[i].sock);
        }
    }
    MUTEX_UNLOCK(sess->chan_mu);
    CLOSESOCKET(tunnel_sock);
    MUTEX_DESTROY(sess->send_mu);
    MUTEX_DESTROY(sess->chan_mu);
    free(sess);
}

int main(int argc, char **argv) {
    uint16_t listen_port = 7200;
    for (int i = 1; i + 1 < argc; i++) {
        if (strcmp(argv[i], "--listen") == 0) {
            listen_port = (uint16_t) atoi(argv[i + 1]);
        }
    }

#ifdef _WIN32
    netutils_init();
#endif

    sock_t srv = bind_tcp_port(listen_port);
    if (srv == INVALID_SOCK) {
        fprintf(stderr, "Failed to listen on port %u\n", listen_port);
        return 1;
    }

    printf("airplay-bridge listening on 0.0.0.0:%u\n", listen_port);
    printf("Run this on the same Wi-Fi as your iPhone/iPad, then connect from AirPlayTab (--bridge or Remote Bridge).\n");
    fflush(stdout);

    for (;;) {
        sock_t client = accept(srv, NULL, NULL);
        if (client == INVALID_SOCK) continue;
        run_tunnel_session(client);
    }
    return 0;
}
