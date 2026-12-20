#include "yvontaapi.h"

#include <strings.h>
#include <curl/curl.h>
#include <cjson/cJSON.h>

typedef struct {
  char *data;
  size_t len;
  size_t cap;
} YVONTAAPIRESPONSE;

static size_t YVONTAAPI_WRITECALLBACK(void *contents, size_t size, size_t nmemb, void *userp)
{
  size_t realsize = size * nmemb;
  YVONTAAPIRESPONSE *response = (YVONTAAPIRESPONSE *)userp;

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

typedef struct {
  char etag[128];
} YVONTAAPIHEADERS;

/* The map endpoint answers with the geometry hash in its
   ETag header; capture it so the caller learns the hash
   it just loaded (and can offer it back as If-None-Match
   on a later fetch, the way Axon's client does). */
static size_t YVONTAAPI_HEADERCALLBACK(char *buffer, size_t size, size_t nitems,
                                       void *userp)
{
  size_t len = size * nitems;
  YVONTAAPIHEADERS *headers = (YVONTAAPIHEADERS *)userp;
  if(len > 5 && strncasecmp(buffer, "ETag:", 5) == 0)
  {
    const char *p = buffer + 5;
    while(*p == ' ')
    {
      p++;
    }
    size_t valuelen = 0;
    while(p[valuelen] && p[valuelen] != '\r' && p[valuelen] != '\n')
    {
      valuelen++;
    }
    if(valuelen >= sizeof(headers->etag))
    {
      valuelen = sizeof(headers->etag) - 1;
    }
    memcpy(headers->etag, p, valuelen);
    headers->etag[valuelen] = '\0';
  }
  return len;
}

/* One JSON-RPC call, the way Axon's yvontaapi module makes
   it: envelope {jsonrpc, id, method, params}, the Api-Token
   header, and the API's double convention - a JSON-RPC error
   object, or a result code other than 0, both mean failure.
   On success *data holds the result's data object inside
   the returned root (the caller cJSON_Delete's the root);
   on failure returns NULL with a code and a short reason. */
static cJSON *YVONTAAPI_CALL(YVONTAAPI *v, const char *method, cJSON *params,
                             int *code, char *message, int messagesize)
{
  *code = 0;
  message[0] = '\0';

  cJSON *root = cJSON_CreateObject();
  cJSON_AddStringToObject(root, "jsonrpc", "2.0");
  cJSON_AddNumberToObject(root, "id", 1);
  cJSON_AddStringToObject(root, "method", method);
  cJSON_AddItemToObject(root, "params", params);
  char *body = cJSON_PrintUnformatted(root);
  cJSON_Delete(root);
  if(!body)
  {
    *code = -1;
    snprintf(message, (size_t)messagesize, "out of memory");
    return NULL;
  }

  char url[600];
  snprintf(url, sizeof(url), "%s/appapi/v2", v->baseurl);

  YVONTAAPIRESPONSE response;
  memset(&response, 0, sizeof(response));

  CURL *curl = curl_easy_init();
  if(!curl)
  {
    free(body);
    *code = -1;
    snprintf(message, (size_t)messagesize, "curl init failed");
    return NULL;
  }
  struct curl_slist *headers = NULL;
  char tokenheader[600];
  snprintf(tokenheader, sizeof(tokenheader), "Api-Token: %s", v->apikey);
  headers = curl_slist_append(headers, tokenheader);
  headers = curl_slist_append(headers, "Content-Type: application/json");
  curl_easy_setopt(curl, CURLOPT_URL, url);
  curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
  curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body);
  curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, (long)strlen(body));
  curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, YVONTAAPI_WRITECALLBACK);
  curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
  curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 3L);
  curl_easy_setopt(curl, CURLOPT_TIMEOUT, 10L);

  CURLcode rc = curl_easy_perform(curl);
  long status = 0;
  if(rc == CURLE_OK)
  {
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
  }
  curl_slist_free_all(headers);
  curl_easy_cleanup(curl);
  free(body);

  if(rc != CURLE_OK || !response.data)
  {
    *code = -1;
    snprintf(message, (size_t)messagesize, "api unreachable");
    free(response.data);
    return NULL;
  }
  if(status != 200)
  {
    *code = -1;
    snprintf(message, (size_t)messagesize, "api http %ld", status);
    free(response.data);
    return NULL;
  }

  cJSON *json = cJSON_Parse(response.data);
  free(response.data);
  if(!json)
  {
    *code = -2;
    snprintf(message, (size_t)messagesize, "api answer is not json");
    return NULL;
  }

  cJSON *error = cJSON_GetObjectItemCaseSensitive(json, "error");
  if(error && !cJSON_IsNull(error))
  {
    cJSON *errormessage = cJSON_GetObjectItemCaseSensitive(error, "message");
    *code = -2;
    snprintf(message, (size_t)messagesize, "%s",
             (errormessage && cJSON_IsString(errormessage)) ? errormessage->valuestring : "api error");
    cJSON_Delete(json);
    return NULL;
  }

  cJSON *result = cJSON_GetObjectItemCaseSensitive(json, "result");
  if(!result)
  {
    *code = -2;
    snprintf(message, (size_t)messagesize, "api answer has no result");
    cJSON_Delete(json);
    return NULL;
  }

  cJSON *resultcode = cJSON_GetObjectItemCaseSensitive(result, "code");
  cJSON *resultmessage = cJSON_GetObjectItemCaseSensitive(result, "message");
  if(!resultcode || !cJSON_IsNumber(resultcode) || resultcode->valueint != 0)
  {
    *code = resultcode ? resultcode->valueint : -2;
    snprintf(message, (size_t)messagesize, "%s",
             (resultmessage && cJSON_IsString(resultmessage)) ? resultmessage->valuestring : "api refused");
    cJSON_Delete(json);
    return NULL;
  }

  return json;
}

