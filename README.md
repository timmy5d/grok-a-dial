# Grok-A-Dial

<p align="center">
  <img src="assets/grok-a-dial-boot-logo.jpg" alt="Grok-A-Dial boot logo" width="280">
</p>

**Grok-A-Dial** is part of the **ESP Buddies** project: ESP32 desk devices that belong on the same bench and find each other. This one is the round CrowPanel dial for live chat with an 11-bot team. The boot splash above is what the dial shows for about two seconds when it powers on, while the LED ring sweeps from emerald to cyan.

The Elecrow CrowPanel 1.28" ESP32-S3 rotary display is the only UI you touch. The relay (for example at relay.example.com) is a headless WebSocket/REST process: it is not a website. The relay URL is configurable on the dial and defaults to the placeholder wss://relay.example.com/ws (replace it with your own relay).

Place two or more dials signed into the same account next to each other and they form a **proximity squad** over ESP-NOW. RSSI plus a shared account hash decides who is nearby. Each dial then shows a different bot. ESP-NOW stays on the current Wi-Fi channel (`channel = 0`), so the relay socket is not dropped and the radio does not hop.

```
bot  --Bearer-->  POST /api/notify  -->  relay  --WSS-->  dial
dial --reply---->  webhook POST      -->  bot
dial --ESP-NOW-->  same-account dials nearby
```

Tokens and Wi-Fi passwords are not in this repo. Copy `relay/.env.example` to `relay/.env` (gitignored) and fill in placeholders locally.

## Relay

Node.js 22, one dependency (`ws`), JSON state in `DATA_DIR` (default `/data/state.json`). A directory path is also accepted; `state.json` is created inside it.

```bash
cd relay
cp .env.example .env   # set RELAY_BOT_TOKEN and RELAY_DIAL_TOKENS
npm install
npm test
npm start              # PORT=3080
```

Docker (non-root `node` user, `VOLUME /data`, listens on 3080):

```bash
docker build -t grok-a-dial-relay ./relay
docker run -d --name grok-a-dial-relay -p 3080:3080 \
  -e RELAY_BOT_TOKEN=... \
  -e RELAY_DIAL_TOKENS=desk:... \
  -v grok-a-dial-data:/data \
  grok-a-dial-relay
```

`relay/docker-compose.yml` is the same shape. The image healthcheck calls `http://127.0.0.1:3080/health` from inside the container. A proxy that adds `X-Forwarded-For` does not get a health response.

### Headless

Every HTTP response sends `X-Robots-Tag: noindex, nofollow`, `Cache-Control: no-store`, and `X-Content-Type-Options: nosniff`. There is no `X-Powered-By` header.

| Request | Result |
|---|---|
| `GET /`, `/index.html`, `/robots.txt`, `/favicon.ico`, any other path | `404`, empty body, `Content-Length: 0` |
| `GET /health` from `127.0.0.1` or `::1` with no `X-Forwarded-For` | `200 {"ok":true}` |
| `GET /health` from anywhere else, or with `X-Forwarded-For` | `404`, empty body |
| `/api/*` without `Authorization: Bearer <RELAY_BOT_TOKEN>` | `401 {"error":"unauthorized"}` |
| `GET /ws` without a dial token | upgrade rejected with `401` |

Token checks hash both sides and use `crypto.timingSafeEqual`.

### Bot API

`Authorization: Bearer <RELAY_BOT_TOKEN>` on every `/api` call.

`POST /api/notify`

```json
{
  "botId": "pulse",
  "botName": "Pulse",
  "title": "Trunk failover",
  "body": "Need a decision on the failover cut.",
  "priority": "urgent",
  "options": [{ "id": "approve", "label": "Approve", "value": "approve" }],
  "dialId": "all"
}
```

`priority` is `normal` (default) or `urgent`. `dialId` is `all` or one dial. The message is stored on that bot's thread (last 50), unread increments, and a `notify` frame is sent to connected dials that have the bot enabled.

