#pragma once
#include <stddef.h>
#include <stdint.h>

// ESP-NOW proximity squad. Dials on the same account hash pair by RSSI.
// The beacon stays packed and under 48 bytes. Multibyte fields are not
// naturally aligned; copy them with memcpy (see proximity.cpp).

namespace proximity {

constexpr uint8_t FLAG_BUSY = 0x01;
constexpr uint8_t FLAG_POPUP = 0x02;

struct __attribute__((packed)) SquadBeacon {
  char magic[4];
  uint8_t version;
  uint64_t accountHash;
  char dialId[20];
  uint8_t activeBotIdx;
  uint8_t carouselOffset;
  uint16_t carouselSeq;
  uint8_t mode;
  uint8_t flags;
  uint16_t unreadMask;
};

static_assert(sizeof(SquadBeacon) <= 48, "squad beacon must stay inside a small ESP-NOW payload");
static_assert(sizeof(SquadBeacon) >= 40, "squad beacon is missing a field");

void begin();
void poll(uint32_t now);
void beacon(uint32_t now);

void noteFingerprint(const char *hex);
void setLocal(uint8_t activeBotIdx, uint8_t flags, uint16_t unreadMask);
void noteUserTurn();
void poke();

bool carouselActive();
void nudgeCarousel(int detents);
void syncCarouselTo(int enabledIndex);
int drivenSlot(int currentEnabledSlot);

bool acceptNotify(int rosterIndex);
bool badge(int &cluster, int &slot1);
bool toastText(uint32_t now, char *buf, size_t n);

struct PeerView {
  char dialId[20];
  char botName[24];
  int8_t rssi;
};

int peerCount();
bool peerAt(int index, PeerView &out);
bool accountFromRelay();

}  // namespace proximity
