#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include "goals.h"
#include "log.h"

/*
 * The goal module's working half: the RAM set, the
 * priority computation, the review cycle's verdicts
 * (create / block / close / adjust), and the prompt
 * slot. Everything here runs on the think worker thread
 * - the brain's main thread only ever reads the rendered
 * slot block, which the think module ferries across
 * under its own lock. Content (goal text, why, reasons)
 * is never logged; ids, counts, statuses and priority
 * numbers are the existence signals.
 */

/* Persist one record through the store: the importance
   column and the reviewedat stamp ride along in
   MEMORY_GOALUPDATE. */
static BOOL GOALS_SAVEONE(GOALS *v, const GOALRECORD *goal)
{
  MEMORYGOAL record;
  memset(&record, 0, sizeof(record));
  record.id = goal->id;
  snprintf(record.lifeowner, sizeof(record.lifeowner), "%s", goal->lifeowner);
  record.importance = goal->importance;
  snprintf(record.horizon, sizeof(record.horizon), "%s", goal->horizon);
  snprintf(record.createdat, sizeof(record.createdat), "%s", goal->createdat);
  snprintf(record.reviewedat, sizeof(record.reviewedat), "%s", goal->reviewedat);
  snprintf(record.text, sizeof(record.text), "%s", goal->text);
  snprintf(record.whytext, sizeof(record.whytext), "%s", goal->whytext);
  record.whysourceid = goal->whysourceid;
  snprintf(record.status, sizeof(record.status), "%s", goal->status);
  snprintf(record.statusreason, sizeof(record.statusreason), "%s",
           goal->statusreason);
  record.priority = goal->priority;
  record.blockedcount = goal->blockedcount;
  snprintf(record.aboutname, sizeof(record.aboutname), "%s", goal->aboutname);
  record.aboutuserid = goal->aboutuserid;
  snprintf(record.kind, sizeof(record.kind), "%s", goal->kind);
  return MEMORY_GOALUPDATE(v->memory, &record);
}

GOALS *GOALS_CREATE(MEMORY *memory, long long cloneid)
{
  if(!memory)
  {
    return NULL;
  }
  GOALS *v = (GOALS *)calloc(1, sizeof(GOALS));
  if(!v)
  {
    return NULL;
  }
  v->memory = memory;
  v->cloneid = cloneid;
  return v;
}

void GOALS_DESTROY(GOALS *v)
{
  free(v);
}

BOOL GOALS_LOAD(GOALS *v)
{
  if(!v)
  {
    return FALSE;
  }
  MEMORYGOAL *records =
    (MEMORYGOAL *)malloc(sizeof(MEMORYGOAL) * GOALS_MAXGOALS);
  if(!records)
  {
    v->broken = TRUE;
    return FALSE;
  }
  int count = MEMORY_GOALSLOAD(v->memory, records, GOALS_MAXGOALS);
  if(count < 0)
  {
    free(records);
    v->broken = TRUE;
    E("goals: the goal set could not be loaded (a payload failed its "
      "tag check); the review step stays off - never read as no goals");
    return FALSE;
  }
  v->count = 0;
  int active = 0;
  for(int i = 0; i < count; i++)
  {
    GOALRECORD *goal = &v->goals[v->count++];
    memset(goal, 0, sizeof(*goal));
    goal->id = records[i].id;
    snprintf(goal->lifeowner, sizeof(goal->lifeowner), "%s",
             records[i].lifeowner);
    goal->importance = records[i].importance;
    snprintf(goal->horizon, sizeof(goal->horizon), "%s", records[i].horizon);
    snprintf(goal->createdat, sizeof(goal->createdat), "%s",
             records[i].createdat);
    snprintf(goal->reviewedat, sizeof(goal->reviewedat), "%s",
             records[i].reviewedat);
    snprintf(goal->text, sizeof(goal->text), "%s", records[i].text);
    snprintf(goal->whytext, sizeof(goal->whytext), "%s", records[i].whytext);
    goal->whysourceid = records[i].whysourceid;
    snprintf(goal->status, sizeof(goal->status), "%s", records[i].status);
    snprintf(goal->statusreason, sizeof(goal->statusreason), "%s",
             records[i].statusreason);
    goal->priority = records[i].priority;
    goal->blockedcount = records[i].blockedcount;
    snprintf(goal->aboutname, sizeof(goal->aboutname), "%s",
             records[i].aboutname);
    goal->aboutuserid = records[i].aboutuserid;
    snprintf(goal->kind, sizeof(goal->kind), "%s", records[i].kind);
    if(strcmp(goal->status, "active") == 0)
    {
      active++;
    }
  }
  free(records);
  v->loaded = TRUE;
  GOALRECORD *top = GOALS_TOP(v);
  E("goals: %d goal(s) loaded, %d active (top goal %lld at priority %.1f)",
    v->count, active, top ? top->id : 0, top ? top->priority : 0.0);
  return TRUE;
}

