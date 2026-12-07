#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <iphlpapi.h>
#include <mfapi.h>

#include <shlobj.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

#include "uxplay_bridge.h"
#include "win_audio.h"
#include "win_bridge_client.h"
#include "win_video.h"

namespace {

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif

constexpr int ID_TAB_CTRL = 1001;
constexpr int ID_BTN_NEW_TAB = 1002;
constexpr int ID_BTN_CLOSE_TAB = 1003;
constexpr int ID_BTN_RENAME = 1004;
constexpr int ID_BTN_MUTE = 1005;
constexpr int ID_BTN_ON_TOP = 1006;
constexpr int ID_BTN_LOW_LATENCY = 1007;
constexpr int ID_BTN_BRIDGE = 1008;
constexpr int ID_BTN_DEBUG = 1009;
constexpr int ID_BTN_DISCONNECT = 1010;

constexpr int ID_MENU_NEW_TAB = 2001;
constexpr int ID_MENU_CLOSE_TAB = 2002;
constexpr int ID_MENU_RENAME = 2003;
constexpr int ID_MENU_EXIT = 2004;
constexpr int ID_MENU_LOW_LATENCY = 2005;
constexpr int ID_MENU_HEVC = 2006;
constexpr int ID_MENU_MUTE = 2007;
constexpr int ID_MENU_ON_TOP = 2008;
constexpr int ID_MENU_DISCONNECT = 2009;
constexpr int ID_MENU_BRIDGE = 2010;
constexpr int ID_MENU_BRIDGE_STOP = 2011;
constexpr int ID_MENU_DEBUG_WIN = 2012;
constexpr int ID_MENU_VERBOSE = 2013;

constexpr int ID_DBG_STATS = 3001;
constexpr int ID_DBG_LOG_EDIT = 3002;
constexpr int ID_DBG_BTN_COPY = 3003;
constexpr int ID_DBG_BTN_CLEAR = 3004;
constexpr int ID_DBG_BTN_VERBOSE = 3005;

constexpr UINT WM_APP_SESSION_DIRTY = WM_APP + 1;
constexpr UINT_PTR TIMER_TELEMETRY = 1;

constexpr int TOOLBAR_HEIGHT = 36;
constexpr int TAB_HEIGHT = 28;

std::wstring utf8ToWide(const std::string &s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int) s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int) s.size(), &w[0], n);
    return w;
}

std::string wideToUtf8(const std::wstring &w) {
    if (w.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int) w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int) w.size(), &s[0], n, nullptr, nullptr);
    return s;
}

std::string getHostNameUtf8() {
    char buf[128] = {0};
    DWORD sz = sizeof(buf);
    if (GetComputerNameA(buf, &sz) && buf[0]) {
        return std::string(buf);
    }
    return "Windows";
}

std::vector<std::string> getLocalIPv4Addresses() {
    std::vector<std::string> ips;
    ULONG buf_len = 16384;
    std::vector<uint8_t> buf(buf_len);
    PIP_ADAPTER_ADDRESSES addrs = (PIP_ADAPTER_ADDRESSES) buf.data();
    DWORD rc = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER, nullptr, addrs, &buf_len);
    if (rc == ERROR_BUFFER_OVERFLOW) {
        buf.resize(buf_len);
        addrs = (PIP_ADAPTER_ADDRESSES) buf.data();
        rc = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER, nullptr, addrs, &buf_len);
    }
    if (rc != NO_ERROR) return ips;

    for (PIP_ADAPTER_ADDRESSES a = addrs; a != nullptr; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
        for (PIP_ADAPTER_UNICAST_ADDRESS u = a->FirstUnicastAddress; u != nullptr; u = u->Next) {
            if (!u->Address.lpSockaddr || u->Address.lpSockaddr->sa_family != AF_INET) continue;
            char ip[INET_ADDRSTRLEN] = {0};
            sockaddr_in *sin = (sockaddr_in *) u->Address.lpSockaddr;
            if (inet_ntop(AF_INET, &sin->sin_addr, ip, sizeof(ip))) {
                std::string desc = wideToUtf8(a->FriendlyName ? a->FriendlyName : L"");
                ips.push_back(std::string(ip) + (desc.empty() ? "" : (" (" + desc + ")")));
            }
        }
    }
    return ips;
}

std::string getSavedBridgeEndpoint() {
    char appdata[MAX_PATH] = {0};
    if (!GetEnvironmentVariableA("LOCALAPPDATA", appdata, MAX_PATH) || !appdata[0]) return "";
    std::string path = std::string(appdata) + "\\AirPlayTab\\bridge.txt";
    FILE *f = fopen(path.c_str(), "rb");
    if (!f) return "";
    char buf[256] = {0};
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    std::string res(buf, n);
    while (!res.empty() && (res.back() == '\r' || res.back() == '\n' || res.back() == ' ')) res.pop_back();
    return res;
}

void saveBridgeEndpoint(const std::string &endpoint) {
    char appdata[MAX_PATH] = {0};
    if (!GetEnvironmentVariableA("LOCALAPPDATA", appdata, MAX_PATH) || !appdata[0]) return;
    std::string dir = std::string(appdata) + "\\AirPlayTab";
    CreateDirectoryA(dir.c_str(), nullptr);
    std::string path = dir + "\\bridge.txt";
    if (endpoint.empty()) {
        DeleteFileA(path.c_str());
        return;
    }
    FILE *f = fopen(path.c_str(), "wb");
    if (f) {
        fwrite(endpoint.data(), 1, endpoint.size(), f);
        fclose(f);
    }
}

void parseHostPort(const std::string &hp, std::string &out_host, uint16_t &out_port) {
    auto colon = hp.rfind(':');
    if (colon != std::string::npos) {
        out_host = hp.substr(0, colon);
        int p = atoi(hp.substr(colon + 1).c_str());
        out_port = (p > 0 && p <= 65535) ? (uint16_t) p : 7200;
    } else {
        out_host = hp;
        out_port = 7200;
    }
}

struct TabSession {
    int tab_index = 1;
    std::string receiver_name;
    uint8_t hw_addr[6] = {0};
    std::string device_id;

    HWND video_hwnd = nullptr;
    HWND main_hwnd = nullptr;

    WinVideoRenderer video;
    WinAudioRenderer audio;
    WinBridgeClient bridge;
    ux_server_t *server = nullptr;

    uint16_t bound_port = 0;
    uint16_t mirror_port = 0;
    uint16_t udp_ports[3] = {0, 0, 0};

    bool enable_h265 = true;
    bool low_latency = true;
    bool muted = false;
    bool verbose_logs = false;
    bool is_streaming = false;
    bool bridge_enabled = false;
    std::string bridge_host;
    uint16_t bridge_port = 7200;

    std::mutex mu;
    std::string status_text = "Starting...";
    std::string bridge_status;
    std::string active_device;
    std::string active_model;
    std::string pin_display;
    int open_connections = 0;
    double fps = 0.0;
    double video_mbps = 0.0;
    double audio_kbps = 0.0;
    WinVideoStats last_vstats{};
    WinAudioStats last_astats{};
    std::vector<std::string> logs;
    bool logs_dirty = true;

    std::chrono::steady_clock::time_point last_sample = std::chrono::steady_clock::now();

