#include "cortex.h"

#include <curl/curl.h>
#include <cjson/cJSON.h>

/*
 * Sentence splitting, kept deliberately simple: a sentence
 * ends at '.', '!', '?' or the UTF-8 ellipsis when what
 * follows is a blank (or the stream ends and flushes). A
 * closing quote or bracket right after the punctuation
 * belongs to the sentence. Decimals ("3.5") do not split -
 * the next character is a digit, not a blank. Abbreviations
 * with a blank after them ("Mr. Smith") do split early; for
 * spoken replies that costs a breath, not meaning, and the
 * simple rule stays predictable.
 */

static void CORTEX_EMIT(CORTEX *v, int emitlen)
{
  char out[CORTEX_SENTENCECAP];
  int n = emitlen;
  if(n > (int)sizeof(out) - 1)
  {
    n = (int)sizeof(out) - 1;
  }
  memcpy(out, v->sentence, (size_t)n);
  out[n] = '\0';
  while(n > 0 && (out[n - 1] == ' ' || out[n - 1] == '\n' || out[n - 1] == '\r' || out[n - 1] == '\t'))
  {
    out[--n] = '\0';
  }
  if(n > 0 && v->onsentence)
  {
    v->onsentence(v->sentenceowner, out);
    v->sentences++;
  }

  int rest = v->sentencelen - emitlen;
  if(rest > 0)
  {
    memmove(v->sentence, v->sentence + emitlen, (size_t)rest);
  }
  v->sentencelen = rest;
  int skip = 0;
  while(skip < v->sentencelen &&
        (v->sentence[skip] == ' ' || v->sentence[skip] == '\n' || v->sentence[skip] == '\r' || v->sentence[skip] == '\t'))
  {
    skip++;
  }
  if(skip > 0)
  {
    v->sentencelen -= skip;
    if(v->sentencelen > 0)
    {
      memmove(v->sentence, v->sentence + skip, (size_t)v->sentencelen);
    }
  }
  v->sentence[v->sentencelen] = '\0';
}

static void CORTEX_SCAN(CORTEX *v)
{
  for(;;)
  {
    BOOL emitted = FALSE;
    for(int i = 0; i < v->sentencelen; i++)
    {
      int endpos = 0;
      char c = v->sentence[i];
      if(c == '.' || c == '!' || c == '?')
      {
        endpos = i + 1;
      }
      else if((unsigned char)c == 0xA6 && i >= 2 &&
              (unsigned char)v->sentence[i - 1] == 0x80 &&
              (unsigned char)v->sentence[i - 2] == 0xE2)
      {
        endpos = i + 1; /* the UTF-8 ellipsis, three bytes */
      }
      else
      {
        continue;
      }
      int j = endpos;
      if(j < v->sentencelen &&
         (v->sentence[j] == '"' || v->sentence[j] == '\'' || v->sentence[j] == ')' || v->sentence[j] == ']'))
      {
        j++;
      }
      if(j >= v->sentencelen)
      {
        break; /* what follows the punctuation is not known yet */
      }
      if(v->sentence[j] == ' ' || v->sentence[j] == '\n' || v->sentence[j] == '\r' || v->sentence[j] == '\t')
      {
        CORTEX_EMIT(v, j);
        emitted = TRUE;
        break;
      }
      /* Not a sentence end (a decimal, a run of dots, ...):
         keep scanning for a later one. */
    }
    if(emitted)
    {
      continue;
    }
    if(v->sentencelen >= CORTEX_SENTENCECAP - 1)
    {
      /* No punctuation in a whole buffer full of text: cut
         at the last blank so one spoken sentence cannot grow
         without bound. */
      int cut = -1;
      for(int i = v->sentencelen - 1; i > 0; i--)
      {
        if(v->sentence[i] == ' ')
        {
          cut = i;
          break;
        }
      }
      CORTEX_EMIT(v, cut > 0 ? cut : v->sentencelen);
      continue;
    }
    break;
  }
}

static void CORTEX_FEED(CORTEX *v, const char *text)
{
  for(const char *p = text; *p; p++)
  {
    if(v->sentencelen < CORTEX_SENTENCECAP - 1)
    {
      v->sentence[v->sentencelen++] = *p;
      v->sentence[v->sentencelen] = '\0';
    }
    CORTEX_SCAN(v);
  }
}

static void CORTEX_FLUSH(CORTEX *v)
{
  if(v->sentencelen > 0)
  {
    CORTEX_EMIT(v, v->sentencelen);
  }
}

