#include "proximity.h"

#include <Arduino.h>
#include <WiFi.h>
#include <esp_idf_version.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "bots.h"
#include "config.h"
#include "net.h"

namespace {

constexpr uint32_t BEACON_MS = 1000;
constexpr uint32_t SILENCE_MS = 6000;
constexpr uint32_t HOLD_SPREAD_MS = 2200;
constexpr uint32_t TOAST_MS = 2600;
constexpr int PEER_MAX = 6;

struct Peer {
  bool used;
  bool inRange;
  bool haveRssi;
  uint8_t mac[6];
  char dialId[20];
  int rssiSmooth;
  uint32_t lastSeenMs;
  uint8_t activeBotIdx;
  uint8_t flags;
  uint8_t carouselOffset;
  uint16_t carouselSeq;
  uint8_t mode;
};

struct Member {
  char dialId[20];
  uint8_t mac[6];
  uint8_t bot;
  uint8_t flags;
  bool self;
  int peerIndex;
};

struct RssiSlot {
  uint8_t mac[6];
  int8_t rssi;
  uint8_t used;
  volatile uint32_t seq;
};

struct RxEvent {
  uint8_t mac[6];
  int8_t rssi;
  uint16_t len;
  proximity::SquadBeacon beacon;
};

portMUX_TYPE hashMux = portMUX_INITIALIZER_UNLOCKED;
QueueHandle_t rxQ = nullptr;
Peer peers[PEER_MAX];
RssiSlot rssiSlots[8];
char fpBuf[20];
uint64_t cachedHash = 0;
uint8_t selfMac[6];
bool haveMac = false;
bool radioUp = false;
wifi_mode_t radioMode = WIFI_MODE_NULL;
uint32_t radioRetryAt = 0;
uint32_t lastBeaconMs = 0;
bool sendNow = false;
uint8_t localBot = 0;
uint8_t localFlags = 0;
uint16_t localUnread = 0;
uint8_t carouselOffset = 0;
uint16_t carouselSeq = 1;
uint32_t holdSpreadUntil = 0;
uint32_t toastUntil = 0;
int toastDials = 0;
int prevInRange = 0;

uint64_t fnv1a64(const char *s) {
  uint64_t h = 14695981039346656037ull;
  if (!s) return 1;
  for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
    h ^= *p;
    h *= 1099511628211ull;
  }
  return h ? h : 1;
}

uint64_t parseHex64(const char *s) {
  if (!s || !s[0]) return 0;
  uint64_t v = 0;
  for (int i = 0; i < 16; i++) {
    char c = s[i];
    int d;
    if (c >= '0' && c <= '9') d = c - '0';
    else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
    else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
    else return 0;
    v = (v << 4) | (uint64_t)d;
  }
  return v ? v : 1;
}

uint64_t refreshHash() {
  uint64_t h = 0;
  if (config::accountKey()[0]) h = fnv1a64(config::accountKey());
  else {
    char fp[20];
    portENTER_CRITICAL(&hashMux);
    memcpy(fp, fpBuf, sizeof(fp));
    portEXIT_CRITICAL(&hashMux);
    h = parseHex64(fp);
  }
  portENTER_CRITICAL(&hashMux);
  cachedHash = h;
  portEXIT_CRITICAL(&hashMux);
  return h;
}

uint64_t loadHash() {
  uint64_t h;
  portENTER_CRITICAL(&hashMux);
  h = cachedHash;
  portEXIT_CRITICAL(&hashMux);
  return h;
}

// Copy multibyte beacon fields by offset. The packed layout is not aligned,
// and taking the address of a packed member warns on this toolchain.
uint16_t readU16(const proximity::SquadBeacon *pkt, size_t off) {
  uint16_t v = 0;
  memcpy(&v, reinterpret_cast<const uint8_t *>(pkt) + off, sizeof(v));
  return v;
}

void writeU16(proximity::SquadBeacon *pkt, size_t off, uint16_t v) {
  memcpy(reinterpret_cast<uint8_t *>(pkt) + off, &v, sizeof(v));
}

uint64_t readHash(const proximity::SquadBeacon *pkt) {
  uint64_t v = 0;
  memcpy(&v, reinterpret_cast<const uint8_t *>(pkt) + offsetof(proximity::SquadBeacon, accountHash), sizeof(v));
  return v;
}

