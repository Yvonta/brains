/*
 * test_innerstate - unit tests for the v2 layer-2 modules
 * (emotion and body): the taxonomy as data, appraisal,
 * saturation, decay and mood, blends, the body dynamics,
 * and the serialise roundtrip the state table relies on.
 *
 * The dynamics are functions of elapsed seconds, so the
 * tests tick hours in microseconds - the same calls the
 * brain's one-second tick makes, with the design's rates.
 *
 * Build and run (also done by tests/test_brains_innerstate.py):
 *   cc -std=c11 -Wall -Wextra -Isrc tests/test_innerstate.c \
 *      src/emotion.c src/body.c src/log.c src/commons.c \
 *      src/linkedlist.c -lcjson -lm -o /tmp/test_innerstate
 *   /tmp/test_innerstate
 *
 * Prints one PASS/FAIL line per check; exit code 0 only
 * when all pass.
 */

#include <stdio.h>
#include <string.h>
#include <math.h>

#include "emotion.h"
#include "body.h"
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

int main(void)
{
  LOG_CREATE(FALSE, FALSE, FALSE, logcapture);
  char detail[256];
  char name[64];
  int intensity = 0;
  char line[512];

  /* --- the taxonomy as data (design section 3.1) ------ */
  check("taxonomy counts: 8 mains, 30 subs, 90 nuances",
        EMOTION_MAINCOUNT() == 8 && EMOTION_SUBCOUNT() == 30
        && EMOTION_NUANCECOUNT() == 90, "");

  int frustration = EMOTION_NUANCEFIND("frustration");
  check("frustration sits under anger / irritation (design 3.1)",
        frustration >= 0
        && strcmp(EMOTION_NUANCESUBNAME(frustration), "irritation") == 0
        && strcmp(EMOTION_NUANCEMAINNAME(frustration), "anger") == 0, "");

  int curiosity = EMOTION_NUANCEFIND("curiosity");
  check("curiosity sits under anticipation / interest (design 3.1)",
        curiosity >= 0
        && strcmp(EMOTION_NUANCESUBNAME(curiosity), "interest") == 0
        && strcmp(EMOTION_NUANCEMAINNAME(curiosity), "anticipation") == 0, "");

  int guilt = EMOTION_NUANCEFIND("guilt");
  check("guilt sits under sadness / shame (design 3.1)",
        guilt >= 0
        && strcmp(EMOTION_NUANCESUBNAME(guilt), "shame") == 0
        && strcmp(EMOTION_NUANCEMAINNAME(guilt), "sadness") == 0, "");

  /* --- appraisal (design section 3.3) ------------------ */
  EMOTION *e = EMOTION_CREATE();
  EMOTION_APPRAISE(e, EMOTION_EVENT_ARRIVED, "test: someone arrived");
  BOOL ok = EMOTION_STRONGEST(e, name, (int)sizeof(name), &intensity);
  check("arrival appraises anticipation/interest: strongest is curiosity +14",
        ok && strcmp(name, "curiosity") == 0 && intensity == 14, name);
  check("valence is positive after an arrival", EMOTION_VALENCE(e) > 0, "");

  for(int i = 0; i < 30; i++)
  {
    EMOTION_APPRAISE(e, EMOTION_EVENT_ARRIVED, "test: and again");
  }
  EMOTION_STRONGEST(e, name, (int)sizeof(name), &intensity);
  snprintf(detail, sizeof(detail), "intensity=%d", intensity);
  check("repeated appraisal saturates below 100 (the tenth compliment rule)",
        intensity > 95 && intensity < 100, detail);
  EMOTION_DESTROY(e);

  e = EMOTION_CREATE();
  EMOTION_APPRAISE(e, EMOTION_EVENT_LEFTAFTERVISIT, "test: a visit ended");
  ok = EMOTION_STRONGEST(e, name, (int)sizeof(name), &intensity);
  check("leaving after a visit appraises sadness/loneliness: emptiness",
        ok && strcmp(name, "emptiness") == 0 && EMOTION_VALENCE(e) < 0, name);
  EMOTION_DESTROY(e);

  /* --- decay and mood (design section 3.4) ------------- */
  e = EMOTION_CREATE();
  EMOTION_RAISE(e, "curiosity", 50.0, "test: a strong raise");
  EMOTION_TICK(e, 300.0); /* one nuance half-life: five minutes */
  EMOTION_STRONGEST(e, name, (int)sizeof(name), &intensity);
  snprintf(detail, sizeof(detail), "intensity=%d", intensity);
  check("a nuance halves in five minutes (decay in minutes)",
        intensity >= 23 && intensity <= 27, detail);
  ok = EMOTION_MOODSTRONGEST(e, name, (int)sizeof(name), &intensity);
  snprintf(detail, sizeof(detail), "mood=%s %d", name, intensity);
  check("what decayed settled into the mood of its main (anticipation)",
        ok && strcmp(name, "anticipation") == 0 && intensity >= 4 && intensity <= 8,
        detail);
  EMOTION_TICK(e, 3600.0); /* an hour: the feeling is gone, the mood lags */
  ok = EMOTION_STRONGEST(e, name, (int)sizeof(name), &intensity);
  BOOL moodok = EMOTION_MOODSTRONGEST(e, name, (int)sizeof(name), &intensity);
  snprintf(detail, sizeof(detail), "mood=%s %d", name, intensity);
  check("after an hour the entry is gone but the mood is still there (mood lags)",
        !ok && moodok && strcmp(name, "anticipation") == 0
        && intensity >= 7 && intensity <= 14, detail);
  EMOTION_TICK(e, 14400.0); /* four hours: one mood half-life */
  EMOTION_MOODSTRONGEST(e, name, (int)sizeof(name), &intensity);
  snprintf(detail, sizeof(detail), "mood=%d", intensity);
  check("mood halves in four hours (half-life of hours, toward baseline)",
        intensity >= 3 && intensity <= 8, detail);
  EMOTION_DESTROY(e);

  /* --- blends (design section 3.1) ---------------------- */
  e = EMOTION_CREATE();
  EMOTION_RAISE(e, "satisfaction", 60.0, "test");
  EMOTION_RAISE(e, "safety", 60.0, "test");
  EMOTION_INVARS(e, line, (int)sizeof(line));
  check("joy + trust standing high together render as the blend: love",
        strstr(line, "love") != NULL, line);
  EMOTION_DESTROY(e);

  e = EMOTION_CREATE();
  EMOTION_RAISE(e, "guilt", 50.0, "test");
  EMOTION_RAISE(e, "worry", 50.0, "test");
  EMOTION_INVARS(e, line, (int)sizeof(line));
  check("sadness/shame + fear render as the blend: guilt",
        strstr(line, "guilt") != NULL, line);
  EMOTION_DESTROY(e);

  e = EMOTION_CREATE();
  EMOTION_INVARS(e, line, (int)sizeof(line));
  check("an untouched state renders as calm and even",
        strcmp(line, "Right now I feel calm and even.") == 0, line);
  EMOTION_DESTROY(e);

  /* --- body appraisal into emotion (section 3.3) -------- */
  e = EMOTION_CREATE();
  EMOTION_BODYFEEL(e, 30.0, 85.0, 10.0, 80.0, 0.0, 1.0);
  ok = EMOTION_STRONGEST(e, name, (int)sizeof(name), &intensity);
  check("pain crossing into the high band appraises as startle (shock)",
        ok && strcmp(name, "shock") == 0 && intensity == 12, name);
  EMOTION_BODYFEEL(e, 30.0, 85.0, 10.0, 80.0, 0.0, 1.0);
  EMOTION_STRONGEST(e, name, (int)sizeof(name), &intensity);
  check("the same pain does not appraise twice (band memory)",
        intensity == 12, name);
  EMOTION_DESTROY(e);

  e = EMOTION_CREATE();
  EMOTION_BODYFEEL(e, 0.0, 10.0, 80.0, 50.0, 0.0, 600.0);
  ok = EMOTION_STRONGEST(e, name, (int)sizeof(name), &intensity);
  check("deep fatigue slowly raises boredom (restlessness)",
        ok && strcmp(name, "restlessness") == 0 && intensity == 4, name);
  EMOTION_DESTROY(e);

  /* --- the body dynamics (design section 7.3) ----------- */
  BODY *b = BODY_CREATE();
  check("a fresh body starts rested (energy 85, sleepneed 10)",
        close_to(b->energy, 85.0, 0.01) && close_to(b->sleepneed, 10.0, 0.01), "");
  BODY_TICK(b, 600.0, FALSE, 10);
  snprintf(detail, sizeof(detail), "energy=%.2f social=%.2f", b->energy, b->socialsaturation);
  check("ten quiet morning minutes alone: energy drains slowly, company drains",
        close_to(b->energy, 84.2, 0.3) && close_to(b->socialsaturation, 5.0, 0.6),
        detail);
  BODY_DESTROY(b);

  b = BODY_CREATE();
  BODY_TICK(b, 600.0, TRUE, 12);
  snprintf(detail, sizeof(detail), "energy=%.2f social=%.2f", b->energy, b->socialsaturation);
  check("ten minutes in company: socialsaturation builds, energy spends faster",
        close_to(b->socialsaturation, 45.0, 0.6) && close_to(b->energy, 83.4, 0.3),
        detail);
  BODY_TENSIONADD(b, 40.0, "test");
  BODY_TICK(b, 900.0, FALSE, 12);
  snprintf(detail, sizeof(detail), "tension=%.2f", b->tension);
  check("tension halves in fifteen calm minutes",
        close_to(b->tension, 22.5, 1.0), detail);
  BODY_INVARS(b, line, (int)sizeof(line));
  check("the body line leads with the rested/tired fact",
        strstr(line, "I am rested") == line || strstr(line, "I am a little tired") == line
        || strstr(line, "I am tired") == line, line);
  BODY_DESTROY(b);

  /* --- step 5: the sleep tick (the recovery path) and
     the mood's sleep reset (design v2 sections 7.3 and
     4.5 step 6) --- */
  b = BODY_CREATE();
  b->energy = 40.0;
  b->sleepneed = 70.0;
  BODY_TICK(b, 3600.0, FALSE, 3);
  snprintf(detail, sizeof(detail), "awake hour: energy=%.2f sleepneed=%.2f",
           b->energy, b->sleepneed);
  check("an awake hour never restores: energy falls, sleepneed builds",
        b->energy < 40.0 && b->sleepneed > 70.0, detail);
  double awakeenergy = b->energy;
  double awakesleepneed = b->sleepneed;
  BODY_SLEEPTICK(b, 3600.0);
  snprintf(detail, sizeof(detail), "slept hour: energy=%.2f sleepneed=%.2f",
           b->energy, b->sleepneed);
  check("a slept hour restores at the night rates (energy +100/7.5h, "
        "sleepneed -100/8h)",
        close_to(b->energy, awakeenergy + 100.0 / 7.5, 0.6) &&
        close_to(b->sleepneed, awakesleepneed - 12.5, 0.6), detail);
  BODY_SLEEPTICK(b, 8.0 * 3600.0);
  check("a long sleep clamps at the ends, never past them",
        close_to(b->energy, 100.0, 0.01) && close_to(b->sleepneed, 0.0, 0.6),
        detail);
  BODY_DESTROY(b);

  e = EMOTION_CREATE();
  EMOTION_RAISE(e, "curiosity", 60.0, "test");
  EMOTION_TICK(e, 3600.0);
  char moodname[64];
  int moodbefore = 0;
  EMOTION_MOODSTRONGEST(e, moodname, (int)sizeof(moodname), &moodbefore);
  EMOTION_SLEEPRESET(e);
  int moodafter = 0;
  EMOTION_MOODSTRONGEST(e, moodname, (int)sizeof(moodname), &moodafter);
  snprintf(detail, sizeof(detail), "mood %d -> %d", moodbefore, moodafter);
  check("a night's sleep moves the mood three quarters toward baseline",
        moodbefore > 0 && moodafter <= moodbefore / 4 + 1 &&
        moodafter < moodbefore, detail);
  EMOTION_DESTROY(e);

  /* --- the serialise roundtrip (datamodel 4.7) ---------- */
  e = EMOTION_CREATE();
  EMOTION_RAISE(e, "curiosity", 42.0, "test");
  EMOTION_TICK(e, 120.0);
  char statejson[4096];
  char moodjson[4096];
  BOOL s1 = EMOTION_SERIALISESTATE(e, statejson, (int)sizeof(statejson));
  BOOL s2 = EMOTION_SERIALISEMOOD(e, moodjson, (int)sizeof(moodjson));
  EMOTION *e2 = EMOTION_CREATE();
  long long savedat = EMOTION_DESERIALISESTATE(e2, statejson);
  EMOTION_DESERIALISEMOOD(e2, moodjson);
  char name2[64];
  int intensity2 = 0;
  EMOTION_STRONGEST(e, name, (int)sizeof(name), &intensity);
  BOOL ok2 = EMOTION_STRONGEST(e2, name2, (int)sizeof(name2), &intensity2);
  check("emotion state survives a serialise roundtrip (the state table's payload)",
        s1 && s2 && savedat > 0 && ok2 && strcmp(name, name2) == 0
        && abs(intensity - intensity2) <= 1, name2);
  EMOTION_DESTROY(e);
  EMOTION_DESTROY(e2);

  b = BODY_CREATE();
  BODY_TICK(b, 1800.0, TRUE, 20);
  BODY_TENSIONADD(b, 25.0, "test");
  char bodyjson[2048];
  BOOL s3 = BODY_SERIALISE(b, bodyjson, (int)sizeof(bodyjson));
  BODY *b2 = BODY_CREATE();
  long long bsavedat = BODY_DESERIALISE(b2, bodyjson);
  check("body state survives a serialise roundtrip",
        s3 && bsavedat > 0 && close_to(b2->energy, b->energy, 0.01)
        && close_to(b2->tension, b->tension, 0.01)
        && close_to(b2->socialsaturation, b->socialsaturation, 0.01), "");
  BODY_DESTROY(b);
  BODY_DESTROY(b2);

  LOG_DESTROY();
  printf("\n%d/%d passed\n", passed, passed + failed);
  return failed ? 1 : 0;
}
