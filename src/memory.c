#include "memory.h"

#include <ctype.h>
#include <cjson/cJSON.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>

/* Payload layout (datamodel section 2): one format-version
   byte, a 12-byte fresh random nonce, the AES-256-GCM
   ciphertext, and the 16-byte tag at the end. */
#define MEMORY_VERSION 1
#define MEMORY_NONCE 12
#define MEMORY_TAG 16
#define MEMORY_HEADER (1 + MEMORY_NONCE)

/* The twelve tables of the datamodel (its Appendix A,
   MariaDB 10.11), created when missing. Step 3 writes only
   history, persons, state and outbox; the rest stand ready
   for the v2 steps that own them. */
static const char *MEMORY_SCHEMA[] = {
  "CREATE TABLE IF NOT EXISTS history ("
  "  id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,"
  "  requestid VARCHAR(64) NULL,"
  "  createdat DATETIME NOT NULL DEFAULT CURRENT_TIMESTAMP,"
  "  payload LONGBLOB NOT NULL,"
  "  PRIMARY KEY (id),"
  "  UNIQUE KEY uqrequestid (requestid)"
  ") ENGINE=InnoDB",
  "CREATE TABLE IF NOT EXISTS experiences ("
  "  id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,"
  "  requestid VARCHAR(64) NULL,"
  "  lifeowner ENUM('original','clone') NOT NULL,"
  "  origin ENUM('lived','thought') NOT NULL,"
  "  kind ENUM('event','summary','observation','reflection',"
  "    'question','wish','frustration','plan','insight',"
  "    'conclusion') NOT NULL,"
  "  agency ENUM('mine','witnessed','happenedtome') NOT NULL,"
  "  importance TINYINT UNSIGNED NOT NULL DEFAULT 0,"
  "  eventtime DATETIME NOT NULL,"
  "  createdat DATETIME NOT NULL DEFAULT CURRENT_TIMESTAMP,"
  "  updatedat DATETIME NOT NULL DEFAULT CURRENT_TIMESTAMP"
  "    ON UPDATE CURRENT_TIMESTAMP,"
  "  payload LONGBLOB NOT NULL,"
  "  PRIMARY KEY (id),"
  "  UNIQUE KEY uqrequestid (requestid),"
  "  KEY idxlifeownerimportance (lifeowner, importance, createdat),"
  "  KEY idxkind (kind, createdat),"
  "  KEY idxeventtime (eventtime)"
  ") ENGINE=InnoDB",
  "CREATE TABLE IF NOT EXISTS facts ("
  "  id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,"
  "  requestid VARCHAR(64) NULL,"
  "  lifeowner ENUM('original','clone') NOT NULL,"
  "  kind ENUM('fact','preference','relationship') NOT NULL,"
  "  self TINYINT(1) NOT NULL DEFAULT 0,"
  "  superseded TINYINT(1) NOT NULL DEFAULT 0,"
  "  importance TINYINT UNSIGNED NOT NULL DEFAULT 0,"
  "  createdat DATETIME NOT NULL DEFAULT CURRENT_TIMESTAMP,"
  "  updatedat DATETIME NOT NULL DEFAULT CURRENT_TIMESTAMP"
  "    ON UPDATE CURRENT_TIMESTAMP,"
  "  payload LONGBLOB NOT NULL,"
  "  PRIMARY KEY (id),"
  "  UNIQUE KEY uqrequestid (requestid),"
  "  KEY idxlifeownerimportance (lifeowner, importance, createdat),"
  "  KEY idxselfprofile (self, kind, superseded)"
  ") ENGINE=InnoDB",
  "CREATE TABLE IF NOT EXISTS persons ("
  "  id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,"
  "  originalkind ENUM('family','partner','friend',"
  "    'acquaintance','colleague','steward') NULL,"
  "  originalcloseness ENUM('family','heart','friend',"
  "    'acquaintance','metonce') NULL,"
  "  originalsignificance TINYINT UNSIGNED NULL,"
  "  clonekind ENUM('family','partner','friend',"
  "    'acquaintance','colleague','steward') NULL,"
  "  clonecloseness ENUM('family','heart','friend',"
  "    'acquaintance','metonce') NULL,"
  "  clonesignificance TINYINT UNSIGNED NULL,"
  "  createdat DATETIME NOT NULL DEFAULT CURRENT_TIMESTAMP,"
  "  updatedat DATETIME NOT NULL DEFAULT CURRENT_TIMESTAMP"
  "    ON UPDATE CURRENT_TIMESTAMP,"
  "  payload LONGBLOB NOT NULL,"
  "  PRIMARY KEY (id),"
  "  KEY idxoriginalcloseness (originalcloseness),"
  "  KEY idxclonecloseness (clonecloseness)"
  ") ENGINE=InnoDB",
  "CREATE TABLE IF NOT EXISTS goals ("
  "  id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,"
  "  lifeowner ENUM('original','clone') NOT NULL,"
  "  importance TINYINT UNSIGNED NOT NULL DEFAULT 1,"
  "  horizon ENUM('today','soon','someday') NOT NULL"
  "    DEFAULT 'someday',"
  "  createdat DATETIME NOT NULL DEFAULT CURRENT_TIMESTAMP,"
  "  reviewedat DATETIME NOT NULL DEFAULT CURRENT_TIMESTAMP,"
  "  payload LONGBLOB NOT NULL,"
  "  PRIMARY KEY (id),"
  "  KEY idxhorizon (horizon, importance)"
  ") ENGINE=InnoDB",
  "CREATE TABLE IF NOT EXISTS skills ("
  "  id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,"
  "  lifeowner ENUM('original','clone') NOT NULL,"
  "  kind ENUM('habit','caution','skill') NOT NULL,"
  "  createdat DATETIME NOT NULL DEFAULT CURRENT_TIMESTAMP,"
  "  updatedat DATETIME NOT NULL DEFAULT CURRENT_TIMESTAMP"
  "    ON UPDATE CURRENT_TIMESTAMP,"
  "  payload LONGBLOB NOT NULL,"
  "  PRIMARY KEY (id),"
  "  KEY idxkind (kind, lifeowner)"
  ") ENGINE=InnoDB",
  "CREATE TABLE IF NOT EXISTS state ("
  "  id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,"
  "  statekey VARCHAR(64) NOT NULL,"
  "  updatedat DATETIME NOT NULL DEFAULT CURRENT_TIMESTAMP"
  "    ON UPDATE CURRENT_TIMESTAMP,"
  "  payload LONGBLOB NOT NULL,"
  "  PRIMARY KEY (id),"
  "  UNIQUE KEY uqstatekey (statekey)"
  ") ENGINE=InnoDB",
  "CREATE TABLE IF NOT EXISTS embeddings ("
  "  id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,"
  "  recordtype ENUM('experience','fact') NOT NULL,"
  "  recordid BIGINT UNSIGNED NOT NULL,"
  "  model VARCHAR(64) NOT NULL,"
  "  dimension SMALLINT UNSIGNED NOT NULL,"
  "  createdat DATETIME NOT NULL DEFAULT CURRENT_TIMESTAMP,"
  "  updatedat DATETIME NOT NULL DEFAULT CURRENT_TIMESTAMP"
  "    ON UPDATE CURRENT_TIMESTAMP,"
  "  payload LONGBLOB NOT NULL,"
  "  PRIMARY KEY (id),"
  "  UNIQUE KEY uqrecord (recordtype, recordid),"
  "  KEY idxmodel (model)"
  ") ENGINE=InnoDB",
  "CREATE TABLE IF NOT EXISTS memorytokens ("
  "  id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,"
  "  recordtype ENUM('experience','fact','person') NOT NULL,"
  "  recordid BIGINT UNSIGNED NOT NULL,"
  "  token BINARY(32) NOT NULL,"
  "  PRIMARY KEY (id),"
  "  KEY idxtoken (token),"
  "  KEY idxrecord (recordtype, recordid)"
  ") ENGINE=InnoDB",
  "CREATE TABLE IF NOT EXISTS timeline ("
  "  id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,"
  "  lifeowner ENUM('original','clone') NOT NULL,"
  "  kind ENUM('event','gap','activation') NOT NULL,"
  "  eventtime DATETIME NOT NULL,"
  "  endtime DATETIME NULL,"
  "  sequence INT UNSIGNED NOT NULL DEFAULT 0,"
  "  recordtype ENUM('experience','fact') NULL,"
  "  recordid BIGINT UNSIGNED NULL,"
  "  createdat DATETIME NOT NULL DEFAULT CURRENT_TIMESTAMP,"
  "  payload LONGBLOB NULL,"
  "  PRIMARY KEY (id),"
  "  KEY idxspine (lifeowner, eventtime, sequence),"
  "  KEY idxrecord (recordtype, recordid)"
  ") ENGINE=InnoDB",
  "CREATE TABLE IF NOT EXISTS sources ("
  "  id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,"
  "  requestid VARCHAR(64) NULL,"
  "  kind ENUM('import','export') NOT NULL,"
  "  lifeowner ENUM('original','clone','combined') NOT NULL,"
  "  version INT UNSIGNED NOT NULL DEFAULT 1,"
  "  createdat DATETIME NOT NULL DEFAULT CURRENT_TIMESTAMP,"
  "  payload LONGBLOB NOT NULL,"
  "  PRIMARY KEY (id),"
  "  UNIQUE KEY uqrequestid (requestid),"
  "  KEY idxkind (kind, version)"
  ") ENGINE=InnoDB",
  "CREATE TABLE IF NOT EXISTS outbox ("
  "  id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,"
  "  requestid VARCHAR(64) NOT NULL,"
  "  stage ENUM('llm') NOT NULL DEFAULT 'llm',"
  "  route ENUM('cortex','cloud') NOT NULL,"
  "  units BIGINT UNSIGNED NOT NULL,"
  "  reportedat DATETIME NOT NULL,"
  "  createdat DATETIME NOT NULL DEFAULT CURRENT_TIMESTAMP,"
  "  sentat DATETIME NULL,"
  "  PRIMARY KEY (id),"
  "  UNIQUE KEY uqrequestid (requestid),"
  "  KEY idxpending (sentat, createdat)"
  ") ENGINE=InnoDB",
  NULL
};

