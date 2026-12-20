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
 * schedule - resident routines, sleep tiers, events (v1
 * design section 13.1's module for v1 step 5, extended
 * by design v2 section 12 item 9): the day rhythm of a
 * resident clone.
 *
 * The tiers are v1 section 9.1's: awake (connected,
 * social/responsive per autonomy), dozing (connected,
 * silent, at his rest place; no transcripts are taken
 * up and no thinking happens until a visitor enters or
 * his name is spoken), sleeping (the night: in the
 * design's first form disconnected and absent; in this
 * build the steward's other named choice - shown
 * resting, connected, sitting at his rest place, taking
 * nothing up, woken by the schedule or by a visitor
 * entering the world; the build log states the boundary
 * plainly), and the wind-down the evening brings before
 * it (return home, autonomy drops to silent, section
 * 6.4's night modifier). The paused tier of section 9.1
 * is a steward/credits/consent stop, which the existing
 * wind-down and refusal paths already are; it is not a
 * state this module adds.
 *
 * The rhythm's numbers - when the night starts, how
 * long it lasts, how long the wind-down is, how long an
 * empty world stands before he dozes - are consolidated
 * decision 19's open question (the wake/sleep numbers
 * were never decided), so they are configuration here
 * with human defaults, exactly as the droom's window is
 * configuration in the think loop. The sleep window is
 * expected to contain the droom window: consolidation
 * is the sleeping tier's work (section 4.5), and the
 * think loop's droom keeps its own keys.
 *
 * The drives are design v2 section 2.4's: four slow
 * variables beside the body state - social (quieted by
 * company), curiosity (quieted by learning something
 * new), rest (quieted by rest and sleep - it mirrors the
 * body's sleepneed, which is the same pressure in the
 * body's own terms), completion (quieted by finishing
 * an open thread or goal step). A drive crossing its
 * threshold raises a wish candidate in the think loop;
 * the crossing is reported here, the wish is the think
 * loop's to raise. The design gives the drives and their
 * quietings, not their rates: the numbers below are this
 * layer's named choices, at day scale like the body's.
 * The drives are RAM state, baselined at every start -
 * what persists of the resident life is the tier, the
 * place and the day plan (the brain's state rows); a
 * drive is a weather, not a record.
 *
 * Placement (section 9.1): his rest place is his spawn
 * - the home the welcome names. Movement is intent on
 * the built Axon's wire: intent is steering (input and
 * heading), Axon integrates it authoritatively at its
 * walk speed, and Axon's nearby updates never include
 * the receiver - so the clone's own place between
 * updates is a dead-reckoned estimate, integrated here
 * from the intents he sends at Axon's walk speed. It is
 * an estimate: Axon's collisions and personal space can
 * shift him, and the world model's wire word about him
 * (which never comes today) would replace it. The brain
 * sends the intents and keeps the world model's self
 * entity at the estimate.
 */

#define SCHEDULE_TIER_AWAKE 0
#define SCHEDULE_TIER_DOZING 1
#define SCHEDULE_TIER_WINDDOWN 2
#define SCHEDULE_TIER_SLEEPING 3

/* The drives of design v2 section 2.4, by index. */
#define SCHEDULE_DRIVE_SOCIAL 0
#define SCHEDULE_DRIVE_CURIOSITY 1
#define SCHEDULE_DRIVE_REST 2
#define SCHEDULE_DRIVE_COMPLETION 3
#define SCHEDULE_DRIVECOUNT 4

/* Where a walk is headed: back to the rest place, or
   out to a place the day proposes (the living room of
   design v2 section 10's morning). */
#define SCHEDULE_WALK_NONE 0
#define SCHEDULE_WALK_REST 1
#define SCHEDULE_WALK_VISIT 2

