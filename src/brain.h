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
    char fallbacktext[512];
    char llmroute[64];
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