static BOOL MEMORY_QUERY(MEMORY *v, const char *sql)
{
  if(mysql_query(v->conn, sql) != 0)
  {
    E("memory: query failed: %s", mysql_error(v->conn));
    return FALSE;
  }
  return TRUE;
}

/* Escape a short string for a SQL literal. The caller's
   buffer is 2*len+1 at least; returns it for chaining. */
static char *MEMORY_ESCAPE(MEMORY *v, char *dst, const char *src)
{
  mysql_real_escape_string(v->conn, dst, src, (unsigned long)strlen(src));
  return dst;
}

/* A blob as a SQL hex literal (X'...'), malloc'd. Binary
   payloads never pass through string escaping. */
static char *MEMORY_HEXLITERAL(const unsigned char *blob, int bloblen)
{
  static const char hexdigits[] = "0123456789abcdef";
  char *out = (char *)malloc((size_t)bloblen * 2 + 4);
  if(!out)
  {
    return NULL;
  }
  char *p = out;
  *p++ = 'X';
  *p++ = '\'';
  for(int i = 0; i < bloblen; i++)
  {
    *p++ = hexdigits[blob[i] >> 4];
    *p++ = hexdigits[blob[i] & 15];
  }
  *p++ = '\'';
  *p = '\0';
  return out;
}

