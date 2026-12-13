# Sleazy Crow flash counter (Cloudflare Worker) — OPTIONAL self-hosted backend

A tiny public counter for "how many times the firmware has been flashed from the web flasher."
It is a **separate service** — it cannot affect the flasher. The flasher only ever makes a
fire-and-forget `fetch()` to it, wrapped so that if this service is down, slow, or never
deployed, flashing behaves exactly as before.

> **The live flasher currently uses the free [Abacus](https://abacus.jasoncameron.dev) counter**
> (no account needed), configured in `tools/sleazy.py` (`COUNTER_BASE`/`COUNTER_NS`/`COUNTER_KEY`,
> or env `SLEAZY_COUNTER_BASE`/`_NS`/`_KEY`). This Worker is here if you'd rather own the backend
> on your Cloudflare account. To switch to it: deploy it (below), then set
> `SLEAZY_COUNTER_BASE=https://<your-worker>.workers.dev`, `SLEAZY_COUNTER_NS` and `_KEY` to any
> values (the Worker ignores ns/key — its paths are `/get` and `/count` style), **or** just change
> the two URLs the page reads. The page already accepts both `{value}` (Abacus) and `{count}`
> (this Worker) response shapes. Then re-render/redeploy the flasher page.

## What it counts

The flasher page sends one `POST /flash` each time a visitor **activates an Install button**
(starts a flash). That is "flashes started", which is the only signal a web page can see —
esp-web-tools does not expose a reliable "finished" event to the page. Treat the number as
"flashes started from the web flasher", a floor on real device flashes.

## Deploy (one time, ~5 minutes, needs your Cloudflare account)

You run these — they touch *your Cloudflare account*, not the flasher.

```bash
cd tools/flash-counter-worker
npm install -g wrangler        # if you don't have it
wrangler login                 # opens the browser, log into your Cloudflare account

# 1. Create the KV namespace that stores the single counter key:
wrangler kv namespace create COUNTER
#    -> prints something like:  id = "abc123..."   Copy that id.

# 2. Paste that id into wrangler.toml (replace PASTE_KV_NAMESPACE_ID_HERE).

# 3. Deploy:
wrangler deploy
#    -> prints the Worker URL, e.g.  https://sleazy-flash-counter.<your-subdomain>.workers.dev
```

### Check it works

```bash
curl -s https://sleazy-flash-counter.<your-subdomain>.workers.dev/count
#   {"count":0}
curl -s -X POST https://sleazy-flash-counter.<your-subdomain>.workers.dev/flash
#   {"count":1}
```

## Then tell me the Worker URL

Give me the `https://....workers.dev` URL. I will:
1. set it as `COUNTER_URL` in `tools/sleazy.py`,
2. inject the (already-prepared) counter snippet into the live gh-pages page — **only**
   `index.html`, nothing else — and verify the live flasher still loads and flashes,
3. confirm a real flash bumps the number.

Until that URL is set, `COUNTER_URL` stays empty and the counter code on the page does
nothing at all (no network calls, no display) — so there is zero risk to the flasher in the
meantime.

## Reset / seed the count (optional)

To start from a number other than 0 (e.g. to fold in the ~47 GitHub firmware downloads):

```bash
wrangler kv key put --binding COUNTER flashes 47
# or by namespace id:  wrangler kv key put --namespace-id <id> flashes 47
```
