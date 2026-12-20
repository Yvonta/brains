#include "worldmodel.h"

#include <math.h>
#include <cjson/cJSON.h>

/* The model's constants, as numbers. The two radii are
   Axon's decided reality rules (30 m nearby, 20 m hearing,
   in its reality module): the nearby band is what the
   type-4 packages carry at all, and the hearing band is
   the social distance of section 7 - inside it, someone
   is *with* the clone. The cooling curve is section 7.2's
   "simple curve" made concrete: a hot drink approaches
   room temperature (21 C) exponentially, with a time
   constant of ten minutes - a mug at 85 C is holdable
   again in about five minutes, pleasant in ten, which is
   the order of a real drink and makes waiting a strategy
   the clone can actually use. */
#define WORLDMODEL_NEARBYRADIUS 30.0
#define WORLDMODEL_HEARINGRADIUS 20.0
#define WORLDMODEL_ROOMTEMPC 21.0
#define WORLDMODEL_COOLTAU 600.0

/* The consequence table of section 7.2, as data. The
   first two rows are the design's own contact rules (the
   temperature windows and the body deltas are quoted from
   it); the appraisal amounts are this layer's calibration
   in the emotion module's own manner - one event is a
   noticeable feeling, never a flood. For the burn, the
   raises follow section 7.4's worked example exactly:
   startle's shock first, then fear's unease settling at
   low intensity, and a flash of anger's annoyance. The
   design names the warm rule's appraisal by its
   sub-emotion (contentment); the raise lands on that
   sub-emotion's lead nuance, calm - the same landing the
   body appraisal's contentment drip uses. The third row
   of the design's table is not a contact rule; it lives
   in WORLDMODEL_AFFORDANCES. */
typedef struct {
  double templo;
  double temphi;
  BOOL needsdrinkable;
  double pain;
  double tension;
  double warmth;
  double comfort;
  const char *nuance[WORLDMODEL_MAXAPPRAISALS];
  double delta[WORLDMODEL_MAXAPPRAISALS];
  int appraisalcount;
} WORLDMODELRULE;

static const WORLDMODELRULE WORLDMODEL_CONTACTRULES[2] = {
  { 60.0, 1.0e9, FALSE, 30.0, 15.0, 0.0, 0.0,
    { "shock", "unease", "annoyance" }, { 20.0, 8.0, 6.0 }, 3 },
  { 35.0, 55.0, TRUE, 0.0, 0.0, 3.0, 5.0,
    { "calm", NULL, NULL }, { 10.0, 0.0, 0.0 }, 1 }
};

static int WORLDMODEL_ENTITYNEW(WORLDMODEL *v, const char *key, int kind,
                                const char *name)
{
  int found = WORLDMODEL_FIND(v, key);
  if(found >= 0)
  {
    return found;
  }
  if(v->entitycount >= WORLDMODEL_MAXENTITIES)
  {
    return -1;
  }
  int index = v->entitycount++;
  WORLDMODELENTITY *entity = &v->entities[index];
  memset(entity, 0, sizeof(WORLDMODELENTITY));
  snprintf(entity->key, sizeof(entity->key), "%s", key);
  entity->kind = kind;
  if(name)
  {
    snprintf(entity->name, sizeof(entity->name), "%s", name);
  }
  return index;
}

static void WORLDMODEL_ENTITYREMOVE(WORLDMODEL *v, int index)
{
  if(index < 0 || index >= v->entitycount)
  {
    return;
  }
  for(int i = index + 1; i < v->entitycount; i++)
  {
    v->entities[i - 1] = v->entities[i];
  }
  v->entitycount--;
}

static int WORLDMODEL_PARTICIPANTFIND(WORLDMODEL *v, uint32_t participant, BOOL create)
{
  char key[64];
  snprintf(key, sizeof(key), "participant:%u", participant);
  int found = WORLDMODEL_FIND(v, key);
  if(found >= 0 || !create)
  {
    return found;
  }
  int index = WORLDMODEL_ENTITYNEW(v, key, WORLDMODEL_KIND_HUMAN, NULL);
  if(index >= 0)
  {
    v->entities[index].participant = participant;
  }
  return index;
}

WORLDMODEL *WORLDMODEL_CREATE(void)
{
  WORLDMODEL *v = (WORLDMODEL *)calloc(1, sizeof(WORLDMODEL));
  if(!v)
  {
    return NULL;
  }
  /* The clone's own entity is always present (section
     7.3); its name lands at the welcome. */
  WORLDMODEL_ENTITYNEW(v, "self", WORLDMODEL_KIND_SELF, NULL);
  return v;
}

void WORLDMODEL_DESTROY(WORLDMODEL *v)
{
  free(v);
}

