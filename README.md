# AirPlay Tab (`Airplay-App-for-MacOS`)

A native AirPlay Receiver app for **macOS** and **Windows** that lets you mirror iPhone, iPad, and Mac devices into **tabbed windows** with hardware-accelerated H.264/HEVC decoding and low-latency audio playback.

## Download

<p align="left">
  <a href="https://github.com/jonasleung119-boop/Airplay-App-for-MacOS/releases/latest/download/AirPlayTab-macOS-arm64.dmg">
    <img src="https://img.shields.io/badge/Download%20for%20macOS-AirPlay%20Tab%20(.dmg)-0071E3?style=for-the-badge&logo=apple&logoColor=white" alt="Download for macOS" />
  </a>
  &nbsp;
  <a href="https://github.com/jonasleung119-boop/Airplay-App-for-MacOS/releases/latest/download/AirPlayTab.exe">
    <img src="https://img.shields.io/badge/Download%20for%20Windows-AirPlayTab%20(.exe)-0078D6?style=for-the-badge&logo=windows&logoColor=white" alt="Download for Windows" />
  </a>
</p>

- **macOS (`AirPlayTab-macOS-arm64.dmg`)**: Double-click the `.dmg` and drag `AirPlay Tab.app` into **Applications** (a `.app` is a macOS directory bundle, so `.dmg` delivers `AirPlay Tab.app` directly without `.zip`). On first open, allow **Local Network** access (if Gatekeeper warns, right-click → **Open** or run `xattr -cr "/Applications/AirPlay Tab.app"`).
- **Windows (`AirPlayTab.exe`)**: Direct single-file `.exe` — zero install, no admin needed, double-click to run. For cross-network mirroring, also grab [`airplay-bridge.exe`](https://github.com/jonasleung119-boop/Airplay-App-for-MacOS/releases/latest/download/airplay-bridge.exe).
- View all releases: [GitHub Releases](https://github.com/jonasleung119-boop/Airplay-App-for-MacOS/releases)

## Features

- **Native macOS Window Tabs (`NSWindowTabGroup`)**: Open multiple AirPlay receiver tabs (`⌘T` or `+` in the titlebar), drag tabs out into separate windows, merge all windows, and rename each tab's AirPlay target independently.
- **Simultaneous Multi-Device Mirroring**: Each tab runs an isolated AirPlay receiver endpoint with its own MAC/device ID and ephemeral port so multiple devices can mirror at the same time without colliding with macOS's built-in AirPlay Receiver (port 7000).
- **Hardware-Accelerated Video (`VideoToolbox` / `AVSampleBufferDisplayLayer`)**: Decodes H.264 and HEVC (4K) streams natively on Apple Silicon / Intel Macs with automatic aspect-ratio tracking on rotation.
- **Native CoreAudio Playback (`AudioToolbox` / `AVAudioEngine`)**: Supports ALAC, AAC-LC, AAC-ELD, and PCM with per-tab volume and mute controls.
- **Hover Stream HUD**: Resolution, codec, live FPS, mute/volume slider, fit-window-to-aspect (`⌘F`), Always on Top (`⌥⌘T`), and Disconnect.

## Requirements

- macOS 14.0+ (Apple Silicon or Intel)
- Swift 6 / Command Line Tools (or Xcode)
- Homebrew packages for static C core dependencies:
  ```bash
  brew install openssl@3 libplist
  ```

## Build & Run

Build the `.app` bundle (output at `build/AirPlay Tab.app`):

```bash
chmod +x scripts/build-app.sh
./scripts/build-app.sh release
open "build/AirPlay Tab.app"
```

For quick debug builds:

```bash
./scripts/build-app.sh debug
open "build/AirPlay Tab.app"
```

## Usage

1. Launch **AirPlay Tab.app** and allow **Local Network** access if macOS prompts.
2. On your iPhone or iPad, open **Control Center → Screen Mirroring** and choose the receiver name shown in your tab (e.g., `Mac (Tab 1)`).
3. Press **`⌘T`** (or click **`+`** in the tab bar) to spin up another AirPlay receiver tab for a second Apple device.
4. Press **`⇧⌘D`** to open the live **Debug Info** inspector in a separate window (`⌘D` toggles the inline overlay).

## Windows Portable Edition (`windows/`) & Cross-Network Bridge (`bridge/`)

The `windows/` directory provides a **zero-install, single-file portable Windows x64 app** (`AirPlayTab.exe`) using native Win32 tabs, Direct3D 11 + Media Foundation hardware H.264/HEVC decoding, WASAPI audio, and UxPlay's built-in `mdnsd` (no Bonjour or GStreamer installer required).

### Download / CI Build
Use the **Download for Windows (`.exe`)** button above (from [GitHub Releases](https://github.com/jonasleung119-boop/Airplay-App-for-MacOS/releases)), or build from source via GitHub Actions (`.github/workflows/build-windows.yml`), which compiles standalone `AirPlayTab.exe` and `airplay-bridge.exe` using MSYS2 `UCRT64` static linking.

### Mirroring When Not on the Same Wi-Fi Network
Native iOS Control Center AirPlay requires same-subnet mDNS or Apple AWDL (not available on Windows). You have two zero-install ways to mirror without shared Wi-Fi:
1. **Windows Mobile Hotspot or iPhone USB/Wi-Fi Hotspot**: Enable Mobile Hotspot on Windows (or Personal Hotspot on iPhone); `AirPlayTab.exe` automatically advertises on that direct interface.
2. **Remote AirPlay Bridge (`airplay-bridge`)**:
   - Run `airplay-bridge --listen 7200` on any Mac, Linux, or Windows machine on your iPhone's Wi-Fi (or reachable via Tailscale/VPN/port-forward).
   - In `AirPlayTab.exe`, click **`Bridge...`** and enter `<bridge-host>:7200` to tunnel AirPlay + Mirroring + Audio across networks.

## License

This project embeds [UxPlay](https://github.com/FDH2/UxPlay)'s AirPlay protocol core (`Sources/CUxPlay`) and is licensed under the **GNU General Public License v3.0** (see [`LICENSE`](LICENSE)). Third-party component licenses for `playfair` and `llhttp` are preserved in [`Sources/CUxPlay/LICENSES`](Sources/CUxPlay/LICENSES).
