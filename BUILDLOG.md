# Brains build log — step 1: skeleton, no AI

Build of Brains step 1 per `yvonta-brains-design.md` §15 step 1
("Skeleton, no AI. One clone joins Axon (hello/bye), canned
text replies (type 1) + endstream, movement intent, incoming
text in, state packages. Proves clone-as-participant in the
text path."), with the v2 design (§12) confirming steps 1–3 of
v1 come first and nothing of v2 is built yet. Pure C11, Dirk's
style contract (design §13.1). Nothing pushed anywhere; the
zip is for Dirk to put in his own repository.

## What was built

- `config` — the shared config mechanism (decision 51),
  mirrored from the Yvonta API's/Axon's CONFIG module:
  built-in defaults → `brains.conf` `key=value` file (path
  from `--config`, `BRAINS_CONFIG` fallback, `./brains.conf`)
  → `BRAINS_<KEY>` environment override. Keys: `axonurl`
  (default `ws://127.0.0.1:8079`), `apikey`, `userid`,
  `replytext` (the step-1 canned sentence).
- `axonclient` — libwebsockets client to Axon, subprotocol
  `persona-protocol`: connect, ordered send queue, fixed-size
  (4112-byte) frame assembly with magic resync, callbacks for
  established / package / disconnect. Single-threaded: the
  main loop services it, the brain's handlers run inside.
- `buspackage` — the shared wire format, byte-identical to
  Axon's header, plus **client-side** validation of everything
  received (speaker-header shapes, movement count must match
  the payload exactly, control payloads bounded NUL-free JSON
  objects, server-sent HELLO/BYE/PING refused) and a speaker
  header splitter.
- `brain` — the one clone runtime of the process: hello on
  connect (first package, nothing before it), welcome parsing
  (participant/id/type/name/world/spawn/canspeak/canmove),
  stationary movement intent at spawn, per-speaker newest-text
  tracking, the canned reply (one type 1 + endstream) to a
  final text, a face-the-speaker movement intent before
  replying, presence/speaking/nearby-state tracking, bye on
  shutdown. Logs carry ids and counts only — never
  credentials, never transcript text (design §13.3).
- `log`, `commons`, `linkedlist` — the shared support modules,
  copied from Axon unchanged.
- `main` — config path resolution, credential presence check
  (empty/short credentials refuse to start; values never
  logged), SIGINT/SIGTERM → bye → flush → destroy.

Not built, deliberately (later steps, not stubbed): LLM/
Cortex calls, clone-record fetch, local memory/history, the
encrypted MariaDB of v2 §9.3, metering/outbox, floor/
arbitration, schedules, reconnect.

## Decisions taken while building (design ambiguities)

1. **What a "final" text is on the built Axon's wire.** The
   design says partials stream and the final confirms the
   turn, but the built Axon sends partials and finals as the
   *same* type 1 chat package with a speaker header — there
   is no final flag on the wire. Worse, the speaker's
   endstream is relayed to the clone *before* the STT final
   lands (the endstream is dispatched synchronously; the final
   comes back through Axon's speech worker). Step 1 therefore
   keeps the newest text per speaker and treats it as final
   when: (a) a chat arrives after that speaker's endstream —
   that chat is the owed STT final, answered at once; or
   (b) 0.6 s pass after the endstream with no new chat —
   the buffered text was complete (the typed-chat shape); or
   (c) the text has not changed for 1.5 s with no endstream
   at all (typed chat from a client that sends none). One
   reply per turn; a new chat after a reply opens a new turn.
   Verified against the real Axon in tests (c) and (e).
2. **libwebsockets service cadence.** With this lws build,
   `lws_service(ctx, 10)` otherwise sleeps until the next
   socket event (observed: one poll sleeping ~15 s), which
   would stall the brain's timers behind Axon traffic.
   `axonclient` carries the same fix Axon's server carries:
   a self-re-arming sul scheduled every 50 ms that only wakes
   the service loop. Without it the canned reply arrived
   ~15 s late; with it, 0.6 s after endstream as designed.
3. **No proxy for the Axon connection.** The environment's
   `http_proxy` hijacked the first connect attempt (lws
   honours it for client connects). The context creation sets
   `http_proxy_address = ""` — the same fix Axon's Cortex
   stream client carries. Axon is a local/LAN service.
4. **Nearby updates exclude the receiver.** Axon's nearby
   updates never contain the receiving participant himself,
   so a brain cannot learn its own position from them; in
   step 1 the clone is stationary and its position is the
   welcome spawn. (Later movement steps will integrate their
   own intent.) The test's fake human has the same property
   and is steered by a second client's view, the pattern
   Axon's own suite uses.
5. **Loop guards for the canned reply.** Step 1 answers
   humans, never other clones (two skeleton brains would
   trade canned replies forever): speakers known to be clones
   from presence are skipped, and the canned sentence itself
   is recognised and never answered, for a clone that was
   already present before this brain joined (no presence was
   seen for it). Both guards are step-1 scaffolding; real
   decide logic replaces them in step 2/4.
6. **No reconnect in step 1.** A lost connection or an Axon
   error package ends the process nonzero (a refused hello is
   never retried in a loop, design §5). Design §10's
   reconnect-with-backoff is real but not part of this step;
   a supervisor restarts the process meanwhile.
7. **Barge-in endstream.** Axon signals barge-in to a clone
   as an endstream with *no* payload (no speaker header).
   Step 1 streams single-sentence replies and has nothing to
   abort; the signal is logged and the human's own text
   follows the normal path.

## Axon implementation vs. design text (observed while testing)

- **Spawn floats are truncated in Axon's resolve parsing.**
  `YVONTAAPI_GETNUMBER` returns `long long` and the resolve
  spawn x/y/z/heading are read through it, so fractional
  spawn values arrive at the client as integers (fixture:
  heading 1.5708 → welcome says 1; 3.14159 → 3). Brains uses
  the welcome as sent; flagged here because it is Axon's
  side of the wire and invisible from the design text.
- **`BUSPACKAGEMT_STATE` (11) is never sent** by the built
  Axon (the Aura protocol step flagged the same). Brains
  accepts and logs it if one ever arrives.
- The built welcome is the lean one (server, participant,
  id, type, name, worldid, mapversion, canspeak, canmove,
  tickrate, spawn) — no geometry hash, no participant
  context/flags of design §5 step 3. Brains parses exactly
  what Axon sends.
- Axon pushes participants apart under its personal-space
  rule (0.8 m) — visible in tests when two fake humans spawn
  on the same point; Axon behaviour, identical for any
  client, noted so nobody chases it as a Brains movement bug.

## Environment

- libwebsockets 4.3.3, cJSON (dev packages installed in this
  VM for the build; they were absent when the session
  started, which is also why the prebuilt Axon binary could
  not start until they were reinstalled).
- The Axon binary under test is `~/workspace/axon/build/axon`
  (the existing build of the current Axon source tree).

## Tests

`tests/test_brains.py` spawns the **real Axon binary** and
the real Brains binary. Axon's `userresolve` is served by
`tests/fakeapi.py`, a stand-in with the same resolve/geometry
shapes as the real API (copied from Axon's suite) — the full
stack needs MariaDB, which was not available in this VM, so
the real C API was **not** in this loop; the resolve shapes
are the ones Axon's own suite earned its results against.
Axon runs text-only (no Cortex configured): typed chat is the
step-1 path anyway. The fake human is a typed-chat client on
`tests/wsclient.py`, a minimal standard-library WebSocket
client (no pip dependencies), with a reader thread draining
its socket like Axon's suite — a lazily polling client lets
Axon's send ring drop exactly the update a check waits for.

Results, Release build and ASan build alike: **8/8 passed**.

- (a) Brains joins Axon: hello accepted via userresolve,
  welcome received (participant, clone id, world, spawn);
  the human joins and sees the clone in nearby updates.
- (a) human welcome + nearby presence of the clone.
- (b) the human walks up to the clone (movement intent,
  steered by the observer client's view) into the same room.
- (c) typed chat + endstream → the clone answers with the
  canned sentence as one chat package carrying the clone's
  speaker header, followed by the clone's endstream.
- (d) the reply's movement intent is real: the clone's
  heading in the human's nearby updates turns to face the
  speaker (π, from spawn heading 1.0).
- (e) a second turn of typed chat *without* endstream is
  answered too (the settle rule), 1.5 s after the text.
- (f) SIGTERM → Brains logs "bye sent", the human receives
  presence joined=false for the clone, exit code 0.
- (g) a wrong userid token → Axon error package, Brains logs
  "axon error", exits 1, no retry loop.
- Config mechanism spot-check (manual, outside the suite):
  a `brains.conf` pointing at a dead port plus
  `BRAINS_AXONURL` set correctly → the clone joined via the
  environment value; the environment wins over the file, as
  decision 51 requires.
- ASan run: same 8/8, no sanitizer reports in the Brains log.

## Not tested

- The real Yvonta API + MariaDB in the loop (see above);
  resolve was served by the test double.
- Live STT text from a speaking human via Cortex (Axon with
  no Cortex runs text-only; the partial/final/endstream
  ordering Brains handles is the one Axon's speech path
  produces, but no microphone or Whisper was in this loop).
- `wss://` (TLS) connections — plain `ws://` locally only.
- Two Brains processes (two clones) in one reality; the loop
  guards are implemented but not exercised live.
- Load, long-running stability, and reconnect (not built).

---

# Brains build log — step 2: LLM pipeline

Build of Brains step 2 per `yvonta-brains-design.md` §15
step 2 ("LLM pipeline. Cortex (Ollama) LLM client, keys in
Brains, Cortex as the route, sentence-by-sentence text
streaming to Axon, barge-in abort on Axon's interruption
signal, latency instrumentation at the §8 boundaries"),
approved by Dirk 2026-12-17 after step 1 went live on his
own machine the same day. Same style contract, same rule:
nothing pushed; the zip is for Dirk's own repository.

## What was built

- `cortex` (new module) — the Ollama client through Cortex.
  `POST {cortexbaseurl}/api/chat` with the `API-Key` header
  and a JSON body (`model` from `llmmodel`, the message
  list, `stream: true`), on libcurl (added to CMake the way
  Axon links it; `curl_global_init` once in `main`, before
  any thread exists). The NDJSON stream is parsed line by
  line as it arrives; tokens feed a sentence splitter and
  every complete sentence is handed to the brain's callback
  at once. Split rule, deliberately simple: `.` `!` `?` or
  the UTF-8 ellipsis followed by a blank (a closing quote or
  bracket in between belongs to the sentence); decimals do
  not split; a buffer-full of unpunctuated text is cut at
  the last blank; the stream's end flushes the remainder.
  Abort: a flag the transfer's progress/write callbacks
  honour, so a set flag stops the read and closes the
  connection promptly. Errors (unreachable, HTTP status,
  an Ollama `error` object, an unparsable line) end the
  call as CORTEX_FAILED with the sentences emitted so far
  left standing. Logs carry status codes and counts only —
  never message text, never the key.
- `config` — six new keys through the shared mechanism:
  `cortexbaseurl` (default empty = LLM off), `cortexapikey`,
  `llmmodel` (default `gemma2:2b`, the model Dirk's Cortex
  has pulled), `persona` (free text), `fallbacktext`
  (default "Sorry, I cannot answer right now."), `llmroute`
  (default `cortex`). `brains.conf.example` documents them
  and carries an example persona for the Santa test clone.
- `brain` — the reply path is now three-way. No Cortex
  configured: the exact step-1 canned reply. A configured
  route step 2 does not build (`llmroute` other than
  `cortex`): logged once at startup, replies are the
  fallback sentence. Otherwise a real generation:
  - the prompt is assembled per turn — system = `persona`
    + the clone's name from the welcome + one line naming
    who it is talking with (speaker names are learned from
    presence, which the built Axon does send, `name`
    included); then the session history (last 10 turns,
    in RAM only: speaker name + text, and the clone's own
    replies); then the new text. The prompt is a snapshot
    in the BRAIN struct before the thread starts.
  - a worker thread runs `CORTEX_CHAT`; its sentence
    callback only appends to a mutex-guarded queue and to
    the accumulated reply text. The main loop's new
    generation pump drains the queue to Axon (chat package
    per sentence, speaker-facing intent as step 1) and
    closes the turn when the thread is done: endstream on
    success; fallback sentence + endstream when nothing
    was generated; endstream only when a partial answer
    already reached the listener; nothing after an abort.
  - barge-in is wired: the endstream-without-speaker
    package now sets the Cortex abort flag mid-generation
    and logs it; the human's following text opens a new
    turn as before. Shutdown (SIGTERM/SIGINT, destroy)
    aborts and joins the thread before the bye.
  - latency: per reply, one log line with the milliseconds
    from the final text to the first sentence sent and the
    total reply time (design §8 boundaries 1 and 3; the
    measured values in tests are in the results below).
  - one generation at a time: a final text that lands
    while the clone is still answering waits in its
    speaker slot and is taken up when the floor frees.

Not built, deliberately (per the step boundary): the
memory database and clone-record fetch, balance checks
and metering (step 3 — the API's usagereport gains its
embedding stage there too, not now), the Grok client
(the `llmroute` gate exists; only `cortex` is built),
reconnect, thinking states (§8 point 4 is a state package
the built Axon never sends — flagged in step 1's log).

## Decisions taken while building

1. **Threading shape.** Brains was single-threaded; a
   blocking chat call on the main loop would have starved
   the Axon connection for the whole generation and made
   barge-in arrive seconds late. So generation runs on one
   worker thread per turn (the shape Axon's speech module
   uses for its own Cortex work), the Axon client stays
   strictly on the main thread, and the only shared state
   is the sentence queue + done fields under one mutex.
2. **No endstream after an abort.** Axon sends the
   barge-in signal because it has already cut the clone's
   TTS; the turn was interrupted, not finished, so Brains
   sends nothing further for it. The aborted partial reply
   is also kept out of the history.
3. **A sentence is only final at the next character.**
   The splitter cannot know a `.` ends a sentence until
   what follows it is a blank, so the last sentence of a
   generation is emitted by the done-flush, and a model
   that pauses right after punctuation holds that sentence
   until its next token. Real token streams carry the
   separating blank in the next token, so in practice the
   delay is one token. (The mock's first slow-mode draft
   omitted that blank and produced one glued string —
   the mock was wrong, not the splitter; fixed and noted
   here so nobody "fixes" the splitter for it.)
4. **History is session RAM, capped at 10 turns,** user
   turns stored with the speaker's name and re-prefixed
   with it in the prompt (`Name: text`), assistant turns
   stored as spoken. Step 3's local memory supersedes it;
   nothing is written to disk in this step.

## Environment

- The VM had been reset since step 1: the dev packages
  (libwebsockets 4.3.3 again, libcjson, libcurl) were
  reinstalled. One apt mirror in the VM's sources
  (mirror.cogentco.com) stalls `apt-get update`
  indefinitely; it was removed from
  `/etc/apt/sources.list.d/ubuntu.sources`, leaving the
  azure mirror, after which update + install took seconds.
  Noted because the next build in a fresh VM will hit the
  same stall.
- The Axon binary under test is unchanged:
  `~/workspace/axon/build/axon`.

## Tests

Two suites, both against the **real Axon binary** and the
real Brains binary, Release and ASan builds alike, zero
warnings (`-Wall -Wextra`) in both:

- `tests/test_brains.py` (the step-1 suite, unchanged):
  **8/8 passed** on Release and ASan — the canned path is
  the regression check for `cortexbaseurl` empty.
- `tests/test_brains_llm.py` (new): **13/13 passed** on
  Release and ASan, no sanitizer reports in any Brains
  log. Its Cortex is `tests/mockcortex.py`: an Ollama
  `/api/chat` double with API-Key enforcement (401 on a
  wrong/missing key) and awkward mid-word token splits,
  which also serves Axon's speech endpoints (TTS returns
  8 s of silence; the STT fallback returns an empty
  transcript) so the barge-in phase runs against a second,
  speech-enabled Axon. Checks:
  - (1) a final text produces the mock's generated text,
    not the canned reply;
  - (2) the three-sentence answer arrives as three
    separate chat packages in order, then the clone's
    endstream;
  - (6) the latency line is logged — measured against the
    mock: first sentence after ~100 ms, total ~250 ms
    (the mock streams at 50 ms/token on localhost; the
    ~1 s design target is about Dirk's real GPU machine);
  - (4) a wrong `cortexapikey` → the fallback sentence
    exactly once + endstream, Brains alive and exiting
    clean on SIGTERM;
  - (5) `cortexbaseurl` empty → the canned reply, as
    step 1 (also the whole step-1 suite above);
  - (3) barge-in, end to end: against the speech Axon,
    the clone starts a slow generation (sentence 1, then
    a 6 s pause in the mock's stream); the human sends
    PCM while the clone's TTS is playing, Axon sends its
    interruption signal, Brains aborts — the second
    sentence never arrives and the abort is in the log.
  - every phase also asserts a clean SIGTERM exit (0).
- Route gate, spot-checked by hand against the same
  harness (not a suite check): `llmroute=grok` with a
  Cortex URL set logs "llmroute 'grok' is not built in
  step 2 (only cortex)" at startup and answers the
  fallback sentence.

## Not tested

- **The real Cortex/Ollama.** No GPU, Whisper or Ollama
  runs in this VM; the LLM was a protocol double in every
  test above. The first live LLM test is Dirk's machine
  (his Cortex, port 17902, `gemma2:2b` pulled) — the wire
  contract is the one his Axon already speaks to that
  same Cortex for speech.
- The real Yvonta API + MariaDB in the loop (as step 1:
  resolve served by the test double).
- A generation against a second simultaneous speaker
  (turns queue per the speaker slots; not exercised), a
  generation longer than the 300 s transfer timeout, and
  `wss://` (TLS) — plain `ws://`/`http://` locally only.
- Load, long-running stability, and reconnect (not built).

# Brains build log — step 3: clone data, local memory, metering

Design: `yvonta-brains-design.md` §11.2–11.4, §13.1, §15
step 3; `yvonta-brains-design-v2.md` §9.3 + §12 item 1 (the
local memory is built directly as the standalone encrypted
MariaDB, not a file store); `yvonta-brains-datamodel.md`
(the 12 tables, the payload format, Appendix A). Built
2026-12-19, after step 2 went live on Dirk's machines the
night before. Nothing pushed anywhere.

## What was built

- `src/yvontaapi.c/.h` — API client on libcurl, the same
  mechanism as Axon's `yvontaapi.c`: JSON-RPC 2.0 POST to
  `{apibaseurl}/appapi/v2`, `Api-Token` header, failure =
  JSON-RPC error or `result.code != 0`. Methods:
  `YVONTAAPI_CLONEGET` (params `{userid}` — cloneget accepts
  the clone's own userid token with the Api-Token and no
  login session; the record lands in `YVONTAAPICLONE`, voice
  fields kept as metadata only and never used to speak),
  `YVONTAAPI_BALANCE`, `YVONTAAPI_USAGEREPORT` (stage fixed
  `llm`; `reportedat` stamped local time like Axon does).
  A fresh CURL handle per call, so the main loop and the
  metering thread never share one. Credentials are zeroed
  on destroy and never logged.
- `src/memory.c/.h` — the local memory on a standalone
  MariaDB (libmariadb). One handle per thread.
  `MEMORY_CREATE` validates the key (exactly 64 hex chars),
  derives the blind-index key as HMAC-SHA256(key,
  "brainsblindindexv1"), creates database `clone<cloneid>`
  when missing (the clone id is the welcome's id, as parsed
  since step 1) and creates all 12 datamodel tables when
  missing (Appendix A SQL). Payloads are the datamodel's
  format — version byte ‖ 12-byte nonce ‖ AES-256-GCM
  ciphertext ‖ 16-byte tag (OpenSSL EVP) — with
  `"<table>:<id>:<kind>"` as the authenticated data; writes
  insert the row with an empty payload first so the id
  exists for that binding, then update it. Functions:
  `MEMORY_CANARY` (the `state` row `schemaversion`: absent →
  written and proven by its first write; present → must
  decrypt, a tag failure is fatal), `MEMORY_HISTORYADD` /
  `MEMORY_HISTORYLOAD` (newest ~10 turns, oldest first;
  any tag failure fails the whole load), `MEMORY_PERSONTOUCH`,
  and the outbox trio (`MEMORY_OUTBOXADD` / `NEXT` /
  `DELETE` / `COUNT`). Step 3 actively writes history,
  persons, state (canary) and outbox; the other eight
  tables are created empty for their v2 steps. Key material
  is zeroed on destroy.
- `src/metering.c/.h` — `METERING_REPORT` (called on the
  main thread) persists the report in the outbox through
  the CALLER's memory handle and wakes the sender;
  requestids are `llm-<cloneid>-<time>-<seq>-<random>`
  (≤64 chars). The sender thread has its own memory handle
  and API client use: it sweeps the outbox oldest-first,
  deletes a row only on the API's ack (a `duplicate=1` ack
  counts — the report was already recorded), backs off
  5 s → 300 s on failure, and rechecks the balance every
  60 s into a cache the main loop polls. An API outage
  therefore never blocks conversation and never
  double-reports: the API keys `usagereports` and the
  ledger on the requestid (verified in `credits.c`).
- `src/cortex.c` — the chat result now also captures
  Ollama's `prompt_eval_count` / `eval_count` from the
  final stream object; `tests/mockcortex.py` emits them
  (11 + 7) and can dump the last chat request to a file.
- `src/brain.c` — the wiring, minimal edits. After the
  welcome, the step-3 setup runs from the tick (retried
  every 10 s, never on the connect path): cloneget (logged:
  id, name, owner, world, consentcloud, status), balance
  (cached), memory connect + canary on both handles,
  history load into the same RAM history the prompt builder
  already used, metering start. While memory is configured
  but not ready, the clone joins and stays present but does
  not converse (the design rule). Every completed turn
  persists the user and assistant history rows and touches
  the speaker's person row. Metering: after a reply with
  ≥1 delivered sentence — including a barge-in cut short
  after ≥1 sentence and a mid-answer failure — units =
  prompt + eval counts; a failed LLM call is never
  reported, and a delivered reply whose Cortex returned no
  counts is logged as unmetered rather than guessed.
  Zero balance (at start or on the 60 s recheck): the
  in-flight turn finishes; the next speaker gets the
  `graceline` once; after that the clone is present but
  quiet until a recheck sees credits again. The canned
  (step 1) path is deliberately not gated by balance or
  metered — it is the no-Cortex local test mode; the
  fallback sentence is a failure, not a delivery, and is
  never metered either.
- Config (shared CONFIG mechanism, all lowercase, all in
  `brains.conf.example`): `apibaseurl` (default
  `https://yvonta.net`), `graceline`, `memoryhost`,
  `memoryport`, `memoryuser`, `memorypassword`,
  `memorykey`. Memory is on when `memorykey` is set; empty
  logs "persistent memory is off" once and runs as step 2.
- `brains-stap3-setup.sh` (delivered next to the zip):
  creates the memory database user with rights on `clone%`
  databases only (MariaDB admin login prompted, password
  hidden, socket fallback for root), generates the
  memorykey with `openssl rand -hex 32`, prints the exact
  brains.conf lines to paste (secrets shown once, in that
  terminal only) and the API balance via the local API.

## Decisions taken while building

- **Persons are keyed by name, not by API user id.** The
  task text says the person upsert carries "API user id,
  name from presence" — but the built Axon's presence
  payload is `{participant, type, name, joined}` (app.c):
  there is no API user id on the wire for a speaker, and
  step 3 does not change Axon. So `persons` rows are keyed
  by a blind-index token over the normalised speaker name
  (the datamodel §4.4 mechanism), and history payloads omit
  `speakeruserid` for human speakers (the field stays in
  the payload shape for when a wire carries one). Flagged
  here rather than silently deviating.
- **The setup retry is part of the design rule, not a
  loophole in it.** "No memory database or wrong key → no
  conversation" is enforced per attempt: setup runs after
  the welcome, retries every 10 s, and the clone does not
  reply until clone record + memory + canary + history are
  all in. Hello/join is never refused — over money or over
  memory.
- **Pricing reality check (from the API source):** the
  default `llm` price is 1/100 credit per unit, ceil, min 1
  — the mock's 18 units debit exactly 1 credit, which the
  suite asserts in the ledger and the balance.
- **Fixture lesson (API behaviour, not a Brains bug):**
  the API's `register` auto-logs the new user in (its
  response replaces the caller's session cookie). The
  step-3 fixtures issue the clone's userid before
  registering the human for exactly that reason; worth
  knowing for any future API client scripting.
- **A real bug the suite caught before delivery:**
  `MEMORY_HISTORYLOAD` walked its result set with `r++`
  where `r--` belonged, so a restart with stored history
  failed the load (canary fine, history "does not
  decrypt"). Found by suite check (2), fixed, re-verified
  in isolation and by the full suite. This is why the
  restart-recall proof exists.

## Startup lines that prove step 3 is live

On a healthy start with memory configured, in this order:

```
brain: clone record fetched: id <id>, name '<name>', owner <id>, world <id>, consentcloud <...>, status active (voice fields are metadata only)
brain: api balance <N> credits
memory: connected (database clone<id>, clone <id>)
memory: canary ok (key verified against the stored schemaversion)     (first run ever: "memory: canary written (fresh memory, key proven by its first write)")
memory: connected (database clone<id>, clone <id>)                     (the metering sender's own handle)
memory: canary ok (key verified against the stored schemaversion)
brain: history loaded: <N> turn(s) from local memory
brain: step 3 live: clone record, memory and metering on (<M> usage report(s) pending in the outbox)
```

Per delivered LLM reply:

```
brain: metered reply to participant <u>: <units> llm units (requestid llm-<cloneid>-..., via outbox)
metering: usage report llm-<cloneid>-... acknowledged by the api
```

Zero balance engaging:

```
brain: balance is zero; graceful line delivered to participant <u> - the clone is now present but quiet
```

Wrong key:

```
memory: CANARY CHECK FAILED - the stored memory does not decrypt with this memorykey (wrong key, or the memory is damaged). No conversation without memory.
brain: memory key check failed; not conversing (no memory, no conversation). Retrying.
```

And the reminder from step 2's live test: **stop the old
brains process first** (`pkill brains`). A duplicate hello
is refused (409) and the old build keeps answering — that
cost a debugging round on 2026-12-18.

## Tests

All suites on this VM, Release AND ASan builds, `-Wall
-Wextra`, zero warnings:

- `tests/test_brains_step3.py` — **20/20**. The full real
  stack: MariaDB 10.11, the real Yvonta API binary
  (fixtures by `tests/step3fixtures.py` through the API's
  own `--create-maintainer` / `--create-apitoken` bootstrap
  and its real calls — two maintainers, two clones, three
  humans, one world with a published map), the real Axon
  binary, the real Brains, the mock Cortex. The seven
  contract proofs: (1) history payload is ciphertext (the
  spoken text is absent from the raw bytes) + a persons
  row; (2) restart recall — log line plus the earlier
  turn's text present in the prompt the mock Cortex
  receives; (3) exactly one `usagereports` row (stage
  `llm`, units 18), one ledger debit, balance 1000 → 999,
  outbox drained; (4) API stopped after setup, reply
  delivered, report persisted, Brains SIGKILLed, API +
  Brains restarted → the same requestid lands once, one
  ledger row, no double debit; (5) wrong Cortex key →
  fallback spoken, no report, no outbox row; (6) wrong
  memorykey → CANARY CHECK FAILED, no replies, process
  stays up retrying; (7) zero balance → join works, the
  graceful line exactly once, then quiet, nothing metered.
- Regression: step-1 suite **8/8**, step-2 suite **13/13**
  (both builds) — step 3 with `memorykey` empty is step 2.
- `brains-stap3-setup.sh` run end-to-end here against the
  fixture API + MariaDB: socket-root fallback worked, the
  user was created, the generated credentials connect and
  can create a `clone%` database, the printed balance
  matched the API's (1000), and a second run rotated the
  generated password cleanly.

## Not tested

- **The real Cortex/Ollama token counts.** The mock emits
  `prompt_eval_count` / `eval_count` with the real field
  names; that a real Ollama's counts flow into the units
  unchanged can only be proven on Dirk's machine, where
  Cortex runs. Everything downstream of the counts (outbox,
  report, ledger, balance) is proven here against the real
  API.
- The live host: `apibaseurl` defaults to
  `https://yvonta.net`, but every test here ran against the
  local API on 127.0.0.1. TLS to the live host is libcurl's
  stock behaviour, unexercised by these suites.
- Real Mollie money movement (unchanged from the API's own
  status: the test double only). The balance the wind-down
  reads is the API's `balancecredits`, however it got there.
- MariaDB other than 10.11, a memory database under load,
  two Brains processes for two clones against one MariaDB
  (the per-clone databases are disjoint by construction;
  not exercised), `wss://`, and long-running stability.
- Reconnect (still not built, by design).
