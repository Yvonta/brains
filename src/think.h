#pragma once

#include "biography.h"
#include "commons.h"
#include "config.h"
#include "cortex.h"
#include "goals.h"
#include "memory.h"
#include "metering.h"
#include "self.h"

/*
 * The think loop (design v2 section 2, layer 4): the
 * cycle that runs beneath conversation - perceive,
 * appraise, feel are layers 1-3's work; this module is
 * the "think" step. A worker thread wakes on the think
 * tick, takes at most one candidate per wake, asks the
 * language model for ONE reflection, and stores it as an
 * experience with origin "thought" in the clone's own
 * encrypted memory (section 4.3: there is no separate
 * thought store).
 *
 * The hard lines this module is built on:
 * - Decision 1: thoughts are private. Their content is
 *   never logged, never sent anywhere, never readable
 *   through any interface. The log carries existence
 *   signals only - counts, type, duration, token units -
 *   exactly what a steward may see. The thought text
 *   exists only inside the encrypted experiences store.
 * - Decision 7: thinking never speaks. A thought's
 *   proposal is recorded on the thought experience and
 *   nowhere else; speaking still happens only through
 *   the brain's conversation path.
 * - The loop never sits on the reply path: it has its
 *   own thread, its own CORTEX and its own MEMORY handle
 *   (one handle, one thread - the metering precedent),
 *   and a conversation event aborts a thought in flight
 *   (THINK_ABORT); an aborted thought is abandoned, not
 *   queued in front of a reply, and never metered.
 * - Decision 2's rates: in conversation the loop thinks
 *   MORE often (a reflection after a completed turn),
 *   idle LESS often (at most one thought per
 *   thinkidleseconds of idle wakefulness), and once per
 *   night one short processing window - the droom -
 *   thinks at the tick cadence under the nightly budget
 *   instead of the hourly one.
 * - Section 9.2's budgets: thinkbudgetperhour is a hard
 *   cap on idle-thinking tokens per hour,
 *   thinkmaxperconversation caps a conversation's
 *   reflections, thinkmaxtokens caps one thought's
 *   output, consolidationbudgetpernight caps the droom.
 *   A budget of 0 is a hard off for its kind of thinking.
 *   When the maintainer's balance is gone, thinking stops
 *   first - the conversation is never starved for it.
 * - Section 3.3's closing assignment: after a completed
 *   conversation turn the loop may classify the exchange
 *   (one small call, counted against the think budget)
 *   and report praise or criticism back to the brain,
 *   which fires the appraisal event on the main thread -
 *   the EMOTION struct lives there. An uncertain
 *   classification fires nothing.
 *
 * V2 layer 5 adds the review step and the goals it
 * maintains (design sections 2.5 and 6, the goals module):
 * - Every THINK_REVIEWEVERY thoughts, at the end of a
 *   conversation, and in the droom, the worker stops
 *   generating and reviews its own recent thought chain
 *   ("ik denk dus ik besta"): one review call reads the
 *   chain and the active goals, and its verdicts are
 *   applied mechanically - a wish whose proposal is a
 *   goal becomes a goal (the aim is the wish's own
 *   proposal text; the why is the wish itself), a new
 *   connection is stored as an insight experience, a
 *   blocked verdict counts toward the three-blocks rule
 *   whose third strike stores a frustration thought and
 *   posts a frustration appraisal, done/drop close goals
 *   with their reasons kept. Every review - with or
 *   without a call - re-scores the active goals (the
 *   goals module's priority computation).
 * - A thought whose proposal is a goal ("Proposal:
 *   Goal: ...") is stored as a wish, not a reflection:
 *   the desire plus its goal proposal is what makes it
 *   one (section 2.2). All other thoughts stay
 *   reflections in this layer's loop.
 * - The review is think work: its call is metered
 *   through the same outbox under the same budgets as
 *   any thought, charged to the pool of the path that
 *   triggered it (per-conversation at a conversation's
 *   end, hourly/droom for the every-K trigger). A budget
 *   of 0 on the triggering pool means no review - and
 *   therefore no new goals - exactly as it means no
 *   thoughts.
 * - Goals steer quietly: the top active goals are
 *   rendered into the prompt's goal slot (section 4.4)
 *   through a lock-held block the brain reads, and the
 *   top goal biases idle reflection toward experiences
 *   that touch it (section 6.4). Goal and thought
 *   content stays inside the encrypted store and the
 *   clone's own prompts - the log carries ids, counts
 *   and priority numbers only (decision 1).
 *
 * V2 layer 7 adds consolidation and the self (design
 * sections 4.5, 4.8 and 8, the self module):
 * - When a droom window opens, the night's first work
 *   is consolidation, before any droom reflection: the
 *   experiences since the cursor are replayed, one
 *   distil call turns what the day taught into facts
 *   (each with its sources), person notes and the day's
 *   narrative line, and the circle mechanics - episode
 *   accounting, promotions, drift - are applied in code
 *   from the episodes themselves, never on the model's
 *   say-so. Importance is re-ranked with the night's
 *   distance. The whole pass draws on the same nightly
 *   budget as the droom's reflections.
 * - The review gains its last section 2.5 output: a
 *   trait proposal, handed to the self module, whose
 *   three-days evidence rule disposes - a proposal that
 *   does not yet carry is stored as a thought with its
 *   evidence, and the trait itself does not move.
 * - The self renders into the prompt through a lock-held
 *   block beside the goal slot, refreshed after every
 *   load, review and consolidation.
 *
 * Step 5 (resident life) adds the day rhythm's weather:
 * - The brain reports the resident tier with the weather
 *   (v1 section 9.1, design v2 section 2.6's rate table):
 *   dozing takes NO work at all - no thoughts, no
 *   classification, nothing (a dozing clone receives no
 *   transcripts, so no turn job can exist either; one
 *   posted just before he dozed waits for the wake);
 *   sleeping takes no NEW thoughts - no reflections, no
 *   reviews, no turn work - but the droom that opens
 *   inside the sleep runs its consolidation, which is
 *   the sleeping tier's own work (section 4.5).
 * - A drive that crossed its level (section 2.4) is
 *   reported with the weather, once per crossing: on an
 *   idle wake it becomes the loop's candidate before the
 *   unreflected experiences - a wish candidate, stored
 *   as whatever the thought itself turns out to be (a
 *   wish when its proposal is a goal, a reflection
 *   otherwise). One wish per drive per six hours: a
 *   drive is a slow pressure, not a tap that drips.
 * - The day plan the brain composes (the schedule
 *   module's record, kept in the state store) rides the
 *   weather too: idle candidates that touch the plan go
 *   first, as goal-related ones did in layer 5, and the
 *   plan stands in the thought's own prompt - the clone
 *   thinks with his day in mind.
 */

