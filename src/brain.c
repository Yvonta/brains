#include "brain.h"

#include <math.h>
#include <cjson/cJSON.h>

/* After a speaker's endstream, wait this long for the STT
   final that Axon delivers just after it before answering
   the newest buffered text (typed chat needs no wait for a
   final - its last chat already is one - but the grace costs
   a typed reply only this much delay). */
#define BRAIN_FINALGRACE 0.6

/* With no endstream at all (a client that sends typed chat
   without one), text that has not changed for this long is
   treated as the final. */
#define BRAIN_SETTLE 1.5

static double BRAIN_NOW()
{
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (double)ts.tv_sec + (double)ts.tv_nsec / 1000000000.0;
}

static BOOL BRAIN_SENDPACKAGE(BRAIN *v, uint16_t type, const void *payload, uint32_t payloadlen)
{
  BUSPACKAGE bp;
  BUSPACKAGE_INIT(&bp, type, ++v->serial, payload, payloadlen);
  return AXONCLIENT_SEND(v->client, &bp);
}

/* Movement intent is the only movement a brain ever sends:
   steering input, never a position (Axon integrates). */
static void BRAIN_SENDINTENT(BRAIN *v, float inputx, float inputz, float heading, uint8_t state)
{
  if(!v->canmove)
  {
    return;
  }
  BUSPACKAGEMOVEINPUT input;
  memset(&input, 0, sizeof(input));
  input.inputx = inputx;
  input.inputz = inputz;
  input.heading = heading;
  input.state = state;
  BRAIN_SENDPACKAGE(v, BUSPACKAGEMT_MOVEMENT, &input, sizeof(input));
}

static int BRAIN_PEERFIND(BRAIN *v, uint32_t participant, BOOL create)
{
  for(int i = 0; i < v->peercount; i++)
  {
    if(v->peerid[i] == participant)
    {
      return i;
    }
  }
  if(!create || v->peercount >= BRAIN_MAXPEERS)
  {
    return -1;
  }
  int index = v->peercount++;
  v->peerid[index] = participant;
  v->peertype[index][0] = '\0';
  v->peerhasposition[index] = FALSE;
  return index;
}

static int BRAIN_SPEAKERFIND(BRAIN *v, uint32_t participant, BOOL create)
{
  for(int i = 0; i < BRAIN_MAXSPEAKERS; i++)
  {
    if(v->hastext[i] && v->speaker[i] == participant)
    {
      return i;
    }
  }
  if(!create)
  {
    return -1;
  }
  for(int i = 0; i < BRAIN_MAXSPEAKERS; i++)
  {
    if(!v->hastext[i])
    {
      v->speaker[i] = participant;
      return i;
    }
  }
  return -1;
}

/* The step-1 reply: face the speaker (movement intent), then
   the canned sentence as one chat package and an endstream.
   Client -> server chat carries no speaker header; Axon adds
   it when relaying. */
static void BRAIN_REPLY(BRAIN *v, int index)
{
  uint32_t speaker = v->speaker[index];
  v->replied[index] = TRUE;

  if(!v->canspeak)
  {
    E("brain: final text from participant %u, but canspeak is false; not replying", speaker);
    return;
  }

  int peer = BRAIN_PEERFIND(v, speaker, FALSE);
  if(peer >= 0 && v->peerhasposition[peer])
  {
    float dx = v->peerx[peer] - v->ownx;
    float dz = v->peerz[peer] - v->ownz;
    if(dx != 0.0f || dz != 0.0f)
    {
      BRAIN_SENDINTENT(v, 0.0f, 0.0f, atan2f(dx, -dz), BUSPACKAGESTATE_IDLE);
      E("brain: movement intent sent (turn to face participant %u)", speaker);
    }
  }

  int textlen = (int)strlen(v->replytext);
  BRAIN_SENDPACKAGE(v, BUSPACKAGEMT_CHAT, v->replytext, (uint32_t)textlen);
  BRAIN_SENDPACKAGE(v, BUSPACKAGEMT_ENDSTREAM, NULL, 0);
  E("brain: replied to participant %u (%d chars) + endstream", speaker, textlen);
}

