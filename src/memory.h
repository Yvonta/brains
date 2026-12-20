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
 * outbox. V2 layer 3 adds three more in active use:
 * experiences (one record per completed visit, with the
 * emotion+body snapshot at encoding time inside the
 * encrypted payload - design v2 sections 4.2 and 4.3),
 * embeddings (the experience's vector, computed at write
 * time through Cortex; an index, not the memory - a
 * missing vector never loses the text, section 5.2) and
 * memorytokens (blind-index keyword tokens over the
 * experience text, written with the record itself). V2
 * layer 5 adds the goals table in active use: the goal
 * store of design section 6.1, whose text, why and status
 * live in the encrypted payload while lifeowner,
 * importance and horizon stay plaintext filing labels
 * (datamodel section 4.5). V2 layer 7 adds facts in
 * active use (the semantic layer and the self-profile,
 * design v2 sections 4.1 and 8) and the persons table
 * read and written as whole models with their social
 * circle (section 4.8). The remaining tables are
 * created empty for the later v2 layers that will use
 * them.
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

/* One pending outbox row, as OUTBOXNEXT returns it. The
 * stage is the API's stage: "llm" since step 3, and
 * "embedding" for the embedding reports of v2 layer 3
 * (Dirk's decision 5). */
typedef struct {
    long long id;
    char requestid[65];
    char stage[16];
    char route[16];
    long long units;
} MEMORYOUTBOX;

/* The emotion+body snapshot an experience is encoded with
 * (design v2 section 4.2): the strongest feeling's three
 * tiers and intensity, the moment's valence, and the body's
 * seven values, all as whole numbers. The snapshot lives
 * inside the experience's encrypted payload; this struct is
 * only its transport into MEMORY_EXPERIENCEADD. */
typedef struct {
    char emotionmain[64];
    char emotionsub[64];
    char emotionnuance[64];
    int emotionintensity;
    int valence;
    int energy;
    int sleepneed;
    int warmth;
    int comfort;
    int pain;
    int tension;
    int socialsaturation;
} MEMORYSNAPSHOT;

/* The longest experience text a recall hands back; the
 * prompt renders an excerpt of it, and the full text stays
 * in the encrypted payload. */
#define MEMORY_RECALLTEXT 512

/* One scored recall: the design v2 section 5.3 score and
 * its five components, so the caller can log exactly why
 * this memory surfaced. */
typedef struct {
    long long id;
    double score;
    double vector;
    double emotion;
    double keyword;
    double importance;
    double recency;
    char origin[16];
    char createdat[32];
    /* V2 layer 8: the provenance of the memory - which
       life it belongs to, how the clone came by it and
       how certain it is, and when it happened in its
       life. The prompt renders the two lives distinctly
       (design v2 sections 4.6 and 4.7): a memory of the
       given life is never rendered as the clone's own. */
    char lifeowner[16];       /* original / clone */
    char source[16];          /* direct / biography / told */
    char certainty[16];       /* stated / inferred / uncertain */
    char eventtime[32];       /* when it happened in its life */
    char text[MEMORY_RECALLTEXT];
} MEMORYRECALL;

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

/* Whether a person model exists for this name (the same
 * blind-index lookup as PERSONTOUCH, read-only): the
 * appraisal's "someone he knows" test. */
BOOL MEMORY_PERSONKNOWN(MEMORY *v, const char *name);

/* Read and write one state row (datamodel section 4.7):
 * the runtime state that is one-per-clone - the schema
 * canary, and from v2 layer 2 on the emotionstate, mood
 * and bodystate rows. The statekey is bound into the
 * payload's authenticated data, like every record kind.
 *
 * STATEGET returns 1 with a malloc'd plaintext in *out
 * when the row exists and decrypts, 0 when the key has no
 * row yet, and -1 when the row exists but does not
 * decrypt: the caller resets that one state to baseline
 * and logs it - a lost mood, never a lost memory, and
 * never fatal the way the canary is (datamodel 4.7). */
