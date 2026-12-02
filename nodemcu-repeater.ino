/*
  =====================================================================
   NodeMCU WiFi Repeater v2.0 — High-Speed NAPT + Modern Gzipped UI
  =====================================================================
   Target: NodeMCU v2 / ESP8266EX (160 MHz + lwIP v2 Higher Bandwidth)
   Features:
   - Instant non-blocking boot (AP + Web UI online in < 200 ms)
   - Event-driven STA connect & channel sync (no unnecessary reboots)
   - High-capacity lwIP NAPT (896 NAT slots, 24 portmap, MSS 1460)
   - Real-time WAN throughput & packet telemetry via lwIP phy_capture
   - Non-blocking raw ICMP ping (Router Gateway + 1.1.1.1 Internet)
   - Configurable DNS (Auto / Cloudflare / Google / Quad9 / Custom)
   - Radio tuning (802.11n/g/b PHY, TX power up to 20.5 dBm, hidden AP)
   - Pre-gzipped PROGMEM Web UI (~10 KB) + ETag 304 + TCP_NODELAY
   - Optional Admin PIN lock, CRC32 EEPROM config (+ v1 migration)
   - Wireless Web OTA firmware update (/api/ota)
  =====================================================================
*/

#if LWIP_FEATURES && !LWIP_IPV6

#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <ESP8266mDNS.h>
#include <DNSServer.h>
#include <EEPROM.h>
#include <Updater.h>
#include <stddef.h>

extern "C" {
  #include <user_interface.h>
  #include <lwip/napt.h>
  #include <lwip/dns.h>
  #include <lwip/init.h>
  #include <lwip/raw.h>
  #include <lwip/icmp.h>
  #include <lwip/inet_chksum.h>
  #include <lwip/prot/icmp.h>
  #include <lwip/prot/ip4.h>
  #include <lwip/ip_addr.h>
  #include <lwip/pbuf.h>
}

#include "web_ui.h"

#define FW_VERSION        "1.0.0"
#define AP_DEFAULT_SSID   "NodeMCU-Repeater"
#define AP_DEFAULT_PASS   "12345678"
#define NAPT_PORT         24
#define DNS_PORT          53
#define EEPROM_SIZE       512
#define EEPROM_MAGIC_V1   0xAE
#define EEPROM_MAGIC_V2   0xB2
#define LED_PIN           LED_BUILTIN
#define MAX_TRACK_CLIENTS 8

struct __attribute__((packed)) LegacyConfigV1 {
  char staSSID[33];
  char staPass[65];
  char apSSID[33];
  char apPass[65];
  uint8_t apChannel;
  uint8_t configured;
};

struct __attribute__((packed)) ConfigV2 {
  uint8_t  magic;
  uint8_t  version;
  char     staSSID[33];
  char     staPass[65];
  char     apSSID[33];
  char     apPass[65];
  uint8_t  apChannel;
  uint8_t  configured;
  uint8_t  apHidden;
  uint8_t  maxClients;
  uint8_t  phyMode;        // 1=11B, 2=11G, 3=11N
  uint8_t  txPowerQuarter; // 0..82 => 0.0..20.5 dBm
  uint8_t  dnsMode;        // 0=Auto, 1=1.1.1.1, 2=8.8.8.8, 3=9.9.9.9, 4=Custom
  uint32_t customDns;      // IPv4 uint32
  uint8_t  ledEnabled;     // 0 or 1
  char     uiPass[33];     // Empty = unlocked
  uint8_t  reserved[16];
  uint32_t crc32;
};

ConfigV2 cfg;
ESP8266WebServer server(80);
DNSServer dnsServer;

IPAddress apIp(192, 168, 4, 1);
uint8_t activeApChannel = 1;
bool naptAllocated = false;
bool naptStarted = false;
bool dnsCaptiveActive = false;
bool manualDisconnect = false;
unsigned long startTimeMs = 0;

// ── Wi-Fi Event State ───────────────────────────────────────
WiFiEventHandler evGotIp, evDisc, evApJoin, evApLeave;
volatile bool staGotIpFlag = false;
volatile bool staLostFlag = false;
volatile uint8_t lastDiscReason = 0;
String lastDiscMsg;
unsigned long staLostAtMs = 0;
unsigned long nextReconnAtMs = 0;
unsigned long bgConnStartMs = 0;
bool bgConnecting = false;
uint8_t bgRetryCount = 0;
unsigned long lastHttpMs = 0;
unsigned long apSyncAtMs = 0;
unsigned long apApplyAtMs = 0;
unsigned long rebootAtMs = 0;

enum ConnState { CONN_IDLE, CONN_TRYING, CONN_OK, CONN_FAIL };
ConnState connState = CONN_IDLE;
unsigned long connStartMs = 0;
String pendingSSID;
String pendingPass;
int32_t pendingChannel = 0;
bool triedChFallback = false;
bool connApChChanged = false;

// ── Client Connection Time Tracking ─────────────────────────
struct ClientTrack {
  bool active;
  uint8_t mac[6];
  unsigned long joinSec;
};
ClientTrack clientTracks[MAX_TRACK_CLIENTS];

// ── Live Packet/Byte Telemetry (phy_capture) ────────────────
volatile uint32_t isrStaRxBytes = 0;
volatile uint32_t isrStaTxBytes = 0;
volatile uint32_t isrStaPkts    = 0;
uint32_t prevStaRx = 0, prevStaTx = 0, prevStaPkts = 0;
uint32_t curRxBps = 0, curTxBps = 0, curPps = 0;
uint64_t totalRxBytes = 0, totalTxBytes = 0;
unsigned long lastStatMs = 0;

void netCaptureHook(int netif_idx, const char* data, size_t len, int out, int success) {
  (void)data;
  if (!success) return;
  if (netif_idx == STATION_IF) {
    isrStaPkts++;
    if (out) isrStaTxBytes += (uint32_t)len;
    else     isrStaRxBytes += (uint32_t)len;
  }
}

// ── Non-Blocking Raw ICMP Ping ──────────────────────────────
struct raw_pcb* pingPcb = nullptr;
enum PingStage { PING_IDLE, PING_GW, PING_NET };
PingStage pingStage = PING_IDLE;
uint16_t pingSeq = 1;
unsigned long pingSentMs = 0;
int32_t lastGwMs = -1;
int32_t lastNetMs = -1;
static const uint16_t PING_ID = 0xA826;

// ── Cached Scan Results ─────────────────────────────────────
String cachedScanJson;
unsigned long cachedScanAtMs = 0;

// ── OTA & Auth Rate-Limit State ─────────────────────────────
bool otaAuthOk = false;
String otaError;
uint8_t authFailCount = 0;
unsigned long authLockedUntilMs = 0;

// ── Forward Declarations ────────────────────────────────────
uint32_t calcCrc32(const uint8_t* data, size_t len);
void loadConfig();
void saveConfig();
void sanitizeConfig();
void applyRadioTuning();
void applyLed(bool on);
void startSoftAP(bool forceReconfigIp);
void applyApDns();
void ensureNaptInit();
void setNapt(bool en);
void setCaptiveDns(bool en);
IPAddress resolveActiveDns();
String discReasonStr(uint8_t r);
void processWifiEvents();
void startStaConnect(const String& ssid, const String& pass, int32_t ch);
void initPing();
void startPingRun();
void sendIcmpEcho(const IPAddress& ip, uint16_t seq);
void pollPingTimeout();
uint8_t pingRecvCb(void* arg, struct raw_pcb* pcb, struct pbuf* p, const ip_addr_t* addr);
bool checkAuth();
void handleRoot();
void handleCaptiveProbe();
void handleNotFound();
void handleAuthAPI();
void handleStatusAPI();
void handlePingAPI();
void handleScanAPI();
void handleConnectAPI();
void handleConnectStatusAPI();
void handleReconnectAPI();
void handleDisconnectAPI();
void handleSaveAPAPI();
void handleRebootAPI();
void handleResetAPI();
void handleOtaDone();
void handleOtaUpload();