static void YVONTAAPI_COPYSTRING(char *dst, int dstsize, cJSON *object, const char *name)
{
  cJSON *item = cJSON_GetObjectItemCaseSensitive(object, name);
  if(item && cJSON_IsString(item))
  {
    snprintf(dst, (size_t)dstsize, "%s", item->valuestring);
  }
}

static long long YVONTAAPI_GETNUMBER(cJSON *object, const char *name)
{
  cJSON *item = cJSON_GetObjectItemCaseSensitive(object, name);
  if(item && cJSON_IsNumber(item))
  {
    return (long long)item->valuedouble;
  }
  return 0;
}

YVONTAAPI *YVONTAAPI_CREATE(const char *baseurl, const char *apikey, const char *userid)
{
  YVONTAAPI *v = (YVONTAAPI *)calloc(1, sizeof(YVONTAAPI));
  if(!v)
  {
    return NULL;
  }
  snprintf(v->baseurl, sizeof(v->baseurl), "%s", baseurl ? baseurl : "https://yvonta.net");
  snprintf(v->apikey, sizeof(v->apikey), "%s", apikey ? apikey : "");
  snprintf(v->userid, sizeof(v->userid), "%s", userid ? userid : "");

  /* Strip one trailing slash, the paths below add their own. */
  size_t len = strlen(v->baseurl);
  if(len > 0 && v->baseurl[len - 1] == '/')
  {
    v->baseurl[len - 1] = '\0';
  }
  return v;
}

void YVONTAAPI_DESTROY(YVONTAAPI *v)
{
  if(!v)
  {
    return;
  }
  /* Credentials do not linger in freed memory. */
  memset(v->apikey, 0, sizeof(v->apikey));
  memset(v->userid, 0, sizeof(v->userid));
  free(v);
}

