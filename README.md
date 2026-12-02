# NodeMCU WiFi Repeater v2.0.0

High-speed **2.4 GHz Wi-Fi Range Extender (NAPT)** with an embedded **gzip-compressed Web Dashboard** for **NodeMCU / ESP8266EX** boards.

Built for low latency, fast UI responsiveness, and reliable SoftAP + Station bridging using **160 MHz CPU**, **lwIP v2 Higher Bandwidth (`TCP_MSS=1460`)**, and a non-blocking event-driven architecture.

---

## Features

### Speed & Networking
- **160 MHz CPU + `lwIP v2 Higher Bandwidth` (`TCP_MSS=1460`)** for higher NAPT throughput and snappier HTTP responses
- **896-entry NAPT table** (`24` portmap entries, with automatic `768`/`512` heap-safe fallback)
- **Instant non-blocking boot (~1.1s):** SoftAP and Web UI come online immediately while Station Wi-Fi connects asynchronously
- **Smart backoff & UI priority:** Prevents SoftAP beacon starvation when a saved upstream SSID is out of range, and defers background reconnect scans while the Web UI is active
- **Zero-reboot Wi-Fi connect & subnet collision guard:** Enables NAPT live when STA gets an IP, smoothly syncs AP channel after responding to the UI, and automatically moves SoftAP to `192.168.44.1` if the upstream network uses `192.168.4.x`
- **Configurable DHCP DNS:** Instant switching between **Cloudflare (`1.1.1.1`)**, **Google (`8.8.8.8`)**, **Quad9 (`9.9.9.9`)**, **Auto (Upstream Router)**, or **Custom IP**
- **Radio tuning:** Selectable `802.11n / 802.11g / 802.11b` PHY mode, TX power (`8–20.5 dBm`), hidden SSID toggle, max clients (`1–8`), and `WIFI_NONE_SLEEP`

### Web UI & Diagnostics
- **Ultra-lightweight gzipped UI (`~10 KB` in PROGMEM)** with `Content-Encoding: gzip`, `ETag` (`304 Not Modified`), HTTP/1.1 `keep-alive`, and `TCP_NODELAY`
- **Live Topology & Throughput Sparkline:** Real-time WAN download/upload rate (`B/s`, `KB/s`, `Mbps`), session totals, and packet/s via `phy_capture`
- **Non-blocking Raw ICMP Ping:** Measures live RTT (ms) to the upstream router gateway and `1.1.1.1` without stalling packet forwarding
- **Connected Devices Monitor:** Shows client IP, MAC, and active connection duration
- **Captive Portal Auto-Management:** Automatically serves setup portal redirects when offline and disables captive hijack once NAPT internet is active
- **Security & Maintenance:** Optional Web UI Admin PIN (`X-Pin`), CRC32-verified EEPROM config (with automatic v1 `0xAE` migration), and wireless `.bin` OTA firmware updates

---

## Hardware Compatibility

- **Supported:** NodeMCU v2 / v3 / ESP-12E / ESP8266EX (4 MB flash recommended)
- **Radio Limits (ESP8266 hardware):** Supports **2.4 GHz (Channels 1–13)** and **Open / WEP / WPA / WPA2-Personal** upstream networks. Does **not** support 5 GHz or WPA3-only networks.

---

## Build & Flash

### Option 1: `arduino-cli` (Recommended)

Ensure the `esp8266:esp8266` board core (`v3.1.2` or compatible with `lwIP v2 Higher Bandwidth` + `NAPT`) is installed, then compile and flash (replace `COM7` with your serial port):

```bash
arduino-cli compile -u -p COM7 \
  --fqbn "esp8266:esp8266:nodemcuv2:xtal=160,ip=hb2f,eesz=4M2M,baud=512000" \
  --output-dir ./build .
```

### Option 2: Arduino IDE

1. Install **ESP8266 Boards** in Boards Manager.
2. Open `nodemcu-repeater.ino` and select:
   - **Board:** `NodeMCU 1.0 (ESP-12E Module)`
   - **CPU Frequency:** `160 MHz`
   - **lwIP Variant:** `v2 Higher Bandwidth`
   - **Flash Size:** `4MB (FS:2MB OTA:~1019KB)`
   - **Upload Speed:** `512000` (or `115200`)
3. Click **Upload**.

---

## First-Time Setup

1. Connect your phone or laptop to the Wi-Fi hotspot:
   - **SSID:** `NodeMCU-Repeater`
   - **Password:** `12345678`
2. Open **`http://192.168.4.1`** or **`http://repeater.local`** (or tap the captive portal prompt).
3. Go to the **WiFi** tab, scan for your **2.4 GHz** router/hotspot, enter its password, and tap **Connect & Bridge**.
4. Change your repeater hotspot name, password, DNS resolver, and radio settings anytime under **Settings**.

---

## Modifying the Web UI

Edit [`ui/web_ui.html`](ui/web_ui.html), then regenerate [`web_ui.h`](web_ui.h):

```bash
python ui/build_ui.py
```

---

## Project Structure

```text
nodemcu-repeater/
├── nodemcu-repeater.ino   # ESP8266EX NAPT repeater, ICMP ping, OTA, HTTP & REST API
├── web_ui.h               # Generated gzipped PROGMEM UI byte array + ETag
├── ui/
│   ├── web_ui.html        # Readable HTML/CSS/JS source for the dashboard
│   └── build_ui.py        # Minifies and gzips web_ui.html into web_ui.h
├── LICENSE                # MIT License
└── README.md
```

---

## License

Licensed under the [MIT License](LICENSE).
