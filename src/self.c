#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <cjson/cJSON.h>

#include "self.h"
#include "log.h"

/* self - the clone's picture of himself (v2 layer 7,
   design v2 section 8). The header carries the design;
   this file is the three stores of the self - the fact
   cache, the traits state row, the two narrative state
   rows - plus the consolidation cursor, and the two
   renders (the prompt block and the review's trait
   listing). Everything personal is read and written
   through memory.c, encrypted; what this module adds is
   the rules: the trait evidence rule, the two volumes
   kept apart, and the cursor that lets a night's work
   resume where it stopped. */

/* Read one state row as parsed JSON: 1 and *out set
   when the row exists and decrypts, 0 when there is no
   row, -1 when the row does not decrypt - the caller
   resets that one state to its empty baseline and logs
   it, per datamodel section 4.7. */
static int SELF_STATEJSON(SELF *v, const char *key, cJSON **out)
{
  *out = NULL;
  char *plain = NULL;
  int found = MEMORY_STATEGET(v->memory, key, &plain);
  if(found != 1)
  {
    return found;
  }
  cJSON *json = plain ? cJSON_Parse(plain) : NULL;
  free(plain);
  if(!json)
  {
    return -1;
  }
  *out = json;
  return 1;
}

static BOOL SELF_STATESAVE(SELF *v, const char *key, cJSON *json)
{
  char *plain = cJSON_PrintUnformatted(json);
  if(!plain)
  {
    return FALSE;
  }
  BOOL ok = MEMORY_STATESET(v->memory, key, plain);
  free(plain);
  return ok;
}

/* Append ids to a list, skipping duplicates and the
   non-positive. Returns the new count. */
static int SELF_IDSMERGE(long long *list, int count, int cap,
                         const long long *ids, int idcount)
{
  for(int i = 0; i < idcount; i++)
  {
    if(ids[i] <= 0)
    {
      continue;
    }
    BOOL known = FALSE;
    for(int j = 0; j < count; j++)
    {
      if(list[j] == ids[i])
      {
        known = TRUE;
        break;
      }
    }
    if(!known && count < cap)
    {
      list[count++] = ids[i];
    }
  }
  return count;
}

/* How many separate calendar days the given experience
   ids span, resolved from the store itself - the trait
   rule counts days, and it counts them from the
   records, so nothing a caller cached can stand in for
   a day that never happened. */
static int SELF_DISTINCTDAYS(SELF *v, const long long *ids, int count)
{
  char days[SELF_TRAITEVIDENCE][16];
  int daycount = 0;
  for(int i = 0; i < count; i++)
  {
    char day[16] = "";
    if(!MEMORY_EXPERIENCEDAY(v->memory, ids[i], day, (int)sizeof(day)))
    {
      continue;
    }
    BOOL known = FALSE;
    for(int j = 0; j < daycount; j++)
    {
      if(strcmp(days[j], day) == 0)
      {
        known = TRUE;
        break;
      }
    }
    if(!known && daycount < SELF_TRAITEVIDENCE)
    {
      snprintf(days[daycount], sizeof(days[daycount]), "%s", day);
      daycount++;
    }
  }
  return daycount;
}

static SELFTRAIT *SELF_TRAITFIND(SELF *v, const char *name)
{
  for(int i = 0; i < v->traitcount; i++)
  {
    if(strcasecmp(v->traits[i].name, name) == 0)
    {
      return &v->traits[i];
    }
  }
  return NULL;
}

/* Persist the whole trait set into its state row: the
   strengths, the evidence behind them, the evidence
   still gathering in each direction, and the full
   change history - one row, written whole, as the state
   table's rows are. */