int WORLDMODEL_FIND(WORLDMODEL *v, const char *key)
{
  if(!v || !key)
  {
    return -1;
  }
  for(int i = 0; i < v->entitycount; i++)
  {
    if(strcmp(v->entities[i].key, key) == 0)
    {
      return i;
    }
  }
  return -1;
}

BOOL WORLDMODEL_SETNUMBER(WORLDMODEL *v, int entity, const char *key, double value)
{
  if(!v || entity < 0 || entity >= v->entitycount || !key)
  {
    return FALSE;
  }
  WORLDMODELENTITY *e = &v->entities[entity];
  for(int i = 0; i < e->propcount; i++)
  {
    if(strcmp(e->props[i].key, key) == 0)
    {
      e->props[i].istext = FALSE;
      e->props[i].number = value;
      e->props[i].text[0] = '\0';
      return TRUE;
    }
  }
  if(e->propcount >= WORLDMODEL_MAXPROPS)
  {
    return FALSE;
  }
  WORLDMODELPROPERTY *prop = &e->props[e->propcount++];
  snprintf(prop->key, sizeof(prop->key), "%s", key);
  prop->istext = FALSE;
  prop->number = value;
  prop->text[0] = '\0';
  return TRUE;
}

BOOL WORLDMODEL_SETTEXT(WORLDMODEL *v, int entity, const char *key, const char *value)
{
  if(!v || entity < 0 || entity >= v->entitycount || !key || !value)
  {
    return FALSE;
  }
  WORLDMODELENTITY *e = &v->entities[entity];
  for(int i = 0; i < e->propcount; i++)
  {
    if(strcmp(e->props[i].key, key) == 0)
    {
      e->props[i].istext = TRUE;
      snprintf(e->props[i].text, sizeof(e->props[i].text), "%s", value);
      return TRUE;
    }
  }
  if(e->propcount >= WORLDMODEL_MAXPROPS)
  {
    return FALSE;
  }
  WORLDMODELPROPERTY *prop = &e->props[e->propcount++];
  snprintf(prop->key, sizeof(prop->key), "%s", key);
  prop->istext = TRUE;
  prop->number = 0.0;
  snprintf(prop->text, sizeof(prop->text), "%s", value);
  return TRUE;
}

BOOL WORLDMODEL_GETNUMBER(WORLDMODEL *v, int entity, const char *key, double *out)
{
  if(!v || entity < 0 || entity >= v->entitycount || !key || !out)
  {
    return FALSE;
  }
  WORLDMODELENTITY *e = &v->entities[entity];
  for(int i = 0; i < e->propcount; i++)
  {
    if(strcmp(e->props[i].key, key) == 0 && !e->props[i].istext)
    {
      *out = e->props[i].number;
      return TRUE;
    }
  }
  return FALSE;
}

BOOL WORLDMODEL_GETTEXT(WORLDMODEL *v, int entity, const char *key,
                        char *buffer, int size)
{
  if(!v || entity < 0 || entity >= v->entitycount || !key || !buffer || size <= 0)
  {
    return FALSE;
  }
  WORLDMODELENTITY *e = &v->entities[entity];
  for(int i = 0; i < e->propcount; i++)
  {
    if(strcmp(e->props[i].key, key) == 0 && e->props[i].istext)
    {
      snprintf(buffer, (size_t)size, "%s", e->props[i].text);
      return TRUE;
    }
  }
  return FALSE;
}

/* The room a position stands in, from the loaded map's
   own boxes: the first room in the geometry's order whose
   box holds the point, as the wire's room number (order
   + 1), or 0 for outdoors. Only the box shape is resolved
   here - it is the shape the geometry format's rooms use
   in practice, and this resolution serves one thing only:
   the clone's own room, which no package ever names (the
   nearby updates exclude the receiver). Axon stays
   authoritative for everything the wire carries. */
static int WORLDMODEL_ROOMAT(WORLDMODEL *v, double x, double y, double z)
{
  for(int i = 0; i < v->roomcount; i++)
  {
    WORLDMODELROOM *room = &v->rooms[i];
    if(!room->hasbox)
    {
      continue;
    }
    if(x >= room->minx && x <= room->maxx &&
       y >= room->miny && y <= room->maxy &&
       z >= room->minz && z <= room->maxz)
    {
      return i + 1;
    }
  }
  return 0;
}

/* Object distances hang off the clone's own position:
   recompute them wherever that position lands. */
