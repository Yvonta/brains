#pragma once

#include <stdint.h>

#include "commons.h"

/*
 * floor - arbitration and autonomy (v1 step 4, design
 * section 15 step 4, resting on sections 4.2, 6.1, 6.3
 * and 6.4): who holds the floor, who a text was addressed
 * to, and the one decide gate every outward act passes.
 *
 * The floor (section 6.3): one floor-holder per
 * conversation. This module tracks the holder from the
 * two signals the built Axon actually sends - the
 * speaking-state packages (type 10: a human's voice
 * activity, a clone's synthesised utterance) and the
 * typed turns themselves (a chat whose endstream has not
 * landed is a turn in progress). Axon relays speaking
 * state; it never arbitrates - the arbitration is here,
 * between the Brains processes, exactly as designed.
 *
 * The decide step (section 4.2): every outward act - a
 * reply to a human, clone-to-clone chatter - passes
 * FLOOR_DECIDE, which gathers the checks the earlier
 * steps made ad hoc (the memory gate of step 3, canspeak,
 * the llmroute gate of step 2, the zero-balance wind-down
 * of section 11.4) behind one gate, in the order that
 * preserves their behaviour, and adds this step's own:
 * addressing (section 6.1: in a group, answer the person
 * who addressed the clone; an exchange between two others
 * is listened to and remembered, not answered), the floor
 * (never start while another human holds it - wait;
 * a human's act takes precedence over a clone's floor,
 * the barge-in principle of section 6.2), the autonomy
 * level (section 6.4), and for chatter the room, the
 * exchange bound and the hourly budget (section 6.3).
 *
 * Autonomy and the world rules (section 6.4, decision
 * 53): the autonomy level is a rule of the world (the
 * worlds.rules cloneautonomy), enforced by Brains, never
 * by Axon. No channel carries a world's rules to Brains
 * today - the API's clone record carries none, Axon sends
 * none, and where the law book lives as data is still an
 * open question (decision 53). The gate therefore consults
 * a rules snapshot whose only source is this clone's own
 * configuration (the cloneautonomy key and the chatter
 * numbers), with the design's decided defaults: responsive
 * generally. The moment a rules channel exists, the
 * snapshot is filled from it and the gate's behaviour
 * follows the world; until then behaviour is the default,
 * and the build log says so plainly.
 *
 * Clone-to-clone chatter (section 6.3, decided
 * 2026-12-14: on, with a small hourly budget, living room
 * only): bounded exchanges - at most chattermaxexchange
 * turns with one clone, then a cooldown - inside a hard
 * hourly cap of chatterbudgetperhour turns. The budget is
 * kept in RAM: a restart starts a fresh hour (the spend
 * itself stays bounded by the metering and the maintainer
 * balance, which are persistent; the build log notes
 * this). Chatter is the first cut when the balance runs
 * out. Clones never initiate in this step: an exchange is
 * seeded by a text addressed to a clone, and initiation -
 * starting a conversation nobody asked for - belongs to
 * resident life (step 5), under the autonomy levels this
 * gate already consults.
 *
 * Privacy (decision 1, as everywhere in the inner life):
 * the log carries verdicts, reasons, participant numbers
 * and counts only - never a text this module read to
 * judge its addressing.
 */

#define FLOOR_MAXPEERS 64
#define FLOOR_NAMEMAX 128

/* The acts that pass the gate. FLOORACT_PROPOSAL is the
   design's third act - carrying out a proposal of the
   clone's own. Step 4's one carried-out proposal (a
   biography export, decision 12) keeps its own stricter
   gate inside the review step and never travels as a
   brain-carried act. Step 5 adds the brain-carried one:
   a resident movement proposal (the morning drift of
   design v2 section 10) is judged by the gate on the
   facts that bind initiative - the autonomy level
   (initiation belongs to social and resident; section
   6.4) and the wind-down (a clone at a known zero
   balance rests, it does not go visiting). There is no
   target and no text: the caller passes 0 and NULL. */
#define FLOORACT_REPLY 1
#define FLOORACT_CHATTER 2
#define FLOORACT_PROPOSAL 3

/* The gate's verdicts. ALLOW: the act may start, on the
   outcome's route. GRACE: the act becomes the one
   graceful line of the wind-down (the caller sends it and
   remembers). WAIT: not now - the floor is another
   human's; the caller leaves the turn unanswered and
   asks again on a later tick. SKIP: settled, do not act,
   and the turn does not enter the conversation (the
   step-3 memory gate and the quiet wind-down keep their
   exact step-3 shape). LISTEN: settled, do not speak -
   but the turn was heard and is remembered (history,
   visit, person), as section 6.1 prescribes for exchanges
   that are not the clone's. */
