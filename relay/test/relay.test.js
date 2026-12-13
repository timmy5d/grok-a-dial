import assert from "node:assert/strict";
import { createHash } from "node:crypto";
import http from "node:http";
import { mkdtempSync } from "node:fs";
import { tmpdir } from "node:os";
import path from "node:path";
import { once } from "node:events";
import test from "node:test";
import { WebSocket } from "ws";
import { accountFingerprint, createServer, isLoopbackRequest } from "../src/server.js";

const BOT = "bot-secret";
const DIAL = "dial-secret";

function testEnv() {
  const dir = mkdtempSync(path.join(tmpdir(), "grok-a-dial-"));
  return {
    DATA_DIR: path.join(dir, "state.json"),
    RELAY_BOT_TOKEN: BOT,
    RELAY_DIAL_TOKENS: `desk:${DIAL}`,
    BOT_WEBHOOKS_JSON: "",
    PORT: "0",
  };
}

async function boot(env = testEnv()) {
  const { server } = await createServer(env);
  await new Promise((resolve) => server.listen(0, "127.0.0.1", resolve));
  const port = server.address().port;
  return {
    server,
    base: `http://127.0.0.1:${port}`,
    async close() {
      await new Promise((resolve, reject) => server.close((err) => (err ? reject(err) : resolve())));
    },
  };
}

async function bodyOf(res) {
  const buf = Buffer.from(await res.arrayBuffer());
  return buf;
}

test("loopback detection rejects proxies and non-local addresses", () => {
  assert.equal(isLoopbackRequest({ headers: {}, socket: { remoteAddress: "127.0.0.1" } }), true);
  assert.equal(isLoopbackRequest({ headers: {}, socket: { remoteAddress: "::1" } }), true);
  assert.equal(isLoopbackRequest({ headers: {}, socket: { remoteAddress: "::ffff:127.0.0.1" } }), true);
  assert.equal(
    isLoopbackRequest({ headers: { "x-forwarded-for": "203.0.113.5" }, socket: { remoteAddress: "127.0.0.1" } }),
    false,
  );
  assert.equal(isLoopbackRequest({ headers: {}, socket: { remoteAddress: "198.51.100.3" } }), false);
});

test("unknown paths and proxied health are empty 404s with robots headers", async () => {
  const app = await boot();
  try {
    const paths = ["/", "/index.html", "/robots.txt", "/favicon.ico", "/unknown", "/docs"];
    for (const p of paths) {
      const res = await fetch(app.base + p);
      const buf = await bodyOf(res);
      assert.equal(res.status, 404, p);
      assert.equal(buf.length, 0, p);
      assert.equal(res.headers.get("content-length"), "0", p);
      assert.equal(res.headers.get("x-robots-tag"), "noindex, nofollow", p);
      assert.equal(res.headers.get("cache-control"), "no-store", p);
      assert.equal(res.headers.get("x-content-type-options"), "nosniff", p);
      assert.equal(res.headers.get("x-powered-by"), null, p);
      assert.equal(res.headers.get("content-type"), null, p);
    }

    const proxied = await fetch(app.base + "/health", { headers: { "X-Forwarded-For": "203.0.113.9" } });
    const proxiedBody = await bodyOf(proxied);
    assert.equal(proxied.status, 404);
    assert.equal(proxiedBody.length, 0);
    assert.equal(proxied.headers.get("content-length"), "0");
    assert.equal(proxied.headers.get("x-robots-tag"), "noindex, nofollow");
    assert.equal(proxied.headers.get("x-powered-by"), null);

    const health = await fetch(app.base + "/health");
    assert.equal(health.status, 200);
    assert.deepEqual(await health.json(), { ok: true });
    assert.equal(health.headers.get("x-robots-tag"), "noindex, nofollow");
    assert.equal(health.headers.get("cache-control"), "no-store");
    assert.equal(health.headers.get("x-content-type-options"), "nosniff");
    assert.equal(health.headers.get("x-powered-by"), null);
  } finally {
    await app.close();
  }
});