GOALRECORD *GOALS_FIND(GOALS *v, long long id)
{
  if(!v)
  {
    return NULL;
  }
  for(int i = 0; i < v->count; i++)
  {
    if(v->goals[i].id == id)
    {
      return &v->goals[i];
    }
  }
  return NULL;
}

BOOL GOALS_NAMEPRESENT(const char *presentnames, const char *name)
{
  if(!presentnames || !presentnames[0] || !name || !name[0])
  {
    return FALSE;
  }
  int namelen = (int)strlen(name);
  const char *scan = presentnames;
  while(*scan)
  {
    if(strncasecmp(scan, name, (size_t)namelen) == 0)
    {
      BOOL leftok = scan == presentnames || scan[-1] == ' ' ||
                    scan[-1] == ',' || scan[-1] == '\n';
      char after = scan[namelen];
      BOOL rightok = after == '\0' || after == ' ' || after == ',' ||
                     after == '\n';
      if(leftok && rightok)
      {
        return TRUE;
      }
    }
    scan++;
  }
  return FALSE;
}

/* The horizon read as urgency - "is the moment near?"
   (section 6.1). A horizon the module does not know
   reads as the far one. */
static double GOALS_URGENCY(const char *horizon)
{
  if(strcmp(horizon, "today") == 0)
  {
    return 1.0;
  }
  if(strcmp(horizon, "soon") == 0)
  {
    return 0.6;
  }
  return 0.3;
}

/* "Is the person here?" (section 6.1). A goal that
   waits on nobody is never discounted; a goal whose
   person is absent waits. */
static double GOALS_OPPORTUNITY(const GOALRECORD *goal,
                                const char *presentnames)
{
  if(!goal->aboutname[0])
  {
    return 1.0;
  }
  return GOALS_NAMEPRESENT(presentnames, goal->aboutname) ? 1.0 : 0.4;
}

double GOALS_PRIORITYCOMPUTE(const GOALRECORD *goal,
                             const char *presentnames)
{
  if(!goal)
  {
    return 0.0;
  }
  return (double)goal->importance * GOALS_URGENCY(goal->horizon) *
         GOALS_OPPORTUNITY(goal, presentnames);
}

int GOALS_RESCOREALL(GOALS *v, const char *presentnames)
{
  if(!v || !v->loaded || v->broken)
  {
    return 0;
  }
  int scored = 0;
  for(int i = 0; i < v->count; i++)
  {
    GOALRECORD *goal = &v->goals[i];
    if(strcmp(goal->status, "active") != 0)
    {
      continue;
    }
    double priority = GOALS_PRIORITYCOMPUTE(goal, presentnames);
    double before = goal->priority;
    goal->priority = priority;
    if(!GOALS_SAVEONE(v, goal))
    {
      E("goals: goal %lld could not be re-scored in the store", goal->id);
      continue;
    }
    scored++;
    if(priority > before + 0.05 || priority < before - 0.05)
    {
      E("goals: goal %lld priority %.1f -> %.1f (importance %d, "
        "urgency %.1f, opportunity %.1f)",
        goal->id, before, priority, goal->importance,
        GOALS_URGENCY(goal->horizon),
        GOALS_OPPORTUNITY(goal, presentnames));
    }
  }
  return scored;
}

