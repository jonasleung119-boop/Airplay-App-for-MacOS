#pragma once

#include <stdint.h>
#include <string>
#include <functional>

struct WinBridgeConfig {
    std::string bridge_host;
    uint16_t bridge_port = 7200;
    std::string server_name;
    uint8_t hw_addr[6] = {0};
    std::string pk_hex;
    uint64_t features = 0;
    uint8_t pin_pw = 0;
    uint16_t ctrl_port = 0;
    uint16_t mirror_port = 0;
    uint16_t udp_ports[3] = {0, 0, 0};
};

class WinBridgeClient {
public:
    WinBridgeClient();
    ~WinBridgeClient();

    bool start(const WinBridgeConfig &cfg, std::function<void(const std::string &)> on_status);
    void stop();
    bool isRunning() const;

private:
    struct Impl;
    Impl *impl_;
};
