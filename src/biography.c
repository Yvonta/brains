#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <openssl/evp.h>

#include <cjson/cJSON.h>

#include "log.h"
#include "biography.h"

/* See biography.h for what this module is. The shape of
   the code follows the house pattern of the other
   modules: one struct holding the properties, the
   create/destroy pair, and the work below it. */

struct BIOGRAPHY {
  MEMORY *memory;      /* the clone's memory (not owned) */
  CORTEX *cortex;      /* the think-model client (not owned,
                          may be NULL: no model configured) */
  METERING *metering;  /* may be NULL (the operator import
                          mode runs unmetered by design) */
  char llmroute[32];   /* the configured route, for metering */
  char exportpath[512];/* the biographypath config, "" = the
                          sources store only */
  char clonename[128];
  int seq;             /* requestid uniqueness within the run */
};

/* One parsed line of the import's parse answer. The
   parser validates mechanically; anything it cannot
   place is skipped and counted, never guessed at. */
typedef struct {
  char kind;           /* 'E' event, 'F' fact, 'P' person, 'G' gap */
  char eventtime[32];  /* normalised "YYYY-MM-DD HH:MM:SS" */
  char endtime[32];    /* "" for a point in time */
  char text[1024];
  char certainty[16];
  char about[128];
  char key[128];       /* facts: the subject key */
  BOOL self;           /* facts: about the original himself */
  char name[128];      /* persons */
  char personkind[32];
  char closeness[32];
  int significance;
  char knows[256];
} BIOGRAPHYPARSE;

#define BIOGRAPHY_MAXRECORDS 512
#define BIOGRAPHY_EXCERPT 3400

static void BIOGRAPHY_NOWUTC(char *out, int size)
{
  time_t now = time(NULL);
  struct tm utc;
  gmtime_r(&now, &utc);
  strftime(out, (size_t)size, "%Y-%m-%d %H:%M:%S", &utc);
}

/* SHA-256 as lowercase hex, for the content fingerprints
   the deduplication reads (design v2 section 4.7 step 6). */
static void BIOGRAPHY_SHA256HEX(const char *text, char *out, int outsize)
{
  unsigned char digest[EVP_MAX_MD_SIZE];
  unsigned int digestlen = 0;
  EVP_MD_CTX *ctx = EVP_MD_CTX_new();
  if(!ctx)
  {
    out[0] = '\0';
    return;
  }
  EVP_DigestInit_ex(ctx, EVP_sha256(), NULL);
  EVP_DigestUpdate(ctx, text, strlen(text));
  EVP_DigestFinal_ex(ctx, digest, &digestlen);
  EVP_MD_CTX_free(ctx);
  int written = 0;
  for(unsigned int i = 0; i < digestlen && written + 2 < outsize; i++)
  {
    written += snprintf(out + written, (size_t)(outsize - written),
                        "%02x", digest[i]);
  }
}

/* Normalise a text for fingerprinting: lowercase, keep
   letters, digits and single spaces. Two tellings of the
   same event in the same words fingerprint alike; the
   text comparison that follows decides duplicate versus
   contradiction. */
static void BIOGRAPHY_NORMALISE(const char *in, char *out, int outsize)
{
  int n = 0;
  BOOL space = FALSE;
  for(const char *p = in; *p && n < outsize - 1; p++)
  {
    unsigned char c = (unsigned char)*p;
    if(isalnum(c))
    {
      if(space && n > 0)
      {
        out[n++] = ' ';
      }
      space = FALSE;
      out[n++] = (char)tolower(c);
    }
    else
    {
      space = TRUE;
    }
  }
  out[n] = '\0';
}

/* The fingerprint of one imported event: its when plus
   the first six content words of its text. */
static void BIOGRAPHY_EVENTFINGERPRINT(const char *when, const char *text,
                                       char *out, int outsize)
{
  char normalised[1024];
  BIOGRAPHY_NORMALISE(text, normalised, (int)sizeof(normalised));
  char head[256];
  int words = 0;
  int n = 0;
  for(const char *p = normalised; *p && words < 6 && n < (int)sizeof(head) - 1; p++)
  {
    head[n++] = *p;
    if(*p == ' ')
    {
      words++;
    }
  }
  head[n] = '\0';
  char material[512];
  snprintf(material, sizeof(material), "event|%s|%s", when, head);
  BIOGRAPHY_SHA256HEX(material, out, outsize);
}

static void BIOGRAPHY_FACTFINGERPRINT(const char *key, char *out, int outsize)
{
  char normalised[256];
  BIOGRAPHY_NORMALISE(key, normalised, (int)sizeof(normalised));
  char material[320];
  snprintf(material, sizeof(material), "fact|%s", normalised);
  BIOGRAPHY_SHA256HEX(material, out, outsize);
}

/* The sentence collector for this module's model calls:
   the answer arrives sentence by sentence and is joined
   into one growing text, as the think loop collects its
   reflections. */
typedef struct {
  char *text;
  size_t length;
  size_t cap;
} BIOGRAPHYCOLLECT;

static void BIOGRAPHY_ONSENTENCE(void *owner, const char *sentence)
{
  BIOGRAPHYCOLLECT *collect = (BIOGRAPHYCOLLECT *)owner;
  size_t addition = strlen(sentence) + 1;
  if(collect->length + addition + 1 > collect->cap)
  {
    size_t newcap = collect->cap ? collect->cap * 2 : 4096;
    while(collect->length + addition + 1 > newcap)
    {
      newcap *= 2;
    }
    char *grown = (char *)realloc(collect->text, newcap);
    if(!grown)
    {
      return;
    }
    collect->text = grown;
    collect->cap = newcap;
  }
  if(collect->length > 0)
  {
    collect->text[collect->length++] = ' ';
  }
  memcpy(collect->text + collect->length, sentence, addition - 1);
  collect->length += addition - 1;
  collect->text[collect->length] = '\0';
}

/* Run one model call and collect its answer, returning
   the chat's own status (CORTEX_OK, CORTEX_ABORTED or
   CORTEX_FAILED; CORTEX_FAILED when no model is
   configured). The abort flag is cleared as the call
   starts, the think loop's own pattern for this shared
   client: an abort belongs to the call in flight when
   the conversation took the floor, not to the next one.
   The caller decides what an unanswered or aborted call
   means. */
