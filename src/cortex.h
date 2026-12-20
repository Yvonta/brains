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

/*
 * cortex - Brains' LLM client: Ollama, reached through Cortex.
 *
 * One chat call: POST {cortexbaseurl}/api/chat with the
 * API-Key header, a JSON body (model, messages, stream=true),
 * and an NDJSON token stream back. Tokens are accumulated
 * into sentences; every complete sentence is handed to the
 * caller's callback the moment it is complete, so the brain
 * can stream it to Axon (and Axon can start TTS on it) while
 * the model is still generating - design section 8: never
 * buffer a whole turn.
 *
 * CORTEX_CHAT blocks until the stream ends. The brain runs
 * it on a worker thread; CORTEX_ABORT (from any thread) makes
 * it stop reading and close the connection promptly - that
 * is the barge-in path. One chat at a time per CORTEX: the
 * brain owns exactly one clone and one conversation floor.
 *
 * Logs carry status codes and counts only, never message or
 * reply text (design section 13.3), and never the API key.
 */

#define CORTEX_MAXMESSAGES 40
#define CORTEX_MESSAGECAP 4096
#define CORTEX_SENTENCECAP 1024

#define CORTEX_OK 0
#define CORTEX_ABORTED 1
#define CORTEX_FAILED 2

typedef struct {
    char role[16];    /* "system", "user" or "assistant" */
    char content[CORTEX_MESSAGECAP];
} CORTEXMESSAGE;

/* Called once per complete sentence, on the thread that runs
 * CORTEX_CHAT, in generation order. */
typedef void (*CORTEXONSENTENCE)(void *owner, const char *sentence);

typedef struct {
    char baseurl[512];
    char apikey[512];
    char model[128];
    long long maxtokens; /* > 0: the chat body asks Ollama to
                            stop after this many generated
                            tokens (options.num_predict);
                            0 = no cap. The reply path leaves
                            it 0; the think loop (v2 layer 4)
                            sets its per-thought cap here, on
                            its own CORTEX. */
    BOOL abort;       /* set with CORTEX_ABORT, read by the transfer */
    /* per-call stream state, reset at the top of CORTEX_CHAT */
    char line[8192];  /* one NDJSON line, assembled byte by byte */
    int linelen;
    char sentence[CORTEX_SENTENCECAP]; /* the sentence being built */
    int sentencelen;
    CORTEXONSENTENCE onsentence;
    void *sentenceowner;
    int sentences;    /* sentences emitted by the current call */
    long httpstatus;  /* response code of the current call, 0 while unknown */
    BOOL streamfailed;/* an "error" object or an unparsable line was seen */
    BOOL done;        /* Ollama sent its done object */
    /* step 3: Ollama's own token counts, carried on the
       final (done) object of the stream - the units the
       metering of design section 11.3 reports. Both stay 0
       when the stream ends without that object (an aborted
       or failed call), which the caller reads as "no counts,
       nothing to meter". */
    long long prompttokens; /* prompt_eval_count of the last call */
    long long evaltokens;   /* eval_count of the last call */
} CORTEX;

CORTEX *CORTEX_CREATE(const char *baseurl, const char *apikey, const char *model);
void CORTEX_DESTROY(CORTEX *v);

/* Ask for (TRUE) or clear (FALSE) an abort. Clearing is the
 * brain's job, once, just before a new chat starts; the chat
 * itself never clears it, so an abort requested before the
 * transfer begins is not lost. */
void CORTEX_ABORT(CORTEX *v, BOOL abort);

/* Run one chat completion over the given messages (the first
 * is normally the system message). Blocking; returns
 * CORTEX_OK, CORTEX_ABORTED or CORTEX_FAILED. On failure the
 * sentences emitted so far stay emitted - the caller decides
 * how to close the turn. */
int CORTEX_CHAT(CORTEX *v, CORTEXMESSAGE *messages, int messagecount,
                CORTEXONSENTENCE onsentence, void *owner);

/* The largest embedding CORTEX_EMBED hands back, in floats.
 * The model class of design v2 section 5.2 is 768; the cap
 * leaves room for a bigger model as a config change. */
#define CORTEX_EMBEDCAP 4096

/* Embed one text (v2 layer 3, design v2 section 5.2):
 * POST {cortexbaseurl}/api/embed with the API-Key header
 * and Ollama's own body shape {model, input} - one input,
 * one vector back, plus Ollama's prompt_eval_count, which
 * is the token count the embedding metering reports (the
 * API's stage "embedding"). The model is the caller's
 * embedmodel config value, not the chat model.
 *
 * On CORTEX_OK, vector holds *dimension floats (the
 * caller's buffer, CORTEX_EMBEDCAP at most) and *tokens
 * the reported count (0 when Ollama sent none). Any other
 * outcome - unreachable, a non-200 (an unknown model is a
 * 404 through Cortex, exactly as Ollama answers it), an
 * error object, an unparsable answer - is CORTEX_FAILED,
 * and an abort lands as CORTEX_ABORTED.
 *
 * The call keeps all of its state in locals - it never
 * touches the chat stream state above - so it may run on
 * the brain's main thread while a chat runs on the worker
 * thread against the same CORTEX. */
int CORTEX_EMBED(CORTEX *v, const char *model, const char *text,
                 float *vector, int vectorcap, int *dimension, long long *tokens);
