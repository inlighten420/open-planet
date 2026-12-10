# The road work relay

Players who said yes to sharing send a place's road work here; the relay checks it and puts it on
[open-planet-roads](https://github.com/inlighten420/open-planet-roads), where every game downloads it. The relay holds the
GitHub key, so the game never carries one. It runs free on Cloudflare Workers (100,000 requests a day).

`worker.js` is the whole relay; `wrangler.toml` its settings (the store repo, and at most 10 uploads a minute from one
address).

## Putting it online (once)

1. **A GitHub key that can only add files to the store.** github.com > your picture > Settings > Developer settings >
   Personal access tokens > Fine-grained tokens > Generate new token.
   - Name: `open-planet-relay`. Expiration: 1 year (a reminder to make a new one).
   - Repository access: Only select repositories > `open-planet-roads`.
   - Permissions > Repository permissions > Contents: **Read and write**. Nothing else.
   - Generate, and copy the key (it is shown once).
2. **Sign in to Cloudflare from this PC**, in a command prompt in this folder (`Tools\relay`):
   `npx wrangler login` (a browser page asks you to allow it).
3. **Give the relay the key** (it is kept secret by Cloudflare, never in a file):
   `npx wrangler secret put GITHUB_TOKEN`, then paste the key.
4. **Put it online:** `npx wrangler deploy`. It prints the relay's address, like
   `https://open-planet-relay.<your name>.workers.dev`.
5. **Tell the game:** in `Godot/shared_roads.gd`, `const RELAY := "https://open-planet-relay.<your name>.workers.dev/upload"`.

Online since 2026-12-10 at `https://open-planet-relay.inlighten.workers.dev` (account workers.dev name: `inlighten`).
To put a changed `worker.js` online: `npx wrangler deploy` in this folder.

Check it: opening the address in a browser says "Open-Planet road work relay".

## Testing it without Cloudflare

`node` runs `worker.js` itself with GitHub stood in for (see the test in the session notes of 2026-12-03); the game's
`--sharedroads --relay=<url>` sends to any address, so a small local receiver can stand in for the relay.
