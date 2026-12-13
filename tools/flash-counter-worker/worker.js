// Sleazy Crow flash counter — a tiny Cloudflare Worker.
//
// Two endpoints, both CORS-open (it is a public counter):
//   GET  /count  -> { "count": N }                 read the running total
//   POST /flash  -> { "count": N }                 add one, return the new total
//   GET  /       -> { "count": N }                 same as /count (handy to eyeball)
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

function json(count) {
  return new Response(JSON.stringify({ count }), {
    headers: { "Content-Type": "application/json", ...CORS },
  });
}

export default {
  async fetch(request, env) {
    if (request.method === "OPTIONS") {
      return new Response(null, { headers: CORS });
    }
    const url = new URL(request.url);
    const path = url.pathname.replace(/\/+$/, "") || "/";

    try {
      if (request.method === "POST" && path === "/flash") {
        const current = parseInt((await env.COUNTER.get(KEY)) || "0", 10) || 0;
        const next = current + 1;
        await env.COUNTER.put(KEY, String(next));
        return json(next);
      }
      if (request.method === "GET" && (path === "/count" || path === "/")) {
        const current = parseInt((await env.COUNTER.get(KEY)) || "0", 10) || 0;
        return json(current);
      }
    } catch (e) {
      // Never 500 in a way the page cares about; report 0 so the page just hides the number.
      return json(0);
    }
    return new Response("Not found", { status: 404, headers: CORS });
  },
};
