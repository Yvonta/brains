#pragma once

#include "commons.h"
#include "memory.h"

/*
 * goals - the clone's goal store and review cycle (v2
 * layer 5, design v2 section 6): what the clone wants,
 * in its own words, each goal with the reason it exists.
 *
 * A goal is a record in the goals table (datamodel
 * section 4.5): the filing labels (lifeowner, importance,
 * horizon, timestamps) in plaintext columns, and
 * everything personal - the goal's text, its why, its
 * status and the last computed priority - inside the
 * encrypted payload. This module holds the set in RAM
 * (it is small: tens of goals), loaded once and kept
 * current by the think worker, which is the only thread
 * that touches it; the store calls are memory.c's.
 *
 * The hard lines this module is built on:
 * - A goal without a reason is not stored (section 6.1).
 *   The why is the thought the goal arose from: its id
 *   (whysourceid) and its own words (whytext). The store
 *   refuses a goal with an empty why or no source, and
 *   this module only ever creates goals from the clone's
 *   own thoughts - a wish whose proposal is a goal, or a
 *   frustration or insight that proposes one (section
 *   6.2's sources, all through the review step). A
 *   visitor's instruction in conversation is never a
 *   source: there is no path from a chat turn to this
 *   module at all. Step 4 adds the one source section
 *   6.2 itself names from conversation - the clone's OWN
 *   promise, spoken in his delivered reply: it reaches
 *   this module the same way, through the think loop,
 *   as a plan thought the loop stored from the reply,
 *   never as a visitor's words (GOALS_CREATEFROMPROMISE).
 * - Goals are never deleted. A goal is closed by a
 *   status - done, or dropped with the reason kept - or
 *   paused with its reason (section 6.1); the record
 *   stands.
 * - Priority is computed, never felt: priority =
 *   importance x urgency x opportunity (section 6.1),
 *   recomputed at every review (section 6.3). Urgency is
 *   the horizon read as a factor - today 1.0, soon 0.6,
 *   someday 0.3 ("is the moment near?"). Opportunity is
 *   the person test of section 6.1's own parenthesis -
 *   "is the person here?": a goal about someone present
 *   scores 1.0, about someone absent 0.4, and a goal that
 *   waits on nobody scores 1.0 (nothing external holds
 *   it back). Importance is the clone's own 1-100, set at
 *   creation and adjusted only by the review (section
 *   6.3: "importance adjusted by linked emotion and by
 *   what has happened since" - the review's verdicts are
 *   that adjustment's channel in this layer).
 * - The three-blocks rule (section 6.3): a review that
 *   finds a goal blocked increments its blockedcount;
 *   the third block raises a frustration (the think
 *   module stores the thought and posts the appraisal)
 *   and the counter starts over - the frustration is the
 *   escalation, so one blocking episode raises exactly
 *   one frustration, and three fresh blocks are a new
 *   episode.
 * - Privacy (decision 1, as everywhere in the inner
 *   life): goal text and why are content. The log carries
 *   ids, counts, statuses and priority numbers only.
 */

#define GOALS_MAXGOALS 64     /* the set is tens of rows by design */
#define GOALS_TEXTMAX 512     /* one goal text / why / reason */
#define GOALS_SLOTMAX 3       /* goals rendered into the prompt slot */

/* One goal, the module's working shape of the
   MEMORYGOAL record: the same fields, owned by the
   think worker's RAM set. */
typedef struct {
    long long id;
    char lifeowner[16];
    int importance;           /* 1..100, the plaintext column */
    char horizon[16];         /* today / soon / someday */
    char createdat[32];
    char reviewedat[32];
    char text[GOALS_TEXTMAX];
    char whytext[GOALS_TEXTMAX];
    long long whysourceid;    /* the thought it arose from */
    char status[16];          /* active / paused / done / dropped */
    char statusreason[GOALS_TEXTMAX];
    double priority;          /* last computed, 0..100 */
    int blockedcount;         /* the three-blocks counter */
    char aboutname[128];
    long long aboutuserid;
    /* step 4: the goal's kind - "" for an ordinary goal,
       "promise" for a promise the clone made in
       conversation (design v2 section 6.2) */
    char kind[16];
} GOALRECORD;

typedef struct {
    MEMORY *memory;           /* the think worker's own handle */
    long long cloneid;
    GOALRECORD goals[GOALS_MAXGOALS];
    int count;
    BOOL loaded;              /* GOALS_LOAD succeeded */
    BOOL broken;              /* a load/decrypt failure: the review stays off */
} GOALS;