test("unauthenticated API and websocket reject with 401", async () => {
  const app = await boot();
  try {
    const notify = await fetch(app.base + "/api/notify", {
      method: "POST",
      headers: { "content-type": "application/json" },
      body: JSON.stringify({ botId: "atlas", title: "Hi", body: "There" }),
    });
    assert.equal(notify.status, 401);
    assert.deepEqual(await notify.json(), { error: "unauthorized" });
    assert.equal(notify.headers.get("x-robots-tag"), "noindex, nofollow");
    assert.equal(notify.headers.get("x-powered-by"), null);

    const bad = await fetch(app.base + "/api/dials", {
      headers: { authorization: "Bearer not-the-token" },
    });
    assert.equal(bad.status, 401);
    assert.deepEqual(await bad.json(), { error: "unauthorized" });

    const missing = await fetch(app.base + "/api/dials");
    assert.equal(missing.status, 401);

    const wsRejected = await new Promise((resolve, reject) => {
      const ws = new WebSocket(app.base.replace("http", "ws") + "/ws");
      const timer = setTimeout(() => reject(new Error("ws 401 timeout")), 3000);
      ws.on("unexpected-response", (_req, res) => {
        clearTimeout(timer);
        assert.equal(res.statusCode, 401);
        res.resume();
        resolve();
      });
      ws.on("open", () => {
        clearTimeout(timer);
        reject(new Error("websocket should not open"));
      });
      ws.on("error", () => {});
    });
    assert.equal(wsRejected, undefined);

    const badQuery = await new Promise((resolve, reject) => {
      const ws = new WebSocket(app.base.replace("http", "ws") + "/ws?token=nope&dialId=desk");
      const timer = setTimeout(() => reject(new Error("ws query 401 timeout")), 3000);
      ws.on("unexpected-response", (_req, res) => {
        clearTimeout(timer);
        assert.equal(res.statusCode, 401);
        res.resume();
        resolve("rejected");
      });
      ws.on("open", () => {
        clearTimeout(timer);
        reject(new Error("bad query token opened"));
      });
      ws.on("error", () => {});
    });
    assert.equal(badQuery, "rejected");
  } finally {
    await app.close();
  }
});

test("notify reaches a live dial and a reply updates the thread and webhook", async () => {
  const app = await boot();
  const hits = [];
  const hook = http.createServer((req, res) => {
    const chunks = [];
    req.on("data", (c) => chunks.push(c));
    req.on("end", () => {
      hits.push({
        headers: req.headers,
        body: JSON.parse(Buffer.concat(chunks).toString("utf8") || "{}"),
      });
      res.writeHead(204);
      res.end();
    });
  });
  await new Promise((resolve) => hook.listen(0, "127.0.0.1", resolve));
  const hookPort = hook.address().port;

  let ws;
  try {
    const put = await fetch(app.base + "/api/webhooks/pulse", {
      method: "PUT",
      headers: { authorization: `Bearer ${BOT}`, "content-type": "application/json" },
      body: JSON.stringify({
        url: `http://127.0.0.1:${hookPort}/hook`,
        headerName: "X-Bot-Secret",
        headerValue: "s3cr3t",
      }),
    });
    assert.equal(put.status, 200);

    ws = new WebSocket(
      `${app.base.replace("http", "ws")}/ws?token=${encodeURIComponent(DIAL)}&dialId=desk`,
    );
    await once(ws, "open");

    const upgrade = await new Promise((resolve, reject) => {
      const req = http.request({
        host: "127.0.0.1",
        port: new URL(app.base).port,
        path: `/ws?token=${encodeURIComponent(DIAL)}&dialId=desk`,
        headers: {
          Connection: "Upgrade",
          Upgrade: "websocket",
          "Sec-WebSocket-Version": "13",
          "Sec-WebSocket-Key": Buffer.from("grokadial-key-12").toString("base64"),
        },
      });
      req.on("upgrade", (res, socket) => {
        resolve(res.headers);
        socket.destroy();
      });
      req.on("response", (res) => {
        res.resume();
        reject(new Error(`expected upgrade, got ${res.statusCode}`));
      });
      req.on("error", reject);
      req.end();
    });
    assert.equal(upgrade["x-robots-tag"], "noindex, nofollow");
    assert.equal(upgrade["cache-control"], "no-store");
    assert.equal(upgrade["x-content-type-options"], "nosniff");
    assert.equal(upgrade["x-powered-by"], undefined);

    ws.send(JSON.stringify({
      type: "hello",
      dialId: "desk",
      name: "Desk",
      firmwareVersion: "1.0.0",
      enabledBots: ["pulse", "nova"],
    }));
    const sync = JSON.parse((await once(ws, "message"))[0].toString());
    assert.equal(sync.type, "sync");
    assert.ok(Array.isArray(sync.bots));

    const notifyFrame = once(ws, "message");
    const notifyRes = await fetch(app.base + "/api/notify", {
      method: "POST",
      headers: { authorization: `Bearer ${BOT}`, "content-type": "application/json" },
      body: JSON.stringify({
        botId: "pulse",
        botName: "Pulse",
        title: "Trunk failover",
        body: "Need a decision on the failover cut.",
        priority: "urgent",
        options: [
          { id: "approve", label: "Approve", value: "approve" },
          { id: "hold", label: "Hold", value: "hold" },
        ],
        dialId: "desk",
        voicePrompt: "Hey there, I need you—are you there?",
        preferVoice: true,
      }),
    });
    assert.equal(notifyRes.status, 200);
    const notifyBody = await notifyRes.json();
    assert.equal(notifyBody.ok, true);
    assert.equal(notifyBody.unread, 1);
    assert.equal(notifyRes.headers.get("x-robots-tag"), "noindex, nofollow");

    const frame = JSON.parse((await notifyFrame)[0].toString());
    assert.equal(frame.type, "notify");
    assert.equal(frame.botId, "pulse");
    assert.equal(frame.botName, "Pulse");
    assert.equal(frame.title, "Trunk failover");
    assert.equal(frame.priority, "urgent");
    assert.equal(frame.unread, 1);
    assert.equal(frame.options[0].label, "Approve");
    assert.equal(frame.voicePrompt, "Hey there, I need you—are you there?");
    assert.equal(frame.preferVoice, true);

    const updateFrame = once(ws, "message");
    ws.send(JSON.stringify({
      type: "reply",
      botId: "pulse",
      text: "Approve",
      optionId: "approve",
      inReplyTo: frame.id,
    }));
    const update = JSON.parse((await updateFrame)[0].toString());
    assert.equal(update.type, "thread_update");
    assert.equal(update.botId, "pulse");
    assert.equal(update.unread, 0);
    assert.equal(update.message.text, "Approve");
    assert.equal(update.message.from, "user");

    const deadline = Date.now() + 3000;
    while (hits.length === 0 && Date.now() < deadline) {
      await new Promise((r) => setTimeout(r, 20));
    }
    assert.equal(hits.length, 1);
    assert.equal(hits[0].headers["x-bot-secret"], "s3cr3t");
    assert.equal(hits[0].body.type, "reply");
    assert.equal(hits[0].body.botId, "pulse");
    assert.equal(hits[0].body.text, "Approve");
    assert.equal(hits[0].body.optionId, "approve");
    assert.equal(hits[0].body.dialId, "desk");

    const thread = await fetch(app.base + "/api/threads/pulse", {
      headers: { authorization: `Bearer ${BOT}` },
    });
    assert.equal(thread.status, 200);
    const threadBody = await thread.json();
    assert.equal(threadBody.unread, 0);
    assert.equal(threadBody.messages.length, 2);
    assert.equal(threadBody.messages[0].title, "Trunk failover");
    assert.equal(threadBody.messages[1].text, "Approve");

    const dials = await fetch(app.base + "/api/dials", {
      headers: { authorization: `Bearer ${BOT}` },
    });
    const dialsBody = await dials.json();
    assert.equal(dialsBody.dials.length, 1);
    assert.equal(dialsBody.dials[0].dialId, "desk");
    assert.equal(dialsBody.dials[0].online, true);
    assert.equal(dialsBody.dials[0].firmwareVersion, "1.0.0");
    assert.deepEqual(dialsBody.dials[0].enabledBots, ["pulse", "nova"]);
    assert.ok(dialsBody.dials[0].lastSeen);
  } finally {
    if (ws) ws.close();
    hook.close();
    await app.close();
  }
});