static void BRAIN_ONWELCOME(BRAIN *v, BUSPACKAGE *bp)
{
  char buffer[BUSPACKAGE_MAXPAYLOAD + 1];
  memcpy(buffer, bp->payload, bp->payloadlen);
  buffer[bp->payloadlen] = '\0';

  cJSON *json = cJSON_Parse(buffer);
  if(!json)
  {
    E("brain: welcome package did not parse");
    v->failed = TRUE;
    return;
  }

  cJSON *participant = cJSON_GetObjectItemCaseSensitive(json, "participant");
  cJSON *id = cJSON_GetObjectItemCaseSensitive(json, "id");
  cJSON *type = cJSON_GetObjectItemCaseSensitive(json, "type");
  cJSON *name = cJSON_GetObjectItemCaseSensitive(json, "name");
  cJSON *worldid = cJSON_GetObjectItemCaseSensitive(json, "worldid");
  cJSON *canspeak = cJSON_GetObjectItemCaseSensitive(json, "canspeak");
  cJSON *canmove = cJSON_GetObjectItemCaseSensitive(json, "canmove");
  cJSON *spawn = cJSON_GetObjectItemCaseSensitive(json, "spawn");

  if(cJSON_IsNumber(participant)) v->participant = (uint32_t)participant->valuedouble;
  if(cJSON_IsNumber(id)) v->dbid = (long long)id->valuedouble;
  if(cJSON_IsString(type)) snprintf(v->type, sizeof(v->type), "%s", type->valuestring);
  if(cJSON_IsString(name)) snprintf(v->name, sizeof(v->name), "%s", name->valuestring);
  if(cJSON_IsNumber(worldid)) v->worldid = (long long)worldid->valuedouble;
  v->canspeak = cJSON_IsTrue(canspeak);
  v->canmove = cJSON_IsTrue(canmove);
  if(cJSON_IsObject(spawn))
  {
    cJSON *x = cJSON_GetObjectItemCaseSensitive(spawn, "x");
    cJSON *y = cJSON_GetObjectItemCaseSensitive(spawn, "y");
    cJSON *z = cJSON_GetObjectItemCaseSensitive(spawn, "z");
    cJSON *heading = cJSON_GetObjectItemCaseSensitive(spawn, "heading");
    if(cJSON_IsNumber(x)) v->spawnx = (float)x->valuedouble;
    if(cJSON_IsNumber(y)) v->spawny = (float)y->valuedouble;
    if(cJSON_IsNumber(z)) v->spawnz = (float)z->valuedouble;
    if(cJSON_IsNumber(heading)) v->spawnheading = (float)heading->valuedouble;
  }
  cJSON_Delete(json);

  v->ownx = v->spawnx;
  v->owny = v->spawny;
  v->ownz = v->spawnz;
  v->welcomed = TRUE;

  E("brain: welcome - participant %u, id %lld, world %lld, spawn (%.1f, %.1f, %.1f), heading %.2f",
    v->participant, v->dbid, v->worldid, v->spawnx, v->spawny, v->spawnz, v->spawnheading);

  /* Present and stationary: one intent at spawn heading. Axon
     integrates zero input as standing still, so no resend is
     needed while nothing changes. */
  if(v->canmove)
  {
    BRAIN_SENDINTENT(v, 0.0f, 0.0f, v->spawnheading, BUSPACKAGESTATE_IDLE);
    E("brain: movement intent sent (idle at spawn)");
  }
}

static void BRAIN_ONERROR(BRAIN *v, BUSPACKAGE *bp)
{
  char buffer[BUSPACKAGE_MAXPAYLOAD + 1];
  memcpy(buffer, bp->payload, bp->payloadlen);
  buffer[bp->payloadlen] = '\0';

  int code = 0;
  char message[256] = "";
  cJSON *json = cJSON_Parse(buffer);
  if(json)
  {
    cJSON *jcode = cJSON_GetObjectItemCaseSensitive(json, "code");
    cJSON *jmessage = cJSON_GetObjectItemCaseSensitive(json, "message");
    if(cJSON_IsNumber(jcode)) code = jcode->valueint;
    if(cJSON_IsString(jmessage)) snprintf(message, sizeof(message), "%s", jmessage->valuestring);
    cJSON_Delete(json);
  }

  E("brain: axon error %d: %s", code, message);
  /* A refused hello is never retried in a loop (design
     section 5); step 1 has no mid-session recovery either, so
     any error ends this brain. */
  v->failed = TRUE;
}