/* The authenticated data of one record: table name, record
   id and the record's kind (or statekey) - the binding that
   keeps a ciphertext in its own row (datamodel section 2). */
static void MEMORY_AAD(char *buffer, int size, const char *table, long long id, const char *kind)
{
  snprintf(buffer, (size_t)size, "%s:%lld:%s", table, id, kind ? kind : "");
}

static BOOL MEMORY_ENCRYPT(MEMORY *v, const char *aad, const char *plaintext,
                           unsigned char **out, int *outlen)
{
  int plainlen = (int)strlen(plaintext);
  int bloblen = MEMORY_HEADER + plainlen + MEMORY_TAG;
  unsigned char *blob = (unsigned char *)malloc((size_t)bloblen);
  if(!blob)
  {
    return FALSE;
  }
  blob[0] = MEMORY_VERSION;
  if(RAND_bytes(blob + 1, MEMORY_NONCE) != 1)
  {
    free(blob);
    return FALSE;
  }

  EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
  if(!ctx)
  {
    free(blob);
    return FALSE;
  }
  int ok = 1;
  int len = 0;
  int cipherlen = 0;
  ok &= EVP_EncryptInit_ex(ctx, EVP_aes_256_gcm(), NULL, NULL, NULL);
  ok &= EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, MEMORY_NONCE, NULL);
  ok &= EVP_EncryptInit_ex(ctx, NULL, NULL, v->key, blob + 1);
  ok &= EVP_EncryptUpdate(ctx, NULL, &len, (const unsigned char *)aad, (int)strlen(aad));
  ok &= EVP_EncryptUpdate(ctx, blob + MEMORY_HEADER, &cipherlen,
                          (const unsigned char *)plaintext, plainlen);
  ok &= EVP_EncryptFinal_ex(ctx, blob + MEMORY_HEADER + cipherlen, &len);
  cipherlen += len;
  ok &= EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_GET_TAG, MEMORY_TAG,
                            blob + MEMORY_HEADER + cipherlen);
  EVP_CIPHER_CTX_free(ctx);
  if(!ok || cipherlen != plainlen)
  {
    free(blob);
    return FALSE;
  }
  *out = blob;
  *outlen = MEMORY_HEADER + cipherlen + MEMORY_TAG;
  return TRUE;
}