void writeHash(proximity::SquadBeacon *pkt, uint64_t v) {
  memcpy(reinterpret_cast<uint8_t *>(pkt) + offsetof(proximity::SquadBeacon, accountHash), &v, sizeof(v));
}

void noteRssi(const uint8_t *mac, int8_t rssi) {
  if (!mac) return;
  int slot = -1;
  int freeSlot = -1;
  for (int i = 0; i < 8; i++) {
    if (rssiSlots[i].used && memcmp(rssiSlots[i].mac, mac, 6) == 0) {
      slot = i;
      break;
    }
    if (!rssiSlots[i].used && freeSlot < 0) freeSlot = i;
  }
  if (slot < 0) slot = freeSlot >= 0 ? freeSlot : 0;
  RssiSlot &s = rssiSlots[slot];
  s.seq++;
  memcpy(s.mac, mac, 6);
  s.rssi = rssi;
  s.used = 1;
  s.seq++;
}

int lookupRssi(const uint8_t *mac) {
  if (!mac) return -127;
  for (int i = 0; i < 8; i++) {
    uint32_t a = rssiSlots[i].seq;
    if (!rssiSlots[i].used || (a & 1u)) continue;
    uint8_t m[6];
    int8_t rssi = rssiSlots[i].rssi;
    memcpy(m, rssiSlots[i].mac, 6);
    uint32_t b = rssiSlots[i].seq;
    if (a != b || (b & 1u)) continue;
    if (memcmp(m, mac, 6) == 0) return rssi;
  }
  return -127;
}

#if ESP_IDF_VERSION_MAJOR < 5
// Arduino-ESP32 2.x (IDF 4.4) has no RSSI on the ESP-NOW recv callback.
// A management-only sniffer records vendor-action (0xD0) RSSI on the current
// STA channel. The channel is restored if the driver drifts, never hopped.
void onSniff(void *buf, wifi_promiscuous_pkt_type_t type) {
  if (type != WIFI_PKT_MGMT || !buf) return;
  const wifi_promiscuous_pkt_t *pkt = (const wifi_promiscuous_pkt_t *)buf;
  const uint8_t *frame = pkt->payload;
  if (!frame || frame[0] != 0xD0) return;
  if (pkt->rx_ctrl.sig_len < 24) return;
  noteRssi(frame + 10, (int8_t)pkt->rx_ctrl.rssi);
}
#endif

void pushRx(const uint8_t *mac, const uint8_t *data, int len, int rssi) {
  if (!rxQ || !mac || !data || len != (int)sizeof(proximity::SquadBeacon)) return;
  if (memcmp(data, "BDL1", 4) != 0) return;
  proximity::SquadBeacon beacon;
  memcpy(&beacon, data, sizeof(beacon));
  if (beacon.version != 1) return;
  uint64_t hash = loadHash();
  if (!hash || readHash(&beacon) != hash) return;
  if (haveMac && memcmp(mac, selfMac, 6) == 0) return;
  RxEvent ev{};
  memcpy(ev.mac, mac, 6);
  ev.rssi = (int8_t)rssi;
  ev.len = (uint16_t)len;
  memcpy(&ev.beacon, &beacon, sizeof(beacon));
  xQueueSend(rxQ, &ev, 0);
}

#if ESP_IDF_VERSION_MAJOR >= 5
void onNow(const esp_now_recv_info_t *info, const uint8_t *data, int len) {
  const uint8_t *mac = info ? info->src_addr : nullptr;
  int rssi = -127;
  if (info && info->rx_ctrl) rssi = info->rx_ctrl->rssi;
  pushRx(mac, data, len, rssi);
}
#else
void onNow(const uint8_t *mac, const uint8_t *data, int len) { pushRx(mac, data, len, lookupRssi(mac)); }
#endif

void shutdownRadio() {
  if (!radioUp) return;
#if ESP_IDF_VERSION_MAJOR < 5
  esp_wifi_set_promiscuous(false);
#endif
  esp_now_deinit();
  radioUp = false;
  Serial.println("esp-now squad paused");
}