static void WORLDMODEL_OBJECTDISTANCES(WORLDMODEL *v, double x, double y, double z)
{
  for(int i = 0; i < v->entitycount; i++)
  {
    WORLDMODELENTITY *other = &v->entities[i];
    if(other->kind == WORLDMODEL_KIND_OBJECT && other->hasposition)
    {
      double dx = other->x - x;
      double dy = other->y - y;
      double dz = other->z - z;
      other->distance = sqrt(dx * dx + dy * dy + dz * dz);
      other->hasdistance = TRUE;
    }
  }
}

int WORLDMODEL_MAPLOAD(WORLDMODEL *v, long long worldid, const char *geometryjson,
                       const char *hash)
{
  if(!v || !geometryjson)
  {
    return -1;
  }
  cJSON *root = cJSON_Parse(geometryjson);
  if(!root)
  {
    E("worldmodel: the map geometry did not parse; the world model runs without a map");
    return -1;
  }

  /* A new map replaces the rooms and the objects; the
     participants and the self entity are live perception
     and survive it. */
  for(int i = v->entitycount - 1; i >= 0; i--)
  {
    if(v->entities[i].kind == WORLDMODEL_KIND_OBJECT)
    {
      WORLDMODEL_ENTITYREMOVE(v, i);
    }
  }
  v->roomcount = 0;
  v->objectcount = 0;

  cJSON *rooms = cJSON_GetObjectItemCaseSensitive(root, "rooms");
  if(cJSON_IsArray(rooms))
  {
    cJSON *roomjson = NULL;
    cJSON_ArrayForEach(roomjson, rooms)
    {
      if(v->roomcount >= WORLDMODEL_MAXROOMS)
      {
        break;
      }
      cJSON *key = cJSON_GetObjectItemCaseSensitive(roomjson, "key");
      if(!cJSON_IsString(key))
      {
        continue;
      }
      WORLDMODELROOM *room = &v->rooms[v->roomcount++];
      memset(room, 0, sizeof(WORLDMODELROOM));
      snprintf(room->key, sizeof(room->key), "%s", key->valuestring);
      memcpy(room->name, room->key, strlen(room->key) + 1);
      cJSON *name = cJSON_GetObjectItemCaseSensitive(roomjson, "name");
      if(cJSON_IsString(name))
      {
        snprintf(room->name, sizeof(room->name), "%s", name->valuestring);
      }
      cJSON *audio = cJSON_GetObjectItemCaseSensitive(roomjson, "audio");
      if(cJSON_IsString(audio))
      {
        snprintf(room->audio, sizeof(room->audio), "%s", audio->valuestring);
      }
      cJSON *min = cJSON_GetObjectItemCaseSensitive(roomjson, "min");
      cJSON *max = cJSON_GetObjectItemCaseSensitive(roomjson, "max");
      if(cJSON_IsArray(min) && cJSON_IsArray(max) &&
         cJSON_GetArraySize(min) >= 3 && cJSON_GetArraySize(max) >= 3 &&
         cJSON_IsNumber(cJSON_GetArrayItem(min, 0)) &&
         cJSON_IsNumber(cJSON_GetArrayItem(min, 1)) &&
         cJSON_IsNumber(cJSON_GetArrayItem(min, 2)) &&
         cJSON_IsNumber(cJSON_GetArrayItem(max, 0)) &&
         cJSON_IsNumber(cJSON_GetArrayItem(max, 1)) &&
         cJSON_IsNumber(cJSON_GetArrayItem(max, 2)))
      {
        room->minx = cJSON_GetArrayItem(min, 0)->valuedouble;
        room->miny = cJSON_GetArrayItem(min, 1)->valuedouble;
        room->minz = cJSON_GetArrayItem(min, 2)->valuedouble;
        room->maxx = cJSON_GetArrayItem(max, 0)->valuedouble;
        room->maxy = cJSON_GetArrayItem(max, 1)->valuedouble;
        room->maxz = cJSON_GetArrayItem(max, 2)->valuedouble;
        room->hasbox = TRUE;
      }
    }
  }

  /* The smart-object intake (Afterlife section 3A): the
     map format does not carry objects yet, so against
     every map the API serves today this loop finds no
     array and takes in nothing - the path is the design's
     shape, ready for the map extension, and is exercised
     by the unit tests until a live map carries objects. */
  cJSON *objects = cJSON_GetObjectItemCaseSensitive(root, "objects");
  if(cJSON_IsArray(objects))
  {
    cJSON *objectjson = NULL;
    cJSON_ArrayForEach(objectjson, objects)
    {
      cJSON *key = cJSON_GetObjectItemCaseSensitive(objectjson, "key");
      if(!cJSON_IsString(key))
      {
        continue;
      }
      char name[128];
      snprintf(name, sizeof(name), "%s", key->valuestring);
      cJSON *namejson = cJSON_GetObjectItemCaseSensitive(objectjson, "name");
      if(cJSON_IsString(namejson))
      {
        snprintf(name, sizeof(name), "%s", namejson->valuestring);
      }
      int entity = WORLDMODEL_ENTITYNEW(v, key->valuestring,
                                        WORLDMODEL_KIND_OBJECT, name);
      if(entity < 0)
      {
        continue;
      }
      v->objectcount++;
      cJSON *position = cJSON_GetObjectItemCaseSensitive(objectjson, "position");
      if(cJSON_IsArray(position) && cJSON_GetArraySize(position) >= 3 &&
         cJSON_IsNumber(cJSON_GetArrayItem(position, 0)) &&
         cJSON_IsNumber(cJSON_GetArrayItem(position, 1)) &&
         cJSON_IsNumber(cJSON_GetArrayItem(position, 2)))
      {
        v->entities[entity].x = cJSON_GetArrayItem(position, 0)->valuedouble;
        v->entities[entity].y = cJSON_GetArrayItem(position, 1)->valuedouble;
        v->entities[entity].z = cJSON_GetArrayItem(position, 2)->valuedouble;
        v->entities[entity].hasposition = TRUE;
      }
      cJSON *room = cJSON_GetObjectItemCaseSensitive(objectjson, "room");
      if(cJSON_IsString(room))
      {
        for(int r = 0; r < v->roomcount; r++)
        {
          if(strcmp(v->rooms[r].key, room->valuestring) == 0)
          {
            v->entities[entity].room = r + 1;
            break;
          }
        }
      }
      cJSON *properties = cJSON_GetObjectItemCaseSensitive(objectjson, "properties");
      if(cJSON_IsObject(properties))
      {
        cJSON *prop = NULL;
        cJSON_ArrayForEach(prop, properties)
        {
          if(!prop->string)
          {
            continue;
          }
          if(cJSON_IsNumber(prop))
          {
            WORLDMODEL_SETNUMBER(v, entity, prop->string, prop->valuedouble);
          }
          else if(cJSON_IsString(prop))
          {
            WORLDMODEL_SETTEXT(v, entity, prop->string, prop->valuestring);
          }
          else if(cJSON_IsBool(prop))
          {
            WORLDMODEL_SETNUMBER(v, entity, prop->string, cJSON_IsTrue(prop) ? 1.0 : 0.0);
          }
        }
      }
    }
  }

  v->worldid = worldid;
  snprintf(v->maphash, sizeof(v->maphash), "%s", hash ? hash : "");
  v->maploaded = TRUE;
  cJSON_Delete(root);

  /* With the rooms in, the clone's own room can be
     resolved from his position - unless the wire already
     named it, which always wins. And the objects the map
     brought get their distances from his position, which
     in the live order (welcome first, map second) is
     already seeded when this runs. */
  int self = WORLDMODEL_FIND(v, "self");
  if(self >= 0 && v->entities[self].hasposition)
  {
    if(!v->selfroomfromwire)
    {
      v->entities[self].room = WORLDMODEL_ROOMAT(v, v->entities[self].x,
                                                 v->entities[self].y,
                                                 v->entities[self].z);
    }
    WORLDMODEL_OBJECTDISTANCES(v, v->entities[self].x,
                               v->entities[self].y, v->entities[self].z);
  }
  E("worldmodel: map loaded for world %lld: %d room(s), %d object(s)",
    worldid, v->roomcount, v->objectcount);
  return v->objectcount;
}