/* Decrypt one payload. Returns a malloc'd NUL-terminated
   plaintext, or NULL when the tag check fails - a wrong key
   or a transplanted ciphertext; the caller treats that as
   fatal, never as an empty record. */
static char *MEMORY_DECRYPT(MEMORY *v, const char *aad, const unsigned char *blob, int bloblen)
{
  if(!blob || bloblen < MEMORY_HEADER + MEMORY_TAG || blob[0] != MEMORY_VERSION)
  {
    return NULL;
  }
  int cipherlen = bloblen - MEMORY_HEADER - MEMORY_TAG;
  char *plain = (char *)malloc((size_t)cipherlen + 1);
  if(!plain)
  {
    return NULL;
  }

  EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
  if(!ctx)
  {
    free(plain);
    return NULL;
  }
  int ok = 1;
  int len = 0;
  int plainlen = 0;
  ok &= EVP_DecryptInit_ex(ctx, EVP_aes_256_gcm(), NULL, NULL, NULL);
  ok &= EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, MEMORY_NONCE, NULL);
  ok &= EVP_DecryptInit_ex(ctx, NULL, NULL, v->key, blob + 1);
  ok &= EVP_DecryptUpdate(ctx, NULL, &len, (const unsigned char *)aad, (int)strlen(aad));
  ok &= EVP_DecryptUpdate(ctx, (unsigned char *)plain, &plainlen, blob + MEMORY_HEADER, cipherlen);
  ok &= EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_TAG, MEMORY_TAG,
                            (void *)(blob + MEMORY_HEADER + cipherlen));
  int finalok = EVP_DecryptFinal_ex(ctx, (unsigned char *)plain + plainlen, &len);
  EVP_CIPHER_CTX_free(ctx);
  if(!ok || finalok <= 0)
  {
    free(plain);
    return NULL;
  }
  plainlen += len;
  plain[plainlen] = '\0';
  return plain;
}

static void MEMORY_NOWUTC(char *buffer, int size)
{
  time_t now = time(NULL);
  struct tm tminfo;
  gmtime_r(&now, &tminfo);
  strftime(buffer, (size_t)size, "%Y-%m-%d %H:%M:%S", &tminfo);
}

/* Write one encrypted payload into an existing row. Content
   rows are inserted with an empty payload first so the
   record id exists for the authenticated data, then the
   real payload lands with this update. */
static BOOL MEMORY_WRITEPAYLOAD(MEMORY *v, const char *table, long long id, const char *kind,
                                const char *plaintext)
{
  char aad[160];
  MEMORY_AAD(aad, (int)sizeof(aad), table, id, kind);
  unsigned char *blob = NULL;
  int bloblen = 0;
  if(!MEMORY_ENCRYPT(v, aad, plaintext, &blob, &bloblen))
  {
    E("memory: encryption failed for %s %lld", table, id);
    return FALSE;
  }
  char *hex = MEMORY_HEXLITERAL(blob, bloblen);
  free(blob);
  if(!hex)
  {
    return FALSE;
  }
  char sql[8192];
  snprintf(sql, sizeof(sql), "UPDATE %s SET payload = %s WHERE id = %lld", table, hex, id);
  free(hex);
  return MEMORY_QUERY(v, sql);
}