int MEMORY_STATEGET(MEMORY *v, const char *statekey, char **out);
BOOL MEMORY_STATESET(MEMORY *v, const char *statekey, const char *plaintext);

/* The outbox: persist one pending usage report, read the
 * oldest pending one, delete one the API has acknowledged,
 * count the pending ones. The stage travels with the row:
 * "llm" for the chat reports, "embedding" for the reports
 * of v2 layer 3. */
BOOL MEMORY_OUTBOXADD(MEMORY *v, const char *requestid, const char *stage,
                      const char *route, long long units, const char *reportedat);
BOOL MEMORY_OUTBOXNEXT(MEMORY *v, MEMORYOUTBOX *out);
BOOL MEMORY_OUTBOXDELETE(MEMORY *v, long long id);
long long MEMORY_OUTBOXCOUNT(MEMORY *v);

/* Store one completed visit as an experience (v2 layer 3,
 * design v2 sections 4.2/4.3): lifeowner "clone", origin
 * "lived", kind "event", agency "mine" (the clone took
 * part), source "direct", certainty "stated". The payload
 * carries the visit's turns as text, the visitor's name,
 * the world id and the full emotion+body snapshot; only
 * the bookkeeping (lifeowner, origin, kind, agency,
 * importance, timestamps) is plaintext. The blind-index
 * keyword tokens over the text are written with the
 * record. Returns the new experience id, or 0 on failure;
 * an already-recorded requestid is not an error and
 * returns the existing id. */
long long MEMORY_EXPERIENCEADD(MEMORY *v, const char *requestid, const char *text,
                               const char *aboutname, int importance,
                               const MEMORYSNAPSHOT *snapshot, long long worldid);

/* Store (or replace) the embedding of one experience: the
 * vector serialised as dimension x float32 little-endian
 * and encrypted like every payload, AAD-bound to the
 * embeddings row and its recordtype. One row per
 * experience (the table's uqrecord), so a later re-embed
 * with a changed model replaces it. */
BOOL MEMORY_EMBEDDINGSET(MEMORY *v, long long experienceid, const char *model,
                         const float *vector, int dimension);

/* Hybrid retrieval (design v2 section 5.3). Hard filters
 * first: only experiences are candidates at all. Since
 * v2 layer 8 both lives are candidates - the clone's own
 * lived/thought experiences and the inherited life the
 * biography gave him (design v2 section 4.7: "I remember
 * the house in Zwolle" is a real remembering, with the
 * provenance under it - inherited, from the biography,
 * stated). Provenance is not merged by the wider gate:
 * every recall carries its lifeowner, source and
 * certainty, and the prompt renders the two lives as
 * the two different kinds of remembering they are. The candidate set
 * is the union of the blind-index keyword hits for the
 * query's content words and a bounded slice of the most
 * important and the most recent experiences, at most
 * candidates records. Each candidate is decrypted
 * in-process and scored:
 *
 *   score = wv*cosine + we*emotionmatch + wk*keywordmatch
 *         + wi*importance/100 + wr*recency
 *
 * with the caller's five weights (already normalised).
 * emotionmatch: same main emotion 1, same valence sign
 * 1/2, a neutral side 1/4, opposite valence 0. keywordmatch
 * is the share of the query's distinct content words found
 * in the record's tokens. recency halves every 30 days
 * for lived experiences and every 7 days for thoughts
 * (thoughts decay faster, section 5.3).
 *
 * One reading of the design, taken deliberately: a memory
 * surfaces only when it is textually linked to the query -
 * vector similarity above zero or at least one keyword hit.
 * Emotion, importance and recency rank the linked
 * memories; they do not surface an unrelated one into a
 * conversation. The unprompted surfacing of a feeling
 * (section 5.3's retrieval on a tick) belongs to the think
 * loop, not to this layer.
 *
 * The query vector may be NULL (the embedding service is
 * down): the vector component is then 0 for every
 * candidate and the other four carry the ranking, exactly
 * the degradation of design section 9.4. A stored vector
 * counts only when its model matches the caller's current
 * embedmodel.
 *
 * Fills out with at most top recalls, best first, and
 * returns their count (0 when nothing surfaces, -1 on a
 * database or decryption failure the caller must not read
 * as "no memories"). */