static BOOL SELF_TRAITSSAVE(SELF *v)
{
  cJSON *root = cJSON_CreateObject();
  if(!root)
  {
    return FALSE;
  }
  cJSON *traits = cJSON_AddArrayToObject(root, "traits");
  if(traits)
  {
    for(int i = 0; i < v->traitcount; i++)
    {
      SELFTRAIT *trait = &v->traits[i];
      cJSON *entry = cJSON_CreateObject();
      if(!entry)
      {
        continue;
      }
      cJSON_AddStringToObject(entry, "name", trait->name);
      cJSON_AddNumberToObject(entry, "strength", trait->strength);
      cJSON *evidence = cJSON_AddArrayToObject(entry, "evidence");
      if(evidence)
      {
        for(int j = 0; j < trait->evidencecount; j++)
        {
          cJSON_AddItemToArray(evidence,
                               cJSON_CreateNumber((double)trait->evidence[j]));
        }
      }
      cJSON *pendingup = cJSON_AddArrayToObject(entry, "pendingup");
      if(pendingup)
      {
        for(int j = 0; j < trait->pendingupcount; j++)
        {
          cJSON_AddItemToArray(pendingup,
                               cJSON_CreateNumber((double)trait->pendingup[j]));
        }
      }
      cJSON *pendingdown = cJSON_AddArrayToObject(entry, "pendingdown");
      if(pendingdown)
      {
        for(int j = 0; j < trait->pendingdowncount; j++)
        {
          cJSON_AddItemToArray(pendingdown,
                               cJSON_CreateNumber((double)trait->pendingdown[j]));
        }
      }
      cJSON *history = cJSON_AddArrayToObject(entry, "history");
      if(history)
      {
        for(int j = 0; j < trait->historycount; j++)
        {
          SELFTRAITHISTORY *change = &trait->history[j];
          cJSON *item = cJSON_CreateObject();
          if(!item)
          {
            continue;
          }
          cJSON_AddNumberToObject(item, "old", change->oldstrength);
          cJSON_AddNumberToObject(item, "new", change->newstrength);
          cJSON_AddStringToObject(item, "when", change->when);
          cJSON *ids = cJSON_AddArrayToObject(item, "experienceids");
          if(ids)
          {
            for(int k = 0; k < change->evidencecount; k++)
            {
              cJSON_AddItemToArray(ids,
                                   cJSON_CreateNumber((double)change->evidenceids[k]));
            }
          }
          cJSON_AddItemToArray(history, item);
        }
      }
      cJSON_AddItemToArray(traits, entry);
    }
  }
  BOOL ok = SELF_STATESAVE(v, "traits", root);
  cJSON_Delete(root);
  return ok;
}

static void SELF_TRAITSLOAD(SELF *v)
{
  v->traitcount = 0;
  cJSON *root = NULL;
  int found = SELF_STATEJSON(v, "traits", &root);
  if(found == -1)
  {
    E("self: the traits state does not decrypt; starting with an empty "
      "trait set (the rest of the self is untouched)");
    return;
  }
  if(found != 1 || !root)
  {
    return;
  }
  cJSON *traits = cJSON_GetObjectItemCaseSensitive(root, "traits");
  if(traits && cJSON_IsArray(traits))
  {
    int count = cJSON_GetArraySize(traits);
    for(int i = 0; i < count && v->traitcount < SELF_MAXTRAITS; i++)
    {
      cJSON *entry = cJSON_GetArrayItem(traits, i);
      if(!entry)
      {
        continue;
      }
      SELFTRAIT *trait = &v->traits[v->traitcount];
      memset(trait, 0, sizeof(*trait));
      trait->strength = SELF_TRAITBASE;
      cJSON *value = NULL;
      if((value = cJSON_GetObjectItemCaseSensitive(entry, "name")) && cJSON_IsString(value))
      {
        snprintf(trait->name, sizeof(trait->name), "%s", value->valuestring);
      }
      if(!trait->name[0])
      {
        continue;
      }
      if((value = cJSON_GetObjectItemCaseSensitive(entry, "strength")) && cJSON_IsNumber(value))
      {
        trait->strength = (int)value->valuedouble;
      }
      cJSON *ids = NULL;
      if((ids = cJSON_GetObjectItemCaseSensitive(entry, "evidence")) && cJSON_IsArray(ids))
      {
        int n = cJSON_GetArraySize(ids);
        for(int j = 0; j < n && trait->evidencecount < SELF_TRAITEVIDENCE; j++)
        {
          cJSON *item = cJSON_GetArrayItem(ids, j);
          if(item && cJSON_IsNumber(item))
          {
            trait->evidence[trait->evidencecount++] = (long long)item->valuedouble;
          }
        }
      }
      if((ids = cJSON_GetObjectItemCaseSensitive(entry, "pendingup")) && cJSON_IsArray(ids))
      {
        int n = cJSON_GetArraySize(ids);
        for(int j = 0; j < n && trait->pendingupcount < SELF_TRAITEVIDENCE; j++)
        {
          cJSON *item = cJSON_GetArrayItem(ids, j);
          if(item && cJSON_IsNumber(item))
          {
            trait->pendingup[trait->pendingupcount++] = (long long)item->valuedouble;
          }
        }
      }
      if((ids = cJSON_GetObjectItemCaseSensitive(entry, "pendingdown")) && cJSON_IsArray(ids))
      {
        int n = cJSON_GetArraySize(ids);
        for(int j = 0; j < n && trait->pendingdowncount < SELF_TRAITEVIDENCE; j++)
        {
          cJSON *item = cJSON_GetArrayItem(ids, j);
          if(item && cJSON_IsNumber(item))
          {
            trait->pendingdown[trait->pendingdowncount++] = (long long)item->valuedouble;
          }
        }
      }
      cJSON *history = cJSON_GetObjectItemCaseSensitive(entry, "history");
      if(history && cJSON_IsArray(history))
      {
        int n = cJSON_GetArraySize(history);
        for(int j = 0; j < n && trait->historycount < SELF_TRAITHISTORY; j++)
        {
          cJSON *item = cJSON_GetArrayItem(history, j);
          if(!item)
          {
            continue;
          }
          SELFTRAITHISTORY *change = &trait->history[trait->historycount];
          memset(change, 0, sizeof(*change));
          if((value = cJSON_GetObjectItemCaseSensitive(item, "old")) && cJSON_IsNumber(value))
          {
            change->oldstrength = (int)value->valuedouble;
          }
          if((value = cJSON_GetObjectItemCaseSensitive(item, "new")) && cJSON_IsNumber(value))
          {
            change->newstrength = (int)value->valuedouble;
          }
          if((value = cJSON_GetObjectItemCaseSensitive(item, "when")) && cJSON_IsString(value))
          {
            snprintf(change->when, sizeof(change->when), "%s", value->valuestring);
          }
          cJSON *changeids =
            cJSON_GetObjectItemCaseSensitive(item, "experienceids");
          if(changeids && cJSON_IsArray(changeids))
          {
            int m = cJSON_GetArraySize(changeids);
            for(int k = 0; k < m && change->evidencecount < SELF_TRAITEVIDENCE; k++)
            {
              cJSON *one = cJSON_GetArrayItem(changeids, k);
              if(one && cJSON_IsNumber(one))
              {
                change->evidenceids[change->evidencecount++] =
                  (long long)one->valuedouble;
              }
            }
          }
          trait->historycount++;
        }
      }
      v->traitcount++;
    }
  }
  cJSON_Delete(root);
  if(v->traitcount > 0)
  {
    E("self: %d character trait(s) loaded", v->traitcount);
  }
}

