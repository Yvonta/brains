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
 * yvontaapi - Brains' client for the Yvonta API (step 3).
 *
 * The API is the system of record for accounts and credits;
 * Brains holds no memories there and sends none. Three calls,
 * all on the JSON-RPC endpoint POST {apibaseurl}/appapi/v2
 * with the maintainer Api-Token in the Api-Token header -
 * the exact mechanism Axon's own yvontaapi module uses
 * (copied from the API source and Axon's client, not from
 * documentation):
 *
 *   cloneget    params {userid} - Brains' path: the clone's
 *               own userid login token resolves its record
 *               under the presented Api-Token. The voice
 *               fields come back as metadata only: Brains
 *               never resolves or synthesises a voice.
 *   balance     no params - the balance of the maintainer
 *               behind the Api-Token.
 *   usagereport params {userid, requestid, stage, route,
 *               units, cloneid, reportedat} - one usage
 *               report, stage "llm" for the chat pipeline or
 *               stage "embedding" for the embedding calls of
 *               v2 layer 3 (Dirk's decision 5: embeddings get
 *               their own stage and price, never folded into
 *               the llm stage). The API deduplicates on
 *               requestid: a retry of an already-recorded
 *               report answers success with duplicate set,
 *               and debits nothing again.
 *
 * One call is not JSON-RPC: the map geometry of v2 layer 6
 * is the API's REST surface, GET {apibaseurl}/v1/worlds/
 * {id}/map/geometry with the same Api-Token header - the
 * exact call Axon's own client makes (YVONTAAPI_MAPGEOMETRY
 * below), ETag/If-None-Match included. The answer body is
 * the geometry JSON itself, not an envelope.
 *
 * The API's double convention applies: a JSON-RPC error
 * object and a result code other than 0 both mean failure.
 * Calls are synchronous (one libcurl handle per call, so the
 * module is safe to use from the brain's main loop and from
 * the metering thread alike); they run off the conversation
 * latency path - at setup, and from the metering thread.
 * Logs carry codes and counts only, never credentials,
 * never content.
 */

typedef struct {
    char baseurl[512];  /* API base URL, trailing slash stripped */
    char apikey[512];   /* maintainer Api-Token; never logged */
    char userid[512];   /* this clone's userid login token; never logged */
} YVONTAAPI;

/* The clone-record fields Brains consumes in step 3. */
typedef struct {
    long long id;
    long long ownerid;
    char name[128];
    char roletext[1024];
    char voiceid[128];        /* metadata only */
    char voicesampleref[512]; /* metadata only */
    char consentcloud[32];
    long long worldid;
    char status[32];
    /* Step 5: the resident flag of design v1 section
       9.1 - a resident clone stays, and the day rhythm
       (the schedule module) runs only for him. The row's
       schedule JSON travels beside it in the API; its
       keys are not shaped by any decision yet, so this
       client does not read it - the rhythm's numbers are
       the clone's config in this build, as the build log
       states. */
    BOOL resident;
} YVONTAAPICLONE;

YVONTAAPI *YVONTAAPI_CREATE(const char *baseurl, const char *apikey, const char *userid);
void YVONTAAPI_DESTROY(YVONTAAPI *v);

/* Fetch this clone's own record (cloneget with the clone's
 * userid token). On success returns TRUE and fills out; on
 * failure returns FALSE and a short reason in message. */
BOOL YVONTAAPI_CLONEGET(YVONTAAPI *v, YVONTAAPICLONE *out, char *message, int messagesize);

/* The maintainer's current balance in credits. */
BOOL YVONTAAPI_BALANCE(YVONTAAPI *v, long long *balance, char *message, int messagesize);

/* Send one usage report under the given stage. TRUE means
 * the API recorded it (or had already recorded it:
 * *duplicate is then TRUE) - the caller may drop its outbox
 * row. FALSE means retry later; the API's requestid gate
 * makes the retry safe. */
BOOL YVONTAAPI_USAGEREPORT(YVONTAAPI *v, const char *requestid, const char *stage,
                           const char *route, long long units, long long cloneid,
                           BOOL *duplicate, char *message, int messagesize);

/* Fetch one world's published map geometry. knownhash is
 * sent as If-None-Match when non-empty. Returns 1 with a
 * malloc'd geometry in *geometry (the caller frees it)
 * and the geometry's hash (its ETag) copied to hash;
 * 0 when the API answers 304 - the known hash is current
 * and *geometry is untouched; -1 on failure, with a short
 * reason in message. A world without a published map
 * answers 404: that is a fact about the world, and the
 * caller degrades to a mapless model, not a failure of
 * the clone. */
int YVONTAAPI_MAPGEOMETRY(YVONTAAPI *v, long long worldid, const char *knownhash,
                          char **geometry, char *hash, int hashsize,
                          char *message, int messagesize);