int MEMORY_RECALL(MEMORY *v, const char *querytext, const float *queryvector,
                  int querydimension, const char *model, const char *emotionmain,
                  int valence, int candidates, int top, const double weights[5],
                  MEMORYRECALL *out);

/* The longest text RECENTEXPERIENCES hands back: the think
   loop's candidate material is an excerpt, the full text
   stays in the encrypted payload. */
#define MEMORY_RECENTTEXT 2048

/* One recent experience, as RECENTEXPERIENCES returns it:
   the plaintext bookkeeping plus the start of the
   decrypted text - and, for thoughts, the proposal the
   thought ended with ("" for lived experiences and for
   thoughts that proposed nothing): the review step of
   v2 layer 5 reads a wish's goal proposal from here. */
typedef struct {
    long long id;
    char origin[16];
    char kind[32];
    char createdat[32];
    char text[MEMORY_RECENTTEXT];
    char proposal[1024];
} MEMORYRECENT;

/* Store one thought as an experience (v2 layer 4, design
 * v2 sections 2.2 and 4.3: there is no separate thought
 * store - a thought IS an experience whose origin is
 * "thought"). THOUGHTADD writes kind "reflection";
 * THOUGHTTYPEDADD (v2 layer 5) writes the thought kinds
 * the goals-and-review layer thinks in - "wish",
 * "frustration", "insight" - through the same body.
 * lifeowner "clone", agency "mine" (the thinking is the
 * clone's own act). The payload carries the thought text,
 * the proposal the thought ended with ("" when it proposed
 * nothing - a proposal is recorded here and nowhere else;
 * it is never a speaking permission, decision 7), what
 * triggered the thought, the ids of the experiences it
 * reflects on (links), who it is about, and the same
 * emotion+body snapshot shape as a lived experience.
 * source "direct", certainty "inferred" (a reflection is
 * the clone's own reading, not a witnessed fact). The
 * blind-index keyword tokens over text and proposal are
 * written with the record, so layer 3's retrieval finds
 * the thought the same way it finds a lived visit.
 * Returns the new experience id, or 0 on failure; an
 * already-recorded requestid returns the existing id. */
long long MEMORY_THOUGHTADD(MEMORY *v, const char *requestid, const char *text,
                            const char *proposal, const char *trigger,
                            const long long *links, int linkcount,
                            const char *aboutname, int importance,
                            const MEMORYSNAPSHOT *snapshot, long long worldid);

/* THOUGHTADD with the thought's kind named by the caller
 * (one of the thought kinds of the experiences kind enum:
 * observation, reflection, question, wish, frustration,
 * plan, insight, conclusion). The kind is the record's
 * filing label and is bound into the payload's
 * authenticated data, exactly as for a reflection. */
long long MEMORY_THOUGHTTYPEDADD(MEMORY *v, const char *kind,
                                 const char *requestid, const char *text,
                                 const char *proposal, const char *trigger,
                                 const long long *links, int linkcount,
                                 const char *aboutname, int importance,
                                 const MEMORYSNAPSHOT *snapshot,
                                 long long worldid);

/* One goal, as GOALSLOAD returns it and GOALUPDATE takes
 * it (datamodel section 4.5): the plaintext filing labels
 * (lifeowner, importance, horizon, the two timestamps)
 * beside the decrypted payload fields. A goal without a
 * reason is not stored: whytext and whysourceid are the
 * reason - the thought it arose from, and that thought's
 * own words. priority is the last computed priority
 * (importance x urgency x opportunity, design section
 * 6.1); blockedcount is the three-blocks counter of
 * section 6.3. */