// ── Safe C-String Helpers ───────────────────────────────────
static size_t appendStr(char* dst, size_t cap, size_t pos, const char* src) {
  if (pos >= cap - 1 || !src) return pos;
  while (*src && pos < cap - 1) dst[pos++] = *src++;
  dst[pos] = '\0';
  return pos;
}

static size_t appendJsonEsc(char* dst, size_t cap, size_t pos, const char* src) {
  if (pos >= cap - 1 || !src) return pos;
  while (*src && pos < cap - 2) {
    char c = *src++;
    if (c == '"' || c == '\\') {
      if (pos + 2 >= cap) break;
      dst[pos++] = '\\';
      dst[pos++] = c;
    } else if (c == '\n') {
      if (pos + 2 >= cap) break;
      dst[pos++] = '\\'; dst[pos++] = 'n';
    } else if (c == '\r') {
      if (pos + 2 >= cap) break;
      dst[pos++] = '\\'; dst[pos++] = 'r';
    } else if ((uint8_t)c >= 0x20) {
      dst[pos++] = c;
    }
  }
  dst[pos] = '\0';
  return pos;
}

static String jsonEscape(const String& s) {
  String out;
  out.reserve(s.length() + 6);
  for (unsigned int i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == '"' || c == '\\') { out += '\\'; out += c; }
    else if (c == '\n') out += "\\n";
    else if (c == '\r') out += "\\r";
    else if (c == '\t') out += "\\t";
    else if ((uint8_t)c >= 0x20) out += c;
  }
  return out;
}

static String encType(uint8_t t) {
  switch (t) {
    case ENC_TYPE_WEP:  return "WEP";
    case ENC_TYPE_TKIP: return "WPA";
    case ENC_TYPE_CCMP: return "WPA2";
    case ENC_TYPE_AUTO: return "WPA/WPA2";
    case ENC_TYPE_NONE: return "Open";
    default:            return "Secured";
  }
}

static void fmtU64(uint64_t v, char* out, size_t cap) {
  char tmp[24];
  size_t n = 0;
  do {
    tmp[n++] = (char)('0' + (v % 10ULL));
    v /= 10ULL;
  } while (v > 0 && n < sizeof(tmp));
  size_t pos = 0;
  while (n > 0 && pos < cap - 1) out[pos++] = tmp[--n];
  out[pos] = '\0';
}

static void fmtUptime(char* out, size_t cap) {
  unsigned long s = (millis() - startTimeMs) / 1000UL;
  unsigned long d = s / 86400UL; s %= 86400UL;
  unsigned long h = s / 3600UL;  s %= 3600UL;
  unsigned long m = s / 60UL;    s %= 60UL;
  if (d > 0) snprintf(out, cap, "%lud %luh %lum", d, h, m);
  else if (h > 0) snprintf(out, cap, "%luh %lum %lus", h, m, s);
  else if (m > 0) snprintf(out, cap, "%lum %lus", m, s);
  else snprintf(out, cap, "%lus", s);
}

// ════════════════════════════════════════════════════════════
void setup() {
  Serial.begin(115200);
  system_update_cpu_freq(160);
  delay(25);
  Serial.printf("\n\n=== NodeMCU WiFi Repeater v%s (160MHz / MSS=%d) ===\n", FW_VERSION, TCP_MSS);

  pinMode(LED_PIN, OUTPUT);
  applyLed(false);

  EEPROM.begin(EEPROM_SIZE);
  loadConfig();

  WiFi.persistent(false);
  WiFi.setSleepMode(WIFI_NONE_SLEEP);
  WiFi.setAutoReconnect(false);
  WiFi.mode(WIFI_AP_STA);
  applyRadioTuning();

  // Allocate NAPT table once before fragmentation
  ensureNaptInit();

  // Register event handlers (stored in globals so they persist)
  evGotIp = WiFi.onStationModeGotIP([](const WiFiEventStationModeGotIP&) {
    staGotIpFlag = true;
  });
  evDisc = WiFi.onStationModeDisconnected([](const WiFiEventStationModeDisconnected& ev) {
    lastDiscReason = ev.reason;
    staLostFlag = true;
  });
  evApJoin = WiFi.onSoftAPModeStationConnected([](const WiFiEventSoftAPModeStationConnected& ev) {
    int emptyIdx = -1;
    for (int i = 0; i < MAX_TRACK_CLIENTS; i++) {
      if (clientTracks[i].active && memcmp(clientTracks[i].mac, ev.mac, 6) == 0) {
        clientTracks[i].joinSec = millis() / 1000UL;
        return;
      }
      if (!clientTracks[i].active && emptyIdx < 0) emptyIdx = i;
    }
    if (emptyIdx >= 0) {
      clientTracks[emptyIdx].active = true;
      memcpy(clientTracks[emptyIdx].mac, ev.mac, 6);
      clientTracks[emptyIdx].joinSec = millis() / 1000UL;
    }
  });
  evApLeave = WiFi.onSoftAPModeStationDisconnected([](const WiFiEventSoftAPModeStationDisconnected& ev) {
    for (int i = 0; i < MAX_TRACK_CLIENTS; i++) {
      if (clientTracks[i].active && memcmp(clientTracks[i].mac, ev.mac, 6) == 0) {
        clientTracks[i].active = false;
      }
    }
  });

  // Start SoftAP + WebServer IMMEDIATELY (non-blocking boot!)
  startSoftAP(true);
  setCaptiveDns(true);

  phy_capture = netCaptureHook;
  initPing();

  server.collectHeaders("X-Pin");
  server.keepAlive(true);
  server.getServer().setNoDelay(true);

  server.on("/",                   HTTP_GET,  handleRoot);
  server.on("/favicon.ico",        HTTP_GET,  []() { server.send(204, F("image/x-icon"), F("")); });
  server.on("/generate_204",       HTTP_GET,  handleCaptiveProbe);
  server.on("/gen_204",            HTTP_GET,  handleCaptiveProbe);
  server.on("/hotspot-detect.html",HTTP_GET,  handleCaptiveProbe);
  server.on("/library/test/success.html", HTTP_GET, handleCaptiveProbe);
  server.on("/connecttest.txt",    HTTP_GET,  handleCaptiveProbe);
  server.on("/ncsi.txt",           HTTP_GET,  handleCaptiveProbe);
  server.on("/redirect",           HTTP_GET,  handleCaptiveProbe);
  server.on("/canonical.html",     HTTP_GET,  handleCaptiveProbe);
  server.on("/success.txt",        HTTP_GET,  handleCaptiveProbe);

  server.on("/api/auth",           HTTP_POST, handleAuthAPI);
  server.on("/api/status",         HTTP_GET,  handleStatusAPI);
  server.on("/api/ping",           HTTP_GET,  handlePingAPI);
  server.on("/api/scan",           HTTP_GET,  handleScanAPI);
  server.on("/api/connect",        HTTP_POST, handleConnectAPI);
  server.on("/api/connect-status", HTTP_GET,  handleConnectStatusAPI);
  server.on("/api/reconnect",      HTTP_POST, handleReconnectAPI);
  server.on("/api/disconnect",     HTTP_POST, handleDisconnectAPI);
  server.on("/api/save-ap",        HTTP_POST, handleSaveAPAPI);
  server.on("/api/reboot",         HTTP_POST, handleRebootAPI);
  server.on("/api/reset",          HTTP_POST, handleResetAPI);
  server.on("/api/ota",            HTTP_POST, handleOtaDone, handleOtaUpload);
  server.onNotFound(handleNotFound);
  server.begin();

  if (MDNS.begin("repeater")) {
    MDNS.addService("http", "tcp", 80);
  }

  startTimeMs = millis();
  lastStatMs = startTimeMs;

  // Kick off background STA connect without blocking setup()
  if (cfg.configured && strlen(cfg.staSSID) > 0) {
    Serial.printf("Connecting STA (async): %s\n", cfg.staSSID);
    bgConnecting = true;
    bgConnStartMs = millis();
    WiFi.begin(cfg.staSSID, cfg.staPass);
  }

  uint32_t fHeap = 0, maxBlk = 0; uint8_t frag = 0;
  ESP.getHeapStats(&fHeap, &maxBlk, &frag);
  Serial.printf("Ready in %lums! AP=%s (%s CH%d) FreeHeap=%u MaxBlk=%u Frag=%u%%\n",
                millis(), cfg.apSSID, apIp.toString().c_str(), activeApChannel, fHeap, maxBlk, frag);
}

