# AirPlay Tab (`Airplay-App-for-MacOS`)

A native macOS AirPlay Receiver app that lets you mirror iPhone, iPad, and Mac devices into **native macOS tabbed windows** (`NSWindowTabGroup`) with hardware-accelerated H.264/HEVC decoding and low-latency audio playback.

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
2. On your iPhone or iPad, open **Control Center → Screen Mirroring** and choose the receiver name shown in your tab (e.g., `Mac AirPlay`).
3. Press **`⌘T`** (or click **`+`** in the tab bar) to spin up another AirPlay receiver tab for a second Apple device.

## License

This project embeds [UxPlay](https://github.com/FDH2/UxPlay)'s AirPlay protocol core (`Sources/CUxPlay`) and is licensed under the **GNU General Public License v3.0** (see [`LICENSE`](LICENSE)). Third-party component licenses for `playfair` and `llhttp` are preserved in [`Sources/CUxPlay/LICENSES`](Sources/CUxPlay/LICENSES).