/* Load one narrative volume. When createempty is set
   and the row does not exist, the empty volume is
   written - volume 1 exists-but-empty for a clone
   without a biography, as the design has it. */
static void SELF_NARRATIVELOAD(SELF *v, const char *key,
                               SELFNARRATIVEENTRY *entries, int *count,
                               BOOL createempty)
{
  *count = 0;
  cJSON *root = NULL;
  int found = SELF_STATEJSON(v, key, &root);
  if(found == -1)
  {
    E("self: the %s state does not decrypt; starting that volume empty "
      "(the rest of the self is untouched)", key);
    return;
  }
  if(found != 1)
  {
    if(createempty)
    {
      cJSON *empty = cJSON_CreateObject();
      if(empty)
      {
        cJSON_AddArrayToObject(empty, "entries");
        if(!SELF_STATESAVE(v, key, empty))
        {
          E("self: could not create the empty %s volume", key);
        }
        cJSON_Delete(empty);
      }
    }
    return;
  }
  cJSON *list = cJSON_GetObjectItemCaseSensitive(root, "entries");
  if(list && cJSON_IsArray(list))
  {
    int n = cJSON_GetArraySize(list);
    for(int i = 0; i < n && *count < SELF_NARRATIVEMAX; i++)
    {
      cJSON *entry = cJSON_GetArrayItem(list, i);
      if(!entry)
      {
        continue;
      }
      SELFNARRATIVEENTRY *slot = &entries[*count];
      memset(slot, 0, sizeof(*slot));
      cJSON *value = NULL;
      if((value = cJSON_GetObjectItemCaseSensitive(entry, "date")) && cJSON_IsString(value))
      {
        snprintf(slot->date, sizeof(slot->date), "%s", value->valuestring);
      }
      if((value = cJSON_GetObjectItemCaseSensitive(entry, "text")) && cJSON_IsString(value))
      {
        snprintf(slot->text, sizeof(slot->text), "%s", value->valuestring);
      }
      if(slot->text[0])
      {
        (*count)++;
      }
    }
  }
  cJSON_Delete(root);
}