void ensureRadio(uint32_t now) {
  if (config::proxRange() == 0) {
    if (radioUp) shutdownRadio();
    return;
  }
  if (WiFi.status() != WL_CONNECTED) {
    if (radioUp) shutdownRadio();
    return;
  }
  wifi_mode_t mode = WIFI_MODE_NULL;
  if (esp_wifi_get_mode(&mode) != ESP_OK) return;
  if (mode != WIFI_MODE_STA && mode != WIFI_MODE_APSTA) {
    if (radioUp) shutdownRadio();
    return;
  }
  if (radioUp && mode == radioMode) return;
  if (radioUp) shutdownRadio();
  if (now < radioRetryAt) return;

  uint8_t primary = 0;
  wifi_second_chan_t second = WIFI_SECOND_CHAN_NONE;
  esp_wifi_get_channel(&primary, &second);

  esp_err_t err = esp_now_init();
  if (err != ESP_OK && err != ESP_ERR_ESPNOW_EXIST) {
    radioRetryAt = now + 3000;
    Serial.printf("esp-now init failed: %d\n", (int)err);
    return;
  }
  esp_now_register_recv_cb(onNow);

  esp_now_peer_info_t peer{};
  memset(peer.peer_addr, 0xFF, 6);
  peer.channel = 0;
  peer.encrypt = false;
  peer.ifidx = WIFI_IF_STA;
  err = esp_now_add_peer(&peer);
  if (err != ESP_OK && err != ESP_ERR_ESPNOW_EXIST) {
    esp_now_deinit();
    radioRetryAt = now + 3000;
    Serial.printf("esp-now peer failed: %d\n", (int)err);
    return;
  }

#if ESP_IDF_VERSION_MAJOR < 5
  wifi_promiscuous_filter_t filter{};
  filter.filter_mask = WIFI_PROMIS_FILTER_MASK_MGMT;
  esp_wifi_set_promiscuous_filter(&filter);
  esp_wifi_set_promiscuous_rx_cb(onSniff);
  esp_wifi_set_promiscuous(true);
  uint8_t after = 0;
  wifi_second_chan_t secondAfter = WIFI_SECOND_CHAN_NONE;
  esp_wifi_get_channel(&after, &secondAfter);
  if (primary && after != primary) esp_wifi_set_channel(primary, second);
#endif

  WiFi.macAddress(selfMac);
  haveMac = true;
  radioUp = true;
  radioMode = mode;
  Serial.printf("esp-now squad on sta channel %u\n", primary);
}

void thresholds(int &enterDb, int &leaveDb) {
  if (config::proxRange() == 2) {
    enterDb = -76;
    leaveDb = -84;
  } else {
    enterDb = -62;
    leaveDb = -70;
  }
}

Peer *allocPeer(const uint8_t *mac) {
  Peer *freePeer = nullptr;
  Peer *stale = nullptr;
  uint32_t oldest = 0xFFFFFFFF;
  for (int i = 0; i < PEER_MAX; i++) {
    Peer &p = peers[i];
    if (p.used && memcmp(p.mac, mac, 6) == 0) return &p;
    if (!p.used && !freePeer) freePeer = &p;
    if (p.used && !p.inRange && p.lastSeenMs <= oldest) {
      oldest = p.lastSeenMs;
      stale = &p;
    }
  }
  Peer *p = freePeer ? freePeer : stale;
  if (!p) return nullptr;
  memset(p, 0, sizeof(*p));
  memcpy(p->mac, mac, 6);
  p->used = true;
  return p;
}