    void appendLog(const std::string &line) {
        std::lock_guard<std::mutex> lock(mu);
        logs.push_back(line);
        if (logs.size() > 140) {
            logs.erase(logs.begin(), logs.begin() + (logs.size() - 140));
        }
        logs_dirty = true;
    }

    void notifyUI() {
        if (main_hwnd) {
            PostMessage(main_hwnd, WM_APP_SESSION_DIRTY, 0, 0);
        }
    }
};

struct AppState {
    HINSTANCE hinst = nullptr;
    HWND main_hwnd = nullptr;
    HWND tab_hwnd = nullptr;
    HWND btn_new_tab = nullptr;
    HWND btn_close_tab = nullptr;
    HWND btn_rename = nullptr;
    HWND btn_mute = nullptr;
    HWND btn_on_top = nullptr;
    HWND btn_low_latency = nullptr;
    HWND btn_bridge = nullptr;
    HWND btn_debug = nullptr;
    HWND btn_disconnect = nullptr;

    HWND debug_hwnd = nullptr;
    HWND dbg_stats_hwnd = nullptr;
    HWND dbg_log_hwnd = nullptr;
    HWND dbg_copy_btn = nullptr;
    HWND dbg_clear_btn = nullptr;
    HWND dbg_verbose_chk = nullptr;

    HFONT ui_font = nullptr;
    HFONT mono_font = nullptr;
    HBRUSH dark_bg_brush = nullptr;
    HBRUSH dark_ctrl_brush = nullptr;

    bool always_on_top = false;
    int next_tab_num = 1;
    int active_tab = 0;
    std::vector<std::unique_ptr<TabSession>> tabs;
    std::string startup_bridge;
    std::vector<std::string> last_ip_snapshot;
    int net_check_ticks = 0;
};

AppState g_app;

// Forward declarations
void startSession(TabSession *s);
void stopSession(TabSession *s);
void refreshTelemetryAll();
void layoutMainWindow();
void updateActiveTabVisibility();
void updateDebugWindowContent(bool force_logs);

// uxplay_bridge C callbacks
void cbLog(void *ud, int level, const char *msg) {
    auto *s = (TabSession *) ud;
    if (!s || !msg) return;
    int thr = s->verbose_logs ? 7 : 5;
    if (level <= thr) {
        s->appendLog(msg);
    }
}

void cbConnInit(void *ud) {
    auto *s = (TabSession *) ud;
    if (!s) return;
    std::lock_guard<std::mutex> lock(s->mu);
    s->open_connections += 1;
}

void cbConnDestroy(void *ud) {
    auto *s = (TabSession *) ud;
    if (!s) return;
    bool stopped_all = false;
    {
        std::lock_guard<std::mutex> lock(s->mu);
        s->open_connections = std::max(0, s->open_connections - 1);
        if (s->open_connections == 0) {
            stopped_all = true;
            s->is_streaming = false;
            s->active_device.clear();
            s->active_model.clear();
            s->status_text = "Ready • Port " + std::to_string(s->bound_port);
        }
    }
    if (stopped_all) {
        s->video.flush(true);
        s->audio.stop();
        s->notifyUI();
    }
}

void cbConnReset(void *ud, int reason) {
    auto *s = (TabSession *) ud;
    if (!s) return;
    {
        std::lock_guard<std::mutex> lock(s->mu);
        s->open_connections = 0;
        s->is_streaming = false;
        s->status_text = "Ready • Port " + std::to_string(s->bound_port);
    }
    s->appendLog("Connection reset (reason " + std::to_string(reason) + ")");
    s->video.flush(true);
    s->audio.flush();
    s->notifyUI();
}

void cbClientRequest(void *ud, const char *dev_id, const char *model, const char *name, bool *admit) {
    auto *s = (TabSession *) ud;
    if (admit) *admit = true;
    if (!s) return;
    {
        std::lock_guard<std::mutex> lock(s->mu);
        s->active_device = (name && name[0]) ? name : "Apple Device";
        s->active_model = model ? model : "";
        s->status_text = "Connecting " + s->active_device + "...";
    }
    s->appendLog(std::string("Client request: ") + (name ? name : "") + " (" + (model ? model : "") + ") [" + (dev_id ? dev_id : "") + "]");
    s->notifyUI();
}

void cbDisplayPin(void *ud, const char *pin) {
    auto *s = (TabSession *) ud;
    if (!s || !pin) return;
    {
        std::lock_guard<std::mutex> lock(s->mu);
        s->pin_display = pin;
    }
    s->appendLog(std::string("PIN: ") + pin);
    s->notifyUI();
}

int cbVideoCodecAndSize(void *ud, int is_h265, unsigned short ws, unsigned short hs, unsigned short, unsigned short, unsigned short w, unsigned short h) {
    auto *s = (TabSession *) ud;
    if (!s) return 0;
    int target_w = w > 0 ? w : ws;
    int target_h = h > 0 ? h : hs;
    s->video.updateCodecAndSize(is_h265 != 0, target_w, target_h);
    {
        std::lock_guard<std::mutex> lock(s->mu);
        s->is_streaming = true;
        std::string dev = s->active_device.empty() ? "Apple Device" : s->active_device;
        s->status_text = dev;
    }
    s->notifyUI();
    return 0;
}

void cbVideoFrame(void *ud, int is_h265, const unsigned char *data, int data_len, int, uint64_t ntp_local, uint64_t) {
    auto *s = (TabSession *) ud;
    if (!s || !data || data_len <= 0) return;
    uint64_t now_ns = ux_get_local_time_ns();
    s->video.enqueueAnnexBFrame(data, data_len, is_h265 != 0, ntp_local, now_ns);
    if (!s->is_streaming) {
        std::lock_guard<std::mutex> lock(s->mu);
        if (!s->is_streaming) {
            s->is_streaming = true;
            std::string dev = s->active_device.empty() ? "Apple Device" : s->active_device;
            s->status_text = dev;
            s->notifyUI();
        }
    }
}

void cbVideoFlush(void *ud) {
    auto *s = (TabSession *) ud;
    if (s) s->video.flush(false);
}

void cbVideoReset(void *ud, int) {
    auto *s = (TabSession *) ud;
    if (!s) return;
    s->video.flush(true);
    {
        std::lock_guard<std::mutex> lock(s->mu);
        s->is_streaming = false;
        s->status_text = "Ready • Port " + std::to_string(s->bound_port);
    }
    s->notifyUI();
}

void cbAudioFormat(void *ud, unsigned char ct, unsigned short, bool, bool, uint64_t) {
    auto *s = (TabSession *) ud;
    if (s) s->audio.configureFormat(ct);
}

void cbAudioPacket(void *ud, unsigned char ct, const unsigned char *data, int data_len, uint64_t, uint64_t, uint32_t, unsigned short) {
    auto *s = (TabSession *) ud;
    if (s && data && data_len > 0) s->audio.enqueuePacket(ct, data, data_len);
}

void cbAudioFlush(void *ud) {
    auto *s = (TabSession *) ud;
    if (s) s->audio.flush();
}

void cbAudioSetVolume(void *ud, float db) {
    auto *s = (TabSession *) ud;
    if (s) s->audio.setAirPlayVolumeDB(db);
}