typedef struct {
    /* the rhythm's numbers, from the config */
    int sleepstart;        /* minutes after midnight, local */
    int sleepminutes;      /* the night's length */
    int winddownminutes;   /* the evening wind-down before it */
    int dozeafterseconds;  /* an empty world standing this long dozes */
    int wishlevel;         /* a drive at or over this raises a wish */

    int tier;              /* SCHEDULE_TIER_* */
    double tierat;         /* monotonic seconds: when the tier began */
    double emptyat;        /* monotonic seconds: when the world last
                              emptied (0 while anyone is present) */

    double drives[SCHEDULE_DRIVECOUNT];
    BOOL drivearmed[SCHEDULE_DRIVECOUNT]; /* a crossing may fire */

    /* placement: the rest place and the dead-reckoned
       estimate of his own position */
    double homex;
    double homez;
    double estx;
    double estz;
    BOOL hasplace;
    BOOL walking;
    double targetx;
    double targetz;
    int targetkind;        /* SCHEDULE_WALK_* */
} SCHEDULE;

SCHEDULE *SCHEDULE_CREATE(int sleepstart, int sleepminutes,
                          int winddownminutes, int dozeafterseconds,
                          int wishlevel);
void SCHEDULE_DESTROY(SCHEDULE *v);

/* The tier's name, for the log: existence signals only,
   as everywhere in the inner life. */
const char *SCHEDULE_TIERNAME(int tier);

/* The window questions, in minutes after midnight
   (0..1439), handling a window that runs past midnight:
   is the night open, is the wind-down open. */
BOOL SCHEDULE_INSLEEP(SCHEDULE *v, int minutes);
BOOL SCHEDULE_INWINDDOWN(SCHEDULE *v, int minutes);

/* Set the tier and stamp when it began. The brain owns
   the transitions and their log lines; this is the
   bookkeeping they share. */
void SCHEDULE_SETTIER(SCHEDULE *v, int tier, double now);

/* Advance the drives by elapsed seconds. incompany is
   the presence fact of the moment; hasgoal says an
   active goal stands open; sleepneed is the body's own
   number, which the rest drive mirrors. Returns the
   index of a drive that crossed the wish level upward
   this tick (a wish candidate is due), or -1. A drive
   re-arms only after it falls a margin below the level,
   so one crossing raises one candidate, not a stream. */
int SCHEDULE_DRIVETICK(SCHEDULE *v, double seconds, BOOL incompany,
                       BOOL hasgoal, double sleepneed);

/* One drive's current level (0..100). */
double SCHEDULE_DRIVELEVEL(SCHEDULE *v, int drive);
const char *SCHEDULE_DRIVENAME(int drive);

/* Quiet one drive by an amount: learning quiets
   curiosity, a finished goal quiets completion (section
   2.4's quietings, applied by the brain at the events). */
void SCHEDULE_DRIVEQUIET(SCHEDULE *v, int drive, double amount);

/* The partial reset of section 4.5 step 6, applied by
   the brain at the wake: the drives that sleep leaves
   half-settled. The rest drive is not touched - it
   mirrors sleepneed, which the sleep itself settled. */
void SCHEDULE_DRIVESRESET(SCHEDULE *v);

/* Placement: the welcome's spawn is his rest place and
   his first known position. */
void SCHEDULE_SEEDHOME(SCHEDULE *v, double x, double z);
BOOL SCHEDULE_ATHOME(SCHEDULE *v);

/* Start a walk to a point (the rest place, or a place
   the day proposes). Returns FALSE when he is already
   there - no walk, no intent. One walk at a time: a new
   target replaces the old. */
BOOL SCHEDULE_WALKTO(SCHEDULE *v, double x, double z, int kind);
void SCHEDULE_STOPWALK(SCHEDULE *v);

/* Advance the walk by elapsed seconds: fills *heading
   (Axon's convention, the brain's face-speaker formula)
   and sets *moving while the walk goes on; returns TRUE
   on the step that arrives. The estimate advances at
   Axon's walk speed toward the target and stops inside
   the arrival tolerance - Axon's own integration is the
   truth it approximates. */
BOOL SCHEDULE_WALKSTEP(SCHEDULE *v, double seconds, double *heading,
                       BOOL *moving);

/* The serialised form for the state table's
   residentstate row: the tier and the estimate, so a
   restart recovers where the day stood. Deserialising
   returns the stored save time (unix seconds) so the
   caller can settle the time that passed while the
   process was off; 0 when the payload does not parse. */
BOOL SCHEDULE_SERIALISE(SCHEDULE *v, char *buffer, int size);
long long SCHEDULE_DESERIALISE(SCHEDULE *v, const char *json);
