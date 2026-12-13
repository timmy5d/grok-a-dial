import http from "node:http";
import { WebSocketServer } from "ws";
import { createHash, randomUUID } from "node:crypto";
import { authorizeBot, authorizeDial, parseDialTokens } from "./auth.js";
import { createStore, resolveStateFile, MAX_MESSAGES } from "./store.js";
import { deliverWebhook } from "./webhooks.js";

/** Non-secret id shared by every dial on this relay. Never the raw bot token. */
export function accountFingerprint(env = process.env) {
  const accountId = typeof env.RELAY_ACCOUNT_ID === "string" ? env.RELAY_ACCOUNT_ID.trim() : "";
  const token = typeof env.RELAY_BOT_TOKEN === "string" ? env.RELAY_BOT_TOKEN : "";
  const material = accountId || token;
  if (!material) return "";
  return createHash("sha256").update(material, "utf8").digest("hex").slice(0, 16);
}

const SECURITY = {
  "X-Robots-Tag": "noindex, nofollow",
  "Cache-Control": "no-store",
  "X-Content-Type-Options": "nosniff",
};

const BOT_ID_RE = /^[A-Za-z0-9_-]{1,40}$/;
const SYNC_KEEP = 5;
const SYNC_TEXT = 140;

function clip(value, max) {
  if (typeof value !== "string") return "";
  return value.length > max ? value.slice(0, max) : value;
}

function sendEmpty(res, code) {
  res.removeHeader("X-Powered-By");
  res.writeHead(code, { ...SECURITY, "Content-Length": "0" });
  res.end();
}

function sendJson(res, code, obj) {
  const body = JSON.stringify(obj);
  res.removeHeader("X-Powered-By");
  res.writeHead(code, {
    ...SECURITY,
    "Content-Type": "application/json; charset=utf-8",
    "Content-Length": Buffer.byteLength(body),
  });
  res.end(body);
}

function readBody(req, limit = 65536) {
  return new Promise((resolve, reject) => {
    const chunks = [];
    let size = 0;
    req.on("data", (chunk) => {
      size += chunk.length;
      if (size > limit) {
        reject(Object.assign(new Error("too large"), { status: 413 }));
        req.destroy();
        return;
      }
      chunks.push(chunk);
    });
    req.on("end", () => resolve(Buffer.concat(chunks).toString("utf8")));
    req.on("error", reject);
  });
}

/** Loopback health is only for a direct local check, never a proxied one. */
export function isLoopbackRequest(req) {
  if (req.headers["x-forwarded-for"] !== undefined) return false;
  const ip = req.socket?.remoteAddress || "";
  return ip === "127.0.0.1" || ip === "::1" || ip === "::ffff:127.0.0.1";
}

function validWebhookUrl(value) {
  try {
    const url = new URL(value);
    return url.protocol === "http:" || url.protocol === "https:";
  } catch {
    return false;
  }
}

function sanitizeOptions(raw) {
  if (!Array.isArray(raw)) return [];
  const out = [];
  for (const item of raw) {
    if (!item || typeof item !== "object") continue;
    const id = clip(item.id, 32);
    const label = clip(item.label, 32);
    if (!id || !label) continue;
    out.push({ id, label, value: clip(item.value, 64) || label });
    if (out.length >= 6) break;
  }
  return out;
}

function sanitizeHook(body) {
  if (!body || typeof body !== "object") return null;
  const url = typeof body.url === "string" ? body.url.trim() : "";
  if (!validWebhookUrl(url)) return null;
  let headerName = typeof body.headerName === "string" ? body.headerName.trim() : "";
  let headerValue = typeof body.headerValue === "string" ? body.headerValue : "";
  if (headerName && !/^[A-Za-z0-9-]{1,40}$/.test(headerName)) return null;
  if (/[\r\n]/.test(headerValue)) return null;
  headerValue = clip(headerValue, 200);
  if (!headerName) headerValue = "";
  return { url, headerName, headerValue };
}