// ════════════════════════════════════════════════════════════
void loop() {
  if (dnsCaptiveActive) {
    dnsServer.processNextRequest();
  }
  server.handleClient();
  MDNS.update();
  processWifiEvents();
  pollPingTimeout();

  unsigned long now = millis();

  // Delayed SoftAP channel sync after STA connects (lets browser receive "ok" first)
  if (apSyncAtMs > 0 && (long)(now - apSyncAtMs) >= 0) {
    apSyncAtMs = 0;
    if (WiFi.status() == WL_CONNECTED) {
      cfg.apChannel = WiFi.channel();
      saveConfig();
      startSoftAP(false);
    }
  }

  // Delayed SoftAP radio apply after /api/save-ap
  if (apApplyAtMs > 0 && (long)(now - apApplyAtMs) >= 0) {
    apApplyAtMs = 0;
    startSoftAP(false);
  }

  // Scheduled reboot (for /api/reboot, /api/reset, /api/ota)
  if (rebootAtMs > 0 && (long)(now - rebootAtMs) >= 0) {
    ESP.restart();
  }

  // Non-blocking auto-reconnect if upstream router dropped (paused during active UI use)
  if (bgConnecting && connState != CONN_TRYING && (long)(now - bgConnStartMs) >= 6000L) {
    bgConnecting = false;
    if (WiFi.status() != WL_CONNECTED) {
      WiFi.disconnect(false);
      bgRetryCount++;
      unsigned long backoff = (bgRetryCount <= 1) ? 25000UL : (bgRetryCount == 2) ? 45000UL : 90000UL;
      nextReconnAtMs = now + backoff;
      Serial.printf("STA unavailable; SoftAP idle for %lus.\n", backoff / 1000UL);
    }
  }

  if (nextReconnAtMs > 0 && (long)(now - nextReconnAtMs) >= 0) {
    if (!manualDisconnect && connState != CONN_TRYING && !bgConnecting &&
        WiFi.status() != WL_CONNECTED && cfg.configured && strlen(cfg.staSSID) > 0) {
      if (now - lastHttpMs < 10000UL) {
        nextReconnAtMs = now + 8000UL; // Defer scan while user is using Web UI
      } else {
        nextReconnAtMs = 0;
        bgConnecting = true;
        bgConnStartMs = now;
        WiFi.begin(cfg.staSSID, cfg.staPass);
      }
    } else {
      nextReconnAtMs = 0;
    }
  }

  // Re-enable captive DNS if disconnected for > 15s so user can always find UI
  if (!dnsCaptiveActive && WiFi.status() != WL_CONNECTED && staLostAtMs > 0 &&
      (now - staLostAtMs > 15000UL) && connState != CONN_TRYING) {
    setCaptiveDns(true);
  }

  // Update throughput counters once per second
  if (now - lastStatMs >= 1000UL) {
    unsigned long dt = now - lastStatMs;
    lastStatMs = now;
    uint32_t rxSnap = isrStaRxBytes;
    uint32_t txSnap = isrStaTxBytes;
    uint32_t pktSnap = isrStaPkts;
    uint32_t dRx = rxSnap - prevStaRx;
    uint32_t dTx = txSnap - prevStaTx;
    uint32_t dPkt = pktSnap - prevStaPkts;
    prevStaRx = rxSnap;
    prevStaTx = txSnap;
    prevStaPkts = pktSnap;

    totalRxBytes += dRx;
    totalTxBytes += dTx;
    curRxBps = (uint32_t)((dRx * 1000ULL) / dt);
    curTxBps = (uint32_t)((dTx * 1000ULL) / dt);
    curPps   = (uint32_t)((dPkt * 1000ULL) / dt);
  }

  // LED heartbeat
  if (!cfg.ledEnabled) {
    applyLed(false);
  } else if (connState == CONN_TRYING) {
    applyLed(((now / 120UL) % 2) == 0);
  } else if (WiFi.status() == WL_CONNECTED && naptStarted) {
    applyLed(true);
  } else {
    applyLed(((now / 900UL) % 2) == 0);
  }

  yield();
}