#define MEMORY_GOALTEXT 512
typedef struct {
    long long id;
    char lifeowner[16];
    int importance;
    char horizon[16];
    char createdat[32];
    char reviewedat[32];
    char text[MEMORY_GOALTEXT];
    char whytext[MEMORY_GOALTEXT];
    long long whysourceid;
    char status[16];
    char statusreason[MEMORY_GOALTEXT];
    double priority;
    int blockedcount;
    char aboutname[128];
    long long aboutuserid;
    /* step 4: the goal's kind, a filing label in the
       payload like the thoughts' kinds - "" for an
       ordinary goal (every goal written before step 4),
       "promise" for a promise goal of design v2 section
       6.2. Absent in an old payload reads as "". */
    char kind[16];
} MEMORYGOAL;

/* Store one new goal, encrypted like every content
 * payload (the goals table has no kind column, so the
 * authenticated data binds table and id only, as with
 * history and persons). The filing labels go to their
 * columns; everything personal goes into the payload.
 * Returns the new goal id, or 0 on failure. */
long long MEMORY_GOALADD(MEMORY *v, const char *lifeowner, int importance,
                         const char *horizon, const char *text,
                         const char *whytext, long long whysourceid,
                         const char *status, double priority,
                         const char *aboutname, long long aboutuserid,
                         const char *kind);

/* Load the clone's whole goal set (the set is small -
 * tens of rows - so selection decrypts it in-process;
 * there is deliberately no SQL filter on status,
 * datamodel section 4.5), oldest first. Returns the
 * count, or -1 when a payload fails its tag check - the
 * caller must not read that as "no goals". */
int MEMORY_GOALSLOAD(MEMORY *v, MEMORYGOAL *out, int cap);

/* Rewrite one goal: the importance column, the reviewedat
 * stamp (set to the database's current time) and the
 * whole payload from the struct's fields. A goal is
 * never deleted - closing one is a status written through
 * this same update, with the reason kept. */
BOOL MEMORY_GOALUPDATE(MEMORY *v, const MEMORYGOAL *goal);

/* The newest experiences of one origin ("lived" or
 * "thought"; NULL or "" for any origin), newest first,
 * decrypted in-process - the think loop's candidate
 * material: what he recently lived, to reflect on. Only
 * the clone's own life is ever read (lifeowner 'clone',
 * the same hard filter as RECALL). Returns the count
 * (0 when there are none), or -1 when a payload fails
 * its tag check - the caller must not read that as "no
 * experiences". */
int MEMORY_RECENTEXPERIENCES(MEMORY *v, const char *origin, int cap,
                             MEMORYRECENT *out);

/* ---- v2 layer 7: consolidation and the self ----
 *
 * The facts table in active use (the semantic layer of
 * design v2 section 4.1, the self-profile of section 8),
 * the person models with their social circle (section
 * 4.8) as whole records, and the two reads consolidation
 * (section 4.5) makes of the experience store: the day's
 * batch, oldest first, and one experience's calendar day
 * (the trait evidence rule of section 8 counts days, and
 * the store is where days are read from - never from a
 * caller's cache). */

/* One fact, as FACTSLOAD returns it and FACTADD stores
 * it (datamodel section 4.3): the filing labels beside
 * the decrypted payload fields. sourceids are the
 * experiences the fact was distilled from - any fact can
 * be traced to the occasions that taught it. A
 * superseded fact keeps its row and its supersededby:
 * a changed entry is never overwritten (section 8). */
#define MEMORY_FACTTEXT 1024
#define MEMORY_FACTSOURCES 16
typedef struct {
    long long id;
    char lifeowner[16];
    char kind[16];            /* fact / preference / relationship */
    BOOL self;                /* the subject is the clone himself */
    BOOL superseded;
    int importance;
    char createdat[32];
    char text[MEMORY_FACTTEXT];
    char aboutname[128];
    long long sourceids[MEMORY_FACTSOURCES];
    int sourcecount;
    char source[16];          /* direct / biography / told */
    char certainty[16];       /* stated / inferred / uncertain */
    long long supersededby;   /* the fact that replaced this one, 0 while current */
    /* V2 layer 8: the biography import's bookkeeping,
       empty/zero for every fact another layer wrote.
       fingerprint is the import dedup key (the fact's
       subject key, hashed); sourceid is the sources row
       the fact was parsed from; alternatives are the ids
       of facts the same source contradicts this one with
       - kept side by side, never merged (section 4.7). */
    char fingerprint[80];
    long long sourceid;
    long long alternatives[MEMORY_FACTSOURCES];
    int alternativecount;
} MEMORYFACT;

