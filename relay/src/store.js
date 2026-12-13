import { mkdirSync, readFileSync, renameSync, writeFileSync, existsSync } from "node:fs";
import { dirname, join } from "node:path";

export const MAX_MESSAGES = 50;

export function resolveStateFile(raw) {
  const value = raw && String(raw).trim() ? String(raw).trim() : "/data/state.json";
  if (value.endsWith(".json")) return value;
  return join(value, "state.json");
}

function emptyState() {
  return { version: 1, dials: {}, threads: {}, webhooks: {} };
}

export function createStore(file, seedWebhooks) {
  const state = emptyState();
  if (existsSync(file)) {
    try {
      const parsed = JSON.parse(readFileSync(file, "utf8"));
      if (parsed && typeof parsed === "object") {
        state.dials = parsed.dials && typeof parsed.dials === "object" ? parsed.dials : {};
        state.threads = parsed.threads && typeof parsed.threads === "object" ? parsed.threads : {};
        state.webhooks = parsed.webhooks && typeof parsed.webhooks === "object" ? parsed.webhooks : {};
      }
    } catch (err) {
      console.error("state file unreadable, starting empty:", err.message);
    }
  }

  let dirty = false;
  if (seedWebhooks && typeof seedWebhooks === "object") {
    for (const [botId, hook] of Object.entries(seedWebhooks)) {
      if (!hook || typeof hook.url !== "string") continue;
      state.webhooks[botId] = {
        url: hook.url,
        headerName: typeof hook.headerName === "string" ? hook.headerName : "",
        headerValue: typeof hook.headerValue === "string" ? hook.headerValue : "",
      };
      dirty = true;
    }
  }
  if (dirty) persist();

  function persist() {
    mkdirSync(dirname(file), { recursive: true });
    const tmp = `${file}.tmp`;
    writeFileSync(tmp, JSON.stringify(state));
    renameSync(tmp, file);
  }

  return {
    file,
    state,
    save: persist,
    thread(botId) {
      if (!state.threads[botId]) state.threads[botId] = { unread: 0, messages: [] };
      const t = state.threads[botId];
      if (!Array.isArray(t.messages)) t.messages = [];
      if (typeof t.unread !== "number") t.unread = 0;
      return t;
    },
  };
}