#define FLOOR_ALLOW 1
#define FLOOR_GRACE 2
#define FLOOR_WAIT 3
#define FLOOR_SKIP 4
#define FLOOR_LISTEN 5

/* The answer routes of steps 1-2, classified by the gate
   from the caller's facts so the caller's branches key on
   one outcome: the canned sentence (no Cortex client),
   the fallback sentence (a configured route this build
   does not speak), or the real generation. */
#define FLOORROUTE_NONE 0
#define FLOORROUTE_CANNED 1
#define FLOORROUTE_FALLBACK 2
#define FLOORROUTE_LLM 3

/* The facts of the moment the gate cannot see itself,
   gathered by the brain per call: the step-3 memory gate,
   the speak permission of the welcome, the known balance
   and the wind-down's state, which answer route is live,
   and where the clone and the target stand (the world
   model's word: same room, and that room a living room). */
typedef struct {
    BOOL memoryblocked;   /* memorykey set but memory not ready */
    BOOL canspeak;        /* the welcome's speak permission */
    BOOL balanceknown;    /* the balance figure is a real one */
    long long balance;    /* the maintainer balance, credits */
    BOOL gracesent;       /* the graceful line already went out */
    BOOL cortexlive;      /* a Cortex client exists (route llm) */
    BOOL usefallback;     /* a configured route is not built */
    BOOL sameroom;        /* clone and target in the same room */
    BOOL inlivingroom;    /* that room is a living room */
} FLOORFACTS;

/* One verdict: the verdict, the route an ALLOW/GRACE act
   takes, and a short reason word for the log (never a
   text, never a name). */
typedef struct {
    int verdict;
    int route;
    char reason[32];
} FLOOROUTCOME;

typedef struct {
    char clonename[FLOOR_NAMEMAX];
    /* the rules snapshot (see the header comment): the
       autonomy level and the chatter numbers, today from
       the clone's configuration alone */
    char autonomy[16];
    int chatterbudgetperhour;
    int chattermaxexchange;
    int chattercooldownseconds;
    int turntimeoutseconds;
    uint32_t self;        /* the clone's own participant id */
    /* who is here, learned from presence: the addressing
       rules read names and kinds from this table, and
       nobody else counts as known */
    uint32_t peerid[FLOOR_MAXPEERS];
    char peertype[FLOOR_MAXPEERS][16];
    char peername[FLOOR_MAXPEERS][FLOOR_NAMEMAX];
    BOOL peerpresent[FLOOR_MAXPEERS];
    BOOL peerspeaking[FLOOR_MAXPEERS];
    double speakingat[FLOOR_MAXPEERS];
    BOOL peerturnopen[FLOOR_MAXPEERS];
    double turnopenedat[FLOOR_MAXPEERS];
    int peercount;
    BOOL selfspeaking;    /* the clone's own utterance in flight */
    /* the current conversation partner: the participant
       of the last act this clone took (section 6.1's
       "who the conversation is with"). The partner's name
       is kept beside the id: a participant who leaves and
       rejoins arrives under a NEW participant id, and the
       conversation is with the person, not the wire id -
       a same-named join while no partner stands rebinds
       the partnership to the new id. */
    uint32_t partner;
    char partnername[FLOOR_NAMEMAX];
    /* clone-to-clone chatter (section 6.3): the hourly
       window and its spent turns, the open exchange and
       its turns, and the cooldown an exhausted exchange
       or budget leaves behind */
    double chatterwindowstart; /* monotonic seconds; 0 = unset */
    int chatterturns;
    uint32_t exchangepeer;
    int exchangeturns;
    uint32_t cooldownpeer;
    double cooldownuntil;      /* monotonic seconds */
} FLOOR;

/* Create the module with the clone's name (the addressing
 * rules match it) and the rules snapshot. The autonomy
 * word is kept as given; an unknown word behaves as the
 * decided default, responsive. The numbers are the
 * section 6.3 bounds: the hourly chatter budget, the
 * exchange bound, its cooldown, and the world-rule turn
 * timeout of section 6.1 (0 = no rule, no timeout). */
FLOOR *FLOOR_CREATE(const char *clonename, const char *autonomy,
                    int chatterbudgetperhour, int chattermaxexchange,
                    int chattercooldownseconds, int turntimeoutseconds);
void FLOOR_DESTROY(FLOOR *v);

/* The clone's own participant id and name, from the
 * welcome (the name feeds the addressing rules). */
void FLOOR_SETSELF(FLOOR *v, uint32_t participant, const char *name);

/* Step 5: the autonomy level moves with the day - the
 * wind-down drops it to silent (section 6.4's night
 * modifier: night -> silent), the wake restores the
 * configured word. The snapshot's other numbers never
 * move; the level is the one rule the schedule itself
 * carries. */
