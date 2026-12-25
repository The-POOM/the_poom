# POOM

POOM is an open-source portable embedded multitool built to **Pentest. Play. Create.** If you are new to embedded systems, wireless tooling, or device security, start with the labs and guided material at [poom.stellar-iot.com](https://poom.stellar-iot.com/).

The goal of POOM is to help people learn by building, testing, and exploring, even if they are not specialists yet. It is also a community project for curious learners who want to understand how these systems work in practice.

POOM is an ESP-IDF-based multitool firmware project built around wireless research, embedded tooling, on-device utilities, and host-assisted capture workflows.

At a high level, this repository contains:

- an on-device OLED-first launcher and app pack
- reusable modules for Wi-Fi, BLE, NFC, capture, storage, and UI

Depending on the board and build, the platform combines Wi-Fi, Bluetooth LE,
NFC, infrared transmission and reception, microSD storage, USB, an OLED display,
physical controls, and hardware interfaces. POOM can be operated through its
screen and controls; USB provides access to development, debugging, CLI, and
supported capture-export workflows.

## Current Scope

The current codebase is centered on these areas:

- Wi-Fi security and diagnostics workflows
- BLE scanning, tracking, control, and export
- IEEE 802.15.4, Zigbee, and Thread-related tooling
- NFC and IR utilities
- maker-oriented tools such as plotting, IMU streaming, Edge AI, and scripting
- drone scan and emulation helpers
- host export paths for PCAP and live Wireshark analysis

## Community Games & Apps

Discover, download, and install games and applications created
by the POOM community.

### Jay Chugstein's Collection

A collection of free POOM apps and Arduboy games adapted for
POOM, with direct installation from your web browser.

- [POOM Apps](https://jaychugstein.github.io/POOM-Apps/)
- [Arduboy Games Collection](https://jaychugstein.github.io/POOM-Apps/#arduboy)

Created and maintained by [@jaychugstein](https://github.com/jaychugstein).

Want to share your own games or apps? Join our
[Community Discussions](https://github.com/The-POOM/the_poom/discussions).

## Platform

- Framework: ESP-IDF `v6.1.0`
- Main targets: `esp32c5`

## Repository Layout

```text
.
├── applications/          # Firmware applications and launcher-facing app packs
├── board/                 # Board-specific assets and configuration
├── drivers/               # Hardware-facing drivers
├── kernel/                # Internal runtime helpers and shared services
├── main/                  # Firmware entry point
├── modules/               # Reusable POOM modules
├── third-party/           # Bundled third-party components
└── CMakeLists.txt         # Root ESP-IDF build entry
```

## Firmware Architecture

The firmware is split into two main layers:

### Launcher and application layer

- `applications/poom_menu/`
  Top-level launcher and navigation shell.
- `applications/poom_app_pack/`
  Main on-device app pack used by the OLED UI.

The current launcher groups apps into five user-facing families:

- `THE BEAST`
  Wireless and RF tools such as passive detectors, packet capture, network diagnostics, and authorized lab tests.
- `THE ZEN`
  Creative and control utilities such as MIDI, BLE media control, NFC, PicoPass, IR, and web-facing helpers.
- `THE GAMER`
  Game-slot management and controller-style experiences such as BLE keyboard and Wii-related flows.
- `THE MAKER`
  Development tools such as sensor plotting, drone tools, Lua, I2C, and Edge AI.
- `SETTINGS`
  Button feedback, firmware update and information, Wi-Fi configuration, and SD file management.

### Menu Map

The following entries are present in the launcher source. Availability depends on
the target, board peripherals, and build configuration. Entries that remain
commented out in the menu source are intentionally not listed. The current
`sdkconfig` targets ESP32-C5; another checkout or configuration may differ.

#### THE BEAST

| Application | What it does |
| --- | --- |
| `CLI` | Opens the USB console for available POOM, NFC, configuration, and drone commands. |
| `DEAUTH` | Scans Wi-Fi networks and runs authorized deauthentication tests in controlled environments. |
| `BAD MSG` | Exercises selected client behavior using crafted EAPOL-Key messages. |
| `ASSOC SLEEP` | Exercises association behavior with crafted association frames. |
| `QUIET TIME` | Sends quiet-period management information for controlled compatibility tests. |
| `CHANNEL SWITCH` | Tests channel-switch announcements in an authorized Wi-Fi lab. |
| `SAE COMMIT FLOOD` | Generates SAE commit traffic for controlled resilience testing. |
| `PROBE REQUEST FLOOD` | Generates probe requests for controlled receiver and monitoring tests. |
| `AP CLONE SPAM` | Generates test AP advertisements using selected network information. |
| `DEAUTH DET` | Passively detects and summarizes suspicious Wi-Fi deauthentication or disassociation traffic. |
| `FOX HUNT` | Helps locate an observed Wi-Fi target using received signal observations. |
| `KARMA` | Tests probe-response and association behavior in an authorized Wi-Fi lab. |
| `SPAM WIFI` | Generates synthetic Wi-Fi beacon/SSID traffic for compatibility and stress testing. |
| `SPAM BLE` | Generates synthetic BLE advertisements for compatibility and stress testing. |
| `CAPTIVE PORTAL` | Runs the captive-portal demonstration and its on-device configuration flow. |
| `TV OFF` | Transmits supported infrared power commands for authorized device testing. |
| `BLE DETECT` | Passively inventories nearby BLE devices and filters recognized trackers or wearable surveillance devices. |
| `FIND MY BEEP` | Sends a sound request to eligible selected Find My candidates; a successful request does not guarantee audible output. |
| `WIFI DETECT` | Finds Wi-Fi devices, passively observes clients active on a selected AP, and monitors candidates matching Flock/ALPR or IP-camera signatures. |
| `HANDSHAKE VAULT` | Opens the on-device handshake analysis workflow or exports saved `.22000` and `.pcap` files over a local Wi-Fi connection. |
| `POOMGOTCHI` | Runs a session-based Wi-Fi handshake observation workflow with target history, statistics, band selection, and optional active assistance. |
| `SNIFFER` | Captures selected radio traffic to PCAP, using SD when available or UART as a fallback. |
| `SNNIFER RT` | Starts real-time BLE or IEEE 802.15.4 capture for host-assisted analysis. |
| `SCAN CHANNELS` | Displays Wi-Fi or IEEE 802.15.4 activity; a selected Wi-Fi channel opens `WIFI AIR` with frames/s, retry percentage, deauths/s, frame mix, RTS, and CTS. |
| `SPECTRUM` | Displays a Wi-Fi RSSI trace or waterfall with channel ranges and peak hold. |
| `DEVICE INSPECTOR` | Time-slices Wi-Fi, BLE, and IEEE 802.15.4 observations to summarize nearby activity. |
| `WIFI GUARD` | Monitors Wi-Fi beacon consistency and traffic patterns and can save requested reports. |
| `WIFI RECON` | Observes access points, stations, and probes and can save session reports. |
| `CSI RF MOTION` | Provides an experimental selected-AP RF-variation view when supported and enabled. |
| `WARDRIVING NODE` | Acts as an ESP-NOW Wi-Fi scanning node for a supported external wardriving core. |
| `SCAN NET` | Connects to an authorized network and discovers local hosts and selected services. |
| `SECURITY AUDIT` | Runs authorized network discovery, service inspection, and exposure-assessment workflows. |
| `ZB PENTEST` | Opens Zigbee reconnaissance, capture, device discovery, and authorized lab operations. |
| `ZB ACK TEST` | Runs a confirmed, bounded IEEE 802.15.4 ACK transmission experiment against a selected observed node. |
| `HTTP LOAD` | Generates controlled HTTP requests for testing a server you own. |
| `PROBE REQ` | Passively lists Wi-Fi client probe requests, including requested SSID, MAC, RSSI, and channel. |

#### Detector modes

| Detector | Mode | What it shows |
| --- | --- | --- |
| `BLE DETECT` | `BLE DEVICES` | Nearby BLE advertisers, including devices that do not match a known signature. |
| `BLE DETECT` | `TRACKERS` | Candidates matching AirTag, Samsung SmartTag, Tile, and supported Find My-style signatures. |
| `BLE DETECT` | `WEARABLES` | Candidates matching supported smart-glasses and body-camera signatures. |
| `WIFI DETECT` | `WIFI DEVICES` | Nearby Wi-Fi access points with SSID, signal level, channel, security, and detail view. |
| `WIFI DETECT` | `AP CLIENTS` | Passively selects an AP, fixes its channel, and lists client MACs observed in AP data frames without joining the network. |
| `WIFI DETECT` | `FLOCK/ALPR` | Possible Flock Safety and related ALPR devices identified from local Wi-Fi observations. |
| `WIFI DETECT` | `IP CAMERAS` | Possible IP cameras identified by camera-vendor OUI or a specific SSID keyword. |

#### THE ZEN

| Application | What it does |
| --- | --- |
| `MIDI` | Uses the device as a BLE MIDI controller with motion and button input. |
| `CONTROL` | Sends BLE HID media controls such as play, pause, next, and previous. |
| `NFC` | Provides NFC reading, inspection, storage, and supported emulation workflows. |
| `PICOPASS` | Reads and inspects supported PicoPass/iCLASS credentials and can save acquired data to SD. |
| `IR UNIV` | Learns, stores, browses, and transmits supported infrared remote commands. |
| `IR DISCOVERY` | Tests indexed IR signals to identify a compatible TV remote profile and can save a selected profile to SD. |
| `REMOTE SUITE` | Creates, opens, edits, and deletes custom remote layouts mapped to POOM buttons and combinations. |
| `POOM WEB` | Runs the local POOM web interface and its device-side command bridge. |

#### THE GAMER

| Application | What it does |
| --- | --- |
| `GAME SLOT` | Launches an installed game image or installs a compatible game binary from SD. |
| `GAME STORE` | Browses a game catalogue and downloads compatible games to SD for installation or launch. |
| `TINY CONTROL` | Uses the buttons as a compact BLE HID keyboard/controller. |
| `WII` | Converts device input into the configured Wii-style host controls. |

#### THE MAKER

| Application | What it does |
| --- | --- |
| `PLOT` | Plots accelerometer and gyroscope data on the OLED and supports BLE plot transport. |
| `DRONE SCAN` | Scans supported Wi-Fi and BLE Remote ID broadcasts and displays drone details. |
| `DRONE EMUL` | Emits controlled Remote ID test broadcasts for validating compatible receivers. |
| `I2C` | Scans the I2C bus and lists responding device addresses. |
| `LUA` | Selects and runs Lua scripts, normally from the SD card. |
| `EDGE AI` | Runs the configured Edge Impulse model and displays its inference results. |

#### SETTINGS

| Application | What it does |
| --- | --- |
| `BTN SOUND` | Enables or disables button feedback sounds. |
| `DFU` | Starts the local firmware-update workflow. |
| `FW INFO` | Shows firmware version, build, and OTA partition information. |
| `MOVE MENU` | Reorders menu entries within a category. |
| `RESET ORDER` | Restores the default menu order after confirmation. |
| `WI-FI` | Scans normal access points and manages connection credentials; it is separate from `WIFI DETECT`. |
| `WIFI PROFILES` | Manages saved Wi-Fi connection profiles. |
| `SD` | Browses files stored on the SD card and exposes supported file actions. |
| `SLEEP` | Configures or enters deep sleep on supported ESP32-C5 builds. |



## Build and Flash

```bash
. "$HOME/esp/esp-idf/export.sh"

# Build for ESP32-C5
idf.py set-target esp32c5
idf.py build

# Flash and monitor
idf.py flash monitor
```

## Security and Legal

POOM includes offensive-security and active-radio capabilities intended strictly for:

- authorized penetration testing
- controlled laboratory environments
- educational and defensive research

Use only with explicit permission and in compliance with local laws and regulations.

## Contributing

For consistency in this repository:

- keep code and documentation in English
- prefer `poom_*` naming for reusable modules
- update documentation when behavior changes
- keep APIs small, explicit, and maintainable
