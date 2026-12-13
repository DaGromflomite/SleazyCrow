// Sleazy Crow flash counter — a tiny Cloudflare Worker.
//
// A drop-in for the free Abacus counter the flasher uses by default: it answers the same URL
// shapes, so switching the page to this Worker is just pointing COUNTER_BASE at it. Responses
// carry BOTH {value} and {count} so either client works. All CORS-open (it is a public counter):
//   read      GET  /get[/...]  or  /count  or  /   -> { "value": N, "count": N }
//   increment GET/POST /hit[/...] or /flash         -> { "value": N, "count": N }
// Any namespace/key path segments (e.g. /get/ns/key, Abacus-style) are accepted and ignored —
// this Worker holds a single counter.
//
// Storage is a single key in a Workers KV namespace bound as COUNTER (see wrangler.toml).
// KV is eventually consistent, so two flashes in the same instant could very occasionally
// count as one — irrelevant at flash volumes, and it keeps deployment to a single free KV
// namespace with no Durable Objects.
//
// NOTE: a public increment endpoint can be hit by anyone (CORS does not stop a script that
// is not a browser). That is acceptable for a vanity flash counter; do not use this value
// for anything that matters. It cannot affect the flasher — it is a separate service.

const KEY = "flashes";

const CORS = {
  "Access-Control-Allow-Origin": "*",
  "Access-Control-Allow-Methods": "GET, POST, OPTIONS",
  "Access-Control-Allow-Headers": "Content-Type",
  "Cache-Control": "no-store",
};

function json(n) {
  return new Response(JSON.stringify({ value: n, count: n }), {
    headers: { "Content-Type": "application/json", ...CORS },
  });
}

export default {
  async fetch(request, env) {
    if (request.method === "OPTIONS") {
      return new Response(null, { headers: CORS });
    }
    const path = new URL(request.url).pathname;
    const isHit = /\/(hit|flash)(\/|$)/.test(path);
    const isGet = /\/(get|count)(\/|$)/.test(path) || path === "/";

    try {
      if (isHit) {
        const current = parseInt((await env.COUNTER.get(KEY)) || "0", 10) || 0;
        const next = current + 1;
        await env.COUNTER.put(KEY, String(next));
        return json(next);
      }
      if (isGet) {
        const current = parseInt((await env.COUNTER.get(KEY)) || "0", 10) || 0;
        return json(current);
      }
    } catch (e) {
      // Never fail in a way the page cares about; report 0 so the page just hides the number.
      return json(0);
    }
    return new Response("Not found", { status: 404, headers: CORS });
  },
};
