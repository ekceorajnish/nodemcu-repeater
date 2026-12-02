# Contributing to NodeMCU WiFi Repeater

Welcome, contributors! Whether you are fixing a typo, translating docs, improving the Web UI, or optimizing ESP8266 lwIP/NAPT performance, your pull requests are warmly welcome.

## Ways to Contribute

- **UI / UX Improvements:** Edit `ui/web_ui.html`, keep gzipped size compact (`<= 14 KB`), and regenerate `web_ui.h` with `python ui/build_ui.py`.
- **Firmware & Performance:** Improve `nodemcu-repeater.ino` while keeping `Setup()` non-blocking, heap fragmentation low, and `arduino-cli` warnings at zero.
- **DIY Guides & Translations:** Help non-technical users with board notes (NodeMCU v2, v3, Wemos D1 Mini) or additional language guides.
- **Bug Reports & Feature Requests:** Use the issue templates in `.github/ISSUE_TEMPLATE/`.

## Local Development Workflow

1. **Fork & Clone**
   ```bash
   git clone https://github.com/ekceorajnish/nodemcu-repeater.git
   cd nodemcu-repeater
   ```

2. **Edit the Web UI (if changing HTML/CSS/JS)**
   ```bash
   python ui/build_ui.py
   ```
   Verify `web_ui.h` builds cleanly and check JS syntax (`node` or browser devtools).

3. **Compile & Flash (`arduino-cli`)**
   ```bash
   arduino-cli compile -u -p COM7 \
     --fqbn "esp8266:esp8266:nodemcuv2:xtal=160,ip=hb2f,eesz=4M2M,baud=512000" \
     --warnings all --output-dir ./build .
   ```

4. **Test Checklist Before Opening a PR**
   - Compiles cleanly with `--warnings all` (`ip=hb2f`, `xtal=160`)
   - Verified serial boot log (`115200` baud) with healthy `FreeHeap` and `Frag`
   - SoftAP starts immediately without blocking if no upstream Wi-Fi is saved/in range
   - Tested UI on mobile viewport (`<= 430px`) and desktop (`>= 780px`)
   - If you changed `ui/web_ui.html`, committed the regenerated `web_ui.h`

## Pull Request Guidelines

- Keep PRs focused and well-described.
- Reference any related issue (`Closes #123`).
- Follow the [MIT License](LICENSE) for all contributions.
