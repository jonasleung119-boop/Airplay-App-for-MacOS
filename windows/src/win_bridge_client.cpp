#include "win_bridge_client.h"
#include "../../bridge/bridge_protocol.h"

#include <winsock2.h>
#include <ws2tcpip.h>

#include <atomic>
#include <cstring>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

namespace {

bool sendAll(SOCKET s, const uint8_t *buf, size_t len, std::mutex &mu) {
    std::lock_guard<std::mutex> lock(mu);
    size_t sent = 0;
    while (sent < len) {
        int r = send(s, (const char *) (buf + sent), (int) (len - sent), 0);
        if (r <= 0) return false;
        sent += (size_t) r;
    }
    return true;
}

bool recvAll(SOCKET s, uint8_t *buf, size_t len) {
    size_t got = 0;
    while (got < len) {
        int r = recv(s, (char *) (buf + got), (int) (len - got), 0);
        if (r <= 0) return false;
        got += (size_t) r;
    }
    return true;
}

bool sendFrame(SOCKET s, std::mutex &mu, uint8_t type, uint8_t flags, uint32_t chan_id, const uint8_t *payload, uint32_t len) {
    std::vector<uint8_t> pkt(sizeof(bridge_frame_hdr_t) + len);
    bridge_frame_hdr_t hdr{};
    hdr.type = type;
    hdr.flags = flags;
    hdr.reserved = 0;
    hdr.channel_id = htonl(chan_id);
    hdr.length = htonl(len);
    memcpy(pkt.data(), &hdr, sizeof(hdr));
    if (len > 0 && payload) {
        memcpy(pkt.data() + sizeof(hdr), payload, len);
    }
    return sendAll(s, pkt.data(), pkt.size(), mu);
}

} // namespace

struct WinBridgeClient::Impl {
    std::atomic<bool> running{false};
    WinBridgeConfig cfg;
    std::function<void(const std::string &)> on_status;
    std::thread main_thread;

    std::mutex tunnel_send_mu;
    SOCKET tunnel_sock = INVALID_SOCKET;
    SOCKET udp_socks[3] = {INVALID_SOCKET, INVALID_SOCKET, INVALID_SOCKET};

    std::mutex chan_mu;
    std::unordered_map<uint32_t, SOCKET> channels;

    void closeAllChannels() {
        std::lock_guard<std::mutex> lock(chan_mu);
        for (auto &kv : channels) {
            if (kv.second != INVALID_SOCKET) {
                shutdown(kv.second, SD_BOTH);
                closesocket(kv.second);
            }
        }
        channels.clear();
    }

    void closeSockets() {
        if (tunnel_sock != INVALID_SOCKET) {
            shutdown(tunnel_sock, SD_BOTH);
            closesocket(tunnel_sock);
            tunnel_sock = INVALID_SOCKET;
        }
        for (int i = 0; i < 3; ++i) {
            if (udp_socks[i] != INVALID_SOCKET) {
                closesocket(udp_socks[i]);
                udp_socks[i] = INVALID_SOCKET;
            }
        }
        closeAllChannels();
    }