static void BRAIN_ONPRESENCE(BRAIN *v, BUSPACKAGE *bp)
{
  char buffer[BUSPACKAGE_MAXPAYLOAD + 1];
  memcpy(buffer, bp->payload, bp->payloadlen);
  buffer[bp->payloadlen] = '\0';

  cJSON *json = cJSON_Parse(buffer);
  if(!json)
  {
    return;
  }
  cJSON *participant = cJSON_GetObjectItemCaseSensitive(json, "participant");
  cJSON *type = cJSON_GetObjectItemCaseSensitive(json, "type");
  cJSON *joined = cJSON_GetObjectItemCaseSensitive(json, "joined");
  if(cJSON_IsNumber(participant))
  {
    uint32_t who = (uint32_t)participant->valuedouble;
    if(cJSON_IsTrue(joined))
    {
      int peer = BRAIN_PEERFIND(v, who, TRUE);
      if(peer >= 0 && cJSON_IsString(type))
      {
        snprintf(v->peertype[peer], sizeof(v->peertype[peer]), "%s", type->valuestring);
      }
      E("brain: participant %u joined", who);
    }
    else
    {
      E("brain: participant %u left", who);
    }
  }
  cJSON_Delete(json);
}

static void BRAIN_ONSPEAKING(BRAIN *v, BUSPACKAGE *bp)
{
  (void)v;
  char buffer[BUSPACKAGE_MAXPAYLOAD + 1];
  memcpy(buffer, bp->payload, bp->payloadlen);
  buffer[bp->payloadlen] = '\0';

  cJSON *json = cJSON_Parse(buffer);
  if(!json)
  {
    return;
  }
  cJSON *participant = cJSON_GetObjectItemCaseSensitive(json, "participant");
  cJSON *speaking = cJSON_GetObjectItemCaseSensitive(json, "speaking");
  if(cJSON_IsNumber(participant))
  {
    E("brain: participant %u %s", (uint32_t)participant->valuedouble,
      cJSON_IsTrue(speaking) ? "speaking" : "silent");
  }
  cJSON_Delete(json);
}

static void BRAIN_ONCHAT(BRAIN *v, BUSPACKAGE *bp)
{
  uint32_t speaker = 0;
  const uint8_t *text = NULL;
  uint32_t textlen = 0;
  if(!BUSPACKAGE_SPEAKER(bp, &speaker, &text, &textlen))
  {
    return;
  }
  if(speaker == v->participant)
  {
    return;
  }

  /* Step 1 never answers another clone: two skeleton brains
     would trade canned replies forever. Presence tells the
     type when it was seen; the canned sentence itself is
     also recognised, for a clone that was already present
     before this brain joined (no presence was seen). */
  int peer = BRAIN_PEERFIND(v, speaker, FALSE);
  if(peer >= 0 && strcmp(v->peertype[peer], "clone") == 0)
  {
    E("brain: text from clone participant %u ignored (step 1 answers humans)", speaker);
    return;
  }

  char copy[BRAIN_TEXTCAP];
  uint32_t copylen = textlen;
  if(copylen > sizeof(copy) - 1)
  {
    copylen = sizeof(copy) - 1;
  }
  memcpy(copy, text, copylen);
  copy[copylen] = '\0';

  if(strcmp(copy, v->replytext) == 0)
  {
    E("brain: canned reply heard from participant %u; not answering (loop guard)", speaker);
    return;
  }

  int index = BRAIN_SPEAKERFIND(v, speaker, TRUE);
  if(index < 0)
  {
    E("brain: too many speakers; text from participant %u dropped", speaker);
    return;
  }

  if(v->replied[index])
  {
    /* A new chat after a completed reply always starts a
       new turn from this speaker. */
    v->replied[index] = FALSE;
    v->endstreamseen[index] = FALSE;
  }

  BOOL wasendstream = v->endstreamseen[index];
  snprintf(v->text[index], sizeof(v->text[index]), "%s", copy);
  v->hastext[index] = TRUE;
  v->lasttextat[index] = BRAIN_NOW();

  if(wasendstream && !v->replied[index])
  {
    /* The first chat after the speaker's endstream is the
       STT final Axon owed us: answer it now. */
    BRAIN_REPLY(v, index);
    return;
  }

  E("brain: text from participant %u (%u chars)", speaker, textlen);
}