static BOOL SELF_NARRATIVESAVE(SELF *v, const char *key,
                               SELFNARRATIVEENTRY *entries, int count)
{
  cJSON *root = cJSON_CreateObject();
  if(!root)
  {
    return FALSE;
  }
  cJSON *list = cJSON_AddArrayToObject(root, "entries");
  if(list)
  {
    for(int i = 0; i < count; i++)
    {
      cJSON *entry = cJSON_CreateObject();
      if(!entry)
      {
        continue;
      }
      cJSON_AddStringToObject(entry, "date", entries[i].date);
      cJSON_AddStringToObject(entry, "text", entries[i].text);
      cJSON_AddItemToArray(list, entry);
    }
  }
  BOOL ok = SELF_STATESAVE(v, key, root);
  cJSON_Delete(root);
  return ok;
}

SELF *SELF_CREATE(MEMORY *memory)
{
  SELF *v = (SELF *)calloc(1, sizeof(SELF));
  if(!v)
  {
    return NULL;
  }
  v->memory = memory;
  return v;
}

void SELF_DESTROY(SELF *v)
{
  free(v);
}

BOOL SELF_LOAD(SELF *v)
{
  if(!v || !v->memory)
  {
    return FALSE;
  }
  SELF_TRAITSLOAD(v);
  SELF_NARRATIVELOAD(v, "narrativeoriginal", v->given, &v->givencount, TRUE);
  SELF_NARRATIVELOAD(v, "narrativeclone", v->living, &v->livingcount, FALSE);
  cJSON *cursor = NULL;
  int found = SELF_STATEJSON(v, "consolidation", &cursor);
  if(found == -1)
  {
    E("self: the consolidation state does not decrypt; the cursor starts "
      "over (the rest of the self is untouched)");
  }
  else if(found == 1 && cursor)
  {
    cJSON *value = NULL;
    if((value = cJSON_GetObjectItemCaseSensitive(cursor, "lastid")) && cJSON_IsNumber(value))
    {
      v->consolidationlastid = (long long)value->valuedouble;
    }
    if((value = cJSON_GetObjectItemCaseSensitive(cursor, "lastnight")) && cJSON_IsNumber(value))
    {
      v->consolidationnight = (long long)value->valuedouble;
    }
    cJSON_Delete(cursor);
  }
  if(!SELF_FACTSREFRESH(v))
  {
    return FALSE;
  }
  E("self: loaded (%d trait(s), %d fact(s), narrative: %d given, %d living, "
    "consolidation cursor at experience %lld)",
    v->traitcount, v->factcount, v->givencount, v->livingcount,
    v->consolidationlastid);
  return TRUE;
}

BOOL SELF_FACTSREFRESH(SELF *v)
{
  if(!v || !v->memory)
  {
    return FALSE;
  }
  int count = MEMORY_FACTSLOAD(v->memory, v->facts, SELF_MAXFACTS);
  if(count < 0)
  {
    E("self: the fact set does not read; keeping the older cache");
    return FALSE;
  }
  v->factcount = count;
  return TRUE;
}

