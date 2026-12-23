#pragma once

#include <stdlib.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdint.h>
#include <string.h>
#include <signal.h>
#include <time.h>
#include <pthread.h>
#include <libwebsockets.h>

#include "config.h"
#include "commons.h"
#include "linkedlist.h"
#include "log.h"
#include "buspackage.h"
#include "axonclient.h"
#include "cortex.h"
#include "yvontaapi.h"
#include "memory.h"
#include "metering.h"
#include "emotion.h"
#include "body.h"
#include "think.h"
#include "worldmodel.h"
#include "floor.h"
#include "schedule.h"

/*
 * brain - the one clone runtime of this Brains process.
 *
 * Step 1 (skeleton): the clone joins Axon as a normal
 * participant (hello/bye), receives text, and answers a final
 * text from a human. It sends movement intent (stationary at
 * spawn; it turns to face a speaker when it replies) and
 * tracks presence, speaking and nearby state.
 *
 * Step 2 (LLM pipeline): with cortexbaseurl set, the answer
 * comes from a real LLM on Cortex (the cortex module) instead
 * of the canned replytext sentence: a worker thread runs the
 * chat, its sentences are queued under a lock and streamed
 * to Axon as type 1 packages by the main loop, and Axon's
 * barge-in signal (an endstream with no speaker header)
 * aborts the running generation. A failed LLM route answers
 * fallbacktext once; an unset cortexbaseurl keeps the exact
 * step-1 canned behaviour. The last turns of the session are
 * kept in RAM as the prompt's history.
 *
 * Step 3 (clone data, memory, metering): with memorykey set,
 * the brain also runs its step-3 setup after the welcome:
 * fetch the clone record from the API, check the balance,
 * connect the clone's own encrypted memory (the memory
 * module), load the last history turns from it as the
 * prompt history, persist every completed turn there, and
 * meter every delivered LLM reply through the outbox
 * (the metering module). With no memorykey the whole step
 * is off and the brain runs exactly as step 2. With a
 * memorykey but an unreachable memory database or a key
 * that fails the canary, the clone does not converse at
 * all - no memory, no conversation, no plaintext fallback
 * (design v2 section 9.4); the setup retries while the
 * clone stays present. A zero balance winds the clone down
 * gracefully: finish the in-flight turn, one graceful line,
 * then present but quiet (design section 11.4).
 *
 * V2 layer 2 (inner state): the emotion and body modules
 * run alongside every step above. Conversation events are
 * appraised by the emotion rules (arrival, departure after
 * a visit, being spoken to, a barge-in, a shouting-shaped
 * text), the body follows its slow dynamics, and both are
 * rendered into the prompt as two invars lines - the
 * clone's answers gain a weather, nothing else changes.
 * The state persists in the encrypted state table when
 * memory is on (emotionstate, mood, bodystate rows) and
 * lives in RAM only when it is off.
 *
 * V2 layer 3 (hybrid retrieval): a completed visit - one
 * human's arrival-to-departure conversation - becomes one
 * experience in the memory (design v2 sections 4.2/4.3):
 * its turns as encrypted text, the emotion+body snapshot
 * at encoding time, its embedding computed at write time
 * through Cortex and its blind-index keyword tokens
 * written with it. At every new human text on the LLM
 * path, the text plus the current feeling are embedded as
 * the retrieval query and the memory scores its candidates
 * with the section 5.3 weights; the top recalls enter the
 * system message with their provenance. Embedding usage is
 * metered under its own stage (embedding) through the same
 * outbox; a failed embedding never blocks a conversation -
 * the experience stands, vectorless, and keyword/emotion
 * recall still finds it.
 *
 * V2 layer 5 (goals and review): the think loop's review
 * step maintains the clone's goals (the goals module);
 * the top active goals ride into the prompt as the goal
 * slot, and the review's appraisal outcomes (a goal
 * blocked for the third time, an insight found, a goal
 * achieved) are drained and fired here on the main
 * thread, exactly like layer 4's praise and criticism.
 * No goal ever arises from a conversation turn itself -
 * the only path runs through the clone's own thoughts
 * and the review (design v2 sections 6.2 and 2.5). Step 4
 * adds the one exception section 6.2 itself names: the
 * clone's own promise, spoken in his delivered reply,
 * which the think loop records as a promise goal through
 * its own plan thought - never a visitor's words.
 *
 * Step 4 (arbitration and autonomy): the floor module
 * tracks who holds the floor (speaking-state packages and
 * open typed turns), judges addressing, and gates every
 * outward act through the one decide step - the memory
 * gate, canspeak, the route, the wind-down and this
 * step's floor, autonomy, room, exchange and budget rules
 * behind FLOOR_DECIDE, in the order that preserves the
 * earlier steps' behaviour. Clone-to-clone chatter runs
 * through the same gate (bounded exchanges, an hourly
 * budget, living room only); a text that is not the
 * clone's to answer is listened to and remembered, not
 * answered. The recording indicator of section 12.3 is
 * sent once after the welcome and its receiving path
 * stands ready; the built Axon accepts the indicator and
 * ignores it, and never sends one - the build log states
 * that gap plainly, as it states the world-rules one
 * (decision 53: no channel carries a world's rules to
 * Brains yet, so the gate's rules snapshot is the clone's
 * configuration at the design's defaults).
 *
 * V2 layer 6 (world model): the worldmodel module holds
 * the clone's world as entities with property lists -
 * himself, the nearby participants (from the presence,
 * speaking and nearby packages this brain already
 * receives), the rooms of the world's published map
 * (fetched once in the step-3 setup through the API
 * client), and any smart objects a map ever carries.
 * The model's rendering rides into the prompt as the
 * situation block; a participant crossing into the
 * hearing band after being seen outside it is appraised
 * here as someone approaching; and the consequence table
 * (body effects, appraisal, affordances, prediction)
 * lives in the module, ready for the channels that will
 * one day carry objects and contact. The model is live
 * state only - nothing of it is persisted (the datamodel
 * is explicit), and with no published map it simply has
 * no room names.
 *
 * V2 layer 7 (consolidation and self): the think worker
 * owns the self module - the self-profile facts, the
 * character traits under their three-days evidence rule,
 * and the two-volume self-narrative - and runs the
 * nightly consolidation in the droom: the ended day's
 * experiences are distilled into facts, the person
 * models and their circle standings are settled by the
 * rules of section 4.8, importance is re-ranked, and the
 * day gains its line in the life he is living. This
 * thread only ferries the rendered self block into the
 * prompt, beside the goal slot; everything else happens
 * on the worker, in the clone's own encrypted store.
 *
 * Step 5 (resident life): the schedule module runs the
 * resident day for a clone whose record says resident
 * (design v1 section 9.1, extended by design v2 section
 * 12 item 9): the tiers (awake, dozing, winding down,
 * sleeping), the drives of section 2.4 as wish
 * candidates for the think loop, a day plan kept in the
 * encrypted store, placement (his rest place is his
 * spawn; the wind-down walks him home, and a morning
 * drift to the living room passes the decide step like
 * every outward act), and the night's recovery - the
 * body's sleep tick, and consolidation's step 6 (the
 * mood and drive resets) at the wake. While he sleeps
 * he stays present in the design's shown-resting form:
 * connected, seated at his rest place, silent, taking
 * nothing up; the disconnected form of the tier table
 * waits for a reconnect no step has built. A visitor
 * entering the world wakes him; nothing else does.
 *
 * How a "final" text is recognised on the built Axon's wire:
 * partial transcripts and the final transcript all arrive as
 * type 1 chat packages with a speaker header - the wire has
 * no final flag. The brain therefore keeps the newest text
 * per speaker and treats it as final when the speaker's
 * endstream has been seen (a chat arriving after that
 * endstream is the Axon STT final and is answered at once;
 * otherwise a short grace period lets that final land first),
 * or when the text has settled with no endstream at all
 * (typed chat from a client that sends none).
 */

