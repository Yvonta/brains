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
#include "body.h"
#include "emotion.h"

/*
 * worldmodel - the clone's world model (v2 layer 6, design
 * v2 section 7): perception without pixels. The clone does
 * not see the world in images; he holds entities - himself,
 * each nearby participant, each nearby smart object, the
 * room he is in - and every entity is a property list of
 * key: value pairs, with units where units matter.
 *
 * What feeds the model is only what exists today (section
 * 7.1's sources, with their real status):
 * - Axon's nearby state (type 4) and presence (type 9) and
 *   speaking (type 10) packages: participants near the
 *   clone with id, kind, position, heading, state, room -
 *   the brain hands every package to this module, which
 *   keeps the entities current. Distances are computed
 *   here from the positions Axon carries. One exception:
 *   the nearby updates never include the receiver himself,
 *   so the clone's own entity is seeded from the welcome's
 *   spawn position, and his room is resolved from the map's
 *   own boxes until a state package names it. Step 5's
 *   resident walks move the entity at the schedule's
 *   dead-reckoned estimate (WORLDMODEL_SELFMOVE).
 * - The world's published map geometry, fetched from the
 *   Yvonta API (the yvontaapi module's map call): rooms
 *   with their keys, names and audio character, in the
 *   geometry's own order - the wire's room number is that
 *   order plus one, exactly as Axon's parser numbers them,
 *   so a state package's room resolves to a named room.
 * - Smart objects (Afterlife section 3A): the map does not
 *   carry objects yet - the API map extension is deferred
 *   to Afterlife and is NOT built here. The intake below
 *   is ready for it in the design's shape: an "objects"
 *   array in the map JSON, each object with a key, a name,
 *   a placement and a property list, becomes an entity
 *   unchanged, with consequences evaluated like any other
 *   entity's. Until a map carries objects, that path is
 *   exercised by tests, not by a live world - the build
 *   log says so plainly.
 *
 * Properties do things (section 7.2): a data-driven
 * consequence table maps property patterns to effects in
 * exactly three places - body state (through the body
 * module's entry points), appraisal (through the emotion
 * module's EMOTION_RAISE), and affordances, the actions
 * the clone may consider. Consequences are evaluated
 * BEFORE contact as prediction (WORLDMODEL_PREDICT: the
 * effects and a line that states them, nothing applied)
 * and AT contact as outcome (WORLDMODEL_CONTACT: the same
 * evaluation, applied). Time passes in the model too: a
 * hot drink's temperature falls toward room temperature
 * on a simple cooling curve (WORLDMODEL_TICK), so waiting
 * is a real strategy.
 *
 * The model is live state only. The datamodel is explicit:
 * the world model is built from Axon perception and what
 * persists of it persists as experiences, facts and skills
 * - there is no table of entities, and this module writes
 * nothing to the memory store. Persons are already the
 * memory's own records, linked by name as in every earlier
 * layer (the wire carries no API user ids).
 *
 * The model's one event: a participant crossing into the
 * hearing band from outside it - someone approaching.
 * Axon's decided radii (its reality rules) put the nearby
 * band at 30 m and the hearing band at 20 m; a first
 * sighting never raises the event (a join is appraised
 * from the presence package, as layer 2 already does), a
 * crossing after a far sighting raises it once per
 * crossing. The brain fires the appraisal; this module
 * only reports the crossing.
 */

#define WORLDMODEL_MAXENTITIES 48
#define WORLDMODEL_MAXPROPS 16
#define WORLDMODEL_MAXROOMS 64
#define WORLDMODEL_MAXAPPRAISALS 3
#define WORLDMODEL_MAXAFFORDANCES 4

#define WORLDMODEL_KIND_SELF 1
#define WORLDMODEL_KIND_HUMAN 2
#define WORLDMODEL_KIND_CLONE 3
#define WORLDMODEL_KIND_OBJECT 4
#define WORLDMODEL_KIND_ROOM 5

/* WORLDMODEL_POSITION's return: event bits. */
#define WORLDMODEL_EVENT_NONE 0
#define WORLDMODEL_EVENT_APPROACHED 1

/* One property of an entity: a number with a unit in its
   key (temperaturec, distance), a flag carried as 0/1
   (drinkable, seat), or a short text (contents, state). */
typedef struct {
    char key[32];
    BOOL istext;
    double number;
    char text[64];
} WORLDMODELPROPERTY;

