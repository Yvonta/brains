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
 *               units, cloneid, reportedat} - one LLM usage
 *               report. The API deduplicates on requestid:
 *               a retry of an already-recorded report answers
 *               success with duplicate set, and debits
 *               nothing again.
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
} YVONTAAPICLONE;

YVONTAAPI *YVONTAAPI_CREATE(const char *baseurl, const char *apikey, const char *userid);
void YVONTAAPI_DESTROY(YVONTAAPI *v);

/* Fetch this clone's own record (cloneget with the clone's
 * userid token). On success returns TRUE and fills out; on
 * failure returns FALSE and a short reason in message. */
BOOL YVONTAAPI_CLONEGET(YVONTAAPI *v, YVONTAAPICLONE *out, char *message, int messagesize);

/* The maintainer's current balance in credits. */
BOOL YVONTAAPI_BALANCE(YVONTAAPI *v, long long *balance, char *message, int messagesize);

/* Send one LLM usage report. TRUE means the API recorded it
 * (or had already recorded it: *duplicate is then TRUE) -
 * the caller may drop its outbox row. FALSE means retry
 * later; the API's requestid gate makes the retry safe. */
BOOL YVONTAAPI_USAGEREPORT(YVONTAAPI *v, const char *requestid, const char *route,
                           long long units, long long cloneid,
                           BOOL *duplicate, char *message, int messagesize);