/* Store one distilled fact, encrypted like every content
 * payload (the facts table has no kind column for the
 * authenticated data beyond its own kind column's value,
 * which is what is bound, as with experiences). The
 * blind-index keyword tokens over the text are written
 * with the record, as with experiences. The requestid is
 * the consolidation day-batch's idempotency (datamodel
 * section 4.3): an already-recorded requestid returns
 * the existing id. Returns the new fact id, or 0 on
 * failure. */
long long MEMORY_FACTADD(MEMORY *v, const char *requestid,
                         const char *lifeowner, const char *kind,
                         BOOL self, int importance, const char *text,
                         const char *aboutname, const long long *sourceids,
                         int sourcecount, const char *source,
                         const char *certainty);

/* Load the clone's whole fact set, superseded rows
 * included and marked (the set is small, like the goals;
 * selection decrypts it in-process), oldest first.
 * Returns the count, or -1 when a payload fails its tag
 * check - the caller must not read that as "no facts". */
int MEMORY_FACTSLOAD(MEMORY *v, MEMORYFACT *out, int cap);

/* Mark one fact superseded by a newer one: the
 * superseded column goes to 1 and the payload gains the
 * supersededby id and the changedby experience ids (the
 * occasions that caused the change, datamodel section
 * 4.3). The old text stays exactly as it was - nothing
 * is overwritten. */
BOOL MEMORY_FACTSUPERSEDE(MEMORY *v, long long oldid, long long newid,
                          const long long *changedby, int changedcount);

/* One person model with its circle, as PERSONSLOAD
 * returns it and PERSONSAVE writes it (datamodel section
 * 4.4): the plaintext circle labels of both lives beside
 * the decrypted model fields. The original* labels are
 * the inherited standing - written only by a biography
 * import (layer 8); every function in this file treats
 * them as read-only, and PERSONSAVE's UPDATE does not
 * name them. hasclone is FALSE while the clone has not
 * met the person himself (the clone-side labels are
 * NULL); hasoriginal likewise for the inherited side.
 * The change history itself (circlehistory) is NOT in
 * this struct: it lives only in the payload, is preserved
 * by PERSONSAVE's read-modify-write, and grows through
 * PERSONHISTORYADD - one writer for the reasons, so no
 * caller can drop an entry by forgetting to carry it. */
#define MEMORY_PERSONTEXT 1024
typedef struct {
    long long id;
    char name[128];
    char firstseen[32];
    char lastseen[32];
    BOOL inherited;           /* the model was seeded from the biography */
    char knows[MEMORY_PERSONTEXT];
    char cares[MEMORY_PERSONTEXT];
    char lastmeetings[MEMORY_PERSONTEXT]; /* how they seemed at the last meeting */
    char pending[MEMORY_PERSONTEXT];      /* what is pending between them */
    int warmepisodes;         /* cumulative warm episodes of the clone's own life */
    int episodes;             /* cumulative episodes of the clone's own life */
    int promotedwarm;         /* the warm count at the last warm promotion */
    long long lastepisodeid;  /* the newest episode about this person */
    char lastdrift[32];       /* the date of the last drift demotion, "" if none */
    long long lastdriftnight; /* the night key of the last significance drift */
    BOOL hasoriginal;
    char originalkind[16];
    char originalcloseness[16];
    int originalsignificance; /* -1 while NULL */
    BOOL hasclone;
    char clonekind[16];
    char clonecloseness[16];
    int clonesignificance;    /* -1 while NULL */
} MEMORYPERSON;