typedef struct {
    char key[64];         /* "self", "participant:<id>", or an object's map key */
    int kind;             /* WORLDMODEL_KIND_* */
    char name[128];       /* the display name, as known */
    uint32_t participant; /* the Axon participant id; 0 for non-participants */
    double x;
    double y;
    double z;
    BOOL hasposition;
    double distance;      /* metres from the clone, participants and objects */
    BOOL hasdistance;
    int room;             /* the wire's room number (map order + 1); 0 = outdoors */
    BOOL innear;          /* inside the hearing band at the last update */
    BOOL seenfar;         /* was seen outside the band (the approach memory) */
    WORLDMODELPROPERTY props[WORLDMODEL_MAXPROPS];
    int propcount;
} WORLDMODELENTITY;

/* One room of the loaded map, in the geometry's own order:
   the wire's room number n is rooms[n - 1] here, the same
   numbering Axon's parser gives them. */
typedef struct {
    char key[64];
    char name[128];
    char audio[16];       /* hard / soft / none, as the map says */
    BOOL hasbox;          /* the geometry gave a min/max box */
    double minx;
    double miny;
    double minz;
    double maxx;
    double maxy;
    double maxz;
} WORLDMODELROOM;

/* The outcome of one consequence evaluation: the body
   deltas, the appraisal raises (nuance names and amounts
   for EMOTION_RAISE), the affordances the evaluation
   offers, and the consequence stated in words. Filled by
   prediction and by contact alike; contact also applies
   it, prediction never does. */
typedef struct {
    BOOL matched;         /* a contact rule matched */
    double pain;
    double tension;
    double warmth;
    double comfort;
    char nuance[WORLDMODEL_MAXAPPRAISALS][32];
    double delta[WORLDMODEL_MAXAPPRAISALS];
    int appraisalcount;
    char affordance[WORLDMODEL_MAXAFFORDANCES][128];
    int affordancecount;
    char line[256];       /* the consequence, stated */
} WORLDMODELEFFECTS;

typedef struct {
    WORLDMODELENTITY entities[WORLDMODEL_MAXENTITIES];
    int entitycount;
    WORLDMODELROOM rooms[WORLDMODEL_MAXROOMS];
    int roomcount;
    long long worldid;    /* the world the loaded map belongs to; 0 = no map */
    char maphash[80];     /* the loaded geometry's hash (the refetch ETag) */
    BOOL maploaded;
    int objectcount;      /* smart objects taken in from the map */
    BOOL selfroomfromwire; /* a state package named the clone's room itself */
} WORLDMODEL;

WORLDMODEL *WORLDMODEL_CREATE(void);
void WORLDMODEL_DESTROY(WORLDMODEL *v);

/* Take a published map geometry (the API's raw JSON) into
   the model: the rooms, in order, and any smart objects
   the map carries (the Afterlife section 3A intake shape:
   an "objects" array of {key, name, position, properties},
   properties a key: value object of numbers, flags and
   short texts). Returns the number of objects taken in,
   or -1 when the JSON does not parse - the model then
   keeps whatever it had. Logs counts only. */
int WORLDMODEL_MAPLOAD(WORLDMODEL *v, long long worldid, const char *geometryjson,
                       const char *hash);

/* The clone's own entity, always present (section 7.3).
   SETSELF names it from the welcome. SEEDSELF places it
   at the welcome's spawn position: Axon's nearby updates
   never include the receiver, so the welcome is the one
   channel that says where the clone stands, and Brains
   is stationary in the built steps, so the spawn stays
   his position. The seed also resolves his room from the
   loaded map's boxes (the same point-in-box the geometry
   describes) when no state package has named it.
   SELFUPDATE is the wire's own word about the clone -
   position, state, room - and always wins over the seed
   and the resolution. */
void WORLDMODEL_SETSELF(WORLDMODEL *v, const char *name);
void WORLDMODEL_SEEDSELF(WORLDMODEL *v, double x, double y, double z);

/* Step 5 (resident life): the clone walks. Axon's
   nearby updates never include the receiver, so while
   he walks his place is the schedule module's
   dead-reckoned estimate from the intents he sent;
   SELFMOVE places the self entity at that estimate -
   position and the box-resolved room, like the seed -
   without touching his state text and never overriding
   a room the wire itself named (SELFUPDATE still wins
   the day it ever speaks). */
void WORLDMODEL_SELFMOVE(WORLDMODEL *v, double x, double y, double z);
void WORLDMODEL_SELFUPDATE(WORLDMODEL *v, double x, double y, double z,
                           const char *state, int room);

/* Participant entities, from the presence and nearby
   packages. JOIN returns the entity index or -1; POSITION
   updates one participant's place and returns the event
   bits (WORLDMODEL_EVENT_APPROACHED when the participant
   crossed into the hearing band after being seen outside
   it); SPEAKING sets the speaking property; LEFT removes
   the entity. */