static int BIOGRAPHY_CALL(BIOGRAPHY *v, const char *system,
                          const char *user, BIOGRAPHYCOLLECT *collect,
                          long long *units)
{
  if(units)
  {
    *units = 0;
  }
  if(!v->cortex)
  {
    return CORTEX_FAILED;
  }
  CORTEXMESSAGE messages[2];
  memset(messages, 0, sizeof(messages));
  snprintf(messages[0].role, sizeof(messages[0].role), "%s", "system");
  snprintf(messages[0].content, sizeof(messages[0].content), "%s", system);
  snprintf(messages[1].role, sizeof(messages[1].role), "%s", "user");
  snprintf(messages[1].content, sizeof(messages[1].content), "%s", user);
  CORTEX_ABORT(v->cortex, FALSE);
  int status = CORTEX_CHAT(v->cortex, messages, 2,
                           BIOGRAPHY_ONSENTENCE, collect);
  if(status != CORTEX_OK)
  {
    return status;
  }
  if(units)
  {
    *units = v->cortex->prompttokens + v->cortex->evaltokens;
  }
  return CORTEX_OK;
}

BIOGRAPHY *BIOGRAPHY_CREATE(MEMORY *memory, CORTEX *cortex,
                            METERING *metering, const char *llmroute,
                            const char *exportpath, const char *clonename)
{
  if(!memory)
  {
    return NULL;
  }
  BIOGRAPHY *v = (BIOGRAPHY *)calloc(1, sizeof(BIOGRAPHY));
  if(!v)
  {
    return NULL;
  }
  v->memory = memory;
  v->cortex = cortex;
  v->metering = metering;
  snprintf(v->llmroute, sizeof(v->llmroute), "%s",
           llmroute ? llmroute : "");
  snprintf(v->exportpath, sizeof(v->exportpath), "%s",
           exportpath ? exportpath : "");
  snprintf(v->clonename, sizeof(v->clonename), "%s",
           clonename ? clonename : "");
  return v;
}

void BIOGRAPHY_DESTROY(BIOGRAPHY *v)
{
  if(!v)
  {
    return;
  }
  free(v);
}

/* ---- the import parse ---- */

/* One "Key: value" field of a parse line: the text after
   the key, up to the next " | " or the end of the line.
   FALSE when the key is absent. */
static BOOL BIOGRAPHY_FIELD(const char *line, const char *key,
                            char *out, int outsize)
{
  char needle[64];
  snprintf(needle, sizeof(needle), "%s: ", key);
  const char *start = strstr(line, needle);
  if(!start)
  {
    return FALSE;
  }
  start += strlen(needle);
  const char *end = strstr(start, " | ");
  size_t length = end ? (size_t)(end - start) : strlen(start);
  if(length >= (size_t)outsize)
  {
    length = (size_t)outsize - 1;
  }
  memcpy(out, start, length);
  out[length] = '\0';
  return TRUE;
}

/* Normalise a parsed when into an eventtime (and an
   endtime for a span). Accepted shapes: YYYY,
   YYYY-MM-DD, YYYY..YYYY, YYYY-MM-DD..YYYY-MM-DD. A bare
   year is the span of that whole year (section 4.6:
   vague dates stay spans). FALSE on anything else. */
static BOOL BIOGRAPHY_WHEN(const char *when, char *eventtime,
                           char *endtime)
{
  char start[16] = "";
  char end[16] = "";
  const char *dots = strstr(when, "..");
  if(dots)
  {
    size_t startlen = (size_t)(dots - when);
    if(startlen >= sizeof(start))
    {
      return FALSE;
    }
    memcpy(start, when, startlen);
    start[startlen] = '\0';
    snprintf(end, sizeof(end), "%s", dots + 2);
  }
  else
  {
    snprintf(start, sizeof(start), "%s", when);
  }
  int startyear = 0;
  int startmonth = 0;
  int startday = 0;
  int fields = sscanf(start, "%4d-%2d-%2d", &startyear, &startmonth,
                      &startday);
  if(fields < 1 || startyear < 1)
  {
    return FALSE;
  }
  if(fields == 1)
  {
    snprintf(eventtime, 32, "%04d-01-01 00:00:00", startyear);
    if(!end[0])
    {
      snprintf(endtime, 32, "%04d-12-31 23:59:59", startyear);
      return TRUE;
    }
  }
  else if(fields == 3 && startmonth >= 1 && startmonth <= 12 &&
          startday >= 1 && startday <= 31)
  {
    snprintf(eventtime, 32, "%04d-%02d-%02d 00:00:00",
             startyear, startmonth, startday);
  }
  else
  {
    return FALSE;
  }
  if(end[0])
  {
    int endyear = 0;
    int endmonth = 0;
    int endday = 0;
    int endfields = sscanf(end, "%4d-%2d-%2d", &endyear, &endmonth,
                           &endday);
    if(endfields == 1 && endyear >= 1)
    {
      snprintf(endtime, 32, "%04d-12-31 23:59:59", endyear);
    }
    else if(endfields == 3 && endmonth >= 1 && endmonth <= 12 &&
            endday >= 1 && endday <= 31)
    {
      snprintf(endtime, 32, "%04d-%02d-%02d 23:59:59",
               endyear, endmonth, endday);
    }
    else
    {
      return FALSE;
    }
  }
  else
  {
    endtime[0] = '\0';
  }
  return TRUE;
}

static BOOL BIOGRAPHY_CERTAINTY(const char *value)
{
  return strcmp(value, "stated") == 0 || strcmp(value, "inferred") == 0 ||
         strcmp(value, "uncertain") == 0;
}

static BOOL BIOGRAPHY_TIER(const char *value)
{
  return strcmp(value, "family") == 0 || strcmp(value, "heart") == 0 ||
         strcmp(value, "friend") == 0 ||
         strcmp(value, "acquaintance") == 0 ||
         strcmp(value, "metonce") == 0;
}

/* The record markers of the parse format. A record runs
   from its marker to the next marker - NOT to the end of
   a line: the answer arrives through the chat client's
   sentence splitter, which joins sentences with spaces
   and may merge or split the model's lines, so the
   marker boundary (the same rule the think loop's review
   segments use) is the only reliable one. */
static const char *BIOGRAPHY_MARKERS[4] = {
  "Event:", "Fact:", "Person:", "Gap:"
};

/* Parse the model's answer into records. Returns the
   record count; *skipped counts the segments that named
   a record kind but did not validate. */