void FLOOR_SETAUTONOMY(FLOOR *v, const char *autonomy);

/* Whether a text speaks the clone's name (any word of
 * it, the addressing rules' mention test): the dozing
 * tier's wake-by-name of section 9.1 asks exactly this -
 * the fuller FLOOR_ADDRESSED would also wake him for a
 * text the conversation's shape merely points at him,
 * which is not his name being spoken. */
BOOL FLOOR_NAMEMENTIONED(FLOOR *v, const char *text);

/* Presence, as the brain sees it: a participant joined
 * (with the type and name the presence package carried)
 * or left. A leave clears every trace - floor claims,
 * exchange, cooldown, partnership. */
void FLOOR_NOTEJOIN(FLOOR *v, uint32_t participant, const char *type,
                    const char *name);
void FLOOR_NOTELEFT(FLOOR *v, uint32_t participant);

/* One speaking-state package: a participant started or
 * stopped speaking (voice activity for a human, a
 * synthesised utterance for a clone). */
void FLOOR_SPEAKING(FLOOR *v, uint32_t participant, BOOL speaking,
                    double now);

/* A typed turn opened (a chat whose endstream has not
 * landed) or closed (its endstream, or the turn taken).
 * The clone's own turns do not pass through here - his
 * acts are FLOOR_NOTETURN. */
void FLOOR_TURNOPEN(FLOOR *v, uint32_t participant, double now);
void FLOOR_TURNCLOSE(FLOOR *v, uint32_t participant);

/* The clone's own utterance started (his first sentence
 * went out) or ended (his endstream, or a barge-in cut
 * it): while it runs he holds the floor himself. */
void FLOOR_OWNSTART(FLOOR *v, double now);
void FLOOR_OWNEND(FLOOR *v);

/* Time passing: the world-rule turn timeout (section
 * 6.1), when the snapshot carries one, releases a turn
 * held open past it. Called from the brain's tick. */
void FLOOR_TICK(FLOOR *v, double now);

/* The current floor holder among the other participants,
 * or 0 when the floor is free (or the clone's own).
 * Speaking beats an open typed turn; among speakers the
 * latest start holds it (they took it), among open turns
 * the earliest (they were first). An unknown kind counts
 * as human - the conservative side, a human always wins. */
uint32_t FLOOR_HOLDER(FLOOR *v, BOOL *holderishuman);

/* Whether a text was addressed to this clone (section
 * 6.1's addressing): his name is mentioned - any word of
 * it, so "Karel" finds "Kloon Karel" - or, for a human
 * speaker, no other known participant is named and the
 * conversation's shape points at him: he is the only
 * known human's counterpart, or the speaker is his
 * current partner. A text naming another known present
 * participant and not him is for that other. A clone's
 * text counts only by the name rule - clones address each
 * other by name or not at all. Pure judgement of the
 * words; nothing is logged here. */
BOOL FLOOR_ADDRESSED(FLOOR *v, uint32_t speaker, BOOL speakerishuman,
                     const char *text);

/* The decide gate (section 4.2): judge one act by one
 * target, with the caller's facts of the moment. Fills
 * the outcome (verdict, route, reason word) and returns
 * the verdict. Side effects are the exchange bookkeeping
 * of a terminal chatter verdict: an exchange or budget
 * found exhausted closes into its cooldown here, so the
 * next text meets the cooldown and not the same verdict
 * twice. */
int FLOOR_DECIDE(FLOOR *v, int act, uint32_t target, BOOL targetishuman,
                 const char *text, const FLOORFACTS *facts, double now,
                 FLOOROUTCOME *outcome);

/* An addressed clone text landed: count it as a turn of
 * the open exchange with that clone (opening the exchange
 * when none is open with him and no cooldown stands).
 * FLOOR_DECIDE calls this itself once a chatter text has
 * passed the addressing and cooldown checks, so the
 * exchange bound prices the text that arrived too. */
void FLOOR_EXCHANGENOTE(FLOOR *v, uint32_t peer, double now);

/* An act passed the gate and started: record it. The
 * partner follows the act; a chatter act charges the
 * hourly budget and the exchange; a human's reply closes
 * an open clone exchange (a visitor joining is answered
 * first - the clones' exchange yields, without a
 * cooldown: it was interrupted, not exhausted). */
void FLOOR_NOTETURN(FLOOR *v, int act, uint32_t target,
                    BOOL targetishuman, double now);

/* Existence signals for tests and logs: the chatter
 * turns spent in the current hourly window, and the open
 * exchange's turns. */
int FLOOR_CHATTERTURNS(FLOOR *v, double now);
int FLOOR_EXCHANGETURNS(FLOOR *v);
