## POOM 1.0.20

### USER EXPERIENCE & COMMUNITY EXPANSION

- A new firmware update focused on improving the POOM user experience, expanding NFC capabilities, refining network analysis tools and introducing new community-developed features.

### USER EXPERIENCE — INTERFACE IMPROVEMENTS

- Expanded the unified POOM interface across multiple applications.
- Standardized navigation controls, layouts, icons and scrolling indicators.
- Improved readability and information organization.
- Enhanced tab navigation and button consistency across applications.
- Maintained efficient memory usage while expanding the user interface.

### NFC — APPLICATION REDESIGN

- Reorganized NFC into dedicated applications:
  - **NFC READER:** Identify NFC cards and tags, including manufacturer, UID, technology and supported capabilities.
  - **PAYMENT CARD:** Inspect available EMV card information and recent transaction details, with sensitive information masked.
  - **MIFARE CLASSIC:** Inspect MIFARE 1K/4K cards, blocks, card information and recovered keys.
- Improved ISO-DEP card reading and identifier visualization.
- Integrated MIFARE Classic restoration into its dedicated application.
- Added a card placement screen before scanning.
- Improved card information screens and overall NFC navigation.

### WIFI RECON — NETWORK OBSERVATION

- Redesigned the Observer interface using the unified POOM visual style.
- Improved navigation across probe requests, access points, channels, system information and stations.
- Enhanced visualization of signal strength, device addresses, channels and activity statistics.
- Improved device inspection screens and network information readability.
- Simplified navigation and removed redundant screens.

### SCAN CHANNELS — RADIO ACTIVITY

- Redesigned channel selection and monitoring screens.
- Improved visualization of channel activity, statistics and captured frames.
- Enhanced **MIX**, **SUMMARY** and **FRAMES** views.
- Improved navigation between channels and monitoring modes.
- Optimized information presentation for better wireless activity analysis.

### SCAN NET — NETWORK DISCOVERY

- Simplified the network scanning and configuration workflow.
- Added configurable port scanning with common service presets and custom ports.
- Improved local network host discovery and response-time visualization.
- Organized host inspection into dedicated views:
  - **HOST:** Host information.
  - **TCP:** Open TCP ports.
  - **UDP:** Responsive UDP ports.
  - **SSH:** Available SSH service information.
- Improved full TCP scanning and result visualization.
- Enhanced navigation between discovered hosts and available services.

### POLTERPOOM — COMMUNITY APPLICATION

