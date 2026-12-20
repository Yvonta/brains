#include "schedule.h"

#include <math.h>
#include <cjson/cJSON.h>

/* The drives' day-scale rates (design v2 section 2.4
   gives the drives and what quiets them, not numbers):
   the social drive builds over some two alone hours and
   company quiets it over one; curiosity builds over six
   hours and is quieted by events, not by this tick;
   completion builds over five hours while a goal stands
   open and settles back toward its baseline when none
   does. The baselines are a fresh clone's morning: some
   wish for company, some curiosity, little unfinished
   business. */
#define SCHEDULE_SOCIALUP 7200.0      /* seconds alone for 0..100 */
#define SCHEDULE_SOCIALDOWN 3600.0    /* seconds in company to quiet */
#define SCHEDULE_CURIOSITYUP 21600.0
#define SCHEDULE_COMPLETIONUP 18000.0
#define SCHEDULE_COMPLETIONBASE 20.0
#define SCHEDULE_REARM 10.0           /* fall this far below the level to re-arm */

/* Axon's walk speed (its reality rules' decided
   default, 1.6 m/s) and the arrival tolerance of a
   walk: the estimate's numbers, mirroring the wire's
   truth as closely as dead reckoning can. */
#define SCHEDULE_WALKSPEED 1.6
#define SCHEDULE_ARRIVE 0.6
#define SCHEDULE_HOME 0.75

static double SCHEDULE_CLAMP(double value, double low, double high)
{
  if(value < low)
  {
    return low;
  }
  if(value > high)
  {
    return high;
  }
  return value;
}

static const char *SCHEDULE_DRIVENAMES[SCHEDULE_DRIVECOUNT] = {
  "social", "curiosity", "rest", "completion"
};

SCHEDULE *SCHEDULE_CREATE(int sleepstart, int sleepminutes,
                          int winddownminutes, int dozeafterseconds,
                          int wishlevel)
{
  SCHEDULE *v = (SCHEDULE *)calloc(1, sizeof(SCHEDULE));
  if(!v)
  {
    return NULL;
  }
  v->sleepstart = sleepstart;
  v->sleepminutes = sleepminutes;
  v->winddownminutes = winddownminutes;
  v->dozeafterseconds = dozeafterseconds;
  v->wishlevel = wishlevel;
  v->tier = SCHEDULE_TIER_AWAKE;
  v->drives[SCHEDULE_DRIVE_SOCIAL] = 40.0;
  v->drives[SCHEDULE_DRIVE_CURIOSITY] = 30.0;
  v->drives[SCHEDULE_DRIVE_REST] = 10.0;
  v->drives[SCHEDULE_DRIVE_COMPLETION] = SCHEDULE_COMPLETIONBASE;
  for(int i = 0; i < SCHEDULE_DRIVECOUNT; i++)
  {
    v->drivearmed[i] = TRUE;
  }
  return v;
}

void SCHEDULE_DESTROY(SCHEDULE *v)
{
  free(v);
}

const char *SCHEDULE_TIERNAME(int tier)
{
  switch(tier)
  {
    case SCHEDULE_TIER_DOZING:
      return "dozing";
    case SCHEDULE_TIER_WINDDOWN:
      return "winding down";
    case SCHEDULE_TIER_SLEEPING:
      return "sleeping";
    default:
      return "awake";
  }
}

/* Is `minutes` inside the window that opens at `start`
   and runs `length` minutes, on a clock that wraps at
   midnight? A zero-length window is never open. */
static BOOL SCHEDULE_INWINDOW(int start, int length, int minutes)
{
  if(length <= 0)
  {
    return FALSE;
  }
  if(length >= 1440)
  {
    return TRUE;
  }
  int at = (minutes - start) % 1440;
  if(at < 0)
  {
    at += 1440;
  }
  return at < length;
}

BOOL SCHEDULE_INSLEEP(SCHEDULE *v, int minutes)
{
  if(!v)
  {
    return FALSE;
  }
  return SCHEDULE_INWINDOW(v->sleepstart, v->sleepminutes, minutes);
}

BOOL SCHEDULE_INWINDDOWN(SCHEDULE *v, int minutes)
{
  if(!v || v->winddownminutes <= 0)
  {
    return FALSE;
  }
  int start = (v->sleepstart - v->winddownminutes) % 1440;
  if(start < 0)
  {
    start += 1440;
  }
  return SCHEDULE_INWINDOW(start, v->winddownminutes, minutes);
}