static void BRAIN_ONENDSTREAM(BRAIN *v, BUSPACKAGE *bp)
{
  if(bp->payloadlen == 0)
  {
    /* No speaker header: Axon's barge-in signal (a human
       started speaking over this clone's synthesised voice).
       Step 1 streams no long text and has nothing to abort;
       the human's own text follows the normal path. */
    E("brain: endstream without speaker (barge-in signal); nothing to abort in step 1");
    return;
  }

  BUSPACKAGESPEAKERHEADER header;
  memcpy(&header, bp->payload, sizeof(header));
  if(header.participant == v->participant)
  {
    return;
  }

  int index = BRAIN_SPEAKERFIND(v, header.participant, TRUE);
  if(index < 0)
  {
    return;
  }
  if(!v->hastext[index])
  {
    /* End of an utterance whose text has not landed yet
       (its final is still coming): open the slot so the
       final is recognised when it arrives. */
    v->speaker[index] = header.participant;
    v->hastext[index] = TRUE;
    v->text[index][0] = '\0';
    v->replied[index] = FALSE;
  }
  v->endstreamseen[index] = TRUE;
  v->endstreamat[index] = BRAIN_NOW();
  E("brain: endstream from participant %u", header.participant);
}

static void BRAIN_ONMOVEMENT(BRAIN *v, BUSPACKAGE *bp)
{
  uint32_t count;
  memcpy(&count, bp->payload, sizeof(count));
  v->nearbycount = (int)count;

  for(uint32_t i = 0; i < count; i++)
  {
    BUSPACKAGEMOVESTATE state;
    memcpy(&state, bp->payload + sizeof(uint32_t) + i * sizeof(BUSPACKAGEMOVESTATE), sizeof(state));
    if(state.participant == v->participant)
    {
      v->ownx = state.px;
      v->owny = state.py;
      v->ownz = state.pz;
    }
    int peer = BRAIN_PEERFIND(v, state.participant, TRUE);
    if(peer >= 0)
    {
      v->peerx[peer] = state.px;
      v->peerz[peer] = state.pz;
      v->peerhasposition[peer] = TRUE;
    }
  }
}

static void BRAIN_ONPACKAGE(void *owner, BUSPACKAGE *bp)
{
  BRAIN *v = (BRAIN *)owner;

  if(!BUSPACKAGE_VALIDATE(bp))
  {
    E("brain: invalid package from axon dropped (type %u, payloadlen %u)", bp->type, bp->payloadlen);
    return;
  }

  switch(bp->type)
  {
    case BUSPACKAGEMT_WELCOME:
      BRAIN_ONWELCOME(v, bp);
      break;

    case BUSPACKAGEMT_ERROR:
      BRAIN_ONERROR(v, bp);
      break;

    case BUSPACKAGEMT_PRESENCE:
      BRAIN_ONPRESENCE(v, bp);
      break;

    case BUSPACKAGEMT_SPEAKING:
      BRAIN_ONSPEAKING(v, bp);
      break;

    case BUSPACKAGEMT_CHAT:
      BRAIN_ONCHAT(v, bp);
      break;

    case BUSPACKAGEMT_ENDSTREAM:
      BRAIN_ONENDSTREAM(v, bp);
      break;

    case BUSPACKAGEMT_MOVEMENT:
      BRAIN_ONMOVEMENT(v, bp);
      break;

    case BUSPACKAGEMT_PCM:
      /* Brains is text-only in the normal path (design
         section 12); Axon does not send clones PCM. Count
         and drop. */
      v->pcmignored++;
      if(v->pcmignored == 1)
      {
        E("brain: pcm package ignored (brains is text-only)");
      }
      break;

    case BUSPACKAGEMT_STATE:
      E("brain: state package received (built axon never sends one; ignored)");
      break;

    case BUSPACKAGEMT_PONG:
      break;

    default:
      E("brain: unexpected package type %u ignored", bp->type);
      break;
  }
}