MEMORY *MEMORY_CREATE(const char *host, int port, const char *user,
                      const char *password, const char *keyhex, long long cloneid)
{
  if(!keyhex || strlen(keyhex) != 64)
  {
    E("memory: memorykey must be exactly 64 hex characters (256 bits); memory cannot start");
    return NULL;
  }
  unsigned char key[32];
  for(int i = 0; i < 32; i++)
  {
    char pair[3] = {keyhex[2 * i], keyhex[2 * i + 1], '\0'};
    char *end = NULL;
    long value = strtol(pair, &end, 16);
    if(!end || *end != '\0')
    {
      E("memory: memorykey is not hex; memory cannot start");
      return NULL;
    }
    key[i] = (unsigned char)value;
  }

  MEMORY *v = (MEMORY *)calloc(1, sizeof(MEMORY));
  if(!v)
  {
    return NULL;
  }
  memcpy(v->key, key, sizeof(v->key));
  /* The blind-index key is derived from the memory key and
     never stored (datamodel section 2). */
  unsigned int blindlen = 0;
  HMAC(EVP_sha256(), v->key, 32, (const unsigned char *)"brainsblindindexv1", 18,
       v->blindkey, &blindlen);
  v->cloneid = cloneid;
  snprintf(v->dbname, sizeof(v->dbname), "clone%lld", cloneid);

  /* Handles are created on the caller's thread and used by
     that thread's owner only; the library init is the
     one process-wide call and happens before any of the
     step-3 threads start. */
  static BOOL libraryready = FALSE;
  if(!libraryready)
  {
    mysql_library_init(0, NULL, NULL);
    libraryready = TRUE;
  }

  v->conn = mysql_init(NULL);
  if(!v->conn)
  {
    free(v);
    return NULL;
  }
  mysql_options(v->conn, MYSQL_SET_CHARSET_NAME, "utf8mb4");
  /* A restarted memory database should not end the clone:
     the client reconnects on the next query (the schema and
     the selected database are re-established by the client
     library); a query that still fails logs its error. */
  BOOL reconnect = TRUE;
  mysql_options(v->conn, MYSQL_OPT_RECONNECT, &reconnect);
  if(!mysql_real_connect(v->conn, host && host[0] ? host : NULL,
                         user ? user : "", password ? password : "",
                         NULL, (unsigned int)port, NULL, 0))
  {
    E("memory: cannot connect to the memory database at %s:%d: %s",
      host ? host : "", port, mysql_error(v->conn));
    mysql_close(v->conn);
    memset(v->key, 0, sizeof(v->key));
    free(v);
    return NULL;
  }

  char sql[256];
  snprintf(sql, sizeof(sql),
           "CREATE DATABASE IF NOT EXISTS `%s` CHARACTER SET utf8mb4 COLLATE utf8mb4_unicode_ci",
           v->dbname);
  if(!MEMORY_QUERY(v, sql) || mysql_select_db(v->conn, v->dbname) != 0)
  {
    E("memory: cannot open database %s: %s", v->dbname, mysql_error(v->conn));
    mysql_close(v->conn);
    memset(v->key, 0, sizeof(v->key));
    free(v);
    return NULL;
  }

  for(int i = 0; MEMORY_SCHEMA[i]; i++)
  {
    if(!MEMORY_QUERY(v, MEMORY_SCHEMA[i]))
    {
      E("memory: schema bootstrap failed on table %d", i + 1);
      mysql_close(v->conn);
      memset(v->key, 0, sizeof(v->key));
      free(v);
      return NULL;
    }
  }

  E("memory: connected (database %s, clone %lld)", v->dbname, v->cloneid);
  return v;
}

void MEMORY_DESTROY(MEMORY *v)
{
  if(!v)
  {
    return;
  }
  if(v->conn)
  {
    mysql_close(v->conn);
  }
  memset(v->key, 0, sizeof(v->key));
  memset(v->blindkey, 0, sizeof(v->blindkey));
  free(v);
}

BOOL MEMORY_CANARY(MEMORY *v)
{
  if(!v)
  {
    return FALSE;
  }

  if(mysql_query(v->conn, "SELECT id, payload FROM state WHERE statekey = 'schemaversion'") != 0)
  {
    E("memory: canary read failed: %s", mysql_error(v->conn));
    return FALSE;
  }
  MYSQL_RES *result = mysql_store_result(v->conn);
  if(!result)
  {
    E("memory: canary read failed: %s", mysql_error(v->conn));
    return FALSE;
  }
  MYSQL_ROW row = mysql_fetch_row(result);
  if(row)
  {
    long long id = strtoll(row[0], NULL, 10);
    unsigned long *lengths = mysql_fetch_lengths(result);
    char aad[160];
    MEMORY_AAD(aad, (int)sizeof(aad), "state", id, "schemaversion");
    char *plain = MEMORY_DECRYPT(v, aad, (const unsigned char *)row[1], (int)lengths[1]);
    mysql_free_result(result);
    if(!plain)
    {
      E("memory: CANARY CHECK FAILED - the stored memory does not decrypt with this "
        "memorykey (wrong key, or the memory is damaged). No conversation without memory.");
      return FALSE;
    }
    int version = 0;
    cJSON *json = cJSON_Parse(plain);
    if(json)
    {
      cJSON *value = cJSON_GetObjectItemCaseSensitive(json, "schemaversion");
      if(cJSON_IsNumber(value))
      {
        version = value->valueint;
      }
      cJSON_Delete(json);
    }
    free(plain);
    if(version != 1)
    {
      E("memory: database schema version %d is not understood by this brains (expects 1); "
        "no conversation", version);
      return FALSE;
    }
    E("memory: canary ok (key verified against the stored schemaversion)");
    return TRUE;
  }
  mysql_free_result(result);

  /* Fresh database: write the canary. The insert carries an
     empty payload so the row id exists for the authenticated
     data; the real payload lands with the update - and that
     write is the first proof the key works (datamodel 7). */
  if(!MEMORY_QUERY(v, "INSERT INTO state (statekey, payload) VALUES ('schemaversion', X'')"))
  {
    return FALSE;
  }
  long long id = (long long)mysql_insert_id(v->conn);
  if(!MEMORY_WRITEPAYLOAD(v, "state", id, "schemaversion", "{\"schemaversion\":1}"))
  {
    return FALSE;
  }
  E("memory: canary written (fresh memory, key proven by its first write)");
  return TRUE;
}

