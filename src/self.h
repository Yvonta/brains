#pragma once

#include "commons.h"
#include "memory.h"

/*
 * self - the clone's picture of himself (v2 layer 7,
 * design v2 section 8): who he is, what he is like, and
 * the story of his life so far, in his own keeping.
 *
 * The self has three parts, and the design keeps them
 * in three different places on purpose:
 * - The self-profile: identity facts and preferences
 *   whose subject is the clone himself, stored as facts
 *   (self = 1) in the facts table - the same record as
 *   any other fact, because "I am Karel" and "the pear
 *   tree stands in Henk's garden" are the same kind of
 *   knowing. This module holds a cache of the fact set,
 *   refreshed at load and after every consolidation; the
 *   store calls are memory.c's.
 * - Character traits: named entries with a strength
 *   0-100, evidence links and a full change history,
 *   stored in the encrypted traits row of the state
 *   table (datamodel section 4.7: "the trait set, with
 *   its change history"). A trait is not a mood - it
 *   moves rarely, and only under section 8's rule: the
 *   review may propose, but a trait moves only when the
 *   same direction is supported by experiences from at
 *   least three separate occasions on different days,
 *   and then only by a small step. This module is the
 *   rule's keeper: it counts the days from the records
 *   themselves (through the store), never from a
 *   caller's cache, so an aged or replayed memory
 *   cannot fake a day. A changed trait is never
 *   overwritten: the old strength stays in the history
 *   entry that records the move, with the evidence that
 *   caused it.
 * - The self-narrative in two volumes (state rows
 *   narrativeoriginal and narrativeclone): the life I
 *   was given - written at biography import, closed at
 *   activation, empty for a clone who has no biography
 *   yet (layer 8 fills it) - and the life I am living,
 *   which gains one entry per day from consolidation
 *   (section 4.5's narrate step). The volumes are never
 *   merged silently; the prompt renders them as two
 *   separate lines, the activation between them visible.
 *
 * The module also keeps the consolidation cursor
 * (state row consolidation): the last experience the
 * nightly processing has replayed, and the last night
 * it ran for - the bookkeeping that lets a droom finish
 * a remainder at the next start instead of re-reading a
 * whole life every night.
 *
 * The hard lines this module is built on:
 * - The review proposes, the rules dispose (section
 *   2.5's profile updates, deferred from layer 5 to
 *   this one). A trait proposal that does not yet meet
 *   the three-days rule is stored as a thought with its
 *   evidence by the caller - nothing about the self
 *   changes on one evening's say-so.
 * - Privacy (decision 1, as everywhere in the inner
 *   life): fact and narrative text are content. The log
 *   carries counts, trait names and strengths (the
 *   clone's own state, logged as the emotion layer logs
 *   its appraisals) - never fact or narrative text.
 * - A state row that does not decrypt resets that one
 *   state to its empty baseline and logs it (datamodel
 *   section 4.7's rule for the state table); the rest of
 *   the self is untouched.
 *
 * The module is owned by the think worker thread, like
 * the goals: loaded once in THINK_START over the
 * worker's memory handle, and every write goes through
 * it. The prompt block is ferried to the brain thread as
 * a rendered string, exactly like the goal slot.
 */

#define SELF_MAXTRAITS 32     /* the trait set is small by design */
#define SELF_TRAITEVIDENCE 32 /* evidence ids kept per trait/direction */
#define SELF_TRAITHISTORY 32  /* change entries kept per trait */
#define SELF_MAXFACTS 128     /* the fact cache: a life's distilled set */
#define SELF_NARRATIVEMAX 64  /* entries kept per volume in RAM */
#define SELF_TEXTMAX 512      /* one narrative entry / fact text in RAM */

/* One trait change, kept forever: the old strength, the
   new one, when it moved, and the experiences whose
   occasions carried it (section 8: the change history,
   with evidence). */
typedef struct {
    int oldstrength;
    int newstrength;
    char when[32];            /* the datetime of the move */
    long long evidenceids[SELF_TRAITEVIDENCE];
    int evidencecount;
} SELFTRAITHISTORY;

/* One character trait: a name, a strength, the evidence
   that supports the current strength, the evidence
   still gathering toward a move in each direction, and
   the history of every move so far. The pending lists
   hold experience ids only - the days are resolved from
   the store at every proposal, so what is counted is
   always the records' own calendar. */
typedef struct {
    char name[64];
    int strength;             /* 0..100 */
    long long evidence[SELF_TRAITEVIDENCE];
    int evidencecount;
    long long pendingup[SELF_TRAITEVIDENCE];
    int pendingupcount;
    long long pendingdown[SELF_TRAITEVIDENCE];
    int pendingdowncount;
    SELFTRAITHISTORY history[SELF_TRAITHISTORY];
    int historycount;
} SELFTRAIT;