    SOCKET connectLoopback(uint16_t port) {
        SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (s == INVALID_SOCKET) return INVALID_SOCKET;
        int one = 1;
        setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *) &one, sizeof(one));
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = htons(port);
        if (connect(s, (sockaddr *) &addr, sizeof(addr)) != 0) {
            closesocket(s);
            return INVALID_SOCKET;
        }
        return s;
    }

    void runLoop() {
        while (running) {
            if (on_status) on_status("Bridge: connecting to " + cfg.bridge_host + ":" + std::to_string(cfg.bridge_port) + "...");

            addrinfo hints{};
            hints.ai_family = AF_INET;
            hints.ai_socktype = SOCK_STREAM;
            addrinfo *res = nullptr;
            std::string port_str = std::to_string(cfg.bridge_port);
            if (getaddrinfo(cfg.bridge_host.c_str(), port_str.c_str(), &hints, &res) != 0 || !res) {
                if (on_status) on_status("Bridge: DNS lookup failed for " + cfg.bridge_host);
                Sleep(2500);
                continue;
            }

            SOCKET s = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
            if (s != INVALID_SOCKET) {
                int one = 1;
                setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *) &one, sizeof(one));
                if (connect(s, res->ai_addr, (int) res->ai_addrlen) != 0) {
                    closesocket(s);
                    s = INVALID_SOCKET;
                }
            }
            freeaddrinfo(res);

            if (s == INVALID_SOCKET) {
                if (on_status) on_status("Bridge: waiting for relay at " + cfg.bridge_host + ":" + port_str);
                Sleep(2500);
                continue;
            }

            tunnel_sock = s;
            for (int i = 0; i < 3; ++i) {
                udp_socks[i] = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
            }

            // Build HELLO payload
            std::vector<uint8_t> hello;
            auto push_u16 = [&](uint16_t v) {
                uint16_t be = htons(v);
                const uint8_t *p = (const uint8_t *) &be;
                hello.insert(hello.end(), p, p + 2);
            };
            auto push_u64 = [&](uint64_t v) {
                uint32_t hi = htonl((uint32_t) (v >> 32));
                uint32_t lo = htonl((uint32_t) (v & 0xFFFFFFFFULL));
                const uint8_t *ph = (const uint8_t *) &hi;
                const uint8_t *pl = (const uint8_t *) &lo;
                hello.insert(hello.end(), ph, ph + 4);
                hello.insert(hello.end(), pl, pl + 4);
            };

            push_u16(cfg.ctrl_port);
            push_u16(cfg.mirror_port);
            push_u16(cfg.udp_ports[0]);
            push_u16(cfg.udp_ports[1]);
            push_u16(cfg.udp_ports[2]);
            push_u64(cfg.features);
            hello.push_back(cfg.pin_pw);
            hello.insert(hello.end(), cfg.hw_addr, cfg.hw_addr + 6);
            uint16_t name_len = (uint16_t) cfg.server_name.size();
            push_u16(name_len);
            hello.insert(hello.end(), cfg.server_name.begin(), cfg.server_name.end());
            uint16_t pk_len = (uint16_t) cfg.pk_hex.size();
            push_u16(pk_len);
            hello.insert(hello.end(), cfg.pk_hex.begin(), cfg.pk_hex.end());

            if (!sendFrame(tunnel_sock, tunnel_send_mu, BRIDGE_MSG_HELLO, 0, 0, hello.data(), (uint32_t) hello.size())) {
                closeSockets();
                continue;
            }

            if (on_status) on_status("Bridge: connected! Advertising '" + cfg.server_name + "' on remote LAN");

            while (running) {
                bridge_frame_hdr_t hdr{};
                if (!recvAll(tunnel_sock, (uint8_t *) &hdr, sizeof(hdr))) {
                    break;
                }
                uint32_t chan_id = ntohl(hdr.channel_id);
                uint32_t len = ntohl(hdr.length);
                if (len > 8 * 1024 * 1024) {
                    break;
                }
                std::vector<uint8_t> payload(len);
                if (len > 0 && !recvAll(tunnel_sock, payload.data(), len)) {
                    break;
                }

                if (hdr.type == BRIDGE_MSG_TCP_OPEN && len >= 1) {
                    uint8_t kind = payload[0];
                    uint16_t target_port = (kind == 1 && cfg.mirror_port > 0) ? cfg.mirror_port : cfg.ctrl_port;
                    SOCKET local_s = connectLoopback(target_port);
                    if (local_s == INVALID_SOCKET) {
                        sendFrame(tunnel_sock, tunnel_send_mu, BRIDGE_MSG_TCP_CLOSE, 0, chan_id, nullptr, 0);
                        continue;
                    }
                    {
                        std::lock_guard<std::mutex> lock(chan_mu);
                        channels[chan_id] = local_s;
                    }
                    std::thread([this, chan_id, local_s]() {
                        std::vector<uint8_t> buf(65536);
                        while (running) {
                            int r = recv(local_s, (char *) buf.data(), (int) buf.size(), 0);
                            if (r <= 0) break;
                            if (!sendFrame(tunnel_sock, tunnel_send_mu, BRIDGE_MSG_TCP_DATA, 0, chan_id, buf.data(), (uint32_t) r)) {
                                break;
                            }
                        }
                        sendFrame(tunnel_sock, tunnel_send_mu, BRIDGE_MSG_TCP_CLOSE, 0, chan_id, nullptr, 0);
                        std::lock_guard<std::mutex> lock(chan_mu);
                        auto it = channels.find(chan_id);
                        if (it != channels.end() && it->second == local_s) {
                            closesocket(local_s);
                            channels.erase(it);
                        }
                    }).detach();
                } else if (hdr.type == BRIDGE_MSG_TCP_DATA) {
                    SOCKET local_s = INVALID_SOCKET;
                    {
                        std::lock_guard<std::mutex> lock(chan_mu);
                        auto it = channels.find(chan_id);
                        if (it != channels.end()) local_s = it->second;
                    }
                    if (local_s != INVALID_SOCKET && len > 0) {
                        size_t off = 0;
                        while (off < len) {
                            int r = send(local_s, (const char *) (payload.data() + off), (int) (len - off), 0);
                            if (r <= 0) break;
                            off += (size_t) r;
                        }
                    }
                } else if (hdr.type == BRIDGE_MSG_TCP_CLOSE) {
                    std::lock_guard<std::mutex> lock(chan_mu);
                    auto it = channels.find(chan_id);
                    if (it != channels.end()) {
                        shutdown(it->second, SD_BOTH);
                        closesocket(it->second);
                        channels.erase(it);
                    }
                } else if (hdr.type == BRIDGE_MSG_UDP_PACKET && len > 1) {
                    uint8_t slot = payload[0];
                    if (slot < 3 && cfg.udp_ports[slot] > 0 && udp_socks[slot] != INVALID_SOCKET) {
                        sockaddr_in dst{};
                        dst.sin_family = AF_INET;
                        dst.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
                        dst.sin_port = htons(cfg.udp_ports[slot]);
                        sendto(udp_socks[slot], (const char *) (payload.data() + 1), (int) (len - 1), 0, (sockaddr *) &dst, sizeof(dst));
                    }
                }
            }

            closeSockets();
            if (running) {
                if (on_status) on_status("Bridge: disconnected, reconnecting...");
                Sleep(1500);
            }
        }
    }
};

WinBridgeClient::WinBridgeClient() : impl_(new Impl()) {}

WinBridgeClient::~WinBridgeClient() {
    stop();
    delete impl_;
}

bool WinBridgeClient::start(const WinBridgeConfig &cfg, std::function<void(const std::string &)> on_status) {
    stop();
    impl_->cfg = cfg;
    impl_->on_status = std::move(on_status);
    impl_->running = true;
    impl_->main_thread = std::thread([this]() { impl_->runLoop(); });
    return true;
}

void WinBridgeClient::stop() {
    impl_->running = false;
    impl_->closeSockets();
    if (impl_->main_thread.joinable()) {
        impl_->main_thread.join();
    }
}

bool WinBridgeClient::isRunning() const {
    return impl_->running;
}