BOOL YVONTAAPI_CLONEGET(YVONTAAPI *v, YVONTAAPICLONE *out, char *message, int messagesize)
{
  if(!v || !out)
  {
    return FALSE;
  }
  memset(out, 0, sizeof(YVONTAAPICLONE));

  cJSON *params = cJSON_CreateObject();
  cJSON_AddStringToObject(params, "userid", v->userid);

  int code = 0;
  cJSON *json = YVONTAAPI_CALL(v, "cloneget", params, &code, message, messagesize);
  if(!json)
  {
    E("yvontaapi: cloneget failed (code %d): %s", code, message);
    return FALSE;
  }

  cJSON *result = cJSON_GetObjectItemCaseSensitive(json, "result");
  cJSON *data = cJSON_GetObjectItemCaseSensitive(result, "data");
  cJSON *clone = data ? cJSON_GetObjectItemCaseSensitive(data, "clone") : NULL;
  if(!clone)
  {
    snprintf(message, (size_t)messagesize, "api answer has no clone");
    cJSON_Delete(json);
    return FALSE;
  }

  out->id = YVONTAAPI_GETNUMBER(clone, "id");
  out->ownerid = YVONTAAPI_GETNUMBER(clone, "ownerid");
  YVONTAAPI_COPYSTRING(out->name, (int)sizeof(out->name), clone, "name");
  YVONTAAPI_COPYSTRING(out->roletext, (int)sizeof(out->roletext), clone, "roletext");
  YVONTAAPI_COPYSTRING(out->voiceid, (int)sizeof(out->voiceid), clone, "voiceid");
  YVONTAAPI_COPYSTRING(out->voicesampleref, (int)sizeof(out->voicesampleref), clone, "voicesampleref");
  YVONTAAPI_COPYSTRING(out->consentcloud, (int)sizeof(out->consentcloud), clone, "consentcloud");
  out->worldid = YVONTAAPI_GETNUMBER(clone, "worldid");
  YVONTAAPI_COPYSTRING(out->status, (int)sizeof(out->status), clone, "status");
  out->resident = YVONTAAPI_GETNUMBER(clone, "resident") != 0;

  cJSON_Delete(json);
  return TRUE;
}

BOOL YVONTAAPI_BALANCE(YVONTAAPI *v, long long *balance, char *message, int messagesize)
{
  if(!v || !balance)
  {
    return FALSE;
  }

  cJSON *params = cJSON_CreateObject();

  int code = 0;
  cJSON *json = YVONTAAPI_CALL(v, "balance", params, &code, message, messagesize);
  if(!json)
  {
    E("yvontaapi: balance failed (code %d): %s", code, message);
    return FALSE;
  }

  cJSON *result = cJSON_GetObjectItemCaseSensitive(json, "result");
  cJSON *data = cJSON_GetObjectItemCaseSensitive(result, "data");
  cJSON *value = data ? cJSON_GetObjectItemCaseSensitive(data, "balance") : NULL;
  if(!value || !cJSON_IsNumber(value))
  {
    snprintf(message, (size_t)messagesize, "api answer has no balance");
    cJSON_Delete(json);
    return FALSE;
  }
  *balance = (long long)value->valuedouble;
  cJSON_Delete(json);
  return TRUE;
}