long long GOALS_CREATEFROMTHOUGHT(GOALS *v, long long sourceid,
                                  const char *sourcetext,
                                  const char *aim, int importance,
                                  const char *horizon,
                                  const char *aboutname,
                                  const char *presentnames)
{
  if(!v || !v->loaded || v->broken)
  {
    return 0;
  }
  if(sourceid <= 0 || !sourcetext || !sourcetext[0] ||
      !aim || !aim[0])
  {
    /* A goal without a reason is not stored (section
       6.1): no source thought, no goal. */
    E("goals: a proposed goal had no source thought or no aim; not stored");
    return 0;
  }
  for(int i = 0; i < v->count; i++)
  {
    if(v->goals[i].whysourceid == sourceid &&
        strcmp(v->goals[i].status, "dropped") != 0 &&
        strcmp(v->goals[i].status, "done") != 0)
    {
      E("goals: thought %lld already stands as goal %lld; not stored twice",
        sourceid, v->goals[i].id);
      return v->goals[i].id;
    }
  }
  if(v->count >= GOALS_MAXGOALS)
  {
    E("goals: the goal set is full (%d); a new goal was not stored",
      GOALS_MAXGOALS);
    return 0;
  }
  if(importance < 1)
  {
    importance = 1;
  }
  if(importance > 100)
  {
    importance = 100;
  }
  const char *safehorizon = "someday";
  if(horizon && (strcmp(horizon, "today") == 0 ||
                 strcmp(horizon, "soon") == 0 ||
                 strcmp(horizon, "someday") == 0))
  {
    safehorizon = horizon;
  }
  GOALRECORD probe;
  memset(&probe, 0, sizeof(probe));
  probe.importance = importance;
  snprintf(probe.horizon, sizeof(probe.horizon), "%s", safehorizon);
  snprintf(probe.aboutname, sizeof(probe.aboutname), "%s",
           aboutname ? aboutname : "");
  double priority = GOALS_PRIORITYCOMPUTE(&probe, presentnames);
  long long id = MEMORY_GOALADD(v->memory, "clone", importance, safehorizon,
                                aim, sourcetext, sourceid, "active",
                                priority, probe.aboutname, 0, "");
  if(id <= 0)
  {
    return 0;
  }
  GOALRECORD *goal = &v->goals[v->count++];
  memset(goal, 0, sizeof(*goal));
  goal->id = id;
  snprintf(goal->lifeowner, sizeof(goal->lifeowner), "clone");
  goal->importance = importance;
  snprintf(goal->horizon, sizeof(goal->horizon), "%s", safehorizon);
  snprintf(goal->text, sizeof(goal->text), "%s", aim);
  snprintf(goal->whytext, sizeof(goal->whytext), "%s", sourcetext);
  goal->whysourceid = sourceid;
  snprintf(goal->status, sizeof(goal->status), "active");
  goal->priority = priority;
  snprintf(goal->aboutname, sizeof(goal->aboutname), "%s", probe.aboutname);
  E("goals: goal %lld created from thought %lld (importance %d, "
    "horizon %s, priority %.1f)",
    id, sourceid, importance, safehorizon, priority);
  return id;
}