void stopSession(TabSession *s) {
    if (!s) return;
    s->bridge.stop();
    if (s->server) {
        ux_server_stop(s->server);
        s->server = nullptr;
    }
    s->video.flush(true);
    s->audio.stop();
    std::lock_guard<std::mutex> lock(s->mu);
    s->is_streaming = false;
    s->open_connections = 0;
    s->bound_port = 0;
    s->status_text = "Stopped";
    s->bridge_status.clear();
}

void startSession(TabSession *s) {
    if (!s) return;
    stopSession(s);

    s->video.resetStats();
    s->audio.resetStats();
    s->audio.setLowLatencyMode(s->low_latency);
    s->audio.setUserVolume(1.0f, s->muted);

    // Pin deterministic ports when Remote Bridge is active so the bridge listens on matching ports
    uint16_t ctrl_p = s->bridge_enabled ? (uint16_t) (7100 + ((s->tab_index - 1) * 10)) : 0;
    uint16_t mirror_p = s->bridge_enabled ? (uint16_t) (ctrl_p + 1) : 0;
    uint16_t u0 = s->bridge_enabled ? (uint16_t) (ctrl_p + 2) : 0;
    uint16_t u1 = s->bridge_enabled ? (uint16_t) (ctrl_p + 3) : 0;
    uint16_t u2 = s->bridge_enabled ? (uint16_t) (ctrl_p + 4) : 0;

    ux_server_config_t cfg{};
    cfg.server_name = s->receiver_name.c_str();
    memcpy(cfg.hw_addr, s->hw_addr, 6);
    cfg.device_id = s->device_id.c_str();
    cfg.port = ctrl_p;
    cfg.mirror_port = mirror_p;
    cfg.udp_ports[0] = u0;
    cfg.udp_ports[1] = u1;
    cfg.udp_ports[2] = u2;
    cfg.width = s->enable_h265 ? 3840 : 1920;
    cfg.height = s->enable_h265 ? 2160 : 1080;
    cfg.refresh_rate = 60;
    cfg.max_fps = 60;
    cfg.h265_support = s->enable_h265;
    cfg.legacy_pairing = false;
    cfg.peer_to_peer = false;
    cfg.nohold = 1;
    cfg.pin_code = -1;
    cfg.log_level = s->verbose_logs ? 7 : 5;
    cfg.audio_delay_micros = s->low_latency ? 50000 : 250000;

    ux_callbacks_t cbs{};
    cbs.on_log = cbLog;
    cbs.on_conn_init = cbConnInit;
    cbs.on_conn_destroy = cbConnDestroy;
    cbs.on_conn_reset = cbConnReset;
    cbs.on_client_request = cbClientRequest;
    cbs.on_display_pin = cbDisplayPin;
    cbs.on_video_codec_and_size = cbVideoCodecAndSize;
    cbs.on_video_frame = cbVideoFrame;
    cbs.on_video_flush = cbVideoFlush;
    cbs.on_video_reset = cbVideoReset;
    cbs.on_audio_format = cbAudioFormat;
    cbs.on_audio_packet = cbAudioPacket;
    cbs.on_audio_flush = cbAudioFlush;
    cbs.on_audio_set_volume = cbAudioSetVolume;

    uint16_t out_port = 0;
    int err = 0;
    s->server = ux_server_start(&cfg, &cbs, s, &out_port, &err);
    if (!s->server) {
        std::lock_guard<std::mutex> lock(s->mu);
        s->status_text = "Error starting server (" + std::to_string(err) + ")";
        s->appendLog(s->status_text);
        s->notifyUI();
        return;
    }

    s->bound_port = out_port;
    s->mirror_port = mirror_p;
    s->udp_ports[0] = u0;
    s->udp_ports[1] = u1;
    s->udp_ports[2] = u2;
    {
        std::lock_guard<std::mutex> lock(s->mu);
        s->status_text = "Ready • Port " + std::to_string(out_port);
    }
    s->appendLog("Advertising '" + s->receiver_name + "' on port " + std::to_string(out_port) + " (" + s->device_id + ")");

    if (s->bridge_enabled && !s->bridge_host.empty()) {
        WinBridgeConfig bcfg;
        bcfg.bridge_host = s->bridge_host;
        bcfg.bridge_port = s->bridge_port;
        bcfg.server_name = s->receiver_name;
        memcpy(bcfg.hw_addr, s->hw_addr, 6);
        bcfg.pk_hex = ux_server_get_pk(s->server);
        bcfg.features = ux_server_get_features(s->server);
        bcfg.pin_pw = 0;
        bcfg.ctrl_port = s->bound_port;
        bcfg.mirror_port = s->mirror_port;
        bcfg.udp_ports[0] = s->udp_ports[0];
        bcfg.udp_ports[1] = s->udp_ports[1];
        bcfg.udp_ports[2] = s->udp_ports[2];
        s->bridge.start(bcfg, [s](const std::string &st) {
            {
                std::lock_guard<std::mutex> lock(s->mu);
                s->bridge_status = st;
            }
            s->appendLog(st);
            s->notifyUI();
        });
    }
    s->notifyUI();
}

TabSession *activeSession() {
    if (g_app.active_tab < 0 || g_app.active_tab >= (int) g_app.tabs.size()) return nullptr;
    return g_app.tabs[g_app.active_tab].get();
}

void syncTabTitles() {
    if (!g_app.tab_hwnd) return;
    for (int i = 0; i < (int) g_app.tabs.size(); ++i) {
        TabSession *s = g_app.tabs[i].get();
        std::wstring label;
        {
            std::lock_guard<std::mutex> lock(s->mu);
            std::string title = s->is_streaming && !s->active_device.empty() ? s->active_device : s->receiver_name;
            label = utf8ToWide(title);
        }
        TCITEMW item{};
        item.mask = TCIF_TEXT;
        item.pszText = (LPWSTR) label.c_str();
        TabCtrl_SetItem(g_app.tab_hwnd, i, &item);
    }
}

void updateActiveTabVisibility() {
    TabSession *act = activeSession();
    bool any_streaming = false;
    for (int i = 0; i < (int) g_app.tabs.size(); ++i) {
        TabSession *s = g_app.tabs[i].get();
        bool show_vid = (s == act && s->is_streaming);
        if (s->is_streaming) any_streaming = true;
        if (s->video_hwnd) {
            ShowWindow(s->video_hwnd, show_vid ? SW_SHOW : SW_HIDE);
        }
    }

    // Prevent Windows sleep/throttling while streaming
    if (any_streaming) {
        SetThreadExecutionState(ES_CONTINUOUS | ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED);
    } else {
        SetThreadExecutionState(ES_CONTINUOUS);
    }

    if (act) {
        SetWindowTextW(g_app.btn_mute, act->muted ? L"Unmute" : L"Mute");
        SetWindowTextW(g_app.btn_low_latency, act->low_latency ? L"LowLat: ON" : L"LowLat: OFF");
        SetWindowTextW(g_app.btn_bridge, act->bridge_enabled ? L"Bridge: ON" : L"Bridge...");
    }
    SetWindowTextW(g_app.btn_on_top, g_app.always_on_top ? L"Pinned" : L"Pin Top");
    syncTabTitles();
    InvalidateRect(g_app.main_hwnd, nullptr, TRUE);
}

