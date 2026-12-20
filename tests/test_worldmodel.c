/*
 * test_worldmodel - unit tests for the v2 layer-6 module
 * (worldmodel): entities as property lists, the map intake
 * (rooms in the geometry's order, and the smart-object
 * intake of Afterlife section 3A), the consequence table
 * of design v2 section 7.2 with the worked hot-coffee
 * example of section 7.4 end to end, the cooling curve,
 * the hearing-band approach event, the seat affordance,
 * and the prompt rendering.
 *
 * The coffee chain is the design's own: the mug's
 * property list in, the prediction out BEFORE anything
 * changes (too hot, it would burn, the handle is safe,
 * waiting works), then the contact outcome (pain +30,
 * tension +15, shock / unease / annoyance), then time
 * passing until the same mug is pleasantly warm.
 *
 * Build and run (also done by tests/test_brains_worldmodel.py):
 *   cc -std=c11 -Wall -Wextra -Isrc tests/test_worldmodel.c \
 *      src/worldmodel.c src/emotion.c src/body.c src/log.c \
 *      src/commons.c src/linkedlist.c -lcjson -lm \
 *      -o /tmp/test_worldmodel
 *   /tmp/test_worldmodel
 *
 * Prints one PASS/FAIL line per check; exit code 0 only
 * when all pass.
 */

#include <stdio.h>
#include <string.h>
#include <math.h>

#include "worldmodel.h"
#include "log.h"

static int passed = 0;
static int failed = 0;

static void check(const char *name, int ok, const char *detail)
{
  if(ok)
  {
    passed++;
    printf("PASS  %s\n", name);
  }
  else
  {
    failed++;
    printf("FAIL  %s  %s\n", name, detail ? detail : "");
  }
}

static int logcapture(char *msg)
{
  (void)msg;
  return 0;
}

static int close_to(double value, double target, double tolerance)
{
  return fabs(value - target) <= tolerance;
}

/* The fixture map: the step-1 fixture world's two rooms,
   plus the objects array of the Afterlife section 3A
   intake shape - the design's own mug (section 7.4:
   temperaturec 85, drinkable, fragile, a 40 C handle,
   coffee inside) and a seat. No live map carries objects
   yet; this is the shape they will arrive in. */
static const char *MAPJSON =
  "{"
  "  \"format\": 1,"
  "  \"bounds\": {\"min\": [-40, 0, -30], \"max\": [40, 6, 30]},"
  "  \"rooms\": ["
  "    {\"key\": \"living\", \"name\": \"Living room\", \"shape\": \"box\","
  "     \"min\": [-10, 0, -8], \"max\": [0, 3, 8], \"floor\": \"ground\", \"audio\": \"hard\"},"
  "    {\"key\": \"kitchen\", \"name\": \"Kitchen\", \"shape\": \"box\","
  "     \"min\": [0, 0, -8], \"max\": [10, 3, 8], \"floor\": \"ground\", \"audio\": \"none\"}"
  "  ],"
  "  \"objects\": ["
  "    {\"key\": \"mug\", \"name\": \"mug\", \"position\": [-4.5, 0, 0.5], \"room\": \"living\","
  "     \"properties\": {\"temperaturec\": 85, \"drinkable\": 1, \"fragile\": 1,"
  "                    \"handletemperaturec\": 40, \"contents\": \"coffee\"}},"
  "    {\"key\": \"bench\", \"name\": \"bench\", \"position\": [-4, 0, 2], \"room\": \"living\","
  "     \"properties\": {\"seat\": 1}}"
  "  ]"
  "}";