#define BRAIN_MAXSPEAKERS 16
#define BRAIN_MAXPEERS 64
#define BRAIN_TEXTCAP 1024
#define BRAIN_HISTORYTURNS 10
#define BRAIN_MAXQUEUESENTENCES 32
#define BRAIN_SENTENCECAP 1024
#define BRAIN_REPLYCAP 8192
#define BRAIN_VISITCAP 4096   /* one visit's accumulated turns, as text */
#define BRAIN_RECALLCAP 1792  /* the rendered recall block in the system message */
#define BRAIN_GOALCAP 1024    /* the rendered goal slot in the system message */
#define BRAIN_SELFCAP 2048    /* the rendered self block in the system message */
#define BRAIN_WORLDCAP 640    /* the rendered world block in the system message */

typedef struct {
    AXONCLIENT *client;
    char apikey[512];
    char userid[512];
    char replytext[512];
    /* step 2: the LLM route (copied from the config) */
    char cortexbaseurl[512];
    char cortexapikey[512];
    char llmmodel[128];
    char persona[1024];
    char cardfacts[1024]; /* section 5A: the identity card's
                             anchor facts (config cardfacts),
                             served in the system message
                             directly under the persona, under
                             the heading "What I know about
                             myself: "; empty = no facts line */
    BOOL cardfactswarned; /* the cardfacts-too-long warning
                             was logged (once, not per turn) */
    char fallbacktext[512];
    char llmroute[64];
    char biographypath[512]; /* v2 layer 8: where a biography
                                export is also written as a
                                file ("" = the sources store
                                only); passed to the think
                                loop's biography module */
    CORTEX *cortex;      /* the live LLM client; NULL = LLM path off */
    BOOL usefallback;    /* a route was configured that step 2 does not build: answer fallbacktext */
    uint32_t serial;
    BOOL welcomed;
    BOOL failed;      /* fatal: refused hello or lost connection; main stops */
    BOOL stopped;     /* BRAIN_STOP ran: the bye is on its way out */
    uint32_t participant;
    long long dbid;
    char name[128];
    char type[32];
    long long worldid;
    BOOL canspeak;
    BOOL canmove;
    float spawnx;
    float spawny;
    float spawnz;
    float spawnheading;
    float ownx;
    float owny;
    float ownz;
    int nearbycount;
    int pcmignored;
    /* peers, learned from presence and nearby updates */
    uint32_t peerid[BRAIN_MAXPEERS];
    char peertype[BRAIN_MAXPEERS][16];
    char peername[BRAIN_MAXPEERS][128];
    float peerx[BRAIN_MAXPEERS];
    float peerz[BRAIN_MAXPEERS];
    BOOL peerhasposition[BRAIN_MAXPEERS];
    int peercount;
    /* newest text per speaker, awaiting its final */
    uint32_t speaker[BRAIN_MAXSPEAKERS];
    char text[BRAIN_MAXSPEAKERS][BRAIN_TEXTCAP];
    BOOL hastext[BRAIN_MAXSPEAKERS];
    BOOL endstreamseen[BRAIN_MAXSPEAKERS];
    double endstreamat[BRAIN_MAXSPEAKERS];
    double lasttextat[BRAIN_MAXSPEAKERS];
    BOOL replied[BRAIN_MAXSPEAKERS];
    /* step 4: the floor-wait of the decide gate was
       logged for this slot's current turn (the tick
       retries a waiting turn every pass; the log line
       belongs to the turn, not to the retry) */
    BOOL waitlogged[BRAIN_MAXSPEAKERS];
    /* step 2: one generation at a time. The worker thread
       runs CORTEX_CHAT and only touches the sentence queue
       and the done fields, always under genlock; the main
       loop drains the queue to Axon and closes the turn. */
    pthread_t genthread;
    BOOL generating;
    BOOL gendone;
    int genstatus;       /* CORTEX_OK / CORTEX_ABORTED / CORTEX_FAILED */
    uint32_t genspeaker;
    double genfinalat;   /* when the final text was taken as the turn */
    double genfirstat;   /* when the first sentence went out, 0 while none */
    int gensentences;    /* sentences actually sent for this turn */
    int gendropped;      /* sentences the reply guard dropped this turn (stage directions) */
    /* section 5A: the speech gate's state for this turn -
       genattempt counts the gate's one regeneration,
       genheld says the gate is holding this reply's
       sentences unsent until the generation is complete
       (its first sentence already stood in a recent reply),
       genholddecided says that judgement has been made. */
    int genattempt;
    BOOL genheld;
    BOOL genholddecided;
    pthread_mutex_t genlock;
    char genqueue[BRAIN_MAXQUEUESENTENCES][BRAIN_SENTENCECAP];
    int genqueuehead;
    int genqueuecount;
    char genreply[BRAIN_REPLYCAP]; /* the full reply text, for the history */
    CORTEXMESSAGE genmessages[CORTEX_MAXMESSAGES]; /* the prompt snapshot */
    int genmessagecount;
    long long genprompttokens; /* step 3: Ollama counts of the running/last chat */
    long long genevaltokens;
    /* step 3: clone data, local memory, metering (copied
       from the config). All of it is live only when
       memoryenabled (memorykey set); without a key the
       brain runs exactly as step 2. */
    char apibaseurl[512];
    char graceline[512];
    char memoryhost[256];
    int memoryport;
    char memoryuser[128];
    char memorypassword[256];
    char memorykey[128];
    BOOL memoryenabled;
    YVONTAAPI *api;        /* the API client, created at setup */
    MEMORY *memory;        /* the main loop's own memory handle */
    MEMORY *sendermemory;  /* the metering thread's own memory handle */
    METERING *metering;
    BOOL clonefetched;     /* the clone record was fetched and logged */
    BOOL memoryready;      /* memory up, canary ok, history loaded */
    double memoryretryat;  /* next setup attempt (monotonic seconds) */
    long long balance;     /* last known balance, valid when balanceknown */
    BOOL balanceknown;
    BOOL gracesent;        /* the graceful line was delivered (wind-down) */
    BOOL quietlogged;      /* the "not replying, balance zero" line was logged */
    /* v2 layer 2: the inner state. Always on, whatever the
       step-3 memory does; appraised and ticked on the main
       loop only (the generation worker never touches it -
       the invars lines are rendered into the prompt
       snapshot in BRAIN_BUILDREQUEST). */
    EMOTION *emotion;
    BODY *body;
    double innerlastat;  /* last inner-state tick (monotonic seconds) */
    double innersaveat;  /* last state save (monotonic seconds) */
    BOOL innerdirty;     /* the inner state changed since the last save */
    /* per-peer session facts the appraisal reads, by peer
       slot: who is here now, and who actually conversed
       (a visit that mattered, for the leaving appraisal) */
    BOOL peerpresent[BRAIN_MAXPEERS];
    BOOL peerconversed[BRAIN_MAXPEERS];
    /* v2 layer 3: hybrid retrieval (copied from the
       config). The weights are the section 5.3 proportions,
       normalised to sum 1 at create. */
    char embedmodel[128];
    int recallcandidates;
    int recalltop;
    /* section 5A: the stage's bounds (copied from the
       config) - how many of the last history turns the
       conversation prompt may hold, and how many lines
       of the self block may stand beside the persona. */
    int stagemaxturns;
    int stagemaxlines;
    double recallweights[5];
    float embedvector[CORTEX_EMBEDCAP]; /* embedding scratch, main thread only */
    char recallblock[BRAIN_RECALLCAP];  /* this turn's rendered recalls */
    /* v2 layer 3: the open visit per peer slot - the turns
       of one human's visit, accumulated as "Name: text"
       lines; at the departure (or at shutdown) the buffer
       becomes one experience and is cleared. */
    char visittext[BRAIN_MAXPEERS][BRAIN_VISITCAP];
    BOOL visitopen[BRAIN_MAXPEERS];
    /* v2 layer 4: the think loop. Its configuration is
       copied from the config like the other layers'; the
       loop itself is created in BRAIN_MEMORYCONNECT (it
       needs the metering and its own memory handle) and
       runs on its own thread - the main loop only hands it
       weather, completed turns and aborts, and drains its
       appraisal outcomes in BRAIN_THINKSTEP. */
    char thinkmodel[128];
    int thinktickseconds;
    int thinkidleseconds;
    int thinkbudgetperhour;
    int thinkmaxperconversation;
    int thinkmaxtokens;
    int consolidationbudgetpernight;
    int thinkdroomstart;
    int thinkdroomminutes;
    THINK *think;
    MEMORY *thinkmemory;  /* the think thread's own memory handle */
    double thinkstepat;   /* last think step (monotonic seconds) */
    /* v2 layer 5: the prompt's goal slot (design v2
       section 4.4, third block), ferried from the think
       worker once a second in BRAIN_THINKSTEP and
       rendered into the system message in
       BRAIN_BUILDREQUEST. Empty while no goal is active. */
    char goalblock[BRAIN_GOALCAP];
    /* v2 layer 7: the prompt's self block (design v2
       section 8, in section 4.4's persona place), ferried
       from the think worker in BRAIN_THINKSTEP beside the
       goal slot and rendered into the system message in
       BRAIN_BUILDREQUEST. Empty while the self has
       nothing to say. */
    char selfblock[BRAIN_SELFCAP];
    /* the exchange of the turn currently generating,
       stashed at BRAIN_REPLY time for the think loop: the
       speaker slot's text can be overwritten by the next
       turn while this one generates */
    char genusertext[BRAIN_TEXTCAP];
    char genusername[128];
    /* v2 layer 6: the world model. Main thread only, like
       the inner state: the packages feed it, the tick
       cools it, the prompt rendering reads it. The map
       fetch rides the step-3 setup (the API client lives
       there); maphash is the loaded geometry's hash. */
    WORLDMODEL *world;
    char maphash[80];
    BOOL mapfetched;      /* the map fetch was attempted in the setup */
    /* step 4: arbitration and autonomy - the floor
       module (floor state, addressing, the decide gate,
       the chatter budget and exchange). Main thread only,
       like the world model; created at BRAIN_CREATE with
       the rules snapshot from the config, named at the
       welcome. */
    FLOOR *floor;
    /* step 5: resident life - the day rhythm (the
       schedule module), its config, and the day plan.
       The rhythm runs only for a clone whose record says
       resident (design v1 section 9.1 scopes the
       lifecycle to resident clones); the brain learns
       that from the step-3 clone fetch, and until then -
       and forever for a non-resident clone - the tier
       stands awake and nothing here moves. */
    SCHEDULE *schedule;
    int sleepstart;
    int sleepminutes;
    int winddownminutes;
    int dozeafterseconds;
    int drivewishlevel;
    BOOL resident;
    BOOL residentknown;
    char cloneautonomy[32]; /* the configured autonomy word, copied at
                               create: the wind-down borrows the floor's
                               level, and the wake gives this word back */
    int resumedtier;        /* the tier the store remembered at load */
    BOOL resumedsleep;      /* the remembered tier was sleeping */
    double lastpeerat;      /* when a peer was last present (the doze clock) */
    double lastroommateat;  /* when a peer last shared his room (ditto) */
    double lastactivityat;  /* when a text last reached him (the idle clock) */
    double residentlast;    /* the resident step's own one-second clock */
    BOOL sleeplines[BRAIN_MAXSPEAKERS]; /* per-sleep "not taken up" log marks */
    char drivewishpending[16]; /* a crossed drive, posted once to the think weather */
    int drivewishlevelnow;
    char plantext[1024];    /* the day plan's rendered text (empty until one stands) */
    char plangoal[512];     /* the goal text the standing plan was composed with */
    char plandate[16];      /* the date the standing plan was composed for */
    /* in-RAM conversation history of this session: the last
       turns, oldest first. Step 3 replaces this with the
       clone's local memory; nothing persists yet. */
    char historyrole[BRAIN_HISTORYTURNS][16];
    char historyname[BRAIN_HISTORYTURNS][128];
    char historytext[BRAIN_HISTORYTURNS][BRAIN_TEXTCAP];
    int historycount;
} BRAIN;

BRAIN *BRAIN_CREATE(CONFIG *config);
void BRAIN_DESTROY(BRAIN *v);

/* Per main-loop iteration: generation pump (queued sentences
   out, finished turns closed), then the final/grace timers,
   which may start a reply. (The Axon connection itself is
   serviced by AXONCLIENT_TICK on v->client.) */
void BRAIN_TICK(BRAIN *v);

/* Clean shutdown: send the bye package (empty payload) while
   the connection is live. Main pumps AXONCLIENT_TICK until the
   queue is flushed, then destroys. */
void BRAIN_STOP(BRAIN *v);

BOOL BRAIN_FAILED(BRAIN *v);