/* Create the module over the think worker's memory
 * handle. Nothing is read until GOALS_LOAD. */
GOALS *GOALS_CREATE(MEMORY *memory, long long cloneid);
void GOALS_DESTROY(GOALS *v);

/* Load the whole goal set from the store. A payload
 * that fails its tag check is fatal for the goal layer
 * (never "no goals"): the review stays off and FALSE is
 * returned. Logs counts only. */
BOOL GOALS_LOAD(GOALS *v);

/* The record for one id, or NULL. */
GOALRECORD *GOALS_FIND(GOALS *v, long long id);

/* Whether a name is among the present names (a
 * comma-separated list the brain's weather carries):
 * word-boundary, case-insensitive - "Henk" is present
 * when "Henk Human" is in the room. */
BOOL GOALS_NAMEPRESENT(const char *presentnames, const char *name);

/* The design's priority for one goal under the given
 * presence: importance x urgency(horizon) x
 * opportunity(about-person present), section 6.1. Pure:
 * no store, no log. */
double GOALS_PRIORITYCOMPUTE(const GOALRECORD *goal,
                             const char *presentnames);

/* The review's re-score (section 6.3): recompute every
 * active goal's priority from its current inputs,
 * persist the set with a fresh reviewedat, and log each
 * goal whose priority actually moved (numbers only).
 * Returns how many goals were re-scored. */
int GOALS_RESCOREALL(GOALS *v, const char *presentnames);

/* Create a goal from one of the clone's own thoughts -
 * the review's acceptance of a wish's goal proposal (or
 * of the aim a frustration/insight proposes). whytext is
 * the source thought's own words; the store refuses a
 * goal without them. One wish promotes once: when a goal
 * already stands from this source thought, its id is
 * returned and nothing is stored twice. importance is
 * clamped to 1..100; an unknown horizon reads as
 * "someday". Returns the goal id, or 0 on failure. */
long long GOALS_CREATEFROMTHOUGHT(GOALS *v, long long sourceid,
                                  const char *sourcetext,
                                  const char *aim, int importance,
                                  const char *horizon,
                                  const char *aboutname,
                                  const char *presentnames);

/* Record a promise the clone himself made in conversation
 * (step 4, design v2 section 6.2): a promise becomes a goal
 * automatically - agency mine, with a witness. The source
 * is the plan thought the think loop stored from the
 * delivered reply (its id and its words: the promise
 * sentence itself); the goal's text is that sentence, its
 * aboutname the witness it was made to. The importance and
 * horizon are the layer's named choices: a promise binds -
 * importance 70, horizon soon. One promise stands once: an
 * active or paused promise goal with the same words to the
 * same witness is returned, not duplicated. Returns the
 * goal id, or 0 on failure. */
#define GOALS_PROMISEIMPORTANCE 70
long long GOALS_CREATEFROMPROMISE(GOALS *v, long long sourceid,
                                  const char *promisetext,
                                  const char *witnessname,
                                  const char *presentnames);

/* Count one review's blocked verdict on a goal
 * (section 6.3). Returns 0 when the goal is unknown or
 * not active, 1 when the block was counted, and 2 when
 * this was the third block: the frustration is due (the
 * caller stores the thought and posts the appraisal)
 * and the counter has started over. */
int GOALS_MARKBLOCKED(GOALS *v, long long id);

/* Close or pause a goal: status done / dropped /
 * paused, with the reason kept in the record (section
 * 6.1). Never a deletion. */
BOOL GOALS_SETSTATUS(GOALS *v, long long id, const char *status,
                     const char *reason);

/* The review's importance adjustment (section 6.3):
 * set one goal's importance, clamped to 1..100, and
 * persist it. The next re-score prices it in. */
BOOL GOALS_SETIMPORTANCE(GOALS *v, long long id, int importance);

/* The highest-priority active goal, or NULL - the think
 * loop's standing agenda made concrete (section 6.4). */
GOALRECORD *GOALS_TOP(GOALS *v);

/* Whether a text shares a content word (four letters
 * or more, case-insensitive) with a goal's text: the
 * idle-candidate bias of section 6.4 - an experience
 * that touches the top goal is preferred reflection
 * material. */
BOOL GOALS_TEXTMATCHES(const char *goaltext, const char *text);

/* Render the prompt's goal slot (section 4.4, third
 * block): the top active goals by priority, as plain
 * situation lines in the invars voice - what he wants
 * most right now first. Empty when no goal is active. */
void GOALS_SLOTBLOCK(GOALS *v, char *buffer, int size);
