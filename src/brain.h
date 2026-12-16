#pragma once

#include <stdlib.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdint.h>
#include <string.h>
#include <signal.h>
#include <time.h>
#include <libwebsockets.h>

#include "config.h"
#include "commons.h"
#include "linkedlist.h"
#include "log.h"
#include "buspackage.h"
#include "axonclient.h"

/*
 * brain - the one clone runtime of this Brains process.
 *
 * Step 1 (skeleton, no AI): the clone joins Axon as a normal
 * participant (hello/bye), receives text, and answers a final
 * text from a human with one canned sentence (config key
 * replytext) followed by endstream. It sends movement intent
 * (stationary at spawn; it turns to face a speaker when it
 * replies) and tracks presence, speaking and nearby state.
 * No LLM, no memory, no thinking - those are later steps.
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

typedef struct {
    AXONCLIENT *client;
    char apikey[512];
    char userid[512];
    char replytext[512];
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
} BRAIN;

BRAIN *BRAIN_CREATE(CONFIG *config);
void BRAIN_DESTROY(BRAIN *v);

/* Per main-loop iteration: final/grace timers, may send the
   canned reply. (The Axon connection itself is serviced by
   AXONCLIENT_TICK on v->client.) */
void BRAIN_TICK(BRAIN *v);

/* Clean shutdown: send the bye package (empty payload) while
   the connection is live. Main pumps AXONCLIENT_TICK until the
   queue is flushed, then destroys. */
void BRAIN_STOP(BRAIN *v);

BOOL BRAIN_FAILED(BRAIN *v);