static int BIOGRAPHY_PARSE(const char *answer, BIOGRAPHYPARSE *records,
                           int cap, int *skipped)
{
  int count = 0;
  *skipped = 0;
  int length = (int)strlen(answer);
  int starts[512];
  int kinds[512];
  int found = 0;
  for(int pos = 0; pos < length && found < 512; pos++)
  {
    if(pos > 0 && answer[pos - 1] != ' ' && answer[pos - 1] != '\n' &&
        answer[pos - 1] != '\r' && answer[pos - 1] != '\t')
    {
      continue;
    }
    for(int m = 0; m < 4; m++)
    {
      int markerlen = (int)strlen(BIOGRAPHY_MARKERS[m]);
      if(pos + markerlen <= length &&
          strncmp(answer + pos, BIOGRAPHY_MARKERS[m], (size_t)markerlen) == 0)
      {
        starts[found] = pos;
        kinds[found] = m;
        found++;
        pos += markerlen - 1;
        break;
      }
    }
  }
  for(int s = 0; s < found && count < cap; s++)
  {
    int end = s + 1 < found ? starts[s + 1] : length;
    int segmentlength = end - starts[s];
    char line[3072];
    if(segmentlength > (int)sizeof(line) - 1)
    {
      segmentlength = (int)sizeof(line) - 1;
    }
    memcpy(line, answer + starts[s], (size_t)segmentlength);
    line[segmentlength] = '\0';
    /* A trailing sentence full stop the splitter left on
       the last field is not part of any value but the
       final one's text - and there it belongs. Only the
       segment's own tail is trimmed of whitespace. */
    while(segmentlength > 0 &&
          (line[segmentlength - 1] == ' ' ||
           line[segmentlength - 1] == '\n' ||
           line[segmentlength - 1] == '\r' ||
           line[segmentlength - 1] == '\t'))
    {
      line[--segmentlength] = '\0';
    }
    BIOGRAPHYPARSE *record = &records[count];
    BOOL placed = FALSE;
    BOOL attempted = TRUE;
    if(kinds[s] == 0)
    {
      char when[64];
      memset(record, 0, sizeof(*record));
      record->kind = 'E';
      if(BIOGRAPHY_FIELD(line, "Event", when, (int)sizeof(when)) &&
          BIOGRAPHY_FIELD(line, "Text", record->text,
                          (int)sizeof(record->text)) &&
          record->text[0] &&
          BIOGRAPHY_WHEN(when, record->eventtime, record->endtime))
      {
        if(!BIOGRAPHY_FIELD(line, "Certainty", record->certainty,
                            (int)sizeof(record->certainty)) ||
            !BIOGRAPHY_CERTAINTY(record->certainty))
        {
          snprintf(record->certainty, sizeof(record->certainty),
                   "%s", "uncertain");
        }
        BIOGRAPHY_FIELD(line, "About", record->about,
                        (int)sizeof(record->about));
        if(strcmp(record->about, "-") == 0)
        {
          record->about[0] = '\0';
        }
        placed = TRUE;
      }
    }
    else if(strncmp(line, "Fact:", 5) == 0)
    {
      attempted = TRUE;
      memset(record, 0, sizeof(*record));
      record->kind = 'F';
      if(BIOGRAPHY_FIELD(line, "Fact", record->key,
                         (int)sizeof(record->key)) &&
          record->key[0] &&
          BIOGRAPHY_FIELD(line, "Text", record->text,
                          (int)sizeof(record->text)) &&
          record->text[0])
      {
        if(!BIOGRAPHY_FIELD(line, "Certainty", record->certainty,
                            (int)sizeof(record->certainty)) ||
            !BIOGRAPHY_CERTAINTY(record->certainty))
        {
          snprintf(record->certainty, sizeof(record->certainty),
                   "%s", "uncertain");
        }
        BIOGRAPHY_FIELD(line, "About", record->about,
                        (int)sizeof(record->about));
        if(strcmp(record->about, "-") == 0)
        {
          record->about[0] = '\0';
        }
        char selfvalue[16] = "";
        BIOGRAPHY_FIELD(line, "Self", selfvalue, (int)sizeof(selfvalue));
        record->self = strcmp(selfvalue, "yes") == 0;
        placed = TRUE;
      }
    }
    else if(strncmp(line, "Person:", 7) == 0)
    {
      attempted = TRUE;
      memset(record, 0, sizeof(*record));
      record->kind = 'P';
      if(BIOGRAPHY_FIELD(line, "Person", record->name,
                         (int)sizeof(record->name)) &&
          record->name[0])
      {
        BIOGRAPHY_FIELD(line, "Kind", record->personkind,
                        (int)sizeof(record->personkind));
        if(!record->personkind[0])
        {
          snprintf(record->personkind, sizeof(record->personkind),
                   "%s", "acquaintance");
        }
        BIOGRAPHY_FIELD(line, "Closeness", record->closeness,
                        (int)sizeof(record->closeness));
        if(!BIOGRAPHY_TIER(record->closeness))
        {
          snprintf(record->closeness, sizeof(record->closeness),
                   "%s", "metonce");
        }
        char significance[16] = "";
        BIOGRAPHY_FIELD(line, "Significance", significance,
                        (int)sizeof(significance));
        record->significance = (int)strtol(significance, NULL, 10);
        if(record->significance < 0)
        {
          record->significance = 0;
        }
        if(record->significance > 100)
        {
          record->significance = 100;
        }
        BIOGRAPHY_FIELD(line, "Knows", record->knows,
                        (int)sizeof(record->knows));
        placed = TRUE;
      }
    }
    else if(strncmp(line, "Gap:", 4) == 0)
    {
      attempted = TRUE;
      char when[64];
      memset(record, 0, sizeof(*record));
      record->kind = 'G';
      if(BIOGRAPHY_FIELD(line, "Gap", when, (int)sizeof(when)) &&
          BIOGRAPHY_FIELD(line, "Text", record->text,
                          (int)sizeof(record->text)) &&
          BIOGRAPHY_WHEN(when, record->eventtime, record->endtime) &&
          record->endtime[0])
      {
        placed = TRUE;
      }
    }
    if(placed)
    {
      count++;
    }
    else if(attempted)
    {
      (*skipped)++;
    }
  }
  return count;
}

/* ---- the import (design v2 section 4.7) ---- */

/* A unique sources requestid for one import run: the
   second, a per-run counter, and random bytes, so two
   runs in the same second never share one. */