/* One entry of the self-narrative: the date it belongs
   to and the clone's own words for that day. */
typedef struct {
    char date[16];            /* YYYY-MM-DD */
    char text[SELF_TEXTMAX];
} SELFNARRATIVEENTRY;

/* The self, whole. */
typedef struct SELF {
    MEMORY *memory;           /* the think worker's handle, not owned */
    SELFTRAIT traits[SELF_MAXTRAITS];
    int traitcount;
    MEMORYFACT facts[SELF_MAXFACTS];
    int factcount;
    SELFNARRATIVEENTRY given[SELF_NARRATIVEMAX];   /* volume 1: the life I was given */
    int givencount;
    SELFNARRATIVEENTRY living[SELF_NARRATIVEMAX];  /* volume 2: the life I am living */
    int livingcount;
    long long consolidationlastid;  /* the cursor: last experience replayed */
    long long consolidationnight;   /* the night key it last ran for */
} SELF;

/* The design's small step for a trait move (section 8
   says "a small step" and leaves the number open, as it
   left the think rates: the value is named here so it
   can be tuned in one place). */
#define SELF_TRAITSTEP 5
/* A trait enters the set at the unmarked middle on its
   first evidenced proposal: before that day the clone
   had no measured leaning either way. */
#define SELF_TRAITBASE 50
/* The separate days of supporting occasions section 8
   requires before a trait may move. */
#define SELF_TRAITDAYS 3

/* Create the module over the think worker's memory
   handle (not owned). NULL on allocation failure. */
SELF *SELF_CREATE(MEMORY *memory);

/* Free the module. The store is untouched. */
void SELF_DESTROY(SELF *v);

/* Load the whole self from the store: the traits, both
   narrative volumes, the consolidation cursor and the
   fact cache. Volume 1's state row is created empty
   when it does not exist yet - for a clone without a
   biography the volume exists and is empty, exactly as
   the design has it; layer 8's import is what will
   fill it. FALSE only when the store itself fails; a
   single state row that does not decrypt resets that
   one state to empty and logs it. */
BOOL SELF_LOAD(SELF *v);

/* Reload the fact cache (after a consolidation wrote
   new facts). FALSE when the store read fails - the
   caller keeps the older cache rather than an empty
   self. */
BOOL SELF_FACTSREFRESH(SELF *v);

/* Propose a trait move: direction +1 (stronger) or -1
 * (weaker), on the evidence of the given experience ids.
 * The ids join the trait's pending evidence for that
 * direction (a trait enters the set at SELF_TRAITBASE
 * on its first proposal), their days are resolved from
 * the store, and the trait moves by SELF_TRAITSTEP only
 * when the pending evidence spans at least
 * SELF_TRAITDAYS separate days - the move appends a
 * history entry (the old strength kept), merges the
 * evidence, clears both directions' pending lists, and
 * persists. Returns 1 when the trait moved, 0 when the
 * evidence is still gathering (the caller stores the
 * proposal as a thought, per section 8), -1 on a store
 * failure. Every outcome is logged with the trait's
 * name and the day count - never with any text. */
int SELF_TRAITPROPOSE(SELF *v, const char *name, int direction,
                      const long long *evidenceids, int evidencecount);

/* Append one entry to the second volume of the
   self-narrative (the life I am living) and persist it:
   consolidation's narrate step (section 4.5). The first
   volume is never written through this module - it is
   the biography import's, closed at activation. */
BOOL SELF_NARRATIVEAPPEND(SELF *v, const char *date, const char *text);

/* Record where consolidation stands: the last
   experience replayed and the night it ran for, in the
   consolidation state row. */
BOOL SELF_CONSOLIDATIONMARK(SELF *v, long long lastid, long long night);

/* Render the self block for prompt assembly (design v2
   section 4.4's persona block, where section 8 puts the
   self): the identity and preference facts about the
   clone himself, the salient traits with their
   strengths, and the newest entry of each narrative
   volume as its own line - the two lives kept visibly
   apart. An empty buffer when the self has nothing to
   say yet. Returns the number of bytes written. */
int SELF_BLOCK(SELF *v, char *buffer, int size);

/* Render the trait listing for the review's material:
   the current traits with their strengths, so the
   review judges a proposal against what the self
 * already holds. Returns the number of bytes written. */
int SELF_TRAITSRENDER(SELF *v, char *buffer, int size);
