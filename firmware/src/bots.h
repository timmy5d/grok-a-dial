#pragma once
#include <stdint.h>
#include <string.h>

// Preloaded roster. All 11 are enabled on a dial until the local page filters them.
struct Bot {
  const char *id;
  const char *name;
  const char *role;
  const char *mono;
  uint32_t color;
};

constexpr Bot BOTS[] = {
    {"atlas", "Atlas", "Lead", "A", 0xF59E0B},
    {"nova", "Nova", "Ops", "N", 0x38BDF8},
    {"echo", "Echo", "Comms", "E", 0x06B6D4},
    {"pulse", "Pulse", "Systems", "P", 0x2563EB},
    {"spark", "Spark", "R&D", "Sp", 0xA855F7},
    {"orbit", "Orbit", "Web", "O", 0x7C3AED},
    {"flux", "Flux", "Home", "F", 0xEF4444},
    {"bolt", "Bolt", "Desk", "B", 0xF97316},
    {"quill", "Quill", "Docs", "Q", 0x14B8A6},
    {"helix", "Helix", "Labs", "H", 0x10B981},
    {"ember", "Ember", "Support", "Em", 0x94A3B8},
};

constexpr int BOT_COUNT = sizeof(BOTS) / sizeof(BOTS[0]);

inline int botIndex(const char *id) {
  if (!id) return -1;
  for (int i = 0; i < BOT_COUNT; i++)
    if (strcmp(id, BOTS[i].id) == 0) return i;
  return -1;
}