LRESULT CALLBACK VideoChildProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_ERASEBKGND) return 1;
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void createNewTab() {
    auto s = std::make_unique<TabSession>();
    s->tab_index = g_app.next_tab_num++;
    s->main_hwnd = g_app.main_hwnd;
    s->receiver_name = getHostNameUtf8() + " (Tab " + std::to_string(s->tab_index) + ")";

    if (s->tab_index == 1 && !g_app.startup_bridge.empty()) {
        parseHostPort(g_app.startup_bridge, s->bridge_host, s->bridge_port);
        s->bridge_enabled = !s->bridge_host.empty();
    }

    // Unique locally administered MAC
    for (int i = 0; i < 6; ++i) {
        s->hw_addr[i] = (uint8_t) ((GetTickCount64() >> (i * 5)) ^ (s->tab_index * 37 + i * 73));
    }
    s->hw_addr[0] = (s->hw_addr[0] & 0xFC) | 0x02;
    char dev_buf[32];
    snprintf(dev_buf, sizeof(dev_buf), "%02X:%02X:%02X:%02X:%02X:%02X",
             s->hw_addr[0], s->hw_addr[1], s->hw_addr[2], s->hw_addr[3], s->hw_addr[4], s->hw_addr[5]);
    s->device_id = dev_buf;

    s->video_hwnd = CreateWindowExW(
        0,
        L"AirPlayTabVideoChild",
        L"",
        WS_CHILD | WS_CLIPSIBLINGS,
        0, TAB_HEIGHT + TOOLBAR_HEIGHT, 640, 400,
        g_app.main_hwnd,
        nullptr,
        g_app.hinst,
        nullptr
    );
    s->video.initialize(s->video_hwnd);

    int idx = (int) g_app.tabs.size();
    std::wstring wname = utf8ToWide(s->receiver_name);
    TCITEMW tci{};
    tci.mask = TCIF_TEXT;
    tci.pszText = (LPWSTR) wname.c_str();
    TabCtrl_InsertItem(g_app.tab_hwnd, idx, &tci);
    TabCtrl_SetCurSel(g_app.tab_hwnd, idx);
    g_app.active_tab = idx;

    TabSession *raw = s.get();
    g_app.tabs.push_back(std::move(s));

    layoutMainWindow();
    startSession(raw);
    updateActiveTabVisibility();
}

void closeActiveTab() {
    if (g_app.tabs.empty()) return;
    int idx = g_app.active_tab;
    if (idx < 0 || idx >= (int) g_app.tabs.size()) return;

    TabSession *s = g_app.tabs[idx].get();
    stopSession(s);
    s->video.shutdown();
    if (s->video_hwnd) DestroyWindow(s->video_hwnd);

    g_app.tabs.erase(g_app.tabs.begin() + idx);
    TabCtrl_DeleteItem(g_app.tab_hwnd, idx);

    if (g_app.tabs.empty()) {
        g_app.active_tab = -1;
        createNewTab();
        return;
    }

    g_app.active_tab = std::min(idx, (int) g_app.tabs.size() - 1);
    TabCtrl_SetCurSel(g_app.tab_hwnd, g_app.active_tab);
    updateActiveTabVisibility();
    updateDebugWindowContent(true);
}