/* Step 5: the resident tiers as the weather reports
   them. Winding down reports as awake - he is still up,
   only quieter; the tier's own marks are the schedule's
   business, not the loop's. */
#define THINK_TIER_AWAKE 0
#define THINK_TIER_DOZING 1
#define THINK_TIER_SLEEPING 2

#define THINK_TEXTMAX 4096    /* one thought's assembled text */
#define THINK_CANDIDATES 16   /* recent experiences scanned per idle wake */
#define THINK_IDLETRIGGER "idle experience"
#define THINK_TURNTRIGGER "conversation turn"
#define THINK_DROOMTRIGGER "the droom"
/* Layer 5: the review step runs every this many stored
   thoughts (and at a conversation's end, and in the
   droom). The design names the triggers (section 2.5),
   not the count - named here the way the conversation
   gap is named in think.c. */
#define THINK_REVIEWEVERY 5
#define THINK_REVIEWCHAIN 12  /* thoughts read back per review */
#define THINK_REVIEWTRIGGER "review"

typedef struct {
    /* configuration, copied at create */
    char model[128];          /* thinkmodel, or the llmmodel */
    int tickseconds;
    int idleseconds;
    int budgetperhour;
    int maxperconversation;
    int maxtokens;
    int nightbudget;
    int droomstart;           /* minutes after midnight, local */
    int droomminutes;
    char llmroute[32];        /* for the metering reports */
    char embedmodel[128];     /* for embedding a stored thought */

    CORTEX *cortex;           /* the worker's own chat client */
    MEMORY *memory;           /* the worker's own handle */
    METERING *metering;       /* shared, mutex-protected */
    GOALS *goals;             /* layer 5: the goal set, worker-owned */
    SELF *self;               /* layer 7: the self, worker-owned */
    BIOGRAPHY *biography;     /* layer 8: the biography, worker-owned;
                                 its export runs only from the review */
    long long cloneid;
    char clonename[128];
    int worldid;

    pthread_t thread;
    BOOL threadstarted;
    BOOL stop;
    pthread_mutex_t lock;
    pthread_cond_t wake;

    /* the weather, posted by the brain's main thread
       under lock: presence, conversation state, and the
       rendered inner state the thought prompt carries */
    BOOL peerpresent;
    BOOL inconversation;
    BOOL replybusy;
    char emotionline[256];
    char bodyline[256];
    /* step 5: the resident weather - the tier the day
       rhythm stands in, a drive that crossed its level
       (its name, posted once per crossing; empty when
       none), and the day plan's rendered text the brain
       composed (empty until one stands) */
    int sleeptier;
    char drivewish[16];
    int drivelevel;
    char plantext[1024];
    /* step 5: when each drive last raised its wish
       (unix seconds, by the section 2.4 order: social,
       curiosity, rest, completion) - the six-hour
       cooldown of a slow pressure */
    long long wishlast[4];
    /* layer 5: who is in the room, by name (comma-
       separated) - the review's opportunity test asks
       whether a goal's person is here (section 6.1) */
    char presentnames[512];
    MEMORYSNAPSHOT snapshot;

    /* layer 5: the rendered goal slot, written by the
       worker after every load and review, read by the
       brain through THINK_GOALSLOT under the same lock */
    char goalslot[1024];

    /* step 5: the top active goal's own text, refreshed
       with the goal slot - the brain's day plan names
       the standing goal, and it reads the words here
       (THINK_TOPGOAL) rather than parsing the slot's
       rendering */
    char goaltop[512];

    /* layer 7: the rendered self block, written by the
       worker after every load, review and consolidation,
       read by the brain through THINK_SELFBLOCK under
       the same lock */
    char selfblock[2048];

    /* layer 7: set when a droom window has opened and
       its consolidation has not run yet; the worker
       consumes it on a later wake, so a droom that opens
       while the balance gate is shut still consolidates
       when it can (the remainder rule of section 4.5) */
    BOOL consolidationpending;

    /* a completed conversation turn awaiting its think
       work (classification, then a reflection). One slot:
       a newer turn replaces an unstarted older one. */
    BOOL turnpending;
    /* set by THINK_CONVERSATIONEND on the main thread;
       the worker consumes it and resets the
       per-conversation counters it owns */
    BOOL conversationendpending;
    char turnuser[2048];
    char turnname[128];

    /* counters, owned by the worker thread (persisted in
       the "thinkstate" state row; the main thread only
       reads them under lock for nothing - it never does) */
    long long windowstart;    /* the hourly window's anchor */
    long long windowtokens;
    long long conversationtokens;
    long long lastturnat;     /* for the conversation gap */
    long long nightkey;       /* the droom night's date key */
    long long nighttokens;
    long long nightthoughts;  /* thoughts stored this droom */
    long long lastreflectedid;
    long long thoughtcount;
    /* layer 5: the review's progress markers - thoughts
       stored since the last review, and the newest
       thought the last review read */
    long long thoughtssincereview;
    long long lastreviewedid;
    long long lastidleat;
    BOOL indroom;
    BOOL droomlogged;
    BOOL budgetlogged;
    BOOL nightlogged;
    BOOL balancecutlogged;
    int thinkseq;             /* requestid uniqueness */

    /* praise/criticism outcomes, posted by the worker
       under lock and drained by the brain's main thread,
       which owns the EMOTION struct */
    int pendingpraise;
    int pendingcriticism;
    /* layer 5: the review's appraisal outcomes, posted
       and drained the same way (THINK_DRAINGOALEVENTS) */
    int pendingfrustrations;
    int pendinginsights;
    int pendinggoalsdone;
    /* step 4: a promise the clone made in a delivered
       reply, posted by the brain (THINK_PROMISE) and
       consumed by the worker like a turn job: the worker
       stores the plan thought that records the words and
       raises the promise goal from it (design v2 section
       6.2). One slot: a newer promise replaces an
       unrecorded older one, as with turns. */
    BOOL promisepending;
    char promisewitness[128];
    char promisesentence[512];
    /* step 4: the review closed a promise unkept - the
       disappointment appraisal of section 3.3's goals
       source, drained with the other goal events */
    int pendingpromisebroken;
} THINK;

