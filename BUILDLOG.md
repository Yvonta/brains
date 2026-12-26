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

# Brains build log — v2 layer 2: inner state (emotion + body)

Build of the second item of the v2 build order (design v2
§12 item 2, in its "one small first step" cut of §12's
closing note): `emotion.c` + `body.c` — taxonomy as data,
appraisal from conversation events, decay, and the
emotion/body `invars` lines. No new tables (the state
lives in the encrypted `state` table, datamodel §4.7), no
LLM change, no new config keys (the design names none for
this layer; the think-loop budgets of §9.2 belong to
layer 4). Dirk commissioned finishing Brains per the
design on 2026-12-20; steps 1–3 are live on his machines.

## What was built

- `emotion` — the taxonomy of design §3.1 as data:
  Plutchik's eight mains (joy, trust, fear, surprise,
  sadness, disgust, anger, anticipation), 30 sub-emotions,
  90 nuances, in the design's own words and order. The
  state is at most 8 active nuance entries (intensities
  0–100, each with its since-time); sub and main are read
  off the tables; valence (−100..100) and arousal (0..100)
  are computed from the entries, mood counted at half
  weight. Appraisal is rule-based only (below). Dynamics
  per §3.4: a rise saturates (`delta × (1 −
  intensity/100)` — the tenth compliment does not stack to
  ecstasy); nuance entries decay with a five-minute
  half-life ("decays in minutes"); a quarter of what
  decays settles into the per-main **mood**, which itself
  decays toward the persona baseline with a four-hour
  half-life ("a half-life of hours"). The baseline is all
  zero in this layer — the life material that would give
  a clone a baseline mood of his own arrives with the
  biography/self layers. Named blends render where §3.1
  names them: love (joy + trust), awe (surprise + fear),
  guilt (sadness/shame + fear), each when both mains stand
  at 30+.
- `body` — the seven properties of §7.3 with their design
  ranges. Dynamics follow the design's stated directions,
  at day scale: energy drains over ~15 waking hours and
  sleepneed builds over ~16, both multiplied by a
  circadian curve (0.7 in the morning, 1.0 midday, 1.3
  evening, 1.5 in the small hours — the article's §9
  "roughly circadian curve") and energy additionally by
  activity (×1.4 in company). Pain decays with a
  20-minute half-life, tension with 15 minutes ("decays
  in calm"), warmth returns to neutral with a 30-minute
  half-life, comfort settles toward what pain, tension
  and deep sleepneed leave of 85, and socialsaturation
  builds at +2.5/min in company and drains at −1.5/min
  alone. Restoration (rest/sleep) is the schedule and
  resident-life layers' work; in this layer the clone is
  awake while his process runs, so energy only drains and
  sleepneed only builds — slowly.
- Appraisal wiring in `brain.c` (the events of §3.3,
  first source — events — plus the second source, body):
  - **arrival** (presence joined) → anticipation /
    interest / **curiosity +14**; when the arriving person
    already has a persons model (`MEMORY_PERSONKNOWN`,
    new) → curiosity +10 and joy / tenderness / **warmth
    +10** — the design's "or joy if a loved person", with
    the circle's significance weighting (§4.8) still to
    come in its own layer; "has a person model" is the
    strongest known-person signal this layer has.
  - **departure** (presence left) → sadness / loneliness
    / **emptiness +12**, only when the visit mattered: the
    peer actually conversed (a new per-peer session flag,
    set when a turn is taken). A peer who never spoke
    appraises nothing, as the design's condition says.
  - **being spoken to** (a final text taken as a turn, in
    `BRAIN_REPLY`, before any answer path) → anticipation
    / interest / **attentiveness +8**.
  - **barge-in** (the endstream-without-speaker that
    actually aborts a generation) → surprise / startle /
    **jolt +16**, anger / irritation / **annoyance +6**,
    and body **tension +8** — the shape §7.4 gives a
    sudden event.
  - **a shouting-shaped text** — at least eight letters,
    four fifths of them capitals; a judgement of form
    alone, no word is read → anger / irritation /
    **frustration +8** and body **tension +6**.
  - **body → emotion** (`EMOTION_BODYFEEL`, per tick):
    pain crossing into the ≥25 band appraises surprise /
    startle / **shock +12**, once per crossing (a band
    memory in the state, not per tick); deep fatigue
    (energy ≤ 20 or sleepneed ≥ 70) drips disgust /
    boredom / **restlessness +0.4/min** and annoyance
    +0.2/min; comfort ≥ 75 with near-neutral warmth drips
    joy / contentment / **calm +0.3/min** — §3.3's "deep
    fatigue drags valence down and raises boredom",
    "warmth and comfort feed contentment".
  - Every appraisal is logged with its delta and its
    cause (`emotion: appraised curiosity +14 -> 14
    (participant 2 (Henk Human) arrived)`), because §3.3
    wants feelings with causes that can be inspected.
  - A delivered reply carries no emotion delta — the
    design names none; it sets the conversed flag the
    departure appraisal reads. Silence stretches drive
    only the tick (decay, and the body's alone-drain of
    socialsaturation); no silence emotion is invented.
- The **invars lines** (design §4.4) ride into the system
  message of every LLM prompt, after "You are talking
  with …": the emotion line (strongest feeling in words
  with an intensity adverb, a named blend when one
  stands, the mood underneath when it is worth naming)
  and the body line (the rested/tired lead clause, then
  the two most notable other facts). The LLM is told the
  weather, never ordered to perform it (§3.5). The
  decide-step behaviour bias of §3.5 (shorter answers
  when tense and tired) is **not** in this layer's cut —
  §12's minimum is appraisal + decay + the two lines.
