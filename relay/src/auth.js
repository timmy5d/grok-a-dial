import { createHash, timingSafeEqual } from "node:crypto";

function digest(value) {
  return createHash("sha256").update(String(value), "utf8").digest();
}

/** Constant-time string compare. Hashes first so lengths cannot throw or leak. */
export function safeEqual(a, b) {
  return timingSafeEqual(digest(a), digest(b));
}

/** True when `presented` matches any candidate. Always hashes every candidate. */
export function safeAny(presented, list) {
  const items = list.length ? list : ["\0"];
  const got = digest(presented.length > 0 && presented.length <= 256 ? presented : "\0");
  let ok = false;
  for (const item of items) {
    const match = timingSafeEqual(got, digest(item));
    ok = match || ok;
  }
  return list.length > 0 && presented.length > 0 && presented.length <= 256 && ok;
}

export function bearerToken(req) {
  const header = req.headers.authorization || "";
  const match = /^Bearer ([^\s]+)$/.exec(header);
  return match ? match[1] : "";
}

/**
 * RELAY_DIAL_TOKENS is either `tokenA,tokenB` or `dialId:token,dialId:token`.
 * Pair mode is used only when every entry contains a colon.
 */
export function parseDialTokens(raw) {
  const parts = String(raw || "")
    .split(",")
    .map((s) => s.trim())
    .filter(Boolean);
  const pairs = new Map();
  if (parts.length > 0 && parts.every((p) => p.includes(":"))) {
    for (const part of parts) {
      const i = part.indexOf(":");
      const id = part.slice(0, i).trim();
      const token = part.slice(i + 1).trim();
      if (id && token) pairs.set(id, token);
    }
    return { mode: "pairs", pairs, list: [...pairs.values()] };
  }
  return { mode: "list", pairs, list: parts };
}

export function authorizeBot(req, botToken) {
  const presented = bearerToken(req);
  if (!botToken || !presented) return false;
  return safeEqual(presented, botToken);
}

/**
 * Dial websocket auth.
 * Query form (?token=&dialId=) is what ESP32 clients send.
 * Header form is Authorization: Bearer <DIAL_TOKEN>.
 * Returns { dialId } where dialId is locked for pair tokens, or null when the
 * hello frame is allowed to name the dial (shared-token list).
 */
export function authorizeDial(req, tokens) {
  let url;
  try {
    url = new URL(req.url || "/", "http://localhost");
  } catch {
    return null;
  }
  const qToken = url.searchParams.get("token");
  const qDial = url.searchParams.get("dialId");

    if (qToken != null && qToken !== "") {
      if (!qDial) return null;
      if (tokens.mode === "pairs") {
        const expected = tokens.pairs.get(qDial);
        const matches = safeEqual(qToken, expected ?? "\0");
        if (expected == null || !matches) return null;
        return { dialId: qDial, locked: true };
      }
    if (!safeAny(qToken, tokens.list)) return null;
    return { dialId: qDial, locked: false };
  }

  const header = bearerToken(req);
  if (!header) return null;
  if (tokens.mode === "pairs") {
    let matched = null;
    const got = digest(header.length > 0 && header.length <= 256 ? header : "\0");
    for (const [id, token] of tokens.pairs) {
      const match = timingSafeEqual(got, digest(token));
      if (match) matched = id;
    }
    if (!matched || header.length === 0 || header.length > 256) return null;
    return { dialId: matched, locked: true };
  }
  if (!safeAny(header, tokens.list)) return null;
  return { dialId: null, locked: false };
}