// ── Wi-Fi Event Processor (runs safely in main loop) ────────
void processWifiEvents() {
  if (staGotIpFlag) {
    staGotIpFlag = false;
    staLostFlag = false;
    staLostAtMs = 0;
    nextReconnAtMs = 0;
    bgConnecting = false;
    bgRetryCount = 0;
    lastDiscReason = 0;
    lastDiscMsg = "";

    uint8_t staCh = WiFi.channel();
    if (staCh < 1 || staCh > 13) staCh = activeApChannel;

    // Detect subnet collision with SoftAP
    IPAddress staIp = WiFi.localIP();
    IPAddress staMask = WiFi.subnetMask();
    if ((staIp.v4() & staMask.v4()) == (apIp.v4() & staMask.v4())) {
      apIp = (apIp[2] == 4) ? IPAddress(192, 168, 44, 1) : IPAddress(192, 168, 4, 1);
      WiFi.softAPConfig(apIp, apIp, IPAddress(255, 255, 255, 0));
      Serial.printf("Subnet collision avoided -> AP IP %s\n", apIp.toString().c_str());
    }

    applyApDns();
    setNapt(true);
    setCaptiveDns(false);
    WiFi.setAutoReconnect(true);

    if (connState == CONN_TRYING) {
      strncpy(cfg.staSSID, pendingSSID.c_str(), 32); cfg.staSSID[32] = '\0';
      strncpy(cfg.staPass, pendingPass.c_str(), 64); cfg.staPass[64] = '\0';
      cfg.apChannel = staCh;
      cfg.configured = 1;
      saveConfig();
      manualDisconnect = false;
      connApChChanged = (staCh != activeApChannel);
      connState = CONN_OK;
      if (connApChChanged) {
        apSyncAtMs = millis() + 900;
      }
    } else if (staCh != activeApChannel) {
      cfg.apChannel = staCh;
      saveConfig();
      apSyncAtMs = millis() + 400;
    }

    Serial.printf("STA Online: %s CH=%d GW=%s DNS=%s NAPT=%s\n",
                  staIp.toString().c_str(), staCh,
                  WiFi.gatewayIP().toString().c_str(),
                  resolveActiveDns().toString().c_str(),
                  naptStarted ? "ON" : "ERR");
  }

  if (staLostFlag) {
    staLostFlag = false;
    setNapt(false);
    lastDiscMsg = discReasonStr(lastDiscReason);
    if (staLostAtMs == 0) staLostAtMs = millis();

    if (connState == CONN_TRYING) {
      if (pendingChannel > 0 && !triedChFallback &&
          lastDiscReason == WIFI_DISCONNECT_REASON_NO_AP_FOUND) {
        triedChFallback = true;
        WiFi.begin(pendingSSID.c_str(), pendingPass.c_str());
        return;
      }
      bool fastFail = (lastDiscReason == WIFI_DISCONNECT_REASON_NO_AP_FOUND ||
                       lastDiscReason == WIFI_DISCONNECT_REASON_AUTH_FAIL ||
                       lastDiscReason == WIFI_DISCONNECT_REASON_ASSOC_FAIL ||
                       lastDiscReason == WIFI_DISCONNECT_REASON_4WAY_HANDSHAKE_TIMEOUT ||
                       lastDiscReason == WIFI_DISCONNECT_REASON_HANDSHAKE_TIMEOUT ||
                       lastDiscReason == WIFI_DISCONNECT_REASON_MIC_FAILURE);
      if (fastFail || (millis() - connStartMs > 12000UL)) {
        WiFi.setAutoReconnect(false);
        WiFi.disconnect(false);
        connState = CONN_FAIL;
        Serial.printf("Connect failed (%u): %s\n", lastDiscReason, lastDiscMsg.c_str());
      }
    } else if (bgConnecting) {
      // Stop SDK scan loop immediately if AP not found or auth failed so SoftAP stays steady
      if (lastDiscReason == WIFI_DISCONNECT_REASON_NO_AP_FOUND ||
          lastDiscReason == WIFI_DISCONNECT_REASON_AUTH_FAIL ||
          lastDiscReason == WIFI_DISCONNECT_REASON_4WAY_HANDSHAKE_TIMEOUT ||
          lastDiscReason == WIFI_DISCONNECT_REASON_HANDSHAKE_TIMEOUT) {
        bgConnecting = false;
        WiFi.disconnect(false);
        bgRetryCount++;
        unsigned long backoff = (bgRetryCount <= 1) ? 25000UL : (bgRetryCount == 2) ? 45000UL : 90000UL;
        nextReconnAtMs = millis() + backoff;
        Serial.printf("STA '%s' unreachable (%s); retry in %lus.\n", cfg.staSSID, lastDiscMsg.c_str(), backoff / 1000UL);
      }
    } else if (!manualDisconnect && cfg.configured && strlen(cfg.staSSID) > 0 && nextReconnAtMs == 0) {
      nextReconnAtMs = millis() + 10000UL;
    }
  }

  if (connState == CONN_TRYING && (millis() - connStartMs > 15000UL)) {
    WiFi.setAutoReconnect(false);
    WiFi.disconnect(false);
    lastDiscMsg = "Connection timed out";
    connState = CONN_FAIL;
  }
}

// ── Radio / NAPT / DNS Helpers ──────────────────────────────
void applyLed(bool on) {
  // NodeMCU builtin LED on GPIO2 is active-LOW
  digitalWrite(LED_PIN, on ? LOW : HIGH);
}

void applyRadioTuning() {
  WiFi.setPhyMode((WiFiPhyMode_t)cfg.phyMode);
  WiFi.setOutputPower((float)cfg.txPowerQuarter * 0.25f);
}

void ensureNaptInit() {
  if (naptAllocated) return;
  const uint16_t tiers[] = { 896, 768, 512 };
  for (size_t i = 0; i < 3; i++) {
    err_t ret = ip_napt_init(tiers[i], NAPT_PORT);
    if (ret == ERR_OK || ret == ERR_BUF) {
      naptAllocated = true;
      Serial.printf("NAPT table ready (%u entries, %d ports)\n", tiers[i], NAPT_PORT);
      return;
    }
  }
  Serial.println("ERROR: NAPT init failed (out of heap)");
}

void setNapt(bool en) {
  if (en) ensureNaptInit();
  if (!naptAllocated) { naptStarted = false; return; }
  err_t ret = ip_napt_enable_no(SOFTAP_IF, en ? 1 : 0);
  naptStarted = (en && ret == ERR_OK);
}

IPAddress resolveActiveDns() {
  switch (cfg.dnsMode) {
    case 1: return IPAddress(1, 1, 1, 1);
    case 2: return IPAddress(8, 8, 8, 8);
    case 3: return IPAddress(9, 9, 9, 9);
    case 4:
      if (cfg.customDns != 0) return IPAddress(cfg.customDns);
      return IPAddress(1, 1, 1, 1);
    default: {
      if (WiFi.status() == WL_CONNECTED) {
        IPAddress d = WiFi.dnsIP(0);
        if (d.isSet()) return d;
      }
      return IPAddress(1, 1, 1, 1);
    }
  }
}

void applyApDns() {
  IPAddress dns = resolveActiveDns();
  wifi_softap_dhcps_stop();
  WiFi.softAPDhcpServer().setDns(dns);
  wifi_softap_dhcps_start();
}

void startSoftAP(bool forceReconfigIp) {
  bool keepNapt = naptStarted;
  if (forceReconfigIp) {
    WiFi.softAPConfig(apIp, apIp, IPAddress(255, 255, 255, 0));
  }
  WiFi.softAPDhcpServer().setDns(resolveActiveDns());
  activeApChannel = cfg.apChannel;
  bool ok = WiFi.softAP(cfg.apSSID, cfg.apPass, cfg.apChannel, cfg.apHidden, cfg.maxClients, 100);
  if (!ok) Serial.println("WARNING: WiFi.softAP() returned false!");
  if (keepNapt) setNapt(true);
}

void setCaptiveDns(bool en) {
  if (en && !dnsCaptiveActive) {
    dnsServer.setErrorReplyCode(DNSReplyCode::NoError);
    dnsServer.start(DNS_PORT, "*", apIp);
    dnsCaptiveActive = true;
  } else if (!en && dnsCaptiveActive) {
    dnsServer.stop();
    dnsCaptiveActive = false;
  }
}

void startStaConnect(const String& ssid, const String& pass, int32_t ch) {
  manualDisconnect = false;
  bgConnecting = false;
  bgRetryCount = 0;
  nextReconnAtMs = 0;
  pendingSSID = ssid;
  pendingPass = pass;
  pendingChannel = (ch >= 1 && ch <= 13) ? ch : 0;
  triedChFallback = false;
  connApChChanged = false;
  lastDiscReason = 0;
  lastDiscMsg = "";
  connState = CONN_TRYING;
  connStartMs = millis();

  setNapt(false);
  WiFi.setAutoReconnect(false);
  WiFi.disconnect(false);
  delay(20);
  if (pendingChannel > 0) {
    WiFi.begin(pendingSSID.c_str(), pendingPass.c_str(), pendingChannel);
  } else {
    WiFi.begin(pendingSSID.c_str(), pendingPass.c_str());
  }
}

String discReasonStr(uint8_t r) {
  switch (r) {
    case WIFI_DISCONNECT_REASON_NO_AP_FOUND:            return "Network not found (check 2.4 GHz)";
    case WIFI_DISCONNECT_REASON_AUTH_FAIL:              return "Wrong password or auth rejected";
    case WIFI_DISCONNECT_REASON_ASSOC_FAIL:             return "Association rejected by router";
    case WIFI_DISCONNECT_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_DISCONNECT_REASON_HANDSHAKE_TIMEOUT:      return "Wrong password (handshake timeout)";
    case WIFI_DISCONNECT_REASON_MIC_FAILURE:            return "Password mismatch (MIC failure)";
    case WIFI_DISCONNECT_REASON_BEACON_TIMEOUT:         return "Signal lost (router out of range)";
    default:                                            return "Disconnected (code " + String(r) + ")";
  }
}

