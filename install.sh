#!/usr/bin/env bash
set -euo pipefail

REPO="ekceorajnish/nodemcu-repeater"
PORT="${PORT:-}"
BAUD="${BAUD:-460800}"
TMP_DIR="$(mktemp -d)"
trap 'rm -rf "$TMP_DIR"' EXIT

log()  { printf "\n==> %s\n" "$1"; }
ok()   { printf "    [OK] %s\n" "$1"; }
warn() { printf "    [!] %s\n" "$1"; }

echo "====================================================="
echo "  NodeMCU WiFi Repeater - One-Command Installer"
echo "  https://github.com/$REPO"
echo "====================================================="

# 1. Detect Serial Port
if [ -z "$PORT" ]; then
  log "Detecting NodeMCU USB serial port..."
  candidates=()
  for pat in /dev/ttyUSB* /dev/ttyACM* /dev/cu.SLAB_USBtoUART* /dev/cu.wchusbserial* /dev/cu.usbserial*; do
    for dev in $pat; do
      [ -e "$dev" ] && candidates+=("$dev")
    done
  done

  if [ "${#candidates[@]}" -eq 0 ]; then
    echo "ERROR: No NodeMCU USB port found."
    echo "Hindi Help:"
    echo "  1. Check karein ki USB Data Cable lagi hai (charging-only cable nahi)."
    echo "  2. Linux par permission ke liye run karein: sudo usermod -aG dialout \$USER"
    echo "  3. Ya manually port dein: PORT=/dev/ttyUSB0 curl -fsSL ... | bash"
    exit 1
  elif [ "${#candidates[@]}" -eq 1 ]; then
    PORT="${candidates[0]}"
    ok "Found $PORT"
  else
    echo "Multiple serial ports found:"
    for i in "${!candidates[@]}"; do
      echo "  [$((i + 1))] ${candidates[$i]}"
    done
    read -r -p "Enter number (1-${#candidates[@]}): " choice </dev/tty
    PORT="${candidates[$((choice - 1))]}"
    ok "Selected $PORT"
  fi
fi

# 2. Download Firmware + SHA256 Check
log "Fetching latest NodeMCU Repeater release firmware..."
FW_PATH="$TMP_DIR/firmware.bin"
FW_NAME="nodemcu-repeater-v1.0.0.bin"
FW_URL="https://github.com/$REPO/releases/download/v1.0.0/$FW_NAME"
SUM_URL="https://github.com/$REPO/releases/download/v1.0.0/SHA256SUMS.txt"

