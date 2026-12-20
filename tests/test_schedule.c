/*
 * test_schedule - unit tests for the v1 step-5 module
 * (schedule): the sleep and wind-down windows on a
 * wrapping clock, the drives of design v2 section 2.4
 * (their rates, the wish-level crossing and its re-arm,
 * what quiets them, the wake's partial reset), the
 * dead-reckoned walk (Axon's walk speed and heading
 * convention, the arrival tolerance, the rest place),
 * and the serialise roundtrip the residentstate row
 * relies on.
 *
 * The dynamics are functions of elapsed seconds, so the
 * tests tick hours in microseconds - the same calls the
 * brain's one-second step makes, with the design's
 * rates.
 *
 * Build and run (also done by tests/test_brains_resident.py):
 *   cc -std=c11 -Wall -Wextra -Isrc tests/test_schedule.c \
 *      src/schedule.c src/log.c src/commons.c \
 *      src/linkedlist.c -lcjson -lm -o /tmp/test_schedule
 *   /tmp/test_schedule
 *
 * Prints one PASS/FAIL line per check; exit code 0 only
 * when all pass.
 */

#include <stdio.h>
#include <string.h>
#include <math.h>

#include "schedule.h"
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

  /* ---- the windows, on a wrapping clock ---- */
  {
    /* The default day: wind-down 22:30, night 23:00-07:00. */
    SCHEDULE *s = SCHEDULE_CREATE(1380, 480, 30, 900, 70);
    check("window: 22:29 is still the day",
          !SCHEDULE_INWINDDOWN(s, 22 * 60 + 29) &&
          !SCHEDULE_INSLEEP(s, 22 * 60 + 29), detail);
    check("window: 22:30 opens the wind-down, not the night",
          SCHEDULE_INWINDDOWN(s, 22 * 60 + 30) &&
          !SCHEDULE_INSLEEP(s, 22 * 60 + 30), detail);
    check("window: 23:00 opens the night and closes the wind-down",
          SCHEDULE_INSLEEP(s, 23 * 60) &&
          !SCHEDULE_INWINDDOWN(s, 23 * 60), detail);
    check("window: the night wraps past midnight (03:00 is night)",
          SCHEDULE_INSLEEP(s, 3 * 60), detail);
    check("window: 06:59 is still night, 07:00 is morning",
          SCHEDULE_INSLEEP(s, 6 * 60 + 59) &&
          !SCHEDULE_INSLEEP(s, 7 * 60), detail);
    SCHEDULE_DESTROY(s);
  }
  {
    /* A window that does not wrap: 01:00 for two hours. */
    SCHEDULE *s = SCHEDULE_CREATE(60, 120, 15, 900, 70);
    check("window: an unwrapped night opens and closes on its own hours",
          !SCHEDULE_INSLEEP(s, 59) && SCHEDULE_INSLEEP(s, 60) &&
          SCHEDULE_INSLEEP(s, 179) && !SCHEDULE_INSLEEP(s, 180), detail);
    check("window: its wind-down is the quarter hour before",
          SCHEDULE_INWINDDOWN(s, 45) && SCHEDULE_INWINDDOWN(s, 59) &&
          !SCHEDULE_INWINDDOWN(s, 44) && !SCHEDULE_INWINDDOWN(s, 60),
          detail);
    SCHEDULE_DESTROY(s);
  }
  {
    SCHEDULE *s = SCHEDULE_CREATE(1380, 480, 0, 900, 70);
    check("window: no wind-down configured, no wind-down window",
          !SCHEDULE_INWINDDOWN(s, 22 * 60 + 45), detail);
    SCHEDULE_DESTROY(s);
  }

  /* ---- the drives (section 2.4) ---- */
  {
    SCHEDULE *s = SCHEDULE_CREATE(1380, 480, 30, 900, 70);
    check("drives: a fresh clone starts at the baselines",
          close_to(SCHEDULE_DRIVELEVEL(s, SCHEDULE_DRIVE_SOCIAL), 40.0, 0.01) &&
          close_to(SCHEDULE_DRIVELEVEL(s, SCHEDULE_DRIVE_CURIOSITY), 30.0, 0.01) &&
          close_to(SCHEDULE_DRIVELEVEL(s, SCHEDULE_DRIVE_COMPLETION), 20.0, 0.01),
          detail);
    /* One alone hour: social +50 (100 per two hours). */
    int crossed = SCHEDULE_DRIVETICK(s, 3600.0, FALSE, FALSE, 10.0);
    snprintf(detail, sizeof(detail), "social %.1f crossed %d",
             SCHEDULE_DRIVELEVEL(s, SCHEDULE_DRIVE_SOCIAL), crossed);
    check("drives: an alone hour builds the social drive at its rate",
          close_to(SCHEDULE_DRIVELEVEL(s, SCHEDULE_DRIVE_SOCIAL), 90.0, 0.5),
          detail);
    check("drives: crossing the wish level fires once, naming the drive",
          crossed == SCHEDULE_DRIVE_SOCIAL, detail);
    crossed = SCHEDULE_DRIVETICK(s, 600.0, FALSE, FALSE, 10.0);
    check("drives: still above the level, no second crossing",
          crossed == -1, detail);
    /* Company quiets it: an hour in company drains 100. */
    SCHEDULE_DRIVETICK(s, 3600.0, TRUE, FALSE, 10.0);
    check("drives: company quiets the social drive back down",
          close_to(SCHEDULE_DRIVELEVEL(s, SCHEDULE_DRIVE_SOCIAL), 0.0, 0.5),
          detail);
    /* Fallen below level - rearm: it may cross again. */
    crossed = SCHEDULE_DRIVETICK(s, 5400.0, FALSE, FALSE, 10.0);
    check("drives: after falling back, a new crossing fires again",
          crossed == SCHEDULE_DRIVE_SOCIAL, detail);
    /* The rest drive mirrors the body's sleepneed. */
    SCHEDULE_DRIVETICK(s, 1.0, FALSE, FALSE, 55.0);
    check("drives: the rest drive is the sleepneed it mirrors",
          close_to(SCHEDULE_DRIVELEVEL(s, SCHEDULE_DRIVE_REST), 55.0, 0.01),
          detail);
    /* Events quiet curiosity; the wake halves the rest. */
    double before = SCHEDULE_DRIVELEVEL(s, SCHEDULE_DRIVE_CURIOSITY);
    SCHEDULE_DRIVEQUIET(s, SCHEDULE_DRIVE_CURIOSITY, 30.0);
    check("drives: a new experience quiets curiosity by its step",
          close_to(SCHEDULE_DRIVELEVEL(s, SCHEDULE_DRIVE_CURIOSITY),
                   before - 30.0, 0.01), detail);
    double social = SCHEDULE_DRIVELEVEL(s, SCHEDULE_DRIVE_SOCIAL);
    SCHEDULE_DRIVESRESET(s);
    check("drives: the wake's reset halves the drives (rest aside)",
          close_to(SCHEDULE_DRIVELEVEL(s, SCHEDULE_DRIVE_SOCIAL),
                   social * 0.5, 0.01) &&
          close_to(SCHEDULE_DRIVELEVEL(s, SCHEDULE_DRIVE_REST), 55.0, 0.01),
          detail);
    SCHEDULE_DESTROY(s);
  }
  {
    /* Completion only builds while a goal stands open. */
    SCHEDULE *s = SCHEDULE_CREATE(1380, 480, 30, 900, 70);
    SCHEDULE_DRIVETICK(s, 3600.0, FALSE, FALSE, 10.0);
    check("drives: no open goal, completion settles at its baseline",
          close_to(SCHEDULE_DRIVELEVEL(s, SCHEDULE_DRIVE_COMPLETION),
                   20.0, 0.5), detail);
    SCHEDULE_DRIVETICK(s, 3600.0, FALSE, TRUE, 10.0);
    check("drives: an open goal builds completion at its rate",
          close_to(SCHEDULE_DRIVELEVEL(s, SCHEDULE_DRIVE_COMPLETION),
                   40.0, 0.5), detail);
    SCHEDULE_DESTROY(s);
  }

  /* ---- placement and the walk ---- */
  {
    SCHEDULE *s = SCHEDULE_CREATE(1380, 480, 30, 900, 70);
    check("walk: no place seeded, no walk and not home",
          !SCHEDULE_WALKTO(s, 1.0, 1.0, SCHEDULE_WALK_VISIT) &&
          !SCHEDULE_ATHOME(s), detail);
    SCHEDULE_SEEDHOME(s, 5.0, 0.0);
    check("walk: the seed is the rest place, and he stands on it",
          SCHEDULE_ATHOME(s), detail);
    check("walk: a walk to where he stands is no walk",
          !SCHEDULE_WALKTO(s, 5.2, 0.0, SCHEDULE_WALK_VISIT), detail);
    /* The living room of the test worlds: (-5, 0), ten
       metres west - at Axon's 1.6 m/s, some six seconds. */
    check("walk: a real target starts the walk",
          SCHEDULE_WALKTO(s, -5.0, 0.0, SCHEDULE_WALK_VISIT), detail);
    double heading = 0.0;
    BOOL moving = FALSE;
    BOOL arrived = SCHEDULE_WALKSTEP(s, 1.0, &heading, &moving);
    snprintf(detail, sizeof(detail), "est (%.2f, %.2f) heading %.3f",
             s->estx, s->estz, heading);
    check("walk: one second moves him one walk-speed step west",
          moving && !arrived && close_to(s->estx, 3.4, 0.01) &&
          close_to(s->estz, 0.0, 0.01), detail);
    check("walk: the heading faces the target (Axon's convention: "
          "west is -pi/2)",
          close_to(heading, -1.5708, 0.01), detail);
    int guard = 0;
    while(!arrived && guard++ < 20)
    {
      arrived = SCHEDULE_WALKSTEP(s, 1.0, &heading, &moving);
    }
    check("walk: the walk arrives inside its tolerance and stops",
          arrived && !s->walking &&
          close_to(s->estx, -5.0, 0.61) && close_to(s->estz, 0.0, 0.01),
          detail);
    check("walk: the living room is not the rest place",
          !SCHEDULE_ATHOME(s), detail);
    SCHEDULE_WALKTO(s, 5.0, 0.0, SCHEDULE_WALK_REST);
    guard = 0;
    arrived = FALSE;
    while(!arrived && guard++ < 20)
    {
      arrived = SCHEDULE_WALKSTEP(s, 1.0, &heading, &moving);
    }
    check("walk: the walk home ends at home",
          arrived && SCHEDULE_ATHOME(s), detail);
    SCHEDULE_DESTROY(s);
  }

  /* ---- the serialise roundtrip (the residentstate row) ---- */
  {
    SCHEDULE *s = SCHEDULE_CREATE(1380, 480, 30, 900, 70);
    SCHEDULE_SEEDHOME(s, 5.0, 0.0);
    SCHEDULE_SETTIER(s, SCHEDULE_TIER_SLEEPING, 1000.0);
    s->estx = -2.5;
    s->estz = 3.25;
    char buffer[1024];
    check("serialise: the resident state writes",
          SCHEDULE_SERIALISE(s, buffer, (int)sizeof(buffer)), detail);
    SCHEDULE *back = SCHEDULE_CREATE(60, 60, 0, 60, 50);
    long long savedat = SCHEDULE_DESERIALISE(back, buffer);
    snprintf(detail, sizeof(detail), "tier %d at (%.2f, %.2f) savedat %lld",
             back->tier, back->estx, back->estz, savedat);
    check("serialise: tier and place survive the roundtrip, with a save time",
          back->tier == SCHEDULE_TIER_SLEEPING &&
          close_to(back->estx, -2.5, 0.001) &&
          close_to(back->estz, 3.25, 0.001) && savedat > 0, detail);
    check("serialise: a home seeded before the load is not the estimate's "
          "word - the loaded place stands until the welcome reseeds",
          back->hasplace, detail);
    SCHEDULE_DESTROY(s);
    SCHEDULE_DESTROY(back);
    SCHEDULE *empty = SCHEDULE_CREATE(60, 60, 0, 60, 50);
    check("serialise: broken json loads nothing and says so",
          SCHEDULE_DESERIALISE(empty, "not json") == 0 &&
          empty->tier == SCHEDULE_TIER_AWAKE, detail);
    SCHEDULE_DESTROY(empty);
  }

  printf("%d passed, %d failed\n", passed, failed);
  return failed == 0 ? 0 : 1;
}