static void CORTEX_ONLINE(CORTEX *v, const char *line)
{
  if(!line[0])
  {
    return;
  }
  cJSON *json = cJSON_Parse(line);
  if(!json)
  {
    v->streamfailed = TRUE;
    E("cortex: unparsable stream line dropped");
    return;
  }
  cJSON *error = cJSON_GetObjectItemCaseSensitive(json, "error");
  if(cJSON_IsString(error))
  {
    v->streamfailed = TRUE;
    E("cortex: ollama reported an error");
    cJSON_Delete(json);
    return;
  }
  cJSON *message = cJSON_GetObjectItemCaseSensitive(json, "message");
  if(cJSON_IsObject(message))
  {
    cJSON *content = cJSON_GetObjectItemCaseSensitive(message, "content");
    if(cJSON_IsString(content) && content->valuestring)
    {
      CORTEX_FEED(v, content->valuestring);
    }
  }
  cJSON *done = cJSON_GetObjectItemCaseSensitive(json, "done");
  if(cJSON_IsTrue(done))
  {
    v->done = TRUE;
    /* The final object also carries Ollama's token counts
       (step 3 metering units); counts only, never content. */
    cJSON *promptcount = cJSON_GetObjectItemCaseSensitive(json, "prompt_eval_count");
    cJSON *evalcount = cJSON_GetObjectItemCaseSensitive(json, "eval_count");
    if(cJSON_IsNumber(promptcount))
    {
      v->prompttokens = (long long)promptcount->valuedouble;
    }
    if(cJSON_IsNumber(evalcount))
    {
      v->evaltokens = (long long)evalcount->valuedouble;
    }
    CORTEX_FLUSH(v);
  }
  cJSON_Delete(json);
}

static size_t CORTEX_WRITE(void *ptr, size_t size, size_t nmemb, void *userdata)
{
  CORTEX *v = (CORTEX *)userdata;
  size_t total = size * nmemb;
  if(v->abort)
  {
    return 0;
  }
  const char *bytes = (const char *)ptr;
  for(size_t i = 0; i < total; i++)
  {
    char c = bytes[i];
    if(c == '\n')
    {
      v->line[v->linelen] = '\0';
      CORTEX_ONLINE(v, v->line);
      v->linelen = 0;
    }
    else if(c != '\r')
    {
      if(v->linelen < (int)sizeof(v->line) - 1)
      {
        v->line[v->linelen++] = c;
      }
      else
      {
        /* A single NDJSON object longer than the buffer
           cannot be a token line; drop it and flag the
           stream, rather than parsing a fragment. */
        v->streamfailed = TRUE;
        v->linelen = 0;
      }
    }
  }
  return total;
}

static int CORTEX_PROGRESS(void *clientp, curl_off_t dltotal, curl_off_t dlnow,
                           curl_off_t ultotal, curl_off_t ulnow)
{
  (void)dltotal;
  (void)dlnow;
  (void)ultotal;
  (void)ulnow;
  CORTEX *v = (CORTEX *)clientp;
  return v->abort ? 1 : 0;
}

/* The embed answer is one JSON document, not a stream:
   it is accumulated whole in this growable buffer (the
   yvontaapi module's response shape, kept local here). */
typedef struct {
  char *data;
  size_t len;
  size_t cap;
} CORTEXEMBEDRESPONSE;

static size_t CORTEX_EMBEDWRITE(void *contents, size_t size, size_t nmemb, void *userp)
{
  size_t realsize = size * nmemb;
  CORTEXEMBEDRESPONSE *response = (CORTEXEMBEDRESPONSE *)userp;

  if(response->len + realsize + 1 > response->cap)
  {
    size_t newcap = (response->len + realsize + 1) * 2;
    char *newdata = realloc(response->data, newcap);
    if(!newdata)
    {
      return 0;
    }
    response->data = newdata;
    response->cap = newcap;
  }
  memcpy(response->data + response->len, contents, realsize);
  response->len += realsize;
  response->data[response->len] = '\0';
  return realsize;
}