static void BRAIN_ONESTABLISHED(void *owner)
{
  BRAIN *v = (BRAIN *)owner;

  /* The hello is the first package on the connection -
     nothing may precede it (design section 12). Credentials
     are copied at most 127 bytes per field, so the fixed
     fields stay NUL-padded; their values are never logged. */
  BUSPACKAGEHELLO hello;
  memset(&hello, 0, sizeof(hello));
  size_t keylen = strlen(v->apikey);
  if(keylen > 127)
  {
    keylen = 127;
  }
  memcpy(hello.apikey, v->apikey, keylen);
  size_t userlen = strlen(v->userid);
  if(userlen > 127)
  {
    userlen = 127;
  }
  memcpy(hello.userid, v->userid, userlen);

  BRAIN_SENDPACKAGE(v, BUSPACKAGEMT_HELLO, &hello, sizeof(hello));
  E("brain: connected to axon, hello sent");
}

static void BRAIN_ONDISCONNECT(void *owner)
{
  BRAIN *v = (BRAIN *)owner;
  if(v->stopped)
  {
    return;
  }
  E("brain: connection to axon lost");
  /* Step 1 has no reconnect yet: the clone leaves, like any
     departing participant, and the process stops so a
     supervisor can restart it (design section 10 lists
     reconnect with backoff; it is not part of this step). */
  v->failed = TRUE;
}

BRAIN *BRAIN_CREATE(CONFIG *config)
{
  BRAIN *v = malloc(sizeof(BRAIN));
  if(!v)
  {
    return NULL;
  }
  memset(v, 0, sizeof(BRAIN));
  snprintf(v->apikey, sizeof(v->apikey), "%s", config->apikey);
  snprintf(v->userid, sizeof(v->userid), "%s", config->userid);
  snprintf(v->replytext, sizeof(v->replytext), "%s", config->replytext);

  v->client = AXONCLIENT_CREATE(config->axonurl, v, BRAIN_ONPACKAGE, BRAIN_ONESTABLISHED, BRAIN_ONDISCONNECT);
  if(!v->client)
  {
    free(v);
    return NULL;
  }
  return v;
}

void BRAIN_DESTROY(BRAIN *v)
{
  if(!v)
  {
    return;
  }
  if(v->client)
  {
    AXONCLIENT_DESTROY(v->client);
  }
  free(v);
}

void BRAIN_TICK(BRAIN *v)
{
  if(!v || !v->welcomed || v->failed)
  {
    return;
  }

  double now = BRAIN_NOW();
  for(int i = 0; i < BRAIN_MAXSPEAKERS; i++)
  {
    if(!v->hastext[i] || v->replied[i] || v->text[i][0] == '\0')
    {
      continue;
    }
    if(v->endstreamseen[i])
    {
      if(now - v->endstreamat[i] >= BRAIN_FINALGRACE)
      {
        BRAIN_REPLY(v, i);
      }
    }
    else if(now - v->lasttextat[i] >= BRAIN_SETTLE)
    {
      BRAIN_REPLY(v, i);
    }
  }
}

void BRAIN_STOP(BRAIN *v)
{
  if(!v || v->stopped)
  {
    return;
  }
  v->stopped = TRUE;
  if(v->welcomed && AXONCLIENT_CONNECTED(v->client))
  {
    BRAIN_SENDPACKAGE(v, BUSPACKAGEMT_BYE, NULL, 0);
    E("brain: bye sent");
  }
}

BOOL BRAIN_FAILED(BRAIN *v)
{
  if(!v)
  {
    return TRUE;
  }
  return v->failed;
}