// Simple Win32 modal prompt dialog (zero .rc template needed)
bool showInputDialog(HWND owner, const wchar_t *title, const wchar_t *prompt, std::wstring &in_out_text) {
    struct PromptData {
        std::wstring text;
        bool accepted = false;
        bool done = false;
        HWND edit = nullptr;
    } data;
    data.text = in_out_text;

    WNDCLASSW wc{};
    wc.lpfnWndProc = [](HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) -> LRESULT {
        auto *d = (PromptData *) GetWindowLongPtrW(hwnd, GWLP_USERDATA);
        switch (msg) {
            case WM_CREATE: {
                auto *cs = (CREATESTRUCTW *) lParam;
                SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR) cs->lpCreateParams);
                return 0;
            }
            case WM_COMMAND: {
                int id = LOWORD(wParam);
                if (id == IDOK && d) {
                    int len = GetWindowTextLengthW(d->edit);
                    std::wstring val(len + 1, L'\0');
                    GetWindowTextW(d->edit, &val[0], len + 1);
                    val.resize(wcslen(val.c_str()));
                    d->text = val;
                    d->accepted = true;
                    d->done = true;
                    DestroyWindow(hwnd);
                    return 0;
                } else if (id == IDCANCEL && d) {
                    d->done = true;
                    DestroyWindow(hwnd);
                    return 0;
                }
                break;
            }
            case WM_CLOSE:
                if (d) d->done = true;
                DestroyWindow(hwnd);
                return 0;
        }
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    };
    wc.hInstance = g_app.hinst;
    wc.lpszClassName = L"AirPlayTabPromptDlg";
    wc.hbrBackground = (HBRUSH) (COLOR_WINDOW + 1);
    RegisterClassW(&wc);

    RECT orc{};
    GetWindowRect(owner, &orc);
    int w = 420, h = 165;
    int x = (orc.left + orc.right - w) / 2;
    int y = (orc.top + orc.bottom - h) / 2;

    HWND dlg = CreateWindowExW(
        WS_EX_DLGMODALFRAME,
        L"AirPlayTabPromptDlg",
        title,
        WS_POPUP | WS_CAPTION | WS_SYSMENU,
        x, y, w, h,
        owner, nullptr, g_app.hinst, &data
    );
    if (!dlg) return false;

    HWND lbl = CreateWindowExW(0, L"STATIC", prompt, WS_CHILD | WS_VISIBLE, 16, 14, w - 36, 32, dlg, nullptr, g_app.hinst, nullptr);
    data.edit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", in_out_text.c_str(), WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 16, 52, w - 42, 26, dlg, nullptr, g_app.hinst, nullptr);
    HWND ok = CreateWindowExW(0, L"BUTTON", L"OK", WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON, w - 188, 90, 78, 28, dlg, (HMENU) IDOK, g_app.hinst, nullptr);
    HWND cancel = CreateWindowExW(0, L"BUTTON", L"Cancel", WS_CHILD | WS_VISIBLE, w - 102, 90, 78, 28, dlg, (HMENU) IDCANCEL, g_app.hinst, nullptr);

    SendMessageW(lbl, WM_SETFONT, (WPARAM) g_app.ui_font, TRUE);
    SendMessageW(data.edit, WM_SETFONT, (WPARAM) g_app.ui_font, TRUE);
    SendMessageW(ok, WM_SETFONT, (WPARAM) g_app.ui_font, TRUE);
    SendMessageW(cancel, WM_SETFONT, (WPARAM) g_app.ui_font, TRUE);

    EnableWindow(owner, FALSE);
    ShowWindow(dlg, SW_SHOW);
    SetFocus(data.edit);

    MSG msg;
    while (!data.done && GetMessageW(&msg, nullptr, 0, 0)) {
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_RETURN) {
            SendMessageW(dlg, WM_COMMAND, IDOK, 0);
            continue;
        }
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE) {
            SendMessageW(dlg, WM_COMMAND, IDCANCEL, 0);
            continue;
        }
        if (!IsDialogMessageW(dlg, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    EnableWindow(owner, TRUE);
    SetForegroundWindow(owner);
    if (data.accepted) {
        in_out_text = data.text;
    }
    return data.accepted;
}

void promptRenameActiveTab() {
    TabSession *s = activeSession();
    if (!s) return;
    std::wstring val = utf8ToWide(s->receiver_name);
    if (showInputDialog(g_app.main_hwnd, L"Rename AirPlay Receiver", L"Receiver name shown in Control Center -> Screen Mirroring:", val)) {
        std::string utf8 = wideToUtf8(val);
        if (!utf8.empty() && utf8 != s->receiver_name) {
            s->receiver_name = utf8;
            startSession(s);
            updateActiveTabVisibility();
        }
    }
}

void promptRemoteBridge() {
    TabSession *s = activeSession();
    if (!s) return;
    std::string cur = s->bridge_host.empty() ? "192.168.1.100:7200" : (s->bridge_host + ":" + std::to_string(s->bridge_port));
    std::wstring val = utf8ToWide(cur);
    if (showInputDialog(
            g_app.main_hwnd,
            L"Connect Remote AirPlay Bridge",
            L"Enter bridge host:port (run airplay-bridge --listen 7200 on iPhone's network):",
            val)) {
        std::string utf8 = wideToUtf8(val);
        parseHostPort(utf8, s->bridge_host, s->bridge_port);
        s->bridge_enabled = !s->bridge_host.empty();
        saveBridgeEndpoint(s->bridge_enabled ? (s->bridge_host + ":" + std::to_string(s->bridge_port)) : "");
        startSession(s);
        updateActiveTabVisibility();
    }
}

void updateDebugWindowContent(bool force_logs) {
    if (!g_app.debug_hwnd || !IsWindowVisible(g_app.debug_hwnd)) return;
    TabSession *s = activeSession();
    if (!s) return;

    std::wstring title = utf8ToWide("Debug Info — " + s->receiver_name);
    SetWindowTextW(g_app.debug_hwnd, title.c_str());

    std::ostringstream oss;
    WinVideoStats vs;
    WinAudioStats as;
    std::string dev, model, st, br_st, dev_id;
    uint16_t port = 0;
    double fps = 0, vmbps = 0, akbps = 0;
    bool low_lat = true, h265 = true, verbose = false;
    std::vector<std::string> log_copy;
    bool need_logs = force_logs;

    {
        std::lock_guard<std::mutex> lock(s->mu);
        vs = s->last_vstats;
        as = s->last_astats;
        dev = s->active_device;
        model = s->active_model;
        st = s->status_text;
        br_st = s->bridge_status;
        dev_id = s->device_id;
        port = s->bound_port;
        fps = s->fps;
        vmbps = s->video_mbps;
        akbps = s->audio_kbps;
        low_lat = s->low_latency;
        h265 = s->enable_h265;
        verbose = s->verbose_logs;
        if (force_logs || s->logs_dirty) {
            log_copy = s->logs;
            s->logs_dirty = false;
            need_logs = true;
        }
    }

    const char *acodec = "Idle";
    switch (as.compression_type) {
        case 1: acodec = "PCM"; break;
        case 2: acodec = "ALAC"; break;
        case 4: acodec = "AAC-LC"; break;
        case 8: acodec = "AAC-ELD"; break;
    }

    char line[512];
    snprintf(line, sizeof(line),
             "Status   : %s\r\n"
             "Device   : %s%s%s\r\n"
             "Video    : %dx%d | %s | %.1f fps | %.2f Mbps (Last %.1f KB)\r\n"
             "Decoder  : %s | Decode %.2f ms | Frames %llu | Drops %llu\r\n"
             "Net Ping : %s\r\n"
             "Audio    : %s | %.0f kbps | WASAPI Pad %u frames | Backlog Drops %llu\r\n"
             "Endpoint : Port %u | %s | Mode: %s | Codec: %s\r\n",
             st.c_str(),
             dev.empty() ? "Waiting" : dev.c_str(),
             model.empty() ? "" : " (",
             model.empty() ? "" : (model + ")").c_str(),
             vs.width, vs.height, vs.is_h265 ? "HEVC" : "H.264", fps, vmbps, (double) vs.last_frame_bytes / 1024.0,
             vs.hardware_mft ? "MediaFoundation D3D11" : "Initializing", vs.decode_ms_ema,
             (unsigned long long) vs.frames_total, (unsigned long long) vs.dropped_packets,
             vs.net_latency_ms_ema >= 0.0 ? ([&]() { static char b[32]; snprintf(b, sizeof(b), "%.1f ms", vs.net_latency_ms_ema); return b; })() : "Syncing...",
             acodec, akbps, as.padding_frames, (unsigned long long) as.dropped_backlog,
             port, dev_id.c_str(), low_lat ? "Low Latency (50ms)" : "Standard (250ms)", h265 ? "HEVC/H264" : "H264");
    oss << line;

    auto ips = getLocalIPv4Addresses();
    oss << "Local IPs: ";
    if (ips.empty()) {
        oss << "None";
    } else {
        for (size_t i = 0; i < ips.size(); ++i) {
            if (i > 0) oss << "; ";
            oss << ips[i];
        }
    }
    oss << "\r\n";
    if (!br_st.empty()) {
        oss << "Bridge   : " << br_st << "\r\n";
    }

    SetWindowTextW(g_app.dbg_stats_hwnd, utf8ToWide(oss.str()).c_str());
    SendMessageW(g_app.dbg_verbose_chk, BM_SETCHECK, verbose ? BST_CHECKED : BST_UNCHECKED, 0);

    if (need_logs) {
        std::string joined;
        for (const auto &l : log_copy) {
            joined += l + "\r\n";
        }
        SetWindowTextW(g_app.dbg_log_hwnd, utf8ToWide(joined).c_str());
        int text_len = GetWindowTextLengthW(g_app.dbg_log_hwnd);
        SendMessageW(g_app.dbg_log_hwnd, EM_SETSEL, text_len, text_len);
        SendMessageW(g_app.dbg_log_hwnd, EM_SCROLLCARET, 0, 0);
    }
}

LRESULT CALLBACK DebugWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_CREATE: {
            g_app.dbg_stats_hwnd = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_READONLY | ES_AUTOHSCROLL,
                                                   12, 12, 540, 175, hwnd, (HMENU) ID_DBG_STATS, g_app.hinst, nullptr);
            g_app.dbg_verbose_chk = CreateWindowExW(0, L"BUTTON", L"Verbose C Logs", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
                                                    12, 194, 150, 24, hwnd, (HMENU) ID_DBG_BTN_VERBOSE, g_app.hinst, nullptr);
            g_app.dbg_copy_btn = CreateWindowExW(0, L"BUTTON", L"Copy Logs", WS_CHILD | WS_VISIBLE,
                                                 380, 192, 84, 26, hwnd, (HMENU) ID_DBG_BTN_COPY, g_app.hinst, nullptr);
            g_app.dbg_clear_btn = CreateWindowExW(0, L"BUTTON", L"Clear", WS_CHILD | WS_VISIBLE,
                                                  472, 192, 80, 26, hwnd, (HMENU) ID_DBG_BTN_CLEAR, g_app.hinst, nullptr);
            g_app.dbg_log_hwnd = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_READONLY | WS_VSCROLL | ES_AUTOVSCROLL,
                                                 12, 226, 540, 260, hwnd, (HMENU) ID_DBG_LOG_EDIT, g_app.hinst, nullptr);

            SendMessageW(g_app.dbg_stats_hwnd, WM_SETFONT, (WPARAM) g_app.mono_font, TRUE);
            SendMessageW(g_app.dbg_log_hwnd, WM_SETFONT, (WPARAM) g_app.mono_font, TRUE);
            SendMessageW(g_app.dbg_verbose_chk, WM_SETFONT, (WPARAM) g_app.ui_font, TRUE);
            SendMessageW(g_app.dbg_copy_btn, WM_SETFONT, (WPARAM) g_app.ui_font, TRUE);
            SendMessageW(g_app.dbg_clear_btn, WM_SETFONT, (WPARAM) g_app.ui_font, TRUE);
            return 0;
        }
        case WM_SIZE: {
            int cw = LOWORD(lParam);
            int ch = HIWORD(lParam);
            MoveWindow(g_app.dbg_stats_hwnd, 12, 12, std::max(200, cw - 24), 175, TRUE);
            MoveWindow(g_app.dbg_verbose_chk, 12, 194, 150, 24, TRUE);
            MoveWindow(g_app.dbg_copy_btn, std::max(180, cw - 182), 192, 84, 26, TRUE);
            MoveWindow(g_app.dbg_clear_btn, std::max(270, cw - 92), 192, 80, 26, TRUE);
            MoveWindow(g_app.dbg_log_hwnd, 12, 226, std::max(200, cw - 24), std::max(80, ch - 238), TRUE);
            return 0;
        }
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLOREDIT: {
            HDC hdc = (HDC) wParam;
            SetTextColor(hdc, RGB(230, 236, 246));
            SetBkColor(hdc, RGB(22, 26, 36));
            return (LRESULT) g_app.dark_ctrl_brush;
        }
        case WM_COMMAND: {
            TabSession *s = activeSession();
            int id = LOWORD(wParam);
            if (id == ID_DBG_BTN_VERBOSE && s) {
                s->verbose_logs = !s->verbose_logs;
                if (s->server) ux_server_set_log_level(s->server, s->verbose_logs ? 7 : 5);
                updateDebugWindowContent(false);
            } else if (id == ID_DBG_BTN_CLEAR && s) {
                {
                    std::lock_guard<std::mutex> lock(s->mu);
                    s->logs.clear();
                }
                updateDebugWindowContent(true);
            } else if (id == ID_DBG_BTN_COPY && s) {
                std::string joined;
                {
                    std::lock_guard<std::mutex> lock(s->mu);
                    for (const auto &l : s->logs) joined += l + "\r\n";
                }
                std::wstring w = utf8ToWide(joined);
                if (OpenClipboard(hwnd)) {
                    EmptyClipboard();
                    HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE, (w.size() + 1) * sizeof(wchar_t));
                    if (hg) {
                        void *p = GlobalLock(hg);
                        memcpy(p, w.c_str(), (w.size() + 1) * sizeof(wchar_t));
                        GlobalUnlock(hg);
                        SetClipboardData(CF_UNICODETEXT, hg);
                    }
                    CloseClipboard();
                }
            }
            return 0;
        }
        case WM_CLOSE:
            ShowWindow(hwnd, SW_HIDE);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void toggleDebugWindow() {
    if (!g_app.debug_hwnd) {
        RECT mrc{};
        GetWindowRect(g_app.main_hwnd, &mrc);
        g_app.debug_hwnd = CreateWindowExW(
            0,
            L"AirPlayTabDebugWnd",
            L"Debug Info",
            WS_OVERLAPPEDWINDOW,
            mrc.right + 12, mrc.top, 580, 540,
            nullptr, nullptr, g_app.hinst, nullptr
        );
        BOOL dark = TRUE;
        DwmSetWindowAttribute(g_app.debug_hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
    }
    if (IsWindowVisible(g_app.debug_hwnd)) {
        ShowWindow(g_app.debug_hwnd, SW_HIDE);
    } else {
        ShowWindow(g_app.debug_hwnd, SW_SHOW);
        SetForegroundWindow(g_app.debug_hwnd);
        updateDebugWindowContent(true);
    }
}

void refreshTelemetryAll() {
    // Auto-reannounce idle tabs if Windows network adapters change (e.g., Mobile Hotspot / USB Hotspot enabled)
    g_app.net_check_ticks += 1;
    if (g_app.net_check_ticks >= 8) {
        g_app.net_check_ticks = 0;
        auto cur_ips = getLocalIPv4Addresses();
        if (g_app.last_ip_snapshot.empty()) {
            g_app.last_ip_snapshot = cur_ips;
        } else if (cur_ips != g_app.last_ip_snapshot) {
            g_app.last_ip_snapshot = cur_ips;
            for (auto &up : g_app.tabs) {
                if (!up->is_streaming) {
                    up->appendLog("Network adapters changed; auto-reannouncing AirPlay...");
                    startSession(up.get());
                }
            }
            updateActiveTabVisibility();
        }
    }

    auto now = std::chrono::steady_clock::now();
    for (auto &up : g_app.tabs) {
        TabSession *s = up.get();
        double dt = std::max(0.05, std::chrono::duration<double>(now - s->last_sample).count());
        s->last_sample = now;

        WinVideoStats vs = s->video.consumeStats();
        WinAudioStats as = s->audio.consumeStats();
        double inst_fps = (double) vs.frames_interval / dt;
        double smoothed = (s->fps == 0.0) ? inst_fps : (s->fps * 0.55 + inst_fps * 0.45);
        if (vs.frames_interval == 0 && smoothed < 0.5) smoothed = 0.0;

        double vmbps = ((double) vs.bytes_interval * 8.0) / (dt * 1000000.0);
        double akbps = ((double) as.bytes_interval * 8.0) / (dt * 1000.0);

        std::lock_guard<std::mutex> lock(s->mu);
        s->fps = smoothed;
        s->video_mbps = vmbps;
        s->audio_kbps = akbps;
        s->last_vstats = vs;
        s->last_astats = as;
    }
    updateDebugWindowContent(false);
}

void layoutMainWindow() {
    RECT rc{};
    GetClientRect(g_app.main_hwnd, &rc);
    int cw = rc.right - rc.left;
    int ch = rc.bottom - rc.top;

    MoveWindow(g_app.tab_hwnd, 0, 0, cw, TAB_HEIGHT, TRUE);

    int bx = 8;
    int by = TAB_HEIGHT + 4;
    int bh = 26;
    auto place = [&](HWND btn, int bw) {
        MoveWindow(btn, bx, by, bw, bh, TRUE);
        bx += bw + 6;
    };
    place(g_app.btn_new_tab, 78);
    place(g_app.btn_close_tab, 78);
    place(g_app.btn_rename, 72);
    place(g_app.btn_mute, 64);
    place(g_app.btn_on_top, 70);
    place(g_app.btn_low_latency, 96);
    place(g_app.btn_bridge, 86);
    place(g_app.btn_debug, 96);
    place(g_app.btn_disconnect, 86);

    int vy = TAB_HEIGHT + TOOLBAR_HEIGHT;
    int vh = std::max(100, ch - vy);
    for (auto &up : g_app.tabs) {
        if (up->video_hwnd) {
            MoveWindow(up->video_hwnd, 0, vy, cw, vh, TRUE);
            up->video.resize(cw, vh);
        }
    }
}

void paintStandbyView(HWND hwnd, HDC hdc) {
    RECT rc{};
    GetClientRect(hwnd, &rc);
    rc.top = TAB_HEIGHT + TOOLBAR_HEIGHT;
    FillRect(hdc, &rc, g_app.dark_bg_brush);

    TabSession *s = activeSession();
    if (!s || s->is_streaming) return;

    SetBkMode(hdc, TRANSPARENT);

    std::string name, st, br, dev_id;
    {
        std::lock_guard<std::mutex> lock(s->mu);
        name = s->receiver_name;
        st = s->status_text;
        br = s->bridge_status;
        dev_id = s->device_id;
    }

    int cy = rc.top + (rc.bottom - rc.top) / 2 - 90;
    auto drawCentered = [&](const std::wstring &txt, int y, HFONT font, COLORREF col) {
        HFONT old = (HFONT) SelectObject(hdc, font);
        SetTextColor(hdc, col);
        RECT tr{rc.left + 24, y, rc.right - 24, y + 36};
        DrawTextW(hdc, txt.c_str(), -1, &tr, DT_CENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        SelectObject(hdc, old);
    };

    drawCentered(utf8ToWide(name), cy, g_app.ui_font, RGB(245, 248, 255));
    drawCentered(utf8ToWide(st), cy + 30, g_app.ui_font, RGB(96, 210, 140));
    drawCentered(L"Open Control Center -> Screen Mirroring on iPhone / iPad / Mac and select this tab.", cy + 66, g_app.ui_font, RGB(165, 175, 195));
    drawCentered(L"No shared Wi-Fi? Enable Windows Mobile Hotspot, USB Hotspot, or click Bridge...", cy + 94, g_app.ui_font, RGB(130, 170, 230));

    auto ips = getLocalIPv4Addresses();
    std::string ip_line = "Local IPs: ";
    if (ips.empty()) {
        ip_line += "None detected";
    } else {
        for (size_t i = 0; i < ips.size() && i < 3; ++i) {
            if (i > 0) ip_line += "  |  ";
            ip_line += ips[i];
        }
    }
    drawCentered(utf8ToWide(ip_line), cy + 128, g_app.mono_font, RGB(145, 155, 175));

    if (!br.empty()) {
        drawCentered(utf8ToWide(br), cy + 156, g_app.mono_font, RGB(120, 200, 255));
    }
}

LRESULT CALLBACK MainWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_CREATE: {
            g_app.main_hwnd = hwnd;

            HMENU menu = CreateMenu();
            HMENU file_m = CreatePopupMenu();
            AppendMenuW(file_m, MF_STRING, ID_MENU_NEW_TAB, L"New Receiver Tab\tCtrl+T");
            AppendMenuW(file_m, MF_STRING, ID_MENU_CLOSE_TAB, L"Close Tab\tCtrl+W");
            AppendMenuW(file_m, MF_STRING, ID_MENU_RENAME, L"Rename Receiver...\tCtrl+R");
            AppendMenuW(file_m, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(file_m, MF_STRING, ID_MENU_EXIT, L"Exit");
            AppendMenuW(menu, MF_POPUP, (UINT_PTR) file_m, L"File");

            HMENU stream_m = CreatePopupMenu();
            AppendMenuW(stream_m, MF_STRING, ID_MENU_LOW_LATENCY, L"Toggle Low Latency (50ms)\tCtrl+L");
            AppendMenuW(stream_m, MF_STRING, ID_MENU_HEVC, L"Toggle HEVC (4K)");
            AppendMenuW(stream_m, MF_STRING, ID_MENU_MUTE, L"Mute / Unmute\tCtrl+M");
            AppendMenuW(stream_m, MF_STRING, ID_MENU_ON_TOP, L"Always on Top");
            AppendMenuW(stream_m, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(stream_m, MF_STRING, ID_MENU_DISCONNECT, L"Disconnect Device");
            AppendMenuW(menu, MF_POPUP, (UINT_PTR) stream_m, L"Stream");

            HMENU net_m = CreatePopupMenu();
            AppendMenuW(net_m, MF_STRING, ID_MENU_BRIDGE, L"Connect Remote Bridge...");
            AppendMenuW(net_m, MF_STRING, ID_MENU_BRIDGE_STOP, L"Disconnect Remote Bridge");
            AppendMenuW(menu, MF_POPUP, (UINT_PTR) net_m, L"Network");

            HMENU dbg_m = CreatePopupMenu();
            AppendMenuW(dbg_m, MF_STRING, ID_MENU_DEBUG_WIN, L"Debug Info Window\tCtrl+Shift+D");
            AppendMenuW(dbg_m, MF_STRING, ID_MENU_VERBOSE, L"Verbose C Logs");
            AppendMenuW(menu, MF_POPUP, (UINT_PTR) dbg_m, L"Debug");

            SetMenu(hwnd, menu);

            g_app.tab_hwnd = CreateWindowExW(0, WC_TABCONTROLW, L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | TCS_TABS,
                                             0, 0, 800, TAB_HEIGHT, hwnd, (HMENU) ID_TAB_CTRL, g_app.hinst, nullptr);
            SendMessageW(g_app.tab_hwnd, WM_SETFONT, (WPARAM) g_app.ui_font, TRUE);

            auto mkBtn = [&](const wchar_t *txt, int id) -> HWND {
                HWND b = CreateWindowExW(0, L"BUTTON", txt, WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                                         0, 0, 80, 26, hwnd, (HMENU) (UINT_PTR) id, g_app.hinst, nullptr);
                SendMessageW(b, WM_SETFONT, (WPARAM) g_app.ui_font, TRUE);
                return b;
            };

            g_app.btn_new_tab = mkBtn(L"+ New Tab", ID_BTN_NEW_TAB);
            g_app.btn_close_tab = mkBtn(L"Close Tab", ID_BTN_CLOSE_TAB);
            g_app.btn_rename = mkBtn(L"Rename", ID_BTN_RENAME);
            g_app.btn_mute = mkBtn(L"Mute", ID_BTN_MUTE);
            g_app.btn_on_top = mkBtn(L"Pin Top", ID_BTN_ON_TOP);
            g_app.btn_low_latency = mkBtn(L"LowLat: ON", ID_BTN_LOW_LATENCY);
            g_app.btn_bridge = mkBtn(L"Bridge...", ID_BTN_BRIDGE);
            g_app.btn_debug = mkBtn(L"Debug Info", ID_BTN_DEBUG);
            g_app.btn_disconnect = mkBtn(L"Disconnect", ID_BTN_DISCONNECT);

            SetTimer(hwnd, TIMER_TELEMETRY, 250, nullptr);
            createNewTab();
            return 0;
        }
        case WM_SIZE:
            layoutMainWindow();
            return 0;
        case WM_NOTIFY: {
            auto *nm = (NMHDR *) lParam;
            if (nm && nm->idFrom == ID_TAB_CTRL && nm->code == TCN_SELCHANGE) {
                g_app.active_tab = TabCtrl_GetCurSel(g_app.tab_hwnd);
                updateActiveTabVisibility();
                updateDebugWindowContent(true);
            }
            return 0;
        }
        case WM_TIMER:
            if (wParam == TIMER_TELEMETRY) {
                refreshTelemetryAll();
            }
            return 0;
        case WM_APP_SESSION_DIRTY:
            updateActiveTabVisibility();
            updateDebugWindowContent(false);
            return 0;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);
            RECT top_bar{0, TAB_HEIGHT, ps.rcPaint.right, TAB_HEIGHT + TOOLBAR_HEIGHT};
            FillRect(hdc, &top_bar, g_app.dark_ctrl_brush);
            paintStandbyView(hwnd, hdc);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_COMMAND: {
            int id = LOWORD(wParam);
            TabSession *s = activeSession();
            switch (id) {
                case ID_BTN_NEW_TAB:
                case ID_MENU_NEW_TAB:
                    createNewTab();
                    break;
                case ID_BTN_CLOSE_TAB:
                case ID_MENU_CLOSE_TAB:
                    closeActiveTab();
                    break;
                case ID_BTN_RENAME:
                case ID_MENU_RENAME:
                    promptRenameActiveTab();
                    break;
                case ID_BTN_MUTE:
                case ID_MENU_MUTE:
                    if (s) {
                        s->muted = !s->muted;
                        s->audio.setUserVolume(1.0f, s->muted);
                        updateActiveTabVisibility();
                    }
                    break;
                case ID_BTN_ON_TOP:
                case ID_MENU_ON_TOP:
                    g_app.always_on_top = !g_app.always_on_top;
                    SetWindowPos(hwnd, g_app.always_on_top ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
                    updateActiveTabVisibility();
                    break;
                case ID_BTN_LOW_LATENCY:
                case ID_MENU_LOW_LATENCY:
                    if (s) {
                        s->low_latency = !s->low_latency;
                        startSession(s);
                        updateActiveTabVisibility();
                    }
                    break;
                case ID_MENU_HEVC:
                    if (s) {
                        s->enable_h265 = !s->enable_h265;
                        startSession(s);
                        updateActiveTabVisibility();
                    }
                    break;
                case ID_BTN_BRIDGE:
                case ID_MENU_BRIDGE:
                    promptRemoteBridge();
                    break;
                case ID_MENU_BRIDGE_STOP:
                    if (s) {
                        s->bridge_enabled = false;
                        saveBridgeEndpoint("");
                        startSession(s);
                        updateActiveTabVisibility();
                    }
                    break;
                case ID_BTN_DEBUG:
                case ID_MENU_DEBUG_WIN:
                    toggleDebugWindow();
                    break;
                case ID_MENU_VERBOSE:
                    if (s) {
                        s->verbose_logs = !s->verbose_logs;
                        if (s->server) ux_server_set_log_level(s->server, s->verbose_logs ? 7 : 5);
                        updateDebugWindowContent(false);
                    }
                    break;
                case ID_BTN_DISCONNECT:
                case ID_MENU_DISCONNECT:
                    if (s && s->server) {
                        ux_server_disconnect(s->server);
                    }
                    break;
                case ID_MENU_EXIT:
                    PostMessageW(hwnd, WM_CLOSE, 0, 0);
                    break;
            }
            return 0;
        }
        case WM_CLOSE:
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            KillTimer(hwnd, TIMER_TELEMETRY);
            SetThreadExecutionState(ES_CONTINUOUS);
            for (auto &up : g_app.tabs) {
                stopSession(up.get());
                up->video.shutdown();
            }
            g_app.tabs.clear();
            if (g_app.debug_hwnd) DestroyWindow(g_app.debug_hwnd);
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR pCmdLine, int nCmdShow) {
    g_app.hinst = hInstance;
    g_app.startup_bridge = getSavedBridgeEndpoint();
    if (pCmdLine && pCmdLine[0]) {
        std::string cmd = wideToUtf8(pCmdLine);
        auto pos = cmd.find("--bridge ");
        if (pos != std::string::npos) {
            std::string rest = cmd.substr(pos + 9);
            auto sp = rest.find(' ');
            g_app.startup_bridge = (sp == std::string::npos) ? rest : rest.substr(0, sp);
        }
    }

    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    MFStartup(MF_VERSION);

    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_TAB_CLASSES};
    InitCommonControlsEx(&icc);

    g_app.ui_font = CreateFontW(-14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    g_app.mono_font = CreateFontW(-13, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                  OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, FIXED_PITCH, L"Consolas");
    g_app.dark_bg_brush = CreateSolidBrush(RGB(14, 17, 26));
    g_app.dark_ctrl_brush = CreateSolidBrush(RGB(22, 26, 36));

    HICON app_icon = LoadIconW(hInstance, MAKEINTRESOURCEW(101));

    WNDCLASSEXW wc_main{};
    wc_main.cbSize = sizeof(wc_main);
    wc_main.lpfnWndProc = MainWndProc;
    wc_main.hInstance = hInstance;
    wc_main.hIcon = app_icon;
    wc_main.hIconSm = app_icon;
    wc_main.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc_main.hbrBackground = g_app.dark_bg_brush;
    wc_main.lpszClassName = L"AirPlayTabMainWnd";
    RegisterClassExW(&wc_main);

    WNDCLASSEXW wc_vid{};
    wc_vid.cbSize = sizeof(wc_vid);
    wc_vid.lpfnWndProc = VideoChildProc;
    wc_vid.hInstance = hInstance;
    wc_vid.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc_vid.lpszClassName = L"AirPlayTabVideoChild";
    RegisterClassExW(&wc_vid);

    WNDCLASSEXW wc_dbg{};
    wc_dbg.cbSize = sizeof(wc_dbg);
    wc_dbg.lpfnWndProc = DebugWndProc;
    wc_dbg.hInstance = hInstance;
    wc_dbg.hIcon = app_icon;
    wc_dbg.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc_dbg.hbrBackground = g_app.dark_bg_brush;
    wc_dbg.lpszClassName = L"AirPlayTabDebugWnd";
    RegisterClassExW(&wc_dbg);

    HWND main_hwnd = CreateWindowExW(
        0,
        L"AirPlayTabMainWnd",
        L"AirPlay Tab",
        WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT, 980, 680,
        nullptr, nullptr, hInstance, nullptr
    );
    BOOL dark = TRUE;
    DwmSetWindowAttribute(main_hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));

    ShowWindow(main_hwnd, nCmdShow);
    UpdateWindow(main_hwnd);

    ACCEL accels[6] = {
        {FCONTROL | FVIRTKEY, 'T', ID_MENU_NEW_TAB},
        {FCONTROL | FVIRTKEY, 'W', ID_MENU_CLOSE_TAB},
        {FCONTROL | FVIRTKEY, 'R', ID_MENU_RENAME},
        {FCONTROL | FVIRTKEY, 'M', ID_MENU_MUTE},
        {FCONTROL | FVIRTKEY, 'L', ID_MENU_LOW_LATENCY},
        {FCONTROL | FSHIFT | FVIRTKEY, 'D', ID_MENU_DEBUG_WIN},
    };
    HACCEL haccel = CreateAcceleratorTableW(accels, 6);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        if (!TranslateAcceleratorW(main_hwnd, haccel, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    DestroyAcceleratorTable(haccel);
    DeleteObject(g_app.ui_font);
    DeleteObject(g_app.mono_font);
    DeleteObject(g_app.dark_bg_brush);
    DeleteObject(g_app.dark_ctrl_brush);
    MFShutdown();
    CoUninitialize();
    WSACleanup();
    return 0;
}
