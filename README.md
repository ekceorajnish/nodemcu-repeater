# NodeMCU WiFi Repeater (v1.0.0)

[![Release](https://img.shields.io/github/v/release/ekceorajnish/nodemcu-repeater?color=38bdf8&style=flat-square)](https://github.com/ekceorajnish/nodemcu-repeater/releases)
[![License: MIT](https://img.shields.io/badge/License-MIT-10b981.svg?style=flat-square)](LICENSE)
[![Platform](https://img.shields.io/badge/ESP8266-NodeMCU%20160MHz-2563eb?style=flat-square)](#hardware-compatibility)
[![PRs Welcome](https://img.shields.io/badge/PRs-welcome-f59e0b.svg?style=flat-square)](CONTRIBUTING.md)

> **[🇮🇳 हिंदी में आसान गाइड पढ़ें (Hindi Tutorial for Non-Techy Users)](README.hi.md)**

Turn an inexpensive **NodeMCU ESP8266** board into a **fast 2.4 GHz Wi-Fi Range Extender (NAPT Router)** with a modern **10 KB gzipped Web Dashboard** — no soldering, no coding, and **one-command USB installation**.

---

## Web UI Preview

| Desktop Dashboard | Mobile Dashboard |
| :---: | :---: |
| ![Desktop Dashboard](assets/ui-desktop.png) | ![Mobile Dashboard](assets/ui-dashboard.png) |

| 2.4 GHz Wi-Fi Scanner | Hotspot, DNS, Radio & OTA Settings |
| :---: | :---: |
| ![Wi-Fi Scanner](assets/ui-wifi.png) | ![Settings & OTA](assets/ui-settings.png) |

---

## One-Command Install (Easiest DIY Method)

Plug your **NodeMCU ESP8266** into your computer using a **USB data cable**, then run **one command**:

### Windows (PowerShell)
Press `Win + X` → open **Terminal** or **PowerShell**, paste this command, and press **Enter**:

```powershell
irm https://raw.githubusercontent.com/ekceorajnish/nodemcu-repeater/main/install.ps1 | iex
```

### Linux / macOS (Terminal)

```bash
curl -fsSL https://raw.githubusercontent.com/ekceorajnish/nodemcu-repeater/main/install.sh | bash
```

**What the one-command installer does automatically:**
1. Detects your NodeMCU USB serial port (`CP210x` / `CH340` / `FTDI`).
2. Downloads the latest `v1.0.0` release firmware and verifies its **SHA-256 checksum**.
3. Fetches official standalone `esptool` (no Python or Arduino IDE required).
4. Verifies the chip is an `ESP8266` and flashes the firmware cleanly.

---

## 3-Step DIY Setup (After Flashing)

1. **Power It Anywhere:** Keep it plugged into your PC USB port, or plug it into any **5V USB phone charger / power bank** halfway between your Wi-Fi router and dead zone.
2. **Join the Repeater Hotspot:** On your phone or laptop, connect to Wi-Fi:
   - **SSID:** `NodeMCU-Repeater`
   - **Password:** `12345678`
3. **Bridge Your Home Wi-Fi:**
   - Open **`http://192.168.4.1`** or **`http://repeater.local`** (or tap the captive portal pop-up).
   - Open the **WiFi** tab, pick your **2.4 GHz** router/hotspot, enter its password, and tap **Connect & Bridge**.
   - Done! Change your hotspot name, password, DNS (`1.1.1.1` / `8.8.8.8`), or Admin PIN anytime in **Settings**.

---

## Key Features & Speed Engineering

- **160 MHz CPU + `lwIP v2 Higher Bandwidth` (`TCP_MSS=1460`):** More than doubles packet framing and web UI responsiveness compared to stock 80 MHz / MSS 536 builds.
- **896-Entry NAPT Table (`24` Portmap Slots):** Smoothly handles concurrent browsing, video streaming, and background sockets across multiple connected devices.
- **Instant Non-Blocking Boot (~1.1s):** SoftAP and Web UI become reachable right away instead of hanging while searching for saved Wi-Fi.
- **Zero-Reboot Connect & Smart Backoff:** Connects and activates NAPT live without dropping your browser session, avoids `192.168.4.x` subnet collisions automatically, and prevents SoftAP beacon starvation when an upstream SSID is out of range.
- **Pre-Gzipped PROGMEM UI (`10 KB`) + `ETag` + `TCP_NODELAY`:** Zero external CDNs, zero font downloads, HTTP/1.1 `keep-alive`, and sub-millisecond `snprintf` status telemetry.
- **Live Telemetry & Non-Blocking ICMP Ping:** Real-time WAN download/upload sparkline via `phy_capture`, packet/sec counter, client connection timers, and raw lwIP ICMP RTT ping to Router Gateway and `1.1.1.1`.
- **Fast DNS Presets & Radio Tuning:** Default **Cloudflare (`1.1.1.1`)**, **Google (`8.8.8.8`)**, **Quad9 (`9.9.9.9`)**, **Auto (Router)**, or **Custom IP**; `802.11n/g/b` PHY mode; up to `20.5 dBm` TX power; hidden SSID; stealth LED; and wireless `.bin` **OTA updates**.

---

## Hardware Compatibility

| Item | Requirement |
| --- | --- |
| **Board** | NodeMCU v2 (CP2102), NodeMCU v3 (CH340), Wemos D1 Mini, or ESP-12E (`ESP8266EX`, 4 MB Flash) |
| **USB Cable** | **Data-capable** Micro-USB / USB-C cable (not charging-only) |
| **Upstream Wi-Fi** | **2.4 GHz (Channels 1–13)**, Open / WEP / WPA / WPA2-Personal |

> **Important Note:** ESP8266 hardware only has a **2.4 GHz** radio. It cannot see **5 GHz** (channels 36–165) or **WPA3-only** networks. Set dual-band routers or phone hotspots to **2.4 GHz + WPA2** (or WPA2/WPA3 mixed).

---

## Security

Security details and vulnerability reporting guidelines are in [SECURITY.md](SECURITY.md):
- Optional **Admin PIN (`X-Pin`)** with constant-time comparison (`equalsConstantTime`)
- **5-attempt brute-force rate limit** (30-second cooldown, `HTTP 429`)
- Minimal redacted `/api/status` response while locked
- Security headers (`X-Content-Type-Options: nosniff`, `X-Frame-Options: SAMEORIGIN`, `Referrer-Policy: no-referrer`)
- **SHA-256 verification** built into `install.ps1` and `install.sh`

---

## Build From Source (Developers)

```bash
git clone https://github.com/ekceorajnish/nodemcu-repeater.git
cd nodemcu-repeater

# Optional: rebuild web_ui.h after editing ui/web_ui.html
python ui/build_ui.py

# Compile & flash at 160 MHz + lwIP v2 Higher Bandwidth
arduino-cli compile -u -p COM7 \
  --fqbn "esp8266:esp8266:nodemcuv2:xtal=160,ip=hb2f,eesz=4M2M,baud=512000" \
  --warnings all --output-dir ./build .
```

<details>
<summary>Arduino IDE Board Settings & REST API Endpoints</summary>

### Arduino IDE Settings
- **Board:** `NodeMCU 1.0 (ESP-12E Module)`
- **CPU Frequency:** `160 MHz`
- **lwIP Variant:** `v2 Higher Bandwidth`
- **Flash Size:** `4MB (FS:2MB OTA:~1019KB)`

### REST API Endpoints
- `GET /` — Gzipped Web UI (`ETag` + `304`)
- `POST /api/auth` — PIN verification (`pin`)
- `GET /api/status` — Live WAN, throughput, heap, ping, and connected clients JSON
- `GET /api/ping?run=1` — Non-blocking ICMP echo to gateway & `1.1.1.1`
- `GET /api/scan?fresh=1` — Async 2.4 GHz Wi-Fi scanner (with 25s cache)
- `POST /api/connect` & `GET /api/connect-status` — Async STA connection & diagnostics
- `POST /api/reconnect` / `POST /api/disconnect` — Reconnect or clear saved Wi-Fi
- `POST /api/save-ap` — Live Hotspot, DNS, Radio, LED & PIN update
- `POST /api/ota` — Wireless `.bin` firmware upload
- `POST /api/reboot` / `POST /api/reset` — Reboot or factory-reset EEPROM

</details>

---

## Troubleshooting

- **No COM port detected:** Try a different USB cable (many cheap cables only carry power wires) and install [Silicon Labs CP210x](https://www.silabs.com/developers/usb-to-uart-bridge-vcp-drivers) or CH340 drivers.
- **My Wi-Fi is not in the scan list:** Confirm your router/hotspot is broadcasting on **2.4 GHz** (not 5 GHz only) and using **WPA2** (or WPA/WPA2 mixed).
- **Speed feels slow:** Place the NodeMCU halfway between your router and your device where upstream signal is above **50% (`-70 dBm`)**, keep **802.11n** mode enabled, and use **Cloudflare (`1.1.1.1`)** DNS.

---

## Contributing

Contributions are welcome! Check [CONTRIBUTING.md](CONTRIBUTING.md) to get started, report bugs, suggest features, or submit pull requests.

## License

Released under the [MIT License](LICENSE).