void WORLDMODEL_SETSELF(WORLDMODEL *v, const char *name)
{
  if(!v || !name)
  {
    return;
  }
  int self = WORLDMODEL_FIND(v, "self");
  if(self >= 0)
  {
    snprintf(v->entities[self].name, sizeof(v->entities[self].name), "%s", name);
  }
}

void WORLDMODEL_SEEDSELF(WORLDMODEL *v, double x, double y, double z)
{
  if(!v)
  {
    return;
  }
  int self = WORLDMODEL_FIND(v, "self");
  if(self < 0)
  {
    return;
  }
  WORLDMODELENTITY *entity = &v->entities[self];
  entity->x = x;
  entity->y = y;
  entity->z = z;
  entity->hasposition = TRUE;
  WORLDMODEL_SETTEXT(v, self, "state", "standing");
  if(v->maploaded && !v->selfroomfromwire)
  {
    entity->room = WORLDMODEL_ROOMAT(v, x, y, z);
  }
  WORLDMODEL_OBJECTDISTANCES(v, x, y, z);
}

void WORLDMODEL_SELFMOVE(WORLDMODEL *v, double x, double y, double z)
{
  if(!v)
  {
    return;
  }
  int self = WORLDMODEL_FIND(v, "self");
  if(self < 0)
  {
    return;
  }
  WORLDMODELENTITY *entity = &v->entities[self];
  entity->x = x;
  entity->y = y;
  entity->z = z;
  entity->hasposition = TRUE;
  if(v->maploaded && !v->selfroomfromwire)
  {
    entity->room = WORLDMODEL_ROOMAT(v, x, y, z);
  }
  WORLDMODEL_OBJECTDISTANCES(v, x, y, z);
}

