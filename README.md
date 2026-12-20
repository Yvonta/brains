# Brains

Brains is Yvonta's **clone client**: the mind of one clone. One
Brains process hosts exactly **one clone**; it logs in to Axon as a
normal participant (hello with the clone's own `apikey + userid`),
receives human speech **as text** from Axon, and answers **as
text**. Axon owns all speech conversion (STT/TTS, shared per
hearing set); Brains never sends or receives audio in the normal
path, runs no inbound server, and keeps the clone's history
locally (later step). Scaling is many processes — a clone can
have one copy per world or reality, each its own process.

**This is build step 3: clone data, local memory, metering.**
Step 1 (the skeleton) proved clone-as-participant in the text
path: the clone joins Axon, sends movement intent, receives
text, and answers a final text from a human. Step 2 made the
answer real: with `cortexbaseurl` set, a worker thread asks
the LLM on Cortex (Ollama) with the clone's persona and the
session's recent turns, and the reply streams back sentence by
sentence — each sentence one type 1 package — followed by
endstream. Axon's barge-in signal aborts a running generation;
a failed LLM route answers one fallback sentence instead of
silence. With no Cortex configured, the step-1 canned sentence
(`replytext`) is still the answer, unchanged.

Step 3 gives the clone its own data. With `memorykey` set,
after the welcome Brains fetches its clone record from the
Yvonta API, checks the maintainer balance, and opens its
local memory: a standalone MariaDB with one database per
clone (`clone<cloneid>`) holding the Brains datamodel's
twelve tables, all personal content as AES-256-GCM payloads
under the `memorykey` (a key canary in the `state` table is
verified before anything else — no memory or a wrong key
means **no conversation**, no plaintext fallback). The last
~10 history turns are loaded as the prompt history; every
completed turn is appended to `history` (encrypted) and the
speaker is upserted in `persons`. Every delivered LLM reply
is metered: a usage report (stage `llm`, units = Ollama's
`prompt_eval_count + eval_count`) is persisted in the
`outbox` table first, then sent to the API by a retrying
sender until the API acks it — the API's `requestid`
uniqueness makes a resend free of double debit. At a zero
balance the clone delivers one graceful line (`graceline`)
and then stays present but quiet. With `memorykey` empty,
none of this exists and the clone runs exactly as step 2.
See `BUILDLOG.md` for the build/test record, including how a
"final" text is recognised on the wire the built Axon
actually speaks.

## Build

Dependencies (Debian/Ubuntu packages): `libwebsockets-dev`,
`libcjson-dev`, `libcurl4-openssl-dev`, `libmariadb-dev`,
`libssl-dev`, a C11 compiler, CMake ≥ 3.16.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

The build uses `-Wall -Wextra`; zero warnings is the bar.
For a sanitizer build: add `-DBRAINS_ASAN=ON`.

## Run

Configuration works the same way as the Yvonta API's and Axon's:
built-in defaults first, then a `key=value` config file, then
`BRAINS_<KEY>` environment variables on top — see
`brains.conf.example`. Minimum:

```sh
cp brains.conf.example brains.conf   # fill in apikey + userid
chmod 600 brains.conf
./build/brains --config brains.conf
```

(Without `--config`, `BRAINS_CONFIG` and then a plain
`brains.conf` in the working directory are tried. Empty or
missing credentials refuse to start: empty credentials mean do
not connect.)

`apikey` is the maintainer Api-Token; `userid` is this clone's
own long login token issued by the Yvonta API for the clone's
user row — not the numeric user id. Neither value is ever
logged. On SIGINT/SIGTERM the clone sends a bye package and
leaves cleanly; a refused hello is never retried in a loop.

For the LLM, set `cortexbaseurl` + `cortexapikey` (the same
key Axon uses), `llmmodel` (default `gemma2:2b`) and
`persona` — see `brains.conf.example`. Per reply the brain
logs its latency at the design §8 boundaries it owns:
milliseconds from the final text to the first sentence sent,
and the total reply time.

For step 3 (memory + metering), run `brains-stap3-setup.sh`
once on the machine: it creates the memory database user
(rights on `clone%` databases only), generates the
`memorykey`, prints the exact `brains.conf` lines to paste
and your current API balance. Then set `apibaseurl` to your
API (for local testing e.g. `http://127.0.0.1:17901`; the
default is the live host `https://yvonta.net`). **Stop the
old brains process before starting the new one** — a second
hello with the same userid is refused, and the old build
keeps answering. Startup lines that prove step 3 is live
(see `BUILDLOG.md` for the full list): `clone record
fetched`, `api balance`, `memory: connected`, `canary ok`,
`history loaded`, `step 3 live`.

## Protocol notes (as built by Axon)

One binary WebSocket message = one **buspackage** frame
(4112 bytes, shared byte-for-byte with Axon/Aura/EgoLink),
subprotocol `persona-protocol`. Brains sends: hello (5, first
package, 256-byte `apikey[128] + userid[128]`), chat (1, raw
UTF-8 text, no header), endstream (3, empty), movement intent
(4, `BUSPACKAGEMOVEINPUT`), bye (6, empty). Brains receives:
welcome/error/presence/speaking (7–10, JSON), chat (1) and
endstream (3) carrying the 8-byte speaker header, and nearby
movement updates (4).

Partials and the final transcript arrive as the same chat type —
the wire has no final flag. The brain keeps the newest text per
speaker and answers it once it is final: the first chat after
the speaker's endstream is Axon's STT final; otherwise a short
grace/settle window decides (see `src/brain.h`). Step 1 answers
humans only, never other clones, and never its own canned
sentence (loop guards).

## Layout

| Module | Role |
|---|---|
| `main` | process entry, config path, signals, run loop |
| `brain` | the one clone runtime: join, listen, reply (canned / fallback / LLM generation pump), movement intent, bye |
| `axonclient` | WebSocket client to Axon (libwebsockets): connect, hello pump, package queue, fixed-size frame assembly |
| `buspackage` | wire format + client-side validation |
| `config` | runtime configuration: defaults, `key=value` file, `BRAINS_*` environment override (same way as the Yvonta API and Axon) |
| `cortex` | LLM client: Ollama through Cortex (`/api/chat`, NDJSON token stream, sentence splitter, abort) on libcurl |
| `yvontaapi` | Yvonta API client (step 3): clone-record fetch (`cloneget`), balance, LLM usage report — same JSON-RPC + `Api-Token` mechanism as Axon's client |
| `memory` | the clone's local memory (step 3): standalone MariaDB, one database per clone, datamodel schema bootstrap, AES-256-GCM payloads (OpenSSL EVP), history/persons/state/outbox |
| `metering` | LLM usage metering (step 3): requestid generation, outbox enqueue, the retrying sender thread, the balance cache |
| `log`, `commons`, `linkedlist` | shared support modules, same as Axon's |

Later steps add the remaining modules of design §13.1
(`persona`, `floor`, `schedule`, `movement`) and the v2
layers — none of them exist yet, and nothing here stubs
them.

## Tests

`tests/test_brains.py` spawns the **real Axon binary** and the
real Brains binary; Axon's `userresolve` is served by
`tests/fakeapi.py`, a stand-in with the same resolve/geometry
shapes as the real API (the full stack needs MariaDB). The
fake human is a typed-chat Aura built on `tests/wsclient.py`,
a minimal standard-library WebSocket client, so the suite
needs only Python 3:

```sh
python3 tests/test_brains.py build/brains [path-to-axon]
```

It checks: join + welcome, presence/nearby, walking up to the
clone, canned reply + endstream to a final text, the
face-the-speaker movement intent, a second turn without
endstream, clean bye on SIGTERM, and a refused hello exiting
nonzero without a retry loop.

`tests/test_brains_llm.py` is the step-2 suite: the same
harness plus `tests/mockcortex.py`, an Ollama double with
API-Key enforcement that also serves Axon's speech endpoints
(TTS + STT fallback) so one phase can run against a
speech-enabled Axon. It checks: generated (not canned) text,
a multi-sentence answer as separate packages in order +
endstream, the latency log lines, a wrong Cortex key →
fallback text once, empty `cortexbaseurl` → canned behaviour,
and a real barge-in (human PCM over the clone's playing TTS)
aborting a slow generation mid-stream.

`tests/test_brains_step3.py` is the step-3 suite: the full
real stack — the **real Yvonta API binary** on a real
MariaDB (fixtures by `tests/step3fixtures.py` through the
API's own bootstrap and calls), the real Axon, the real
Brains, and the mock Cortex (now emitting Ollama's token
counts). It checks: history rows whose payload is ciphertext
(the spoken text is not in the raw bytes) plus a persons
row; history recall after a restart (the prompt Cortex
receives contains the earlier turn); exactly one API
`usagereports` row (stage `llm`, units = prompt+eval) and
one ledger debit per delivered reply, with the outbox
drained; a Brains SIGKILL after enqueue but before the API
ack, then a restart, sending the same `requestid` once (no
double debit); a failed LLM call producing no report; a
wrong `memorykey` failing the canary (no replies); and a
zero balance giving one graceful line, then quiet, with
hello/join unaffected.
