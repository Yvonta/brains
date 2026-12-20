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
#include "memory.h"
#include "yvontaapi.h"

/*
 * metering - LLM usage metering (step 3, design section
 * 11.3): units, request ids, and the local outbox.
 *
 * Brains reports two stages of its own usage, both with
 * route = cortex: stage llm (one report per delivered
 * reply, units = Ollama's prompt + eval token counts) and,
 * since v2 layer 3, stage embedding (one report per
 * embedding call, units = Ollama's embed prompt_eval_count;
 * Dirk's decision 5 gives embeddings their own stage and
 * price). No prompt, transcript or any other content ever
 * travels in a report. A report is persisted in the memory
 * database's outbox table BEFORE it is sent; the sender
 * thread below retries with backoff until the API
 * acknowledges it, then deletes the row. An API outage
 * therefore never blocks conversation and never
 * double-reports - the API deduplicates on the requestid,
 * and a retry of a recorded report answers as a duplicate
 * success. Failed LLM requests are never enqueued by the
 * caller, so they are never reported.
 *
 * The same thread re-checks the maintainer's balance every
 * minute (the check is never on the conversation latency
 * path) and caches it for the brain's insufficient-credits
 * wind-down (design section 11.4).
 *
 * The MEMORY and YVONTAAPI handles handed in stay owned by
 * the caller: create them before, destroy them after
 * METERING_DESTROY. The memory handle must be the sender's
 * own connection (one handle, one thread).
 */

typedef struct {
    MEMORY *memory;      /* the sender's own handle (not owned) */
    YVONTAAPI *api;      /* shared API client (not owned) */
    long long cloneid;
    pthread_t thread;
    BOOL threadrunning;
    BOOL stop;
    pthread_mutex_t lock;
    pthread_cond_t cond;
    long long balance;       /* cached balance, valid when balanceknown */
    BOOL balanceknown;
    double lastbalancecheck; /* monotonic seconds */
    double nextattempt;      /* monotonic seconds: next outbox attempt */
    double backoff;          /* current retry backoff, seconds */
} METERING;

METERING *METERING_CREATE(MEMORY *memory, YVONTAAPI *api, long long cloneid,
                          long long initialbalance, BOOL initialknown);
void METERING_DESTROY(METERING *v);

/* Build one stable request id: <prefix>-<cloneid>-<time>-
 * <sequence>-<random>, at most 64 characters - the shape
 * both the outbox rows and the history rows use for their
 * crash/restart duplicate protection. */
void METERING_NEWREQUESTID(const char *prefix, long long cloneid,
                           char *out, int outsize);

/* Enqueue one usage report under the given stage (persisted
 * in the outbox before any send attempt) and wake the
 * sender. The write goes through the caller's own MEMORY
 * handle - one handle, one thread; the sender thread only
 * reads and deletes through its handle. The requestid is
 * built from the given prefix (the stage's short form:
 * "llm" for a reply, "emb" for an embedding) and returned
 * in requestidout so the caller can log it. */
BOOL METERING_REPORT(METERING *v, MEMORY *memory, const char *stage, const char *prefix,
                     const char *route, long long units,
                     char *requestidout, int requestidoutsize);

/* The cached balance: TRUE and the value when a check has
 * landed, FALSE while the balance is still unknown. */
BOOL METERING_BALANCE(METERING *v, long long *balance);