void WORLDMODEL_SELFUPDATE(WORLDMODEL *v, double x, double y, double z,
                           const char *state, int room)
{
  if(!v)
  {
    return;
  }
  int self = WORLDMODEL_FIND(v, "self");
  if(self < 0)
  {
    return;
  }
  WORLDMODELENTITY *entity = &v->entities[self];
  entity->x = x;
  entity->y = y;
  entity->z = z;
  entity->hasposition = TRUE;
  entity->room = room;
  v->selfroomfromwire = TRUE;
  if(state)
  {
    WORLDMODEL_SETTEXT(v, self, "state", state);
  }
  /* Object distances follow the clone: recompute them
     here, where his position lands, so the rendering and
     the affordances read current numbers. */
  WORLDMODEL_OBJECTDISTANCES(v, x, y, z);
}

int WORLDMODEL_PARTICIPANTJOIN(WORLDMODEL *v, uint32_t participant,
                               const char *type, const char *name)
{
  if(!v || participant == 0)
  {
    return -1;
  }
  int index = WORLDMODEL_PARTICIPANTFIND(v, participant, TRUE);
  if(index < 0)
  {
    return -1;
  }
  if(type && strcmp(type, "clone") == 0)
  {
    v->entities[index].kind = WORLDMODEL_KIND_CLONE;
  }
  else if(type)
  {
    v->entities[index].kind = WORLDMODEL_KIND_HUMAN;
  }
  if(name && name[0])
  {
    snprintf(v->entities[index].name, sizeof(v->entities[index].name), "%s", name);
  }
  return index;
}

int WORLDMODEL_POSITION(WORLDMODEL *v, uint32_t participant,
                        double x, double y, double z, double heading,
                        double speed, const char *state, int room,
                        double ownx, double owny, double ownz)
{
  if(!v || participant == 0)
  {
    return WORLDMODEL_EVENT_NONE;
  }
  int index = WORLDMODEL_PARTICIPANTFIND(v, participant, TRUE);
  if(index < 0)
  {
    return WORLDMODEL_EVENT_NONE;
  }
  WORLDMODELENTITY *entity = &v->entities[index];
  entity->x = x;
  entity->y = y;
  entity->z = z;
  entity->hasposition = TRUE;
  entity->room = room;
  double dx = x - ownx;
  double dy = y - owny;
  double dz = z - ownz;
  entity->distance = sqrt(dx * dx + dy * dy + dz * dz);
  entity->hasdistance = TRUE;
  WORLDMODEL_SETNUMBER(v, index, "heading", heading);
  WORLDMODEL_SETNUMBER(v, index, "speed", speed);
  if(state)
  {
    WORLDMODEL_SETTEXT(v, index, "state", state);
  }

  /* The approach: a crossing of the hearing band's edge,
     once per crossing, and only after a far sighting - a
     first sighting inside the band is a join, which the
     presence appraisal already covers. */
  int event = WORLDMODEL_EVENT_NONE;
  BOOL near = entity->distance <= WORLDMODEL_HEARINGRADIUS;
  if(near && !entity->innear && entity->seenfar)
  {
    event = WORLDMODEL_EVENT_APPROACHED;
  }
  if(!near)
  {
    entity->seenfar = TRUE;
  }
  entity->innear = near;
  return event;
}

void WORLDMODEL_SPEAKING(WORLDMODEL *v, uint32_t participant, BOOL speaking)
{
  if(!v || participant == 0)
  {
    return;
  }
  int index = WORLDMODEL_PARTICIPANTFIND(v, participant, FALSE);
  if(index >= 0)
  {
    WORLDMODEL_SETNUMBER(v, index, "speaking", speaking ? 1.0 : 0.0);
  }
}

void WORLDMODEL_PARTICIPANTLEFT(WORLDMODEL *v, uint32_t participant)
{
  if(!v || participant == 0)
  {
    return;
  }
  char key[64];
  snprintf(key, sizeof(key), "participant:%u", participant);
  int index = WORLDMODEL_FIND(v, key);
  if(index >= 0)
  {
    WORLDMODEL_ENTITYREMOVE(v, index);
  }
}