function publicMessage(msg) {
  return {
    id: msg.id,
    ts: msg.ts,
    from: msg.from,
    botId: msg.botId,
    botName: msg.botName || "",
    title: msg.title || "",
    body: msg.body || "",
    text: msg.text || "",
    priority: msg.priority || "normal",
    options: msg.options || [],
    optionId: msg.optionId || "",
    inReplyTo: msg.inReplyTo || "",
    dialId: msg.dialId || "",
  };
}

function syncMessage(msg) {
  const copy = publicMessage(msg);
  copy.body = clip(copy.body, SYNC_TEXT);
  copy.text = clip(copy.text, SYNC_TEXT);
  copy.title = clip(copy.title, 80);
  return copy;
}

function loadSeedFrom(env) {
  const raw = env.BOT_WEBHOOKS_JSON;
  if (!raw || !String(raw).trim()) return null;
  try {
    const parsed = JSON.parse(raw);
    return parsed && typeof parsed === "object" ? parsed : null;
  } catch (err) {
    console.error("BOT_WEBHOOKS_JSON ignored:", err.message);
    return null;
  }
}

function rejectUpgrade(socket, code) {
  const is401 = code === 401;
  const body = is401 ? '{"error":"unauthorized"}' : "";
  const reason = is401 ? "Unauthorized" : "Not Found";
  const lines = [
    `HTTP/1.1 ${code} ${reason}`,
    "X-Robots-Tag: noindex, nofollow",
    "Cache-Control: no-store",
    "X-Content-Type-Options: nosniff",
  ];
  if (is401) lines.push("Content-Type: application/json; charset=utf-8");
  lines.push(`Content-Length: ${Buffer.byteLength(body)}`);
  lines.push("Connection: close", "", body);
  try {
    socket.write(lines.join("\r\n"));
  } catch {
    /* socket already gone */
  }
  socket.destroy();
}

function armUpgradeHeaders(socket) {
  const orig = socket.write;
  let first = true;
  socket.write = function (chunk, ...args) {
    if (first) {
      first = false;
      const patch = (text) => {
        if (!text.startsWith("HTTP/1.1 101") || text.includes("X-Robots-Tag")) return text;
        return text.replace(
          "\r\n\r\n",
          "\r\nX-Robots-Tag: noindex, nofollow\r\nCache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\n\r\n",
        );
      };
      if (typeof chunk === "string") chunk = patch(chunk);
      else if (Buffer.isBuffer(chunk)) {
        const text = chunk.toString("utf8");
        const next = patch(text);
        if (next !== text) chunk = Buffer.from(next);
      }
    }
    return orig.call(socket, chunk, ...args);
  };
}