int CORTEX_EMBED(CORTEX *v, const char *model, const char *text,
                 float *vector, int vectorcap, int *dimension, long long *tokens)
{
  if(!v || !model || !model[0] || !text || !vector || vectorcap <= 0 || !dimension)
  {
    return CORTEX_FAILED;
  }
  *dimension = 0;
  if(tokens)
  {
    *tokens = 0;
  }
  if(v->abort)
  {
    return CORTEX_ABORTED;
  }

  /* Ollama's embed body: {model, input} - one input here,
     one vector back (design v2 section 5.2). */
  cJSON *root = cJSON_CreateObject();
  if(!root)
  {
    return CORTEX_FAILED;
  }
  cJSON_AddStringToObject(root, "model", model);
  cJSON_AddStringToObject(root, "input", text);
  char *body = cJSON_PrintUnformatted(root);
  cJSON_Delete(root);
  if(!body)
  {
    return CORTEX_FAILED;
  }

  char base[512];
  snprintf(base, sizeof(base), "%s", v->baseurl);
  size_t baselen = strlen(base);
  while(baselen > 0 && base[baselen - 1] == '/')
  {
    base[--baselen] = '\0';
  }
  char url[600];
  snprintf(url, sizeof(url), "%s/api/embed", base);

  CORTEXEMBEDRESPONSE response;
  memset(&response, 0, sizeof(response));

  CURL *curl = curl_easy_init();
  if(!curl)
  {
    free(body);
    return CORTEX_FAILED;
  }
  struct curl_slist *headers = NULL;
  headers = curl_slist_append(headers, "Content-Type: application/json");
  char keyheader[600];
  if(v->apikey[0])
  {
    snprintf(keyheader, sizeof(keyheader), "API-Key: %s", v->apikey);
    headers = curl_slist_append(headers, keyheader);
  }
  curl_easy_setopt(curl, CURLOPT_URL, url);
  curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body);
  curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, (long)strlen(body));
  curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
  curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, CORTEX_EMBEDWRITE);
  curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
  curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
  curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, CORTEX_PROGRESS);
  curl_easy_setopt(curl, CURLOPT_XFERINFODATA, v);
  curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 5L);
  curl_easy_setopt(curl, CURLOPT_TIMEOUT, 120L);

  CURLcode rc = curl_easy_perform(curl);
  long httpstatus = 0;
  curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &httpstatus);
  curl_easy_cleanup(curl);
  curl_slist_free_all(headers);
  free(body);

  if(v->abort || rc == CURLE_ABORTED_BY_CALLBACK)
  {
    free(response.data);
    E("cortex: embed aborted");
    return CORTEX_ABORTED;
  }
  if(rc != CURLE_OK || httpstatus != 200 || !response.data)
  {
    /* An unknown model is Ollama's 404, passed through by
       Cortex - a configuration fact, logged as a status,
       never as an exception. */
    E("cortex: embed failed (curl %d, http %ld)", (int)rc, httpstatus);
    free(response.data);
    return CORTEX_FAILED;
  }

  cJSON *json = cJSON_Parse(response.data);
  free(response.data);
  if(!json)
  {
    E("cortex: embed answer is not json");
    return CORTEX_FAILED;
  }
  cJSON *error = cJSON_GetObjectItemCaseSensitive(json, "error");
  cJSON *embeddings = cJSON_GetObjectItemCaseSensitive(json, "embeddings");
  cJSON *first = (embeddings && cJSON_IsArray(embeddings) && cJSON_GetArraySize(embeddings) > 0)
                   ? cJSON_GetArrayItem(embeddings, 0) : NULL;
  if(cJSON_IsString(error) || !first || !cJSON_IsArray(first))
  {
    E("cortex: embed answer carries no embedding");
    cJSON_Delete(json);
    return CORTEX_FAILED;
  }
  int count = cJSON_GetArraySize(first);
  if(count <= 0 || count > vectorcap)
  {
    E("cortex: embed answer has %d dimensions, over the %d cap", count, vectorcap);
    cJSON_Delete(json);
    return CORTEX_FAILED;
  }
  for(int i = 0; i < count; i++)
  {
    cJSON *component = cJSON_GetArrayItem(first, i);
    if(!cJSON_IsNumber(component))
    {
      E("cortex: embed answer has a non-numeric component");
      cJSON_Delete(json);
      return CORTEX_FAILED;
    }
    vector[i] = (float)component->valuedouble;
  }
  *dimension = count;
  cJSON *promptcount = cJSON_GetObjectItemCaseSensitive(json, "prompt_eval_count");
  if(tokens && cJSON_IsNumber(promptcount))
  {
    *tokens = (long long)promptcount->valuedouble;
  }
  cJSON_Delete(json);
  E("cortex: embed complete, %d dimension(s), %lld token(s)",
    count, tokens ? *tokens : 0);
  return CORTEX_OK;
}

CORTEX *CORTEX_CREATE(const char *baseurl, const char *apikey, const char *model)
{
  CORTEX *v = (CORTEX *)calloc(1, sizeof(CORTEX));
  if(!v)
  {
    return NULL;
  }
  snprintf(v->baseurl, sizeof(v->baseurl), "%s", baseurl ? baseurl : "");
  snprintf(v->apikey, sizeof(v->apikey), "%s", apikey ? apikey : "");
  snprintf(v->model, sizeof(v->model), "%s", model ? model : "");
  return v;
}

void CORTEX_DESTROY(CORTEX *v)
{
  if(!v)
  {
    return;
  }
  free(v);
}