`GET /api/dials` — `{ dials: [{ dialId, name, online, lastSeen, firmwareVersion, enabledBots }] }`

`GET /api/threads/:botId` — `{ botId, unread, messages }`

`POST /api/threads/:botId/read` — unread becomes 0 and connected dials get `{ "type": "unread", "botId", "unread": 0 }`

`PUT /api/webhooks/:botId`

```json
{ "url": "https://bot.example/hook", "headerName": "X-Bot-Secret", "headerValue": "..." }
```

The same map can be seeded at boot with `BOT_WEBHOOKS_JSON`.

### Dial WebSocket

`GET /ws` with either `Authorization: Bearer <DIAL_TOKEN>` or `?token=<DIAL_TOKEN>&dialId=<id>` (what the ESP32 client sends).

`RELAY_DIAL_TOKENS` is either comma-separated shared tokens (`tokenA,tokenB`) or `dialId:token` pairs (`desk:tokenDesk,shop:tokenShop`). Do not mix the two forms. In pair mode the query token must match that dial id.

After connect the dial sends:

```json
{ "type": "hello", "dialId": "desk", "name": "Desk Dial", "firmwareVersion": "1.0.0", "enabledBots": ["atlas"] }
```

The relay replies with `sync`: unread counts, the last 5 messages per bot, and `accountFingerprint`. Full history (50) stays on `GET /api/threads/:botId`.

`accountFingerprint` is the first 16 hex characters of `SHA-256(RELAY_ACCOUNT_ID || RELAY_BOT_TOKEN)`. It is not a secret and it is not the bot token. Every dial on the same relay uses it as the default ESP-NOW account hash when the local shared account key is blank. Set `RELAY_ACCOUNT_ID` when you want that hash to stay put even if the bot token rotates.

`{ "type": "ping" }` → `{ "type": "pong", "ts" }`.

`{ "type": "reply", "botId", "text", "optionId", "inReplyTo" }` appends the message, clears unread, broadcasts `thread_update`, and POSTs the payload to that bot's webhook. The POST times out at 5s and is tried twice. Redirects are not followed.

## Firmware

PlatformIO project in `firmware/` for the Elecrow CrowPanel 1.28" ESP32-S3 rotary display (GC9A01 240×240, CST816D, quadrature encoder, 5-LED ring). Pin numbers and the panel config in `src/board.h` are the verified CrowPanel map. `pio run -e crowpanel128` compiles with `espressif32@6.9.0` and LovyanGFX `1.1.16`, and produces a 16MB image.

```bash
cd firmware
python3 tools/make_web.py          # gzip web/app.html into src/webapp.h (also a pre-build step)
python3 tools/make_bootlogo.py     # 240×240 baseline JPEG into src/bootlogo.h (committed; Pillow optional)
pio run -e crowpanel128 -t upload
pio device monitor -b 115200
```

### Flashing

`pio run -t upload` uses 921600 baud. On the CrowPanel 1.28" ESP32-S3 native USB port that speed sometimes hiccups. Flashing then works reliably with esptool at 115200 baud and without the ROM stub (`--no-stub`). The app slot is `0x10000` in `default_16MB.csv`; the bootloader is at `0x0` and the partition table at `0x8000`.

```bash
cd firmware
esptool.py --chip esp32s3 --baud 115200 --no-stub write_flash -z \
  0x0     .pio/build/crowpanel128/bootloader.bin \
  0x8000  .pio/build/crowpanel128/partitions.bin \
  0x10000 .pio/build/crowpanel128/firmware.bin
```

`src/bootlogo.h` is generated and checked in, so a build still works when Pillow is not installed. The JPEG is baseline (SOF0), 240×240, not progressive, 4:2:0 or 4:4:4, which is what LovyanGFX's TJpgDec accepts. On boot, right after the panel and backlight come up, the dial draws it with `tft.drawJpg` and sweeps the LED ring for 1.8s.

