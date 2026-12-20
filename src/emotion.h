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
 * emotion - the clone's emotion system (v2 layer 2, design
 * v2 section 3): the taxonomy as data, the emotion state,
 * rule-based appraisal, and the dynamics.
 *
 * The taxonomy is Plutchik's eight main emotions, each with
 * sub-emotions, each sub-emotion with nuances - the design's
 * table, held here as data (section 3.1). The state is a
 * handful of active nuance entries with intensities 0-100;
 * the sub and main levels are read off the taxonomy, and
 * valence (-100..100) and arousal (0..100) are computed from
 * the active entries. What has decayed out of the entries
 * settles into mood: a slow per-main-emotion residue with a
 * half-life of hours, decaying toward the persona baseline
 * (all zero in this layer - the life material that would
 * give the clone a baseline of its own arrives with the
 * later layers).
 *
 * Emotions are never chosen by the LLM. They are appraised
 * by the rules of section 3.3 from events (someone arrives,
 * someone leaves after a real visit, the clone is spoken
 * to, its speech is cut off, a conflict-shaped shout), from
 * the body state (EMOTION_BODYFEEL), and - in later layers -
 * from thoughts and goals, whose appraisal entry points
 * (praise, criticism) exist here already. The state itself
 * is only ever updated by these rules, so the clone's
 * feelings have continuity and causes that can be
 * inspected: every appraisal is logged with its reason.
 *
 * The emotion line rendered for the prompt (EMOTION_INVARS)
 * tells the LLM the weather, never orders it to perform it
 * (section 3.5). Persistence is the caller's work: the
 * serialised forms are the payloads of the state table's
 * emotionstate and mood rows (datamodel section 4.7).
 */

#define EMOTION_MAXENTRIES 8

/* The appraisal events of design section 3.3 that this
   layer wires to the conversation. PRAISE and CRITICISM
   are named events there too; their deltas live in
   EMOTION_APPRAISE, but no free-text detector is wired to
   them in this layer - the design gives the detection to
   the thought loop's proposals (section 3.3), which is a
   later layer. CONFLICT is the one text signal that needs
   no words at all: a sustained all-caps shout is
   conflict-shaped by its form alone. */
#define EMOTION_EVENT_ARRIVED 1        /* someone arrives */
#define EMOTION_EVENT_ARRIVEDKNOWN 2   /* someone he knows arrives */
#define EMOTION_EVENT_LEFTAFTERVISIT 3 /* someone leaves after a real conversation */
#define EMOTION_EVENT_ADDRESSED 4      /* a final text was spoken to the clone */
#define EMOTION_EVENT_INTERRUPTED 5   /* his speech was cut off (barge-in) */
#define EMOTION_EVENT_CONFLICT 6       /* a shouting-shaped text (form, not words) */
#define EMOTION_EVENT_PRAISE 7         /* named in the design; not wired to text here */
#define EMOTION_EVENT_CRITICISM 8      /* named in the design; not wired to text here */

typedef struct {
    /* the active entries: taxonomy nuance index (-1 =
       free slot), intensity 0..100, and the unix time the
       entry was first raised */
    int nuance[EMOTION_MAXENTRIES];
    double intensity[EMOTION_MAXENTRIES];
    long long since[EMOTION_MAXENTRIES];
    int count;
    double mood[8];     /* per-main residue, design section 3.4 */
    double baseline[8]; /* the baseline the mood decays toward */
    int painband;       /* the body's last pain band (0/1), so a
                           pain crossing appraises once, not per tick */
} EMOTION;

EMOTION *EMOTION_CREATE(void);
void EMOTION_DESTROY(EMOTION *v);

/* The taxonomy as data: counts, and per-nuance lookups.
   Names are the design's own words (section 3.1). */
int EMOTION_MAINCOUNT(void);
int EMOTION_SUBCOUNT(void);
int EMOTION_NUANCECOUNT(void);
int EMOTION_NUANCEFIND(const char *name); /* index, or -1 */
const char *EMOTION_NUANCENAME(int nuance);
const char *EMOTION_NUANCESUBNAME(int nuance);
const char *EMOTION_NUANCEMAINNAME(int nuance);

/* Raise one nuance by delta, with the saturation of
   section 3.4 (the tenth compliment does not stack to
   ecstasy). The reason is logged with the appraisal, so a
   feeling's cause can always be read back. This is the
   primitive every appraisal - and every later layer -
   goes through. */
void EMOTION_RAISE(EMOTION *v, const char *nuance, double delta, const char *reason);

/* Appraise one named event (the EMOTION_EVENT_* values):
   the event-to-emotion deltas of section 3.3, applied
   through EMOTION_RAISE. The reason names the concrete
   cause ("participant 2 arrived") for the log. */
void EMOTION_APPRAISE(EMOTION *v, int event, const char *reason);

/* The body's appraisal of section 3.3, second source: pain
   crossing into the high band appraises as startle; deep
   fatigue (low energy or high sleepneed) slowly raises
   boredom and irritation; warmth and comfort slowly feed
   contentment. Called per tick with the body's values and
   the elapsed seconds; the drips are quiet (no per-tick
   logging). */
void EMOTION_BODYFEEL(EMOTION *v, double pain, double energy, double sleepneed,
                      double comfort, double warmth, double seconds);

/* Advance the dynamics by elapsed seconds: nuances decay
   with a half-life of minutes, a share of what decays
   settles into mood, and mood decays toward the baseline
   with a half-life of hours (section 3.4). */
void EMOTION_TICK(EMOTION *v, double seconds);

/* A night's sleep resets the mood most of the way to
   baseline (design v2 sections 3.4 and 4.5 step 6):
   every main's residue moves three quarters toward its
   baseline at once. The live feelings are not touched -
   they decay on their own clock. Applied by the brain
   at the wake, as the resident layer's share of
   consolidation's step 6 (the drives' partial reset
   rides beside it in the schedule module). */
void EMOTION_SLEEPRESET(EMOTION *v);

/* The two summary numbers of section 3.2, computed from
   the active entries (mood counted at half weight). */
int EMOTION_VALENCE(EMOTION *v);
int EMOTION_AROUSAL(EMOTION *v);

/* The strongest active entry and the strongest mood main,
   for the caller's log lines. FALSE when there is none. */
BOOL EMOTION_STRONGEST(EMOTION *v, char *nuancename, int namesize, int *intensity);
BOOL EMOTION_MOODSTRONGEST(EMOTION *v, char *mainname, int namesize, int *intensity);

/* The emotion invars line (design section 4.4): the
   strongest feeling in words, a named blend when two
   mains stand high together (love, awe, guilt - section
   3.1), and the mood underneath. */
void EMOTION_INVARS(EMOTION *v, char *buffer, int size);

/* The serialised forms for the state table (datamodel
   section 4.7): the emotionstate payload (active entries:
   nuance, intensity, since when) and the mood payload
   (the per-main residue and the baseline). Deserialising
   returns the stored save time (unix seconds) so the
   caller can tick the time that passed while the process
   was off; 0 when the payload does not parse. */
BOOL EMOTION_SERIALISESTATE(EMOTION *v, char *buffer, int size);
BOOL EMOTION_SERIALISEMOOD(EMOTION *v, char *buffer, int size);
long long EMOTION_DESERIALISESTATE(EMOTION *v, const char *json);
long long EMOTION_DESERIALISEMOOD(EMOTION *v, const char *json);
