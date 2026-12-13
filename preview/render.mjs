import fs from "node:fs";
import http from "node:http";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { chromium } from "playwright";

const here = path.dirname(fileURLToPath(import.meta.url));
const root = path.resolve(here, "..");
const outDir = process.env.OUT_DIR || "/opt/cursor/artifacts";
fs.mkdirSync(outDir, { recursive: true });

const mock = {
  fw: "1.0.0",
  wifi: { connected: true, ssid: "MyWiFi", ip: "203.0.113.50", rssi: -46 },
  relay: { connected: true, url: "wss://relay.example.com/ws" },
  ap: { on: false, ssid: "Grok-A-Dial-Setup", ip: "192.168.4.1" },
  proximity: {
    range: "desk",
    mode: "auto",
    accountKey: "",
    accountFromRelay: true,
    slot: 1,
    cluster: 2,
    peers: [{ dialId: "desk-dial-2", rssi: -48, botName: "Nova", botId: "nova" }],
  },
  dial: {
    id: "desk",
    name: "Desk Dial",
    token: "desk-dial-token",
    brightness: 82,
    ledBrightness: 46,
    reverse: false,
    quietEnabled: true,
    quietStart: 22,
    quietEnd: 7,
  },
  bots: [
    ["atlas", "Atlas", "Lead", "#F59E0B", true, 0],
    ["nova", "Nova", "Ops", "#38BDF8", true, 2],
    ["echo", "Echo", "Comms", "#06B6D4", true, 0],
    ["pulse", "Pulse", "Systems", "#2563EB", true, 1],
    ["spark", "Spark", "R&D", "#A855F7", true, 0],
    ["orbit", "Orbit", "Web", "#7C3AED", true, 0],
    ["flux", "Flux", "Home", "#EF4444", true, 0],
    ["bolt", "Bolt", "Desk", "#F97316", true, 0],
    ["quill", "Quill", "Docs", "#14B8A6", true, 0],
    ["helix", "Helix", "Labs", "#10B981", true, 0],
    ["ember", "Ember", "Support", "#94A3B8", true, 0],
  ].map(([id, name, role, color, enabled, unread]) => ({ id, name, role, color, enabled, unread })),
  messages: [
    {
      botId: "nova",
      from: "bot",
      title: "Ship the relay",
      body: "Keep the relay headless. No homepage, no banner, no index.",
      text: "",
      ts: 1765580000,
    },
    {
      botId: "nova",
      from: "user",
      title: "",
      body: "",
      text: "Understood. Bots only.",
      ts: 1765580300,
    },
    {
      botId: "nova",
      from: "bot",
      title: "Dial is the product",
      body: "The round UI should feel like a desk tool you can use without your phone.",
      text: "",
      ts: 1765580600,
    },
  ],
};

const html = fs.readFileSync(path.join(root, "firmware/web/app.html"));
const server = http.createServer((req, res) => {
  if ((req.url || "").startsWith("/api/state")) {
    res.writeHead(200, { "content-type": "application/json", "cache-control": "no-store" });
    res.end(JSON.stringify(mock));
    return;
  }
  res.writeHead(200, { "content-type": "text/html; charset=utf-8" });
  res.end(html);
});
await new Promise((resolve) => server.listen(0, "127.0.0.1", resolve));
const port = server.address().port;

const browser = await chromium.launch();
try {
  const dial = await browser.newContext({
    deviceScaleFactor: 2,
    viewport: { width: 680, height: 680 },
  });
  const page = await dial.newPage();
  await page.goto("file://" + path.join(here, "dials.html"));
  await page.waitForSelector("#wheel[data-ready='1']");
  const shots = [
    ["wheel", "dial-wheel.png"],
    ["popup", "dial-popup.png"],
    ["chat", "dial-chat-replies.png"],
    ["setup", "dial-setup-ap.png"],
  ];
  for (const [id, name] of shots) {
    await page.locator("#" + id).screenshot({ path: path.join(outDir, name), type: "png" });
  }
  await dial.close();

  const web = await browser.newContext({
    deviceScaleFactor: 2,
    viewport: { width: 1280, height: 900 },
  });
  const app = await web.newPage();
  await app.goto(`http://127.0.0.1:${port}/`);
  await app.waitForSelector("body[data-ready='1']");
  await app.waitForSelector("#botName");
  await app.screenshot({ path: path.join(outDir, "local-web-ui.png"), type: "png" });
  await web.close();

  const squadCtx = await browser.newContext({
    deviceScaleFactor: 2,
    viewport: { width: 1360, height: 780 },
  });
  const squad = await squadCtx.newPage();
  await squad.goto("file://" + path.join(here, "squad.html"));
  await squad.waitForSelector("#squad[data-ready='1']");
  await squad.waitForFunction(() => {
    const img = document.querySelector(".brand img");
    return img && img.complete && img.naturalWidth > 0;
  });
  await squad.locator("#squad").screenshot({ path: path.join(outDir, "dial-proximity-squad.png"), type: "png" });
  await squadCtx.close();

  const botsCtx = await browser.newContext({
    deviceScaleFactor: 2,
    viewport: { width: 1440, height: 1240 },
  });
  const bots = await botsCtx.newPage();
  await bots.goto(`http://127.0.0.1:${port}/`);
  await bots.waitForSelector("body[data-ready='1']");
  await bots.click("nav button[data-tab='bots']");
  await bots.waitForSelector("#squadCard");
  await bots.waitForSelector("text=desk-dial-2");
  await bots.screenshot({ path: path.join(outDir, "local-web-proximity.png"), type: "png" });
  await botsCtx.close();
} finally {
  await browser.close();
  server.close();
}

for (const name of [
  "dial-wheel.png",
  "dial-popup.png",
  "dial-chat-replies.png",
  "dial-setup-ap.png",
  "local-web-ui.png",
  "dial-proximity-squad.png",
  "local-web-proximity.png",
]) {
  const file = path.join(outDir, name);
  const size = fs.statSync(file).size;
  console.log(`${file} ${size}`);
}