if command -v python3 >/dev/null 2>&1; then
  META=$(curl -fsSL "https://api.github.com/repos/$REPO/releases/latest" 2>/dev/null || true)
  if [ -n "$META" ]; then
    PARSED=$(printf "%s" "$META" | python3 -c '
import json, sys
d = json.load(sys.stdin)
bins = [a for a in d.get("assets", []) if a["name"].endswith(".bin")]
sums = [a for a in d.get("assets", []) if a["name"] == "SHA256SUMS.txt"]
if bins:
    print(bins[0]["name"])
    print(bins[0]["browser_download_url"])
    print(sums[0]["browser_download_url"] if sums else "")
' 2>/dev/null || true)
    if [ -n "$PARSED" ]; then
      FW_NAME=$(printf "%s\n" "$PARSED" | sed -n '1p')
      FW_URL=$(printf "%s\n" "$PARSED" | sed -n '2p')
      SUM_URL=$(printf "%s\n" "$PARSED" | sed -n '3p')
    fi
  fi
fi

curl -fsSL "$FW_URL" -o "$FW_PATH"
ok "Downloaded $FW_NAME"

if [ -n "$SUM_URL" ]; then
  SUM_FILE="$TMP_DIR/SHA256SUMS.txt"
  if curl -fsSL "$SUM_URL" -o "$SUM_FILE" 2>/dev/null; then
    EXPECTED=$(grep -F "$FW_NAME" "$SUM_FILE" | awk '{print $1}' | head -n 1 || true)
    if [ -n "$EXPECTED" ]; then
      if command -v sha256sum >/dev/null 2>&1; then
        ACTUAL=$(sha256sum "$FW_PATH" | awk '{print $1}')
      elif command -v shasum >/dev/null 2>&1; then
        ACTUAL=$(shasum -a 256 "$FW_PATH" | awk '{print $1}')
      else
        ACTUAL=""
      fi
      if [ -n "$ACTUAL" ] && [ "$ACTUAL" != "$EXPECTED" ]; then
        echo "ERROR: SHA256 mismatch! Expected $EXPECTED, got $ACTUAL"
        exit 1
      fi
      [ -n "$ACTUAL" ] && ok "SHA256 verified (${ACTUAL:0:12}...)"
    fi
  fi
fi

# 3. Prepare esptool
log "Preparing esptool flasher..."
ESPTOOL=""
if command -v esptool >/dev/null 2>&1; then
  ESPTOOL="$(command -v esptool)"
elif command -v esptool.py >/dev/null 2>&1; then
  ESPTOOL="$(command -v esptool.py)"
else
  OS=$(uname -s)
  ARCH=$(uname -m)
  ASSET_TAG=""
  case "$OS-$ARCH" in
    Linux-x86_64)  ASSET_TAG="linux-amd64" ;;
    Linux-aarch64) ASSET_TAG="linux-aarch64" ;;
    Linux-armv7l)  ASSET_TAG="linux-armv7" ;;
    Darwin-x86_64) ASSET_TAG="macos-amd64" ;;
    Darwin-arm64)  ASSET_TAG="macos-arm64" ;;
  esac
  if [ -n "$ASSET_TAG" ]; then
    ESP_TAR="$TMP_DIR/esptool.tar.gz"
    ESP_URL="https://github.com/espressif/esptool/releases/download/v5.7.0/esptool-v5.7.0-${ASSET_TAG}.tar.gz"
    curl -fsSL "$ESP_URL" -o "$ESP_TAR"
    tar -xzf "$ESP_TAR" -C "$TMP_DIR"
    ESPTOOL=$(find "$TMP_DIR" -name "esptool" -type f | head -n 1)
    chmod +x "$ESPTOOL"
  elif command -v python3 >/dev/null 2>&1; then
    python3 -m pip install --user esptool >/dev/null
    ESPTOOL="python3 -m esptool"
  else
    echo "ERROR: Unsupported architecture ($OS-$ARCH) and no esptool installed."
    exit 1
  fi
fi
ok "Using $ESPTOOL"

HELP_TXT=$($ESPTOOL --help 2>&1 || true)
WRITE_CMD="write_flash"
FLASH_ID_CMD="flash_id"
if printf "%s" "$HELP_TXT" | grep -q "write-flash"; then
  WRITE_CMD="write-flash"
fi
if printf "%s" "$HELP_TXT" | grep -q "flash-id"; then
  FLASH_ID_CMD="flash-id"
fi

# 4. Probe & Flash
log "Checking ESP8266 board on $PORT..."
$ESPTOOL --chip auto --port "$PORT" "$FLASH_ID_CMD" | grep -q "ESP8266" || {
  echo "ERROR: Board on $PORT is not an ESP8266 or could not connect."
  exit 1
}
ok "ESP8266 detected"

log "Flashing firmware to $PORT..."
if ! $ESPTOOL --chip esp8266 --port "$PORT" --baud "$BAUD" "$WRITE_CMD" -z --flash-mode dio --flash-freq 40m --flash-size detect 0x00000 "$FW_PATH"; then
  warn "Retrying at safe 115200 baud..."
  $ESPTOOL --chip esp8266 --port "$PORT" --baud 115200 "$WRITE_CMD" -z --flash-mode dio --flash-freq 40m --flash-size detect 0x00000 "$FW_PATH"
fi

echo ""
echo "====================================================="
echo "  SUCCESS! NodeMCU WiFi Repeater Installed!"
echo "  1. Wi-Fi Connect: NodeMCU-Repeater / 12345678"
echo "  2. Open: http://192.168.4.1 or http://repeater.local"
echo "  3. WiFi tab -> Select 2.4 GHz network -> Connect!"
echo "====================================================="