// ── Non-Blocking Raw ICMP Ping ──────────────────────────────
void initPing() {
  pingPcb = raw_new(IP_PROTO_ICMP);
  if (!pingPcb) return;
  raw_recv(pingPcb, pingRecvCb, nullptr);
  raw_bind(pingPcb, IP_ADDR_ANY);
}

void startPingRun() {
  if (!pingPcb || WiFi.status() != WL_CONNECTED) {
    lastGwMs = -1;
    lastNetMs = -1;
    pingStage = PING_IDLE;
    return;
  }
  lastGwMs = -1;
  lastNetMs = -1;
  pingStage = PING_GW;
  pingSeq++;
  sendIcmpEcho(WiFi.gatewayIP(), pingSeq);
}

void sendIcmpEcho(const IPAddress& ip, uint16_t seq) {
  if (!pingPcb || !ip.isSet()) return;
  const size_t len = sizeof(struct icmp_echo_hdr) + 8;
  struct pbuf* p = pbuf_alloc(PBUF_IP, len, PBUF_RAM);
  if (!p) return;

  struct icmp_echo_hdr* iecho = (struct icmp_echo_hdr*)p->payload;
  ICMPH_TYPE_SET(iecho, ICMP_ECHO);
  ICMPH_CODE_SET(iecho, 0);
  iecho->chksum = 0;
  iecho->id = htons(PING_ID);
  iecho->seqno = htons(seq);
  memset((uint8_t*)p->payload + sizeof(struct icmp_echo_hdr), 0xA5, 8);
  iecho->chksum = inet_chksum(p->payload, len);

  ip_addr_t dst;
  IP_ADDR4(&dst, ip[0], ip[1], ip[2], ip[3]);
  pingSentMs = millis();
  raw_sendto(pingPcb, p, &dst);
  pbuf_free(p);
}

uint8_t pingRecvCb(void* arg, struct raw_pcb* pcb, struct pbuf* p, const ip_addr_t* addr) {
  (void)arg; (void)pcb; (void)addr;
  if (pingStage == PING_IDLE || !p || p->tot_len < sizeof(struct ip_hdr) + sizeof(struct icmp_echo_hdr)) {
    return 0;
  }
  struct ip_hdr iphdr;
  if (pbuf_copy_partial(p, &iphdr, sizeof(iphdr), 0) != sizeof(iphdr)) return 0;
  u8_t hlen = IPH_HL_BYTES(&iphdr);
  if (hlen < IP_HLEN || p->tot_len < (u16_t)(hlen + sizeof(struct icmp_echo_hdr))) return 0;

  struct icmp_echo_hdr iecho;
  if (pbuf_copy_partial(p, &iecho, sizeof(iecho), hlen) != sizeof(iecho)) return 0;

  if (iecho.type == ICMP_ER && ntohs(iecho.id) == PING_ID && ntohs(iecho.seqno) == pingSeq) {
    int32_t rtt = (int32_t)(millis() - pingSentMs);
    if (rtt < 1) rtt = 1;
    if (pingStage == PING_GW) {
      lastGwMs = rtt;
      pingStage = PING_NET;
      pingSeq++;
      sendIcmpEcho(IPAddress(1, 1, 1, 1), pingSeq);
    } else if (pingStage == PING_NET) {
      lastNetMs = rtt;
      pingStage = PING_IDLE;
    }
    pbuf_free(p);
    return 1;
  }
  return 0;
}

void pollPingTimeout() {
  if (pingStage == PING_IDLE) return;
  unsigned long elapsed = millis() - pingSentMs;
  if (pingStage == PING_GW && elapsed > 600UL) {
    lastGwMs = -1;
    pingStage = PING_NET;
    pingSeq++;
    sendIcmpEcho(IPAddress(1, 1, 1, 1), pingSeq);
  } else if (pingStage == PING_NET && elapsed > 900UL) {
    lastNetMs = -1;
    pingStage = PING_IDLE;
  }
}

// ── Auth & HTTP Handlers ────────────────────────────────────
void sendSecHeaders() {
  server.sendHeader(F("X-Content-Type-Options"), F("nosniff"));
  server.sendHeader(F("X-Frame-Options"), F("SAMEORIGIN"));
  server.sendHeader(F("Referrer-Policy"), F("no-referrer"));
}

bool isAuthRateLimited() {
  if (authLockedUntilMs == 0) return false;
  if ((long)(millis() - authLockedUntilMs) < 0) return true;
  authLockedUntilMs = 0;
  authFailCount = 0;
  return false;
}

void recordAuthAttempt(bool ok) {
  if (ok) {
    authFailCount = 0;
    authLockedUntilMs = 0;
  } else {
    if (authFailCount < 250) authFailCount++;
    if (authFailCount >= 5) {
      authLockedUntilMs = millis() + 30000UL;
    }
  }
}

bool checkAuth() {
  if (cfg.uiPass[0] == '\0') return true;
  if (isAuthRateLimited()) {
    sendSecHeaders();
    server.send(429, F("application/json"), F("{\"error\":\"rate_limited\"}"));
    return false;
  }
  String hdr = server.header(F("X-Pin"));
  if (hdr.equalsConstantTime(String(cfg.uiPass))) {
    recordAuthAttempt(true);
    return true;
  }
  recordAuthAttempt(false);
  sendSecHeaders();
  server.send(401, F("application/json"), F("{\"error\":\"locked\"}"));
  return false;
}

void handleRoot() {
  lastHttpMs = millis();
  sendSecHeaders();
  if (server.hasHeader(F("If-None-Match")) &&
      server.header(F("If-None-Match")) == FPSTR(UI_ETAG)) {
    server.send(304, F("text/plain"), F(""));
    return;
  }
  server.sendHeader(F("Content-Encoding"), F("gzip"));
  server.sendHeader(F("ETag"), FPSTR(UI_ETAG));
  server.sendHeader(F("Cache-Control"), F("no-cache"));
  server.send_P(200, PSTR("text/html"), (PGM_P)INDEX_HTML_GZ, INDEX_HTML_GZ_LEN);
}

void handleCaptiveProbe() {
  if (WiFi.status() == WL_CONNECTED && naptStarted) {
    if (server.uri().endsWith(F("204"))) server.send(204, F("text/plain"), F(""));
    else server.send(200, F("text/plain"), F("Success"));
    return;
  }
  server.sendHeader(F("Location"), String(F("http://")) + apIp.toString() + F("/"));
  server.send(302, F("text/plain"), F(""));
}

void handleNotFound() {
  server.sendHeader(F("Location"), String(F("http://")) + apIp.toString() + F("/"));
  server.send(302, F("text/plain"), F(""));
}

void handleAuthAPI() {
  sendSecHeaders();
  server.sendHeader(F("Cache-Control"), F("no-store"));
  if (cfg.uiPass[0] == '\0') {
    server.send(200, F("application/json"), F("{\"ok\":true}"));
    return;
  }
  if (isAuthRateLimited()) {
    server.send(429, F("application/json"), F("{\"ok\":false,\"error\":\"Too many attempts, wait 30s\"}"));
    return;
  }
  String pin = server.arg(F("pin"));
  if (pin.equalsConstantTime(String(cfg.uiPass))) {
    recordAuthAttempt(true);
    server.send(200, F("application/json"), F("{\"ok\":true}"));
  } else {
    recordAuthAttempt(false);
    server.send(401, F("application/json"), F("{\"ok\":false}"));
  }
}