void SCHEDULE_SETTIER(SCHEDULE *v, int tier, double now)
{
  if(!v)
  {
    return;
  }
  v->tier = tier;
  v->tierat = now;
}

int SCHEDULE_DRIVETICK(SCHEDULE *v, double seconds, BOOL incompany,
                       BOOL hasgoal, double sleepneed)
{
  if(!v || seconds <= 0.0)
  {
    return -1;
  }
  double before[SCHEDULE_DRIVECOUNT];
  for(int i = 0; i < SCHEDULE_DRIVECOUNT; i++)
  {
    before[i] = v->drives[i];
  }

  if(incompany)
  {
    v->drives[SCHEDULE_DRIVE_SOCIAL] -= seconds * (100.0 / SCHEDULE_SOCIALDOWN);
  }
  else
  {
    v->drives[SCHEDULE_DRIVE_SOCIAL] += seconds * (100.0 / SCHEDULE_SOCIALUP);
  }
  v->drives[SCHEDULE_DRIVE_CURIOSITY] += seconds * (100.0 / SCHEDULE_CURIOSITYUP);
  /* The rest drive is the body's sleepneed in drive
     form (section 2.4: quieted by rest and sleep - the
     sleep itself settles the number it mirrors). */
  v->drives[SCHEDULE_DRIVE_REST] = sleepneed;
  if(hasgoal)
  {
    v->drives[SCHEDULE_DRIVE_COMPLETION] += seconds * (100.0 / SCHEDULE_COMPLETIONUP);
  }
  else if(v->drives[SCHEDULE_DRIVE_COMPLETION] > SCHEDULE_COMPLETIONBASE)
  {
    v->drives[SCHEDULE_DRIVE_COMPLETION] -= seconds * (100.0 / SCHEDULE_CURIOSITYUP);
  }

  int crossed = -1;
  for(int i = 0; i < SCHEDULE_DRIVECOUNT; i++)
  {
    v->drives[i] = SCHEDULE_CLAMP(v->drives[i], 0.0, 100.0);
    if(v->drives[i] < (double)v->wishlevel - SCHEDULE_REARM)
    {
      v->drivearmed[i] = TRUE;
    }
    if(crossed < 0 && v->drivearmed[i] &&
        before[i] < (double)v->wishlevel &&
        v->drives[i] >= (double)v->wishlevel)
    {
      crossed = i;
      v->drivearmed[i] = FALSE;
    }
  }
  return crossed;
}

double SCHEDULE_DRIVELEVEL(SCHEDULE *v, int drive)
{
  if(!v || drive < 0 || drive >= SCHEDULE_DRIVECOUNT)
  {
    return 0.0;
  }
  return v->drives[drive];
}

const char *SCHEDULE_DRIVENAME(int drive)
{
  if(drive < 0 || drive >= SCHEDULE_DRIVECOUNT)
  {
    return "";
  }
  return SCHEDULE_DRIVENAMES[drive];
}

void SCHEDULE_DRIVEQUIET(SCHEDULE *v, int drive, double amount)
{
  if(!v || drive < 0 || drive >= SCHEDULE_DRIVECOUNT || amount <= 0.0)
  {
    return;
  }
  v->drives[drive] = SCHEDULE_CLAMP(v->drives[drive] - amount, 0.0, 100.0);
}

void SCHEDULE_DRIVESRESET(SCHEDULE *v)
{
  if(!v)
  {
    return;
  }
  v->drives[SCHEDULE_DRIVE_SOCIAL] *= 0.5;
  v->drives[SCHEDULE_DRIVE_CURIOSITY] *= 0.5;
  v->drives[SCHEDULE_DRIVE_COMPLETION] *= 0.5;
}

void SCHEDULE_SEEDHOME(SCHEDULE *v, double x, double z)
{
  if(!v)
  {
    return;
  }
  v->homex = x;
  v->homez = z;
  v->estx = x;
  v->estz = z;
  v->hasplace = TRUE;
  v->walking = FALSE;
  v->targetkind = SCHEDULE_WALK_NONE;
}