int main(void)
{
  LOG_CREATE(FALSE, FALSE, FALSE, logcapture);
  char detail[512];

  /* ---- the map intake -------------------------------- */
  WORLDMODEL *w = WORLDMODEL_CREATE();
  int objects = WORLDMODEL_MAPLOAD(w, 7, MAPJSON, "abc123");
  check("map load takes in both objects", objects == 2, detail);
  check("rooms resolve by the wire's number (map order + 1)",
        WORLDMODEL_ROOMNAME(w, 1) && strcmp(WORLDMODEL_ROOMNAME(w, 1), "Living room") == 0 &&
        WORLDMODEL_ROOMNAME(w, 2) && strcmp(WORLDMODEL_ROOMNAME(w, 2), "Kitchen") == 0 &&
        WORLDMODEL_ROOMNAME(w, 0) == NULL && WORLDMODEL_ROOMNAME(w, 3) == NULL,
        detail);
  check("a geometry that does not parse loads nothing",
        WORLDMODEL_MAPLOAD(w, 7, "{not json", "x") == -1, detail);

  int mug = WORLDMODEL_FIND(w, "mug");
  double number = 0.0;
  char text[64] = "";
  check("the mug is an entity with the design's property list",
        mug >= 0 &&
        WORLDMODEL_GETNUMBER(w, mug, "temperaturec", &number) && number == 85.0 &&
        WORLDMODEL_GETNUMBER(w, mug, "handletemperaturec", &number) && number == 40.0 &&
        WORLDMODEL_GETNUMBER(w, mug, "drinkable", &number) && number == 1.0 &&
        WORLDMODEL_GETTEXT(w, mug, "contents", text, (int)sizeof(text)) &&
        strcmp(text, "coffee") == 0,
        detail);

  /* ---- the coffee test: prediction before contact ---- */
  BODY *body = BODY_CREATE();
  EMOTION *emotion = EMOTION_CREATE();
  WORLDMODELEFFECTS fx;
  BOOL predicted = WORLDMODEL_PREDICT(w, "mug", "side", &fx);
  snprintf(detail, sizeof(detail), "line: %s", fx.line);
  check("prediction: the side of the 85 C mug would burn (pain +30, tension +15)",
        predicted && fx.matched && fx.pain == 30.0 && fx.tension == 15.0, detail);
  check("prediction states the consequence and offers the handle and the wait",
        strstr(fx.line, "too hot") != NULL && strstr(fx.line, "burn") != NULL &&
        fx.affordancecount == 2 &&
        strstr(fx.affordance[0], "handle") != NULL &&
        strstr(fx.affordance[1], "cool") != NULL,
        detail);
  check("prediction appraises as section 7.4 prescribes (shock, unease, annoyance)",
        fx.appraisalcount == 3 &&
        strcmp(fx.nuance[0], "shock") == 0 && fx.delta[0] == 20.0 &&
        strcmp(fx.nuance[1], "unease") == 0 && fx.delta[1] == 8.0 &&
        strcmp(fx.nuance[2], "annoyance") == 0 && fx.delta[2] == 6.0,
        detail);
  check("prediction changes nothing: the body is untouched, the mug still 85 C",
        body->pain == 0.0 && body->tension == 5.0 &&
        WORLDMODEL_GETNUMBER(w, mug, "temperaturec", &number) && number == 85.0,
        detail);

  BOOL handlepredicted = WORLDMODEL_PREDICT(w, "mug", "handle", &fx);
  check("prediction: the 40 C handle is pleasantly warm (warmth +3, comfort +5, no pain)",
        handlepredicted && fx.matched && fx.pain == 0.0 &&
        fx.warmth == 3.0 && fx.comfort == 5.0 &&
        strstr(fx.line, "pleasantly warm") != NULL,
        detail);
  check("no prediction for an unknown entity or a temperatureless one",
        !WORLDMODEL_PREDICT(w, "nosuch", "side", &fx) &&
        !WORLDMODEL_PREDICT(w, "bench", "side", &fx),
        detail);

  /* ---- the coffee test: the day it goes wrong -------- */
  BOOL contacted = WORLDMODEL_CONTACT(w, "mug", "side", body, emotion, &fx);
  check("contact: the burn lands - pain 30, tension +15 on the baseline",
        contacted && body->pain == 30.0 && close_to(body->tension, 20.0, 0.01), detail);
  char statejson[2048];
  EMOTION_SERIALISESTATE(emotion, statejson, (int)sizeof(statejson));
  check("contact: the appraisal is shock, unease and annoyance in the emotion state",
        strstr(statejson, "\"shock\"") != NULL &&
        strstr(statejson, "\"unease\"") != NULL &&
        strstr(statejson, "\"annoyance\"") != NULL,
        statejson);
  BODY_DESTROY(body);
  EMOTION_DESTROY(emotion);

  body = BODY_CREATE();
  emotion = EMOTION_CREATE();
  contacted = WORLDMODEL_CONTACT(w, "mug", "handle", body, emotion, &fx);
  EMOTION_SERIALISESTATE(emotion, statejson, (int)sizeof(statejson));
  check("contact by the handle: warmth +3, comfort +5, no pain, contentment's calm",
        contacted && body->pain == 0.0 && body->warmth == 3.0 &&
        close_to(body->comfort, 85.0, 0.01) &&
        strstr(statejson, "\"calm\"") != NULL,
        detail);
  BODY_DESTROY(body);
  EMOTION_DESTROY(emotion);
  WORLDMODEL_DESTROY(w);

  /* ---- the cooling curve: waiting is a strategy ------ */
  w = WORLDMODEL_CREATE();
  WORLDMODEL_MAPLOAD(w, 7, MAPJSON, "abc123");
  mug = WORLDMODEL_FIND(w, "mug");
  WORLDMODEL_TICK(w, 300.0);
  double cooled = 0.0;
  WORLDMODEL_GETNUMBER(w, mug, "temperaturec", &cooled);
  snprintf(detail, sizeof(detail), "temperature after five minutes: %.1f", cooled);
  check("five minutes of waiting bring the mug under the burn line",
        cooled < 60.0 && cooled > 55.0, detail);
  check("at that temperature no contact rule fires at all",
        !WORLDMODEL_PREDICT(w, "mug", "side", &fx), detail);
  WORLDMODEL_TICK(w, 300.0);
  WORLDMODEL_GETNUMBER(w, mug, "temperaturec", &cooled);
  BOOL warmagain = WORLDMODEL_PREDICT(w, "mug", "side", &fx);
  snprintf(detail, sizeof(detail), "temperature after ten minutes: %.1f", cooled);
  check("ten minutes on, the same mug predicts pleasantly warm",
        cooled >= 35.0 && cooled <= 55.0 && warmagain && fx.pain == 0.0 && fx.warmth == 3.0,
        detail);
  WORLDMODEL_DESTROY(w);

  /* ---- participants: the approach event -------------- */
  w = WORLDMODEL_CREATE();
  WORLDMODEL_MAPLOAD(w, 7, MAPJSON, "abc123");
  WORLDMODEL_SETSELF(w, "Karel");
  WORLDMODEL_SELFUPDATE(w, 0.0, 0.0, 0.0, "standing", 0);
  WORLDMODEL_PARTICIPANTJOIN(w, 7, "user", "Henk");
  int events = WORLDMODEL_POSITION(w, 7, 25.0, 0.0, 0.0, 0.0, 0.0, "standing", 0,
                                   0.0, 0.0, 0.0);
  check("a first sighting far away is no approach",
        events == WORLDMODEL_EVENT_NONE, detail);
  events = WORLDMODEL_POSITION(w, 7, 24.0, 0.0, 0.0, 0.0, 0.0, "standing", 0,
                               0.0, 0.0, 0.0);
  check("moving far away stays no approach",
        events == WORLDMODEL_EVENT_NONE, detail);
  events = WORLDMODEL_POSITION(w, 7, 19.0, 0.0, 0.0, 0.0, 0.0, "standing", 0,
                               0.0, 0.0, 0.0);
  check("crossing into the hearing band after a far sighting is the approach",
        events == WORLDMODEL_EVENT_APPROACHED, detail);
  events = WORLDMODEL_POSITION(w, 7, 18.0, 0.0, 0.0, 0.0, 0.0, "standing", 0,
                               0.0, 0.0, 0.0);
  check("staying near does not fire it again",
        events == WORLDMODEL_EVENT_NONE, detail);
  WORLDMODEL_POSITION(w, 7, 25.0, 0.0, 0.0, 0.0, 0.0, "standing", 0, 0.0, 0.0, 0.0);
  events = WORLDMODEL_POSITION(w, 7, 10.0, 0.0, 0.0, 0.0, 0.0, "standing", 0,
                               0.0, 0.0, 0.0);
  check("leaving the band and coming back is a new approach",
        events == WORLDMODEL_EVENT_APPROACHED, detail);
  WORLDMODEL_PARTICIPANTJOIN(w, 8, "user", "Piet");
  events = WORLDMODEL_POSITION(w, 8, 5.0, 0.0, 0.0, 0.0, 0.0, "standing", 0,
                               0.0, 0.0, 0.0);
  check("a first sighting already near is a join, not an approach",
        events == WORLDMODEL_EVENT_NONE, detail);
  WORLDMODEL_PARTICIPANTLEFT(w, 7);
  check("a participant who left is no longer an entity",
        WORLDMODEL_FIND(w, "participant:7") < 0 &&
        WORLDMODEL_FIND(w, "participant:8") >= 0,
        detail);

  /* ---- the seat affordance --------------------------- */
  char lines[4][128];
  int offered = WORLDMODEL_AFFORDANCES(w, 30.0, lines, 4);
  snprintf(detail, sizeof(detail), "offered: %s", offered > 0 ? lines[0] : "");
  check("a seat near a standing, tired clone offers sitting",
        offered == 1 && strstr(lines[0], "sit") != NULL &&
        strstr(lines[0], "bench") != NULL,
        detail);
  check("no seat is offered to a rested clone",
        WORLDMODEL_AFFORDANCES(w, 80.0, lines, 4) == 0, detail);
  WORLDMODEL_SELFUPDATE(w, 0.0, 0.0, 0.0, "sitting", 0);
  check("no seat is offered to a clone already sitting",
        WORLDMODEL_AFFORDANCES(w, 30.0, lines, 4) == 0, detail);
  WORLDMODEL_DESTROY(w);

  /* ---- the rendering --------------------------------- */
  w = WORLDMODEL_CREATE();
  WORLDMODEL_MAPLOAD(w, 7, MAPJSON, "abc123");
  WORLDMODEL_SETSELF(w, "Karel");
  WORLDMODEL_SELFUPDATE(w, -5.0, 0.0, 0.0, "standing", 1);
  WORLDMODEL_PARTICIPANTJOIN(w, 7, "user", "Henk");
  WORLDMODEL_POSITION(w, 7, -2.0, 0.0, 0.0, 0.0, 0.0, "standing", 1,
                      -5.0, 0.0, 0.0);
  WORLDMODEL_SPEAKING(w, 7, TRUE);
  char render[1024];
  WORLDMODEL_RENDER(w, render, (int)sizeof(render));
  const char *mugpos = strstr(render, "mug");
  const char *henkpos = strstr(render, "Henk");
  check("the rendering names the room, the person and the too-hot mug, nearest first",
        strstr(render, "I am in the Living room.") != NULL &&
        strstr(render, "Henk (a person, 3 m away, speaking)") != NULL &&
        strstr(render, "mug (85 C, too hot to hold)") != NULL &&
        strstr(render, "bench (a seat)") != NULL &&
        mugpos != NULL && henkpos != NULL && mugpos < henkpos,
        render);
  WORLDMODEL_DESTROY(w);

  w = WORLDMODEL_CREATE();
  WORLDMODEL_RENDER(w, render, (int)sizeof(render));
  check("a model that knows nothing renders nothing",
        render[0] == '\0', render);
  WORLDMODEL_SELFUPDATE(w, 0.0, 0.0, 0.0, "standing", 0);
  WORLDMODEL_RENDER(w, render, (int)sizeof(render));
  check("without a map, outdoors is what the wire says",
        strcmp(render, "I am outdoors.") == 0, render);
  WORLDMODEL_DESTROY(w);

  /* ---- the welcome seed: the clone's own room -------- */
  w = WORLDMODEL_CREATE();
  WORLDMODEL_SETSELF(w, "Karel");
  WORLDMODEL_SEEDSELF(w, -5.0, 0.0, 0.0);
  WORLDMODEL_MAPLOAD(w, 7, MAPJSON, "abc123");
  WORLDMODEL_RENDER(w, render, (int)sizeof(render));
  check("seeded at the spawn, the map load resolves the clone's room from the boxes",
        strstr(render, "I am in the Living room.") != NULL, render);
  check("the seed also gives the map's objects their distances (the mug renders)",
        strstr(render, "mug (85 C, too hot to hold)") != NULL, render);
  WORLDMODEL_SELFUPDATE(w, -5.0, 0.0, 0.0, "standing", 2);
  WORLDMODEL_MAPLOAD(w, 7, MAPJSON, "abc123");
  WORLDMODEL_RENDER(w, render, (int)sizeof(render));
  check("a room the wire named always wins over the resolution, even across a refetch",
        strstr(render, "I am in the Kitchen") != NULL, render);
  WORLDMODEL_DESTROY(w);

  w = WORLDMODEL_CREATE();
  WORLDMODEL_SETSELF(w, "Karel");
  WORLDMODEL_MAPLOAD(w, 7, MAPJSON, "abc123");
  WORLDMODEL_SEEDSELF(w, 5.0, 0.0, 20.0);
  WORLDMODEL_RENDER(w, render, (int)sizeof(render));
  check("a seed outside every box resolves to outdoors",
        strstr(render, "I am outdoors.") != NULL, render);
  WORLDMODEL_DESTROY(w);

  printf("%d passed, %d failed\n", passed, failed);
  return failed == 0 ? 0 : 1;
}