/* Create the loop. Nothing runs until THINK_START; the
 * worker's own CORTEX is built from the same Cortex
 * address and key as the brain's, with the think model
 * (thinkmodel, or the llmmodel when that is unset -
 * decision 6) and the per-thought output cap. The brain
 * passes its config copies as plain values, the way the
 * other modules are created. Returns NULL when the
 * Cortex route is not live - there is then nothing to
 * think with. */
THINK *THINK_CREATE(const char *cortexbaseurl, const char *cortexapikey,
                    const char *model, const char *embedmodel,
                    const char *llmroute, int tickseconds, int idleseconds,
                    int budgetperhour, int maxperconversation, int maxtokens,
                    int nightbudget, int droomstart, int droomminutes,
                    MEMORY *memory, METERING *metering, long long cloneid,
                    const char *clonename, int worldid,
                    const char *biographypath);

/* Load the persisted counters and start the worker
 * thread. The counters live in the encrypted "thinkstate"
 * state row, so a restart keeps the budgets honest. */
void THINK_START(THINK *v);

/* The brain's per-tick weather report: who is present,
 * whether a conversation is live, whether a reply is
 * being generated, and the current inner state (the
 * rendered invars lines plus the snapshot a stored
 * thought will carry). Layer 5 adds the present peers'
 * names, for the review's opportunity test. Step 5 adds
 * the resident weather: the tier (THINK_TIER_*), a
 * drive that crossed its level (its name and level;
 * NULL/empty when none crossed) and the day plan's
 * rendered text (NULL/empty until a plan stands). Cheap
 * and lock-held briefly; the worker's timed wake is the
 * cadence, so this never signals. */