void ingest(const RxEvent &ev, uint32_t now) {
  if (config::proxRange() == 0 || ev.len != sizeof(proximity::SquadBeacon)) return;
  if (memcmp(ev.beacon.magic, "BDL1", 4) != 0 || ev.beacon.version != 1) return;
  uint64_t hash = loadHash();
  if (!hash || readHash(&ev.beacon) != hash) return;
  if (haveMac && memcmp(ev.mac, selfMac, 6) == 0) return;
  if (!ev.beacon.dialId[0]) return;

  Peer *p = allocPeer(ev.mac);
  if (!p) return;
  memcpy(p->dialId, ev.beacon.dialId, 19);
  p->dialId[19] = 0;
  p->activeBotIdx = ev.beacon.activeBotIdx;
  p->flags = ev.beacon.flags;
  p->carouselOffset = ev.beacon.carouselOffset;
  p->carouselSeq = readU16(&ev.beacon, offsetof(proximity::SquadBeacon, carouselSeq));
  p->mode = ev.beacon.mode;
  p->lastSeenMs = now;

  int rssi = ev.rssi;
  if (rssi < -120) rssi = lookupRssi(ev.mac);
  if (rssi > -120 && rssi < 0) {
    if (!p->haveRssi) p->rssiSmooth = rssi;
    else p->rssiSmooth = (p->rssiSmooth * 3 + rssi) / 4;
    p->haveRssi = true;
  }

  int enterDb = -62, leaveDb = -70;
  thresholds(enterDb, leaveDb);
  if (!p->inRange && p->haveRssi && p->rssiSmooth >= enterDb) p->inRange = true;
  else if (p->inRange && p->haveRssi && p->rssiSmooth < leaveDb) p->inRange = false;

  if (config::squadMode() == 1 && p->mode == 1 && p->inRange) {
    int16_t delta = (int16_t)(p->carouselSeq - carouselSeq);
    if (delta > 0) {
      carouselSeq = p->carouselSeq;
      carouselOffset = p->carouselOffset;
    }
  }
}

void rememberMac() {
  uint8_t mac[6] = {0};
  WiFi.macAddress(mac);
  bool any = false;
  for (int i = 0; i < 6; i++)
    if (mac[i]) any = true;
  if (!any) return;
  memcpy(selfMac, mac, 6);
  haveMac = true;
}

int cmpMember(const void *va, const void *vb) {
  const Member *a = (const Member *)va;
  const Member *b = (const Member *)vb;
  int c = strcmp(a->dialId, b->dialId);
  if (c) return c;
  return memcmp(a->mac, b->mac, 6);
}

int buildCluster(Member *out, int max) {
  if (max <= 0) return 0;
  int n = 0;
  if (haveMac && config::dialId()[0]) {
    Member &m = out[n++];
    memset(&m, 0, sizeof(m));
    snprintf(m.dialId, sizeof(m.dialId), "%s", config::dialId());
    memcpy(m.mac, selfMac, 6);
    m.bot = localBot;
    m.flags = localFlags;
    m.self = true;
    m.peerIndex = -1;
  }
  for (int i = 0; i < PEER_MAX && n < max; i++) {
    Peer &p = peers[i];
    if (!p.used || !p.inRange || !p.dialId[0]) continue;
    Member &m = out[n++];
    memset(&m, 0, sizeof(m));
    memcpy(m.dialId, p.dialId, sizeof(m.dialId));
    memcpy(m.mac, p.mac, 6);
    m.bot = p.activeBotIdx;
    m.flags = p.flags;
    m.self = false;
    m.peerIndex = i;
  }
  if (n > 1) qsort(out, (size_t)n, sizeof(Member), cmpMember);
  return n;
}

int selfAt(const Member *m, int n) {
  for (int i = 0; i < n; i++)
    if (m[i].self) return i;
  return -1;
}

int countInRange() {
  int n = 0;
  for (int i = 0; i < PEER_MAX; i++)
    if (peers[i].used && peers[i].inRange) n++;
  return n;
}

int pickBot(const bool *blocked, int current) {
  int n = config::enabledCount();
  if (n <= 0) return -1;
  for (int i = 0; i < n; i++) {
    int b = config::enabledAt(i);
    if (b < 0 || b >= BOT_COUNT || blocked[b]) continue;
    if (net::unread(BOTS[b].id)) return b;
  }
  int cur = 0;
  for (int i = 0; i < n; i++)
    if (config::enabledAt(i) == current) cur = i;
  for (int k = 1; k <= n; k++) {
    int b = config::enabledAt((cur + k) % n);
    if (b >= 0 && b < BOT_COUNT && !blocked[b]) return b;
  }
  return -1;
}

int enabledSlotOf(int roster) {
  int n = config::enabledCount();
  for (int i = 0; i < n; i++)
    if (config::enabledAt(i) == roster) return i;
  return -1;
}

}  // namespace