BOOL MEMORY_HISTORYADD(MEMORY *v, const char *requestid, const char *text,
                       long long speakeruserid, const char *speakerkind,
                       const char *speakername, long long worldid)
{
  if(!v || !requestid || !text)
  {
    return FALSE;
  }

  cJSON *payload = cJSON_CreateObject();
  if(!payload)
  {
    return FALSE;
  }
  cJSON_AddStringToObject(payload, "text", text);
  if(speakeruserid > 0)
  {
    cJSON_AddNumberToObject(payload, "speakeruserid", (double)speakeruserid);
  }
  cJSON_AddStringToObject(payload, "speakerkind", speakerkind ? speakerkind : "human");
  cJSON_AddStringToObject(payload, "speakername", speakername ? speakername : "");
  cJSON_AddNumberToObject(payload, "worldid", (double)worldid);
  char *plain = cJSON_PrintUnformatted(payload);
  cJSON_Delete(payload);
  if(!plain)
  {
    return FALSE;
  }

  char escaped[160];
  MEMORY_ESCAPE(v, escaped, requestid);
  char sql[512];
  snprintf(sql, sizeof(sql), "INSERT INTO history (requestid, payload) VALUES ('%s', X'')", escaped);
  if(mysql_query(v->conn, sql) != 0)
  {
    if(mysql_errno(v->conn) == 1062)
    {
      /* Already recorded - the requestid duplicate
         protection of the datamodel, not an error. */
      free(plain);
      return TRUE;
    }
    E("memory: history insert failed: %s", mysql_error(v->conn));
    free(plain);
    return FALSE;
  }
  long long id = (long long)mysql_insert_id(v->conn);
  BOOL ok = MEMORY_WRITEPAYLOAD(v, "history", id, "", plain);
  free(plain);
  return ok;
}

int MEMORY_HISTORYLOAD(MEMORY *v, MEMORYTURN *turns, int cap)
{
  if(!v || !turns || cap <= 0)
  {
    return 0;
  }

  char sql[128];
  snprintf(sql, sizeof(sql), "SELECT id, payload FROM history ORDER BY id DESC LIMIT %d", cap);
  if(mysql_query(v->conn, sql) != 0)
  {
    E("memory: history load failed: %s", mysql_error(v->conn));
    return -1;
  }
  MYSQL_RES *result = mysql_store_result(v->conn);
  if(!result)
  {
    E("memory: history load failed: %s", mysql_error(v->conn));
    return -1;
  }

  int rows = (int)mysql_num_rows(result);
  int count = 0;
  BOOL failed = FALSE;
  for(int r = rows - 1; r >= 0 && !failed; r--)
  {
    mysql_data_seek(result, (my_ulonglong)r);
    MYSQL_ROW row = mysql_fetch_row(result);
    unsigned long *lengths = mysql_fetch_lengths(result);
    if(!row)
    {
      failed = TRUE;
      break;
    }
    long long id = strtoll(row[0], NULL, 10);
    char aad[160];
    MEMORY_AAD(aad, (int)sizeof(aad), "history", id, "");
    char *plain = MEMORY_DECRYPT(v, aad, (const unsigned char *)row[1], (int)lengths[1]);
    if(!plain)
    {
      E("memory: history record %lld does not decrypt - treating the memory as unusable", id);
      failed = TRUE;
      break;
    }
    MEMORYTURN *turn = &turns[count];
    memset(turn, 0, sizeof(MEMORYTURN));
    cJSON *json = cJSON_Parse(plain);
    if(json)
    {
      cJSON *kind = cJSON_GetObjectItemCaseSensitive(json, "speakerkind");
      cJSON *name = cJSON_GetObjectItemCaseSensitive(json, "speakername");
      cJSON *text = cJSON_GetObjectItemCaseSensitive(json, "text");
      snprintf(turn->role, sizeof(turn->role), "%s",
               (kind && cJSON_IsString(kind) && strcmp(kind->valuestring, "clone") == 0)
                 ? "assistant" : "user");
      if(name && cJSON_IsString(name))
      {
        snprintf(turn->name, sizeof(turn->name), "%s", name->valuestring);
      }
      if(text && cJSON_IsString(text))
      {
        snprintf(turn->text, sizeof(turn->text), "%s", text->valuestring);
      }
      cJSON_Delete(json);
    }
    free(plain);
    count++;
  }
  mysql_free_result(result);
  return failed ? -1 : count;
}