long long GOALS_CREATEFROMPROMISE(GOALS *v, long long sourceid,
                                  const char *promisetext,
                                  const char *witnessname,
                                  const char *presentnames)
{
  if(!v || !v->loaded || v->broken)
  {
    return 0;
  }
  if(sourceid <= 0 || !promisetext || !promisetext[0])
  {
    /* A promise goal without its source - the plan
       thought that recorded the words - is not stored,
       exactly as for any goal (section 6.1). */
    E("goals: a promise had no source thought or no words; not stored");
    return 0;
  }
  for(int i = 0; i < v->count; i++)
  {
    if(v->goals[i].whysourceid == sourceid &&
        strcmp(v->goals[i].status, "dropped") != 0 &&
        strcmp(v->goals[i].status, "done") != 0)
    {
      E("goals: thought %lld already stands as goal %lld; not stored twice",
        sourceid, v->goals[i].id);
      return v->goals[i].id;
    }
    if(strcmp(v->goals[i].kind, "promise") == 0 &&
        (strcmp(v->goals[i].status, "active") == 0 ||
         strcmp(v->goals[i].status, "paused") == 0) &&
        strcmp(v->goals[i].text, promisetext) == 0 &&
        strcmp(v->goals[i].aboutname, witnessname ? witnessname : "") == 0)
    {
      /* The same words to the same witness are the same
         promise (section 6.2): it stands once. */
      E("goals: the promise to the same witness already stands as goal %lld; "
        "not stored twice", v->goals[i].id);
      return v->goals[i].id;
    }
  }
  if(v->count >= GOALS_MAXGOALS)
  {
    E("goals: the goal set is full (%d); a promise was not stored",
      GOALS_MAXGOALS);
    return 0;
  }
  GOALRECORD probe;
  memset(&probe, 0, sizeof(probe));
  probe.importance = GOALS_PROMISEIMPORTANCE;
  snprintf(probe.horizon, sizeof(probe.horizon), "soon");
  snprintf(probe.aboutname, sizeof(probe.aboutname), "%s",
           witnessname ? witnessname : "");
  double priority = GOALS_PRIORITYCOMPUTE(&probe, presentnames);
  long long id = MEMORY_GOALADD(v->memory, "clone", GOALS_PROMISEIMPORTANCE,
                                "soon", promisetext, promisetext, sourceid,
                                "active", priority, probe.aboutname, 0,
                                "promise");
  if(id <= 0)
  {
    return 0;
  }
  GOALRECORD *goal = &v->goals[v->count++];
  memset(goal, 0, sizeof(*goal));
  goal->id = id;
  snprintf(goal->lifeowner, sizeof(goal->lifeowner), "clone");
  goal->importance = GOALS_PROMISEIMPORTANCE;
  snprintf(goal->horizon, sizeof(goal->horizon), "soon");
  snprintf(goal->text, sizeof(goal->text), "%s", promisetext);
  snprintf(goal->whytext, sizeof(goal->whytext), "%s", promisetext);
  goal->whysourceid = sourceid;
  snprintf(goal->status, sizeof(goal->status), "active");
  goal->priority = priority;
  snprintf(goal->aboutname, sizeof(goal->aboutname), "%s", probe.aboutname);
  snprintf(goal->kind, sizeof(goal->kind), "promise");
  E("goals: promise goal %lld recorded from thought %lld (importance %d, "
    "horizon soon, priority %.1f)",
    id, sourceid, GOALS_PROMISEIMPORTANCE, priority);
  return id;
}

int GOALS_MARKBLOCKED(GOALS *v, long long id)
{
  GOALRECORD *goal = GOALS_FIND(v, id);
  if(!goal || strcmp(goal->status, "active") != 0)
  {
    return 0;
  }
  goal->blockedcount++;
  int count = goal->blockedcount;
  BOOL fired = count >= 3;
  if(fired)
  {
    /* The frustration is the escalation (section 6.3);
       the counter starts over, so this blocking episode
       raises exactly one frustration. */
    goal->blockedcount = 0;
  }
  if(!GOALS_SAVEONE(v, goal))
  {
    E("goals: goal %lld blocked count could not be saved", id);
    return 0;
  }
  E("goals: goal %lld blocked (count %d of 3%s)", id, count,
    fired ? " - the frustration is due" : "");
  return fired ? 2 : 1;
}

BOOL GOALS_SETSTATUS(GOALS *v, long long id, const char *status,
                     const char *reason)
{
  GOALRECORD *goal = GOALS_FIND(v, id);
  if(!goal || !status)
  {
    return FALSE;
  }
  if(strcmp(status, "active") != 0 && strcmp(status, "paused") != 0 &&
      strcmp(status, "done") != 0 && strcmp(status, "dropped") != 0)
  {
    return FALSE;
  }
  snprintf(goal->status, sizeof(goal->status), "%s", status);
  snprintf(goal->statusreason, sizeof(goal->statusreason), "%s",
           reason ? reason : "");
  if(!GOALS_SAVEONE(v, goal))
  {
    E("goals: goal %lld status could not be saved", id);
    return FALSE;
  }
  E("goals: goal %lld is now %s", id, status);
  return TRUE;
}