BOOL SCHEDULE_ATHOME(SCHEDULE *v)
{
  if(!v || !v->hasplace)
  {
    return FALSE;
  }
  double dx = v->estx - v->homex;
  double dz = v->estz - v->homez;
  return sqrt(dx * dx + dz * dz) <= SCHEDULE_HOME;
}

BOOL SCHEDULE_WALKTO(SCHEDULE *v, double x, double z, int kind)
{
  if(!v || !v->hasplace)
  {
    return FALSE;
  }
  double dx = x - v->estx;
  double dz = z - v->estz;
  if(sqrt(dx * dx + dz * dz) <= SCHEDULE_ARRIVE)
  {
    return FALSE;
  }
  v->targetx = x;
  v->targetz = z;
  v->targetkind = kind;
  v->walking = TRUE;
  return TRUE;
}

void SCHEDULE_STOPWALK(SCHEDULE *v)
{
  if(!v)
  {
    return;
  }
  v->walking = FALSE;
  v->targetkind = SCHEDULE_WALK_NONE;
}

BOOL SCHEDULE_WALKSTEP(SCHEDULE *v, double seconds, double *heading,
                       BOOL *moving)
{
  if(moving)
  {
    *moving = FALSE;
  }
  if(!v || !v->walking || seconds <= 0.0)
  {
    return FALSE;
  }
  double dx = v->targetx - v->estx;
  double dz = v->targetz - v->estz;
  double dist = sqrt(dx * dx + dz * dz);
  if(dist <= SCHEDULE_ARRIVE)
  {
    v->walking = FALSE;
    v->targetkind = SCHEDULE_WALK_NONE;
    return TRUE;
  }
  if(heading)
  {
    /* Axon's convention: heading 0 faces -z, and the
       brain's face-speaker formula is atan2(dx, -dz). */
    *heading = atan2(dx, -dz);
  }
  double step = SCHEDULE_WALKSPEED * seconds;
  if(step > dist)
  {
    step = dist;
  }
  v->estx += dx / dist * step;
  v->estz += dz / dist * step;
  if(moving)
  {
    *moving = TRUE;
  }
  return FALSE;
}

BOOL SCHEDULE_SERIALISE(SCHEDULE *v, char *buffer, int size)
{
  if(!v || !buffer || size <= 0)
  {
    return FALSE;
  }
  cJSON *json = cJSON_CreateObject();
  if(!json)
  {
    return FALSE;
  }
  cJSON_AddNumberToObject(json, "tier", (double)v->tier);
  cJSON_AddNumberToObject(json, "estx", v->estx);
  cJSON_AddNumberToObject(json, "estz", v->estz);
  cJSON_AddNumberToObject(json, "savedat", (double)time(NULL));
  char *printed = cJSON_PrintUnformatted(json);
  cJSON_Delete(json);
  if(!printed)
  {
    return FALSE;
  }
  snprintf(buffer, (size_t)size, "%s", printed);
  free(printed);
  return TRUE;
}

long long SCHEDULE_DESERIALISE(SCHEDULE *v, const char *json)
{
  if(!v || !json)
  {
    return 0;
  }
  cJSON *parsed = cJSON_Parse(json);
  if(!parsed)
  {
    return 0;
  }
  long long savedat = 0;
  cJSON *saved = cJSON_GetObjectItemCaseSensitive(parsed, "savedat");
  if(cJSON_IsNumber(saved))
  {
    savedat = (long long)saved->valuedouble;
  }
  cJSON *tier = cJSON_GetObjectItemCaseSensitive(parsed, "tier");
  if(cJSON_IsNumber(tier))
  {
    int value = (int)tier->valuedouble;
    if(value >= SCHEDULE_TIER_AWAKE && value <= SCHEDULE_TIER_SLEEPING)
    {
      v->tier = value;
    }
  }
  cJSON *estx = cJSON_GetObjectItemCaseSensitive(parsed, "estx");
  cJSON *estz = cJSON_GetObjectItemCaseSensitive(parsed, "estz");
  if(cJSON_IsNumber(estx) && cJSON_IsNumber(estz))
  {
    v->estx = estx->valuedouble;
    v->estz = estz->valuedouble;
    v->hasplace = TRUE;
  }
  cJSON_Delete(parsed);
  return savedat;
}