int WORLDMODEL_PARTICIPANTJOIN(WORLDMODEL *v, uint32_t participant,
                               const char *type, const char *name);
int WORLDMODEL_POSITION(WORLDMODEL *v, uint32_t participant,
                        double x, double y, double z, double heading,
                        double speed, const char *state, int room,
                        double ownx, double owny, double ownz);
void WORLDMODEL_SPEAKING(WORLDMODEL *v, uint32_t participant, BOOL speaking);
void WORLDMODEL_PARTICIPANTLEFT(WORLDMODEL *v, uint32_t participant);

/* The property list itself: set and read one property of
   the entity at index. GETNUMBER/GETTEXT return FALSE
   when the entity or the property is absent (or of the
   other kind) - nothing is invented. */
int WORLDMODEL_FIND(WORLDMODEL *v, const char *key);
BOOL WORLDMODEL_SETNUMBER(WORLDMODEL *v, int entity, const char *key, double value);
BOOL WORLDMODEL_SETTEXT(WORLDMODEL *v, int entity, const char *key, const char *value);
BOOL WORLDMODEL_GETNUMBER(WORLDMODEL *v, int entity, const char *key, double *out);
BOOL WORLDMODEL_GETTEXT(WORLDMODEL *v, int entity, const char *key,
                        char *buffer, int size);

/* Advance the model's own time by elapsed seconds: hot
   drinks cool toward room temperature on the simple curve
   of section 7.2. */
void WORLDMODEL_TICK(WORLDMODEL *v, double seconds);

/* The consequence layer (section 7.2). PREDICT evaluates
   a contact with the named entity ("side", or "handle"
   when the entity carries a handletemperaturec) and fills
   the effects - the predicted body deltas, the appraisal
   it would raise, the affordances it offers (the handle,
   waiting for it to cool) and a line stating the
   consequence - without changing anything. CONTACT runs
   the same evaluation and applies it: pain and tension
   through the body module, warmth and comfort likewise,
   the appraisal through EMOTION_RAISE. Both return FALSE
   when no contact rule matches (or the entity or its
   temperature is unknown). */
BOOL WORLDMODEL_PREDICT(WORLDMODEL *v, const char *entitykey, const char *part,
                        WORLDMODELEFFECTS *out);
BOOL WORLDMODEL_CONTACT(WORLDMODEL *v, const char *entitykey, const char *part,
                        BODY *body, EMOTION *emotion, WORLDMODELEFFECTS *out);

/* The standing affordances of the moment (the table's
   non-contact rule): a seat near a standing clone whose
   energy is low offers "sit". Fills up to cap lines and
   returns their count. */
int WORLDMODEL_AFFORDANCES(WORLDMODEL *v, double energy,
                           char lines[][128], int cap);

/* The compact world rendering for prompt assembly
   (section 7.1's model, in section 4.4's situation
   style): where the clone is, then who and what is near,
   nearest first, with the facts that matter (distance,
   speaking, a temperature that would burn). Situation,
   never an order. Empty when the model knows nothing
   yet. */
void WORLDMODEL_RENDER(WORLDMODEL *v, char *buffer, int size);

/* The display name of the room the wire calls roomnumber
   (the map order + 1), or NULL when outdoors or unknown. */
const char *WORLDMODEL_ROOMNAME(WORLDMODEL *v, int roomnumber);

/* Step 4 (the floor module's room facts): a room's map
 * key, the clone's own current room number, and one
 * participant's - the wire's numbering (map order + 1),
 * 0 outdoors or unknown. The key is what a rule names
 * ("living"); the name is what a person reads. */
const char *WORLDMODEL_ROOMKEY(WORLDMODEL *v, int roomnumber);
int WORLDMODEL_SELFROOM(WORLDMODEL *v);
int WORLDMODEL_PARTICIPANTROOM(WORLDMODEL *v, uint32_t participant);

/* Step 5 (resident life): the room list itself - how
 * many rooms the loaded map carries, and one room's
 * centre on the floor plane (the middle of its box).
 * The morning drift of design v2 section 10 walks to a
 * room, and a room's centre is the place the map itself
 * names for "in this room". CENTRE returns FALSE for a
 * room without a box (outdoors has none to give). */
int WORLDMODEL_ROOMCOUNT(WORLDMODEL *v);
BOOL WORLDMODEL_ROOMCENTRE(WORLDMODEL *v, int roomnumber, double *x, double *z);