test("sync account fingerprint is stable and never the bot token", async () => {
  const shared = "esp-buddies";
  const expected = createHash("sha256").update(shared).digest("hex").slice(0, 16);
  const envA = testEnv();
  envA.RELAY_ACCOUNT_ID = shared;
  envA.RELAY_BOT_TOKEN = "token-a-not-sent";
  const envB = testEnv();
  envB.RELAY_ACCOUNT_ID = shared;
  envB.RELAY_BOT_TOKEN = "token-b-not-sent";
  assert.equal(accountFingerprint(envA), expected);
  assert.equal(accountFingerprint(envB), expected);
  assert.equal(accountFingerprint(testEnv()), createHash("sha256").update(BOT).digest("hex").slice(0, 16));
  assert.equal(accountFingerprint({ RELAY_ACCOUNT_ID: "  ", RELAY_BOT_TOKEN: "" }), "");
  assert.equal(expected.length, 16);
  assert.match(expected, /^[0-9a-f]{16}$/);

  const app = await boot(envA);
  let ws;
  try {
    ws = new WebSocket(`${app.base.replace("http", "ws")}/ws?token=${encodeURIComponent(DIAL)}&dialId=desk`);
    await once(ws, "open");
    ws.send(JSON.stringify({
      type: "hello",
      dialId: "desk",
      name: "Desk",
      firmwareVersion: "1.0.0",
      enabledBots: ["atlas"],
    }));
    const sync = JSON.parse((await once(ws, "message"))[0].toString());
    assert.equal(sync.type, "sync");
    assert.equal(sync.accountFingerprint, expected);
    const raw = JSON.stringify(sync);
    assert.equal(raw.includes("token-a-not-sent"), false);
    assert.equal(raw.includes(shared), false);
    assert.equal(raw.includes(BOT), false);

    const home = await fetch(app.base + "/");
    const body = await bodyOf(home);
    assert.equal(home.status, 404);
    assert.equal(body.length, 0);
    assert.equal(home.headers.get("x-robots-tag"), "noindex, nofollow");
  } finally {
    if (ws) ws.close();
    await app.close();
  }
});