void WORLDMODEL_TICK(WORLDMODEL *v, double seconds)
{
  if(!v || seconds <= 0.0)
  {
    return;
  }
  /* Section 7.2: time passes in the model too. A hot
     drink cools toward room temperature on the simple
     curve - exponentially, so it is fast at first and
     slow at the end, like a real mug. The handle of the
     same drink cools with it. Cold drinks do not warm:
     the design's curve is a hot drink's. */
  double factor = 1.0 - exp(-seconds / WORLDMODEL_COOLTAU);
  for(int i = 0; i < v->entitycount; i++)
  {
    double drinkable = 0.0;
    if(!WORLDMODEL_GETNUMBER(v, i, "drinkable", &drinkable) || drinkable != 1.0)
    {
      continue;
    }
    const char *keys[2] = { "temperaturec", "handletemperaturec" };
    for(int k = 0; k < 2; k++)
    {
      double temperature = 0.0;
      if(WORLDMODEL_GETNUMBER(v, i, keys[k], &temperature) &&
         temperature > WORLDMODEL_ROOMTEMPC)
      {
        temperature += (WORLDMODEL_ROOMTEMPC - temperature) * factor;
        WORLDMODEL_SETNUMBER(v, i, keys[k], temperature);
      }
    }
  }
}

/* One contact evaluation, shared by prediction and by
   contact itself (section 7.2: the same consequences,
   evaluated before contact as prediction and at contact
   as outcome). The part selects the temperature the hand
   would meet: the handle's own, when the entity carries
   one and the handle is what is taken; otherwise the
   entity's temperature. */
static BOOL WORLDMODEL_EVALUATE(WORLDMODEL *v, int entity, const char *part,
                                WORLDMODELEFFECTS *out)
{
  memset(out, 0, sizeof(WORLDMODELEFFECTS));
  WORLDMODELENTITY *e = &v->entities[entity];

  const char *partused = "side";
  double temperature = 0.0;
  BOOL hastemperature = FALSE;
  if(part && strcmp(part, "handle") == 0 &&
     WORLDMODEL_GETNUMBER(v, entity, "handletemperaturec", &temperature))
  {
    partused = "handle";
    hastemperature = TRUE;
  }
  else if(WORLDMODEL_GETNUMBER(v, entity, "temperaturec", &temperature))
  {
    hastemperature = TRUE;
  }
  if(!hastemperature)
  {
    return FALSE;
  }
  double drinkable = 0.0;
  WORLDMODEL_GETNUMBER(v, entity, "drinkable", &drinkable);

  for(int r = 0; r < 2; r++)
  {
    const WORLDMODELRULE *rule = &WORLDMODEL_CONTACTRULES[r];
    if(temperature < rule->templo || temperature > rule->temphi)
    {
      continue;
    }
    if(rule->needsdrinkable && drinkable != 1.0)
    {
      continue;
    }
    out->matched = TRUE;
    out->pain = rule->pain;
    out->tension = rule->tension;
    out->warmth = rule->warmth;
    out->comfort = rule->comfort;
    out->appraisalcount = rule->appraisalcount;
    for(int a = 0; a < rule->appraisalcount; a++)
    {
      snprintf(out->nuance[a], sizeof(out->nuance[a]), "%s", rule->nuance[a]);
      out->delta[a] = rule->delta[a];
    }
    if(rule->pain > 0.0)
    {
      snprintf(out->line, sizeof(out->line),
               "the %s is too hot to hold by the %s (%.0f C): it would burn your fingers",
               e->name, partused, temperature);
      double handletemp = 0.0;
      if(strcmp(partused, "handle") != 0 &&
         WORLDMODEL_GETNUMBER(v, entity, "handletemperaturec", &handletemp) &&
         handletemp < WORLDMODEL_CONTACTRULES[0].templo &&
         out->affordancecount < WORLDMODEL_MAXAFFORDANCES)
      {
        snprintf(out->affordance[out->affordancecount++],
                 sizeof(out->affordance[0]),
                 "hold the %s by the handle (%.0f C)", e->key, handletemp);
      }
      if(drinkable == 1.0 && temperature > WORLDMODEL_ROOMTEMPC &&
         out->affordancecount < WORLDMODEL_MAXAFFORDANCES)
      {
        snprintf(out->affordance[out->affordancecount++],
                 sizeof(out->affordance[0]),
                 "let the %s cool a while first", e->key);
      }
    }
    else
    {
      snprintf(out->line, sizeof(out->line),
               "the %s is pleasantly warm to hold by the %s (%.0f C): it would warm your hands",
               e->name, partused, temperature);
    }
    return TRUE;
  }
  return FALSE;
}