void handleStatusAPI() {
  lastHttpMs = millis();
  static char buf[1536];
  size_t p = 0;
  const size_t cap = sizeof(buf);

  // If locked, send minimal non-sensitive payload
  if (cfg.uiPass[0] != '\0') {
    String xpin = server.header(F("X-Pin"));
    bool ok = (!isAuthRateLimited() && xpin.equalsConstantTime(String(cfg.uiPass)));
    if (!ok) {
      if (xpin.length() > 0 && !isAuthRateLimited()) recordAuthAttempt(false);
      p = appendStr(buf, cap, p, "{\"locked\":true,\"apSsid\":\"");
      p = appendJsonEsc(buf, cap, p, cfg.apSSID);
      p = appendStr(buf, cap, p, "\"}");
      sendSecHeaders();
      server.sendHeader(F("Cache-Control"), F("no-store"));
      server.send(200, F("application/json"), buf);
      return;
    }
    recordAuthAttempt(true);
  }

  bool on = (WiFi.status() == WL_CONNECTED);
  const char* cState = (connState == CONN_TRYING || bgConnecting) ? "trying" :
                       (connState == CONN_OK)     ? "ok" :
                       (connState == CONN_FAIL)   ? "fail" : "idle";

  uint32_t fHeap = 0, maxBlk = 0; uint8_t frag = 0;
  ESP.getHeapStats(&fHeap, &maxBlk, &frag);

  char upStr[24], rxTotStr[24], txTotStr[24];
  fmtUptime(upStr, sizeof(upStr));
  fmtU64(totalRxBytes, rxTotStr, sizeof(rxTotStr));
  fmtU64(totalTxBytes, txTotStr, sizeof(txTotStr));

  String staSsid = on ? WiFi.SSID() : "";
  String staIp   = on ? WiFi.localIP().toString() : "";
  String staGw   = on ? WiFi.gatewayIP().toString() : "";
  String staDns  = resolveActiveDns().toString();
  String staMac  = WiFi.macAddress();
  String apMac   = WiFi.softAPmacAddress();
  String apIpStr = apIp.toString();
  String cDnsStr = cfg.customDns ? IPAddress(cfg.customDns).toString() : "";

  p += snprintf(buf + p, cap - p,
    "{\"ver\":\"%s\",\"locked\":false,\"hasPin\":%s,\"connected\":%s,"
    "\"connState\":\"%s\",\"cpuMhz\":%u,\"napt\":%s,\"clients\":%u,"
    "\"rssi\":%d,\"ch\":%d,\"apCh\":%u,\"maxCli\":%u,\"apHidden\":%u,"
    "\"phy\":%u,\"txQ\":%u,\"dnsMode\":%u,\"led\":%u,"
    "\"heap\":%u,\"frag\":%u,\"uptime\":\"%s\","
    "\"rxBps\":%u,\"txBps\":%u,\"pps\":%u,\"rxTot\":%s,\"txTot\":%s,"
    "\"gwMs\":%d,\"netMs\":%d,",
    FW_VERSION,
    cfg.uiPass[0] ? "true" : "false",
    on ? "true" : "false",
    cState,
    ESP.getCpuFreqMHz(),
    naptStarted ? "true" : "false",
    WiFi.softAPgetStationNum(),
    on ? WiFi.RSSI() : 0,
    on ? WiFi.channel() : (int)activeApChannel,
    activeApChannel,
    cfg.maxClients,
    cfg.apHidden,
    cfg.phyMode,
    cfg.txPowerQuarter,
    cfg.dnsMode,
    cfg.ledEnabled,
    (unsigned)(fHeap / 1024U),
    frag,
    upStr,
    curRxBps,
    curTxBps,
    curPps,
    rxTotStr,
    txTotStr,
    (int)lastGwMs,
    (int)lastNetMs
  );

  p = appendStr(buf, cap, p, "\"ssid\":\"");      p = appendJsonEsc(buf, cap, p, staSsid.c_str());
  p = appendStr(buf, cap, p, "\",\"savedSsid\":\""); p = appendJsonEsc(buf, cap, p, cfg.staSSID);
  p = appendStr(buf, cap, p, "\",\"connErr\":\"");   p = appendJsonEsc(buf, cap, p, lastDiscMsg.c_str());
  p = appendStr(buf, cap, p, "\",\"ip\":\"");        p = appendStr(buf, cap, p, staIp.c_str());
  p = appendStr(buf, cap, p, "\",\"gw\":\"");        p = appendStr(buf, cap, p, staGw.c_str());
  p = appendStr(buf, cap, p, "\",\"dns\":\"");       p = appendStr(buf, cap, p, staDns.c_str());
  p = appendStr(buf, cap, p, "\",\"customDns\":\""); p = appendStr(buf, cap, p, cDnsStr.c_str());
  p = appendStr(buf, cap, p, "\",\"staMac\":\"");    p = appendStr(buf, cap, p, staMac.c_str());
  p = appendStr(buf, cap, p, "\",\"apMac\":\"");     p = appendStr(buf, cap, p, apMac.c_str());
  p = appendStr(buf, cap, p, "\",\"apIp\":\"");      p = appendStr(buf, cap, p, apIpStr.c_str());
  p = appendStr(buf, cap, p, "\",\"apSsid\":\"");    p = appendJsonEsc(buf, cap, p, cfg.apSSID);
  p = appendStr(buf, cap, p, "\",\"apPass\":\"");    p = appendJsonEsc(buf, cap, p, cfg.apPass);
  p = appendStr(buf, cap, p, "\",\"cl\":[");

  struct station_info* stat = wifi_softap_get_station_info();
  bool first = true;
  unsigned long nowSec = millis() / 1000UL;
  while (stat != nullptr) {
    char mac[18];
    snprintf(mac, sizeof(mac), "%02X:%02X:%02X:%02X:%02X:%02X",
             stat->bssid[0], stat->bssid[1], stat->bssid[2],
             stat->bssid[3], stat->bssid[4], stat->bssid[5]);
    unsigned long dur = 0;
    for (int i = 0; i < MAX_TRACK_CLIENTS; i++) {
      if (clientTracks[i].active && memcmp(clientTracks[i].mac, stat->bssid, 6) == 0) {
        dur = nowSec - clientTracks[i].joinSec;
        break;
      }
    }
    IPAddress cip(stat->ip.addr);
    if (!first) p = appendStr(buf, cap, p, ",");
    first = false;
    p += snprintf(buf + p, cap - p, "{\"mac\":\"%s\",\"ip\":\"%s\",\"up\":%lu}",
                  mac, cip.toString().c_str(), dur);
    if (p >= cap - 40) break;
    stat = STAILQ_NEXT(stat, next);
  }
  wifi_softap_free_station_info();
  p = appendStr(buf, cap, p, "]}");

  server.sendHeader(F("Cache-Control"), F("no-store"));
  sendSecHeaders();
  server.send(200, F("application/json"), buf);
}

void handlePingAPI() {
  if (!checkAuth()) return;
  if (server.hasArg(F("run")) && pingStage == PING_IDLE) {
    startPingRun();
  }
  char json[96];
  snprintf(json, sizeof(json), "{\"running\":%s,\"gwMs\":%d,\"netMs\":%d}",
           (pingStage != PING_IDLE) ? "true" : "false", (int)lastGwMs, (int)lastNetMs);
  server.sendHeader(F("Cache-Control"), F("no-store"));
  server.send(200, F("application/json"), json);
}