void THINK_WEATHER(THINK *v, BOOL peerpresent, BOOL inconversation,
                   BOOL replybusy, const char *emotionline,
                   const char *bodyline, const char *presentnames,
                   const MEMORYSNAPSHOT *snapshot, int sleeptier,
                   const char *drivewish, int drivelevel,
                   const char *plantext);

/* The top active goal's own text (step 5), as the
 * worker last refreshed it beside the goal slot. Copied
 * out under lock; empty when no goal is active. The
 * brain's day plan names the standing goal from here. */
void THINK_TOPGOAL(THINK *v, char *buffer, int size);

/* The prompt's goal slot as the worker last rendered it
 * (the top active goals by priority, goals module).
 * Copied out under lock; empty when no goal is active
 * or the goal layer is off. */
void THINK_GOALSLOT(THINK *v, char *buffer, int size);

/* The prompt's self block as the worker last rendered it
 * (the self-profile, the salient traits and the two
 * narrative volumes' newest lines, self module). Copied
 * out under lock; empty when the self has nothing to say
 * yet or the self layer is off. */
void THINK_SELFBLOCK(THINK *v, char *buffer, int size);

/* Drain the review's appraisal outcomes the worker
 * posted: frustrations (a goal blocked for the third
 * time), insights (a new connection found), goals
 * achieved, and - step 4 - promises the review closed
 * unkept. The brain fires the emotion appraisals on
 * its main thread, as with praise and criticism. */
void THINK_DRAINGOALEVENTS(THINK *v, int *frustrations, int *insights,
                           int *goalsdone, int *promisesbroken);

/* A promise the clone made in a delivered reply (step 4,
 * design v2 section 6.2): hand the witness and the
 * promise sentence to the loop, which records it as a
 * promise goal through its own plan thought. The words
 * were already spoken and metered as a reply; recording
 * them is bookkeeping of his own act, not a new outward
 * act, so it passes no decide gate - the gate judged the
 * speaking, before the words existed. Wakes the worker
 * at once, like a completed turn. */
void THINK_PROMISE(THINK *v, const char *witnessname,
                   const char *sentence);

/* A conversation turn completed and its reply was
 * delivered: hand the exchange to the loop (the praise/
 * criticism classification and an in-conversation
 * reflection, section 2.6's richer cadence). Wakes the
 * worker at once - in conversation it thinks more often
 * than the idle tick. */
void THINK_TURNCOMPLETED(THINK *v, const char *username,
                         const char *usertext);

/* A human is speaking / a new final transcript landed:
 * abandon any thought in flight. The thought is not
 * stored and not metered; the reply path has the floor. */
void THINK_ABORT(THINK *v);

/* The conversation ended (the visitor left): the
 * per-conversation think cap resets with it. */
void THINK_CONVERSATIONEND(THINK *v);

/* Drain the praise/criticism outcomes the worker posted.
 * Returns the counts since the last drain; the caller
 * (the brain's main thread) fires the appraisal events. */
void THINK_DRAINAPPRAISALS(THINK *v, int *praise, int *criticism);

void THINK_DESTROY(THINK *v);