/* The person's lookup token: the HMAC of the normalised
   name under the blind-index key (datamodel section 4.4's
   mechanism; the built Axon's presence carries a name but
   no API user id, so the name is the lookup key Brains
   actually has - see the build log). */
static void MEMORY_PERSONTOKEN(MEMORY *v, const char *name, unsigned char token[32])
{
  char normalised[256];
  int out = 0;
  BOOL lastspace = TRUE; /* trims the left edge too */
  for(const char *p = name; *p && out < (int)sizeof(normalised) - 1; p++)
  {
    unsigned char c = (unsigned char)*p;
    if(c == ' ' || c == '\t' || c == '\n' || c == '\r')
    {
      if(!lastspace)
      {
        normalised[out++] = ' ';
        lastspace = TRUE;
      }
    }
    else
    {
      normalised[out++] = (char)tolower(c);
      lastspace = FALSE;
    }
  }
  while(out > 0 && normalised[out - 1] == ' ')
  {
    out--;
  }
  normalised[out] = '\0';
  unsigned int tokenlen = 0;
  HMAC(EVP_sha256(), v->blindkey, 32, (const unsigned char *)normalised,
       (size_t)out, token, &tokenlen);
}

BOOL MEMORY_PERSONTOUCH(MEMORY *v, const char *name)
{
  if(!v || !name || !name[0])
  {
    return FALSE;
  }

  unsigned char token[32];
  MEMORY_PERSONTOKEN(v, name, token);
  char *tokenhex = MEMORY_HEXLITERAL(token, 32);
  if(!tokenhex)
  {
    return FALSE;
  }

  char now[32];
  MEMORY_NOWUTC(now, (int)sizeof(now));

  char sql[512];
  snprintf(sql, sizeof(sql),
           "SELECT recordid FROM memorytokens WHERE recordtype = 'person' AND token = %s LIMIT 1",
           tokenhex);
  free(tokenhex);
  long long personid = 0;
  if(mysql_query(v->conn, sql) == 0)
  {
    MYSQL_RES *result = mysql_store_result(v->conn);
    if(result)
    {
      MYSQL_ROW row = mysql_fetch_row(result);
      if(row)
      {
        personid = strtoll(row[0], NULL, 10);
      }
      mysql_free_result(result);
    }
  }

  if(personid > 0)
  {
    /* Known person: refresh the name and lastseen, keep
       firstseen - read, update, re-encrypt with a fresh
       nonce, as every rewrite does. */
    snprintf(sql, sizeof(sql), "SELECT payload FROM persons WHERE id = %lld", personid);
    if(mysql_query(v->conn, sql) != 0)
    {
      return FALSE;
    }
    MYSQL_RES *result = mysql_store_result(v->conn);
    if(!result)
    {
      return FALSE;
    }
    MYSQL_ROW row = mysql_fetch_row(result);
    unsigned long *lengths = row ? mysql_fetch_lengths(result) : NULL;
    char firstseen[32] = "";
    BOOL readable = FALSE;
    if(row)
    {
      char aad[160];
      MEMORY_AAD(aad, (int)sizeof(aad), "persons", personid, "");
      char *plain = MEMORY_DECRYPT(v, aad, (const unsigned char *)row[0], (int)lengths[0]);
      if(plain)
      {
        readable = TRUE;
        cJSON *json = cJSON_Parse(plain);
        if(json)
        {
          cJSON *seen = cJSON_GetObjectItemCaseSensitive(json, "firstseen");
          if(seen && cJSON_IsString(seen))
          {
            snprintf(firstseen, sizeof(firstseen), "%s", seen->valuestring);
          }
          cJSON_Delete(json);
        }
        free(plain);
      }
    }
    mysql_free_result(result);
    if(!readable)
    {
      /* A stored person model that does not decrypt is
         never overwritten blind - that would destroy the
         model to save a timestamp. */
      E("memory: person record %lld does not decrypt; not updating it", personid);
      return FALSE;
    }
    if(!firstseen[0])
    {
      snprintf(firstseen, sizeof(firstseen), "%s", now);
    }
    cJSON *payload = cJSON_CreateObject();
    if(!payload)
    {
      return FALSE;
    }
    cJSON_AddStringToObject(payload, "name", name);
    cJSON_AddStringToObject(payload, "firstseen", firstseen);
    cJSON_AddStringToObject(payload, "lastseen", now);
    char *plain = cJSON_PrintUnformatted(payload);
    cJSON_Delete(payload);
    if(!plain)
    {
      return FALSE;
    }
    BOOL ok = MEMORY_WRITEPAYLOAD(v, "persons", personid, "", plain);
    free(plain);
    return ok;
  }

  /* New person: the row enters at the metonce tier of the
     clone's own circle (design v2 section 4.8), with its
     lookup token written alongside. */
  if(!MEMORY_QUERY(v, "INSERT INTO persons (clonecloseness, payload) VALUES ('metonce', X'')"))
  {
    return FALSE;
  }
  personid = (long long)mysql_insert_id(v->conn);
  cJSON *payload = cJSON_CreateObject();
  if(!payload)
  {
    return FALSE;
  }
  cJSON_AddStringToObject(payload, "name", name);
  cJSON_AddStringToObject(payload, "firstseen", now);
  cJSON_AddStringToObject(payload, "lastseen", now);
  char *plain = cJSON_PrintUnformatted(payload);
  cJSON_Delete(payload);
  if(!plain)
  {
    return FALSE;
  }
  BOOL ok = MEMORY_WRITEPAYLOAD(v, "persons", personid, "", plain);
  free(plain);
  if(!ok)
  {
    return FALSE;
  }
  char *newtokenhex = MEMORY_HEXLITERAL(token, 32);
  if(!newtokenhex)
  {
    return FALSE;
  }
  snprintf(sql, sizeof(sql),
           "INSERT INTO memorytokens (recordtype, recordid, token) VALUES ('person', %lld, %s)",
           personid, newtokenhex);
  free(newtokenhex);
  return MEMORY_QUERY(v, sql);
}

