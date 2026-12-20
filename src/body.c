#include "body.h"

#include <math.h>
#include <cjson/cJSON.h>

/* The day-scale rates of section 7.3, as numbers: energy
   drains over some fifteen waking hours, sleepneed builds
   over some sixteen, both shaped by the circadian curve
   below (slower in the morning, faster late at night -
   the article's "energy rising and falling on a roughly
   circadian curve"). Pain fades with a half-life of
   twenty minutes, tension with one of fifteen ("decays in
   calm"), warmth returns to neutral over about half an
   hour, and comfort settles toward what pain, tension and
   sleepneed leave of it. Socialsaturation fills over a
   long conversation and empties more slowly alone. */
#define BODY_ENERGYDAY 54000.0     /* 15 h in seconds */
#define BODY_SLEEPDAY 57600.0      /* 16 h in seconds */
#define BODY_PAINHALFLIFE 1200.0
#define BODY_TENSIONHALFLIFE 900.0
#define BODY_WARMTHHALFLIFE 1800.0
#define BODY_COMFORTHALFLIFE 1200.0
#define BODY_SOCIALUP 2.5          /* per minute in company */
#define BODY_SOCIALDOWN 1.5        /* per minute alone */

static double BODY_CLAMP(double value, double low, double high)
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

/* The circadian multiplier of the energy/sleepneed rates:
   the morning is kind, the small hours are not. */
static double BODY_CIRCADIAN(int localhour)
{
  if(localhour >= 6 && localhour <= 10)
  {
    return 0.7;
  }
  if(localhour >= 11 && localhour <= 17)
  {
    return 1.0;
  }
  if(localhour >= 18 && localhour <= 22)
  {
    return 1.3;
  }
  return 1.5;
}

BODY *BODY_CREATE(void)
{
  BODY *v = (BODY *)calloc(1, sizeof(BODY));
  if(!v)
  {
    return NULL;
  }
  /* A fresh clone wakes rested: the baselines a first run
     starts from, until his own stored state replaces them. */
  v->energy = 85.0;
  v->sleepneed = 10.0;
  v->warmth = 0.0;
  v->comfort = 80.0;
  v->pain = 0.0;
  v->tension = 5.0;
  v->socialsaturation = 20.0;
  return v;
}

void BODY_DESTROY(BODY *v)
{
  free(v);
}

void BODY_TICK(BODY *v, double seconds, BOOL incompany, int localhour)
{
  if(!v || seconds <= 0.0)
  {
    return;
  }
  double circadian = BODY_CIRCADIAN(localhour);
  /* Activity spends energy faster than rest (article
     section 9): company is this layer's activity. */
  double activity = incompany ? 1.4 : 1.0;
  v->energy -= seconds * (100.0 / BODY_ENERGYDAY) * circadian * activity;
  v->sleepneed += seconds * (100.0 / BODY_SLEEPDAY) * circadian;

  if(incompany)
  {
    v->socialsaturation += seconds * BODY_SOCIALUP / 60.0;
  }
  else
  {
    v->socialsaturation -= seconds * BODY_SOCIALDOWN / 60.0;
  }

  v->pain *= pow(0.5, seconds / BODY_PAINHALFLIFE);
  v->tension *= pow(0.5, seconds / BODY_TENSIONHALFLIFE);
  v->warmth *= pow(0.5, seconds / BODY_WARMTHHALFLIFE);

  /* Comfort is what posture, seat, pain and tension leave
     (section 7.3); posture and seat are the world layer's,
     so pain, tension and deep sleepneed are what move it
     here, and it settles toward them slowly. */
  double target = 85.0 - v->pain * 0.5 - v->tension * 0.3
                  - (v->sleepneed > 50.0 ? (v->sleepneed - 50.0) * 0.3 : 0.0);
  target = BODY_CLAMP(target, 0.0, 100.0);
  v->comfort += (target - v->comfort) * (1.0 - pow(0.5, seconds / BODY_COMFORTHALFLIFE));

  v->energy = BODY_CLAMP(v->energy, 0.0, 100.0);
  v->sleepneed = BODY_CLAMP(v->sleepneed, 0.0, 100.0);
  v->warmth = BODY_CLAMP(v->warmth, -50.0, 50.0);
  v->comfort = BODY_CLAMP(v->comfort, 0.0, 100.0);
  v->pain = BODY_CLAMP(v->pain, 0.0, 100.0);
  v->tension = BODY_CLAMP(v->tension, 0.0, 100.0);
  v->socialsaturation = BODY_CLAMP(v->socialsaturation, 0.0, 100.0);
}

