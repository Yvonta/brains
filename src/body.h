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
 * body - the clone's body state (v2 layer 2, design v2
 * section 7.3): the clone's own entity, always present,
 * its properties updated by consequences, activity and
 * time.
 *
 * The seven properties and their ranges are the design's
 * table. Their dynamics follow the directions the design
 * states: energy drains with activity and hours awake and
 * sleepneed builds while awake, both shaped by a circadian
 * curve (the brain article's section 9: energy rising and
 * falling on a roughly daily curve, tiredness earned by
 * activity); pain and tension decay; warmth drifts back to
 * neutral; comfort follows pain, tension and sleepneed;
 * socialsaturation builds in company and drains alone.
 * Restoration - rest and sleep - belonged to the
 * schedule and resident-life layers when this module
 * landed; v1 step 5 added it as BODY_SLEEPTICK, which
 * the brain's tick calls while the resident tier is
 * sleeping. In the awake tick energy only drains and
 * sleepneed only builds, slowly, at day scale.
 *
 * The body is rendered into the prompt as one invars line
 * (BODY_INVARS, design section 4.4), feeds the emotion
 * appraisal (design section 3.3, second source - the brain
 * passes the values to EMOTION_BODYFEEL), and persists in
 * the state table's bodystate row (datamodel section 4.7);
 * the serialised form is that row's payload.
 */

typedef struct {
    double energy;           /* 0..100: drains with activity and hours awake */
    double sleepneed;        /* 0..100: builds while awake */
    double warmth;           /* -50..50: cold..hot */
    double comfort;          /* 0..100: follows pain, tension, sleepneed */
    double pain;             /* 0..100: consequence events (a later layer); decays */
    double tension;          /* 0..100: surprises, conflict, pain; decays in calm */
    double socialsaturation; /* 0..100: builds in company, drains alone */
} BODY;

BODY *BODY_CREATE(void);
void BODY_DESTROY(BODY *v);

/* Advance the body by elapsed seconds. incompany is the
   social fact of the moment (someone else is present);
   localhour (0..23) shapes the circadian curve that
   modulates the energy drain and the sleepneed build. */
void BODY_TICK(BODY *v, double seconds, BOOL incompany, int localhour);

/* Advance the body by elapsed seconds of SLEEP (v1
   step 5, design v2 sections 7.3 and 4.5): the recovery
   path the awake tick does not have. Energy is restored
   and sleepneed falls, both at night scale - a full
   night's sleep restores a day - while pain, tension
   and warmth keep their awake decays and comfort
   settles toward what rest leaves of it. The brain's
   tick calls this while the resident tier is sleeping,
   and its load path settles time the process spent off
   asleep through it too. */
void BODY_SLEEPTICK(BODY *v, double seconds);

/* Event entry points: surprises and conflict raise
   tension (section 7.3); pain is raised by consequence
   events, which belong to the world-model layer - the
   entry point exists here so that layer lands on it, and
   nothing in this layer calls it. Warmth and comfort are
   the world-model layer's other two landing points (a hot
   drink held, section 7.2), added when that layer landed.
   All four log their cause. */
void BODY_TENSIONADD(BODY *v, double delta, const char *reason);
void BODY_PAINADD(BODY *v, double delta, const char *reason);
void BODY_WARMTHADD(BODY *v, double delta, const char *reason);
void BODY_COMFORTADD(BODY *v, double delta, const char *reason);

/* The body invars line (design section 4.4): the lead
   clause is always how rested he is; the two most notable
   other facts of the moment follow. */
void BODY_INVARS(BODY *v, char *buffer, int size);

/* The serialised form for the state table's bodystate
   row. Deserialising returns the stored save time (unix
   seconds) so the caller can tick the time that passed
   while the process was off; 0 when the payload does not
   parse. */
BOOL BODY_SERIALISE(BODY *v, char *buffer, int size);
long long BODY_DESERIALISE(BODY *v, const char *json);