BOOL YVONTAAPI_USAGEREPORT(YVONTAAPI *v, const char *requestid, const char *stage,
                           const char *route, long long units, long long cloneid,
                           BOOL *duplicate, char *message, int messagesize)
{
  if(!v || !requestid || !stage || !route || units < 0)
  {
    return FALSE;
  }
  if(duplicate)
  {
    *duplicate = FALSE;
  }

  cJSON *params = cJSON_CreateObject();
  cJSON_AddStringToObject(params, "userid", v->userid);
  cJSON_AddStringToObject(params, "requestid", requestid);
  cJSON_AddStringToObject(params, "stage", stage);
  cJSON_AddStringToObject(params, "route", route);
  cJSON_AddNumberToObject(params, "units", (double)units);
  if(cloneid > 0)
  {
    cJSON_AddNumberToObject(params, "cloneid", (double)cloneid);
  }

  /* reportedat in local time, the way Axon's reporter
     stamps it; the API checks it against its own clock
     (24-hour late window, 5 minutes of future skew). */
  char reportedat[32];
  time_t now = time(NULL);
  struct tm tminfo;
  localtime_r(&now, &tminfo);
  strftime(reportedat, sizeof(reportedat), "%Y-%m-%d %H:%M:%S", &tminfo);
  cJSON_AddStringToObject(params, "reportedat", reportedat);

  int code = 0;
  cJSON *json = YVONTAAPI_CALL(v, "usagereport", params, &code, message, messagesize);
  if(!json)
  {
    E("yvontaapi: usagereport %s failed (code %d): %s", requestid, code, message);
    return FALSE;
  }

  cJSON *result = cJSON_GetObjectItemCaseSensitive(json, "result");
  cJSON *data = cJSON_GetObjectItemCaseSensitive(result, "data");
  if(data && duplicate)
  {
    cJSON *dup = cJSON_GetObjectItemCaseSensitive(data, "duplicate");
    *duplicate = cJSON_IsTrue(dup) ? TRUE : FALSE;
  }
  cJSON_Delete(json);
  return TRUE;
}

int YVONTAAPI_MAPGEOMETRY(YVONTAAPI *v, long long worldid, const char *knownhash,
                          char **geometry, char *hash, int hashsize,
                          char *message, int messagesize)
{
  if(!v || !geometry || worldid <= 0)
  {
    snprintf(message, (size_t)messagesize, "no world to fetch a map for");
    return -1;
  }
  *geometry = NULL;
  message[0] = '\0';

  char url[700];
  snprintf(url, sizeof(url), "%s/v1/worlds/%lld/map/geometry", v->baseurl, worldid);

  YVONTAAPIRESPONSE response;
  memset(&response, 0, sizeof(response));
  YVONTAAPIHEADERS headersin;
  memset(&headersin, 0, sizeof(headersin));

  CURL *curl = curl_easy_init();
  if(!curl)
  {
    snprintf(message, (size_t)messagesize, "curl init failed");
    return -1;
  }
  struct curl_slist *headers = NULL;
  char tokenheader[600];
  snprintf(tokenheader, sizeof(tokenheader), "Api-Token: %s", v->apikey);
  headers = curl_slist_append(headers, tokenheader);
  if(knownhash && knownhash[0])
  {
    char etagheader[160];
    snprintf(etagheader, sizeof(etagheader), "If-None-Match: %s", knownhash);
    headers = curl_slist_append(headers, etagheader);
  }
  curl_easy_setopt(curl, CURLOPT_URL, url);
  curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
  curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, YVONTAAPI_WRITECALLBACK);
  curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
  curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, YVONTAAPI_HEADERCALLBACK);
  curl_easy_setopt(curl, CURLOPT_HEADERDATA, &headersin);
  curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 3L);
  curl_easy_setopt(curl, CURLOPT_TIMEOUT, 10L);

  CURLcode rc = curl_easy_perform(curl);
  long status = 0;
  if(rc == CURLE_OK)
  {
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
  }
  curl_slist_free_all(headers);
  curl_easy_cleanup(curl);

  if(rc != CURLE_OK)
  {
    snprintf(message, (size_t)messagesize, "api unreachable");
    free(response.data);
    return -1;
  }
  if(status == 304)
  {
    free(response.data);
    return 0;
  }
  if(status == 404)
  {
    snprintf(message, (size_t)messagesize, "no published map for this world");
    free(response.data);
    return -1;
  }
  if(status != 200 || !response.data)
  {
    snprintf(message, (size_t)messagesize, "api http %ld", status);
    free(response.data);
    return -1;
  }

  *geometry = response.data;
  if(hash && hashsize > 0)
  {
    snprintf(hash, (size_t)hashsize, "%s", headersin.etag);
  }
  return 1;
}
