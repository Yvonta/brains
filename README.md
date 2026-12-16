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

**This is build step 1: the skeleton, no AI.** The clone joins
Axon, sends movement intent, receives text, and answers a final
text from a human with one canned sentence (the `replytext`
config key) followed by endstream. It proves clone-as-participant
in the text path. There is no LLM call, no memory and no thinking
yet — those are steps 2 and 3 of the design (`yvonta-brains-design.md`
§15, `yvonta-brains-design-v2.md` §12). See `BUILDLOG.md` for the
build/test record, including how a "final" text is recognised on
the wire the built Axon actually speaks.

## Build

Dependencies (Debian/Ubuntu packages): `libwebsockets-dev`,
`libcjson-dev`, a C11 compiler, CMake ≥ 3.16.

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
| `brain` | the one clone runtime: join, listen, canned reply, movement intent, bye |
| `axonclient` | WebSocket client to Axon (libwebsockets): connect, hello pump, package queue, fixed-size frame assembly |
| `buspackage` | wire format + client-side validation |
| `config` | runtime configuration: defaults, `key=value` file, `BRAINS_*` environment override (same way as the Yvonta API and Axon) |
| `log`, `commons`, `linkedlist` | shared support modules, same as Axon's |

Later steps add the modules of design §13.1 (`cortex`,
`persona`, `memory`, `floor`, `schedule`, `movement`,
`metering`, `yvontaapi`) — none of them exist in step 1, and
nothing here stubs them.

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