int SELF_TRAITPROPOSE(SELF *v, const char *name, int direction,
                      const long long *evidenceids, int evidencecount)
{
  if(!v || !v->memory || !name || !name[0] || direction == 0)
  {
    return -1;
  }
  SELFTRAIT *trait = SELF_TRAITFIND(v, name);
  if(!trait)
  {
    if(v->traitcount >= SELF_MAXTRAITS)
    {
      E("self: trait set is full; proposal for a new trait refused");
      return -1;
    }
    trait = &v->traits[v->traitcount];
    memset(trait, 0, sizeof(*trait));
    snprintf(trait->name, sizeof(trait->name), "%s", name);
    trait->strength = SELF_TRAITBASE;
    v->traitcount++;
    E("self: trait %s enters the set at %d (the unmarked middle)",
      trait->name, trait->strength);
  }
  long long *pending = direction > 0 ? trait->pendingup : trait->pendingdown;
  int *pendingcount = direction > 0 ? &trait->pendingupcount
                                    : &trait->pendingdowncount;
  *pendingcount = SELF_IDSMERGE(pending, *pendingcount, SELF_TRAITEVIDENCE,
                                evidenceids, evidencecount);
  int days = SELF_DISTINCTDAYS(v, pending, *pendingcount);
  if(days < SELF_TRAITDAYS)
  {
    if(!SELF_TRAITSSAVE(v))
    {
      return -1;
    }
    E("self: trait %s proposed %s: evidence on %d of %d separate days "
      "(%d occasion(s) on record); not moved",
      trait->name, direction > 0 ? "up" : "down", days, SELF_TRAITDAYS,
      *pendingcount);
    return 0;
  }
  int old = trait->strength;
  int step = direction > 0 ? SELF_TRAITSTEP : -SELF_TRAITSTEP;
  int newstrength = old + step;
  if(newstrength < 0)
  {
    newstrength = 0;
  }
  if(newstrength > 100)
  {
    newstrength = 100;
  }
  trait->strength = newstrength;
  trait->evidencecount = SELF_IDSMERGE(trait->evidence, trait->evidencecount,
                                       SELF_TRAITEVIDENCE,
                                       pending, *pendingcount);
  if(trait->historycount < SELF_TRAITHISTORY)
  {
    SELFTRAITHISTORY *change = &trait->history[trait->historycount];
    memset(change, 0, sizeof(*change));
    change->oldstrength = old;
    change->newstrength = newstrength;
    /* The move's moment: the newest evidence's day is
       as precise a "when" as the store offers here, and
       it is a record's own date, not a wall clock the
       caller chose. */
    if(*pendingcount > 0)
    {
      MEMORY_EXPERIENCEDAY(v->memory, pending[*pendingcount - 1],
                           change->when, (int)sizeof(change->when));
    }
    change->evidencecount = SELF_IDSMERGE(change->evidenceids, 0,
                                          SELF_TRAITEVIDENCE,
                                          pending, *pendingcount);
    trait->historycount++;
  }
  int occasions = *pendingcount;
  trait->pendingupcount = 0;
  trait->pendingdowncount = 0;
  if(!SELF_TRAITSSAVE(v))
  {
    return -1;
  }
  E("self: trait %s %d -> %d (evidence from %d occasion(s) on %d separate "
    "days; the old value is kept in the trait's history)",
    trait->name, old, newstrength, occasions, days);
  return 1;
}

BOOL SELF_NARRATIVEAPPEND(SELF *v, const char *date, const char *text)
{
  if(!v || !v->memory || !date || !text || !text[0])
  {
    return FALSE;
  }
  if(v->livingcount >= SELF_NARRATIVEMAX)
  {
    E("self: the living volume is full in memory; the entry is not kept");
    return FALSE;
  }
  SELFNARRATIVEENTRY *entry = &v->living[v->livingcount];
  memset(entry, 0, sizeof(*entry));
  snprintf(entry->date, sizeof(entry->date), "%s", date);
  snprintf(entry->text, sizeof(entry->text), "%s", text);
  v->livingcount++;
  if(!SELF_NARRATIVESAVE(v, "narrativeclone", v->living, v->livingcount))
  {
    v->livingcount--;
    return FALSE;
  }
  E("self: the life I am living gained its entry for %s (%d in the "
    "volume now)", date, v->livingcount);
  return TRUE;
}

BOOL SELF_CONSOLIDATIONMARK(SELF *v, long long lastid, long long night)
{
  if(!v || !v->memory)
  {
    return FALSE;
  }
  v->consolidationlastid = lastid;
  v->consolidationnight = night;
  cJSON *root = cJSON_CreateObject();
  if(!root)
  {
    return FALSE;
  }
  cJSON_AddNumberToObject(root, "lastid", (double)lastid);
  cJSON_AddNumberToObject(root, "lastnight", (double)night);
  BOOL ok = SELF_STATESAVE(v, "consolidation", root);
  cJSON_Delete(root);
  return ok;
}

/* Append text to the block under construction, keeping
   it NUL-terminated and bounded. Returns the new used
   length. */
static int SELF_APPEND(char *buffer, int size, int used, const char *text)
{
  if(used < 0)
  {
    used = 0;
  }
  if(used >= size)
  {
    return used;
  }
  int written = snprintf(buffer + used, (size_t)(size - used), "%s", text);
  if(written < 0)
  {
    return used;
  }
  if(written >= size - used)
  {
    return size - 1;
  }
  return used + written;
}

/* One narrative line, bounded: the newest entry of a
   volume, its date and an excerpt of its words. */
static int SELF_NARRATIVELINE(char *buffer, int size, int used,
                              const char *label,
                              const SELFNARRATIVEENTRY *entry)
{
  char excerpt[241];
  snprintf(excerpt, sizeof(excerpt), "%.240s", entry->text);
  char line[SELF_TEXTMAX + 128];
  snprintf(line, sizeof(line), "%s (%s) %s\n", label, entry->date, excerpt);
  return SELF_APPEND(buffer, size, used, line);
}