static void BIOGRAPHY_REQUESTID(BIOGRAPHY *v, char *out, int outsize)
{
  unsigned char random[4] = {0, 0, 0, 0};
  FILE *urandom = fopen("/dev/urandom", "rb");
  if(urandom)
  {
    if(fread(random, 1, sizeof(random), urandom) != sizeof(random))
    {
      random[0] = (unsigned char)(rand() & 0xff);
    }
    fclose(urandom);
  }
  v->seq++;
  snprintf(out, (size_t)outsize, "bio-%lld-%d-%02x%02x%02x%02x",
           (long long)time(NULL), v->seq,
           random[0], random[1], random[2], random[3]);
}

/* One of this import's newly stored events, kept for the
   self-narrative's first volume. */
typedef struct {
  char eventtime[32];
  char text[1024];
} BIOGRAPHYNEWEVENT;

static int BIOGRAPHY_EVENTORDER(const void *a, const void *b)
{
  const BIOGRAPHYNEWEVENT *first = (const BIOGRAPHYNEWEVENT *)a;
  const BIOGRAPHYNEWEVENT *second = (const BIOGRAPHYNEWEVENT *)b;
  return strcmp(first->eventtime, second->eventtime);
}

/* Fill (or, on a re-import, extend) the self-narrative's
   first volume from this run's new events, in the order
   the life was lived. Entries a re-import adds carry the
   day they were learned - volume 1 may gain historical
   detail after activation, each addition marked as
   learned later (section 4.7 step 7); nothing already
   written there is ever rewritten. */
static void BIOGRAPHY_VOLUMEFILL(BIOGRAPHY *v,
                                 BIOGRAPHYNEWEVENT *events, int count,
                                 int version)
{
  if(count <= 0)
  {
    return;
  }
  qsort(events, (size_t)count, sizeof(BIOGRAPHYNEWEVENT),
        BIOGRAPHY_EVENTORDER);
  char *existing = NULL;
  MEMORY_STATEGET(v->memory, "narrativeoriginal", &existing);
  cJSON *volume = existing ? cJSON_Parse(existing) : NULL;
  free(existing);
  if(!volume)
  {
    volume = cJSON_CreateObject();
  }
  if(!volume)
  {
    return;
  }
  cJSON *entries = cJSON_GetObjectItemCaseSensitive(volume, "entries");
  if(!entries)
  {
    entries = cJSON_AddArrayToObject(volume, "entries");
  }
  if(!entries)
  {
    cJSON_Delete(volume);
    return;
  }
  char now[32];
  BIOGRAPHY_NOWUTC(now, (int)sizeof(now));
  int added = 0;
  int unfilled = 0;
  for(int i = 0; i < count; i++)
  {
    BOOL known = FALSE;
    int size = cJSON_GetArraySize(entries);
    for(int j = 0; j < size; j++)
    {
      cJSON *entry = cJSON_GetArrayItem(entries, j);
      cJSON *text = entry ?
        cJSON_GetObjectItemCaseSensitive(entry, "text") : NULL;
      if(text && cJSON_IsString(text) &&
          strcmp(text->valuestring, events[i].text) == 0)
      {
        known = TRUE;
        break;
      }
    }
    if(known)
    {
      continue;
    }
    if(size >= 64)
    {
      unfilled++;
      continue;
    }
    cJSON *entry = cJSON_CreateObject();
    if(!entry)
    {
      continue;
    }
    char date[16];
    snprintf(date, sizeof(date), "%.10s", events[i].eventtime);
    cJSON_AddStringToObject(entry, "date", date);
    cJSON_AddStringToObject(entry, "text", events[i].text);
    if(version > 1)
    {
      char learned[16];
      snprintf(learned, sizeof(learned), "%.10s", now);
      cJSON_AddStringToObject(entry, "learnedat", learned);
    }
    cJSON_AddItemToArray(entries, entry);
    added++;
  }
  if(added > 0)
  {
    char *plain = cJSON_PrintUnformatted(volume);
    if(plain)
    {
      MEMORY_STATESET(v->memory, "narrativeoriginal", plain);
      free(plain);
    }
  }
  E("biography: self-narrative volume 1 (the life I was given) holds "
    "%d entries, %d added by this import%s",
    cJSON_GetArraySize(entries), added,
    unfilled > 0 ? " - the volume is full; the rest stands on the spine only" : "");
  cJSON_Delete(volume);
}

