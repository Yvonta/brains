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