/* Load every person model, oldest first. Returns the
 * count, or -1 when a payload fails its tag check - the
 * caller must not read that as "no persons". */
int MEMORY_PERSONSLOAD(MEMORY *v, MEMORYPERSON *out, int cap);

/* Write one person model back: the clone-side circle
 * labels (or NULLs while hasclone is FALSE) and the
 * payload rebuilt from the struct's fields, with the
 * stored circlehistory carried over untouched. The
 * original-side labels are never written here - the
 * UPDATE does not name them, by construction. */
BOOL MEMORY_PERSONSAVE(MEMORY *v, const MEMORYPERSON *person);

/* Append one entry to a person's circle history (the
 * encrypted payload's circlehistory, datamodel section
 * 4.4): the life ("clone" - this layer only ever moves
 * the clone's own standing), the field that changed
 * ("kind", "closeness", "significance" or "standing"),
 * old and new values as text, when (a date or datetime
 * the caller supplies), the causing experience id (0
 * when the change has no single causing episode - an
 * opening, a drift) and the reason in words. Read,
 * append, re-encrypt: the history only ever grows. */
BOOL MEMORY_PERSONHISTORYADD(MEMORY *v, long long personid,
                             const char *field, const char *oldvalue,
                             const char *newvalue, const char *when,
                             long long experienceid, const char *reason);

/* One experience of a consolidation batch, as
 * EXPERIENCESAFTER returns it: the plaintext bookkeeping
 * plus the payload fields consolidation reads - who it
 * is about, how it felt (the valence and intensity the
 * circle's episode rules weigh, section 4.8), and the
 * text's start. */
typedef struct {
    long long id;
    char origin[16];
    char kind[32];
    char createdat[32];
    int importance;
    char aboutname[128];
    int valence;
    int emotionintensity;
    char emotionmain[64];
    char text[MEMORY_RECENTTEXT];
} MEMORYDAYEXP;

/* The experiences after afterid (the consolidation
 * cursor), oldest first, the clone's own life only -
 * one night's replay (design v2 section 4.5). Returns
 * the count (0 when the day held nothing new), or -1
 * when a payload fails its tag check. */
int MEMORY_EXPERIENCESAFTER(MEMORY *v, long long afterid, int cap,
                            MEMORYDAYEXP *out);

/* Re-rank one experience's importance (consolidation's
 * night-distance re-score, section 4.5): the importance
 * column only - the payload, and with it the record
 * itself, is never rewritten by a re-rank. */
BOOL MEMORY_EXPERIENCEIMPORTANCESET(MEMORY *v, long long id, int importance);

/* The calendar day ("YYYY-MM-DD") one experience was
 * recorded on, read from the store. The trait rule of
 * section 8 counts separate days, and it counts them
 * from the records themselves. FALSE when the
 * experience does not exist. */
BOOL MEMORY_EXPERIENCEDAY(MEMORY *v, long long id, char *day, int size);

/* One experience's text (and its kind), read back by id -
   the export's spine walk reads its events this way.
   FALSE when the record is missing or does not decrypt. */
BOOL MEMORY_EXPERIENCEGETTEXT(MEMORY *v, long long id, char *text,
                              int textsize, char *kind, int kindsize);

/* ---- v2 layer 8: the timeline and the biography doors ----
 *
 * The timeline (datamodel section 4.10, design v2 section
 * 4.6): the chronological spine of both lives. The store
 * writes one 'event' entry with every experience it
 * stores - lived, thought, and the biography import's -
 * in the same function that stores the record, so no
 * writer can forget the spine. Gap and activation entries
 * are written through MEMORY_TIMELINEADD by the biography
 * module (import) and nobody else in this layer.
 * Experiences stored before this layer have no entries:
 * MEMORY_TIMELINEBACKFILL writes them, lazily, at the
 * first timeline use - the spine is an index over the
 * experiences, so rebuilding it loses nothing.
 *
 * The sources table (datamodel section 4.11): whole
 * documents, encrypted - an imported biography (stored
 * before any parsing: the source of truth) and the
 * biography exports the clone himself writes out.
 *
 * The import writers below are the biography module's
 * hands: they store the original's life as the original's
 * (lifeowner 'original', source 'biography', certainty as
 * parsed), each record carrying the fingerprint the
 * re-import dedup reads back, the sources row it came
 * from, and its passage reference. */