int SELF_BLOCK(SELF *v, char *buffer, int size)
{
  if(!buffer || size <= 0)
  {
    return 0;
  }
  buffer[0] = '\0';
  if(!v)
  {
    return 0;
  }
  int used = 0;
  /* The self-profile first: who he is and what he
     likes, as plain lines in his own facts' words. Only
     current facts speak - a superseded one is history,
     not identity. */
  int identity = 0;
  for(int i = 0; i < v->factcount; i++)
  {
    MEMORYFACT *fact = &v->facts[i];
    if(!fact->self || fact->superseded ||
       strcmp(fact->kind, "fact") != 0)
    {
      continue;
    }
    if(identity == 0)
    {
      used = SELF_APPEND(buffer, size, used, "About myself:\n");
    }
    char line[MEMORY_FACTTEXT + 8];
    snprintf(line, sizeof(line), "- %s\n", fact->text);
    used = SELF_APPEND(buffer, size, used, line);
    identity++;
    if(identity >= 6)
    {
      break;
    }
  }
  int preferences = 0;
  for(int i = 0; i < v->factcount; i++)
  {
    MEMORYFACT *fact = &v->facts[i];
    if(!fact->self || fact->superseded ||
       strcmp(fact->kind, "preference") != 0)
    {
      continue;
    }
    if(preferences == 0)
    {
      used = SELF_APPEND(buffer, size, used, "Things I like:\n");
    }
    char line[MEMORY_FACTTEXT + 8];
    snprintf(line, sizeof(line), "- %s\n", fact->text);
    used = SELF_APPEND(buffer, size, used, line);
    preferences++;
    if(preferences >= 4)
    {
      break;
    }
  }
  /* The salient traits: those that lean at least one
     small step from the unmarked middle - a trait that
     has never moved is not yet character - strongest
     lean first, at most three: character as a line, not
     a table. */
  int order[SELF_MAXTRAITS];
  int salient = 0;
  for(int i = 0; i < v->traitcount; i++)
  {
    int deviation = v->traits[i].strength - SELF_TRAITBASE;
    if(deviation < 0)
    {
      deviation = -deviation;
    }
    if(deviation >= SELF_TRAITSTEP)
    {
      order[salient++] = i;
    }
  }
  for(int i = 0; i < salient; i++)
  {
    for(int j = i + 1; j < salient; j++)
    {
      int di = v->traits[order[i]].strength - SELF_TRAITBASE;
      if(di < 0)
      {
        di = -di;
      }
      int dj = v->traits[order[j]].strength - SELF_TRAITBASE;
      if(dj < 0)
      {
        dj = -dj;
      }
      if(dj > di)
      {
        int swap = order[i];
        order[i] = order[j];
        order[j] = swap;
      }
    }
  }
  if(salient > 0)
  {
    used = SELF_APPEND(buffer, size, used, "My character: ");
    int shown = salient < 3 ? salient : 3;
    for(int i = 0; i < shown; i++)
    {
      SELFTRAIT *trait = &v->traits[order[i]];
      char piece[96];
      snprintf(piece, sizeof(piece), "%s%s (%d)%s",
               i > 0 ? ", " : "", trait->name, trait->strength,
               i == shown - 1 ? ".\n" : "");
      used = SELF_APPEND(buffer, size, used, piece);
    }
  }
  /* The two volumes as two lines, the given life first
     and the living one after it - the activation seam
     between them is the clone's own story and stays
     visible; the volumes are never merged into one
     undated past. */
  if(v->givencount > 0)
  {
    used = SELF_NARRATIVELINE(buffer, size, used,
                              "The life I was given:",
                              &v->given[v->givencount - 1]);
  }
  if(v->livingcount > 0)
  {
    used = SELF_NARRATIVELINE(buffer, size, used,
                              "The life I am living:",
                              &v->living[v->livingcount - 1]);
  }
  return used;
}

int SELF_TRAITSRENDER(SELF *v, char *buffer, int size)
{
  if(!buffer || size <= 0)
  {
    return 0;
  }
  buffer[0] = '\0';
  if(!v || v->traitcount == 0)
  {
    return 0;
  }
  int used = 0;
  for(int i = 0; i < v->traitcount; i++)
  {
    char line[128];
    snprintf(line, sizeof(line), "- %s: %d\n",
             v->traits[i].name, v->traits[i].strength);
    used = SELF_APPEND(buffer, size, used, line);
  }
  return used;
}