/* The night-scale recovery rates of the sleep tick:
   energy restored over some seven and a half hours of
   sleep, sleepneed cleared over some eight - the mirror
   of the awake day's fifteen and sixteen, as a night's
   sleep answers a day's wakefulness. */
#define BODY_ENERGYNIGHT 27000.0   /* 7.5 h in seconds */
#define BODY_SLEEPNIGHT 28800.0    /* 8 h in seconds */

void BODY_SLEEPTICK(BODY *v, double seconds)
{
  if(!v || seconds <= 0.0)
  {
    return;
  }
  v->energy += seconds * (100.0 / BODY_ENERGYNIGHT);
  v->sleepneed -= seconds * (100.0 / BODY_SLEEPNIGHT);
  /* Alone in the night: company drains off him. */
  v->socialsaturation -= seconds * BODY_SOCIALDOWN / 60.0;

  v->pain *= pow(0.5, seconds / BODY_PAINHALFLIFE);
  v->tension *= pow(0.5, seconds / BODY_TENSIONHALFLIFE);
  v->warmth *= pow(0.5, seconds / BODY_WARMTHHALFLIFE);

  /* Comfort at rest: what pain and tension leave of it,
     with no sleepneed term - sleep is paying that off. */
  double target = 85.0 - v->pain * 0.5 - v->tension * 0.3;
  target = BODY_CLAMP(target, 0.0, 100.0);
  v->comfort += (target - v->comfort) * (1.0 - pow(0.5, seconds / BODY_COMFORTHALFLIFE));

  v->energy = BODY_CLAMP(v->energy, 0.0, 100.0);
  v->sleepneed = BODY_CLAMP(v->sleepneed, 0.0, 100.0);
  v->warmth = BODY_CLAMP(v->warmth, -50.0, 50.0);
  v->comfort = BODY_CLAMP(v->comfort, 0.0, 100.0);
  v->pain = BODY_CLAMP(v->pain, 0.0, 100.0);
  v->tension = BODY_CLAMP(v->tension, 0.0, 100.0);
  v->socialsaturation = BODY_CLAMP(v->socialsaturation, 0.0, 100.0);
}

void BODY_TENSIONADD(BODY *v, double delta, const char *reason)
{
  if(!v || delta == 0.0)
  {
    return;
  }
  v->tension = BODY_CLAMP(v->tension + delta, 0.0, 100.0);
  E("body: tension %+.0f -> %.0f (%s)", delta, v->tension, reason ? reason : "event");
}

void BODY_PAINADD(BODY *v, double delta, const char *reason)
{
  if(!v || delta == 0.0)
  {
    return;
  }
  v->pain = BODY_CLAMP(v->pain + delta, 0.0, 100.0);
  E("body: pain %+.0f -> %.0f (%s)", delta, v->pain, reason ? reason : "event");
}

void BODY_WARMTHADD(BODY *v, double delta, const char *reason)
{
  if(!v || delta == 0.0)
  {
    return;
  }
  v->warmth = BODY_CLAMP(v->warmth + delta, -50.0, 50.0);
  E("body: warmth %+.0f -> %.0f (%s)", delta, v->warmth, reason ? reason : "event");
}

void BODY_COMFORTADD(BODY *v, double delta, const char *reason)
{
  if(!v || delta == 0.0)
  {
    return;
  }
  v->comfort = BODY_CLAMP(v->comfort + delta, 0.0, 100.0);
  E("body: comfort %+.0f -> %.0f (%s)", delta, v->comfort, reason ? reason : "event");
}