void CORTEX_ABORT(CORTEX *v, BOOL abort)
{
  if(!v)
  {
    return;
  }
  v->abort = abort;
}

int CORTEX_CHAT(CORTEX *v, CORTEXMESSAGE *messages, int messagecount,
                CORTEXONSENTENCE onsentence, void *owner)
{
  if(!v || !messages || messagecount <= 0)
  {
    return CORTEX_FAILED;
  }

  v->linelen = 0;
  v->sentencelen = 0;
  v->sentence[0] = '\0';
  v->onsentence = onsentence;
  v->sentenceowner = owner;
  v->sentences = 0;
  v->httpstatus = 0;
  v->streamfailed = FALSE;
  v->done = FALSE;
  v->prompttokens = 0;
  v->evaltokens = 0;

  if(v->abort)
  {
    E("cortex: chat aborted before it started");
    return CORTEX_ABORTED;
  }

  /* The request body: model, the message list, streaming on. */
  cJSON *root = cJSON_CreateObject();
  if(!root)
  {
    return CORTEX_FAILED;
  }
  cJSON_AddStringToObject(root, "model", v->model);
  cJSON_AddBoolToObject(root, "stream", TRUE);
  if(v->maxtokens > 0)
  {
    /* Ollama's generation cap, in its options object: the
       think loop's per-thought bound (design v2 section
       9.2). The reply path never sets it. */
    cJSON *options = cJSON_AddObjectToObject(root, "options");
    if(options)
    {
      cJSON_AddNumberToObject(options, "num_predict", (double)v->maxtokens);
    }
  }
  cJSON *array = cJSON_AddArrayToObject(root, "messages");
  if(!array)
  {
    cJSON_Delete(root);
    return CORTEX_FAILED;
  }
  for(int i = 0; i < messagecount; i++)
  {
    cJSON *item = cJSON_CreateObject();
    if(!item)
    {
      cJSON_Delete(root);
      return CORTEX_FAILED;
    }
    cJSON_AddStringToObject(item, "role", messages[i].role);
    cJSON_AddStringToObject(item, "content", messages[i].content);
    cJSON_AddItemToArray(array, item);
  }
  char *body = cJSON_PrintUnformatted(root);
  cJSON_Delete(root);
  if(!body)
  {
    return CORTEX_FAILED;
  }

  char base[512];
  snprintf(base, sizeof(base), "%s", v->baseurl);
  size_t baselen = strlen(base);
  while(baselen > 0 && base[baselen - 1] == '/')
  {
    base[--baselen] = '\0';
  }
  char url[600];
  snprintf(url, sizeof(url), "%s/api/chat", base);

  CURL *curl = curl_easy_init();
  if(!curl)
  {
    free(body);
    return CORTEX_FAILED;
  }
  struct curl_slist *headers = NULL;
  headers = curl_slist_append(headers, "Content-Type: application/json");
  char keyheader[600];
  if(v->apikey[0])
  {
    snprintf(keyheader, sizeof(keyheader), "API-Key: %s", v->apikey);
    headers = curl_slist_append(headers, keyheader);
  }
  curl_easy_setopt(curl, CURLOPT_URL, url);
  curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body);
  curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, (long)strlen(body));
  curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
  curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, CORTEX_WRITE);
  curl_easy_setopt(curl, CURLOPT_WRITEDATA, v);
  curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
  curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, CORTEX_PROGRESS);
  curl_easy_setopt(curl, CURLOPT_XFERINFODATA, v);
  curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 5L);
  curl_easy_setopt(curl, CURLOPT_TIMEOUT, 300L);
  curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1L);
  curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 60L);

  CURLcode rc = curl_easy_perform(curl);
  curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &v->httpstatus);
  curl_easy_cleanup(curl);
  curl_slist_free_all(headers);
  free(body);

  if(v->abort || rc == CURLE_ABORTED_BY_CALLBACK)
  {
    E("cortex: chat aborted after %d sentence(s)", v->sentences);
    return CORTEX_ABORTED;
  }
  if(rc != CURLE_OK || v->httpstatus != 200 || v->streamfailed)
  {
    E("cortex: chat failed (curl %d, http %ld) after %d sentence(s)",
      (int)rc, v->httpstatus, v->sentences);
    return CORTEX_FAILED;
  }
  if(v->linelen > 0)
  {
    v->line[v->linelen] = '\0';
    CORTEX_ONLINE(v, v->line);
    v->linelen = 0;
  }
  CORTEX_FLUSH(v);
  E("cortex: chat complete, %d sentence(s)", v->sentences);
  return CORTEX_OK;
}