int BIOGRAPHY_IMPORT(BIOGRAPHY *v, const char *text, const char *title,
                     BIOGRAPHYIMPORTRESULT *result)
{
  if(result)
  {
    memset(result, 0, sizeof(*result));
  }
  if(!v || !text)
  {
    return -1;
  }

  /* The spine first: any experience an earlier layer
     wrote without one is indexed before the import adds
     its own (the backfill is idempotent). */
  MEMORY_TIMELINEBACKFILL(v->memory);

  /* Step 1 of section 4.7: the source, whole and
     encrypted, before any parsing - so a failed parse
     loses nothing and a re-import can re-parse. */
  int version = 1;
  long long previousid = 0;
  int previousversion = 0;
  if(MEMORY_SOURCELATESTIMPORT(v->memory, &previousid, &previousversion))
  {
    version = previousversion + 1;
  }
  char requestid[128];
  BIOGRAPHY_REQUESTID(v, requestid, (int)sizeof(requestid));
  long long sourceid = MEMORY_SOURCEADD(v->memory, requestid, "import",
                                        "original", version,
                                        title ? title : "", text, "");
  if(sourceid <= 0)
  {
    E("biography: the source could not be stored; the import stops here");
    return -1;
  }
  if(result)
  {
    result->sourceid = sourceid;
    result->version = version;
  }
  E("biography: source %lld stored whole and encrypted (import "
    "version %d, %d bytes) - parsing follows",
    sourceid, version, (int)strlen(text));

  /* Step 2: the parse pass. Without a model the import
     honestly defers: the source stands stored, nothing
     is half-made, and no activation is written - a later
     import with a model completes it, and the
     fingerprint dedup keeps that re-import from doubling
     the life. */
  if(!v->cortex || (v->llmroute[0] && strcmp(v->llmroute, "cortex") != 0))
  {
    E("biography: no model is configured for the parse; source %lld "
      "stands stored and the parse is deferred to a later import",
      sourceid);
    if(result)
    {
      result->deferred = TRUE;
    }
    return 0;
  }
  const char *system =
    "You are the biography import parser of a clone's memory. You read "
    "a written life - the biography of the person this clone continues "
    "- and return it as parse lines, one record per line, in exactly "
    "these forms and no other text:\n"
    "Event: <when> | Text: <what happened> | Certainty: <stated, "
    "inferred or uncertain> | About: <the person's name, or ->\n"
    "Fact: <short subject key> | Text: <the fact> | Certainty: "
    "<stated, inferred or uncertain> | About: <name or -> | Self: "
    "<yes when the fact is about the person himself, else no>\n"
    "Person: <name> | Kind: <family, partner, friend, acquaintance, "
    "colleague or steward> | Closeness: <family, heart, friend, "
    "acquaintance or metonce> | Significance: <0 to 100> | Knows: "
    "<one line about this person>\n"
    "Gap: <start>..<end> | Text: <what is known about the silent "
    "years>\n"
    "A <when> is a year (1938), a date (1938-05-12), or a span "
    "(1944..1945). Certainty: stated when the source says it plainly, "
    "inferred when it follows from what is said, uncertain when it is "
    "a guess. Keep one record per source passage, in the source's "
    "order. Say nothing else.";
  char excerpt[BIOGRAPHY_EXCERPT + 1];
  snprintf(excerpt, sizeof(excerpt), "%s", text);
  if(strlen(text) > BIOGRAPHY_EXCERPT)
  {
    E("biography: the source is %d bytes; this parse pass reads the "
      "first %d - the whole source stands stored regardless",
      (int)strlen(text), BIOGRAPHY_EXCERPT);
  }
  char user[8192];
  snprintf(user, sizeof(user), "Parse this biography.\n\n%s", excerpt);
  BIOGRAPHYCOLLECT collect;
  memset(&collect, 0, sizeof(collect));
  long long units = 0;
  if(BIOGRAPHY_CALL(v, system, user, &collect, &units) != CORTEX_OK ||
      !collect.text)
  {
    free(collect.text);
    E("biography: the parse call failed; source %lld stands stored "
      "and the parse is deferred to a later import", sourceid);
    if(result)
    {
      result->deferred = TRUE;
    }
    return 0;
  }
  E("biography: the parse of source %lld used %lld model tokens "
    "(operator work at creation time, unmetered)", sourceid, units);
  if(result)
  {
    result->parsed = TRUE;
  }

  BIOGRAPHYPARSE *records = (BIOGRAPHYPARSE *)calloc(
    BIOGRAPHY_MAXRECORDS, sizeof(BIOGRAPHYPARSE));
  MEMORYIMPORTREF *eventindex = (MEMORYIMPORTREF *)calloc(
    MEMORY_IMPORTREF, sizeof(MEMORYIMPORTREF));
  MEMORYIMPORTREF *factindex = (MEMORYIMPORTREF *)calloc(
    MEMORY_IMPORTREF, sizeof(MEMORYIMPORTREF));
  BIOGRAPHYNEWEVENT *newevents = (BIOGRAPHYNEWEVENT *)calloc(
    BIOGRAPHY_MAXRECORDS, sizeof(BIOGRAPHYNEWEVENT));
  if(!records || !eventindex || !factindex || !newevents)
  {
    free(collect.text);
    free(records);
    free(eventindex);
    free(factindex);
    free(newevents);
    E("biography: out of memory during the import of source %lld",
      sourceid);
    return -1;
  }
  int skipped = 0;
  int recordcount = BIOGRAPHY_PARSE(collect.text, records,
                                    BIOGRAPHY_MAXRECORDS, &skipped);
  free(collect.text);
  if(skipped > 0)
  {
    E("biography: %d parse lines of source %lld did not validate and "
      "were skipped", skipped, sourceid);
  }
  int eventknown = MEMORY_IMPORTINDEXLOAD(v->memory, "experiences",
                                          eventindex, MEMORY_IMPORTREF);
  int factknown = MEMORY_IMPORTINDEXLOAD(v->memory, "facts",
                                         factindex, MEMORY_IMPORTREF);
  if(eventknown < 0)
  {
    eventknown = 0;
  }
  if(factknown < 0)
  {
    factknown = 0;
  }

  /* The gaps already on the spine, for the gap dedup. */
  MEMORYTIMELINE *spine = NULL;
  int spinecount = 0;
  MEMORY_TIMELINELOAD(v->memory, "original", &spine, &spinecount);

  int events = 0;
  int facts = 0;
  int persons = 0;
  int gaps = 0;
  int duplicates = 0;
  int contradictions = 0;
  int neweventcount = 0;
  int passage = 0;
  for(int i = 0; i < recordcount; i++)
  {
    BIOGRAPHYPARSE *record = &records[i];
    passage++;
    char sourcepassage[96];
    snprintf(sourcepassage, sizeof(sourcepassage),
             "source %lld passage %d", sourceid, passage);
    if(record->kind == 'E')
    {
      char when[64];
      if(record->endtime[0])
      {
        snprintf(when, sizeof(when), "%.10s..%.10s",
                 record->eventtime, record->endtime);
      }
      else
      {
        snprintf(when, sizeof(when), "%.10s", record->eventtime);
      }
      char fingerprint[80];
      BIOGRAPHY_EVENTFINGERPRINT(when, record->text,
                                 fingerprint, (int)sizeof(fingerprint));
      /* The fingerprint names the moment, not the
         telling: several alternatives can share it. A
         duplicate is an exact telling found among ALL
         of them; a new telling of a known moment is a
         contradiction against the first. */
      int match = -1;
      BOOL exact = FALSE;
      for(int j = 0; j < eventknown; j++)
      {
        if(strcmp(eventindex[j].fingerprint, fingerprint) == 0)
        {
          if(match < 0)
          {
            match = j;
          }
          if(strcmp(eventindex[j].text, record->text) == 0)
          {
            exact = TRUE;
          }
        }
      }
      if(exact)
      {
        duplicates++;
        continue;
      }
      char recordrequest[128];
      snprintf(recordrequest, sizeof(recordrequest),
               "bio-%lld-e-%d", sourceid, passage);
      long long id = MEMORY_EXPERIENCEADDIMPORT(
        v->memory, recordrequest, record->text, record->eventtime,
        record->endtime, sourceid, sourcepassage, fingerprint,
        record->certainty, 50, record->about);
      if(id <= 0)
      {
        continue;
      }
      events++;
      if(neweventcount < BIOGRAPHY_MAXRECORDS)
      {
        snprintf(newevents[neweventcount].eventtime,
                 sizeof(newevents[neweventcount].eventtime), "%s",
                 record->eventtime);
        snprintf(newevents[neweventcount].text,
                 sizeof(newevents[neweventcount].text), "%s",
                 record->text);
        neweventcount++;
      }
      if(match >= 0)
      {
        /* The same moment, told differently: both
           tellings stand, flagged as alternatives -
           never merged, never resolved (section 4.7
           step 5). */
        MEMORY_EXPERIENCELINKALTERNATIVES(v->memory,
                                          eventindex[match].id, id);
        contradictions++;
      }
      if(eventknown < MEMORY_IMPORTREF)
      {
        MEMORYIMPORTREF *ref = &eventindex[eventknown++];
        memset(ref, 0, sizeof(*ref));
        ref->id = id;
        snprintf(ref->fingerprint, sizeof(ref->fingerprint), "%s",
                 fingerprint);
        snprintf(ref->text, sizeof(ref->text), "%s", record->text);
      }
    }
    else if(record->kind == 'F')
    {
      char fingerprint[80];
      BIOGRAPHY_FACTFINGERPRINT(record->key,
                                fingerprint, (int)sizeof(fingerprint));
      /* As with events: the fingerprint names the
         subject, and a subject can stand in alternatives
         - an exact telling among them is the duplicate. */
      int match = -1;
      BOOL exact = FALSE;
      for(int j = 0; j < factknown; j++)
      {
        if(strcmp(factindex[j].fingerprint, fingerprint) == 0)
        {
          if(match < 0)
          {
            match = j;
          }
          if(strcmp(factindex[j].text, record->text) == 0)
          {
            exact = TRUE;
          }
        }
      }
      if(exact)
      {
        duplicates++;
        continue;
      }
      char recordrequest[128];
      snprintf(recordrequest, sizeof(recordrequest),
               "bio-%lld-f-%d", sourceid, passage);
      long long id = MEMORY_FACTADDIMPORT(
        v->memory, recordrequest, "original", "fact", record->self, 50,
        record->text, record->about, fingerprint, sourceid,
        record->certainty);
      if(id <= 0)
      {
        continue;
      }
      facts++;
      if(match >= 0)
      {
        MEMORY_FACTLINKALTERNATIVES(v->memory, factindex[match].id, id);
        contradictions++;
      }
      if(factknown < MEMORY_IMPORTREF)
      {
        MEMORYIMPORTREF *ref = &factindex[factknown++];
        memset(ref, 0, sizeof(*ref));
        ref->id = id;
        snprintf(ref->fingerprint, sizeof(ref->fingerprint), "%s",
                 fingerprint);
        snprintf(ref->text, sizeof(ref->text), "%s", record->text);
      }
    }
    else if(record->kind == 'P')
    {
      BOOL created = FALSE;
      long long id = MEMORY_PERSONSEEDIMPORT(
        v->memory, record->name, record->personkind, record->closeness,
        record->significance, record->knows, sourceid, &created);
      if(id > 0 && created)
      {
        persons++;
      }
      else if(id > 0)
      {
        duplicates++;
      }
    }
    else if(record->kind == 'G')
    {
      BOOL known = FALSE;
      for(int j = 0; j < spinecount; j++)
      {
        if(strcmp(spine[j].kind, "gap") == 0 &&
            strcmp(spine[j].eventtime, record->eventtime) == 0 &&
            strcmp(spine[j].endtime, record->endtime) == 0)
        {
          known = TRUE;
          break;
        }
      }
      if(known)
      {
        duplicates++;
        continue;
      }
      if(MEMORY_TIMELINEADD(v->memory, "original", "gap",
                            record->eventtime, record->endtime,
                            NULL, 0, record->text))
      {
        gaps++;
      }
    }
  }
  MEMORY_TIMELINEFREE(spine, spinecount);

  /* Volume 1 of the self-narrative, filled from the
     imported life (section 4.7 step 7). It closes at the
     activation below: no code path appends lived entries
     to it, so what the import writes is what it holds. */
  BIOGRAPHY_VOLUMEFILL(v, newevents, neweventcount, version);

  /* The activation, written last and exactly once: the
     seam between the given life and the clone's own. A
     re-import never writes a second one. */
  BOOL activated = FALSE;
  char activationwhen[32];
  if(!MEMORY_TIMELINEACTIVATION(v->memory, activationwhen,
                                (int)sizeof(activationwhen)))
  {
    char now[32];
    BIOGRAPHY_NOWUTC(now, (int)sizeof(now));
    if(MEMORY_TIMELINEADD(v->memory, "clone", "activation", now,
                          NULL, NULL, 0, NULL))
    {
      activated = TRUE;
      E("biography: the activation is written - the given life is "
        "complete and the clone's own life begins here");
    }
  }

  if(result)
  {
    result->events = events;
    result->facts = facts;
    result->persons = persons;
    result->gaps = gaps;
    result->duplicates = duplicates;
    result->contradictions = contradictions;
    result->activated = activated;
  }
  E("biography: import of source %lld complete: %d events, %d facts, "
    "%d persons, %d gaps new; %d duplicates skipped, %d contradictions "
    "kept as alternatives; activation %s",
    sourceid, events, facts, persons, gaps, duplicates, contradictions,
    activated ? "written" : "already standing");
  free(records);
  free(eventindex);
  free(factindex);
  free(newevents);
  return 0;
}