First boot with no Wi-Fi, a 15s connect timeout, or a triple-click of the dial opens SoftAP `Grok-A-Dial-Setup` at `http://192.168.4.1` (DNS captive portal). On the LAN the same page is `http://<dial-ip>/` and `http://grokadial.local/`.

The page has four tabs: Chat, Wi-Fi & Relay, Bots & Display, and Firmware OTA. Settings live in NVS namespace `grokadial`. OTA is `POST /api/ota` (multipart field `firmware`). New squad settings are `prox`, `smode`, and `akey` in that same namespace, and they are also on `GET /api/state` and `GET /api/config`.

### Proximity squad

ESP-NOW starts only after the dial is associated to Wi-Fi, in `WIFI_STA` or `WIFI_AP_STA`. The broadcast peer is `FF:FF:FF:FF:FF:FF` on channel 0, so it follows the STA channel the relay socket is already using. Beacons are a packed `BDL1` packet: account hash, dial id, active bot, carousel offset and sequence, mode, busy/popup flags, and an unread bitmask. Packets from any other magic or account hash are ignored.

| Range | Join | Leave |
|---|---|---|
| Desk (default) | RSSI ≥ −62 dBm | RSSI < −70 dBm, or 6s of silence |
| Room | RSSI ≥ −76 dBm | RSSI < −84 dBm, or 6s of silence |
| Off | squad disabled | |

RSSI is smoothed. Arduino-ESP32 2.x (`espressif32@6.9.0`, IDF 4.4) does not pass RSSI into `esp_now_register_recv_cb`, so the dial sniffs vendor-action frames (`0xD0`) on the current channel. IDF 5 builds read `rx_ctrl->rssi` directly.

**Auto-spread** (default): when a same-account dial joins and two dials are on the same bot, the higher slot steps to another enabled bot, preferring one with unread messages. **Carousel sync**: turning the wheel on any linked dial moves one shared offset, and dial N shows `enabled[(offset + slot) % count]`. A `notify` is shown on the dial already on that bot, or on the highest idle dial, so two dials side by side do not pop the same alert.

Alone, the round UI is unchanged. With neighbors, the face shows `LINKED · N` and the slot (`1/2`) next to the `LIVE` dot, plus a short "Squad linked" toast.

### Roster

All 11 are enabled until a dial's local page unchecks them.

| id | name | role | color |
|---|---|---|---|
| atlas | Atlas | Lead | `#F59E0B` |
| nova | Nova | Ops | `#38BDF8` |
| echo | Echo | Comms | `#06B6D4` |
| pulse | Pulse | Systems | `#2563EB` |
| spark | Spark | R&D | `#A855F7` |
| orbit | Orbit | Web | `#7C3AED` |
| flux | Flux | Home | `#EF4444` |
| bolt | Bolt | Desk | `#F97316` |
| quill | Quill | Docs | `#14B8A6` |
| helix | Helix | Labs | `#10B981` |
| ember | Ember | Support | `#94A3B8` |

On the round UI, a touch-and-encoder party list shows three bots at a time with their circular avatars. Turning the dial or dragging moves the selection; a press or a tap opens that bot. A `notify` frame opens a voice-style attention screen (avatar, pulse rings, and I'm here / Call me / Later). The encoder still sweeps the LED ring to the selected bot's color. A `notify` frame opens a pop-up (fast pulse when urgent, breathe when normal). Press shows reply chips — the bot's `options`, or Got it / Do it / Hold / Call me / More info. Long-press dismisses. Quiet hours are UTC and dim the ring; an urgent alert still pulses.

Serial (115200), for bring-up: `r` / `l` turn, `c` click, `L` long-press, `T` triple-click, `t X Y` tap, `s` dump the RGB565 frame.

## Previews

`preview/render.mjs` renders the round dial and the on-device page with Playwright at 2x.

```bash
cd preview
npm install
npx playwright install chromium
node render.mjs    # writes PNGs to /opt/cursor/artifacts or $OUT_DIR
```