export async function createServer(env = process.env) {
  const botToken = env.RELAY_BOT_TOKEN || "";
  const dialTokens = parseDialTokens(env.RELAY_DIAL_TOKENS || "");
  const file = resolveStateFile(env.DATA_DIR);
  const store = createStore(file, loadSeedFrom(env));

  const sessions = new Set();

  function send(ws, obj) {
    if (ws.readyState === 1) ws.send(JSON.stringify(obj));
  }

  function touch(session) {
    session.lastSeen = new Date().toISOString();
    if (session.dialId && store.state.dials[session.dialId]) {
      store.state.dials[session.dialId].lastSeen = session.lastSeen;
      store.save();
    }
  }

  function matchingSessions(botId, dialId) {
    const want = !dialId || dialId === "all" ? null : dialId;
    const out = [];
    for (const session of sessions) {
      if (session.ws.readyState !== 1) continue;
      if (!session.dialId) continue;
      if (want && session.dialId !== want) continue;
      if (Array.isArray(session.enabledBots) && !session.enabledBots.includes(botId)) continue;
      out.push(session);
    }
    return out;
  }

  function broadcast(botId, dialId, obj) {
    for (const session of matchingSessions(botId, dialId)) send(session.ws, obj);
  }

  function broadcastAll(obj, botId) {
    for (const session of sessions) {
      if (session.ws.readyState !== 1 || !session.dialId) continue;
      if (botId && Array.isArray(session.enabledBots) && !session.enabledBots.includes(botId)) continue;
      send(session.ws, obj);
    }
  }

  function rememberDial(session, { dialId, name, firmwareVersion, enabledBots }) {
    const prev = store.state.dials[dialId] || {};
    store.state.dials[dialId] = {
      dialId,
      name: name || prev.name || dialId,
      firmwareVersion: firmwareVersion || prev.firmwareVersion || "",
      enabledBots: enabledBots || prev.enabledBots || [],
      lastSeen: new Date().toISOString(),
    };
    store.save();
  }

  function buildSync(enabledBots) {
    const ids = new Set(Object.keys(store.state.threads));
    if (Array.isArray(enabledBots)) for (const id of enabledBots) ids.add(id);
    const bots = [];
    for (const botId of ids) {
      if (!BOT_ID_RE.test(botId)) continue;
      const thread = store.state.threads[botId];
      const messages = thread?.messages || [];
      bots.push({
        botId,
        unread: thread?.unread || 0,
        messages: messages.slice(-SYNC_KEEP).map(syncMessage),
      });
    }
    return { type: "sync", accountFingerprint: accountFingerprint(env), bots };
  }

  const server = http.createServer(async (req, res) => {
    let url;
    try {
      url = new URL(req.url || "/", "http://localhost");
    } catch {
      sendEmpty(res, 400);
      return;
    }
    const path = url.pathname;

    if (path === "/health" && req.method === "GET") {
      if (!isLoopbackRequest(req)) {
        sendEmpty(res, 404);
        return;
      }
      sendJson(res, 200, { ok: true });
      return;
    }

    if (path.startsWith("/api/")) {
      if (!authorizeBot(req, botToken)) {
        sendJson(res, 401, { error: "unauthorized" });
        return;
      }
      try {
        const handled = await routeApi(req, res, path);
        if (!handled) sendEmpty(res, 404);
      } catch (err) {
        if (err.status === 413) sendJson(res, 413, { error: "too_large" });
        else {
          console.error(err);
          sendJson(res, 500, { error: "internal" });
        }
      }
      return;
    }

    sendEmpty(res, 404);
  });

  async function routeApi(req, res, path) {
    if (path === "/api/notify" && req.method === "POST") {
      const raw = await readBody(req);
      let body;
      try {
        body = raw ? JSON.parse(raw) : null;
      } catch {
        sendJson(res, 400, { error: "bad_request" });
        return true;
      }
      const botId = clip(body?.botId, 40);
      const title = clip(body?.title, 120);
      const text = clip(body?.body, 2000);
      if (!BOT_ID_RE.test(botId) || !title || !text) {
        sendJson(res, 400, { error: "bad_request" });
        return true;
      }
      const priority = body.priority === "urgent" ? "urgent" : "normal";
      const dialId = typeof body.dialId === "string" && body.dialId.trim() ? clip(body.dialId.trim(), 40) : "all";
      const message = {
        id: randomUUID(),
        ts: Date.now(),
        from: "bot",
        botId,
        botName: clip(body.botName, 40),
        title,
        body: text,
        text: "",
        priority,
        options: sanitizeOptions(body.options),
        optionId: "",
        inReplyTo: "",
        dialId: dialId === "all" ? "" : dialId,
        voicePrompt: clip(body.voicePrompt, 160),
        preferVoice: body.preferVoice === true,
      };
      const thread = store.thread(botId);
      thread.messages.push(message);
      if (thread.messages.length > MAX_MESSAGES) {
        thread.messages.splice(0, thread.messages.length - MAX_MESSAGES);
      }
      thread.unread = Math.min(999, (thread.unread || 0) + 1);
      store.save();
      const frame = {
        type: "notify",
        id: message.id,
        ts: message.ts,
        botId,
        botName: message.botName,
        title,
        body: text,
        priority,
        options: message.options,
        unread: thread.unread,
        voicePrompt: message.voicePrompt || "",
        preferVoice: message.preferVoice === true,
        message: publicMessage(message),
      };
      broadcast(botId, dialId, frame);
      sendJson(res, 200, { ok: true, id: message.id, unread: thread.unread });
      return true;
    }

    if (path === "/api/dials" && req.method === "GET") {
      const online = new Map();
      for (const session of sessions) {
        if (session.dialId && session.ws.readyState === 1) online.set(session.dialId, session);
      }
      const dials = Object.values(store.state.dials).map((d) => {
        const live = online.get(d.dialId);
        return {
          dialId: d.dialId,
          name: live?.name || d.name || d.dialId,
          online: Boolean(live),
          lastSeen: live?.lastSeen || d.lastSeen || null,
          firmwareVersion: live?.firmwareVersion || d.firmwareVersion || "",
          enabledBots: live?.enabledBots || d.enabledBots || [],
        };
      });
      dials.sort((a, b) => a.dialId.localeCompare(b.dialId));
      sendJson(res, 200, { dials });
      return true;
    }

    const threadMatch = /^\/api\/threads\/([^/]+)$/.exec(path);
    if (threadMatch && req.method === "GET") {
      const botId = decodeURIComponent(threadMatch[1]);
      if (!BOT_ID_RE.test(botId)) {
        sendEmpty(res, 404);
        return true;
      }
      const thread = store.state.threads[botId] || { unread: 0, messages: [] };
      sendJson(res, 200, {
        botId,
        unread: thread.unread || 0,
        messages: (thread.messages || []).map(publicMessage),
      });
      return true;
    }

    const readMatch = /^\/api\/threads\/([^/]+)\/read$/.exec(path);
    if (readMatch && req.method === "POST") {
      const botId = decodeURIComponent(readMatch[1]);
      if (!BOT_ID_RE.test(botId)) {
        sendEmpty(res, 404);
        return true;
      }
      const thread = store.thread(botId);
      thread.unread = 0;
      store.save();
      broadcastAll({ type: "unread", botId, unread: 0 }, botId);
      sendJson(res, 200, { ok: true, botId, unread: 0 });
      return true;
    }

    const hookMatch = /^\/api\/webhooks\/([^/]+)$/.exec(path);
    if (hookMatch && req.method === "PUT") {
      const botId = decodeURIComponent(hookMatch[1]);
      if (!BOT_ID_RE.test(botId)) {
        sendJson(res, 400, { error: "bad_request" });
        return true;
      }
      const raw = await readBody(req);
      let body;
      try {
        body = raw ? JSON.parse(raw) : null;
      } catch {
        sendJson(res, 400, { error: "bad_request" });
        return true;
      }
      const hook = sanitizeHook(body);
      if (!hook) {
        sendJson(res, 400, { error: "bad_request" });
        return true;
      }
      store.state.webhooks[botId] = hook;
      store.save();
      sendJson(res, 200, { ok: true, botId });
      return true;
    }

    return false;
  }

  const wss = new WebSocketServer({ noServer: true, perMessageDeflate: false, maxPayload: 16384 });

  server.on("upgrade", (req, socket, head) => {
    let url;
    try {
      url = new URL(req.url || "/", "http://localhost");
    } catch {
      rejectUpgrade(socket, 404);
      return;
    }
    if (url.pathname !== "/ws") {
      rejectUpgrade(socket, 404);
      return;
    }
    const auth = authorizeDial(req, dialTokens);
    if (!auth) {
      rejectUpgrade(socket, 401);
      return;
    }
    armUpgradeHeaders(socket);
    wss.handleUpgrade(req, socket, head, (ws) => {
      const session = {
        ws,
        dialId: auth.locked ? auth.dialId : null,
        locked: auth.locked,
        name: "",
        firmwareVersion: "",
        enabledBots: null,
        lastSeen: new Date().toISOString(),
      };
      if (auth.dialId && !auth.locked) session.dialId = auth.dialId;
      if (auth.locked && auth.dialId) session.dialId = auth.dialId;
      sessions.add(session);
      ws.on("message", (data, isBinary) => {
        if (isBinary) return;
        const text = data.toString("utf8");
        if (text.length > 8192) return;
        let msg;
        try {
          msg = JSON.parse(text);
        } catch {
          return;
        }
        if (!msg || typeof msg !== "object") return;
        handleFrame(session, msg);
      });
      ws.on("close", () => {
        sessions.delete(session);
        if (session.dialId && store.state.dials[session.dialId]) {
          store.state.dials[session.dialId].lastSeen = new Date().toISOString();
          store.save();
        }
      });
      ws.on("error", () => {});
    });
  });

  function handleFrame(session, msg) {
    if (msg.type === "ping") {
      touch(session);
      send(session.ws, { type: "pong", ts: Date.now() });
      return;
    }
    if (msg.type === "hello") {
      let dialId = clip(msg.dialId, 40);
      if (session.locked && session.dialId) dialId = session.dialId;
      if (!dialId || !/^[A-Za-z0-9_-]{1,40}$/.test(dialId)) {
        send(session.ws, { type: "error", error: "bad_request" });
        return;
      }
      session.dialId = dialId;
      session.name = clip(msg.name, 40) || dialId;
      session.firmwareVersion = clip(msg.firmwareVersion, 24);
      session.enabledBots = Array.isArray(msg.enabledBots)
        ? msg.enabledBots.map((id) => clip(id, 40)).filter((id) => BOT_ID_RE.test(id)).slice(0, 32)
        : [];
      session.lastSeen = new Date().toISOString();
      rememberDial(session, session);
      send(session.ws, buildSync(session.enabledBots));
      return;
    }
    if (msg.type === "reply") {
      if (!session.dialId) {
        send(session.ws, { type: "error", error: "hello_required" });
        return;
      }
      const botId = clip(msg.botId, 40);
      const text = clip(msg.text, 500);
      if (!BOT_ID_RE.test(botId) || !text) {
        send(session.ws, { type: "error", error: "bad_request" });
        return;
      }
      const message = {
        id: randomUUID(),
        ts: Date.now(),
        from: "user",
        botId,
        botName: "",
        title: "",
        body: "",
        text,
        priority: "normal",
        options: [],
        optionId: clip(msg.optionId, 32),
        inReplyTo: clip(msg.inReplyTo, 64),
        dialId: session.dialId,
      };
      const thread = store.thread(botId);
      thread.messages.push(message);
      if (thread.messages.length > MAX_MESSAGES) {
        thread.messages.splice(0, thread.messages.length - MAX_MESSAGES);
      }
      thread.unread = 0;
      store.save();
      touch(session);
      const frame = {
        type: "thread_update",
        botId,
        unread: 0,
        message: publicMessage(message),
      };
      broadcastAll(frame, botId);
      const hook = store.state.webhooks[botId];
      if (hook?.url) {
        const payload = {
          type: "reply",
          botId,
          text,
          optionId: message.optionId,
          inReplyTo: message.inReplyTo,
          dialId: session.dialId,
          ts: message.ts,
          messageId: message.id,
        };
        deliverWebhook(hook, payload).catch((err) => console.error("webhook:", err.message));
      }
    }
  }

  return { server, store, sessions };
}

export function start(env = process.env) {
  return new Promise((resolve, reject) => {
    createServer(env)
      .then(({ server }) => {
        const port = Number(env.PORT || 3080);
        const host = env.HOST || "0.0.0.0";
        server.listen(port, host, () => {
          console.log(`grok-a-dial relay listening on ${host}:${port} (headless)`);
          resolve(server);
        });
        server.on("error", reject);
      })
      .catch(reject);
  });
}