/* One timeline entry, as TIMELINELOAD returns it: the
 * plaintext filing labels beside the decrypted payload
 * text ("" when the entry carries none - plain lived
 * events have no payload; a gap's payload is what is
 * known about the gap; a biography event's payload is
 * its source passage reference). */
typedef struct {
    long long id;
    char lifeowner[16];
    char kind[16];            /* event / gap / activation */
    char eventtime[32];
    char endtime[32];         /* "" when the entry is a point */
    long long sequence;
    char recordtype[16];      /* experience / fact / "" */
    long long recordid;
    char *payload;            /* malloc'd, NULL when none */
} MEMORYTIMELINE;

/* Append one spine entry. The payload text may be NULL
 * (no payload stored). The sequence is assigned here -
 * one past the highest sequence at the same lifeowner
 * and eventtime - so the spine stays a total order.
 * Returns the new entry id, or 0 on failure. */
long long MEMORY_TIMELINEADD(MEMORY *v, const char *lifeowner,
                             const char *kind, const char *eventtime,
                             const char *endtime, const char *recordtype,
                             long long recordid, const char *payloadtext);

/* Write the missing spine entries for every stored
 * experience (the pre-layer-8 lives), oldest first per
 * life. Idempotent: an experience that already has its
 * entry is skipped. Returns how many entries were
 * written, or -1 on a store failure. */
int MEMORY_TIMELINEBACKFILL(MEMORY *v);

/* Load the spine, in spine order (lifeowner's own order
 * for a single life; for both lives, the original's
 * stretch first, then the activation, then the clone's -
 * the seam is an entry, so the order is the data's).
 * lifeowner is "original", "clone", or NULL/"" for both.
 * Returns a malloc'd array in *out and its length in
 * *count (free with MEMORY_TIMELINEFREE), or -1 when a
 * payload fails its tag check - never a partial spine
 * read as a whole life. */
int MEMORY_TIMELINELOAD(MEMORY *v, const char *lifeowner,
                        MEMORYTIMELINE **out, int *count);
void MEMORY_TIMELINEFREE(MEMORYTIMELINE *entries, int count);

/* Whether the activation entry exists - the seam
 * between the two lives, exactly one per clone - and
 * when it happened (eventtime copied to when, may be
 * NULL). */
BOOL MEMORY_TIMELINEACTIVATION(MEMORY *v, char *when, int whensize);

/* Store one whole document in sources (datamodel
 * section 4.11): kind "import" or "export", lifeowner
 * the life it covers, version the caller's (imports
 * count up from 1). The payload carries title, text and
 * note, encrypted like every content payload. An
 * already-recorded requestid returns the existing id.
 * Returns the new row id, or 0 on failure. */
long long MEMORY_SOURCEADD(MEMORY *v, const char *requestid,
                           const char *kind, const char *lifeowner,
                           int version, const char *title,
                           const char *text, const char *note);

/* Read one sources row back: malloc'd title, text and
 * note (the caller frees each non-NULL one). FALSE when
 * the row is missing or does not decrypt. */
BOOL MEMORY_SOURCELOAD(MEMORY *v, long long id, char **title,
                       char **text, char **note);

/* The newest import in sources: its id and version.
 * FALSE when no biography was ever imported. */
BOOL MEMORY_SOURCELATESTIMPORT(MEMORY *v, long long *id, int *version);

/* How many sources rows of one kind and life exist -
   an export's version is one past the count of the
   exports of its form. */
int MEMORY_SOURCECOUNT(MEMORY *v, const char *kind, const char *lifeowner);