BOOL MEMORY_OUTBOXADD(MEMORY *v, const char *requestid, const char *route,
                      long long units, const char *reportedat)
{
  if(!v || !requestid || !route || !reportedat)
  {
    return FALSE;
  }
  char escapedid[160];
  char escapedroute[64];
  char escapedat[64];
  MEMORY_ESCAPE(v, escapedid, requestid);
  MEMORY_ESCAPE(v, escapedroute, route);
  MEMORY_ESCAPE(v, escapedat, reportedat);
  char sql[640];
  snprintf(sql, sizeof(sql),
           "INSERT INTO outbox (requestid, stage, route, units, reportedat) "
           "VALUES ('%s', 'llm', '%s', %lld, '%s')",
           escapedid, escapedroute, units, escapedat);
  if(mysql_query(v->conn, sql) != 0)
  {
    if(mysql_errno(v->conn) == 1062)
    {
      return TRUE; /* already queued - the requestid is the identity */
    }
    E("memory: outbox insert failed: %s", mysql_error(v->conn));
    return FALSE;
  }
  return TRUE;
}

BOOL MEMORY_OUTBOXNEXT(MEMORY *v, MEMORYOUTBOX *out)
{
  if(!v || !out)
  {
    return FALSE;
  }
  if(mysql_query(v->conn,
                 "SELECT id, requestid, route, units FROM outbox "
                 "WHERE sentat IS NULL ORDER BY id ASC LIMIT 1") != 0)
  {
    E("memory: outbox read failed: %s", mysql_error(v->conn));
    return FALSE;
  }
  MYSQL_RES *result = mysql_store_result(v->conn);
  if(!result)
  {
    return FALSE;
  }
  MYSQL_ROW row = mysql_fetch_row(result);
  if(!row)
  {
    mysql_free_result(result);
    return FALSE;
  }
  memset(out, 0, sizeof(MEMORYOUTBOX));
  out->id = strtoll(row[0], NULL, 10);
  snprintf(out->requestid, sizeof(out->requestid), "%s", row[1]);
  snprintf(out->route, sizeof(out->route), "%s", row[2]);
  out->units = strtoll(row[3], NULL, 10);
  mysql_free_result(result);
  return TRUE;
}

BOOL MEMORY_OUTBOXDELETE(MEMORY *v, long long id)
{
  if(!v)
  {
    return FALSE;
  }
  char sql[128];
  snprintf(sql, sizeof(sql), "DELETE FROM outbox WHERE id = %lld", id);
  return MEMORY_QUERY(v, sql);
}

long long MEMORY_OUTBOXCOUNT(MEMORY *v)
{
  if(!v)
  {
    return 0;
  }
  if(mysql_query(v->conn, "SELECT COUNT(*) FROM outbox WHERE sentat IS NULL") != 0)
  {
    return 0;
  }
  MYSQL_RES *result = mysql_store_result(v->conn);
  if(!result)
  {
    return 0;
  }
  MYSQL_ROW row = mysql_fetch_row(result);
  long long count = row ? strtoll(row[0], NULL, 10) : 0;
  mysql_free_result(result);
  return count;
}