BOOL GOALS_SETIMPORTANCE(GOALS *v, long long id, int importance)
{
  GOALRECORD *goal = GOALS_FIND(v, id);
  if(!goal)
  {
    return FALSE;
  }
  if(importance < 1)
  {
    importance = 1;
  }
  if(importance > 100)
  {
    importance = 100;
  }
  if(goal->importance == importance)
  {
    return TRUE;
  }
  int before = goal->importance;
  goal->importance = importance;
  if(!GOALS_SAVEONE(v, goal))
  {
    E("goals: goal %lld importance could not be saved", id);
    return FALSE;
  }
  E("goals: goal %lld importance %d -> %d (the review's adjustment)",
    id, before, importance);
  return TRUE;
}

GOALRECORD *GOALS_TOP(GOALS *v)
{
  if(!v)
  {
    return NULL;
  }
  GOALRECORD *top = NULL;
  for(int i = 0; i < v->count; i++)
  {
    if(strcmp(v->goals[i].status, "active") != 0)
    {
      continue;
    }
    if(!top || v->goals[i].priority > top->priority)
    {
      top = &v->goals[i];
    }
  }
  return top;
}

/* One lowercase word of at least four letters, read
   from *cursor, which advances past it. The bias test's
   notion of a content word - deliberately simpler than
   the blind index's normalisation: it only steers which
   experience is reflected on first, never what is
   stored or found. */
static BOOL GOALS_NEXTWORD(const char **cursor, char *word, int size)
{
  const char *p = *cursor;
  while(*p)
  {
    while(*p && !isalpha((unsigned char)*p))
    {
      p++;
    }
    int length = 0;
    while(p[length] && isalpha((unsigned char)p[length]))
    {
      length++;
    }
    if(length == 0)
    {
      *cursor = p;
      return FALSE;
    }
    if(length >= 4)
    {
      int take = length < size - 1 ? length : size - 1;
      for(int i = 0; i < take; i++)
      {
        word[i] = (char)tolower((unsigned char)p[i]);
      }
      word[take] = '\0';
      *cursor = p + length;
      return TRUE;
    }
    p += length;
  }
  *cursor = p;
  return FALSE;
}

BOOL GOALS_TEXTMATCHES(const char *goaltext, const char *text)
{
  if(!goaltext || !goaltext[0] || !text || !text[0])
  {
    return FALSE;
  }
  char goalword[64];
  const char *goalp = goaltext;
  while(GOALS_NEXTWORD(&goalp, goalword, (int)sizeof(goalword)))
  {
    char textword[64];
    const char *textp = text;
    while(GOALS_NEXTWORD(&textp, textword, (int)sizeof(textword)))
    {
      if(strcmp(goalword, textword) == 0)
      {
        return TRUE;
      }
    }
  }
  return FALSE;
}

void GOALS_SLOTBLOCK(GOALS *v, char *buffer, int size)
{
  if(!buffer || size <= 0)
  {
    return;
  }
  buffer[0] = '\0';
  if(!v || !v->loaded || v->broken)
  {
    return;
  }
  /* The top goals by priority, best first - a bounded
     selection over a small set, sorted by insertion
     into a three-slot podium. */
  GOALRECORD *podium[GOALS_SLOTMAX];
  int podiumcount = 0;
  for(int i = 0; i < v->count; i++)
  {
    GOALRECORD *goal = &v->goals[i];
    if(strcmp(goal->status, "active") != 0)
    {
      continue;
    }
    int place = podiumcount;
    while(place > 0 && podium[place - 1]->priority < goal->priority)
    {
      if(place < GOALS_SLOTMAX)
      {
        podium[place] = podium[place - 1];
      }
      place--;
    }
    if(place < GOALS_SLOTMAX)
    {
      podium[place] = goal;
      if(podiumcount < GOALS_SLOTMAX)
      {
        podiumcount++;
      }
    }
  }
  size_t used = 0;
  for(int i = 0; i < podiumcount; i++)
  {
    /* Step 4: a promise goal is rendered as what it is -
       a word he gave, not a want (section 6.2). */
    const char *lead = strcmp(podium[i]->kind, "promise") == 0
      ? "A promise I made, still standing: "
      : i == 0 ? "What I want most right now: "
               : "Also on my mind: ";
    used += (size_t)snprintf(buffer + used, (size_t)size - used,
                             "%s%s%s", used > 0 ? "\n" : "", lead,
                             podium[i]->text);
    if(used >= (size_t)size)
    {
      break;
    }
  }
}