void BODY_INVARS(BODY *v, char *buffer, int size)
{
  if(!buffer || size <= 0)
  {
    return;
  }
  buffer[0] = '\0';
  if(!v)
  {
    snprintf(buffer, (size_t)size, "I am rested.");
    return;
  }

  /* The lead clause is always the rested/tired fact; then
     the two most notable other facts, in the priority
     pain, sleep, tension, warmth, comfort, company. */
  char clauses[3][96];
  int count = 0;
  if(v->energy >= 60.0)
  {
    snprintf(clauses[count++], 96, "I am rested");
  }
  else if(v->energy >= 35.0)
  {
    snprintf(clauses[count++], 96, "I am a little tired");
  }
  else if(v->energy >= 15.0)
  {
    snprintf(clauses[count++], 96, "I am tired");
  }
  else
  {
    snprintf(clauses[count++], 96, "I am exhausted");
  }

  if(count < 3 && v->pain >= 50.0)
  {
    snprintf(clauses[count++], 96, "I am in real pain");
  }
  else if(count < 3 && v->pain >= 20.0)
  {
    snprintf(clauses[count++], 96, "I am in pain");
  }
  else if(count < 3 && v->pain >= 5.0)
  {
    snprintf(clauses[count++], 96, "I hurt a little");
  }

  if(count < 3 && v->sleepneed >= 70.0)
  {
    snprintf(clauses[count++], 96, "I am very sleepy");
  }
  else if(count < 3 && v->sleepneed >= 45.0)
  {
    snprintf(clauses[count++], 96, "I am getting sleepy");
  }

  if(count < 3 && v->tension >= 60.0)
  {
    snprintf(clauses[count++], 96, "I feel very tense");
  }
  else if(count < 3 && v->tension >= 30.0)
  {
    snprintf(clauses[count++], 96, "I feel a little tense");
  }

  if(count < 3 && v->warmth <= -20.0)
  {
    snprintf(clauses[count++], 96, "I feel cold");
  }
  else if(count < 3 && v->warmth <= -8.0)
  {
    snprintf(clauses[count++], 96, "I feel a bit chilly");
  }
  else if(count < 3 && v->warmth >= 25.0)
  {
    snprintf(clauses[count++], 96, "I feel too warm");
  }
  else if(count < 3 && v->warmth >= 12.0)
  {
    snprintf(clauses[count++], 96, "I feel pleasantly warm");
  }

  if(count < 3 && v->comfort <= 35.0)
  {
    snprintf(clauses[count++], 96, "I am uncomfortable");
  }

  if(count < 3 && v->socialsaturation >= 70.0)
  {
    snprintf(clauses[count++], 96, "I have had a lot of company");
  }
  else if(count < 3 && v->socialsaturation <= 8.0)
  {
    snprintf(clauses[count++], 96, "I have been alone for a while");
  }

  char joined[320] = "";
  for(int i = 0; i < count; i++)
  {
    if(i > 0)
    {
      strncat(joined, "; ", sizeof(joined) - strlen(joined) - 1);
    }
    strncat(joined, clauses[i], sizeof(joined) - strlen(joined) - 1);
  }
  if(joined[0] >= 'a' && joined[0] <= 'z')
  {
    joined[0] = (char)(joined[0] - 'a' + 'A');
  }
  snprintf(buffer, (size_t)size, "%s.", joined);
}

BOOL BODY_SERIALISE(BODY *v, char *buffer, int size)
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
  cJSON_AddNumberToObject(json, "energy", v->energy);
  cJSON_AddNumberToObject(json, "sleepneed", v->sleepneed);
  cJSON_AddNumberToObject(json, "warmth", v->warmth);
  cJSON_AddNumberToObject(json, "comfort", v->comfort);
  cJSON_AddNumberToObject(json, "pain", v->pain);
  cJSON_AddNumberToObject(json, "tension", v->tension);
  cJSON_AddNumberToObject(json, "socialsaturation", v->socialsaturation);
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

long long BODY_DESERIALISE(BODY *v, const char *json)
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
  struct {
    const char *name;
    double *field;
    double low;
    double high;
  } fields[7] = {
    {"energy", &v->energy, 0.0, 100.0},
    {"sleepneed", &v->sleepneed, 0.0, 100.0},
    {"warmth", &v->warmth, -50.0, 50.0},
    {"comfort", &v->comfort, 0.0, 100.0},
    {"pain", &v->pain, 0.0, 100.0},
    {"tension", &v->tension, 0.0, 100.0},
    {"socialsaturation", &v->socialsaturation, 0.0, 100.0}
  };
  for(int i = 0; i < 7; i++)
  {
    cJSON *value = cJSON_GetObjectItemCaseSensitive(parsed, fields[i].name);
    if(cJSON_IsNumber(value))
    {
      *fields[i].field = BODY_CLAMP(value->valuedouble, fields[i].low, fields[i].high);
    }
  }
  cJSON_Delete(parsed);
  return savedat;
}