BOOL WORLDMODEL_PREDICT(WORLDMODEL *v, const char *entitykey, const char *part,
                        WORLDMODELEFFECTS *out)
{
  if(!v || !entitykey || !out)
  {
    return FALSE;
  }
  int entity = WORLDMODEL_FIND(v, entitykey);
  if(entity < 0)
  {
    memset(out, 0, sizeof(WORLDMODELEFFECTS));
    return FALSE;
  }
  return WORLDMODEL_EVALUATE(v, entity, part, out);
}

BOOL WORLDMODEL_CONTACT(WORLDMODEL *v, const char *entitykey, const char *part,
                        BODY *body, EMOTION *emotion, WORLDMODELEFFECTS *out)
{
  if(!v || !entitykey || !out)
  {
    return FALSE;
  }
  int entity = WORLDMODEL_FIND(v, entitykey);
  if(entity < 0)
  {
    memset(out, 0, sizeof(WORLDMODELEFFECTS));
    return FALSE;
  }
  if(!WORLDMODEL_EVALUATE(v, entity, part, out))
  {
    return FALSE;
  }
  char reason[192];
  snprintf(reason, sizeof(reason), "contact with the %s by the %s",
           v->entities[entity].name, part ? part : "side");
  if(body)
  {
    if(out->pain != 0.0)
    {
      BODY_PAINADD(body, out->pain, reason);
    }
    if(out->tension != 0.0)
    {
      BODY_TENSIONADD(body, out->tension, reason);
    }
    if(out->warmth != 0.0)
    {
      BODY_WARMTHADD(body, out->warmth, reason);
    }
    if(out->comfort != 0.0)
    {
      BODY_COMFORTADD(body, out->comfort, reason);
    }
  }
  if(emotion)
  {
    for(int a = 0; a < out->appraisalcount; a++)
    {
      EMOTION_RAISE(emotion, out->nuance[a], out->delta[a], reason);
    }
  }
  E("worldmodel: %s - %s", reason, out->line);
  return TRUE;
}

int WORLDMODEL_AFFORDANCES(WORLDMODEL *v, double energy,
                           char lines[][128], int cap)
{
  if(!v || !lines || cap <= 0)
  {
    return 0;
  }
  /* The table's third row: a seat, a standing clone, an
     energy under 40 - sitting restores energy slowly and
     raises comfort. The decide step that would take the
     affordance up is a later layer; here the model names
     what the world offers. */
  int self = WORLDMODEL_FIND(v, "self");
  if(self < 0 || energy >= 40.0)
  {
    return 0;
  }
  char state[64] = "";
  if(!WORLDMODEL_GETTEXT(v, self, "state", state, (int)sizeof(state)) ||
     strcmp(state, "standing") != 0)
  {
    return 0;
  }
  int count = 0;
  for(int i = 0; i < v->entitycount && count < cap; i++)
  {
    WORLDMODELENTITY *entity = &v->entities[i];
    if(entity->kind != WORLDMODEL_KIND_OBJECT)
    {
      continue;
    }
    double seat = 0.0;
    if(!WORLDMODEL_GETNUMBER(v, i, "seat", &seat) || seat != 1.0)
    {
      continue;
    }
    if(entity->hasdistance && entity->distance > WORLDMODEL_NEARBYRADIUS)
    {
      continue;
    }
    snprintf(lines[count], 128, "sit on the %.80s (it would rest you)", entity->name);
    count++;
  }
  return count;
}

const char *WORLDMODEL_ROOMNAME(WORLDMODEL *v, int roomnumber)
{
  if(!v || roomnumber < 1 || roomnumber > v->roomcount)
  {
    return NULL;
  }
  return v->rooms[roomnumber - 1].name;
}

const char *WORLDMODEL_ROOMKEY(WORLDMODEL *v, int roomnumber)
{
  if(!v || roomnumber < 1 || roomnumber > v->roomcount)
  {
    return NULL;
  }
  return v->rooms[roomnumber - 1].key;
}

int WORLDMODEL_ROOMCOUNT(WORLDMODEL *v)
{
  if(!v)
  {
    return 0;
  }
  return v->roomcount;
}

BOOL WORLDMODEL_ROOMCENTRE(WORLDMODEL *v, int roomnumber, double *x, double *z)
{
  if(!v || roomnumber < 1 || roomnumber > v->roomcount)
  {
    return FALSE;
  }
  WORLDMODELROOM *room = &v->rooms[roomnumber - 1];
  if(!room->hasbox)
  {
    return FALSE;
  }
  if(x)
  {
    *x = (room->minx + room->maxx) / 2.0;
  }
  if(z)
  {
    *z = (room->minz + room->maxz) / 2.0;
  }
  return TRUE;
}

int WORLDMODEL_SELFROOM(WORLDMODEL *v)
{
  if(!v)
  {
    return 0;
  }
  int self = WORLDMODEL_FIND(v, "self");
  if(self < 0)
  {
    return 0;
  }
  return v->entities[self].room;
}