namespace proximity {

void begin() {
  if (!rxQ) rxQ = xQueueCreate(8, sizeof(RxEvent));
}

void noteFingerprint(const char *fp) {
  char tmp[20];
  memset(tmp, 0, sizeof(tmp));
  int n = 0;
  if (fp) {
    for (; n < 16 && fp[n]; n++) {
      char c = fp[n];
      bool hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
      if (!hex) {
        n = 0;
        break;
      }
      tmp[n] = (char)c;
    }
  }
  if (n != 16) tmp[0] = 0;
  else tmp[16] = 0;
  portENTER_CRITICAL(&hashMux);
  memcpy(fpBuf, tmp, sizeof(fpBuf));
  portEXIT_CRITICAL(&hashMux);
}

void setLocal(uint8_t activeBotIdx, uint8_t flags, uint16_t unreadMask) {
  localBot = activeBotIdx;
  localFlags = flags;
  localUnread = unreadMask;
}

void noteUserTurn() { holdSpreadUntil = millis() + HOLD_SPREAD_MS; }

void poke() { sendNow = true; }

void poll(uint32_t now) {
  rememberMac();
  refreshHash();
  if (config::proxRange() == 0) {
    for (int i = 0; i < PEER_MAX; i++) peers[i].inRange = false;
    prevInRange = 0;
    toastUntil = 0;
    if (radioUp) shutdownRadio();
    return;
  }
  ensureRadio(now);
  if (rxQ) {
    RxEvent ev;
    while (xQueueReceive(rxQ, &ev, 0) == pdTRUE) ingest(ev, now);
  }
  for (int i = 0; i < PEER_MAX; i++) {
    Peer &p = peers[i];
    if (!p.used) continue;
    if (now - p.lastSeenMs > SILENCE_MS) {
      p.used = false;
      p.inRange = false;
    }
  }
  int live = countInRange();
  if (live > prevInRange && live > 0) {
    Member mem[7];
    int cluster = buildCluster(mem, 7);
    toastDials = cluster < 2 ? live + 1 : cluster;
    toastUntil = now + TOAST_MS;
  }
  prevInRange = live;
}

bool carouselActive() {
  if (config::proxRange() == 0 || config::squadMode() != 1) return false;
  Member mem[7];
  return buildCluster(mem, 7) >= 2;
}

void nudgeCarousel(int detents) {
  if (!detents) return;
  int n = config::enabledCount();
  if (n <= 0) return;
  int off = ((int)carouselOffset + detents) % n;
  if (off < 0) off += n;
  carouselOffset = (uint8_t)off;
  carouselSeq++;
  sendNow = true;
}

void syncCarouselTo(int enabledIndex) {
  int n = config::enabledCount();
  if (n <= 0 || enabledIndex < 0) return;
  Member mem[7];
  int count = buildCluster(mem, 7);
  int self = selfAt(mem, count);
  if (self < 0) self = 0;
  int off = (enabledIndex - self) % n;
  if (off < 0) off += n;
  if ((int)carouselOffset == off) return;
  carouselOffset = (uint8_t)off;
  carouselSeq++;
  sendNow = true;
}

int drivenSlot(int currentEnabledSlot) {
  if (config::proxRange() == 0) return -1;
  int n = config::enabledCount();
  if (n <= 0) return -1;
  Member mem[7];
  int count = buildCluster(mem, 7);
  if (count < 2) return -1;
  int self = selfAt(mem, count);
  if (self < 0) return -1;

  if (config::squadMode() == 1) {
    int want = ((int)carouselOffset + self) % n;
    if (want < 0) want += n;
    return want == currentEnabledSlot ? -1 : want;
  }

  if (millis() < holdSpreadUntil) return -1;
  int myBot = 0;
  if (currentEnabledSlot >= 0 && currentEnabledSlot < n) myBot = config::enabledAt(currentEnabledSlot);
  bool blocked[BOT_COUNT];
  memset(blocked, 0, sizeof(blocked));
  for (int i = 0; i < self; i++) {
    if (mem[i].bot < BOT_COUNT) blocked[mem[i].bot] = true;
  }
  if (myBot >= 0 && myBot < BOT_COUNT && !blocked[myBot]) return -1;
  int neu = pickBot(blocked, myBot);
  if (neu < 0 || neu == myBot) return -1;
  int slot = enabledSlotOf(neu);
  if (slot < 0 || slot == currentEnabledSlot) return -1;
  return slot;
}

bool acceptNotify(int roster) {
  if (roster < 0 || config::proxRange() == 0) return true;
  Member mem[7];
  int n = buildCluster(mem, 7);
  if (n < 2) return true;
  int self = selfAt(mem, n);
  if (self < 0) return true;

  bool popup = localFlags & FLAG_POPUP;
  bool busy = localFlags & FLAG_BUSY;
  bool idle = !popup && !busy;
  bool showing = localBot == (uint8_t)roster;
  if (showing && idle) return true;

  bool matchPeer = false;
  int bestIdle = idle ? self : -1;
  for (int i = 0; i < n; i++) {
    if (mem[i].self) continue;
    bool peerIdle = !(mem[i].flags & FLAG_BUSY) && !(mem[i].flags & FLAG_POPUP);
    if (peerIdle && mem[i].bot == (uint8_t)roster) matchPeer = true;
    if (peerIdle && i > bestIdle) bestIdle = i;
  }
  if (matchPeer) return false;
  if (bestIdle == self) return true;
  if (bestIdle >= 0) return false;
  return true;
}

bool badge(int &cluster, int &slot1) {
  Member mem[7];
  int n = buildCluster(mem, 7);
  cluster = n < 1 ? 1 : n;
  slot1 = 1;
  int self = selfAt(mem, n);
  if (self >= 0) slot1 = self + 1;
  return config::proxRange() != 0 && cluster >= 2;
}

bool toastText(uint32_t now, char *buf, size_t n) {
  if (!buf || !n || !toastUntil || now >= toastUntil) return false;
  snprintf(buf, n, "Squad linked · %d dials", toastDials < 2 ? 2 : toastDials);
  return true;
}

int peerCount() { return countInRange(); }

bool peerAt(int index, PeerView &out) {
  int seen = 0;
  for (int i = 0; i < PEER_MAX; i++) {
    Peer &p = peers[i];
    if (!p.used || !p.inRange) continue;
    if (seen++ != index) continue;
    memset(&out, 0, sizeof(out));
    snprintf(out.dialId, sizeof(out.dialId), "%s", p.dialId);
    if (p.activeBotIdx < BOT_COUNT) snprintf(out.botName, sizeof(out.botName), "%s", BOTS[p.activeBotIdx].name);
    else snprintf(out.botName, sizeof(out.botName), "Bot");
    int rssi = p.haveRssi ? p.rssiSmooth : -127;
    if (rssi < -127) rssi = -127;
    if (rssi > 0) rssi = 0;
    out.rssi = (int8_t)rssi;
    return true;
  }
  return false;
}

bool accountFromRelay() { return config::accountKey()[0] == 0 && loadHash() != 0; }

void beacon(uint32_t now) {
  if (config::proxRange() == 0 || !radioUp) return;
  uint64_t hash = refreshHash();
  if (!hash) return;
  if (!sendNow && now - lastBeaconMs < BEACON_MS) return;
  if (sendNow && lastBeaconMs && now - lastBeaconMs < 40) return;

  SquadBeacon pkt{};
  memcpy(pkt.magic, "BDL1", 4);
  pkt.version = 1;
  writeHash(&pkt, hash);
  snprintf(pkt.dialId, sizeof(pkt.dialId), "%s", config::dialId());
  pkt.activeBotIdx = localBot;
  pkt.carouselOffset = carouselOffset;
  writeU16(&pkt, offsetof(SquadBeacon, carouselSeq), carouselSeq);
  pkt.mode = (uint8_t)(config::squadMode() ? 1 : 0);
  pkt.flags = localFlags;
  writeU16(&pkt, offsetof(SquadBeacon, unreadMask), localUnread);

  uint8_t bcast[6];
  memset(bcast, 0xFF, sizeof(bcast));
  esp_now_send(bcast, (const uint8_t *)&pkt, sizeof(pkt));
  lastBeaconMs = now;
  sendNow = false;
}

}  // namespace proximity