- **Persistence**: `memory` gained `MEMORY_STATEGET` /
  `MEMORY_STATESET` (the statekey is bound into the
  payload's authenticated data, like every record kind).
  The brain loads `emotionstate`, `mood` and `bodystate`
  after the step-3 setup lands, ticks the time that
  passed while the process was off through the dynamics
  at once (capped at a week), saves every five seconds
  while dirty and again at shutdown. A state row that
  does not decrypt resets that one state to baseline and
  logs it — datamodel §4.7's "a lost morning's mood, not
  a lost memory"; it is never fatal the way the canary
  is. With no `memorykey`, the state lives in RAM only,
  exactly as step 3's history does.

## Decisions taken while building (design ambiguities)

1. **Praise and criticism are appraisal events, not
   text detectors.** §3.3 names the events (praise →
   joy/pride, criticism → shame or anger/irritation) but
   specifies no way to recognise them in free text, and
   §3.3's closing paragraph gives the detection to the
   thought loop ("a thought may propose an appraisal the
   rules missed") — a later layer. Both events exist in
   `EMOTION_APPRAISE` with the design's deltas
   (satisfaction +14; guilt +10, the shame branch of
   criticism's "or"), ready to be called; nothing in this
   layer guesses at a visitor's words. The one text
   signal wired is the shouting shape above, which needs
   no lexicon at all.
2. **Rates the design states as timescales.** §3.4 and
   §7.3 give directions and scales ("minutes", "tens of
   minutes", "hours", day scale), never numbers. The
   numbers chosen are the smallest set that honours every
   stated scale, and they are all named in one place in
   each module (the `#define`s at the top of emotion.c /
   body.c) so Dirk can retune the feel without hunting.
   Event deltas are calibrated so one event is a
   noticeable feeling (8–16 points), never a flood;
   saturation does the rest.
3. **Valence/arousal weights.** §3.2 fixes the ranges
   and that the numbers are computed from the active
   entries; the per-main weights are an implementation
   choice (recorded in emotion.c's header comment of the
   tables) — Plutchik-consistent signs, surprise neutral
   in valence and high in arousal.
4. **Comfort's drivers.** §7.3 lists posture, seat, pain,
   tension. Posture and seat belong to the world layer;
   comfort here follows pain, tension and deep
   sleepneed only.
5. **`scorn` exists twice in the design's table**
   (disgust/disapproval and anger/contempt). The taxonomy
   keeps both, as written; name lookup returns the first,
   and no appraisal in this layer raises a nuance by that
   name.

## Startup and state lines that prove the layer is live

From the integration suite's run (first run, one
conversation, one shouted text, a restart):

```text
brain: inner state on (emotion and body at baseline; v2 layer 2)
brain: inner state: fresh baselines (nothing stored yet)
emotion: appraised curiosity +14 -> 14 (participant 3 (Henk Human) arrived)
emotion: appraised attentiveness +8 -> 8 (participant 3 spoke to you)
emotion: appraised attentiveness +7 -> 15 (participant 3 spoke to you)
emotion: appraised frustration +8 -> 8 (participant 3 shouted (text in capitals))
body: tension +6 -> 11 (participant 3 shouted (text in capitals))
brain: inner state saved: strongest attentiveness 15, mood none 0, energy 85, sleepneed 10, tension 11, socialsaturation 20
brain: inner state loaded from memory: strongest attentiveness 15, mood none 0, energy 85, sleepneed 10, tension 11, socialsaturation 20
```

The two `invars` lines as they appeared in a captured
prompt (mock Cortex request dump, after an arrival and
one exchange):

```text
Right now you feel a little curiosity.
You are rested.
```

## Tests

- **Unit** (`tests/test_innerstate.c`, compiled and run
  by the suite below, also under ASan/UBSan): **25/25** —
  taxonomy counts and placements (frustration under
  anger/irritation, curiosity under anticipation/
  interest, guilt under sadness/shame); arrival and
  leaving appraisals with valence signs; saturation
  (30 arrivals → 99, never 100); decay (a nuance halves
  in five minutes; what decayed settles into mood; after
  an hour the entry is gone but the mood remains; mood
  halves in four hours); the love and guilt blends; pain
  crossing appraising startle once; the fatigue drip;
  body baselines, alone/company ticks at the circadian
  rates, tension's half-life; and both serialise
  roundtrips.
- **Integration** (`tests/test_brains_innerstate.py`, the
  step-3 full stack): **13/13** on Release and on ASan —
  the unit test; fresh-baseline startup lines; the prompt
  carrying both invars lines with the emotion line moved
  by the arrival and the address; appraisal log lines
  with causes; the shouting shape appraising frustration
  and tensing the body; the three state rows present and
  encrypted (the spoken nuance name is not in the raw
  payload); the shutdown save summary matched by the
  restart's load summary (same strongest feeling, same
  intensity); and the invars lines present with no
  memorykey (RAM-only state).
- **Regression**: step-1 suite **8/8**, step-2 suite
  **13/13**, step-3 suite **20/20** — Release and ASan,
  `-Wall -Wextra`, zero warnings. Step 3 with an empty
  `memorykey` is still step 2, now with an inner life.

## Not tested

- **The feel of the rates.** The numbers honour the
  design's timescales, but whether Santa's weather
  *feels* right in a real evening's conversation is
  Dirk's judgement on his machine, with the real model —
  the mock's fixed sentences cannot show it.
- **The barge-in appraisal end to end.** The wiring sits
  in the same abort branch the step-2 suite proves (a
  real barge-in aborting a generation); that the startle
  appraisal fires on it is covered by code inspection
  and the unit-tested appraisal, not by a dedicated
  e2e phase.
- **Long runs.** State saves every five seconds while
  dirty against a local MariaDB are exercised for
  minutes, not days; energy reaching zero over ~15
  waking hours has no recovery path until the schedule
  layer exists (by design — see What was built).
- wss/TLS, two Brains in one reality, reconnect —
  unchanged from the earlier steps: not built, not
  tested.

# Brains build log — v2 layer 3: hybrid retrieval

The third layer of the v2 build order (design v2 section
12, item 3): "Cortex embedding call, encrypted MariaDB
storage with blind-index tokens and in-process candidate
scoring in memory.c, emotion snapshots on experiences,
the section 5.3 score. Recall visibly changes: the right
Sunday comes back." It builds on the two platform pieces
made for it first: Cortex's embeddings endpoint (a thin
proxy to Ollama's POST /api/embed, API-Key enforced) and
the Yvonta API's `embedding` usagereport stage (Dirk's
decision 5: embeddings get their own stage and price,
`price.embedding`, never folded into `llm`).

## What was built

- **The embedding client** (`cortex.c`): `CORTEX_EMBED` —
  POST {cortexbaseurl}/api/embed with the API-Key header
  and Ollama's own body {model, input}; one text in, one
  vector plus Ollama's `prompt_eval_count` out. The model
  is the new config key `embedmodel` (default
  `nomic-embed-text`). Non-streaming, all state in locals,
  so it runs on the brain's main thread while a chat runs
  on the worker thread. A non-200 (an unknown model is
  Ollama's 404, passed through by Cortex), an error
  object, or an unreachable service is a plain failure
  return — the callers degrade, per design section 9.4.
- **Experience writing** (`memory.c`): the brain
  accumulates one open visit per peer — the turns of one
  human's arrival-to-departure conversation, as
  "Name: text" lines, appended at exactly the points
  turns are persisted to history (the clone's side only
  for replies actually delivered; a barge-in's partial
  reply stays out, as it stays out of history). At the
  departure — after the layer-2 leaving appraisal, so the
  snapshot is the encoding moment — and for visits still
  open at shutdown, `MEMORY_EXPERIENCEADD` stores one
  `experiences` record: lifeowner `clone`, origin
  `lived`, kind `event`, agency `mine`, importance 50,
  the visit text plus the full emotion+body snapshot
  (strongest feeling's main/sub/nuance + intensity, the
  valence, the body's seven values) inside the encrypted
  payload, source `direct`, certainty `stated`. The
  blind-index keyword tokens over the text (one shared
  normalisation: lowercase, words of 3+ letters/digits,
  Dutch/English function words dropped, deduped) are
  written into `memorytokens` with the record. The
  embedding is computed at write time and stored by
  `MEMORY_EMBEDDINGSET` — the vector serialised as
  float32 little-endian and encrypted like every payload,
  AAD-bound to its row and recordtype; one row per
  experience, so a re-embed under a changed model
  replaces it.
- **Embedding metering**: every embedding call (the
  write-time one and each retrieval query) goes through
  one helper that reports it via the existing outbox
  path with stage `embedding` and units = the call's
  `prompt_eval_count`, request ids prefixed `emb-`. The
  outbox and the metering module learned the stage:
  `MEMORY_OUTBOXADD` and `YVONTAAPI_USAGEREPORT` take it
  as a parameter now (the `llm` caller passes its own),
  and the sender sends the row's stage. Nothing about the
  conversation ever waits on the API: reports persist in
  the outbox first, as step 3 settled.
- **Retrieval** (`memory.c` `MEMORY_RECALL` + `brain.c`
  `BRAIN_RECALL`): on each new human text that reaches
  the LLM path, at the prompt-assembly moment, the query
  is the new text plus the current feeling (the strongest
  live feeling's main, else the mood's; and the live
  valence). Hard filters first: only the clone's own
  experiences (`lifeowner = 'clone'`) are candidates at
  all — the filter is inside the candidate queries, so a
  biography import can never surface here. The candidate
  set is the union of the blind-index keyword hits and a
  bounded slice of the most important and the most
  recent experiences (`recallcandidates`, default 200).
  Each candidate is decrypted in-process and scored with
  the section 5.3 weights — 0.40 cosine (only a vector
  stored under the current `embedmodel` counts) + 0.25
  emotion match (same main 1, same valence sign 1/2, a
  neutral side 1/4, opposite valence 0) + 0.15 keyword
  (share of the query's distinct content words found) +
  0.10 importance/100 + 0.10 recency (halving every 30
  days lived, 7 days thought) — the weights configurable
  as the integer-percent keys `weightvector`,
  `weightemotion`, `weightkeyword`, `weightimportance`,
  `weightrecency`. The top `recalltop` (default 3) are
  rendered into the system message after the invars
  lines, under "Things you remember that may matter
  now:", each with its provenance label
  `(your own life, lived, <date>)`. The brain logs the
  recall count, top score and milliseconds per turn, and
  one line per recalled memory with all five components.
- **Config**: `embedmodel`, `recallcandidates`,
  `recalltop` and the five `weight*` keys, in
  `brains.conf.example` under a layer-3 section, in the
  env override list like every key. No new tables.

## Decisions taken while building (design ambiguities)

- **"Origin conversation" is `lived`.** The task text
  for this layer said origin=conversation; the design
  (section 4.2) and the schema's enum know only `lived`
  and `thought`. A completed visit is realised as origin
  `lived`, kind `event`, source `direct` — the
  conversation-ness is the kind and the source, and
  thought experiences stay reserved for the think-loop
  layer, as the design orders them.
- **Agency `mine`.** The clone took part in the visit —
  he spoke and was spoken to — so the episode's agency
  is `mine` read with lifeowner `clone` (section 4.2:
  agency is read together with whose life it is).
- **Importance 50 for a visit.** The design gives
  per-signal importance to goals and facts, not to a
  lived episode; 50 is the scale's middle, and the
  consolidation layer (later) re-ranks what time proves
  mattered. Stated here so the number is a decision, not
  an accident.
- **A textual-link gate on surfacing.** Section 5.3
  scores five components; read literally, a fresh,
  important memory could surface on importance + recency
  alone, with no relation to what is being said. This
  layer surfaces a memory only when it is textually
  linked to the query (vector similarity above zero, or
  at least one keyword hit); emotion, importance and
  recency then rank the linked memories. The unprompted
  surfacing of a feeling (section 5.3's retrieval on a
  tick) belongs to the think loop, which does not exist
  yet — it is not silently folded into conversation
  recall here.
- **The outbox enum widening.** The datamodel's Appendix
  A predates decision 5: its outbox stage enum holds only
  `llm`. The schema Brains creates now carries
  `ENUM('llm','embedding')`, and databases step 3 created
  are widened in place at connect (`ALTER TABLE outbox
  MODIFY ...`, a no-op rewrite on fresh databases; the
  statement was verified against a hand-built old-enum
  table). The API has accepted the `embedding` stage
  since the platform piece was built; nothing else about
  the outbox changed.
- **The visit text is the turns, not a summary.** The
  design's episode text in this layer is the visit's own
  words (section 10's "last Sunday's episode retrieved");
  summarising a visit into prose is consolidation's work
  (a later layer) and would need an LLM call per visit.
  The buffer keeps a visit's first 4096 bytes; the embed
  input is capped at the same size.
- **Recency ages from `createdat`** (the encoding
  moment), read back through `UNIX_TIMESTAMP()` so the
  database's own clock writes and reads it consistently;
  `eventtime` equals it for a lived visit in this layer.
- **Query embeddings are metered too.** "One usagereport
  per embedding batch" — each call here embeds one text,
  so each call is one report; the suite proves the
  multiset of reported units equals the multiset of the
  mock's per-call counts, queries and visit embeddings
  alike.

## Lines that prove the layer is live

From the retrieval suite's own runs (mock Cortex):

```text
brain: visit of participant 3 stored as experience 1 (emotion anticipation/attentiveness 44, valence 0)
brain: metered the visit embedding: 189 embedding units (requestid emb-2-1797730854-30-b8c57466, via outbox)
brain: experience 1 embedded (768 dimensions, model nomic-embed-text)
brain: recall: 0 memories surfaced for participant 5 (top score 0.00, 3 ms)
brain: recall: 1 memory surfaced for participant 5 (top score 0.52, 3 ms)
brain: recall: experience 1 score 0.52 (vector 0.04, emotion 1.00, keyword 0.67, importance 0.50, recency 1.00)
```

and the captured system message of that later turn —
the Sunday visit recalled into the prompt, with its
provenance, after a restart and with the visit's first
turn long out of the history window:

```text
Je bent Kloon Karel, een vriendelijke kloon.
Your name is Kloon Karel.
You are talking with Henk Human.
Right now you feel attentiveness.
You are rested.
Things you remember that may matter now:
- (your own life, lived, 2026-12-20) Henk Human: Ik kom zondag bij mijn vader op bezoek, we drinken koffie bij de perenboom. Kloon Karel: De mock geeft antwoord. ...
```

## Tests

- **New suite** (`tests/test_brains_retrieval.py`, the
  step-3 full stack; the mock Cortex gained `/api/embed`:
  API-Key enforced, unknown model 404, deterministic
  768-dimension bag-of-content-words vectors, every embed
  request dumped for its token counts): **20/20** on
  Release and on ASan — a distinctive Sunday visit stored
  as one experience (ciphertext payload — neither
  "perenboom" nor "vader" in the raw bytes — one
  embedding row of dimension 768, 45 blind-index tokens);
  the snapshot anticipation after seven addressed turns;
  after a restart, an unrelated cue surfacing 0 memories
  with the marker word nowhere in the prompt, and a
  related cue surfacing the visit into the prompt's
  recall block; the emotion ranking (a friendly visit,
  snapshot anticipation, against a barged-into visit on
  the same topic, snapshot surprise after the startle
  appraisal — the barged visit's own Brains ran on the
  speech Axon for a real barge-in; the live state was
  reset through the state table between visits as
  fixture surgery — and in the deciding conversation the
  anticipation experience ranks first, emotion component
  1.00 against 0.00); the metering proof (the multiset
  of the API's stage=`embedding` units equals the
  multiset of the mock's embed-input token counts at
  every checkpoint: 8 calls after phase 1, 10 after
  phase 2 — none lost, none doubled); and the failure
  phase (unknown embed model: conversation unaffected,
  experience stored vectorless with tokens, later
  recalled by keyword with vector component 0.00, zero
  embedding reports).
- **Regression**: step-1 suite **8/8**, step-2 suite
  **13/13**, step-3 suite **20/20**, inner-state suites
  **13/13** (including the C unit test) — Release and
  ASan, `-Wall -Wextra`, zero warnings on both builds.

## Not tested

- **Real embedding vectors.** The mock's vectors are a
  bag of content words: they prove the plumbing, the
  scoring and the ranking mechanics, not semantic
  similarity. Whether `nomic-embed-text` on Dirk's Cortex
  ranks a paraphrase above a word-twin is only provable
  on his machines, with the real model — the vector
  component here (0.04 on the related cue) is the mock's
  dilution across a long visit text, not a property of
  the real model.
- **Latency at scale.** Recall took 2–3 ms per turn
  against a handful of experiences. The candidate bound
  (200) caps the decrypt-and-score work, but a memory of
  thousands of experiences under the real model — where
  the query embedding itself is a GPU call — is Dirk's
  machine's measurement to make.
- **Backfill.** A vectorless experience is never
  re-embedded by this layer (the design's section 9.4
  names backfilling when the service returns); nothing
  here schedules it. It stays findable by keyword and
  emotion meanwhile.
- wss/TLS, two Brains in one reality, reconnect —
  unchanged from the earlier steps: not built, not
  tested.

# Brains build log — v2 layer 4: the think loop

The fourth layer of the v2 build order (design v2 section
12, item 4): "think.c — tick, candidates, ONE thought type
first: reflection, thought experiences, budgets and caps."
It builds on layer 2's emotion/body appraisal (the
praise/criticism events section 3.3 deliberately left
unwired for this layer) and layer 3's experiences store
(origin `thought` now gets used) and retrieval (which can
surface a thought to the clone himself).

## What was built

- **The think module** (`think.c`/`think.h`): a worker
  thread with its own CORTEX and its own MEMORY handle
  (one handle, one thread — the metering sender's
  precedent), created in `BRAIN_MEMORYCONNECT` once the
  step-3 setup stands, and only when the Cortex route is
  live: thoughts live nowhere but the encrypted store
  (decision 1), so without a model there is nothing to
  think with and without the store nowhere private to put
  a thought. A think-handle failure degrades thinking
  only; the conversation continues. The main thread hands
  the loop its weather once a second (`BRAIN_THINKSTEP`:
  presence, conversation state, whether a reply is being
  generated, and the rendered emotion/body invars lines
  plus the snapshot a stored thought will carry — the
  visit store's snapshot construction was factored into
  `BRAIN_SNAPSHOT` for both callers) and drains its
  appraisal outcomes there.
- **The tick and its candidates** (section 2.6, decision
  2's rates): a timed wait is the tick
  (`thinktickseconds`, default 5). A completed
  conversation turn posts a turn job that wakes the
  worker at once — in conversation it thinks MORE often.
  Idle, the worker reflects at most once per
  `thinkidleseconds` (default 180) — LESS often — on the
  oldest lived experience among the newest 16 that it has
  not reflected on yet. While the clone's own reply is
  being generated the worker takes nothing at all
  (section 2.6 allows only cheap steps during the own
  turn). Each piece of work is at most ONE reflection:
  the think model (`thinkmodel`, defaulting to the
  `llmmodel` — decision 6) is asked for a short
  first-person reflection over the material, with the
  current feeling and body lines in front of it; a
  trailing `Proposal:` part is split off and recorded on
  the thought experience — and nowhere else (decision 7:
  thinking never sends a chat package; speaking still
  happens only through the conversation path).
- **Thought experiences** (`memory.c`
  `MEMORY_THOUGHTADD`, `MEMORY_RECENTEXPERIENCES`): a
  thought is an `experiences` record — lifeowner `clone`,
  origin `thought`, kind `reflection`, agency `mine`,
  importance 30 (section 4.3's lower default; a lived
  visit stores 50), source `direct`, certainty `inferred`
  (a reflection is the clone's own reading, not a
  witnessed fact) — whose encrypted payload carries the
  thought text, the proposal, the trigger, the ids it
  reflects on as `links`, who it is about, and the same
  emotion+body snapshot shape as a lived experience. The
  blind-index keyword tokens over text and proposal are
  written with the record, and the thought is embedded
  best-effort (metered under the `embedding` stage, like
  layer 3's visit embedding), so layer 3's retrieval
  finds it by word and by vector alike.
  `MEMORY_RECENTEXPERIENCES` is the candidate read: the
  newest experiences of one origin, decrypted in-process.
- **Praise/criticism** (section 3.3's closing
  assignment): after a completed turn, the turn job first
  classifies the exchange with one small call (counted
  against the same per-conversation cap) whose prompt
  demands exactly one word. Only an exact `praise` or
  `criticism` answer posts an outcome; the main thread
  drains outcomes in `BRAIN_THINKSTEP` and fires
  `EMOTION_APPRAISE` with the reasons "the think loop
  heard praise/criticism in the last exchange" — the
  EMOTION struct never leaves the main thread. Anything
  else (neutral, a sentence, a refusal) fires nothing.
- **Budgets and caps** (section 9.2): `thinkbudgetperhour`
  (default 20000) hard-caps idle thinking per rolling
  hour; `thinkmaxperconversation` (default 4000) caps a
  conversation's classification + reflections;
  `thinkmaxtokens` (default 256) caps one thought's
  output (a new per-instance `maxtokens` on CORTEX, sent
  as Ollama's `options.num_predict`; the reply path
  leaves it 0); `consolidationbudgetpernight` (default
  30000) caps the droom. A budget of 0 is a hard off for
  its kind of thinking. The counters (hourly window,
  per-conversation spend, nightly spend, last reflected
  experience, thought count) persist in the encrypted
  `thinkstate` state row (section 9.3's think-budget
  counters), so a restart keeps the budgets honest. When
  the metering balance cache reads zero, all think LLM
  work stops — thinking is cut first (section 9.2's
  degradation order); the conversation is never starved
  for it.
- **The droom** (decision 2): one short nightly
  processing window, opening `thinkdroomstart` minutes
  after midnight local (default 180 = 03:00) for
  `thinkdroomminutes` (default 30; a window may run past
  midnight and still belongs to the evening it opened
  on). Inside it, idle thinking runs at the tick cadence
  and spends against the nightly cap instead of the
  hourly budget. Window open/close and a spent nightly
  budget are logged as existence signals.
- **Aborts**: a final transcript (`BRAIN_REPLY`) and
  Axon's barge-in signal both call `THINK_ABORT`. An
  aborted thought is abandoned — not stored, not metered,
  not queued in front of the reply (the design's
  aborted-turn rule). The CORTEX abort flag is cleared as
  each think chat starts, the reply path's own pattern:
  an abort belongs to the thought in flight at that
  moment.
- **Metering**: every completed think call is reported
  stage `llm` through the step-3 outbox (requestid prefix
  `thk-`, units = Ollama's prompt+eval counts, persisted
  before sending, exactly once). A failed call and an
  aborted call are never reported.
- **Privacy** (decision 1, hard line): thought CONTENT
  is never logged, never sent anywhere, never readable
  through any interface. Every think log line carries
  existence signals only — counts, type, trigger kind,
  durations, token units — exactly what the design
  allows a steward to see. The thought text exists only
  inside the encrypted experiences store.
- **Config**: `thinkmodel`, `thinktickseconds`,
  `thinkidleseconds`, `thinkbudgetperhour`,
  `thinkmaxperconversation`, `thinkmaxtokens`,
  `consolidationbudgetpernight`, `thinkdroomstart`,
  `thinkdroomminutes` — defaults in code, a layer-4
  section in `brains.conf.example`, env overrides like
  every key. No new tables; the `thinkstate` row joins
  the existing state rows.

## Decisions taken while building (design ambiguities)

- **Turn reflections carry no `links`.** The exchange's
  own experience is only stored when the visit ends —
  after the reflection — so there is no experience id to
  link yet. The trigger (`conversation turn`) names the
  source instead. Idle and droom reflections DO link the
  experience they reflect on (one link: the candidate).
- **The droom spends against
  `consolidationbudgetpernight`.** That key is the
  design's only nightly budget (section 9.2 names it for
  the nightly consolidation); the droom IS this layer's
  nightly processing, so it draws on the same key. The
  full consolidation of a later layer will draw on it
  too — stated here so the sharing is a decision, not an
  accident.
- **Idle candidates are lived experiences only.**
  Reflecting on thoughts — reading back what he thought
  and judging it — is the review step's work (layer 5),
  not this layer's; the idle scan reads origin `lived`
  and takes the oldest unreflected one first, in the
  order it was lived.
- **The conversation gap is a named constant (600 s).**
  The design gives the per-conversation cap, not when a
  conversation counts as a new one for it; turns landing
  within ten minutes of each other share the cap, and
  the visitor leaving resets it at once.
- **A completed classification stands even when the
  reflection after it is aborted.** The classification
  finished and was metered before the abort landed; the
  aborted reflection itself is neither stored nor
  metered. Metering follows completed work, per call.
- **The older suites pin the think budgets to 0.** The
  step-3, inner-state and retrieval suites assert exact
  report/experience counts for their own layers; their
  configs now set `thinkbudgetperhour=0`,
  `thinkmaxperconversation=0` and
  `consolidationbudgetpernight=0` — a budget of 0 is the
  design's own hard off — so the loop, though created,
  never calls the model there. Their checks are
  unchanged; the think suite tests the loop with real
  budgets.

## Lines that prove the layer is live

From the think suite's own runs (mock Cortex) —
existence signals only, as the design prescribes:

```text
think: loop created (model gemma2:2b, tick 1 s, idle one thought per 2 s, hourly budget 36 tokens, per-conversation cap 0 tokens, per-thought cap 256 tokens, droom 03:00 for 30 min under a nightly cap of 0 tokens)
think: counters loaded (0 thought(s) so far, last reflected experience 0)
think: thought stored (reflection, trigger idle experience, experience 2, 18 llm tokens, 403 ms)
think: the hourly think budget is spent (36 of 36 tokens); idle thinking waits for the next window
think: the last exchange classified as praise; the appraisal fires on the main thread
emotion: appraised satisfaction +14 -> 14 (the think loop heard praise in the last exchange)
think: the last exchange classified as criticism; the appraisal fires on the main thread
emotion: appraised guilt +10 -> 10 (the think loop heard criticism in the last exchange)
think: thought abandoned (a conversation event took the floor); nothing stored, nothing metered
think: the droom window is open (one short nightly processing period, budget 18 tokens)
think: thought stored (reflection, trigger the droom, experience 2, 18 llm tokens, 403 ms)
think: the droom's nightly budget is spent (18 of 18 tokens); no more thoughts tonight
```

## Tests

- **New suite** (`tests/test_brains_think.py`, the
  step-3 full stack; the mock Cortex routes the think
  loop's two call shapes on their system messages — a
  classification answering one word from the visitor's
  text, and a reflection with known marker sentences
  built from the material's longest content word, slow
  when the material says "langzaam"): **22/22** on
  Release and on ASan. It proves: idle thinking producing
  thought experiences at the configured cadence and
  stopping dead at the hourly budget (36 tokens = exactly
  two 18-unit calls, then the budget line, and no third
  thought minutes later); the in-conversation cadence
  (one reflection per completed turn, within seconds)
  against a 600 s idle interval producing none; privacy —
  the mock's thought marker text appears NOWHERE in
  Brains' full log output and not in the raw payload
  bytes, while `origin='thought'` rows stand in the
  encrypted store; silence while idle — the observer
  human receives no chat package during the whole
  idle-thinking phase; a reflection on an earlier visit
  recalled by layer-3 retrieval after a restart (the
  captured prompt carries the thought's marker text,
  labelled `(your own life, thought, <date>)`); metering
  exactly once per completed think call (stage `llm`,
  prefix `thk-`, 18 units each — six reports for three
  turns' classifications + reflections), and an aborted
  think (a new turn taking the floor mid-thought) neither
  stored nor metered — the totals land on 9 reports and
  4 stored thoughts, not 10 and 5; praise firing the
  praise appraisal (`satisfaction +14`, think-loop
  reason), criticism firing the guilt appraisal
  (`guilt +10`), an uncertain classification firing
  nothing; and the droom (window set to the current
  minute) thinking at the tick cadence under its nightly
  cap of 18 — exactly one thought, then the
  nightly-budget line.
- **Regression**: step-1 suite **8/8**, step-2 suite
  **13/13**, step-3 suite **20/20**, inner-state suite
  **13/13** (including the C unit test **25/25**),
  retrieval suite **20/20** — Release and ASan,
  `-Wall -Wextra`, zero warnings on both builds.

## Not tested

- **Real thought quality.** The mock's reflections are
  marker sentences: they prove the plumbing, the storage
  shape, the budgets and the recall — not what a real
  model makes of a visit. What `gemma2:2b` (or the
  `thinkmodel` Dirk picks) actually reflects, and
  whether its proposals read sensibly, is only provable
  on Dirk's machines with the real Cortex.
- **The droom at a real night hour.** The suite opens
  the window at the current minute instead of waiting
  for 03:00; the window arithmetic (including the
  past-midnight wrap and the one-night counting) is the
  same code path, but no run has crossed a real midnight
  with it.
- **Load and simultaneity.** Two humans conversing in
  overlapping turns, and think work under a busy Axon,
  are untested — as with the earlier layers. wss/TLS is
  likewise still untested, unchanged from step 1.

# Brains build log — v2 layer 5: goals and the review step

The fifth layer of the v2 build order (design v2 section
12, item 5): "goals.c, the review step, wishes,
frustrations and insights as thought types, the goal
slot in prompt assembly." The goals design is section 6
(the record shape with its mandatory `why`, importance
versus computed priority, the sources, the review
cycle); the review step itself is section 2.5 — the
operational form of "ik denk dus ik besta". It builds
on layer 4's think loop (the review hooks into its
cadence and budgets — extended, not duplicated), layer
2's appraisal (frustration, pride and the joy of an
insight are emotion outcomes of the review), layer 3's
experiences store (the new thought types live there)
and step 3's `goals` table (created in the schema then,
first written now).

## What was built

- **The goals module** (`goals.c`/`goals.h`): the
  clone's goal set, held in memory over the memory
  module's `goals` table (filing labels in plaintext —
  importance, horizon, timestamps — and all personal
  content, text and `why` included, in the encrypted
  payload, per the datamodel). A goal record carries
  its text (the clone's own words), its mandatory
  `why` (the source thought's id and text — the store
  refuses a goal with no reason or no source), an
  importance of 1–100, a horizon
  (`today`/`soon`/`someday`), a status
  (`active`/`paused`/`done`/`dropped`, the last two
  with a reason kept), a blocked count, and the person
  it is about when it is about someone. Priority is
  never stored as an opinion: it is computed —
  importance × urgency × opportunity (section 6.1) —
  and re-computed at every review. A goal is never
  deleted; done and dropped are states with reasons.
  The module also renders the prompt's goal slot: the
  top three active goals by priority, in the invars'
  situation-not-order shape ("What you want most right
  now: …", "Also on your mind: …").
- **The goals store** (`memory.c`): `MEMORY_GOALADD`,
  `MEMORY_GOALSLOAD`, `MEMORY_GOALUPDATE` over the
  step-3 `goals` table — payload format and AAD exactly
  as the other content tables. A payload that fails its
  tag on load marks the goal set broken and the review
  stays off, the canary discipline of step 3. Typed
  thought writes (`MEMORY_THOUGHTTYPEDADD`) generalise
  layer 4's thought write to the datamodel's thought
  kinds, validated against the eight; the recent-
  experiences read now also returns a thought's
  proposal, which the review needs.
- **The review step** (`think.c`): on the think loop's
  cadence — at a conversation's end (charged to that
  conversation's pool, after its last turn job when both
  land in one wake), in the droom (nightly pool), and
  after every five stored thoughts on the idle path
  (that path's pool) — the worker reads its unreviewed
  thoughts (oldest first, at most twelve) plus the
  active goals, and makes ONE think-model call whose
  system prompt names the verdict lines verbatim:
  `Goal: From: T<n> | Importance: … | Horizon: …
  [| About: …] [| Text: …]`, `Insight: …`,
  `Blocked: G<n> | <note>`, `Done: G<n>`,
  `Drop: G<n> | <reason>`, `Importance: G<n> | <n>`,
  or the single line "Nothing to change." The answer is
  parsed mechanically and applied by rule — the model
  proposes, the rules dispose:
  - a `Goal:` verdict is honoured only when its source
    thought is a wish, frustration or insight from the
    chain just read; the aim is the wish's own proposal
    text (a `Text:` field serves the other two sources)
    and the `why` is the source thought itself. One
    wish promotes once. No other path creates a goal —
    in particular nothing in the conversation path
    does: a visitor may inspire a wish, but a goal is
    the clone's own or it is nothing (section 6.2).
  - an `Insight:` verdict is stored as an `insight`
    experience, linked to every thought in the chain,
    embedded like any thought, and posts the insight
    appraisal (below).
  - a `Blocked:` verdict counts one block on the goal.
    The third block of an episode stores a
    `frustration` experience (its text is the verdict's
    own note, or the goal's own words when the verdict
    carries none) and posts the frustration appraisal;
    the counter then resets, so three fresh blocks make
    a new episode and a new frustration — a goal never
    rots silently, and never screams twice about the
    same wall.
  - `Done:`/`Drop:` close the goal in its state, with
    the reason kept; `Importance:` adjusts the number
    the next re-score uses.
  After the verdicts, every active goal is re-scored
  and persisted (presence alone can move a priority),
  the goal slot is re-rendered, and the review's
  counters persist in the encrypted `thinkstate` row.
  An aborted or failed review applies nothing, is
  metered never (the aborted-turn rule), and leaves the
  since-review counter standing, so the next wake
  retries it rather than waiting for five fresh
  thoughts. A completed review is metered once, stage
  `llm` through the outbox like every think call
  (requestid prefix `thk-`, its own metering line).
- **Wishes** (`think.c`): a reflection whose proposal
  starts with `Goal:` is stored with kind `wish`
  instead of `reflection` — the proposal discipline of
  layer 4 unchanged, the thought type is what the
  proposal says it is. Wishes are how goals are born:
  never from a single turn's direct write, always
  through the review.
- **Appraisal outcomes** (`brain.c`): the review's
  three outcomes are posted to the main thread and
  fired there, through the same drain as layer 4's
  praise and criticism — a third block raises
  `frustration` (+14, "the review found a goal blocked
  for the third time"), an insight raises `delight`
  (+10) and `curiosity` (+10, "the review step found a
  new connection in his thoughts"), a completed goal
  raises `satisfaction` (+14, "a goal of his was
  achieved") — section 3.3's thoughts-and-goals source,
  through the EMOTION_RAISE primitive, with its
  saturation (a raise against an already-high nuance
  lands smaller, as the taxonomy prescribes).
- **The goal slot in the prompt** (`brain.c`): the
  think worker's rendered slot is ferried to the main
  thread once a second with the weather (which now also
  carries the present peers' names — the review's
  opportunity input), and `BRAIN_BUILDREQUEST` renders
  it into the system message between the invars lines
  and the recall block — section 4.4's order. Goals
  also bias the idle loop: an unreflected experience
  that shares a content word with the top goal is
  reflected on first (section 6.4 — idle thoughts are
  disproportionately about active goals).
- **Privacy, unchanged and extended**: goal and thought
  content is never logged — the log carries counts,
  ids, importance and priority numbers, and verdict
  kinds only — and never leaves the encrypted store.
  Nothing about goals is exposed on any interface.

## Decisions taken while building (design ambiguities)

- **The formula's numbers.** Section 6.1 gives the
  priority formula's shape — importance × urgency ×
  opportunity, urgency from the horizon, opportunity
  from whether the person the goal is about is here —
  but no numeric scales. The reading taken, stated
  here so it can be corrected in one place: urgency
  today 1.0, soon 0.6, someday 0.3; opportunity 1.0
  when the goal's person is present, 0.4 when absent,
  1.0 when the goal is about nobody in particular.
- **The verdict line protocol.** The design says the
  review examines the thought process and its results
  are stored; it does not prescribe a wire shape for
  the model's conclusions. The line protocol above is
  the same discipline as layer 4's one-word
  classification and proposal split: a narrow, named
  format the prompt states verbatim and the code parses
  mechanically, so a rambling or inventive answer
  changes nothing. (One parser subtlety the suite
  caught: `Importance:` is both a verdict and a field
  inside a `Goal:` verdict — it opens a segment only
  when a goal reference follows it.)
- **Review triggers.** The design places the review in
  the loop's cadence without a count. Taken: at a
  conversation's end, in the droom, and after every
  five stored thoughts on the idle path — five being
  small enough that a returning wish is judged the
  same day it forms, large enough that the review is
  not a second think loop. No new config keys: the
  design names none for goals or the review, and the
  review draws on the existing think budgets, so at
  zero budgets there is no review and there are no
  goals.
- **§6.2's other sources are not built yet.** Promise
  goals (a promise made in conversation, agency `mine`)
  and person-model-gap goals are named in section 6.2
  but not built in this layer: a promise only binds
  once the decide step (v1 step 4, arbitration) exists
  to hold the clone to it, and person-model gaps belong
  with the persons/self layers. Wishes, frustrations
  and insights — the sources this layer's thought types
  cover — are built. Likewise the review's §2.5
  outputs that belong to the self layer (profile
  updates under §8's evidence rules, the continuity
  line for the self-narrative) are not built here; the
  review produces insights, goal updates and the
  blocked/frustration outcomes.
- **The `paused` status has no producer yet.** The
  store and the lifecycle carry it (a status with a
  reason, re-score-exempt like the other non-active
  states), but section 6.3's pausers — consent,
  world rules, a steward's instruction — have no
  channel into Brains in this layer; nothing pauses a
  goal until the world model and the steward path
  exist. Stated plainly so the gap is a decision, not
  an oversight.
- **Persons are matched by name.** A goal's
  opportunity turns on whether its person is present,
  and presence on the built Axon's wire carries names,
  not API user ids — the same wire limit step 3
  recorded for the persons table. The about-name is
  matched on word boundaries against the present
  peers' names.
- **A suite-found harness note.** The goals suite
  parks the droom window three hours ahead in every
  phase: inside the window, idle thinking draws on the
  nightly pool (here capped at 0), so a suite run that
  happens to start in the default 03:00 window would
  see no idle thoughts at all. That is the design's
  droom behaviour, not a defect — the layer-4 suite's
  phases do not park the window and can show the same
  symptom if run in that half hour.

## Lines that prove the layer is live

From the goals suite's own runs (mock Cortex) —
existence signals only, as the design prescribes:

```text
goals: 1 goal(s) loaded, 1 active (top goal 1 at priority 42.0)
think: thought stored (wish, trigger idle experience, experience 2, 18 llm tokens, 303 ms)
goals: goal 1 created from thought 2 (importance 70, horizon soon, priority 42.0)
think: review complete (5 thought(s) read, 1 directive(s) applied, 1 goal(s) re-scored, 18 llm units)
think: metered review: 18 llm units (requestid thk-2-…, via outbox)
goals: goal 1 importance 70 -> 90 (the review's adjustment)
goals: goal 1 priority 42.0 -> 54.0 (importance 90, urgency 0.6, opportunity 1.0)
goals: goal 1 created from thought 2 (importance 70, horizon soon, priority 16.8)
goals: goal 1 priority 16.8 -> 42.0 (importance 70, urgency 0.6, opportunity 1.0)
goals: goal 1 blocked (count 1 of 3)
goals: goal 1 blocked (count 3 of 3 - the frustration is due)
think: review: goal 1 blocked for the third time - frustration stored (experience 15)
emotion: appraised frustration +14 -> 14 (the review found a goal blocked for the third time)
think: review stored an insight (experience 16, linked to 2 thought(s))
emotion: appraised delight +10 -> 10 (the review step found a new connection in his thoughts)
goals: goal 1 is now done
emotion: appraised satisfaction +14 -> 62 (a goal of his was achieved)
```

## Tests

- **New suite** (`tests/test_brains_goals.py`, the
  step-3 full stack; the mock Cortex extended for this
  layer — two reflections come back as wishes ending in
  a `Proposal: Goal: …` line, and the review call,
  routed on its system message, is answered by a
  mechanical reviewer that computes its verdicts from
  the review's own T…/G… listing): **26/26** on Release
  and on ASan. It proves: a returning wish becoming a
  goal with a `why` through the review (the creation
  line names the source thought), stored encrypted (the
  raw payload holds neither the goal text nor the wish
  text), a later review's material rendering the goal
  together with its why, and — after a restart — the
  goal slot line standing in a conversation's captured
  prompt; the priority formula moving exactly as
  prescribed (created at 70 × 0.6 × 1.0 = 42.0; an
  importance verdict of 90 moving it to 54.0; a goal
  about an absent person created at 70 × 0.6 × 0.4 =
  16.8, re-scored to 42.0 by a review that runs while
  that person is present); three blocked reviews
  producing exactly one frustration (the experience and
  the appraisal), a fourth block opening a new episode
  without a second frustration; the insight verdict
  storing an insight experience with the delight +
  curiosity appraisal; a goal completed by verdict —
  done as a state, its row still stored — and surviving
  a restart as done, with no slot in the prompt; a
  visitor directly ordering a goal in conversation
  creating NO goal (the conversation-end review ran and
  the goals table stayed empty); and review work
  metered once per review call (five reflections and
  one review = six `thk-` reports of 18 units in the
  idle phase), with all think budgets at 0 producing no
  thoughts, no review, no goals and no metering.
- **Regression**: step-1 suite **8/8**, step-2 suite
  **13/13**, step-3 suite **20/20**, inner-state suite
  **13/13** (including the C unit test **25/25**),
  retrieval suite **20/20**, think suite **22/22** —
  Release and ASan, `-Wall -Wextra`, zero warnings on
  both builds. (The think suite's one red run during
  this layer's work was the droom-window symptom noted
  above — the suite started inside the default 03:00
  window with a nightly cap of 0 — and it passed clean
  on re-run outside the window; no think-suite check
  was changed.)

## Not tested

- **Real review quality.** The mock's reviewer is
  mechanical and the mock's wishes are scripted: the
  suite proves the promotion discipline, the formula,
  the storage and the metering — not what a real model
  makes of its own thought process. Whether
  `gemma2:2b` (or the `thinkmodel` Dirk picks) returns
  wishes worth promoting and verdicts worth applying,
  and how its free-form answers behave against the line
  protocol, is only provable on Dirk's machines with
  the real Cortex.
- **The unbuilt §6.2 sources and the `paused`
  producer**, as recorded under Decisions: promise
  goals await the decide step, person-model-gap goals
  the persons/self layers, and goal pausing a consent
  or steward channel that does not exist yet.
- **Load and simultaneity**, as with the earlier
  layers; wss/TLS likewise still untested, unchanged
  from step 1.


# Brains build log — v2 layer 6: the world model

The sixth layer of the v2 build order (design v2 section
12, item 6): "worldmodel.c: entities, property lists,
consequence table, prediction; body consequences go
live — the coffee test." The world model design is
section 7: perception without pixels — the clone holds
the world as entities (himself, nearby participants,
nearby smart objects, the room/place) and every entity
is a property list; a data-driven consequence table
maps property patterns to body effects, appraisal and
affordances; consequences are evaluated before contact
as prediction and at contact as outcome; and time
passes in the model. It builds on layer 2's body and
emotion modules (the consequence table applies through
their entry points — two small additions, below), on
the step-1/2 wire (presence, speaking and nearby-state
packages Brains already receives), and on the Yvonta
API's map endpoint, which Axon's client already proved.

## What was built

- **The world model module** (`worldmodel.c`/`worldmodel.h`):
  entities as property lists in the design's shape —
  kinds self / human / clone / object / room; properties
  are numbers with the unit in the key (`temperaturec`,
  `distance`), flags carried as 0/1 (`drinkable`,
  `seat`), or short texts (`contents`, `state`). Bounded
  live state: 48 entities, 16 properties each, 64 rooms.
  The model writes nothing to the memory store — the
  datamodel is explicit that the world model is built
  from perception and what persists of it persists as
  experiences, facts and skills; there is no entity
  table, and none was added.
- **Live channels in.** Presence (type 9) creates and
  removes participant entities; speaking (type 10) sets
  the `speaking` property; nearby state (type 4) keeps
  positions, heading, speed, state word and room
  current, with the distance computed from the positions
  Axon carries. The radii are Axon's decided reality
  rules: nearby 30 m (what the type-4 packages carry at
  all), hearing 20 m (the social band of §7).
- **The map fetch.** The `yvontaapi` module gained the
  one non-JSON-RPC call, mirroring Axon's client:
  `GET {apibaseurl}/v1/worlds/{id}/map/geometry` with
  the `Api-Token` header and `If-None-Match` against the
  stored hash (200 = geometry + its ETag, 304 = unchanged,
  404 = no published map). Brains fetches once, in the
  step-3 setup next to the clone-record fetch, and takes
  the geometry into the model: the rooms in the JSON's
  own order — the wire's room number is that order + 1,
  exactly as Axon's parser numbers them, so a state
  package's room resolves to a named room here too.
- **The clone's own entity.** Axon's nearby updates
  never include the receiver, so no package ever places
  the clone himself. The welcome does: `WORLDMODEL_SEEDSELF`
  places the self entity at the welcome's spawn (the
  brain's own `ownx/owny/ownz` were always seeded the
  same way; Brains is stationary in the built steps, so
  the spawn stays his position). His room is resolved
  from the loaded map's boxes — the first box in the
  geometry's order holding his position — at seed time
  and again when the map lands (the live order is
  welcome first, map second). A state package naming
  the clone (`WORLDMODEL_SELFUPDATE`) always wins over
  both the seed and the resolution, including across a
  refetch. Only the box shape is resolved; Axon stays
  authoritative for everything the wire carries.
- **The consequence table** (§7.2, as data — two contact
  rows quoted from the design, plus the seat rule in the
  affordances): a contact temperature at or over 60 °C
  burns (pain +30, tension +15; appraisal shock, then
  unease, then annoyance — §7.4's chain in the emotion
  module's own nuances); a drinkable contact between
  35–55 °C is pleasantly warm (warmth +3, comfort +5;
  appraisal contentment, landed on its lead nuance
  calm). `WORLDMODEL_PREDICT` evaluates a contact and
  returns the effects, a line stating them ("too hot —
  it would burn"), and the affordances the design
  names — take it by the handle (whose own temperature
  is evaluated separately), let it cool a while first —
  **without changing anything**. `WORLDMODEL_CONTACT`
  runs the same evaluation and applies it: pain and
  tension through the body module, warmth and comfort
  likewise (two new entry points, `BODY_WARMTHADD` and
  `BODY_COMFORTADD`, mirroring the existing pain/tension
  adds exactly), the appraisal through `EMOTION_RAISE`.
- **Time passes.** `WORLDMODEL_TICK` (driven from the
  brain's inner tick) cools anything drinkable with a
  temperature toward 21 °C room temperature on an
  exponential curve (tau ten minutes): a mug at 85 °C is
  under the burn line in about five minutes and pleasant
  in ten — waiting is a strategy the clone can use, and
  the suite's prompt shows the mug cooling live.
- **The seat affordance** (§7.2's third row): a `seat`
  entity within the nearby band, the clone standing,
  body energy under 40 → "sit on the <name> (it would
  rest you)", offered by `WORLDMODEL_AFFORDANCES`.
- **The rendering.** Prompt assembly gains the world
  block in §4.4's order — after the feeling/body invars
  lines, before the goal slot: where the clone is ("You
  are in the Living room." — a room whose map audio is
  `none` adds ", a quiet room."; a wire room without a
  map is "indoors"; room 0 is "outdoors"), then who and
  what is near, nearest first: participants as "Henk
  Human (a person, 3 m away, speaking)", objects with
  the fact that matters ("mug (85 C, too hot to hold)",
  "bench (a seat)"). Situation, never an order; empty
  when the model knows nothing.
- **The approach event.** Where layer 2 appraised a
  join from the presence package, a *crossing* is now
  appraised through the world model: a participant first
  seen outside the hearing band and then crossing into
  it raises the arrival appraisal once per crossing
  ("participant N (name) came near"), on the same
  `EMOTION_EVENT_ARRIVED` the join uses — routed through
  the model, not duplicated beside it. A first sighting
  already near fires nothing (the join appraisal covers
  it); leaving the band rearms it.

## Decisions taken while building (design ambiguities)

- **The smart-object intake is a code path, not a live
  feature — stated plainly.** §7.1 names smart-object
  data as a source; §11 decision 8 assigns it to the
  Yvonta API's map storage, and that extension is
  deferred to Afterlife (Afterlife §3A) and was NOT
  built. No map the API serves today carries objects.
  What this layer builds is the intake in the shape the
  design fixes: an `objects` array in the map JSON —
  `{key, name, position, room, properties}` — becomes
  entities unchanged, with consequences evaluated like
  any other entity's. Until a map carries objects, that
  path is exercised by the unit test and by the suite's
  own inserted geometry, not by a live world.
- **No text/NLP property extractor.** Free text is not
  a property channel in the design, and none was
  invented: properties arrive only from the wire's
  structured fields and the map's structured data.
- **The appraisal amounts are calibration, in the open.**
  §7.4 prescribes the burn's chain (shock → unease →
  annoyance) but no numbers; the raises are shock +20,
  unease +8, annoyance +6 — one noticeable event in the
  emotion module's own manner, never a flood — and the
  warm rule's calm +10, matching the contentment drip's
  landing. They live in the table as data, next to the
  design's quoted deltas.
- **The clone's room resolution is box-only.** Axon's
  own room-at also weighs circle/polygon shapes and
  priorities; the geometry format's rooms in practice
  are boxes, and this resolution serves exactly one
  thing — the clone's own room, which no package names.
  It is not a second authority: the wire's room, when a
  package carries one, is never recomputed.
- **The map is fetched once, at setup.** The map is
  static world data in the design; a failed or missing
  fetch is logged and the model runs mapless (no room
  names; the conversation is never blocked on a map —
  unlike the memory, which the clone cannot converse
  without). Refetch-on-change (the ETag is stored) is
  one call away but belongs to a step that changes maps
  under a running clone; none exists yet.
- **Persons stay linked by name.** Participant entities
  key on the Axon participant id and carry the wire's
  name; the memory's persons records stay keyed by the
  step-3 blind-index token over the name, because the
  wire still carries no API user ids. Nothing in this
  layer changes that.
- **The inner-state suite's prompt filter learned this
  layer's place clause.** Its body-line count predates
  the world rendering, whose "You are in the …" opening
  is situation, not body; the filter now excludes the
  place lines by name, with a comment. The check's
  intent (exactly one body invars line) is unchanged.

## Lines that prove the layer is live

From the world-model suite's own runs (real API, real
Axon, mock Cortex):

```text
worldmodel: map loaded for world 1: 2 room(s), 2 object(s)
emotion: appraised curiosity +10 -> 36 (participant 3 (Henk Human) came near)
brain: no world map (no published map for this world); the world model runs without one
```

And the world rendering inside a captured prompt, at
three moments of one conversation (note the mug cooling
between the second and third):

```text
You are in the Living room. Near you: Bep (a person, 0 m away); Henk Human (a person, 0 m away); bench (a seat); mug (85 C, too hot to hold).
You are in the Living room. Near you: Bep (a person, 0 m away); bench (a seat); mug (84 C, too hot to hold); Henk Human (a person, 27 m away).
You are in the Living room. Near you: Bep (a person, 0 m away); Henk Human (a person, 3 m away); bench (a seat); mug (84 C, too hot to hold).
```

## Tests

- **New C unit test** (`tests/test_worldmodel.c`):
  **33/33** — the coffee test at engine level, exactly
  as §7.4 prescribes. The mug's property list in
  (temperaturec 85, drinkable, fragile,
  handletemperaturec 40, contents coffee): the
  prediction for the side states pain +30 and tension
  +15, appraises shock +20 / unease +8 / annoyance +6,
  says "too hot — it would burn", and offers the handle
  and the wait — with the body untouched and the mug
  still at 85 °C; the prediction for the handle is
  warmth +3, comfort +5, no pain. Then the day it goes
  wrong: contact at the side lands pain 30 and tension
  +15 on the body and shock, unease and annoyance in
  the serialised emotion state; contact by the handle
  lands warmth +3, comfort +5 and contentment's calm.
  Then time: five minutes of ticks bring the mug to
  just under 60 °C, where no contact rule fires at all,
  and ten minutes bring it into the warm window, where
  the same side predicts pleasantly warm. Around the
  coffee chain: the map intake (rooms resolve by the
  wire's number, objects become entities with the
  design's properties, an unparseable geometry loads
  nothing), the approach band (far sighting, crossing,
  no refire while near, rearm after leaving, a first
  sighting already near is no approach), the seat
  affordance (offered to a standing tired clone, not to
  a rested or sitting one), the rendering (room by
  name, nearest first, empty when nothing is known),
  and the welcome seed with the room resolution (seeded
  at the spawn the map load resolves the Living room;
  a wire-named room wins across a refetch; a seed
  outside every box is outdoors).
- **New suite** (`tests/test_brains_worldmodel.py`, the
  step-3 full stack: real Yvonta API on real MariaDB,
  real Axon, real Brains, mock Cortex): **12/12** on
  Release and on ASan. The suite replaces the published
  geometry (same sha256-over-the-text hash) with a
  variant whose living room covers the entry spawn —
  where the API places everybody, the clone included —
  and which carries the §3A objects array (the design's
  mug, a bench). It proves: the map fetch from the real
  API landing in the model (log evidence above); the
  prompt's world rendering with the room by name, a
  participant's live distance (0 m at the shared spawn,
  27 m after he walks out of the hearing band, 3 m
  after he returns), the mug too hot to hold and the
  bench a seat; the approach appraisal firing exactly
  once at the band crossing and not on leaving or on
  staying near; and a second phase with the mapversions
  row deleted, where the fetch 404s, Brains logs it and
  runs on without a map, and the conversation still
  works with the rendering fallen back to the wire's
  own word ("You are outdoors.").
- **Regression**: step-1 suite **8/8**, step-2 suite
  **13/13**, step-3 suite **20/20**, inner-state suite
  **13/13** (including its C unit test **25/25**),
  retrieval suite **20/20**, think suite **22/22**,
  goals suite **26/26** — Release and ASan, `-Wall
  -Wextra`, zero warnings on both builds. (Two red
  runs during this layer's work were load flakes while
  suites ran in parallel with compiles — step-3 ASan
  17/20 and an inner-state 12/13 — both green on
  sequential re-run with no code change; the one real
  failure was the inner-state prompt filter meeting
  this layer's place clause, resolved as recorded
  under Decisions.)

## Not tested

- **A live smart object.** No map the API serves
  carries objects — the map extension is deferred to
  Afterlife — so the intake, and with it any live
  contact with an object, is proven against the
  design's shape in tests, not against a live world.
  Likewise `WORLDMODEL_CONTACT` has no live caller yet:
  nothing in the built channels says "the clone touched
  this" (that signal belongs to the client/world side),
  so the outcome path is engine-proven and the
  prediction path is the one that runs live, in the
  rendering.
- **A moving clone.** The self entity is seeded from
  the welcome's spawn and Brains never moves in the
  built steps; if a later step walks the clone, his own
  position must follow his intents and Axon's word —
  the self-update entry point is there, the caller is
  that step's work.
- **Real consequence quality.** The table's two contact
  rows are the design's own; what a real model makes of
  the rendering and the predictions — whether Karel
  talks about the hot mug the way a person would — is
  only provable on Dirk's machines with the real
  Cortex, as with every layer before this one.
- **Load and simultaneity**, as with the earlier
  layers; wss/TLS likewise still untested, unchanged
  from step 1.

# Brains build log — v2 layer 7: consolidation and self

The seventh layer of the v2 build order (design v2
section 12, item 7): "consolidation in the droom window
+ self.c: self-profile, traits, self-narrative,
biography hooks (import itself is layer 8's)."
Consolidation is section 4.5: in the droom the day is
replayed and settled — semantic facts distilled into
the facts table, person models updated, importance
re-ranked with the night's distance, and the
self-narrative's second volume gaining its line for the
day. The social circle is section 4.8: every person
carries two standings, the inherited one (written only
by a biography import — layer 8) and the clone's own,
which this layer maintains from his own experiences
under the movement rules. The self is section 8: the
self-profile as facts whose subject is the clone, the
character traits under their three-occasions-on-
different-days rule, and the two-volume self-narrative.
It also lands the review's last section 2.5 output —
the profile update — which layer 5 explicitly deferred
here: the review proposes, the section 8 rules dispose.

## What was built

- **The self module** (`self.c`/`self.h`, new): the
  clone's picture of himself, in the design's three
  places. The self-profile is a cache of the fact set
  (refreshed at load and after every consolidation);
  the character traits live in the encrypted `traits`
  row of the state table — name, strength 0–100, the
  evidence behind the current strength, the evidence
  still gathering toward a move in each direction, and
  the full change history (old strength, new strength,
  when, and the causing experience ids: a changed trait
  is never overwritten, the old value stays in the
  history entry). The self-narrative lives in the
  `narrativeoriginal` and `narrativeclone` state rows:
  volume 1 is created empty at load for a clone without
  a biography — it exists, and layer 8's import is what
  will fill it — and volume 2 gains one entry per
  consolidation. The module also keeps the
  consolidation cursor (the `consolidation` state row:
  last experience replayed, last night run). The trait
  rule is the module's heart: `SELF_TRAITPROPOSE`
  merges a proposal's evidence ids into the trait's
  pending list for that direction and counts the
  **separate days from the store itself** (each id's
  recording day, read through memory.c) — a trait moves
  by one small step (5) only at three separate days,
  and enters the set at 50, the unmarked middle, on its
  first evidenced proposal.
- **The facts store** (memory.c): `MEMORY_FACTADD`
  (requestid-idempotent like the experience writes —
  the consolidation day-batch's id is night + batch end
  + directive number, so a retried pass stores nothing
  twice and two passes in one night never collide),
  with the blind-index keyword tokens written with the
  record; `MEMORY_FACTSLOAD` (the whole set, superseded
  rows included and marked); `MEMORY_FACTSUPERSEDE`
  (the superseded column set, the payload gaining
  `supersededby` and the `changedby` experience ids —
  the old text stays exactly as it was, decision 3).
  The facts payload's authenticated data binds the
  record's own kind column value, as the experiences
  bind theirs.
- **Person models as whole records** (memory.c):
  `MEMORY_PERSONSLOAD` / `MEMORY_PERSONSAVE` /
  `MEMORY_PERSONHISTORYADD`. The struct carries both
  lives' plaintext circle labels and the decrypted
  model fields (knows / cares / lastmeetings / pending,
  the episode counters, the drift bookkeeping). Two
  structural guards: PERSONSAVE's UPDATE names **only
  the clone-side columns** — the inherited standing
  cannot be written through it by construction — and
  the payload's `circlehistory` is not a struct field:
  PERSONSAVE carries the stored array over verbatim,
  and PERSONHISTORYADD (read, append, re-encrypt) is
  its only writer, so no caller can drop a change's
  reason by forgetting to carry it.
- **`MEMORY_PERSONTOUCH` reworked.** It used to rebuild
  the payload as {name, firstseen, lastseen} on every
  touch, which would have wiped the model this layer
  maintains; it now edits the decrypted payload in
  place and preserves everything else. Its create path
  also sets the entry kind `acquaintance` (section
  4.8: the kind is set by how they met — someone met in
  conversation), beside the metonce tier it already
  set. And decision 13's starting chapter is wired
  into its existing-row path: a person whose clone-side
  labels are still NULL while an inherited standing
  exists gets his own standing opened at the inherited
  kind, tier and significance at the first own meeting,
  recorded in the circle history. A clone without a
  biography has no such rows — the branch is inert
  until layer 8's import makes them, and the suite
  proves it stayed inert.
- **Consolidation's reads** (memory.c):
  `MEMORY_EXPERIENCESAFTER` (the batch after the
  cursor, oldest first, the clone's own life only, with
  the payload fields consolidation weighs: aboutname,
  valence, emotion intensity and main, text),
  `MEMORY_EXPERIENCEIMPORTANCESET` (the importance
  column only — a re-rank never rewrites a record), and
  `MEMORY_EXPERIENCEDAY` (one experience's calendar day
  from the store — the trait rule's calendar).
- **Consolidation itself** (think.c), running in the
  droom window layer 4 built, under the existing
  `consolidationbudgetpernight` key (the distil call is
  metered through the outbox like every think call,
  stage `llm`, and charged to the nightly pool). A
  droom opening sets a pending flag; the worker's next
  idle wake runs the pass before any reflection, and a
  pass that cannot complete (the balance gate shut, the
  store unreadable, the distil call failed) keeps the
  flag — a later droom finishes the remainder, per
  section 4.5. The batch is the experiences since the
  cursor **whose day has ended**: consolidation settles
  a day at its night, so what was lived today waits for
  tomorrow's droom, and the cursor never passes it.
  One distil call per night with a batch: its directives
  (Fact / Preference / Selffact / Person / Insight /
  Betrayal / Narrative, in the review segmenter's
  manner) are applied mechanically — a fact without
  cited sources is refused and logged, an exact-text
  duplicate is not stored twice, the narrative takes
  only the first line offered. Facts land with
  `source = direct` (the occasions were lived directly)
  and `certainty = inferred` (the distillation is an
  inference from them), at the strongest source's
  importance. The **circle mechanics are code, not
  model say-so**: per person, the batch's lived episodes
  about them are counted, their warmth read from the
  episodes' own feeling snapshots (valence > 0), a
  significant episode read from the snapshot's
  intensity; promotions follow section 4.8 (below);
  drift runs over everyone the day did not bring.
  Re-rank: the night's cited lived experiences +10
  importance, the uncited −5; thoughts are not
  re-ranked (their chain is the review's domain). The
  pass ends by appending the narrative line (dated by
  the last settled experience's own date), marking the
  cursor, refreshing the fact cache and the self block,
  and logging its counts.
- **The review's trait verdict** (think.c): the
  directive set gains `Trait:` (appended at marker
  index 6, so the existing indices — including the
  Importance special case at 5 — are untouched), the
  review material gains the current trait listing, and
  the apply path hands name, direction and cited
  thought ids to `SELF_TRAITPROPOSE`. A proposal that
  does not yet carry is stored as a **plan thought**
  (its text the review's note, its proposal the trait
  line, its links the evidence) — section 8's "stored
  as a thought, with its evidence" — so a later review
  can cite it again and the pending evidence keeps
  gathering across reviews. The review now also runs
  when only the self is live (goal set unloaded or
  broken): the goal verdicts then have nothing to act
  on, the trait verdicts still do.
- **The self in the prompt** (brain.c): the rendered
  self block is ferried from the think worker beside
  the goal slot (`THINK_SELFBLOCK`, refreshed after
  every load, review and consolidation) and inserted
  in `BRAIN_BUILDREQUEST` after the invars lines and
  before the world rendering — section 4.4's persona
  place, where section 8 puts the self. The block
  renders the identity facts under "About yourself:",
  the preferences under "Things you like:", the salient
  traits (at least one small step from the unmarked
  middle, strongest lean first, at most three) as
  "Your character: patient (55).", and the newest entry
  of each narrative volume as its own line — "The life
  you were given:" and "The life you are living:", the
  two lives kept visibly apart.
- **The mock Cortex** learned the layer's two call
  shapes, documented in its docstring like the others:
  the consolidation call (system names itself the
  "nightly consolidation", checked first) is answered
  by mechanical rules over the E-listing (a fact when
  two lived lines share "perenboom", a preference on
  "thee", a self fact on "woon", a person note per
  named person, a betrayal on "verraad", a narrative
  line from the first lived line's longest content
  word), and the review answers a `Trait:` verdict
  citing every thought holding "geduldig", whose
  reflection the mock now also produces.

## Decisions taken while building (design ambiguities)

- **Consolidation settles ended days only.** Section
  4.5 says "the day's lived experiences"; read with
  decision 2's droom (the night period that processes
  the day), the batch is the experiences whose
  recording day is before today. This also keeps layer
  4's droom semantics untouched for same-day material:
  in the think suite's phase D the droom's 18-token cap
  still buys exactly one reflection, because the two
  visits of that same day are not tonight's settlement.
- **The circle's numbers, named in the code.** Section
  4.8 names the rules, not the constants. A
  **significant episode** is one whose stored feeling
  snapshot has main-emotion intensity ≥ 60
  (`THINK_CONSOLIDATESIGNIFICANT`) — keyed on the
  snapshot, not on importance, because visits store
  importance flat (50) by step 3's rule while their
  snapshots carry how the meeting actually felt.
  **Warm** is a snapshot valence > 0. Promotion: a
  significant episode steps the tier up at once
  (significance +20, cause = that experience); three
  warm episodes since the last promotion step it up
  too (significance +10, cause = the latest warm one).
  A person's significance **opens at 10** at the first
  accounting of the clone's own life (recorded in the
  history like every change). Drift: after 30 days
  unseen, significance −5 (once per night); after 60
  days unseen the tier steps down once, and at most
  one tier step per 30 days. The trait step is 5, a
  trait enters at 50. All are named constants with the
  design's silence noted, tunable in one place each.
- **Certainty of a distilled fact: `inferred`.** The
  datamodel offers stated / inferred / uncertain; the
  occasions were direct, but the fact is the night's
  inference from them, and the record says so. A fact
  the clone was *told* plainly would be `stated` with
  source `told` — no channel in this layer produces
  one.
- **Two parts of section 4.5 are deliberately not in
  this layer.** The Connect step (links between the
  day's experiences and older ones) is the review
  step's waking work already — insights are stored
  linked both ways there, and consolidation's own
  Insight directive does the same at night; a second,
  nightly linker would double the mechanism. And the
  summarising half of Re-rank-and-fade would rewrite
  experience payloads into summaries: thoughts and
  experiences are never deleted (decision 3), and a
  summarising rewrite is a deletion-adjacent operation
  this layer does not take unasked. Section 4.5 step
  6's mood/drives reset is likewise not done: the
  emotion and body structs live on the brain's main
  thread, and the worker resetting them under the
  worker's own timing is a coordination the resident-
  life layer (which owns the tiers) should make, not
  a side effect of this one.
- **Skills: none created.** Section 4.5 names no
  skills outcome for consolidation — its outcomes are
  facts, person models, re-ranking and the narrative —
  so the `skills` table stays empty for the later
  mechanism the design gives it (procedural learning
  from repeated success), exactly as the layer's
  commission prescribed: create none and say so.
- **Fact embeddings are not written.** Layer 3's
  retrieval recalls experiences; no layer recalls facts
  yet, so an embedding per fact would be an index
  nothing reads. The blind-index tokens ARE written,
  as with every content record, so the keyword channel
  finds facts the day a recall wants them.
- **The persons read-modify-write race, stated.**
  PERSONTOUCH runs on the brain's main thread (its own
  memory handle), consolidation's person writes on the
  think worker (its handle) — the established
  one-handle-one-thread pattern. Both sides are
  read-modify-write, so a touch landing between
  consolidation's load and save can have its `lastseen`
  refresh overwritten by the save's older copy. The
  next touch heals it; the circle labels are only ever
  written by the worker, so no standing can be lost
  this way.
- **A narrative entry is dated by the settled day**,
  not by the night that wrote it: the entry belongs to
  the day it tells, and the last settled experience's
  own date is that day.

## Lines that prove the layer is live

From the self suite's own runs (real API, real Axon,
mock Cortex), the circle first — significance opening,
two promotions, and the drift, each with its cause:

```text
think: consolidation: Henk Human's significance opens at 10 (the first accounting)
think: consolidation: Henk Human metonce -> acquaintance (repeated warm episodes, experience 7)
think: consolidation: Henk Human's significance 10 -> 20
think: consolidation: Henk Human acquaintance -> friend (repeated warm episodes, experience 14)
think: consolidation: Henk Human's significance 20 -> 30
think: consolidation: Henk Human friend -> acquaintance (drift, not seen for 76 day(s))
think: consolidation: Henk Human's significance 30 -> 25 (drift, not seen for 76 day(s))
```

The trait rule — two refusals, then the move:

```text
self: trait patient enters the set at 50 (the unmarked middle)
self: trait patient proposed up: evidence on 1 of 3 separate days (1 occasion(s) on record); not moved
self: trait patient proposed up: evidence on 2 of 3 separate days (3 occasion(s) on record); not moved
self: trait patient 50 -> 55 (evidence from 5 occasion(s) on 3 separate days; the old value is kept in the trait's history)
self: the life I am living gained its entry for 2026-12-19 (1 in the volume now)
think: consolidation complete (4 experience(s) replayed, 0 fact(s) distilled, 0 person update(s), 18 llm units)
think: consolidation stored fact 1 (kind fact, self 0, 2 source(s), certainty inferred)
```

And the self block inside a captured conversation
prompt, after the night that distilled it:

```text
About yourself:
- Karel woont in het dorp aan de rivier
Things you like:
- Ik drink graag thee in de ochtend
The life you are living: (2026-12-19) Ik heb vandaag vooral aan zandverstuiving gedacht
```

## Tests

- **New suite** (`tests/test_brains_self.py`, the
  step-3 full stack: real Yvonta API on real MariaDB,
  real Axon, real Brains, mock Cortex): **20/20** on
  Release and on ASan. Days are scripted by aging the
  stored experiences in MariaDB and opening the droom
  by config. It proves: (1) the circle — two warm
  visits open Henk's significance at 10 and leave him
  at metonce, the third warm visit promotes exactly at
  the rule (metonce → acquaintance, significance
  10 → 20 by its own step, the log's change line naming
  the causing experience); (2) drift — promoted to
  friend at 30, then 75 days unseen steps him back one
  tier and −5 significance in one consolidation, both
  logged as drift; (3) the trait rule — a review
  proposal does not move the trait on one day ("1 of
  3") nor on two (the negative, "2 of 3"), and moves
  it one small step (50 → 55) when the evidence spans
  three separate days, after which the moved trait
  stands in a captured prompt; (4) facts and re-rank —
  the perenboom fact repeated across two visits becomes
  a facts record (raw payload holds no plaintext; the
  log names kind, self, 2 sources, certainty inferred),
  its sources re-rank 50 → 60 and an uncited visit
  50 → 45; (5) after a droom the second volume has its
  new entry and a later prompt carries the whole self
  block (identity fact, preference, the living volume's
  line); (6) the inherited `original*` fields stay NULL
  in both databases the suite builds — nothing in this
  layer writes them.
- **Regression**: step-1 suite **8/8**, step-2 suite
  **13/13**, step-3 suite **20/20**, inner-state suite
  **13/13** (including its C unit test **25/25**),
  retrieval suite **20/20**, think suite **22/22**,
  goals suite **26/26**, world-model suite **12/12**
  (including its C unit test **33/33**) — Release and
  ASan, `-Wall -Wextra`, zero warnings on both builds.
- Two scripting lessons from this layer's first runs,
  recorded for the next suite: a visit's warmth is its
  stored feeling snapshot, and the praise appraisal
  that makes it warm lands asynchronously (the worker
  classifies, the main thread drains once a second) —
  a visitor who leaves at once stores the day's earlier
  weather (measured: a first praise visit at valence
  −9); the suite's warm visits now stay until the
  classification has landed. And the directive field
  reader strips one trailing sentence period, as it
  always has — fact texts in assertions are compared
  without it.

## Not tested

- **A biography-bearing clone.** The inherited opening
  (decision 13) and volume 1 of the narrative are
  written and inert: no import exists until layer 8,
  so the opening branch and a filled first volume are
  unproven against a real inherited standing. The
  suite proves the negative — the `original*` fields
  are never written by this layer.
- **The betrayal and supersede paths end to end.**
  Both are implemented (the Betrayal directive moves a
  standing at once with its history entries; a fact's
  `Supersedes:` marks the old fact superseded, kept)
  and the mock can produce a betrayal, but no suite
  phase scripts either in this layer — they are proven
  by the code paths they share with the tested
  mechanics, not by their own runs.
- **A remainder night.** The pending-flag remainder
  rule (a droom that could not run finishes at the
  next opening) is implemented, but the suite's drooms
  all complete in one opening; a balance cut mid-night
  with a later completion is unscripted.
- **Real consolidation quality.** What a real model
  distils from a real day — whether the facts it
  phrases are the facts the day taught — is only
  provable on Dirk's machines with the real Cortex, as
  with every layer before this one.
- **Load and simultaneity**, as with the earlier
  layers; wss/TLS likewise still untested, unchanged
  from step 1.

# Brains build log — v2 layer 8: timeline and biography

The eighth and last layer of the v2 build order
(design v2 section 12, item 8): "timeline + biography:
spine build and backfill, import (parse, dedup,
activation), export (clone's own, via the review)."
The timeline is section 4.6 — a spine, not a second
event store: an index entry for every experience, so
the two lives (the one the clone was given and the one
he is living) hang in one chronological order with one
visible seam. The biography is section 4.7: a written
life becomes the clone's given life through the import
pipeline, and leaves him again only through the export
— which decision 12 (DECIDED) reserves to the clone
alone: nobody else, the super admin included. The
social circle's inherited standing (section 4.8,
decision 13) is seeded here, by the import, and the
self-narrative's first volume (section 8) is filled
here and closed at the activation. Layer 7's "Not
tested" named this layer's absence explicitly (a
biography-bearing clone); that gap is now closed.

## What was built

- **The timeline in the store** (memory.c): every
  experience write — `MEMORY_EXPERIENCEADD` (lived)
  and the thought insert behind the typed thought
  writes — now also writes its spine entry in the same
  function: lifeowner `clone`, kind `event`, the
  record's own eventtime, a per-(lifeowner, eventtime)
  sequence that keeps the spine a total order, and no
  payload. A failed entry write is logged, never
  silent. `MEMORY_TIMELINEADD` is the public writer
  (the biography's gap and activation entries, an
  imported event's entry whose payload is its source
  passage reference); `MEMORY_TIMELINELOAD` reads one
  life's spine in order, or both lives with the
  original's stretch first; `MEMORY_TIMELINEACTIVATION`
  reads the seam. Payloads are encrypted with the
  entry's kind bound into the authenticated data, like
  every content record.
- **The backfill** (`MEMORY_TIMELINEBACKFILL`):
  experiences the earlier layers wrote have no spine
  entries. The spine is an index over the records, so
  it is rebuilt from them: a LEFT JOIN finds the
  experiences with no entry and writes the missing
  ones, eventtime from the record itself. Idempotent —
  entries that exist are left standing. It runs on
  first timeline use: in the brain's step-3 setup
  (after the history load, its count logged), at the
  start of every import, and at the start of every
  export.
- **The sources store** (memory.c):
  `MEMORY_SOURCEADD` / `MEMORY_SOURCELOAD` /
  `MEMORY_SOURCELATESTIMPORT` / `MEMORY_SOURCECOUNT`
  over the datamodel's `sources` table — the whole
  document (title, text, note) as one encrypted
  payload, requestid-idempotent like the other stores.
- **The import's writers** (memory.c):
  `MEMORY_EXPERIENCEADDIMPORT` (an original-life
  event: origin `lived`, agency `witnessed`, source
  `biography`, the parsed certainty, the fingerprint
  and passage reference in the payload, an empty
  feeling snapshot — the snapshot is the clone's own
  feeling at encoding time, and this life was never
  his to feel; the spine entry is written with it);
  `MEMORY_FACTADDIMPORT` (the same shape for facts,
  through the shared fact payload builder, which
  gained the fingerprint, source id and alternatives
  fields — written only when set, so every existing
  fact payload keeps its exact old shape);
  `MEMORY_EXPERIENCELINKALTERNATIVES` /
  `MEMORY_FACTLINKALTERNATIVES` (a read-modify-write
  that appends each record's id to the other's
  `alternatives` array; a record that does not decrypt
  is never rewritten blind); `MEMORY_IMPORTINDEXLOAD`
  (the original life's fingerprints and texts, the
  deduplication's index); `MEMORY_PERSONSEEDIMPORT`
  (below); and `MEMORY_EXPERIENCEGETTEXT` (one
  experience's text by id — the export's spine walk).
  The fact payload reader (`MEMORY_FACTPARSE`) reads
  the three new fields back.
- **The person seed** (`MEMORY_PERSONSEEDIMPORT`):
  a biography person is created with the parsed
  standing on the inherited side AND the same values
  on the clone side — decision 13's starting chapter —
  with the payload marked `inherited`, the parse's
  notes as `knows`, all counters at zero, and the
  circle history opened with two entries (the given
  standing, life `original`; the opening, life
  `clone`, its reason naming the starting chapter).
  The name's blind-index token is written, so the
  ordinary person machinery finds the model by name.
  An existing person is never reseeded: a still-empty
  original side is filled, a standing already given is
  left exactly as it stands. Layer 7's accounting is
  safe against the seed by its own rules (significance
  opens at 10 only when the clone side is unset, drift
  needs a counted episode), and the suite proves the
  first own meeting + a consolidation leave the
  starting chapter standing.
- **The biography module** (`biography.c`/`biography.h`,
  new): the import pipeline and the export.
  - *Import* (`BIOGRAPHY_IMPORT`): backfill; the
    source stored whole and encrypted first (version =
    the newest import's + 1, requestid unique per run);
    one parse call to the think model with a strict
    line format the code validates mechanically —
    `Event:` / `Fact:` / `Person:` / `Gap:` records,
    segmented on the marker boundaries (the chat
    client's sentence splitter merges and splits the
    model's lines, so line boundaries are not reliable;
    the review segmenter's boundary rule is). A `when`
    is a year (a whole-year span), a date, or a span.
    Invalid records are skipped and counted. The
    records land through the import writers above, in
    source order, each with its passage reference
    (`source <id> passage <n>`); deduplication and
    contradiction handling per the fingerprint rule
    (below); volume 1 of the self-narrative is filled
    from the run's new events in lived order; the
    activation is written last, and only when none
    stands. Without a model (no Cortex configured, or
    the parse call fails) the import is honestly
    deferred: the source stands stored, nothing is
    half-made, no activation is written, the run exits
    0 saying so — a later import completes it, and the
    dedup keeps that completion from doubling the life.
  - *Export* (`BIOGRAPHY_EXPORT`): the forms `clone`,
    `original`, `combined`, and `source` (the newest
    imported source document verbatim). Each part's
    material is a spine-ordered listing (events and
    gaps from the timeline, the life's standing facts,
    its persons), written into prose by one model call
    per part; Brains composes the document — the part
    headings (*The life I was given* / *The life I am
    living*) and, for the combined form, the chapter
    break at the activation. The document is kept
    encrypted in `sources` (kind `export`, version per
    form) and, when `biographypath` names a directory,
    also written there as `biography-<form>-<timestamp>.md`.
    A completed writing meters itself through the
    outbox (stage `llm`, prefix `bio-`), like the think
    loop's calls; an aborted or failed writing meters
    nothing and keeps nothing.
- **The operator mode** (main.c):
  `brains --import-biography <file>` with the normal
  `--config` — importing is how a clone is made, so it
  is an operator action at creation time. The mode
  resolves the clone record through the API exactly as
  startup does (`cloneget` on the clone's own userid),
  opens the memory under the configured `memorykey`
  (the canary gates everything: a wrong key imports
  nothing and the run exits 1, as does an unreadable
  file), runs the import with the think model
  (decision 6) and no metering handle — operator work
  at creation time is not the clone's thinking — and
  exits. The normal runtime path is untouched when the
  flag is absent. There is deliberately **no export
  flag beside it**.
- **The export's only road** (think.c): a thought
  whose proposal starts with `Export: <form>` is
  stored as a **wish** (`THINK_PROPOSALEXPORT`, beside
  the goal proposal of layer 5; the thought prompt
  names the proposal form and whose the biography is).
  The review gains an eighth directive, `Export: T<n>`
  (appended at marker index 7, the existing indices —
  including the Importance special case — untouched),
  and its apply branch executes only what the clone
  himself wished: the source must be a wish whose own
  proposal is an export, and the form is read from
  **the wish's proposal**, never from the review's
  words. `BIOGRAPHY_EXPORT` has exactly one caller in
  the program — this branch (the suite asserts it by
  inspection). The review also runs when only the
  biography is live, beside the goals/self conditions.
  The think loop creates the biography module on its
  own cortex client and the shared metering, the way
  the goals and the self ride on its memory handle.
- **Retrieval over both lives** (memory.c, brain.c):
  `MEMORY_RECALL` no longer filters `lifeowner =
  'clone'`: the keyword join, both candidate slices and
  the per-candidate read range over both lives, under
  the unchanged section 5.3 score and the unchanged
  textual-link gate. The recall carries its provenance
  (`lifeowner`, `source`, `certainty`, `eventtime`),
  and `BRAIN_RECALL` renders an original-life recall as
  `- (the life you were given, from the biography,
  <certainty>, <event date>) ...` against the clone
  life's `- (your own life, <origin>, <date>) ...`.
  The think loop's own reads (recent experiences,
  experiences-after) stay clone-only: the given life is
  complete, and thinking works on his own.
- **Config**: one new key, `biographypath` (default
  empty), wired through the shared mechanism like
  every key (brains.conf file, `BRAINS_BIOGRAPHPATH`
  override), documented in `brains.conf.example` with
  the import mode's command line.
- **The mock Cortex** learned the layer's call shapes,
  documented in its docstring like the others: the
  parse call (system names itself the "biography
  import" parser — routed after the review, whose own
  system text now mentions a biography export) is
  answered by a mechanical parser over the fixture
  (dated lines become events; a marriage and a
  daughter become persons; `Fact:` lines become facts;
  a silence of five years or more becomes a gap); the
  export call (system opens with "writing a biography
  export") echoes the listing's own material sentence
  by sentence; a reflection whose material holds
  "levensverhaal" wishes for an export (the form
  steered by "gegeven" / "eigen" / neither), and the
  review answers such a wish with `Export: T<n>`.

## Decisions taken while building (design ambiguities)

- **The export trigger** (the reading the commission
  asked to see stated plainly). Section 4.7 lists
  export requesters ("the clone itself, the maintainer,
  or the person, through the normal channels"), but
  decision 12 as DECIDED supersedes that list: export
  belongs to the clone alone, nobody else — the super
  admin included. This layer therefore builds **no**
  requester surface at all: no API method, no Axon
  message, no operator command, no config switch. The
  clone's own decision path is the wish → review
  mechanism the design already has: a wish is the
  clone's own stated desire, the review is his own
  looking-back that may carry it out, and the execution
  is Brains itself writing the document to a local
  path his config names. Anything thinner (a file
  appearing because an operator asked) would be a
  second door, whatever it was called.
- **The spine hook lives in the store**, not in the
  callers: the timeline entry is written by the same
  function that writes the experience (the datamodel's
  "same transaction" contract, in the store's
  autocommit idiom), so no caller can store an
  experience and forget its entry. Facts get **no**
  automatic entry (datamodel section 5: a fact stands
  on the spine only where the fact itself is a life
  event — a state of affairs has no eventtime of its
  own), and consolidation adds no gap entries:
  section 4.6 says it *may* add them where a silence is
  noticed, layer 7's consolidation has no silence
  detector, and inventing one here would be a new
  mechanism wearing this layer's clothes. Gaps come
  from the import.
- **Deduplication is by content fingerprint, and the
  fingerprint names the moment (or the subject), not
  the telling**: SHA-256 over the normalised when +
  the first six content words (events) or the
  normalised key (facts). A re-import's record whose
  fingerprint matches an existing one **and whose text
  matches any telling under that fingerprint** is a
  duplicate; a new telling under a known fingerprint
  is a contradiction and is stored and cross-linked.
  (The first build compared only against the first
  telling under a fingerprint, so a re-import re-stored
  the second hometown as a fresh contradiction — the
  suite caught it; the rule above is the fix.)
- **Imported events carry agency `witnessed`** and
  importance 50. The design fixes origin (`lived`),
  source (`biography`) and the certainty marking, but
  names no agency and no importance for imported life.
  `witnessed` is the datamodel's word for "present but
  not the actor", which is exactly the clone's relation
  to the original's deeds; 50 is the store's unmarked
  middle, the same default a lived experience gets.
  Both are stated here because the design leaves them
  open, not because it prescribes them.
- **The parse is one call in a strict line format**,
  validated mechanically; a record the parser cannot
  place is skipped and counted, never guessed at. The
  passage reference numbers the accepted records in
  order (`source <id> passage <n>`) — the model is
  instructed to keep one record per source passage, so
  the accepted order is the passage order. The call
  sees an excerpt of the source (the chat message cap
  is 4096 bytes; the excerpt is 3400): a longer
  biography is stored whole regardless, and the parse
  covers the excerpt — the truncation is logged, and a
  later import of a fuller telling adds what it finds
  (additions join the original stretch at their
  eventtime, stamped with the later `createdat`, per
  section 4.7 step 6).
- **The activation is written by the import, last,
  exactly once** — and only by a completed parse. A
  deferred import writes none: the clone's life does
  not open on a biography that has not been read yet.
  A re-import after activation adds no second one
  (the datamodel: exactly one activation entry exists).
- **Volume 1's fill is append-only from the import**:
  entries are the run's new events in lived order,
  deduplicated by text against what the volume already
  holds; on a re-import (version > 1) an added entry
  carries a `learnedat` date (section 4.7 step 7's
  "learned later" mark). The volume caps at the self
  module's 64 entries; what does not fit stands on the
  spine only, and the log says so. No code path
  appends lived entries to volume 1 — that is what
  "closed at activation" means in code; layer 7's
  consolidation writes volume 2 only, unchanged.
- **An aborted export retries** (three attempts within
  the same review execution). The export's writing runs
  on the think worker, whose client the conversation
  may abort at any moment — the floor always wins, as
  for a thought. The first suite run showed all three
  exports aborted once by the busy test world and the
  wishes standing unexecuted; a wish the review has
  accepted should not die of one interruption, so an
  aborted writing retries in the next quiet moment.
  A hard failure is never retried, and an export that
  is aborted three times leaves the wish standing
  unexecuted, logged as such. Only the completed call
  meters.
- **The `source` export form** (the imported document
  itself, verbatim) rides the same clone-only path as
  the three prose forms: section 4.7 keeps it
  separately exportable, and decision 12 admits no
  second door for it either.

## Lines that prove the layer is live

From a standalone import run against the real stack
(real API, real MariaDB, mock Cortex), the first
import of the suite's fixture biography — existence
signals only, as logged:

```text
biography import: clone 2 ('Kloon Karel') resolved through the api
memory: source 1 stored (kind import, life original, version 1)
biography: source 1 stored whole and encrypted (import version 1, 708 bytes) - parsing follows
biography: the parse of source 1 used 18 model tokens (operator work at creation time, unmetered)
memory: facts records 4 and 5 kept as contradiction alternatives (neither merged, neither resolved)
memory: person 2 seeded from the biography: the inherited standing, and the clone's own opening at the same values (decision 13)
biography: self-narrative volume 1 (the life I was given) holds 8 entries, 8 added by this import
biography: the activation is written - the given life is complete and the clone's own life begins here
biography: import of source 1 complete: 8 events, 2 facts, 2 persons, 1 gaps new; 0 duplicates skipped, 1 contradictions kept as alternatives; activation written
```

The same source again — versioned, and every record a
duplicate:

```text
biography: import of source 2 complete: 0 events, 0 facts, 0 persons, 0 gaps new; 13 duplicates skipped, 0 contradictions kept as alternatives; activation already standing
```

And without a model configured, the honest deferral:

```text
biography: no model is configured for the parse; source 6 stands stored and the parse is deferred to a later import
```

From the suite's phase D, the exports — each aborted
once by the conversation and retried, each metered,
each carried out by the clone's own review:

```text
biography: the export's writing was aborted by the conversation; it retries in the next quiet moment (attempt 2 of 3)
biography: the export's writing metered 18 llm units (requestid bio-2-…-29-…, via outbox)
biography: the combined export stands written by the clone himself (sources 3, version 1)
biography: the export was also written to …/exports/biography-combined-20261220-065806.md (1641 bytes)
think: review: the clone's own wish is carried out - the combined biography export stands written (sources 3)
```

The combined export's shape (the FIXTURE's text — a
fictional life, quoted as the suite wrote it): the
given life's prose, with both hometown tellings
standing side by side and the gap's sentence between
the events it separates, then the chapter break, then
the clone's own life under its own heading:

```text
# The life I was given

Pieter van Dam is born in Zwolle, the second son of a baker. … Pieter
grew up in Zwolle. Pieter grew up in Kampen, where the family had
moved before he started school. …

---

**Activation — 2026-12-20. Here the given life ends and my own life begins.**

---

# The life I am living

Henk Human: De perenboom in de tuin bloeit weer mooi dit jaar. …
```

## Tests

- **New suite** (`tests/test_brains_biography.py`, the
  step-3 full stack: real Yvonta API on real MariaDB,
  real Axon, real Brains, mock Cortex; fixture
  `tests/biography-fixture.txt`): **26/26** on Release
  and on ASan. It proves: (1) the import — the source
  stored whole and encrypted (the fixture's name and
  town absent from the raw payload bytes), 8 original
  experiences / 2 original facts / 2 seeded persons /
  1 gap (1961–1971) / exactly 1 activation, volume 1
  filled; a wrong `memorykey` fails at the canary and
  imports nothing; a missing file fails the run;
  (2) decision 13 — Anneke's standing at the seed
  (partner / heart / 95 on both sides), and after her
  own first meeting plus a consolidation still
  partner / heart / 95, with no significance "opens at
  10" for her; no clone-life spine entry predates the
  activation; (3) the re-import — version 2, 13
  duplicates, every count unchanged, still one
  activation; (4) the exports — nothing exported
  before the first wish; three wishes (combined /
  original / clone) carried out by three reviews, each
  written to the configured `biographypath` and kept
  in `sources`; the combined form walks Zwolle →
  chapter break → the clone's lighthouse in that order;
  the original-only form holds both contradiction
  towns and nothing of the clone's life; the clone-only
  form holds the lighthouse and nothing that exists
  only in the given life; (5) no other door — by
  inspection, `BIOGRAPHY_EXPORT` is called only from
  think.c's review, main.c names no export mode, and
  the Axon wire and API client sources carry no
  biography surface; (6) retrieval provenance — the
  Zwolle question's captured prompt labels the imported
  memory "the life you were given, from the biography",
  the perenboom question's labels the lived visit
  "(your own life, lived,".
- **Regression**: step-1 suite **8/8**, step-2 suite
  **13/13**, step-3 suite **20/20**, inner-state suite
  **13/13** (including its C unit test **25/25**),
  retrieval suite **20/20**, think suite **22/22**,
  goals suite **26/26**, world-model suite **12/12**
  (including its C unit test **33/33**), self suite
  **20/20** — Release and ASan, `-Wall -Wextra`, zero
  warnings on both builds.
- Two scripting lessons from this layer's runs: the
  export's abort race is real in any busy world (every
  export in the suite's phase D was aborted once and
  completed on its retry — the retry rule above is
  what the runs measured, not a precaution); and a
  clone-life export can legitimately contain the given
  life's town name — as the clone's own lived
  experience of being *asked* about it — so the
  clone-only form's purity is asserted on a word that
  exists only in the given life (the bakery's street),
  not on the town.

## Not tested

- **A real model's parse of a real biography.** The
  mock is a contract double, as in every layer: the
  strict line format, the validation, the dedup and
  the storage are proven; whether a real model parses
  real prose into that format well — messy dates,
  implied facts, people named three ways — is only
  provable on Dirk's machines with the real Cortex.
  The excerpt cap (3400 of the source's bytes per
  parse) likewise only bites on real, longer lives.
- **A re-import with new material.** The suite's
  re-import is the identical source (the pure dedup
  case). A fuller telling — new events joining the
  original stretch, volume-1 entries marked
  `learnedat`, a still-empty inherited side filled —
  is implemented and follows from the same code paths,
  but no suite phase scripts it.
- **The `source` export form end to end.** It is
  implemented and rides the same clone-only path; the
  suite drives the three prose forms, not the verbatim
  one.
- **The deferred parse's completion.** The deferral
  itself is proven (a standalone run: source stored,
  exit 0, nothing half-made); that a later import with
  a model completes the SAME source without doubling
  follows from the dedup the re-import test proves,
  but the two runs were not chained in one test.
- **Load and simultaneity**, as with the earlier
  layers; wss/TLS likewise still untested, unchanged
  from step 1.


# Brains build log — v1 step 4: arbitration and autonomy

The fourth step of the v1 build order (design section
15, step 4): "Arbitration and autonomy. Floor control,
autonomy from world rules, clone-to-clone bounded text
exchanges and budgets, group conversation, recording
indicator." It rests on section 6 (floor and
turn-taking, arbitration, autonomy), the decide step
of section 4.2, the recording indicator of section
12.3, and — for the promise goals layer 5 deliberately
left unbuilt — section 6.2 of the v2 design ("a promise
the clone made in conversation becomes a goal
automatically"). Everything was scoped to what the
built Axon actually does, read from its source, not
assumed from the design; the two places where the
design reaches past the built wire are named under
"Boundaries" below, as earlier steps did.

## What was built

- **The floor module** (floor.c/floor.h, foreseen by
  design section 13.1's module table). It holds: the
  clone's own participant and name; the peer table fed
  by presence (participant, type, name); the floor
  holder, derived from the speaking flags of Axon's
  SPEAKING packages (type 10) and from open typed turns
  (a chat seen whose endstream has not arrived); the
  current conversation partner; the chatter budget
  (an hourly window in turns, held in RAM); the open
  exchange (its peer, its turns, the cooldown an
  exhausted bound or budget leaves); and the rules
  snapshot the gate consults (autonomy, the chatter
  numbers, the turn timeout). Pure judgement, no I/O:
  the brain feeds it packages and asks it questions.
- **Addressing** (FLOOR_ADDRESSED, design section
  6.1). A text is for the clone when: it names him
  vocatively — a name set off by commas at the start
  ("Karel, vertel"), at the end ("Waar is Henk heen,
  Karel?"), or after a greeting ("Hallo Karel, ...") —
  earliest vocative wins when two participants are
  named; failing any vocative, when it mentions his
  name and no other known present participant's
  (the mention rule steps 1-3 effectively used); a
  clone's text needs his name at all (ambient clone
  text never chains); a human's nameless text is his
  when the known present humans are at most one, or
  when the speaker is his current partner. The partner
  is tracked as a person: his name is kept beside the
  participant id, and a same-named join while no
  partner stands rebinds the partnership — a human who
  leaves and rejoins arrives under a new participant
  id, and the conversation is with the person.
- **The decide step** (FLOOR_DECIDE, called from
  BRAIN_REPLY for every outward act; the proposal act
  exists in the gate's vocabulary but no brain-carried
  act uses it in this step — the biography export keeps
  its own stricter decision-12 gate inside the review,
  unchanged). Acts: REPLY (to a human) and CHATTER (to
  a clone). Verdicts: ALLOW, GRACE (the wind-down's one
  line), WAIT (another human holds the floor; the turn
  stays unanswered and the tick retries), LISTEN (not
  his to answer: heard, appraised, remembered, stored —
  for a human also visited and person-modelled, exactly
  the memory a reply would have made, minus the
  answer), SKIP (the settled refusals in their step-3
  shapes). The check order preserves steps 1-3 exactly:
  memory gate, speak permission, addressing and floor,
  route classification, and the balance only on the
  generation route — so the canned and fallback routes
  stay ungated by money, as they were, and the
  balance-quiet turn still appraises and remembers
  before closing, as step 3 did. The brain supplies the
  facts of the moment (memory readiness, speak
  permission, the balance cache, the route, and the
  world model's word on the two rooms); the gate itself
  reads no global state.
- **Floor discipline.** A reply may start when the
  floor is free, held by the speaker, or held by a
  clone (human precedence — the barge-in principle of
  section 6.2); it waits while another human holds it.
  The clone's own generation marks his floor claim at
  the first sentence and releases it at the endstream
  or the abort. A taken turn closes its speaker's
  claim. The pending-turn queue is the per-speaker slot
  steps 1-3 already had (one open turn per speaker, the
  newest text wins) — no second queue was built. The
  configured turn timeout (the section 6.1 world rule,
  default off) releases a turn held open past it.
- **Clone-to-clone chatter** (section 6.3, decided
  2026-12-14: on, small hourly budget, living room
  only). A clone's text is no longer dropped: it runs
  the same slot machinery as a human's and is judged as
  a CHATTER act. The gate requires: addressed (the name
  rule above); same room as the clone and that room a
  living room (the world model's rooms; "living" by the
  map's key or name — the map is the only naming
  authority); the autonomy not silent; a known-zero
  balance refuses every route (chatter is the first
  cut; there is no graceful line to a clone); the
  exchange bound not reached (received + sent addressed
  texts of the open exchange against
  `chattermaxexchange`); the hourly budget not spent
  (`chatterbudgetperhour`). An exhausted bound or
  budget starts the cooldown
  (`chattercooldownseconds`) during which no new
  exchange with that peer seeds. A human reply closes
  the open exchange without a cooldown — a visitor
  joining a clone conversation is included, and the
  clones yield. Clones never initiate in this step: an
  exchange is seeded when a clone is addressed by name
  (in practice by the other clone's reply inside a
  human conversation). Metering is unchanged: each
  clone meters only its own delivered replies, LLM
  stage, through the step-3 outbox.
- **Promise goals** (v2 design section 6.2). A
  delivered LLM reply is scanned for the first-person
  promise phrases ("ik beloof", "I promise", whole
  words); the containing sentence is handed to the
  think loop (THINK_PROMISE), which stores a plan
  thought (trigger "a promise made in conversation",
  the listener as its subject) and raises the promise
  goal from it (GOALS_CREATEFROMPROMISE: kind
  `promise`, importance 70, horizon soon, the witness
  as its person, deduplicated by source thought and by
  a standing promise of the same words to the same
  witness). The goal store and the review's listing
  carry the kind (`G<n> [promise, ...]`), the prompt's
  goal slot renders a standing promise as "A promise
  you made, still standing: ...", and the review's
  instructions name the promise readings of its
  verdicts: Done = the promised act happened (kept —
  the goal closes with status reason "kept" and the
  satisfaction appraisal of section 3.3's goals source,
  through the same goals-done channel as any goal);
  Drop = it can no longer be kept (broken — appraised
  in the brain as regret, disappointment's nuance for
  one's own broken word, through a new counter on
  THINK_DRAINGOALEVENTS). Only delivered text binds
  him: the canned and fallback sentences are
  configuration, never scanned; an aborted reply's
  undelivered remainder is not a promise; a
  midway-failed reply binds him by the sentences that
  did go out, as the metering already held.
- **The recording indicator** (section 12.3). After
  the welcome the brain sends its indicator once — a
  type 14 package, `{"participant": <own>, "recording":
  true}` — and the log line at the send states the
  built wire's truth (below). The receiving path
  (BRAIN_ONRECORDING) parses an incoming indicator and
  notes it; no behaviour follows from another's
  indicator in this step. Brains' package validation
  learned the type (it was rejected as unknown before).
- **Config** (the shared mechanism, decision 51):
  `cloneautonomy` (default `responsive`),
  `chatterbudgetperhour` (default 12),
  `chattermaxexchange` (default 4),
  `chattercooldownseconds` (default 300),
  `turntimeoutseconds` (default 0 = no timeout). All
  documented in brains.conf.example, including the
  decision-53 boundary below.
- **World model getters** the gate's facts needed:
  WORLDMODEL_SELFROOM / WORLDMODEL_PARTICIPANTROOM
  (the wire room number of an entity) beside the
  existing WORLDMODEL_ROOMKEY / WORLDMODEL_ROOMNAME.

## Boundaries (where the design reaches past the built wire)

- **The recording indicator goes nowhere yet.** The
  built Axon accepts a type 14 package and ignores it
  ("recording is a client-side concern in this
  design"); it never sends one server-to-client. So
  the clone's indicator is truthful — he IS present and
  hearing whenever he is in the world, and the design
  wants that signalled — but no client can see it until
  Axon relays it, and the clone cannot see another's.
  Brains sends its side and stands ready to receive;
  the relay is Axon's step to name, as the protocol
  step already flagged in December.
- **Autonomy reads a snapshot, not a world.** Section
  6.4 puts the autonomy level in the world's rules
  (`worlds.rules.cloneautonomy`), but no channel
  carries world rules to Brains: the API's clone record
  has none, Axon sends none, and where the law book
  lives as data is decision 53's open question. The
  gate therefore consults a rules snapshot filled from
  the clone's own config (the decided defaults:
  responsive generally, silent denying chatter), and
  behaviour is exactly the config's word until a rules
  channel exists. No law-book store was invented.
- **Presence is one-directional on the built Axon.**
  A join's presence goes only to the participants
  already present; the joiner learns nobody (he picks
  up types and names only from later joins, and
  positions — without names — from movement). So of two
  clones, the one who was present when the other joined
  knows the other is a clone and runs the full chatter
  gate; the other answers the first's texts under the
  human rules (name addressing, floor, balance) until a
  rejoin teaches him. The exchange still terminates —
  the knowing side's bound and budget end it — and each
  side still meters only its own words. The chatter
  rules binding on one side is the designed degradation
  on this wire, not a silent gap: the suite proves the
  exchange under exactly this asymmetry.
- **The participant state signal cannot be sent.**
  Section 4.2 has the brain set a listening/thinking
  participant state (~200 ms) on taking a turn; the
  built Axon has no case for STATE (type 11) in either
  direction, so Brains does not send it (as the Aura
  protocol step already recorded of Axon).

## Decisions taken while building (design ambiguities)

- **Addressing needed a vocative.** The first build
  used mention order (first-named wins), which the
  world-model suite caught at once: "Waar is Henk
  heen, Karel?" asks Karel ABOUT Henk — the topic
  stands first, the addressee last. The vocative rule
  (above) replaced it, with the steps 1-3 mention rule
  kept as the fallback when no name in the text is
  vocative. The unit test pins both directions.
- **The partner is a person, not a participant id.**
  The biography suite's rejoining visitor (same name,
  new participant id) lost his conversation under a
  pure id key; presence gives no stronger identity, so
  the name is the identity the partnership rebinds by.
- **The chatter budget is RAM.** The design caps
  chatter per hour per reality; the window is held in
  the floor module's memory, so a restart begins a
  fresh hour. The spend itself stays bounded by the
  persistent metering and the maintainer balance, which
  do survive restarts; a durable window is a refinement
  for a later step if Dirk wants it.
- **Clone turns open no visit.** A listened-to or
  answered clone text is persisted in history (kind
  clone) and in the speaker's person record, but the
  layer-3 visit experience is made of human encounters;
  a clone's presence does not open one.
- **The promise scan is a form judgement**, like the
  shouting test: two first-person phrases, whole words,
  the containing sentence. It will miss promises phrased
  otherwise ("Je hebt mijn woord") and catch a quoted
  one; the design names no fuller mechanism, and the
  review remains the judge of what the goal comes to.
- **The seed of an exchange.** Section 6.3 seeds
  exchanges from shared memory and world events with
  relationship preference; with initiation reserved to
  resident life (step 5), this step seeds only from
  address inside a live conversation, which is the part
  the floor can judge today.

## Lines that prove the step is live

Startup is unchanged through `step 3 live`. Step 4 adds
(the participant numbers and ids are the suite's):

```
brain: recording indicator sent (this brain hears and remembers while present); the built axon accepts and ignores it, so no client sees it yet
brain: the reply to participant 3 waits: another participant holds the floor
brain: listened to participant 2 without answering (notaddressed)
brain: listened to participant 5 without answering (exchangebound)
brain: listened to participant 5 without answering (budget)
brain: listened to participant 9 without answering (room)
brain: the reply to participant 12 held a promise of his own; handed to the think loop to stand as a promise goal
think: review: promise goal 1 was kept
```

## Tests

`tests/test_floor.c` — the gate's unit test, 45/45:
addressing (vocative both directions, mention,
partner, partner-rebind across a rejoin), the floor's
hold and release, the gate's check order (memory
before balance, the graceful line only on the
generation route at zero, the canned/fallback routes
ungated), the chatter denials (addressing, room,
silent autonomy, the balance cut), the exchange bound
with its cooldown and reseed, the budget window and
its new hour, a visitor's reply closing an exchange,
the turn timeout.

`tests/test_brains_step4.py` — 21/21 against the full
real stack with two Brains processes and two scripted
humans (fixtures in `tests/step4fixtures.py`: one
maintainer, two clones, two humans, a map whose spawns
stand inside the living room, and a map v2 whose
default spawn stands in the kitchen behind an
audio-leaking open door). The mock Cortex gained
scripted conversation shapes (the introduction, the
clones' answers to each other — keyed on the scripted
texts themselves, since a brain that never saw a join
knows no name for the speaker — and the promise reply).
The phases prove the five things the step was asked to
prove; the counts per phase are in the suite's report
lines. Two choreography notes the suite documents in
its own comments: the floor phase keeps the first
human's turn genuinely open with a second partial
(a silent typed turn settles as final after 1.5 s —
the step-1 mechanism — and its floor claim closes with
it, correctly); and the balance is topped up between
phases, because of the API finding below.

**Found by this suite, in the Yvonta API (not fixed
here — the API is its own step):** two usage reports
arriving at the same moment can zero the maintainer's
balance. Reproduced standalone against the API binary:
of 80 paired concurrent `usagereport` calls (1 credit
each), the first pairs debit correctly and then one
report computes its debit from a balance of 0 and
writes 0 back; every later report sees 0. The ledger
shows the jump (997 -> 0 on a 0-credit row). Single
reporters (steps 1-3, one Brains per clone) never hit
it; two Brains metering at once can. The step-4 suite
tops the balance up per phase so its phases start from
a known balance; the Brains behaviour under a zero
balance is separately proven on purpose in phase 4.

Regression, all against the step-4 build, Release and
ASan (`-Wall -Wextra`, zero warnings in both): step-1
8/8, step-2 13/13, step-3 20/20, inner-state 13/13,
retrieval 20/20, think 22/22, goals 26/26, worldmodel
12/12, self 20/20, biography 26/26, step-4 21/21 with
its 45/45 unit test. Two suites initially caught real
addressing faults in this step's first build — the
vocative case (worldmodel) and the partner-rebind case
(biography) — both fixed in the gate, both now pinned
by the unit test.

## Not tested

- **PCM speech as the floor source.** The step-4 suite
  drives the floor with typed turns and the SPEAKING
  packages a clone's own utterance raises; a human's
  voice raising SPEAKING (PCM in, Axon's speech layer)
  is the step-2 suite's territory and was not re-driven
  here. The floor logic is one code path for both
  sources (the unit test covers the speaking-flag
  hold), but the live microphone path on Dirk's
  machines remains the place it is finally proven.
- **wss/TLS**, unchanged since step 1; and **load** —
  two clones are proven, a roomful is not.
- **A real model's promises.** The mock's promise is a
  scripted sentence; whether a real model phrases
  promises the scan catches — and how often it makes
  them at all — is only provable with the real Cortex.
- **The droom-side promise review at night** rides the
  same review machinery the goals suite proves; the
  step-4 suite drives the kept path in-conversation and
  the broken path is covered by the gate-level design
  (the regret appraisal fires from the same drain the
  goals suite exercises), not by a separate live phase.

# Brains build log — v1 step 5: resident life (the closing step)

The last step of the v1 build order (design section
15, step 5: "Resident life — schedules, sleep, free
time, drives, placement"), extended by v2 section 10
(resident life: the sleep tiers, the day rhythm, the
drives and goals proposing the day's content,
recovery) and section 12 item 9. It rests on what the
earlier layers left ready for it: layer 2's body,
whose energy and sleepneed had dynamics but no
recovery path; layer 4's droom window; layer 7's
consolidation, which runs in the droom, and its step
6 — the mood and drives reset — which layer 7
deliberately did not do because the coordination
belongs here; layer 5's goals, which propose content;
and step 4's decide step, which every outward act —
now including the drift proposal — passes. With this
entry the build programme is complete; the statement
of exactly what that means stands at the end.

## What was built

- **The schedule module** (schedule.c/schedule.h, the
  last unbuilt name in design section 13.1's table).
  Pure state and judgement, no I/O: the tiers (AWAKE,
  DOZING, WINDDOWN, SLEEPING) and their window math
  over minutes-after-midnight (the sleep window wraps
  midnight like the droom's does); the four drives of
  v2 section 2.4 (social, curiosity, rest, completion)
  as slow variables with baselines (40/30/—, rest
  mirrors sleepneed each tick, 20), their rates (social
  +100 per 2 h alone, −100 per 1 h in company;
  curiosity +100 per 6 h, quieted 30 by a new
  experience or an insight; completion +100 per 5 h
  while a top goal stands, quieted 40 by an achieved
  goal), their crossing with re-arm hysteresis (up
  through the level, re-armed at level − 10); the
  dead-reckoning walk (an intent toward a target at
  Axon's own walkspeed, 1.6 m/s from reality.c's rules,
  heading atan2f(dx, −dz) in Axon's convention,
  arrival inside 0.6 m); and the resident state's
  serialise/roundtrip (tier, estimated position,
  saved-at) for the encrypted store. Unit test:
  tests/test_schedule.c, 32/32.
- **The tiers in the brain** (brain.c). The rhythm
  runs only for a clone whose API record carries
  resident = 1: yvontaapi.c learned to parse the flag
  (it was already in cloneget's row), the brain reads
  it at the memory connect, and before that — and for
  every non-resident clone, and whenever no memorykey
  means no fetch happens — no tier ever moves. DOZING:
  nobody present *with him* (his room, by the world
  model; outdoors counts as together) and no text
  taken up for dozeafterseconds → he sits where he
  stands; a human entering the world, or a human text
  naming him (the floor's mention judgement, exposed
  as FLOOR_NAMEMENTIONED), wakes him; clone joins and
  clone texts never do. WINDDOWN: the window's
  approach drops his autonomy to silent through the
  gate's own setter (FLOOR_SETAUTONOMY; the wake
  restores the config word) and walks him home.
  SLEEPING: window open + the world (the reality, the
  stricter word) empty + not generating + at home →
  he sits at his rest place; texts arriving in the
  sleep are dropped entire — not answered, not
  appraised, not stored, no visit, no spend — logged
  once per speaker per sleep. The wake has exactly
  two doors: the window's end, and a non-clone
  presence join (v1 section 9.1's tier table names a
  visitor entering the world; who may wake him is
  therefore a person arriving, never a text, and never
  a fellow clone). The wake sequence stands him up,
  restores the autonomy, runs the reset below,
  recomposes the plan and proposes the drift.
- **The body's recovery** (body.c: BODY_SLEEPTICK).
  Layer 2's missing half, on the body's own numbers:
  in the sleep tier, energy restores at 100 per
  27,000 s (full over ~7.5 h) and sleepneed falls at
  100 per 28,800 s (~8 h); pain, tension and warmth
  keep their waking decays; comfort settles toward
  the rest target without the sleepneed term;
  socialsaturation drains at the alone rate. Dozing
  is waking dynamics — only the sleep tier recovers.
  Offline time is ticked through the same function:
  a restart after hours asleep wakes (or resumes)
  with the night already in the numbers.
- **Consolidation step 6, landed at the wake**
  (emotion.c: EMOTION_SLEEPRESET; the drives halved
  in the schedule module). Section 4.5's reset, which
  layer 7 left to this step: the mood moves 75% of
  the way back to baseline, and every drive except
  rest is halved (rest is sleepneed's mirror and
  takes care of itself). It rides the wake log line,
  so the morning is auditable from the log alone.
- **Think-loop gating by tier** (think.c). The
  weather gained the tier: DOZING takes no work at
  all (jobs are put back untouched, as the reply-busy
  path treats them); SLEEPING puts jobs back likewise
  and the idle handler's own gate then lets only the
  droom's bookkeeping and a pending consolidation
  run — section 4.5 assigns consolidation to the
  sleeping tier, and section 2.6's rows give the
  sleeping clone no other thoughts. WINDDOWN maps to
  AWAKE (section 2.6 has no wind-down row). The
  droom and consolidation keep their existing windows
  and budgets, now simply inside the tier that was
  always their home.
- **The drives' wish** (think.c). A crossing the
  brain posts becomes, at the next idle wake past its
  cooldown (one wish per drive per six hours, the
  timestamps persisted with the think counters), a
  reflection whose material is the drive's own
  pressure, composed in code; it is stored as
  whatever it turns out to be — a wish when its
  proposal is a goal, a reflection otherwise — by
  THINK_REFLECT's standing rule. The claim is made
  inside the idle handler, past the idle gate, the
  balance gate, the consolidation and the sleeping
  tier, at the point of consideration; every earlier
  return leaves the posted wish standing. (This
  placement is a fix this step's own suite forced —
  see Tests.)
- **The day plan** (brain.c; memory.c unchanged — the
  state store's kinds grow by two: `dayplan` and
  `residentstate`). Composed on the main thread at
  the connect, at every wake, and when the standing
  goal's text changes (polled against the think
  loop's new THINK_TOPGOAL accessor): the sleep
  window, the top goal, the strongest drive, as JSON
  and as one rendered sentence. The rendered plan
  stands in every think prompt (THINK_REFLECT's plan
  line, beside the invars) and biases the idle
  candidate choice above the goal's own bias: an
  unreflected experience that touches the plan goes
  first. The log names counts and kinds only — the
  goal's text is content and is never logged.
- **Placement and the drift** (worldmodel.c gained
  WORLDMODEL_SELFMOVE and the room-centre reads;
  floor.c gained the proposal verdict's first
  brain-carried use). His rest place is the welcome's
  spawn, seeded at the welcome. Axon integrates a
  participant's movement intent authoritatively
  (walkspeed 1.6 m/s) but never sends a participant
  his own state — the nearby updates exclude the
  receiver — so the schedule module integrates the
  same estimate from the intents the brain sends
  (~1 Hz while walking), and the world model's self
  entity follows the estimate (a wire room still wins
  over the box resolution). The morning drift — at a
  wake, and at a daytime connect — is a proposal
  through FLOOR_DECIDE's FLOORACT_PROPOSAL: a
  known-zero balance skips it, the social/resident
  autonomy allows it, responsive refuses it. On ALLOW
  he walks to the living room's centre (a room whose
  key or name says `living`). The wind-down's walk
  home is the same machinery with the rest place as
  the target, and needs no proposal: going home at
  night is not an initiative.
- **Restart recovery.** The resident state (tier,
  estimated place, saved-at) is written on every tier
  transition, with every inner-state save, and at
  shutdown; the body's numbers ride the existing
  state rows. A restart inside the night finds the
  stored tier SLEEPING: the offline elapsed is ticked
  through the sleep dynamics in the inner load, and —
  the window still open — he resumes sleeping at his
  rest place (log line below); if the window has
  passed, the wake sequence runs instead. Layer 7's
  consolidation cursor already persisted, so a
  completed night is not settled twice (see Tests for
  the exact shape of that guarantee).
- **Config** (config.c, brains.conf.example): five
  keys by the shared mechanism — `sleepstart`
  (minutes after midnight, default 1380 = 23:00),
  `sleepminutes` (480), `winddownminutes` (30),
  `dozeafterseconds` (900), `drivewishlevel` (70).

## Boundaries (where the design reaches past what is built)

- **Sleep's presentation is "shown resting"** (v1
  section 9.1 names two steward choices: shown resting,
  or absent). He stays connected, sits at his rest
  place, and is simply not conversational. The absent
  form — disconnecting for the night — needs reconnect
  machinery no step has built: axonclient has no
  reconnect, and a disconnect today ends the process
  for a supervisor restart. Building reconnect was not
  this step's to invent.
- **The schedule JSON is not read.** Decision 18 put a
  `schedule` JSON column on the clone record, but no
  decision anywhere shapes its keys; inventing a shape
  here would bind the API and every future client to
  a guess. The window lives in brains.conf until a
  decision shapes the column.
- **Decision 19's numbers are config, not doctrine.**
  The consolidated wake/sleep item (idle timeout to
  dozing/sleeping, the timezone questions) is still
  open; the defaults above are human defaults in the
  config file, where a decision can later overrule
  them without a rebuild.
- **Movement is an estimate.** Axon's collisions and
  personal-space rules can shift a walking clone; the
  brain's dead reckoning does not see the shift (it
  never receives its own state). In the suite's world
  the estimate and the wire agree to centimetres; in a
  crowded world they could drift apart until a state
  package names his room. Stated, not solved: the wire
  has no self-state to solve it with.
- **No greeting.** Nothing in either design, and no
  config key, gives the clone words for the morning;
  inventing a greeting text would put words in his
  mouth the design never wrote. He stands, the plan
  is written, the drift proposes. If a greeting is
  wanted, it is a config key and a decision away.
- **Drives post only when the think loop exists.**
  The drive tick rides the think step, so without
  memory and the Cortex route there are no drives and
  no wishes — coherent, since a wish is think-loop
  material; a step-2-only brain has no resident life
  in any case (no clone fetch happens without
  memorykey, so the resident flag is never learned).

## Decisions taken while building (design ambiguities)

- **"Nobody present" for dozing reads as nobody
  present *with him*.** Section 9.1's entry words are
  "nobody present and idle for N minutes", and its
  wake list includes his name in a transcript — a
  transcript that can only reach him if someone is
  present somewhere. Read strictly (the whole reality
  empty), the name-wake could never fire and a silent
  visitor in another room would hold him awake
  forever. So: dozing is judged by his room (the world
  model's word; outdoors is room 0 and counts as
  together, and a peer whose room is not yet known
  reads as room 0 — indoors, such a peer does not
  block a doze; in practice Axon's state packages land
  within a second of a join). Sleep keeps the stricter
  word — the whole world empty — because the night
  should not start under a visitor, and the walk home
  crosses rooms anyway. Idle means: no text taken up
  (activity is stamped by every taken-up text and by
  every wake).
- **The tier table's wake events, read exactly.** A
  visitor entering wakes him from sleep and from
  dozing alike; a text wakes him only from dozing,
  and only by naming him; in sleep a text is not an
  event at all. A fellow clone's arrival wakes neither
  tier — the table says a visitor, and the suite
  proves the clone case as a non-wake on purpose.
- **The plan is the brain's composition, not the
  model's.** Section 10 has the day's content
  *proposed* by goals and drives; the proposals
  themselves are the think loop's (the wish, the
  goal). The plan record is bookkeeping — window,
  standing goal, strongest drive — composed in code
  on the main thread, so it exists even on a day the
  model never speaks, and its recomposition triggers
  are events (connect, wake, goal change), not
  inferences.
- **The drift is a proposal; the walk home is not.**
  Going somewhere new in the morning is an initiative
  and passes the decide step like every outward act
  (decision 7's gate stands for proposals too);
  returning to his rest place when the world empties
  and the night opens is the rhythm itself, not an
  initiative, and no verdict is asked for it.

## Lines that prove the step is live

Startup is unchanged through `step 3 live`. Step 5 adds
(the numbers are the suite's compressed day):

```
brain: resident life configured (sleep 23:00 for 480 min, wind-down 30 min, doze after 900 s, drive wish level 70; it runs only for a resident clone - v1 step 5)
brain: this clone is resident: the day rhythm runs (v1 step 5)
brain: day plan written (the memory connect; sleep 23:00-07:00, standing goal none, strongest drive social)
brain: resident: the morning drift takes him to Living room (a proposal the decide step allowed)
brain: resident tier awake -> dozing (nobody with him, and quiet, for a while)
brain: resident: the social drive crossed its level (40 of 100) - a wish candidate for the think loop
think: thought stored (reflection, trigger drive wish (social), experience 3, 18 llm tokens, 403 ms)
brain: resident tier awake -> winding down (the evening comes on)
brain: resident: he sleeps - energy 84.0, sleepneed 10.9 at the night's start
brain: resident: the restart found him asleep and the night is still open - he resumes sleeping at his rest place
brain: resident: he wakes (a visitor entered the world) after 20 s in the tier - energy 84.2, sleepneed 10.7; the mood reset toward baseline and the drives halved ride with the wake (consolidation step 6)
brain: resident: he wakes (the sleep window ended) after 402 s in the tier - energy 85.5, sleepneed 9.5; the mood reset toward baseline and the drives halved ride with the wake (consolidation step 6)
```

## Tests

`tests/test_schedule.c` — 32/32: the window math
(including the midnight wrap), the drives' crossing
and re-arm over simulated hours, the walk's arrival
and heading convention (west is −π/2), the state
roundtrip. The floor unit test grew the proposal
verdict, the autonomy setter and the name-mention
judgement (54/54); the inner-state unit test grew the
sleep tick and the mood reset (29/29).

`tests/test_brains_resident.py` — 31/31 on the
Release build and 31/31 on the ASan build, against
the full real stack (fixtures in
`tests/step5fixtures.py`: the step-4 world — the
clone's spawn in the kitchen as his rest place, the
living room west through an open door — with both
clone records created resident = 1; the second clone
is never run as a brain: her userid lets the suite
join a clone participant by hand for the non-wake
proof). One compressed day, timed by the config knobs
alone (the night opens 13 minutes in and lasts 7, the
droom a minute into it, a 45-second doze, a wish level
of 40 the lone social drive crosses in minutes). The
phases prove: the flag, the plan at the connect, the
drift — with a joining human's own position tracking
finding him at the living room's centre, so the walk
is real on the wire and not only in his estimate;
the day's visits and the wensboom goal (layer 5's
machinery, unchanged), the plan recomposed naming the
goal and standing encrypted (the goal's words absent
from the raw payload), the idle candidates following
the plan; dozing, both its wakes, and the unaddressed
text let go; the drive crossing taken up as a wish;
the wind-down and the walk home; the sleep with its
entry numbers; in deep sleep the fellow clone's
arrival and text not taken up — no answer, no wake,
and the API's usage-report count unmoved — while the
droom opens inside the sleep and the consolidation
settles the day there (the day's experiences backdated
by SQL so the ended-day rule can bite inside a
compressed day); the restart inside the night
resuming the sleep tier, and the consolidation not
done twice — stated exactly: layer 7's pending flag
is per-process by design, so the restarted process
looks at the night again, and the persisted cursor is
what disposes: it replays nothing, stores nothing,
spends nothing (the facts count stands at 1 → 1); the
visitor's wake and the re-sleep; and the morning —
energy restored and sleepneed fallen against the
sleep-entry numbers (84.3 → 85.5 and 10.6 → 9.5 over
the suite's interrupted night; the rates are the
body's own, so a full night moves them by design
amounts), the mood reset on the wake line, the fresh
plan, the drift again. The day doubles as the soak:
69 usage reports, 20 experiences, 20 history rows —
the day's records, not a runaway — and a clean
SIGTERM exit.

**Found by this suite, in this step's own first
build, and fixed before delivery:** a crossed drive's
wish could be silently dropped. The brain posts a
crossing once; the think worker's first shape cleared
the posted wish on any wake that reached the idle
branch, and the idle handler's own early returns (the
idle gate above all — a crossing almost always lands
inside it) then threw the wish away: the drive, already
high, never re-crosses, so the wish was lost for the
whole episode. The suite's drive check failed on
exactly this, twice, while every other phase passed.
The fix is the claim's placement (see What was
built): the wish is claimed inside the idle handler,
past every gate that can turn a wake away. A minimal
reproduction (one visit, one crossing, one idle wake)
failed before the fix and passes after it; the full
suite then passed 31/31 on both builds.

Two suite-side lessons are recorded in the suite's own
comments: an unaddressed text from a second human
while the first is still the tracked partner is
*listened to* by step 4's addressing, working as
designed — the day phase names the clone in that text
instead; and the mock's chat dump holds only the last
call, so the prompt-render check samples the dump
during the converse rather than racing the think
loop's own calls afterwards.

Regression, all against the step-5 build, Release and
ASan (`-Wall -Wextra`, zero warnings in both):
step-1 8/8, step-2 13/13, step-3 20/20, inner-state
13/13 with its 29/29 unit test, retrieval 20/20,
think 22/22, goals 26/26, worldmodel 12/12 with its
33/33 unit test, self 20/20, biography 26/26, step-4
21/21 with its 54/54 unit test, resident 31/31 with
its 32/32 unit test. The non-resident suites' fixture
clones all carry resident = 0, and their green runs
are the proof that the rhythm never moves for a clone
who is not resident.

## Not tested

- **A real model's day.** The mock's wishes, reviews
  and consolidations are contract doubles; whether a
  real model, given a crossed drive's pressure as its
  material, answers with a wish worth the name — and
  what a real clone's plan-following looks like over a
  real day — is only provable on Dirk's machines with
  the real Cortex, like every layer's semantics before
  it.
- **A real night's numbers.** The suite's night is
  seven minutes; the recovery it proves is the rates
  applied over minutes (a point and a half of energy),
  not a full night's arc. The rates themselves are the
  design's shape at human defaults; a real overnight
  run on Dirk's setup is the place they are finally
  judged.
- **wss/TLS and load**, unchanged since step 1: one
  Brains per clone is the design, and two processes
  (step 4) remain the most ever run at once.
- **The drift in a crowded world.** The estimate is
  proven against an empty world and one visitor;
  Axon's collision and personal-space shifts in a busy
  room are the known, stated limit above.

## The programme, complete

Against v1 section 15: steps 1 (skeleton), 2 (LLM
pipeline), 3 (clone data, local memory, metering),
4 (arbitration and autonomy) and 5 (resident life)
all stand built. Against v2 section 12: the
standalone encrypted memory (item 1, built as step
3's store), inner state (2), hybrid retrieval (3),
the think loop (4), goals and review (5), the world
model (6), consolidation and self (7), timeline and
biography (8) and resident life (9) all stand built —
each with its suite green on the Release and the
sanitizer build, each recorded in this log with its
readings and its boundaries. The two commissions that
flanked the layers also stand done: Cortex's
embedding path and the API's embedding tariff
(decision 5).

What remains open is not Brains code, and is named so
it is not lost: the Yvonta API's concurrent
usage-report race (found by the step-4 suite; two
reports at the same moment can zero a balance — the
fix is an API step of its own, and no Brains suite
works around it except by topping up between phases);
Axon's fractional-spawn truncation and its discarded
Cortex stream-error message (both known, both Axon's
step to name); the law book's data home and the
world-rules channel (decision 53, open — step 4's
gate reads a config-filled snapshot until a decision
gives the rules a home); the clone record's schedule
JSON shape (decision 18's column, unshaped); decision
19's wake/sleep numbers; and everything the designs
defer to Afterlife — the API's map extension for
smart objects (decision 8) among it. Nothing in this
list blocks a resident clone living his day on a
local setup today.

# Brains build log — 2026-12-20: the conversation
prompt in the first person

Dirk's step, named after the first live conversation
with the Gandhi clone. Two changes, both about how
the clone reads his own system message:

1. **First person everywhere Brains generates text
   for the conversation prompt.** The frame read
   "Your name is %s." and "You are talking with %s.";
   the invars lines read "Right now you feel ..." and
   "You are rested."; the world rendering "You are in
   the Living room. Near you: ..."; the goal slot
   "What you want most right now:"; the self block
   "Your character:", "The life you were given:"; the
   recall labels "(your own life, ...)" and "(the life
   you were given, from the biography, ...)". Dirk's
   reason: in the second person the model reads a role
   description and plays a character; in the first
   person he reads his own state, the way he would
   keep a diary. All of it now reads "I": "My name is
   %s.", "Right now I feel ...", "I am rested.", "I am
   in the Living room. Near me: ...", "What I want
   most right now:", "My character:", "The life I was
   given:", "(my own life, ...)", "(the life I was
   given, from the biography, ...)". The self block's
   two headings went along: "About myself:" and
   "Things I like:". The `persona` config text is the
   clone's own words and follows the same convention —
   the example in brains.conf.example is rewritten in
   the first person (its old "You answer briefly ..."
   sentence is gone; the length rule now lives in the
   conversation block below).

2. **A conversation block, not narration.** Gandhi
   described his surroundings and his feelings the way
   a story does ("the sun shines on my face and the
   wind blows softly") instead of talking with Dirk.
   Directly after the name line, the frame now carries
   one fixed block (the partner's name fills the %s):

   "I am in a real conversation with %s. I speak as
   myself, the way people talk together. I do not
   describe my surroundings or my feelings like a
   story; I am in this conversation, not narrating
   it.
   When the question is small, my answer is small and
   to the point, without filler. When a matter
   deserves more room, I take it, in my own way."

   The second paragraph is the length rule Dirk asked
   for in the same breath: short when the question is
   small, room when the matter deserves it, no filler
   — in the clone's own style, which the persona
   carries.

Changed files: src/brain.c (frame, recall header and
provenance labels), src/emotion.c (EMOTION_INVARS,
all branches incl. the mood clause), src/body.c
(BODY_INVARS, all clauses; the "; "-join and the
first-letter capitalisation compose unchanged —
"I am rested; I feel a little tense."), src/
worldmodel.c (WORLDMODEL_RENDER place and near
lines), src/goals.c (the goal slot's three leads,
incl. "A promise I made, still standing: " and "Also
on my mind: "), src/self.c (the self block's
headings), brains.conf.example (persona example),
README.md (the three places quoting the old label
shapes). Because the renderers are shared, two
neighbours moved with them, stated so they are not
discovered later: the emotion/body snapshot text
stored with experiences (brain.c renders the same
invars lines into the memory snapshot) and the goal
and self blocks the think worker prepares — both are
ferried into this same prompt, and both now read in
the first person there too.

Deliberately NOT changed (Dirk has not decided the
think-side voice): think.c's reflection and review
prompts and their system texts; biography.c's parse
prompts; brain.c's day-plan drive lines ("Your
strongest pull today is your %s drive"), which feed
the think loop, not the conversation prompt; and
worldmodel.c's WORLDMODEL_PREDICT stated lines ("it
would burn your fingers"), which no live caller
sends to the prompt. Design v2 section 4.4 still
quotes the second-person shape; the design update is
Dirk's to call, like the think-side voice.

## Tests

Every suite expectation asserting the old strings was
updated to the new shape (mockcortex's name triggers
included); no assertion was weakened. The inner-state
suite gained one check, (1e): the captured system
message carries "My name is Kloon Karel.", the
conversation block verbatim (both paragraphs, the
partner named), so the suite stands at 14 checks
where it stood at 13.

Full regression, Release and ASan builds, -Wall
-Wextra, zero warnings, identical readings on both:
step-1 8/8, step-2 13/13, step-3 20/20, inner-state
14/14, retrieval 20/20, think 22/22, goals 26/26,
worldmodel 12/12, self 20/20, biography 26/26,
step-4 21/21, resident 31/31 — the C unit tests
(innerstate, worldmodel, floor, schedule) ride inside
their suites and are green with them.

## Not tested

What only Dirk's machines can prove: whether a real
model (gemma2:2b today) actually converses more and
narrates less under the new prompt, and whether the
first person holds over a long conversation. The
mock Cortex is a contract double; it proves the
prompt's shape, never its effect.

# Brains build log — 2026-12-22: the stage (design v2
section 5A)

Dirk's step, named the same day the fragment loops
showed themselves live: Bram's answers collapsed into
"Five. Three." and "We walk.", Gandhi answered three
different questions with the same "…Dust.", and
gemma2, gemma3 and llama3 all did it — so the cause
was what Brains feeds every model, not the model.
Section 5A of the design (written earlier that day)
is the answer: the conversation prompt becomes a
small stage, and a speech gate stands between the
stage and the visitor. This build implements the
prompt and gate halves; the thinker-as-editor half
(section 5A.4, consolidation as compression) is the
named remainder, not built here.

## What changed

1. **The prompt is the stage** (brain.c,
   BRAIN_BUILDREQUEST). It now assembles: the persona
   (the identity card's seed), the invars lines as
   before, at most `stagemaxlines` lines of the self
   block (BRAIN_STAGELINES — the full self still
   exists behind the stage, only its first lines are
   served), the world and goal renderings as before,
   and only the last `stagemaxturns` turns of the
   history. The full persisted history still loads at
   startup and still grows; nothing is forgotten —
   the conversation simply no longer sees past its
   newest turns, so a fragment an old turn left
   behind cannot echo into today's prompt.

2. **Raw recall leaves the conversation prompt.**
   BRAIN_RECALL still runs at every turn's start —
   it logs its scores and meters its embedding
   exactly as before — but its rendered block is no
   longer placed in the prompt. Retrieval's customer
   is the thinker now (section 5A.6). The clone's own
   earlier utterances, recalled raw, were the hall of
   mirrors the loops fed on.

3. **The speech gate's repeat check** (brain.c,
   BRAIN_GENPUMP and the gate helpers above it), next
   to the stage-direction strip guard of the same
   day, whose behaviour is unchanged. The gate is
   deterministic and judges fragment-scale replies
   only, against the clone's last three replies:
   (a) a verbatim repeat of an earlier reply of at
   most 6 content words, or (b) a reply built of
   fragments (every sentence at most 2 content
   words, at most 12 in all) whose words mostly
   already stood in the last three replies. Its
   streaming form: sentences go out as they are
   generated, as they always did — unless the reply's
   first sentence is itself fragment-scale and
   already stood as a sentence in a recent reply.
   Then the whole reply is held unsent until the
   generation completes and is judged whole. A held
   repeat is regenerated once, with the repeated text
   named in the prompt ("You already said: ... Do
   not repeat it; answer the question in your own
   words."); a regeneration that repeats too is
   never spoken and never stored — the fallback
   sentence closes the turn and is what the history
   and the memory keep. Every hold is logged plainly
   ("reply held: repeat of earlier reply"). A held
   reply that is aborted or fails midway was never
   sent at all, so nothing of it is metered.

4. **Two config keys** (config.c, brains.conf.example):
   `stagemaxturns` (default 8) and `stagemaxlines`
   (default 3), loaded the shared way — defaults,
   file, BRAINS_ environment — like every other key.

## Tests

New suite `tests/test_brains_stage.py` — 10/10:
the history cap (with stagemaxturns=2 a poisoned
early turn's words are nowhere in the captured
request, the newest turn is), the gate's
regeneration under the ban (the listener hears the
corrected answer, the ban line stands in the
regeneration request), the persistent repeat ending
in the fallback sentence with the repeat never sent
and never stored, and a normal turn afterwards
whose history holds each delivered reply exactly
once. The mock Cortex gained "herhaal" shapes for
it. Suite expectations that asserted the old prompt
shape were updated to section 5A, none weakened:
the retrieval suite's (2), (3) and (5) (recall now
proven in its log, its absence from the prompt
asserted), the think suite's (5) (same flip for a
recalled thought), the biography suite's (6a)/(6b)
(provenance labels absent from the prompt; the seam
lives in the store), the narration suite's (3) (its
scripted spoken sentence is a verbatim repeat of
the previous turn's reply and is now, correctly,
held by the gate) and (7b) (the recent window), and
the self suite's prompt-capture runs open the line
cap (stagemaxlines=12) to keep proving the full
self rendering.

Full regression, Release and ASan/UBSan builds,
-Wall -Wextra, zero warnings, identical readings on
both: step-1 8/8, step-2 (llm) 13/13, step-3 20/20,
inner-state 14/14, retrieval 20/20, think 22/22,
goals 26/26, worldmodel 12/12, self 20/20,
biography 26/26, step-4 21/21, narration 12/12,
stage 10/10, resident 31/31 — the C unit tests
(innerstate, worldmodel, floor, schedule) ride
inside their suites and are green with them. (The
resident suite's ASan run was interrupted once by
a runtime restart that temporarily removed the
environment's libwebsockets/MariaDB packages; once
they were restored it was re-run and read 31/31,
so no reading is missing.)

## Not tested

What only Dirk's machines can prove: whether Gandhi
and Bram, restarted on this build with their
poisoned histories, now hold a conversation — the
gate caps what their old fragments can still do
(the last 8 turns, and no repeat of them), and the
stage suite proves the mechanism against the mock,
never its effect on a real model. Section 5A.4's
other half — the thinker as editor, consolidation
as compression, the "does it answer?" gate check —
is not built; it is the named next step if Dirk
calls it.

# Brains build log — 2026-12-22 (evening): the card's
anchor facts (cardfacts)

A small follow-up to the stage, commissioned the same
evening. After the section 5A build, the stage prompt
was A/B-tested against Dirk's real Cortex (gemma2:2b)
from outside: the old full prompt leaked its planted
fragments into the answers ("...a seed." opening one,
"that seed" closing the next), while the stage prompt
answered clean — and adding a few factual anchor
sentences to the card ("What I know about myself: ...")
removed the remaining confabulation: Brandon Cole then
told how Cole Air began (the cancelled flight, the
blackboard, the sold seats) correctly, where without
the facts he invented a music producer. Dirk was asked
whether the anchors should be baked into the biography
text or stand as their own setting; he left the choice
to Muse ("Wat is het beste? In dit geval weet ik het
niet"), and the answer is B: the card is a setting of
who he is, not a chapter of his life — anchors can be
corrected without re-importing a biography.

## What changed

1. **New config key `cardfacts`** (config.h,
   config.c, brains.conf.example): a single line of
   anchor facts, loaded the shared way (defaults —
   empty — then the file, then BRAINS_CARDFACTS),
   handled exactly like persona (1024-byte buffer, the
   reader's `#` truncation included). No panel change:
   the PHP beheer caps persona at 950 chars and
   cardfacts is a separate key, so the panel could
   later grow its own field for it; that is a panel
   step, not this one.

2. **Served on the stage** (brain.c,
   BRAIN_BUILDREQUEST; brain.h carries the field and
   a warn-once flag): when cardfacts is non-empty it
   stands in the system message directly under the
   persona, prefixed with "What I know about myself: "
   — unless the value already opens with that prefix,
   in which case it is served as it stands. It is part
   of the stage itself, never trimmed by
   stagemaxlines. If the facts would overflow what is
   left of the system message, snprintf cuts them
   cleanly at the buffer's end, the stage goes on
   without the tail, and one plain warning is logged
   ("cardfacts is too long for the prompt; its tail
   was cut") — never a crash, never a silent loss.

## Tests

The stage suite grows by three checks, 17/17:
(5a) with cardfacts unset, no facts line stands in the
system content — the prompt is exactly the section 5A
shape; (5b) set, the facts stand directly under the
persona under Brains' own heading, exactly once, and
the clone answers as usual; (5c) a value that already
opens with the heading keeps it once, not twice, and
a near-cap value (993 chars) is served whole while
the clone still answers.

Full regression, Release and ASan/UBSan builds,
-Wall -Wextra, zero warnings, identical readings on
both: step-1 8/8, step-2 (llm) 13/13, step-3 20/20,
inner-state 14/14, retrieval 20/20, think 22/22,
goals 26/26, worldmodel 12/12, self 20/20,
biography 26/26, step-4 21/21, narration 12/12,
stage 17/17, resident 31/31 — the C unit tests ride
inside their suites and are green with them. (The
ASan pass was interrupted once by a runtime restart
that removed the environment's libwebsockets/MariaDB
packages; once the environment restored them and the
MariaDB server was started again, the pass was
resumed and completed, so no reading is missing.)

## Not tested

What only Dirk's machines can prove: a clone restarted
on this build with a filled cardfacts line — Brandon
with his Cole Air anchors in the config — holding the
facts over a long real conversation. The A/B that
motivates the key ran against the real Cortex but
through hand-built prompts, not through Brains; the
stage suite proves the serving mechanism against the
mock, never its effect on a real model.

## 2026-12-26 - Dirk's static-libcurl link fix adopted
The CMakeLists.txt in Yvonta/brains carries Dirk's own
fix for the static-libcurl link failure (extra finds
for ssl, crypto (as CRYPTO_LIB) and nghttp2, plus
nghttp2/ssl/crypto and z on the link line; his commit
"z"). That version is adopted here verbatim, replacing
a pkg-config-pattern edit made the same day before his
repo was checked - his fixes must not be overwritten by
delivered trees again. Also adopted from his repo:
.gitignore and LICENSE.
  One adaptation was needed: his NGHTTP2_LIB find has no
  REQUIRED, so on a machine without the nghttp2 dev
  library the variable stays NOTFOUND and putting it on
  the link line is a hard CMake error (hit on the build
  VM). It is now linked only when found; on Dirk's
  machine, where it is found, the link line is unchanged.