void handleScanAPI() {
  lastHttpMs = millis();
  if (!checkAuth()) return;
  bool fresh = server.hasArg(F("fresh"));
  if (!fresh && cachedScanJson.length() > 0 && (millis() - cachedScanAtMs < 25000UL)) {
    server.sendHeader(F("Cache-Control"), F("no-store"));
    server.send(200, F("application/json"), cachedScanJson);
    return;
  }

  int n = WiFi.scanComplete();
  if (fresh && n != WIFI_SCAN_RUNNING) {
    WiFi.scanDelete();
    n = WIFI_SCAN_FAILED;
  }
  if (n == WIFI_SCAN_FAILED) {
    WiFi.scanNetworks(true, false);
    server.send(200, F("application/json"), F("{\"scanning\":true}"));
    return;
  }
  if (n == WIFI_SCAN_RUNNING) {
    server.send(200, F("application/json"), F("{\"scanning\":true}"));
    return;
  }

  int idx[48];
  int count = n > 48 ? 48 : n;
  for (int i = 0; i < count; i++) idx[i] = i;
  for (int i = 0; i < count - 1; i++) {
    for (int j = i + 1; j < count; j++) {
      if (WiFi.RSSI(idx[j]) > WiFi.RSSI(idx[i])) {
        int t = idx[i]; idx[i] = idx[j]; idx[j] = t;
      }
    }
  }

  String json;
  json.reserve(1280);
  json = F("{\"scanning\":false,\"nets\":[");
  bool first = true;
  String seen = "|";
  String curSsid = (WiFi.status() == WL_CONNECTED) ? WiFi.SSID() : "";
  for (int i = 0; i < count; i++) {
    int k = idx[i];
    String ssid = WiFi.SSID(k);
    if (ssid.length() == 0) continue;
    String tok = "|" + ssid + "|";
    if (seen.indexOf(tok) >= 0) continue;
    seen += ssid + "|";

    if (!first) json += ',';
    first = false;
    bool cur = (curSsid.length() > 0 && curSsid == ssid);
    json += F("{\"ssid\":\""); json += jsonEscape(ssid);
    json += F("\",\"rssi\":"); json += String(WiFi.RSSI(k));
    json += F(",\"ch\":"); json += String(WiFi.channel(k));
    json += F(",\"enc\":\""); json += encType(WiFi.encryptionType(k));
    json += F("\",\"cur\":"); json += cur ? F("true") : F("false");
    json += '}';
  }
  json += F("]}");
  WiFi.scanDelete();
  cachedScanJson = json;
  cachedScanAtMs = millis();

  server.sendHeader(F("Cache-Control"), F("no-store"));
  server.send(200, F("application/json"), cachedScanJson);
}

void handleConnectAPI() {
  lastHttpMs = millis();
  if (!checkAuth()) return;
  String ssid = server.arg(F("ssid"));
  String pass = server.arg(F("pass"));
  int32_t ch = server.arg(F("ch")).toInt();
  if (ssid.length() == 0 || ssid.length() > 32) {
    server.send(400, F("application/json"), F("{\"error\":\"Invalid SSID\"}"));
    return;
  }
  Serial.printf("Connecting to %s (hint CH %d)...\n", ssid.c_str(), (int)ch);
  startStaConnect(ssid, pass, ch);
  server.send(200, F("application/json"), F("{\"state\":\"trying\"}"));
}

void handleConnectStatusAPI() {
  if (!checkAuth()) return;
  const char* st = "idle";
  if (connState == CONN_TRYING) st = "trying";
  else if (connState == CONN_OK) st = "ok";
  else if (connState == CONN_FAIL) st = "fail";

  char json[256];
  snprintf(json, sizeof(json),
           "{\"state\":\"%s\",\"ip\":\"%s\",\"ch\":%d,\"apIp\":\"%s\",\"apChChanged\":%s,\"reason\":\"",
           st,
           (WiFi.status() == WL_CONNECTED) ? WiFi.localIP().toString().c_str() : "",
           (WiFi.status() == WL_CONNECTED) ? WiFi.channel() : (int)activeApChannel,
           apIp.toString().c_str(),
           connApChChanged ? "true" : "false");
  String out(json);
  out += jsonEscape(lastDiscMsg);
  out += F("\"}");

  server.sendHeader(F("Cache-Control"), F("no-store"));
  server.send(200, F("application/json"), out);
}

void handleReconnectAPI() {
  if (!checkAuth()) return;
  if (strlen(cfg.staSSID) == 0) {
    server.send(400, F("application/json"), F("{\"error\":\"No saved network\"}"));
    return;
  }
  startStaConnect(String(cfg.staSSID), String(cfg.staPass), 0);
  server.send(200, F("application/json"), F("{\"ok\":true}"));
}

void handleDisconnectAPI() {
  if (!checkAuth()) return;
  manualDisconnect = true;
  memset(cfg.staSSID, 0, sizeof(cfg.staSSID));
  memset(cfg.staPass, 0, sizeof(cfg.staPass));
  cfg.configured = 0;
  saveConfig();
  setNapt(false);
  WiFi.setAutoReconnect(false);
  WiFi.disconnect(false);
  connState = CONN_IDLE;
  lastGwMs = -1;
  lastNetMs = -1;
  setCaptiveDns(true);
  server.send(200, F("application/json"), F("{\"ok\":true}"));
}

void handleSaveAPAPI() {
  lastHttpMs = millis();
  if (!checkAuth()) return;
  String apSSID = server.arg(F("apSSID"));
  String apPass = server.arg(F("apPass"));
  int apCh      = server.arg(F("apCh")).toInt();
  int maxCli    = server.arg(F("maxCli")).toInt();
  int apHid     = server.arg(F("apHid")).toInt();
  int dnsMode   = server.arg(F("dnsMode")).toInt();
  String cDns   = server.arg(F("cDns"));
  int phy       = server.arg(F("phy")).toInt();
  int txQ       = server.arg(F("txQ")).toInt();
  int led       = server.arg(F("led")).toInt();
  String pin    = server.arg(F("pin"));
  int cpin      = server.arg(F("cpin")).toInt();

  if (apSSID.length() == 0 || apSSID.length() > 32 || apPass.length() < 8 || apPass.length() > 64) {
    server.send(400, F("application/json"), F("{\"ok\":false}"));
    return;
  }

  bool apNeedsUpdate = (
    strcmp(cfg.apSSID, apSSID.c_str()) != 0 ||
    strcmp(cfg.apPass, apPass.c_str()) != 0 ||
    cfg.apChannel != (uint8_t)apCh ||
    cfg.apHidden != (uint8_t)(apHid ? 1 : 0) ||
    cfg.maxClients != (uint8_t)maxCli
  );

  strncpy(cfg.apSSID, apSSID.c_str(), 32); cfg.apSSID[32] = '\0';
  strncpy(cfg.apPass, apPass.c_str(), 64); cfg.apPass[64] = '\0';
  cfg.apChannel      = (apCh >= 1 && apCh <= 13) ? apCh : 1;
  cfg.maxClients     = (maxCli >= 1 && maxCli <= 8) ? maxCli : 6;
  cfg.apHidden       = apHid ? 1 : 0;
  cfg.dnsMode        = (dnsMode >= 0 && dnsMode <= 4) ? dnsMode : 0;
  if (cDns.length() > 0) {
    IPAddress parsed;
    if (parsed.fromString(cDns)) cfg.customDns = parsed.v4();
  }
  cfg.phyMode        = (phy >= 1 && phy <= 3) ? phy : 3;
  cfg.txPowerQuarter = (txQ >= 8 && txQ <= 82) ? txQ : 82;
  cfg.ledEnabled     = led ? 1 : 0;

  if (cpin) {
    memset(cfg.uiPass, 0, sizeof(cfg.uiPass));
  } else if (pin.length() > 0) {
    strncpy(cfg.uiPass, pin.c_str(), 32); cfg.uiPass[32] = '\0';
  }

  sanitizeConfig();
  saveConfig();

  // Apply radio + DNS + LED immediately (0 ms reboot!)
  applyRadioTuning();
  applyApDns();
  if (!cfg.ledEnabled) applyLed(false);
  if (apNeedsUpdate) {
    apApplyAtMs = millis() + 600;
  }

  server.send(200, F("application/json"), apNeedsUpdate ? F("{\"ok\":true,\"apRestart\":true}") : F("{\"ok\":true,\"apRestart\":false}"));
}