/* Store one imported life event as an experience
 * (design v2 section 4.7 step 2): lifeowner 'original',
 * origin 'lived', kind 'event', agency 'witnessed' -
 * the original lived it; the clone knows it second-hand,
 * and the record says so. eventtime/endtime are the
 * event's place in its life (a span when the source is
 * vague; endtime "" for a point). The payload carries
 * the text, the passage it came from, the sources row,
 * the dedup fingerprint and the certainty the parse
 * marked. No emotion or body snapshot exists for
 * another person's life: the snapshot fields are empty.
 * The blind-index tokens are written with the record,
 * and the spine entry with it (its payload the passage
 * reference). An already-recorded requestid returns the
 * existing id. Returns the new experience id, or 0. */
long long MEMORY_EXPERIENCEADDIMPORT(MEMORY *v, const char *requestid,
                                     const char *text, const char *eventtime,
                                     const char *endtime,
                                     long long sourceid,
                                     const char *sourcepassage,
                                     const char *fingerprint,
                                     const char *certainty, int importance,
                                     const char *aboutname);

/* Store one imported fact: MEMORY_FACTADD with the
 * import's bookkeeping riding in the payload (the
 * fingerprint, the sources row). lifeowner is the
 * caller's ('original' for a biography parse). Returns
 * the new fact id, or the existing one for an
 * already-recorded requestid, or 0 on failure. */
long long MEMORY_FACTADDIMPORT(MEMORY *v, const char *requestid,
                               const char *lifeowner, const char *kind,
                               BOOL self, int importance, const char *text,
                               const char *aboutname,
                               const char *fingerprint, long long sourceid,
                               const char *certainty);

/* Cross-link two records as contradiction alternatives
 * (design v2 section 4.7 step 3): each one's payload
 * gains the other's id in its alternatives, kept side
 * by side, neither merged nor resolved. One function
 * per table, both read-modify-write like the supersede:
 * a record that does not decrypt is never rewritten
 * blind. */
BOOL MEMORY_EXPERIENCELINKALTERNATIVES(MEMORY *v, long long firstid,
                                       long long secondid);
BOOL MEMORY_FACTLINKALTERNATIVES(MEMORY *v, long long firstid,
                                 long long secondid);

/* One already-imported record, as IMPORTINDEXLOAD
 * returns it: the dedup view of the original's life -
 * the fingerprint the parse gave it and the start of
 * its text (enough to tell a duplicate from a
 * contradiction: same fingerprint, same text is the
 * duplicate; same fingerprint, other text is the
 * alternative). */
#define MEMORY_IMPORTREF 4096
typedef struct {
    long long id;
    char fingerprint[80];
    char text[1024];
} MEMORYIMPORTREF;

/* Load the dedup index of one table of the original's
 * life ("experiences" or "facts"): every lifeowner
 * 'original' row that carries a fingerprint, oldest
 * first. Returns the count, or -1 when a payload fails
 * its tag check. */
int MEMORY_IMPORTINDEXLOAD(MEMORY *v, const char *table,
                           MEMORYIMPORTREF *out, int cap);

/* Seed one person model from a biography (design v2
 * sections 4.7 step 2 and 4.8, decision 13): the
 * original-side standing is the biography's (kind,
 * closeness, significance), and the clone-side standing
 * OPENS at the same values - the starting chapter -
 * with the payload's inherited mark set, so until his
 * own experiences move it (section 4.8's rules, and
 * only those), the clone holds this person as the
 * original held them, and knows it is given. The circle
 * history opens with both standings recorded. A person
 * who already stands in the store (by the name's blind
 * token) is not seeded twice: the existing id comes
 * back with *created FALSE, and a still-empty original
 * side is filled in. Returns the person id, or 0. */
long long MEMORY_PERSONSEEDIMPORT(MEMORY *v, const char *name,
                                  const char *originalkind,
                                  const char *originalcloseness,
                                  int originalsignificance,
                                  const char *knows, long long sourceid,
                                  BOOL *created);