- Introduced **PolterPoom**, a community-developed paranormal exploration application designed specifically for POOM.
- Includes **Spirit Box** and **Hunt Mode** for interactive experiments and environmental monitoring.
- Offers a playful way to explore POOM's sensing capabilities.
- An open-source experimental project with opportunities for further sensor integration and community improvements.
- Project repository: [PolterPoom](https://github.com/jaychugstein/PolterPoom)

### THE GAMER — QUICK GAME EXIT

- Added the ability to exit any running game by holding **LEFT + A + B for 2 seconds**.
- Returns directly to **THE GAMER** without requiring a manual power cycle.

### **SPECIAL THANKS**

- Special thanks to [**@l3allzh4ck**](https://github.com/l3allzh4ck) for his continued technical contributions, improvements and support in the development of POOM.
- Special thanks to [**@jaychugstein**](https://github.com/jaychugstein) for bringing creativity and new possibilities to POOM through community-developed applications such as PolterPoom.
- Thanks to everyone developing applications, testing new features, reporting issues and sharing ideas with the POOM community.

**Let's keep building, experimenting and exploring new possibilities together!**

**POOM keeps evolving thanks to its community!**




## POOM 1.0.19

### ZIGBEE EXPANSION & COMMUNITY UPDATE

- A major firmware update introducing native Zigbee and IEEE 802.15.4 research and security testing capabilities, alongside new community-developed applications and improvements.

### ZIGBEE — NETWORK RESEARCH & SECURITY TESTING

- **ZB PENTEST:** Added Zigbee network discovery, device inspection, topology analysis, frame monitoring, join activity, key management and PCAP capture.
- Includes MAC Association, ZDO Ping, Rejoin Testing, Device Discovery, Replay Lab, Lab Suite and Bulb Suite.
- **ZB ACK TEST:** Dedicated application for evaluating IEEE 802.15.4 acknowledgment behavior.
- Supports channels 11–26, channel hopping, persistent device inventories and experimental 6LoWPAN recognition.
- **This is just the beginning of Zigbee on POOM!** Developers, researchers and enthusiasts are invited to contribute new features, protocol research, improvements and experimental tools to help grow the Zigbee ecosystem.

### INFRARED — NEW APPLICATIONS

- **IR DISCOVERY:** Discover compatible infrared remote profiles by testing commands and evaluating device responses.
  - Supports discovery using actions such as Mute and Power On.
  - Includes response confirmation, candidate review and profile selection.
  - Saves compatible remote profiles for later use.
  - Uses an indexed infrared database stored on the microSD card.
- **REMOTE SUITE:** Create and manage personalized infrared remote controls using existing IR profiles.
  - Supports creating, opening, editing and deleting custom remotes.
  - Assign infrared commands to POOM buttons and button combinations.
  - Supports compatible `.ir` profiles stored on the microSD card.
  - Includes a consistent interface shared with IR Discovery.

### HANDSHAKE VAULT — CAPTURE MANAGEMENT

- Added **HANDSHAKE VAULT**, a dedicated entry point for managing Wi-Fi handshake captures and accessing existing handshake analysis capabilities.
- Added wireless file export through a local web interface.
- Supports exporting `.22000` and `.pcap` capture files.
- Includes Wi-Fi network selection and saved connection profile management.
- Local HTTP file transfers are intended for use on trusted networks.

### WIFI DETECTOR — HANDSHAKE CAPTURE IMPROVEMENTS

- Added contextual handshake capture directly from selected Wi-Fi clients.
- Added capture status information and retry options.
- Improved dual-band handling when candidates are discovered across multiple Wi-Fi bands.
- Added direct integration with the existing handshake analyzer, preserving the previous discovery context.
- Includes optional active security testing capabilities for authorized environments, disabled by default when starting targeted captures.

### POOMGOTCHI — DUAL-BAND & SESSION IMPROVEMENTS

- Added selectable Wi-Fi scanning modes:
  - **2.4 GHz:** Focus on 2.4 GHz networks.
  - **DUAL BAND:** Discover targets across 2.4 GHz and 5 GHz networks.
- Added real-time session statistics without interrupting capture operations.
- Improved network history management and duplicate target filtering.
- Improved target handling to continue processing available networks when a capture cannot be started.
- Added new animations and refined capture timing and active testing behavior.

### IR UNIVERSAL — IMPROVEMENTS

- Refactored infrared file parsing to share functionality with IR Discovery and Remote Suite.
- Maintained support for decoded and RAW infrared signals from compatible `.ir` files.
- Increased the maximum number of commands per IR file from **48 to 255**.
- Introduced dynamic command-list allocation to improve memory efficiency.

### SYSTEM IMPROVEMENTS

- Improved radio resource management for Zigbee and IEEE 802.15.4 operations.
- Added persistent storage for Zigbee device inventories and labels.
- Improved memory management across infrared applications.
- Improved Wi-Fi capture workflows, session management and application navigation.
- Expanded microSD integration for infrared profiles and network capture management.

### SPECIAL THANKS

- Special thanks to **[@michellemendezp](https://github.com/michellemendezp)** for her research, technical support and contributions to the development of POOM's Zigbee library.
- Special thanks to **[@l3allzh4ck](https://github.com/l3allzh4ck)** for the new infrared applications, Handshake Vault and improvements to Wi-Fi Detector, Poomgotchi and IR Universal.
- Thanks to everyone testing, reporting issues, sharing knowledge and contributing to the continued development of POOM.

**Let's keep building, experimenting and pushing POOM forward together!**

**POOM keeps evolving thanks to its community!**


## POOM 1.0.18

### COMMUNITY UPDATE — THE BEAST EXPANSION

- A major community-driven firmware update featuring new applications and significant improvements to **THE BEAST**.
- Special recognition to **[Kal — @valleytechsolutions](https://github.com/valleytechsolutions)** for expanding POOM's Wi-Fi, BLE, network analysis and security capabilities.
- This release also includes contributions from **[@l3allzh4ck](https://github.com/l3allzh4ck)**, bringing additional functionality and improvements to the POOM ecosystem.

### THE BEAST — WIFI & BLE TOOLS

- **WIFI ACTIONS:** Redesigned Wi-Fi operations with a simpler workflow: select an action, discover nearby targets, configure settings and start. Includes BAD MSG, ASSOC SLEEP, QUIET TIME, CHANNEL SWITCH, SAE COMMIT, PROBE REQUEST and AP CLONE.
- **SPAM WIFI:** Unified Wi-Fi beacon broadcasting with saved SSIDs, random names, funny presets and Rick Roll.
- **BLE DETECT:** Enhanced Bluetooth discovery with Apple Find My monitoring, iBeacon details and detection of potential Flipper, Flock, Meta and other BLE devices.
- **FIND MY BEEP:** Discover compatible nearby Bluetooth trackers and request an audible alert from selected devices. Supports individual selection and BEEP ALL.
- **SPAM BLE:** Added selectable BLE advertising modes for Apple Devices, Apple Juice, Sour Apple, Swift Pair, Samsung, Google Fast Pair, Flipper and All Families.
- **WIFI GUARD:** Expanded Wi-Fi monitoring to identify suspicious activity and potential Pwnagotchi, Pineapple-like, multi-SSID and Flock devices.
- **WIFI RECON:** Analyze relationships between access points, stations and probe requests to better understand nearby Wi-Fi activity.
- **RF MOTION:** Experimental Wi-Fi CSI application that analyzes radio signal variations to identify changes in the surrounding RF environment.
- **SCAN NET:** Discover devices on a connected network using ICMP and scan TCP ports (1–65535) to identify available services.

### WARDRIVING NODE

- Added **WARDRIVING NODE** to `THE BEAST`, allowing POOM to operate as an external ESP-NOW Wi-Fi scanning node for compatible wardriving systems.
- Supports three integration modes:
  - **BISCUIT NODE:** Connects POOM to a Biscuit Shop wardriving core.
  - **JCMK NODE:** Integrates with JustCallMeKoko's dual-band wardriving system.
  - **PIGLET NODE:** Supports the Hamspiced Piglet core protocol.
- Supports **2.4 GHz and 5 GHz Wi-Fi scanning**, forwarding discovered network information to an external core responsible for GPS and WiGLE logging.
- Added duplicate network filtering and an OLED interface displaying discovered networks, connection status, active channel and transmitted records.

### CRACK HS — HANDSHAKE AUDITING

- Added **CRACK HS** to `THE BEAST`, enabling on-device WPA/WPA2 password auditing using previously captured handshakes.
- Includes three password auditing modes:
  - **QUICK:** Tests common passwords with basic variations.
  - **SMART:** Expands the search using additional password patterns and network-name variations.
  - **SD LIST:** Supports custom password dictionaries stored on the microSD card.
- Added **Crack History** to track previous attempts, avoid unnecessary repeated tests and remember successfully recovered passwords.
- Designed for authorized security testing and identifying weak Wi-Fi credentials.

### SYSTEM IMPROVEMENTS

- Improved Wi-Fi and BLE resource management, scan handling and application cancellation.
- Added more detailed runtime statistics and improved network discovery workflows.
- Improved ESP32-C5 compatibility with **ESP-IDF v6.1**.
- Fixed OLED font rendering issues affecting labels in applications such as SPECTRUM.
- Improved application stability and integration with existing POOM features.

### SPECIAL THANKS

- Thanks to **Just Call Me Koko**, **Hedge / Biscuit Shop**, **Hamspiced / Piglet** and **Dragon Detector** for their open-source projects and protocol references.
- Thanks to everyone testing, reporting issues and helping improve POOM.

**POOM keeps evolving thanks to its community!**

## POOM 1.0.17

### 802.15.4 SNIFFER
- Improved **802.15.4 SNIFFER** in `THE BEAST > SNIFFER RT > 802.15.4`, providing enhanced real-time packet capture and Wireshark integration.
- Added per-frame metadata preservation:
  - **CHANNEL:** IEEE 802.15.4 channel used during reception.
  - **RSSI:** Received signal strength.
  - **LQI:** Link quality indicator.
  - **SFD TIMESTAMP:** Frame reception timestamp.
- Added **Packet Drop Monitoring** to track dropped frames when the capture queue is full.
- Added **Queue Usage Statistics** to monitor peak queue occupancy.
- Updated the **COBS transport protocol to version 2** for IEEE 802.15.4 captures.
- Updated [**poom-wireshark-bridge**](https://github.com/The-POOM/poom-wireshark-bridge) to support COBS v2 and **IEEE 802.15.4 TAP**, preserving channel, RSSI and LQI metadata while regenerating the FCS for improved Zigbee, Thread and Matter over Thread analysis in Wireshark.
- Improved the real-time OLED interface to display:
  - **CH:** Active IEEE 802.15.4 channel.
  - **P:** Captured packet count.
  - **D:** Dropped packet count.
  - **RSSI / LQI:** Latest received signal metrics.

### COMMUNITY CONTRIBUTIONS
- Currently reviewing community pull requests submitted by **@3allzh4ck** (PR #50 and #51) and **@anubisdarkwatch** (PR #52).
- Also reviewing issues and feedback submitted by **@thenrglabs**.


## POOM 1.0.16

### DEVICE INSPECTOR
- Added **DEVICE INSPECTOR** to `THE BEAST`, providing passive monitoring of nearby Wi-Fi, BLE and IEEE 802.15.4 activity.
- Added sequential radio scanning to prevent simultaneous Wi-Fi, BLE and IEEE 802.15.4 operations on POOM.
- Added a compact overview displaying detected Wi-Fi access points, BLE advertisers and active IEEE 802.15.4 channels.
- Added automatic scan rotation with **12-second intervals** between Wi-Fi, BLE and IEEE 802.15.4 phases.
- Added a blinking activity indicator to identify the currently active radio receiver.
- Added interactive controls:
  - **A:** Pause or resume the current scanning phase.
  - **B:** Stop scanning, release memory and return to THE BEAST.
- Optimised memory usage by allocating temporary survey data in PSRAM and releasing resources when the application closes.

### WIFI GUARD
- Added **WIFI GUARD** to `THE BEAST`, providing passive Wi-Fi security monitoring and unusual management-frame activity detection.
- Added support for **2.4 GHz and 5 GHz** channel monitoring on POOM.
- Added automatic channel hopping with **180 ms intervals** to observe nearby Wi-Fi activity.
- Added **Beacon Consistency Detection** with the following alerts:
  - **MULTI NETWORK NAMES:** Detects BSSIDs advertising multiple SSID names.
  - **SECURITY CONFLICT:** Detects matching SSIDs with inconsistent security configurations across BSSIDs.
  - **KNOWN TEST DEVICE:** Identifies BSSIDs matching the `00:13:37` test-device prefix.
- Added **Activity Detection** using rolling five-second observation windows:
  - **AUTH BURST:** Detects unusually high authentication-frame activity.
  - **PROBE BURST:** Detects excessive probe requests.
  - **CHANNEL SWITCH:** Detects repeated channel-switch announcements.
  - **EAPOL LOGOFF:** Detects repeated visible EAPOL Logoff frames.
  - **SAE BURST:** Detects unusually high WPA3-SAE authentication activity.
- Added a real-time monitoring interface displaying the active channel, detected access points, alert count and current alert status.
- Added **Alert Details** displaying channel information, frame counts, BSSID identifiers and relevant security information.
- Added automatic expiration of activity alerts after five seconds without matching traffic.
- Added **CSV REPORT EXPORT** to `/sdcard/wifi_guard/`, allowing detected warnings and active alerts to be saved to the microSD card.
- Added interactive controls:
  - **UP / DOWN:** Navigate between detected alerts.
  - **A:** Open alert details or save the selected alert report.
  - **B:** Return to monitoring or stop the application.
- Improved memory management with PSRAM-first allocation, automatic heap fallback and complete resource cleanup when exiting.
- Both applications operate in **passive monitoring mode**, without transmitting Wi-Fi traffic.


## POOM 1.0.15

### BLE DETECT
- Added **GATT RECON** to `THE BEAST → BLE DETECT → device detail → BLE ACTIONS`.
- Added GATT service and characteristic discovery for selected BLE devices.
- Added UUID and characteristic permission display (`READ`, `WRITE`, `NOTIFY`, `INDICATE`).
- Added support for reading GATT characteristics and displaying returned data in hexadecimal.
- Improved GATT navigation with full-width text and horizontal scrolling for long service and characteristic names.
- Optimised memory usage by reusing detector buffers and preserving HP SRAM.

### WIFI SPECTRUM
- Added **SPECTRUM** to `THE BEAST`, providing real-time Wi-Fi signal activity monitoring.
- Added support for **2.4 GHz and 5 GHz** channel scanning on ESP32-C5.
- Added **Spectrum View** with RSSI signal graphs, intensity visualization and strongest-channel detection.
- Added **Waterfall View** to visualize Wi-Fi activity over time, including signal bursts, busy channels and short transmissions.
- Added channel group switching for `2G`, `5G-A`, `5G-B` and `5G-C`.
- Added frequency labels, RSSI indicators and signal history visualization.
- Added interactive controls:
  - **UP / DOWN:** Switch between Wi-Fi channel groups.
  - **LEFT / RIGHT:** Switch between Spectrum and Waterfall views.
  - **A:** Pause or resume live scanning display.
  - **B:** Stop scanning, release memory and return to THE BEAST.
- Improved signal activity visualization using intensity patterns, RSSI reference levels and strongest-channel indicators.

### POWER MANAGEMENT
- Added **SLEEP** to the `CONFIG` menu for ESP32-C5 devices.
- Added configurable automatic deep-sleep timeout options: `OFF`, `1 MIN`, `5 MIN`, `15 MIN` and `30 MIN`.
- Added **SLEEP NOW** for manually entering deep sleep.
- Added persistent sleep settings stored in NVS.
- Added automatic idle timer reset on menu button activity.
- Added sleep menu controls:
  - **UP / DOWN:** Select `TIME` or `SLEEP NOW`.
  - **A (TIME):** Cycle through available sleep timeout options.
  - **A (SLEEP NOW):** Immediately enter deep sleep.
  - **B:** Return to the Config menu.
- Improved power management by turning off the OLED, LEDs and buzzer, and unmounting the SD card before sleep.
- Added wake-up support using the **Left button**, restarting POOM from deep sleep without restoring the previous application.

### Community Contributions

Special thanks to **THNRGLABS** for helping identify and investigate issues, providing valuable feedback, and contributing to the continuous improvement of POOM.

**Thank you for your support and dedication to the POOM community!**


## POOM 1.0.14

### FOX HUNT
- Added **Fox Hunt** to locate BLE devices, Wi-Fi access points and connected clients using RSSI.
- Added real-time signal strength feedback with adjustable LED brightness and audio volume.
- Added direct access to Fox Hunt from Wi-Fi and BLE detection screens.
- Added optional targeted deauthentication controls for authorised Wi-Fi client testing.
- Added persistent settings for audio and LED preferences.

### WIFI DETECT
- Added **AP ACTIONS** menu with `VIEW CLIENTS` and `CAPTURE HS`.
- Added targeted handshake capture locked to the selected AP's **BSSID and channel**.
- Added a dedicated **HANDSHAKE** screen displaying EAPOL activity, clients, PMKID, deauthentication frames and capture status.
- Added real-time EAPOL frame counting during PCAP capture.
- Added selective client tagging and targeted deauthentication.
- Added **OUI/vendor identification**, MAC address display toggle and device aliases.
- Improved AP monitoring, client discovery and sniffer cleanup.

### BLE DETECT
- Improved BLE device identification with aliases and OUI information.
- Added MAC/OUI display switching.
- Added direct navigation from BLE device details to Fox Hunt.

### WI-FI PROFILES
- Added support for saving, selecting, connecting to and deleting multiple Wi-Fi profiles.
- Added persistent credential storage using the existing secrets store.

### INTERFACE & SYSTEM IMPROVEMENTS
- Added **custom menu rearrangement** with persistent ordering in NVS.
- Improved the on-screen keyboard with cursor positioning, text editing and navigation.
- Added adjustable buzzer volume control.
- Standardised menu layouts, navigation and contextual controls.
- Fixed issues with blocked scanning, LED states and menu behaviour.
- Optimised memory usage and fixed memory leaks.

### Community Contributions

Special thanks to **l3allzh4ck** for the **POOM Community Pack** pull request, bringing new features and improvements, and to **thenrglabs** for testing, reporting issues and sharing valuable feedback.

A big thanks to **jaychugstein** for creating **Pocket Rocket**, a 100-level rocket lander game developed especially for POOM! The game is being added to our online catalog for everyone to enjoy.

**POOM keeps growing thanks to this amazing community. Thank you all for your creativity, support and contributions!**


## POOM 1.0.13

### IR UNIVERSAL

- Added **POOM REMOTE** to create custom remote controls with configurable button assignments.
- Added support for assigning IR signals to `UP`, `DOWN`, `LEFT`, `RIGHT`, `A` and `B`.
- Added custom names for IR signals and remote control profiles.
- Added support for importing and exporting **Flipper-compatible `.ir` files**.
- Added persistent storage for remote control configurations.
- Improved IR learning with support for decoded and RAW signals.
- Improved button handling: short press `B` sends the assigned signal, while long press exits remote mode.
- Expanded the **TV OFF** database with additional Samsung, NEC, RC5, RC6, Sony and LG signals.
- Improved TV OFF progress display, repeat controls and OLED layout.

### POOMGOTCHI

- Added **POOMGOTCHI**, an autonomous Wi-Fi scanning and handshake capture mode.
- Added intelligent AP selection based on security, signal strength, connected clients and previous capture results.
- Added support for capturing **EAPOL handshakes and PMKID** from selected targets.
- Added real-time monitoring of connected clients and detected deauthentication frames.
- Added interaction policies: `OFF`, `MANUAL` and `ASSIST`.
- Added session statistics for scanned APs, targets, clients, handshakes, PMKIDs and deauthentication activity.
- Added automatic PCAP recording and `.22000` export support in `/sdcard/pcaps/handshakes/`.
- Improved memory management with PSRAM support and reduced RAM usage.
- Added a dedicated interface with scanning animations, capture status and session summaries.
- Added **UART/CLI PCAP streaming** when the microSD card is unavailable. POOMGOTCHI sends binary PCAP data over the serial console for host-side capture instead of saving a file. `.22000` export is not available in this mode.
- POOMGOTCHI is still undergoing UX improvements. Community feedback on its functionality is welcome to help guide future updates.

### WI-FI CHANNEL SUPPORT

- Improved **2.4 GHz and 5 GHz** channel handling for ESP32-C5.
- Added support for standard 5 GHz primary channels, including `36–64`, `100–144` and `149–177`.
- Fixed channel selection issues in **PCAP SNIFFER** and **POOMGOTCHI**.
- Updated the shared Wi-Fi controller to configure the correct frequency band before switching channels.
- Improved channel compatibility across Wi-Fi scanning and monitoring features.

### Community Contribution

Special thanks to **thenrglabs** for reporting issues, sharing valuable feedback and proposing the **POOMGOTCHI** concept.

Thanks also to **Da-Mikey** for contributing a pull request that improved build configuration and compilation compatibility.

Your ideas, contributions and feedback continue to shape POOM and help the project grow.

## POOM 1.0.12

### IR UNIVERSAL

- Improved IR signal reception and learning.
- Added support for capturing, saving and replaying RAW IR signals.
- Added diagnostic logs for IR signal analysis.
- Expanded the **TV OFF** database from 13 to 45 codes, including LG, Samsung, NEC and Sony.

### DEAUTH DETECTION

- Added **2.4 GHz and 5 GHz** channel support for ESP32-C5.
- Improved automatic channel hopping and manual channel selection.
- Updated the `deauth-det-ch` command.

### CAPTIVE PORTAL, DEAUTH AND KARMA

- Improved selection and recovery of saved HTML portals.
- Added connected client monitoring in **DEAUTH** and **KARMA**.
- Added device details including IP address, MAC address, RSSI and device type when available.
- Improved navigation and real-time client information updates.

### Community Contribution

Special thanks to **THNRGLABS** and **GohanAMP** for reporting issues, testing features and providing valuable feedback that helped improve POOM's IR, Deauth Detection and Captive Portal functionality.

## POOM 1.0.11

This release expands **THE BEAST** and **NFC** tools with a redesigned Captive Portal workflow, TV OFF IR control and deauthentication tools, expanded PCAP capture modes and deeper EMV card analysis.

### CAPTIVE PORTAL

- Redesigned the **Captive Portal** workflow under **THE BEAST → CAPTIVE PORTAL**.

- Added separate **Start**, **Settings** and **Scan SSID** options instead of immediately starting the portal from the initial selection.

- Added configurable **AP Name** under **Settings**, allowing the portal access point name to be entered manually or copied from a WiFi scan.

- Added selectable portal HTML files under **Settings → Portal**.

- Added SD card browsing filtered to `.html` files.

- Portal files are loaded from `/sdcard/portals`, which is automatically created when missing.

- Added **Scan SSID** to scan nearby WiFi networks and copy the selected SSID as the Captive Portal AP name.

- Selecting an SSID no longer automatically starts the portal.

### CAPTIVE PORTAL CLIENTS

- Added a real-time **Clients** view while the Captive Portal is running.

- Added online status indication for connected clients.

- Added client information including detected name/type, IP address, MAC address and RSSI.

- Added per-client detail view for inspecting connected devices.

- Improved IP-to-MAC correlation for connected clients.

### TV OFF

- Added the new **TV OFF** application under **THE BEAST → TV OFF**.

- Added transmission of common infrared **Power / Off** commands for nearby televisions.

- Added support for Samsung, NEC, NEC Extended, RC5, RC6 and SIRC infrared protocols.

- Added a visual progress bar showing transmitted commands and the current protocol or brand.

- The **B button** stops the transmission sequence.

- The **A button** repeats the TV OFF sequence after completion.

### DEAUTH DETECTION

- Improved **THE BEAST → DEAUTH DET** with visual and audible alerts.

- Added LED notification when deauthentication activity is detected.

- Added buzzer notification when deauthentication activity is detected.

- Added settings to independently enable or disable detection alerts.

### PCAP SNIFFER

- Expanded **THE BEAST → SNIFFER** with additional packet capture modes.

### WIFI PCAP

- Added additional WiFi packet capture filters and modes.

- Added dedicated **HANDSHAKE** capture mode.

- Handshake mode captures Beacon / Probe Response, EAPOL traffic, WiFi handshakes and PMKID information.

- Captured handshake data is stored under `/sdcard/pcaps/handshakes`.

- Added automatic export to **Hashcat `.22000` format**.

- The `.22000` export supports both **PMKID (`WPA*01`)** and **EAPOL (`WPA*02`)** entries.

- Multiple detected PMKIDs and handshake sessions can be stored in the same `.22000` export.

### NFC / EMV

- Expanded EMV analysis under **THE ZEN → NFC**.

- Added additional EMV information including card scheme, expected kernel, AIP, CVM, AFL records and recognized EMV tags.

- Added parsing and display of **PDOL**, **CDOL** and **DDOL** information.

- Added additional optional EMV application data when available.

### EMV CARD SCHEMES

- Added support for identifying additional EMV card families and AIDs.

- Added **American Express**, **JCB**, **Discover / Diners Club**, **UnionPay**, **Interac**, **Cartes Bancaires**, **eftpos** and **RuPay**.

### EMV CVM DETAILS

- Added detailed **Cardholder Verification Method** information.

- Added detection of offline PIN, online PIN, signature and No CVM rules.

- Added CVM condition information including transaction amount and cashback-related conditions when available.

### NFC EXPORT

- Improved NFC scan and save output.

- Saved NFC files now include a more complete EMV summary.

- Added parsed TLV tree information.

- Added CVM rules and recognized tag names.

- Added certificate and optional EMV data when available.

### Community Contribution

Special thanks to **THNRGLABS** for suggesting the **audible alert for Deauth Detection**, helping improve real-time deauthentication notifications.

Special thanks to **GohanAMP** for suggesting the **Captive Portal client monitor**, including the ability to view connected clients and inspect their details directly from the portal interface.


## POOM 1.0.10

This release introduces the new **Motion MIDI** application, allowing POOM to use IMU motion as a BLE MIDI controller for drums and melodic gestures.

### MOTION MIDI

- Added the new **Motion MIDI** application using the onboard IMU and BLE MIDI.

- Added **DRUM mode** with motion-triggered percussion using MIDI channel 10.

- Added support for Kick, Snare, Closed Hi-Hat, Open Hi-Hat, Tom and Crash sounds.

- Added downward strike detection with hit-strength-based MIDI velocity.

- Improved gesture filtering to reduce false triggers and prevent the upward return motion from generating duplicate hits.

### MELODY MODE

- Added **MELODY mode** using device tilt to select musical notes over MIDI channel 1.

- For the best experience in **GarageBand**, use a **Piano** instrument when playing in MELODY mode.

- Added **FIXED mode**, which keeps the selected note while the A button is held.

- Added **MOVING mode**, allowing the selected note to follow device tilt while playing.

- Added Major Pentatonic, Minor Pentatonic, Major and Minor scales.

- Added configurable tonic, octave and velocity intensity.

- Added tilt smoothing and hysteresis to prevent unwanted note changes near note boundaries.

### CALIBRATION / IMU

- Added motion calibration for gyro bias, gravity direction and player reference posture.

- Added startup calibration and manual recalibration from the Motion MIDI menu.

- Improved IMU processing for short drum strikes and orientation tracking.

- Added stale sensor detection with automatic recovery when valid IMU data returns.

- Temporary sensor read interruptions no longer reset the calibrated playing position.

### BLE MIDI

- Improved BLE MIDI note handling for pause, disconnect and application exit.

- Active notes are now automatically released when leaving Motion MIDI or when the BLE connection is lost.

- BLE reconnection does not automatically resume previously held notes.

- Improved MIDI worker handling so UI commands, calibration and note generation are processed safely without concurrent state changes.

### DISPLAY / CONTROLS

- Added Motion MIDI controls using the existing POOM menu layout.

- Added selectable parameters using UP / DOWN and LEFT / RIGHT.

- The A button controls actions such as arm, play and calibration.

- The B button always exits Motion MIDI and safely releases active MIDI notes.

- Added status information for BLE connection, armed state, pause state, current note and strike velocity.


## POOM 1.0.9

This release expands POOM's NFC capabilities with improved NTAG and MIFARE Classic support, adds a dedicated Amiibo workflow, and introduces the new GAME STORE for managing and installing games directly from POOM.

### NFC / NTAG

- Improved full reading support for **NTAG213, NTAG215 and NTAG216**, including tag detection, correct page count, version information and signature reading.

- Improved NTAG identification to correctly distinguish between supported tag variants.

### AMIIBO

- Added a dedicated **Amiibo** menu inside NFC with options to copy, save, select and use Amiibos.

- Amiibos can now be stored on the SD card as `.nfc` files under `/nfc/MyAmiibo`.

- Implemented and improved **Amiibo emulation**, including NTAG215 authentication compatibility.

- Improved handling of Amiibo data during loading and emulation.

### MIFARE CLASSIC

- Fixed **MIFARE Classic** reading, with important improvements for **4K cards**.

- Improved key searching and authentication handling.

- Improved cancellation during long MIFARE Classic operations to avoid unnecessary waits or blocked operations.

### GAME STORE

- Added **GAME STORE** to the `GAMER` menu.

- POOM can now browse the available game catalog directly from the device.

- Added support for downloading game covers and game files.

- Added an offline game library using previously downloaded catalog information and assets.

- Games can now be installed directly from the SD card.

### SETTINGS / SD

- Added **APP CLEAN** under `Settings > SD`.

- `APP CLEAN` removes games, covers and cached data stored under `/sdcard/apps`.

- After cleanup, POOM automatically recreates the empty `/sdcard/apps` directory.

### Community Contribution
Special thanks to THNRGLABS for reporting issues and helping improve POOM.



## POOM 1.0.8

Documented period: September 8–11, 2026.

Version: `1.0.8`.

### NFC / EMV

- Implemented full EMV reading: PPSE discovery, application/AID selection, PDOL, GPO, AFL, and `READ RECORD`, including cards that return data directly in the GPO response.
- Added separate Visa and Mastercard support, decoding the available EMV data without mixing scheme-specific tags. Cards that restrict access still produce a useful partial result.
- Fixed ISO-DEP communication by using the FWT from the ATS and handling WTX requests, preventing false timeouts during long exchanges.
- The display now supports selecting among multiple applications, scrolling through all retrieved data, and viewing a masked PAN.
- Version 2 `.nfc` files preserve NFC identification, the full PAN, decoded EMV fields, and the raw capture of every APDU command and response.
- Optimized RAM usage with dynamic allocation for EMV details and captures, releasing that memory when finished.
- Fixed Mastercard file saving on FATFS by using names that fit its limit: `EMV_<UID>_MC.nfc`, `EMV_<UID>_VI.nfc`, or `EMV_<UID>_UN.nfc`.
- Added the `nfc-emv-discover`, `nfc-emv-select <AID>`, and `nfc-emv-read` CLI commands for diagnostics.

### MIDI

- Removed redundant I2C locks from the MIDI and MIDI Harmony screens, leaving OLED updates under the display driver's control.

### Community Contribution
Special thanks to THNRGLABS for reporting issues and helping improve POOM.

## POOM 1.0.7

This release expands POOM's passive Wi-Fi and BLE detection tools and improves real-time device tracking and channel analysis.

### Added

### BLE DETECT

* **BLE DEVICES** — nearby BLE device inventory.
* **TRACKERS** — detects candidates compatible with AirTag, SmartTag, Tile and Find My devices.
* **WEARABLES** — detects candidates such as Ray-Ban Meta, Snap Spectacles and BLE-enabled body cameras.

### WIFI DETECT

* **WIFI DEVICES** — nearby APs with SSID, RSSI, channel, security and BSSID.
* **AP CLIENTS** — passively observes active clients communicating with a selected AP.
* **FLOCK / ALPR** — local detection using known Wi-Fi signatures, OUIs and Probe Request patterns.
* **IP CAMERAS** — identifies possible camera devices using OUI, SSID and passive Wi-Fi traffic.

### WIFI AIR

Available from `THE BEAST > SCAN CHANNELS > WIFI`. Shows real-time channel activity including **frames, retries, deauths**, and a **Frame Mix** view with **Data, Management, Control, RTS and CTS** traffic.

## Community Contribution

### PicoPass — Eric

* Added a **PicoPass dictionary attack**.
* PicoPass files can now be saved with a custom name using POOM's on-screen keyboard.
* Press `UP` from the Info screen to enter a name.
* Empty names fall back to the card CSN.
* `B` cancels and returns to the Info screen.
* File names are sanitized and limited to FATFS-safe lengths.

Hardware tested successfully.

Thanks Eric for the contribution!

Special thanks to **THNRGLABS** for the ideas and inspiration that helped shape some of these new features.

Thanks to everyone testing POOM, reporting issues, contributing code and sharing ideas.
