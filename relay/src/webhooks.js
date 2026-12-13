const TIMEOUT_MS = 5000;

/**
 * POST a reply payload to a bot webhook. Tries once, then retries once.
 * Redirects are not followed. Returns true when a 2xx response arrives.
 */
export async function deliverWebhook(hook, payload) {
  if (!hook || typeof hook.url !== "string" || !hook.url) return false;
  const body = JSON.stringify(payload);
  for (let attempt = 0; attempt < 2; attempt++) {
    const ctrl = new AbortController();
    const timer = setTimeout(() => ctrl.abort(), TIMEOUT_MS);
    try {
      const headers = {
        "content-type": "application/json",
        "user-agent": "grok-a-dial-relay",
      };
      if (hook.headerName && hook.headerValue) headers[hook.headerName] = hook.headerValue;
      const res = await fetch(hook.url, {
        method: "POST",
        headers,
        body,
        signal: ctrl.signal,
        redirect: "manual",
      });
      await res.body?.cancel().catch(() => {});
      if (res.status >= 200 && res.status < 300) return true;
    } catch (err) {
      if (attempt === 1) console.error("webhook failed:", err?.message || err);
    } finally {
      clearTimeout(timer);
    }
  }
  return false;
}