int BIOGRAPHY_IMPORTFILE(BIOGRAPHY *v, const char *path,
                         BIOGRAPHYIMPORTRESULT *result)
{
  if(!v || !path)
  {
    return -1;
  }
  FILE *file = fopen(path, "rb");
  if(!file)
  {
    E("biography: cannot open the biography file %s", path);
    return -1;
  }
  fseek(file, 0, SEEK_END);
  long size = ftell(file);
  fseek(file, 0, SEEK_SET);
  if(size < 0)
  {
    fclose(file);
    return -1;
  }
  char *text = (char *)malloc((size_t)size + 1);
  if(!text)
  {
    fclose(file);
    return -1;
  }
  size_t read = fread(text, 1, (size_t)size, file);
  fclose(file);
  text[read] = '\0';
  const char *title = strrchr(path, '/');
  title = title ? title + 1 : path;
  int status = BIOGRAPHY_IMPORT(v, text, title, result);
  free(text);
  return status;
}

/* ---- the export (design v2 section 4.7, decision 12) ---- */

/* Append to a growing string, for the listing and the
   document assembly. */
static void BIOGRAPHY_ADD(char **buffer, size_t *length, size_t *cap,
                          const char *text)
{
  size_t addition = strlen(text);
  if(*length + addition + 1 > *cap)
  {
    size_t newcap = *cap ? *cap * 2 : 4096;
    while(*length + addition + 1 > newcap)
    {
      newcap *= 2;
    }
    char *grown = (char *)realloc(*buffer, newcap);
    if(!grown)
    {
      return;
    }
    *buffer = grown;
    *cap = newcap;
  }
  memcpy(*buffer + *length, text, addition + 1);
  *length += addition;
}

