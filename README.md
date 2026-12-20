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

**This is build step 3 (clone data, local memory,
metering) plus v2 layer 2: inner state (emotion + body),
v2 layer 3: hybrid retrieval (experiences, embeddings,
recall), v2 layer 4: the think loop (reflections,
praise/criticism classification, budgets, the droom),
and v2 layer 5: goals and the review step (wishes,
insights, frustrations, the goal slot in the prompt),
and v2 layer 6: the world model (entities as property
lists, the consequence table, prediction), and v2
layer 7: consolidation and the self (the nightly
settling of the day into facts, person models and the
self-narrative; the social circle; the character
traits under their evidence rule), and v2 layer 8:
timeline and biography (the spine under both lives,
the import that makes a clone from a written life,
and the export that is the clone's alone to give),
and v1 step 4: arbitration and autonomy (the floor,
the one decide gate every outward act passes,
clone-to-clone chatter under its budget and exchange
bound, promise goals, and the recording indicator),
and v1 step 5: resident life (the day rhythm of a
resident clone — dozing, the wind-down, sleep with
the droom inside it, the morning wake — the body's
recovery in sleep, the drives, the day plan, and the
walks between his rest place and the living room).
With step 5 the build is complete: every step of
the v1 build order and every layer of the v2 build
order stands built and tested.**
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

V2 layer 2 gives the clone an inner state. The `emotion`
module holds the design's three-tier emotion taxonomy
(Plutchik's eight mains, their sub-emotions and nuances)
as data, appraises conversation events by rule — an
arrival raises interest, a departure after a real
conversation raises loneliness, being spoken to raises
attentiveness, a barge-in startles, a shouting-shaped text
reads as conflict — and decays feelings into a slow mood.
The `body` module keeps the body state (energy, sleepneed,
warmth, comfort, pain, tension, socialsaturation) on its
slow, circadian-shaped dynamics; the body also appraises
into the emotions (pain startles, fatigue bores, comfort
contents). Both render into every prompt as two `invars`
lines — the clone's answers gain a weather — and both
persist in the encrypted `state` table (`emotionstate`,
`mood`, `bodystate`) when memory is on, in RAM only when
it is off. No new tables, no LLM change, no new config
keys. See `BUILDLOG.md` for the build/test record,
including how a "final" text is recognised on the wire
the built Axon actually speaks.

V2 layer 3 makes the clone remember visits. When a human
leaves after a real conversation, the whole visit — its
turns as text — becomes one `experiences` record: the
text encrypted in the payload together with the full
emotion+body snapshot of the encoding moment (the
strongest feeling's three tiers, the valence, the body's
seven values), importance and provenance as plaintext
bookkeeping, and its blind-index keyword tokens written
with it. Its embedding is computed at write time through
Cortex (`POST /api/embed`, model from the `embedmodel`
config key, default `nomic-embed-text`) and stored
encrypted in `embeddings` — an index, not the memory: a
failed embedding leaves the experience standing,
vectorless, still findable by keyword and emotion. Every
embedding call (the write-time one and each retrieval
query) is metered under its own API stage, `embedding`
(Dirk's decision 5), through the same outbox as the `llm`
reports. On each new human text, the brain embeds the
text plus its current feeling as the query, gathers a
bounded candidate set (keyword hits plus the most
important and most recent experiences, `recallcandidates`,
default 200), decrypts and scores them in-process with
the design's weights (0.40 vector + 0.25 emotion + 0.15
keyword + 0.10 importance + 0.10 recency, configurable as
the `weight*` keys), and renders the top `recalltop`
(default 3) into the prompt's system message, each with
its provenance — `(my own life, lived, <date>)`. Only
memories textually linked to the query (a vector overlap
or a keyword hit) can surface; emotion, importance and
recency rank them. Recall takes single-digit milliseconds
in the tests and is logged per turn with its top score
and per memory with all five score components.

V2 layer 4 gives the clone an inner life between
conversations: the think loop. A worker thread — its own
CORTEX, its own memory handle, never on the reply path —
wakes on the think tick (`thinktickseconds`, default
5 s). After a completed conversation turn it first
classifies the exchange (one small LLM call: praise,
criticism, or neither — §3.3's assignment; only an exact
one-word answer fires the layer-2 praise/criticism
appraisal, on the main thread that owns the emotion
state) and then reflects on the turn. Idle, it reflects
less often (at most one thought per `thinkidleseconds`,
default 180 s) on the oldest lived experience not yet
reflected on. Once per night a short processing window —
the droom (`thinkdroomstart`/`thinkdroomminutes`, default
03:00 for 30 minutes) — thinks at the tick cadence under
the nightly budget instead of the hourly one. Each
thought is ONE reflection, produced by the think model
(`thinkmodel`, defaulting to the `llmmodel` — decision 6)
with its output capped (`thinkmaxtokens`), and stored as
an `experiences` record with origin `thought`, kind
`reflection`, its emotion+body snapshot, and links to the
experiences it reflects on — so layer 3's retrieval can
surface it to the clone himself in a later prompt, as his
own memory. Thoughts are private (decision 1): their
content is never logged, never sent anywhere, never
readable through any interface; the log carries existence
signals only (counts, type, duration, token units).
Thinking never speaks (decision 7): a thought's proposal
is recorded on the thought experience and nowhere else.
Budgets are hard caps from the config
(`thinkbudgetperhour` for idle thinking,
`thinkmaxperconversation` for a conversation's own
reflections, `consolidationbudgetpernight` for the
droom; 0 is a hard off), the counters persist in the
encrypted `thinkstate` state row, and every completed
think call is metered stage `llm` through the step-3
outbox (requestid prefix `thk-`). A conversation event
aborts a thought in flight — it is abandoned, not queued
in front of a reply, and never metered — and at a zero
balance thinking is cut first; the conversation is never
starved for it. The loop runs only when memory and the
Cortex route are both live: thoughts live nowhere but
the encrypted store.

V2 layer 5 gives the clone aims of his own: goals, kept
by the review step. A reflection whose proposal is a
goal is stored as a `wish` thought — the first of this
layer's three thought types, next to `insight` and
`frustration`. Periodically the think loop stops and
reviews its own recent thoughts ("ik denk dus ik
besta", §2.5): at the end of a conversation (charged to
that conversation's pool), in the droom, and after every
five stored thoughts on the idle path (charged to that
path's pool) — one more think-model call, metered like
every think call, whose answer is a set of verdict lines
that Brains applies mechanically: the model proposes,
the rules dispose. A wish that survives review becomes
a goal in the `goals` table — always with its `why`
(the thought it arose from; a goal without a reason is
not stored), an importance of 1–100, a horizon, and a
computed priority: importance × urgency × opportunity,
where urgency reads the horizon (today 1.0, soon 0.6,
someday 0.3) and opportunity whether the person the goal
is about is present (1.0), absent (0.4), or nobody in
particular (1.0). Goals arise only from the clone's own
inner life — a visitor's direct instruction in
conversation creates none; the only path runs through
his own wishes and the review. The review also finds
connections (stored as `insight` experiences, appraised
as joy + interest), re-scores every active goal (a
person arriving can move a priority without a word
spoken), and counts blocks: a goal found blocked for
the third time produces a `frustration` experience and
the frustration appraisal — once per blocking episode,
never a silent rot. A goal can be completed or dropped
with a reason; it is never deleted. The top active
goals ride into every conversation prompt as the goal
slot (§4.4's third block, in the invars' quiet
situation-not-order shape), and goal-related experiences
are preferred idle-reflection material, so his current
aims steer both what he says and what he thinks about.
Goal and thought content is never logged (counts, ids
and priority numbers only) and never leaves the
encrypted store; goals persist across restarts like
everything else in the memory. No new config keys: the
design names none for this layer, and the review rides
on layer 4's think budgets — at zero budgets there is
no review and there are no goals.

V2 layer 6 gives the clone a world model: perception
without pixels (§7). Everything the clone knows about
where he is held as **entities with property lists** —
himself, each nearby participant, each smart object,
the room he is in. The model is fed only by channels
that exist: Axon's presence, speaking and nearby-state
packages (participants with position, distance, room
and speaking state, kept current as they move), and the
world's published map geometry, fetched once from the
Yvonta API's map endpoint (the same REST call Axon's
client makes) — its rooms, in the geometry's own order,
so the wire's room numbers resolve to named rooms. The
clone's own entity is seeded from the welcome's spawn
(Axon's nearby updates never include the receiver), and
his room is resolved from the map's own boxes until a
state package names it. A **consequence table** (§7.2,
as data) maps property patterns to effects in exactly
three places: body state, emotion appraisal, and
affordances. It is evaluated **before** contact as
prediction — the design's hot coffee: a mug at 85 °C
predicts pain, names the safe handle and the wait, and
changes nothing — and **at** contact as the outcome
(the burn's pain and tension, the startle → shock,
settling fear → unease, the flash of anger → annoyance
of §7.4's worked example). Time passes in the model: a
hot drink cools toward room temperature, so waiting is
a real strategy (in the layer-6 suite the prompt's mug
cools 85 → 84 °C between two questions). The model
renders compactly into every prompt — where the clone
is, then who and what is near, nearest first, with the
facts that matter ("mug (85 C, too hot to hold)") — and
a participant crossing into the hearing band after
being seen outside it is someone **approaching**: the
arrival appraisal fires once per crossing, through the
world model rather than beside it. Smart objects are
the one intake with no live source yet: a map that
carries an `objects` array (the Afterlife §3A shape)
becomes entities unchanged, consequences and all — but
the API's map extension is deferred to Afterlife, so
today that path is exercised by tests, not by a live
world. The model itself is live RAM state and writes
nothing to the memory store: what persists of the world
persists as experiences, facts and skills, as the
datamodel prescribes. No new config keys.

V2 layer 7 gives the clone a **self** (§8) and settles
his days by **consolidation** (§4.5). When the droom
window opens, the night's first work is consolidation:
the experiences of the days that have ended are
replayed, and one distil call turns what the day taught
into **facts** — each stored with the experiences it
came from, its source (`direct`) and its certainty
(`inferred`: the occasions were direct, the distilling
is an inference). Nothing is ever deleted: a fact a
later night replaces is marked superseded and kept.
The **person models** settle by rules, not by the
model's say-so: consolidation counts each person's
episodes from the day itself, weighs their warmth and
strength from the episodes' own feeling snapshots, and
moves the clone's own standing in the **social circle**
(§4.8) — entry at `metonce`, promotion by a significant
shared episode or by repeated warm ones, significance
(0–100) moving by its own steps beside the tier, drift
stepping a standing down when its person stays away,
betrayal dropping it at once — every change recorded
in the person's encrypted circle history with the old
and new values, the date and the causing experience.
The inherited standing (the biography's) is never
written by any of this; it is layer 8's import that
writes it, and decision 13's opening — the clone's own
standing starting from the inherited one — is wired
here and seeded there. Importance is
re-ranked with the night's distance (what the night
used rises a little, what it passed over fades a
little), and the day gains its line in the
**self-narrative**'s second volume, *the life I am
living*; the first volume, *the life I was given*,
exists and is empty until a biography fills it — the
two are never merged. The **character traits** live in
the encrypted state table with their evidence and full
change history: the review step may propose a trait
move (its last §2.5 output, deferred from layer 5),
but a trait moves only when the same direction is
supported by experiences from at least **three
separate occasions on different days** — counted from
the records themselves — and then only by a small
step; a proposal that does not yet carry is stored as
a thought with its evidence. The self renders into
every prompt in §4.4's persona place, after the inner
weather: his identity facts and preferences (facts
whose subject is himself), his salient traits with
their strengths, and the newest line of each volume.
Fact and narrative text is never logged (counts, tier
changes by name, trait names and strengths only — the
existence signals a steward may see). No new config
keys: consolidation draws on layer 4's
`consolidationbudgetpernight`, the droom's own cap.

V2 layer 8 gives the clone a **past before his own
life**: the timeline (§4.6) and the biography (§4.7).
Every experience the store writes — lived, thought,
imported — now also writes its **timeline** entry, the
spine the two lives hang on: filing labels only
(lifeowner, kind, eventtime, sequence, the record it
points at), with a payload only where the entry itself
has something to say (a gap's known text, an imported
event's passage reference). Experiences the earlier
layers wrote have no entries; the spine is an index,
so it is **backfilled** from the records themselves on
first use — rebuilding it loses nothing. The
**biography import** is how a clone is made, so it is
an operator's one-shot mode of the binary —
`brains --import-biography <file>` with the normal
`--config` — never a runtime surface: the clone record
is resolved through the API exactly as at startup, the
memory opens under the configured `memorykey` (a wrong
key imports nothing), the source text is stored whole
and encrypted in `sources` **before** any parsing, and
one parse pass by the think model (a strict line
format the code validates mechanically) yields the
given life: experiences, facts and person models, all
`lifeowner=original`, `source=biography`, each with
its certainty (`stated`/`inferred`/`uncertain`).
Silences in the life stay **gap** entries; a moment
told two ways stands as both tellings, cross-linked as
**alternatives** — never merged, never resolved. The
person models are seeded with the inherited standing,
and the clone's own standing opens at the same values:
decision 13's **starting chapter**, which his own
meetings then move only by §4.8's rules (layer 7's
machinery, which never writes the inherited side).
The self-narrative's first volume is filled from the
imported life in the order it was lived, and the
**activation** entry — written last, exactly once —
opens the clone's own life on the spine; a re-import
is versioned in `sources` and deduplicated by content
fingerprint, so the same biography never makes a
double life. Without a model configured the source
stands stored and the parse is honestly deferred to a
later import. Retrieval now ranges over **both lives**
under the unchanged §5.3 score, and the prompt renders
the provenance as what it is: an inherited memory
surfaces labelled *the life I was given, from the
biography*, with its certainty and its own date — never
dressed as the clone's own. The **biography export**
(§4.7's three forms — the given life, his own life,
and the combined life with the activation as a visible
chapter break, plus the imported source document
itself) is the clone's alone (**decision 12**): there
is no API endpoint, no Axon message type and no
operator command for it. The only road is the clone's
own: a thought whose proposal is an export is stored
as a **wish**, and the think loop's review — which
alone can carry a wish out — reads the form from the
wish's own proposal and executes it, writing the
document into the encrypted `sources` store and, when
the new `biographypath` config names a directory, also
as a readable file there. The export's writing runs on
the think worker and yields the floor to a conversation
like any thought; an aborted writing retries in the
next quiet moment (three attempts), and only a
completed writing is metered. One new config key:
`biographypath` (empty = the sources store only).
Nothing of either life is ever logged: counts, ids,
dates and tallies only.

Step 4 gives the clone company manners: the `floor`
module and the **decide step**. The floor is tracked
from Axon's own packages — speaking state (type 10)
and open typed turns mark who holds the floor, presence
(type 9) names who is there and of what kind — and
every outward act (a reply to a human, an answer to
another clone) passes the one gate, `FLOOR_DECIDE`,
which gathers the checks the earlier steps made ad hoc
in their established order: the memory gate, the
welcome's speak permission, addressing and the floor,
the route, and only then the balance on the generation
route (the graceful line, then quiet, exactly as step
3). A reply that must wait for the floor stays
unanswered and is retried by the tick; a turn that is
not his is **listened to** — heard, appraised,
remembered, stored — not answered. Addressing reads
the text the way people mean it: a vocative name (set
off by commas, at the start or the end, or after a
greeting) is who is spoken to; a name inside the
sentence is who is spoken about; with no name, the
conversation's shape decides (one known human, or the
current partner — a person, not a wire id: a partner
who rejoins under a new participant id is recognised
by name). Clone-to-clone **chatter** runs through the
same gate under §6.3's bounds: same room and that room
a living room (the world model's word), an hourly
budget in turns (`chatterbudgetperhour`, default 12),
an exchange bound (`chattermaxexchange`, default 4)
after which a cooldown (`chattercooldownseconds`,
default 300) falls, and the balance checked before any
chatter spend — chatter is the first cut when money
runs low, with no graceful line to a clone. Clones
never *initiate* in this step; an exchange is seeded
when a clone is addressed by name. The autonomy level
is the config key `cloneautonomy` (default
`responsive`; `silent` speaks only when spoken to and
never chatters) — the decided shape of §6.4's world
rule, consulted from a rules snapshot that today only
the config can fill, because no channel carries a
world's rules to Brains yet (the law book's data home
is decision 53's open question; nothing is invented
for it). `turntimeoutseconds` (default 0 = off) is the
§6.1 turn-timeout rule in the same snapshot. A
**promise** the clone makes in a delivered reply (the
phrases "ik beloof" and "I promise") is handed to the
think loop, which records it through its own plan
thought as a **promise goal** (§6.2 of the v2 design)
with the listener as witness; the review closes it
**kept** when the promised act happened (the goal's
done, appraised as satisfaction) or **broken** when it
can no longer be kept (appraised as regret, a nuance
of disappointment). The canned and fallback sentences
are configuration, not the clone's words, and are
never scanned for promises; an interrupted reply binds
him only by what was actually delivered. The
**recording indicator** (§12.3) is sent once after the
welcome — a type 14 package, `recording: true`, for as
long as the brain is present and hearing, which is the
truth — and the receiving path stands ready; the built
Axon accepts the package and ignores it and never
relays one, so no client sees it yet. That gap, and
the world-rules boundary, are stated in the BUILDLOG.

Step 5 gives a **resident** clone a day of his own:
the `schedule` module and the day rhythm. It runs
only for a clone whose API record carries
`resident = 1` (read at the connect, from the clone's
own record; every other clone lives exactly as steps
1–4 left him). The day has the design's tiers:
**awake**; **dozing** — alone in his room and quiet
for `dozeafterseconds` (default 900) he sits where he
stands and takes nothing up, until a human enters the
world or his name is spoken; **winding down** — the
config's sleep window approaches (`sleepstart`,
default 23:00, `winddownminutes` before it), his
autonomy falls to silent and he walks home to his
rest place (the welcome's spawn); **sleeping** — the
window open, the world empty, at home: he sits at his
rest place, present but not conversational, texts are
not taken up at all (no answer, no memory of them, no
spend), and the think loop does no thinking except
the droom's — the droom window and layer 7's
consolidation run inside the sleep, as §4.5 assigns
them to the sleeping tier. A visitor entering the
world wakes him (the tier table's named wake event);
a fellow clone's arrival does not. The wake itself
carries §4.5's step 6, undone until this step: the
mood moves most of the way back to baseline, the
drives are halved, and the body wakes with the
night's numbers — **sleep is where the body
recovers**: the sleep tick restores energy over
~7.5 hours and lets sleepneed fall over ~8, the
recovery path layer 2 deliberately left open. The
**drives** of §2.4 (social, curiosity, rest,
completion) are slow variables in the schedule
module; a drive that crosses `drivewishlevel`
(default 70) becomes a wish candidate the think loop
takes up at its next idle wake, under a six-hour
per-drive cooldown — and the claim happens only at
the point of consideration, so a wake the idle gate
or the night turns away cannot drop a crossing the
brain posted once. The **day plan** — his sleep
window, his standing goal (the think loop's top
goal), his strongest drive — is composed on the main
thread, stored encrypted in the `state` store (kind
`dayplan`), recomposed at the connect, at every wake
and when the standing goal changes; it stands in
every think prompt and biases the idle think
candidates above even the goal's own bias. His
**placement** is his rest place and the living room:
at a wake, and at a daytime connect, the drift to
the living room is a *proposal* through step 4's
decide gate (the proposal act's first brain-carried
use — `cloneautonomy` social/resident allows it,
responsive does not), and the walk itself is dead
reckoning: Axon integrates a participant's intent
authoritatively but never sends a participant his
own state, so the schedule module integrates the
same estimate from the intents sent (walkspeed
1.6 m/s, as Axon's rules name it) and the world
model's self entity follows the estimate. A restart
recovers the resident state from the store (tier,
place, the body's numbers, the plan): a restart
inside the night resumes sleeping, and offline hours
are ticked through the sleep dynamics, not the
waking ones. The clone record's `schedule` JSON
(decision 18) is deliberately not read — no decision
shapes its keys; the window lives in `brains.conf`
(`sleepstart`, `sleepminutes`, `winddownminutes`,
`dozeafterseconds`, `drivewishlevel`), and decision
19's wake/sleep numbers remain open, so the defaults
are config, not doctrine. Sleep's presentation is
v1 §9.1's *shown resting* choice: he stays connected
and sits at his rest place; the disconnected form
would need the reconnect machinery no step has
built. No greeting text exists anywhere in the
design or the config, so the morning wake is silent:
he stands, the plan is written, the drift proposes —
he does not speak first. All of it is stated, with
the readings taken where the design does not speak,
in the BUILDLOG's closing entry.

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
| `cortex` | LLM client: Ollama through Cortex (`/api/chat`, NDJSON token stream, sentence splitter, abort) on libcurl; plus the embedding call (v2 layer 3: `/api/embed`, one text in, vector + `prompt_eval_count` out); a per-instance output cap (`options.num_predict`) the think loop sets on its own client (v2 layer 4) |
| `yvontaapi` | Yvonta API client (step 3): clone-record fetch (`cloneget`), balance, usage reports under a stage (`llm`, and `embedding` since v2 layer 3) — same JSON-RPC + `Api-Token` mechanism as Axon's client; plus the map geometry fetch (v2 layer 6: the one REST call, `GET /v1/worlds/{id}/map/geometry` with the `Api-Token` header and ETag, mirroring Axon's client) |
| `memory` | the clone's local memory (step 3): standalone MariaDB, one database per clone, datamodel schema bootstrap, AES-256-GCM payloads (OpenSSL EVP), history/persons/state/outbox; plus experiences, embeddings and blind-index keyword tokens with the in-process hybrid scoring (v2 layer 3); plus thought experiences and the recent-experiences read (v2 layer 4); plus typed thought writes (wish/insight/frustration) and the goals store (v2 layer 5); plus the facts store with supersede, person models as whole records with their circle history, and consolidation's batch/day/importance reads (v2 layer 7); plus the timeline spine written with every experience, its backfill, the `sources` store, the biography import's writers (imported experiences and facts, contradiction alternatives, the decision-13 person seed) and recall over both lives with provenance (v2 layer 8) |
| `metering` | usage metering (step 3): requestid generation, outbox enqueue, the retrying sender thread, the balance cache — reports both the `llm` and the `embedding` stage |
| `emotion` | the emotion system (v2 layer 2): the three-tier Plutchik taxonomy as data, the emotion state, rule-based appraisal from conversation events, decay into mood, the emotion invars line |
| `body` | the body state (v2 layer 2): energy, sleepneed, warmth, comfort, pain, tension, socialsaturation — slow circadian-shaped dynamics, event entry points, the body invars line |
| `think` | the think loop (v2 layer 4): a worker thread that classifies completed exchanges (praise/criticism, §3.3) and stores reflection thoughts as experiences with origin `thought`, under the hourly / per-conversation / nightly budgets; plus the review step (v2 layer 5): periodic self-review of the recent thought chain whose verdicts the goals module executes, with the goal slot ferried to the prompt; plus consolidation (v2 layer 7): the droom's nightly settling — the distil call, the circle mechanics and drift applied in code, the importance re-rank, the narrative line — and the review's trait verdicts handed to the self module, with the self block ferried to the prompt beside the goal slot; plus the review's export verdicts (v2 layer 8) handed to the biography module — the only execution of a biography export in the program; existence-signal logging only — thought content never leaves the encrypted store |
| `goals` | the goal set (v2 layer 5): goal records over the memory module's `goals` table — the mandatory `why`, importance, the computed priority (importance × urgency × opportunity), the status lifecycle (active/paused/done/dropped, never deleted), the three-blocks count, and the prompt's goal slot rendering |
| `self` | the self (v2 layer 7): the self-profile as a cache of the facts whose subject is the clone, the character traits in the encrypted `traits` state row (strength, evidence links, the full change history, moved only under §8's three-separate-days rule by one small step), the two-volume self-narrative (the life I was given — filled by layer 8's import and closed at activation — and the life I am living, appended by consolidation), the consolidation cursor, and the prompt's self block rendering |
| `biography` | the biography (v2 layer 8): the import pipeline of §4.7 (the operator mode's engine — source stored whole in `sources`, the model's parse validated mechanically into original-life records, fingerprint deduplication, contradiction alternatives, the volume-1 fill, the activation) and the export (§4.7's forms, the combined life's chapter break at the activation), reachable only from the think loop's review executing the clone's own wish (decision 12); existence-signal logging only |
| `worldmodel` | the world model (v2 layer 6): entities as property lists (self, participants, smart objects, rooms) fed by Axon's presence/speaking/nearby packages and the API's map geometry; the consequence table of design §7.2 as data — prediction before contact, outcome at contact, through the body and emotion modules — the cooling curve, the hearing-band approach event, and the compact world rendering for prompt assembly; live RAM state only, nothing persisted |
| `floor` | arbitration (v1 step 4): the floor state from Axon's speaking/presence packages, the addressing judgement (vocative first, then mention, then the conversation's shape, with the partner tracked as a person across rejoins), the one decide gate for every outward act (verdicts ALLOW / GRACE / WAIT / SKIP / LISTEN with the route, and the proposal verdict step 5's drift consults), the chatter budget window, the exchange bound and cooldown, and the rules snapshot the gate consults (autonomy, chatter numbers, turn timeout — config-filled today, no world-rules channel exists yet) |
| `schedule` | resident life (v1 step 5): the day rhythm's tiers (awake / dozing / winding down / sleeping) and their window math, the four drives of v2 §2.4 as slow variables with their crossing and re-arm, the dead-reckoning walk (intents out, the position estimate integrated at Axon's own walkspeed), and the resident state's serialise/roundtrip for the encrypted store — pure state and judgement, no I/O: the brain feeds it the clock and the world, and walks where it says |
| `log`, `commons`, `linkedlist` | shared support modules, same as Axon's |

Of design §13.1's module table, `schedule` now stands
built (step 5); `persona` and `movement` were never
built as separate modules — the persona lives in the
config and the prompt assembly, and movement is the
brain's intent sender plus the schedule module's
dead reckoning — and nothing here stubs them. The
build programme is complete: v1 steps 1–5 and v2
layers 2–8 all stand built, each with its suite
green on the Release and the sanitizer build. What
remains open is not Brains code: the API's
concurrent-usage-report race (found by the step-4
suite, the API's own step to fix), Axon's two known
defects (the fractional-spawn truncation and the
discarded stream-error message), the law book's data
home (decision 53, open), and everything the designs
defer to Afterlife.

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

`tests/test_brains_innerstate.py` is the v2 layer-2 suite:
the step-3 stack plus `tests/test_innerstate.c`, a C unit
test for the emotion/body dynamics. It checks: the unit
test (taxonomy as data, appraisal, saturation, decay and
mood at the design's rates, blends, body dynamics, the
serialise roundtrip); the prompt Cortex receives carrying
the emotion and body invars lines, with the emotion line
moved by an arrival and by being spoken to; the appraisal
log lines with their causes; a shouting-shaped text
appraising frustration and tensing the body; the three
inner-state rows (`emotionstate`, `mood`, `bodystate`) in
the encrypted state table; a shutdown save whose summary
the restart's load line matches; and the invars lines
riding into the prompt with no `memorykey` (RAM-only
state).

`tests/test_brains_retrieval.py` is the v2 layer-3 suite:
the step-3 stack, with the mock Cortex extended by an
`/api/embed` endpoint (deterministic bag-of-content-words
vectors of 768 dimensions in Ollama's shape, API-Key
enforced, an unknown model answered 404, and every embed
request dumped so the suite can recompute its token
counts). It checks: a distinctive conversation stored at
departure as one experience with a ciphertext payload, an
embedding row and blind-index tokens; a later unrelated
cue recalling nothing and a related cue recalling the
visit into the captured prompt (after a restart, with the
visit's first turn out of the history window); emotion
match deciding the ranking between two similar-text
experiences with different snapshots (a friendly visit
against a barged-into one); every embedding call landing
at the API exactly once as stage `embedding` with the
mock's token units; and, with the embedding model unknown
to Cortex, conversation unaffected, the experience stored
vectorless and still recalled by keyword.

`tests/test_brains_think.py` is the v2 layer-4 suite: the
step-3 stack, with the mock Cortex routing the think
loop's two call shapes on their system messages (a
classification that answers one word, and a reflection
with known marker sentences; a "langzaam" thought runs
slow, as the abort window). It checks: idle thinking
producing thought experiences at the configured cadence
and stopping at the hourly budget; the in-conversation
cadence (one reflection per completed turn) against a
600 s idle interval producing none; privacy — the
thought marker text nowhere in Brains' full log and not
in the raw payload bytes, while `origin='thought'` rows
exist; no chat package sent while idle (the observer
receives nothing); a reflection on an earlier visit
recalled by layer-3 retrieval after a restart (its
marker text in the captured prompt, labelled a thought);
think metering exactly once per completed think call
(stage `llm`, prefix `thk-`), with an aborted think
neither stored nor metered; praise firing the praise
appraisal, criticism the guilt appraisal, and an
uncertain classification firing nothing; and the droom
thinking under its nightly cap instead of the hourly
budget. The step-3, inner-state and retrieval suites pin
the think budgets to 0 in their configs — a budget of 0
is the design's own hard off — so the loop never disturbs
their exact counts; this suite tests it with real
budgets.

`tests/test_brains_goals.py` is the v2 layer-5 suite:
the step-3 stack, with the mock Cortex extended once
more (two reflections come back as wishes ending in a
`Proposal: Goal: ...` line, and the review call is
answered by the mock's mechanical reviewer — goal,
blocked, done, importance and insight verdicts computed
from the review's own listing). It checks: a returning
wish becoming a goal with a `why` through the review,
stored encrypted (the raw payload holds neither the
goal text nor the wish text), with a later review's
material rendering the goal together with its why, and
the goal slot line standing in a later conversation's
captured prompt after a restart; the priority formula
moving exactly as prescribed (created at 70 × 0.6 × 1.0
= 42.0; an importance verdict of 90 moving it to 54.0;
a goal about an absent person created at 70 × 0.6 × 0.4
= 16.8 and re-scored to 42.0 by a review that runs while
that person is present); three blocked reviews producing
exactly one frustration (experience + appraisal) and a
fourth block opening a new episode without a second
one; the review's insight verdict storing an insight
experience with the joy + interest appraisal; a goal
completed by verdict — done as a state, not a deletion —
and surviving a restart as done; a visitor directly
ordering a goal in conversation creating NO goal; and
all review work metered once per review call (stage
`llm`, prefix `thk-`), with zero think budgets meaning
no review, no wishes and no goals at all. The suite
parks the droom window three hours ahead in every phase
config: inside the window, idle thinking would draw on
the nightly pool instead of the hourly one.

`tests/test_brains_worldmodel.py` is the v2 layer-6
suite: the step-3 stack, with the published geometry
replaced by the suite (same sha256-over-the-text hash)
by a variant whose living room covers the entry spawn
and which carries the §3A `objects` array — the
design's own mug and a bench. It checks: the map fetch
from the real API landing in the model (the log counts
2 rooms and 2 objects); the prompt's world rendering
carrying the room by name, a participant's live
distance (0 m at the shared spawn, 27 m after he walks
out of hearing, 3 m after he returns), the mug as
"too hot to hold" and the bench as a seat; the approach
appraisal firing exactly once when the participant
crosses back into the hearing band, and not on leaving
or on staying near; and a second phase with the
mapversions row deleted, where the fetch 404s, Brains
logs it and runs on mapless, and the conversation still
works with the rendering fallen back to what the wire
itself says. The suite also compiles and runs
`tests/test_worldmodel.c`, the engine-level unit test:
the §7.4 coffee chain end to end (the property list in;
the prediction out — pain +30, tension +15, shock /
unease / annoyance, the handle and the wait offered,
nothing changed; then the contact outcome applied;
then ten minutes of cooling until the same mug predicts
pleasantly warm), the object intake, the approach band,
the seat affordance, the welcome seed and the room
resolution. The inner-state suite's prompt-line filter
gained an exclusion for this layer's place clause (it
counts the *body* line; the world rendering's "I am
in the …" is situation, not body).

`tests/test_brains_biography.py` is the v2 layer-8
suite: the step-3 stack, with the mock Cortex extended
once more (the import's parse call answered by a
mechanical parser over the fixture biography; the
export's prose call echoing the listing's own material;
reflections holding "levensverhaal" wishing for an
export, the review answering with an `Export:`
directive) and a short fictional biography fixture
(`tests/biography-fixture.txt`: a Zwolle baker's life
with a marriage, a daughter, one silent stretch and
one contradiction — two hometowns). It checks: the
import storing the source whole and encrypted (the
fixture's name and town absent from the raw bytes) and
yielding the original life — 8 experiences, 2 facts,
2 persons, 1 gap, the contradiction kept — with volume
1 filled and exactly one activation; a wrong
`memorykey` importing nothing and a missing file
failing; decision 13 at the seed and after the first
own meeting plus a consolidation (the inherited
standing untouched, no significance "opening at 10");
no clone-life spine entry predating the activation;
the re-import versioned and fully deduplicated; the
three exports driven only through the clone's own
wish → review path (nothing exported before the first
wish), the combined form walking both lives around
the chapter break, each single-life form holding only
its side, and every export also standing in the
`sources` store; no other door (by inspection: the
think loop's review is the only caller of the export);
and retrieval's provenance — an inherited memory
labelled as the given life in the captured prompt, a
lived one as the clone's own.

`tests/test_brains_step4.py` is the v1 step-4 suite:
the step-3 stack with **two** Brains processes (Kloon
Karel and Kloon Sjaan) and two scripted humans against
the real Axon/API/MariaDB and the mock Cortex (whose
conversation answers gained scripted shapes for the
introduction that seeds an exchange, the two clones'
one-sentence answers to each other, and a promise
reply). It also compiles and runs `tests/test_floor.c`,
the gate's unit test (45 checks: addressing — vocative,
mention, partner, partner-rebind — the floor's hold and
release, the gate's check order, the chatter bounds,
the budget window, the turn timeout). It checks: the
recording indicator sent after the welcome (and the log
stating the built Axon's accept-and-ignore truth);
the floor — while Henk's typed turn is genuinely open,
Bep's addressed reply **waits** and nothing is sent,
and when his turn closes she is answered while his own
text is listened to; a Henk↔Bep exchange naming each
other gets no clone reply (both turns listened to),
and a nameless text from the current partner is
answered; clone-to-clone — an introduction seeds a
bounded exchange (seed + four turns, alternating) that
stops at the exchange bound on the side that saw the
other join, each clone metering only its own replies
with the API rows agreeing; a budget of 1 stops the
next exchange at the budget; a map v2 that moves the
spawn into the kitchen puts the clones in different
rooms and the gate refuses the seed text (room) — no
exchange; a promise in a delivered reply becomes a
promise goal through the think loop (one goals row,
marked `[promise]` in the review's material) and the
review marks it **kept** when the promised act is
reported done in-world; and the decide gate at zero —
a slow in-flight turn finishes after the balance is
zeroed mid-generation, then one graceful line to the
next speaker, then quiet, with no new metering.

`tests/test_brains_resident.py` is the v1 step-5
suite: the step-3 stack with a **resident** clone
(`tests/step5fixtures.py`: the step-4 world — kitchen
spawn as the rest place, the living room west through
an open door — with both clone records created
`resident = 1`) and one compressed day timed by the
config knobs alone: the night opens 13 minutes after
the start, lasts 7, the droom a minute into it; a
45-second doze; a drive level a lone social drive can
cross in minutes. It also compiles and runs
`tests/test_schedule.c`, the schedule unit test
(32 checks: the window math across midnight, the
drives' crossing and re-arm over simulated hours, the
walk's arrival and heading convention, the state
roundtrip), and the floor and inner-state unit tests
grew with the step (54 and 29 checks: the proposal
verdict and the autonomy setter; the sleep tick and
the mood reset). It checks: the resident flag read
from the record, the day plan written at the connect,
and the morning drift walking him to the living room
(a joining human's own position tracking finds him
there — the walk is real on the wire); the day's
visits, the wensboom goal, the plan recomposed naming
it and standing encrypted, and the idle candidates
following the plan; dozing and its two wakes (a human
entering, his name spoken), with an unaddressed text
in the doze let go; the social drive crossing and
becoming a wish the think loop takes up; the
wind-down walking him home and the sleep falling with
the body numbers logged; in deep sleep a fellow
clone's arrival and text not taken up — no answer, no
wake, no usage report — while the droom opens inside
the sleep and the consolidation settles the (backdated)
day there; a restart inside the night resuming the
sleep tier from the store and settling nothing twice;
a visitor's arrival waking him to a conversation, and
his going back to sleep when she leaves; and the
morning — the window's end waking him with energy
restored and sleepneed fallen against the sleep-entry
numbers, the mood reset riding the wake line, a fresh
plan and the drift again. The day doubles as the
soak: the whole day's usage reports and the clone's
own tables stay at the day's size (69 reports, 20
experiences, 20 history rows in the reference run),
and the process exits clean on SIGTERM.