void handleRebootAPI() {
  if (!checkAuth()) return;
  server.send(200, F("application/json"), F("{\"ok\":true}"));
  rebootAtMs = millis() + 600;
}

void handleResetAPI() {
  if (!checkAuth()) return;
  for (int i = 0; i < EEPROM_SIZE; i++) EEPROM.write(i, 0);
  EEPROM.commit();
  server.send(200, F("application/json"), F("{\"ok\":true}"));
  rebootAtMs = millis() + 700;
}

void handleOtaDone() {
  if (!otaAuthOk) {
    server.send(401, F("text/plain"), F("Unauthorized"));
    return;
  }
  if (otaError.length() > 0 || Update.hasError()) {
    server.send(500, F("text/plain"), otaError.length() ? otaError : F("Update failed"));
    return;
  }
  server.sendHeader(F("Connection"), F("close"));
  server.send(200, F("text/plain"), F("OK"));
  rebootAtMs = millis() + 700;
}

void handleOtaUpload() {
  HTTPUpload& up = server.upload();
  if (up.status == UPLOAD_FILE_START) {
    otaError = "";
    otaAuthOk = (cfg.uiPass[0] == '\0' ||
                 (!isAuthRateLimited() && server.header(F("X-Pin")).equalsConstantTime(String(cfg.uiPass))));
    if (!otaAuthOk) {
      if (cfg.uiPass[0] != '\0') recordAuthAttempt(false);
      return;
    }
    recordAuthAttempt(true);
    setNapt(false);
    uint32_t maxSpace = (ESP.getFreeSketchSpace() - 0x1000) & 0xFFFFF000;
    if (!Update.begin(maxSpace, U_FLASH)) {
      StreamString ss; Update.printError(ss); otaError = ss;
    }
  } else if (otaAuthOk && up.status == UPLOAD_FILE_WRITE && otaError.length() == 0) {
    if (Update.write(up.buf, up.currentSize) != up.currentSize) {
      StreamString ss; Update.printError(ss); otaError = ss;
    }
  } else if (otaAuthOk && up.status == UPLOAD_FILE_END && otaError.length() == 0) {
    if (!Update.end(true)) {
      StreamString ss; Update.printError(ss); otaError = ss;
    }
  } else if (up.status == UPLOAD_FILE_ABORTED) {
    Update.end();
    otaError = "Aborted";
  }
  yield();
}

// ── EEPROM Persistence & CRC32 ──────────────────────────────
uint32_t calcCrc32(const uint8_t* data, size_t len) {
  uint32_t crc = 0xFFFFFFFFUL;
  for (size_t i = 0; i < len; i++) {
    crc ^= data[i];
    for (int b = 0; b < 8; b++) {
      crc = (crc & 1) ? ((crc >> 1) ^ 0xEDB88320UL) : (crc >> 1);
    }
  }
  return ~crc;
}

void setDefaultConfig() {
  memset(&cfg, 0, sizeof(cfg));
  cfg.magic = EEPROM_MAGIC_V2;
  cfg.version = 2;
  strncpy(cfg.apSSID, AP_DEFAULT_SSID, 32);
  strncpy(cfg.apPass, AP_DEFAULT_PASS, 64);
  cfg.apChannel = 1;
  cfg.configured = 0;
  cfg.apHidden = 0;
  cfg.maxClients = 6;
  cfg.phyMode = 3;          // 802.11n
  cfg.txPowerQuarter = 82;  // 20.5 dBm
  cfg.dnsMode = 1;          // Cloudflare 1.1.1.1 by default for maximum browsing speed
  cfg.customDns = IPAddress(1, 1, 1, 1).v4();
  cfg.ledEnabled = 1;
}

void sanitizeConfig() {
  cfg.magic = EEPROM_MAGIC_V2;
  cfg.version = 2;
  cfg.staSSID[32] = '\0';
  cfg.staPass[64] = '\0';
  cfg.apSSID[32]  = '\0';
  cfg.apPass[64]  = '\0';
  cfg.uiPass[32]  = '\0';
  if (strlen(cfg.apSSID) == 0) strncpy(cfg.apSSID, AP_DEFAULT_SSID, 32);
  if (strlen(cfg.apPass) < 8)  strncpy(cfg.apPass, AP_DEFAULT_PASS, 64);
  if (cfg.apChannel < 1 || cfg.apChannel > 13) cfg.apChannel = 1;
  if (cfg.maxClients < 1 || cfg.maxClients > 8) cfg.maxClients = 6;
  if (cfg.phyMode < 1 || cfg.phyMode > 3) cfg.phyMode = 3;
  if (cfg.txPowerQuarter < 8 || cfg.txPowerQuarter > 82) cfg.txPowerQuarter = 82;
  if (cfg.dnsMode > 4) cfg.dnsMode = 1;
  cfg.apHidden = cfg.apHidden ? 1 : 0;
  cfg.ledEnabled = cfg.ledEnabled ? 1 : 0;
}

void saveConfig() {
  sanitizeConfig();
  cfg.crc32 = calcCrc32((const uint8_t*)&cfg, offsetof(ConfigV2, crc32));
  EEPROM.put(0, cfg);
  EEPROM.commit();
}

void loadConfig() {
  uint8_t magic = EEPROM.read(0);
  if (magic == EEPROM_MAGIC_V2) {
    EEPROM.get(0, cfg);
    uint32_t expected = calcCrc32((const uint8_t*)&cfg, offsetof(ConfigV2, crc32));
    if (cfg.crc32 == expected && cfg.version == 2) {
      sanitizeConfig();
      return;
    }
    Serial.println("Config CRC mismatch, restoring defaults.");
    setDefaultConfig();
    saveConfig();
    return;
  }

  if (magic == EEPROM_MAGIC_V1) {
    LegacyConfigV1 oldCfg{};
    EEPROM.get(1, oldCfg);
    setDefaultConfig();
    memcpy(cfg.staSSID, oldCfg.staSSID, 33);
    memcpy(cfg.staPass, oldCfg.staPass, 65);
    memcpy(cfg.apSSID, oldCfg.apSSID, 33);
    memcpy(cfg.apPass, oldCfg.apPass, 65);
    cfg.apChannel = oldCfg.apChannel;
    cfg.configured = oldCfg.configured;
    sanitizeConfig();
    saveConfig();
    Serial.println("Migrated v1 EEPROM config to v2.");
    return;
  }

  setDefaultConfig();
  saveConfig();
}

#else

void setup() {
  Serial.begin(115200);
  Serial.println("\nNAPT requires lwIP v2 with Features enabled (ip=hb2f or ip=lm2f).");
}
void loop() {}

#endif
