#pragma once

#include <stdlib.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdint.h>
#include <string.h>
#include <signal.h>
#include <time.h>
#include <libwebsockets.h>
#include <mysql.h>

#include "config.h"
#include "commons.h"
#include "linkedlist.h"
#include "log.h"

/*
 * memory - the clone's own local memory (step 3): a
 * standalone MariaDB, one database per clone, with all
 * personal content encrypted in Brains (design v2 section
 * 9.3 and the Brains datamodel).
 *
 * The database is named clone<cloneid> and is created when
 * missing, with all twelve tables of the datamodel (its
 * Appendix A, MariaDB 10.11). Step 3 actively uses four of
 * them - history, persons, state (the key canary) and
 * outbox; the other eight are created empty for the v2
 * steps that will use them.
 *
 * Every content payload is one binary value: format
 * version (1 byte), nonce (12 bytes, fresh random per
 * write), AES-256-GCM ciphertext, GCM tag (16 bytes). The
 * table name, the record id and the record's kind (where
 * the table has one; the statekey for state) are bound into
 * the GCM authenticated data, so a ciphertext cannot be
 * transplanted to another record or table unnoticed. The
 * 256-bit key comes from the memorykey config value (64 hex
 * characters); it lives only in this struct's memory -
 * never in any database, never sent to the API, never
 * logged. A blind-index key for the memorytokens HMACs is
 * derived from it at create and likewise never stored.
 *
 * The outbox table is the one unencrypted table: pending
 * LLM usage reports (request ids, stage, units, timestamps
 * - no content), exactly as the datamodel prescribes.
 *
 * One MEMORY handle is used by one thread: the brain's main
 * loop owns one (history, persons), the metering sender
 * owns another (outbox). Handles to the same database are
 * independent connections.
 *
 * Logs carry ids and counts only - never payload text,
 * never the key, never the database password.
 */

#define MEMORY_TURN_TEXT 1024
#define MEMORY_TURN_NAME 128

/* One history turn as HISTORYLOAD returns it, oldest first:
   role is "user" for a human's turn and "assistant" for the
   clone's own, name is the speaker's name as known then. */
typedef struct {
    char role[16];
    char name[MEMORY_TURN_NAME];
    char text[MEMORY_TURN_TEXT];
} MEMORYTURN;

/* One pending outbox row, as OUTBOXNEXT returns it. */
typedef struct {
    long long id;
    char requestid[65];
    char route[16];
    long long units;
} MEMORYOUTBOX;

typedef struct {
    MYSQL *conn;
    long long cloneid;
    char dbname[80];          /* clone<cloneid> */
    unsigned char key[32];    /* the memorykey; never logged */
    unsigned char blindkey[32]; /* derived token HMAC key; never stored */
} MEMORY;

/* Connect to the memory MariaDB, create this clone's
 * database and the twelve tables when missing. The key is
 * NOT proven here - call MEMORY_CANARY for that. Returns
 * NULL (with the reason logged) when the key is malformed
 * or the database cannot be reached. */
MEMORY *MEMORY_CREATE(const char *host, int port, const char *user,
                      const char *password, const char *keyhex, long long cloneid);
void MEMORY_DESTROY(MEMORY *v);

/* The key canary: the state row "schemaversion". A fresh
 * database gets the row written (the first proof the key
 * works); an existing row is decrypted - a GCM failure
 * means the memorykey does not belong to this memory and
 * is fatal, never "empty memory" (design v2 section 9.4).
 * TRUE = the key checks out. */
BOOL MEMORY_CANARY(MEMORY *v);

/* Append one delivered turn to history, encrypted. The
 * requestid is the crash/restart duplicate protection of
 * the datamodel: an already-recorded requestid is not an
 * error. speakeruserid is the speaker's API users id, or 0
 * when unknown - and for the clone's own turns, whose
 * payload carries speakerkind "clone" and no speakeruserid,
 * exactly as the datamodel prescribes. */
BOOL MEMORY_HISTORYADD(MEMORY *v, const char *requestid, const char *text,
                       long long speakeruserid, const char *speakerkind,
                       const char *speakername, long long worldid);

/* Load the newest turns (at most cap), oldest first, into
 * turns. Returns the count, or -1 when a payload fails its
 * tag check - fatal, never silently empty. */
int MEMORY_HISTORYLOAD(MEMORY *v, MEMORYTURN *turns, int cap);

/* Upsert the person model for one speaker: found through
 * the person's memorytokens lookup row (the HMAC of the
 * normalised name - the built Axon's presence carries no
 * API user id, see the build log), created at the metonce
 * tier of the clone's own circle when new (design v2
 * section 4.8: entry is always at metonce). firstseen is
 * kept, lastseen and the name are refreshed. */
BOOL MEMORY_PERSONTOUCH(MEMORY *v, const char *name);

/* The outbox: persist one pending usage report, read the
 * oldest pending one, delete one the API has acknowledged,
 * count the pending ones. */
BOOL MEMORY_OUTBOXADD(MEMORY *v, const char *requestid, const char *route,
                      long long units, const char *reportedat);
BOOL MEMORY_OUTBOXNEXT(MEMORY *v, MEMORYOUTBOX *out);
BOOL MEMORY_OUTBOXDELETE(MEMORY *v, long long id);
long long MEMORY_OUTBOXCOUNT(MEMORY *v);