int WORLDMODEL_PARTICIPANTROOM(WORLDMODEL *v, uint32_t participant)
{
  if(!v)
  {
    return 0;
  }
  char key[32];
  snprintf(key, sizeof(key), "participant:%u", participant);
  int entity = WORLDMODEL_FIND(v, key);
  if(entity < 0)
  {
    return 0;
  }
  return v->entities[entity].room;
}

void WORLDMODEL_RENDER(WORLDMODEL *v, char *buffer, int size)
{
  if(!buffer || size <= 0)
  {
    return;
  }
  buffer[0] = '\0';
  if(!v)
  {
    return;
  }

  char place[192] = "";
  int self = WORLDMODEL_FIND(v, "self");
  if(self >= 0 && v->entities[self].hasposition)
  {
    int room = v->entities[self].room;
    const char *roomname = WORLDMODEL_ROOMNAME(v, room);
    if(room > 0 && roomname)
    {
      char audio[16] = "";
      snprintf(audio, sizeof(audio), "%s", v->rooms[room - 1].audio);
      if(strcmp(audio, "none") == 0)
      {
        snprintf(place, sizeof(place), "I am in the %s, a quiet room.", roomname);
      }
      else
      {
        snprintf(place, sizeof(place), "I am in the %s.", roomname);
      }
    }
    else if(room > 0)
    {
      snprintf(place, sizeof(place), "I am indoors.");
    }
    else
    {
      snprintf(place, sizeof(place), "I am outdoors.");
    }
  }

  /* The near list, nearest first: participants with a
     known distance, then objects inside the nearby band.
     The facts that matter ride along - speaking, and a
     temperature that would burn stated as the prediction
     it is. */
  char near[768] = "";
  BOOL rendered[WORLDMODEL_MAXENTITIES];
  memset(rendered, 0, sizeof(rendered));
  for(int round = 0; round < v->entitycount; round++)
  {
    int best = -1;
    for(int i = 0; i < v->entitycount; i++)
    {
      WORLDMODELENTITY *entity = &v->entities[i];
      if(rendered[i] || entity->kind == WORLDMODEL_KIND_SELF ||
          entity->kind == WORLDMODEL_KIND_ROOM || !entity->hasdistance)
      {
        continue;
      }
      if(entity->kind == WORLDMODEL_KIND_OBJECT &&
          entity->distance > WORLDMODEL_NEARBYRADIUS)
      {
        continue;
      }
      if(best < 0 || entity->distance < v->entities[best].distance)
      {
        best = i;
      }
    }
    if(best < 0)
    {
      break;
    }
    rendered[best] = TRUE;
    WORLDMODELENTITY *entity = &v->entities[best];
    char clause[224] = "";
    if(entity->kind == WORLDMODEL_KIND_OBJECT)
    {
      double temperature = 0.0;
      if(WORLDMODEL_GETNUMBER(v, best, "temperaturec", &temperature) &&
         temperature >= WORLDMODEL_CONTACTRULES[0].templo)
      {
        snprintf(clause, sizeof(clause), "%s (%.0f C, too hot to hold)",
                 entity->name, temperature);
      }
      else if(WORLDMODEL_GETNUMBER(v, best, "temperaturec", &temperature))
      {
        snprintf(clause, sizeof(clause), "%s (%.0f C)", entity->name, temperature);
      }
      else
      {
        double seat = 0.0;
        if(WORLDMODEL_GETNUMBER(v, best, "seat", &seat) && seat == 1.0)
        {
          snprintf(clause, sizeof(clause), "%s (a seat)", entity->name);
        }
        else
        {
          snprintf(clause, sizeof(clause), "%s", entity->name);
        }
      }
    }
    else
    {
      double speaking = 0.0;
      WORLDMODEL_GETNUMBER(v, best, "speaking", &speaking);
      snprintf(clause, sizeof(clause), "%s (%s, %.0f m away%s)",
               entity->name[0] ? entity->name : "someone",
               entity->kind == WORLDMODEL_KIND_CLONE ? "another clone" : "a person",
               entity->distance, speaking == 1.0 ? ", speaking" : "");
    }
    if(near[0])
    {
      strncat(near, "; ", sizeof(near) - strlen(near) - 1);
    }
    strncat(near, clause, sizeof(near) - strlen(near) - 1);
  }

  if(place[0] && near[0])
  {
    snprintf(buffer, (size_t)size, "%s Near me: %s.", place, near);
  }
  else if(place[0])
  {
    snprintf(buffer, (size_t)size, "%s", place);
  }
  else if(near[0])
  {
    snprintf(buffer, (size_t)size, "Near me: %s.", near);
  }
}