/* The material of one life, as the listing the export's
   prose call works from: the spine's events and gaps in
   order, then the life's standing facts, then its
   persons. Read through the timeline, as the design
   says - the export walks the spine. */
static void BIOGRAPHY_LISTING(BIOGRAPHY *v, const char *lifeowner,
                              char **out)
{
  char *listing = NULL;
  size_t length = 0;
  size_t cap = 0;
  MEMORYTIMELINE *spine = NULL;
  int spinecount = 0;
  MEMORY_TIMELINELOAD(v->memory, lifeowner, &spine, &spinecount);
  int number = 0;
  for(int i = 0; i < spinecount; i++)
  {
    MEMORYTIMELINE *entry = &spine[i];
    if(strcmp(entry->kind, "event") == 0 &&
        strcmp(entry->recordtype, "experience") == 0 &&
        entry->recordid > 0)
    {
      char text[MEMORY_RECALLTEXT];
      char kind[32];
      if(!MEMORY_EXPERIENCEGETTEXT(v->memory, entry->recordid,
                                   text, (int)sizeof(text),
                                   kind, (int)sizeof(kind)))
      {
        continue;
      }
      number++;
      char line[4400];
      if(entry->endtime[0] &&
          strncmp(entry->endtime, entry->eventtime, 10) != 0)
      {
        snprintf(line, sizeof(line), "E%d [%.10s to %.10s] %s\n",
                 number, entry->eventtime, entry->endtime, text);
      }
      else
      {
        snprintf(line, sizeof(line), "E%d [%.10s] %s\n",
                 number, entry->eventtime, text);
      }
      BIOGRAPHY_ADD(&listing, &length, &cap, line);
    }
    else if(strcmp(entry->kind, "gap") == 0)
    {
      number++;
      char line[4400];
      snprintf(line, sizeof(line), "GAP [%.10s to %.10s] %s\n",
               entry->eventtime, entry->endtime,
               entry->payload ? entry->payload :
               "nothing is recorded about these years");
      BIOGRAPHY_ADD(&listing, &length, &cap, line);
    }
    /* The activation is not material: it is the seam,
       and the composer renders it as the chapter break. */
  }
  MEMORY_TIMELINEFREE(spine, spinecount);

  /* FACTSLOAD reads every fact there is; this life's
     standing (not superseded) facts are this part's
     material. */
  MEMORYFACT *facts = (MEMORYFACT *)calloc(128, sizeof(MEMORYFACT));
  if(facts)
  {
    int factcount = MEMORY_FACTSLOAD(v->memory, facts, 128);
    for(int i = 0; i < factcount; i++)
    {
      if(strcmp(facts[i].lifeowner, lifeowner) != 0 ||
          facts[i].superseded)
      {
        continue;
      }
      number++;
      char line[4400];
      snprintf(line, sizeof(line), "F%d [fact, %s] %s\n",
               number, facts[i].certainty, facts[i].text);
      BIOGRAPHY_ADD(&listing, &length, &cap, line);
    }
    free(facts);
  }
  MEMORYPERSON *persons = (MEMORYPERSON *)calloc(64, sizeof(MEMORYPERSON));
  if(persons)
  {
    int personcount = MEMORY_PERSONSLOAD(v->memory, persons, 64);
    for(int i = 0; i < personcount; i++)
    {
      BOOL original = strcmp(lifeowner, "original") == 0;
      const char *kind = original ? persons[i].originalkind :
                                    persons[i].clonekind;
      const char *closeness = original ? persons[i].originalcloseness :
                                         persons[i].clonecloseness;
      if(!kind[0])
      {
        continue;
      }
      number++;
      char line[512];
      snprintf(line, sizeof(line), "P%d %s (%s, %s)\n",
               number, persons[i].name, kind, closeness);
      BIOGRAPHY_ADD(&listing, &length, &cap, line);
    }
    free(persons);
  }
  *out = listing;
}

/* One part's prose, written by the model from the
   listing. The call meters itself like the think loop's
   (section 4.7's exports are the clone's own writing,
   and his writing costs what his thinking costs). NULL
   when the call failed - no export is better than a
   fabricated one. */
static char *BIOGRAPHY_PROSE(BIOGRAPHY *v, const char *listing)
{
  const char *system =
    "You are writing a biography export: one part of a life, as "
    "readable prose in the first person, from the material listed "
    "below. Use only the material; do not invent facts, dates or "
    "feelings. Write one continuous text and nothing else.";
  char excerpt[BIOGRAPHY_EXCERPT + 1];
  snprintf(excerpt, sizeof(excerpt), "%s", listing ? listing : "");
  char user[8192];
  snprintf(user, sizeof(user),
           "Write this part of the biography now.\n\n%s", excerpt);
  /* The export runs on the think worker, whose client
     the conversation may abort at any moment - the
     floor always wins, as it does for a thought. An
     aborted writing is retried in the next quiet
     moment, up to three attempts within this same
     execution of the wish; a hard failure is not
     retried. What an abort discards is never metered:
     only the completed call reports its units. */
  BIOGRAPHYCOLLECT collect;
  long long units = 0;
  int status = CORTEX_FAILED;
  for(int attempt = 1; attempt <= 3; attempt++)
  {
    memset(&collect, 0, sizeof(collect));
    units = 0;
    status = BIOGRAPHY_CALL(v, system, user, &collect, &units);
    if(status == CORTEX_OK && collect.text)
    {
      break;
    }
    free(collect.text);
    collect.text = NULL;
    if(status != CORTEX_ABORTED)
    {
      break;
    }
    if(attempt < 3)
    {
      E("biography: the export's writing was aborted by the "
        "conversation; it retries in the next quiet moment "
        "(attempt %d of 3)", attempt + 1);
    }
  }
  if(status != CORTEX_OK || !collect.text)
  {
    if(status == CORTEX_ABORTED)
    {
      E("biography: the export's writing was aborted three "
        "times; the wish stands unexecuted");
    }
    return NULL;
  }
  if(units > 0 && v->metering)
  {
    char requestid[96];
    if(METERING_REPORT(v->metering, v->memory, "llm", "bio",
                       v->llmroute, units, requestid,
                       (int)sizeof(requestid)))
    {
      E("biography: the export's writing metered %lld llm units "
        "(requestid %s)", units, requestid);
    }
    else
    {
      E("biography: the export's %lld llm units could not be queued "
        "for metering", units);
    }
  }
  return collect.text;
}

/* Write the document to the configured directory, when
   one is configured. The sources store always keeps its
   encrypted copy regardless. */
static void BIOGRAPHY_WRITEFILE(BIOGRAPHY *v, const char *form,
                                const char *document)
{
  if(!v->exportpath[0])
  {
    return;
  }
  char now[32];
  BIOGRAPHY_NOWUTC(now, (int)sizeof(now));
  char stamp[32];
  snprintf(stamp, sizeof(stamp), "%.4s%.2s%.2s-%.2s%.2s%.2s",
           now, now + 5, now + 8, now + 11, now + 14, now + 17);
  char path[768];
  snprintf(path, sizeof(path), "%s/biography-%s-%s.md",
           v->exportpath, form, stamp);
  FILE *file = fopen(path, "w");
  if(!file)
  {
    E("biography: the export file %s could not be written; the "
      "document stands in the sources store", path);
    return;
  }
  fwrite(document, 1, strlen(document), file);
  fclose(file);
  E("biography: the export was also written to %s (%d bytes)",
    path, (int)strlen(document));
}

long long BIOGRAPHY_EXPORT(BIOGRAPHY *v, const char *form)
{
  if(!v || !form)
  {
    return 0;
  }
  BOOL cloneform = strcmp(form, "clone") == 0;
  BOOL originalform = strcmp(form, "original") == 0;
  BOOL combinedform = strcmp(form, "combined") == 0;
  BOOL sourceform = strcmp(form, "source") == 0;
  if(!cloneform && !originalform && !combinedform && !sourceform)
  {
    E("biography: '%s' is not an export form; nothing was written",
      form);
    return 0;
  }
  MEMORY_TIMELINEBACKFILL(v->memory);

  char *document = NULL;
  size_t doclength = 0;
  size_t doccap = 0;
  const char *lifeowner = form;
  const char *note =
    "written by the clone himself, through his own wish and his own "
    "review (decision 12)";

  if(sourceform)
  {
    /* The imported source document itself, verbatim -
       section 4.7's fourth, separately exportable
       document. It rides the same clone-only path as
       every other form. */
    long long sourceid = 0;
    int sourceversion = 0;
    if(!MEMORY_SOURCELATESTIMPORT(v->memory, &sourceid, &sourceversion))
    {
      E("biography: there is no imported source to export");
      return 0;
    }
    char *sourcetext = NULL;
    if(!MEMORY_SOURCELOAD(v->memory, sourceid, NULL, &sourcetext, NULL))
    {
      return 0;
    }
    BIOGRAPHY_ADD(&document, &doclength, &doccap, sourcetext);
    free(sourcetext);
    lifeowner = "original";
    note = "the imported source document itself, exported by the "
           "clone himself (decision 12)";
  }
  else
  {
    char *proseoriginal = NULL;
    char *proseclone = NULL;
    if(originalform || combinedform)
    {
      char *listing = NULL;
      BIOGRAPHY_LISTING(v, "original", &listing);
      proseoriginal = BIOGRAPHY_PROSE(v, listing);
      free(listing);
      if(!proseoriginal)
      {
        E("biography: the export's writing failed; no export was "
          "kept");
        return 0;
      }
    }
    if(cloneform || combinedform)
    {
      char *listing = NULL;
      BIOGRAPHY_LISTING(v, "clone", &listing);
      proseclone = BIOGRAPHY_PROSE(v, listing);
      free(listing);
      if(!proseclone)
      {
        free(proseoriginal);
        E("biography: the export's writing failed; no export was "
          "kept");
        return 0;
      }
    }
    if(originalform || combinedform)
    {
      BIOGRAPHY_ADD(&document, &doclength, &doccap,
                    "# The life I was given\n\n");
      BIOGRAPHY_ADD(&document, &doclength, &doccap, proseoriginal);
      BIOGRAPHY_ADD(&document, &doclength, &doccap, "\n");
    }
    if(combinedform)
    {
      /* The activation as a visible chapter break -
         never a silent merge (section 4.7). */
      char activation[32] = "";
      char date[24] = "an unrecorded day";
      if(MEMORY_TIMELINEACTIVATION(v->memory, activation,
                                   (int)sizeof(activation)))
      {
        snprintf(date, sizeof(date), "%.10s", activation);
      }
      char breakline[256];
      snprintf(breakline, sizeof(breakline),
               "\n---\n\n**Activation — %s. Here the given life ends "
               "and my own life begins.**\n\n---\n\n",
               date);
      BIOGRAPHY_ADD(&document, &doclength, &doccap, breakline);
    }
    if(cloneform || combinedform)
    {
      BIOGRAPHY_ADD(&document, &doclength, &doccap,
                    "# The life I am living\n\n");
      BIOGRAPHY_ADD(&document, &doclength, &doccap, proseclone);
      BIOGRAPHY_ADD(&document, &doclength, &doccap, "\n");
    }
    free(proseoriginal);
    free(proseclone);
  }
  if(!document)
  {
    return 0;
  }

  int version = MEMORY_SOURCECOUNT(v->memory, "export", lifeowner) + 1;
  if(version < 1)
  {
    version = 1;
  }
  char requestid[128];
  BIOGRAPHY_REQUESTID(v, requestid, (int)sizeof(requestid));
  char title[128];
  snprintf(title, sizeof(title), "Biography export (%s)", form);
  long long id = MEMORY_SOURCEADD(v->memory, requestid, "export",
                                  lifeowner, version, title, document,
                                  note);
  if(id <= 0)
  {
    free(document);
    E("biography: the export could not be kept in the sources store");
    return 0;
  }
  E("biography: the %s export stands written by the clone himself "
    "(sources %lld, version %d)", form, id, version);
  BIOGRAPHY_WRITEFILE(v, form, document);
  free(document);
  return id;
}
