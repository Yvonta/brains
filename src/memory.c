#include "memory.h"

#include <ctype.h>
#include <math.h>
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
   MariaDB 10.11), created when missing. Step 3 writes
   history, persons, state and outbox; v2 layer 3 adds
   experiences, embeddings and memorytokens; the rest stand
   ready for the v2 layers that own them. The outbox stage
   enum carries 'embedding' beside 'llm': the datamodel's
   Appendix A predates Dirk's decision 5 (embeddings get
   their own stage), and databases step 3 created are
   widened in place at connect (see MEMORY_CREATE). */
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
  "  stage ENUM('llm','embedding') NOT NULL DEFAULT 'llm',"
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

static BOOL MEMORY_ENCRYPTBIN(MEMORY *v, const char *aad, const unsigned char *plaintext,
                              int plainlen, unsigned char **out, int *outlen)
{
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

/* Decrypt one payload, binary form: returns a malloc'd
   buffer and its length in *outlen, or NULL when the tag
   check fails - a wrong key or a transplanted ciphertext;
   the caller treats that as fatal, never as an empty
   record. The buffer has one spare byte for the text
   wrapper's terminator. */
static unsigned char *MEMORY_DECRYPTBIN(MEMORY *v, const char *aad,
                                        const unsigned char *blob, int bloblen, int *outlen)
{
  if(!blob || bloblen < MEMORY_HEADER + MEMORY_TAG || blob[0] != MEMORY_VERSION)
  {
    return NULL;
  }
  int cipherlen = bloblen - MEMORY_HEADER - MEMORY_TAG;
  unsigned char *plain = (unsigned char *)malloc((size_t)cipherlen + 1);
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
  ok &= EVP_DecryptUpdate(ctx, plain, &plainlen, blob + MEMORY_HEADER, cipherlen);
  ok &= EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_TAG, MEMORY_TAG,
                            (void *)(blob + MEMORY_HEADER + cipherlen));
  int finalok = EVP_DecryptFinal_ex(ctx, plain + plainlen, &len);
  EVP_CIPHER_CTX_free(ctx);
  if(!ok || finalok <= 0)
  {
    free(plain);
    return NULL;
  }
  plainlen += len;
  if(outlen)
  {
    *outlen = plainlen;
  }
  return plain;
}

/* Decrypt one payload. Returns a malloc'd NUL-terminated
   plaintext, or NULL when the tag check fails. */
static char *MEMORY_DECRYPT(MEMORY *v, const char *aad, const unsigned char *blob, int bloblen)
{
  int plainlen = 0;
  unsigned char *plain = MEMORY_DECRYPTBIN(v, aad, blob, bloblen, &plainlen);
  if(!plain)
  {
    return NULL;
  }
  plain[plainlen] = '\0';
  return (char *)plain;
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
   real payload lands with this update. The statement is
   built on the heap since v2 layer 3: an experience text
   or a 768-dimension embedding is larger than any fixed
   buffer the earlier steps needed. */
static BOOL MEMORY_WRITEPAYLOADBIN(MEMORY *v, const char *table, long long id, const char *kind,
                                   const unsigned char *plain, int plainlen)
{
  char aad[160];
  MEMORY_AAD(aad, (int)sizeof(aad), table, id, kind);
  unsigned char *blob = NULL;
  int bloblen = 0;
  if(!MEMORY_ENCRYPTBIN(v, aad, plain, plainlen, &blob, &bloblen))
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
  int sqlsize = (int)strlen(hex) + 128;
  char *sql = (char *)malloc((size_t)sqlsize);
  if(!sql)
  {
    free(hex);
    return FALSE;
  }
  snprintf(sql, (size_t)sqlsize, "UPDATE %s SET payload = %s WHERE id = %lld", table, hex, id);
  free(hex);
  BOOL ok = MEMORY_QUERY(v, sql);
  free(sql);
  return ok;
}

static BOOL MEMORY_WRITEPAYLOAD(MEMORY *v, const char *table, long long id, const char *kind,
                                const char *plaintext)
{
  return MEMORY_WRITEPAYLOADBIN(v, table, id, kind,
                                (const unsigned char *)plaintext, (int)strlen(plaintext));
}

/* Append one entry to the timeline, the chronological
   spine of both lives (v2 layer 8, datamodel section
   4.10). The sequence is one past the highest at the
   same lifeowner and eventtime, so the spine is always
   a total order. The payload (a gap's known text, a
   biography event's passage reference) is encrypted
   with the entry's kind bound into the authenticated
   data; plain lived events carry none. The experience
   writers below call this for every record they store;
   the biography module calls the public wrapper for
   its gap and activation entries. */
static long long MEMORY_TIMELINEINSERT(MEMORY *v, const char *lifeowner,
                                       const char *kind, const char *eventtime,
                                       const char *endtime,
                                       const char *recordtype,
                                       long long recordid,
                                       const char *payloadtext)
{
  if(!v || !lifeowner || !kind || !eventtime)
  {
    return 0;
  }
  char escapedowner[32];
  char escapedkind[32];
  char escapedtime[64];
  MEMORY_ESCAPE(v, escapedowner, lifeowner);
  MEMORY_ESCAPE(v, escapedkind, kind);
  MEMORY_ESCAPE(v, escapedtime, eventtime);

  char sql[1024];
  snprintf(sql, sizeof(sql),
           "SELECT IFNULL(MAX(sequence), -1) + 1 FROM timeline "
           "WHERE lifeowner = '%s' AND eventtime = '%s'",
           escapedowner, escapedtime);
  if(mysql_query(v->conn, sql) != 0)
  {
    E("memory: timeline sequence read failed: %s", mysql_error(v->conn));
    return 0;
  }
  MYSQL_RES *result = mysql_store_result(v->conn);
  if(!result)
  {
    return 0;
  }
  MYSQL_ROW row = mysql_fetch_row(result);
  long long sequence = row ? strtoll(row[0], NULL, 10) : 0;
  mysql_free_result(result);

  char endpart[96];
  if(endtime && endtime[0])
  {
    char escapedend[64];
    MEMORY_ESCAPE(v, escapedend, endtime);
    snprintf(endpart, sizeof(endpart), "'%s'", escapedend);
  }
  else
  {
    snprintf(endpart, sizeof(endpart), "NULL");
  }
  char recordpart[192];
  if(recordtype && recordid > 0)
  {
    char escapedrecord[32];
    MEMORY_ESCAPE(v, escapedrecord, recordtype);
    snprintf(recordpart, sizeof(recordpart), "'%s', %lld",
             escapedrecord, recordid);
  }
  else
  {
    snprintf(recordpart, sizeof(recordpart), "NULL, NULL");
  }
  snprintf(sql, sizeof(sql),
           "INSERT INTO timeline (lifeowner, kind, eventtime, endtime, "
           "sequence, recordtype, recordid, payload) VALUES ('%s', '%s', "
           "'%s', %s, %lld, %s, %s)",
           escapedowner, escapedkind, escapedtime, endpart, sequence,
           recordpart, payloadtext ? "X''" : "NULL");
  if(mysql_query(v->conn, sql) != 0)
  {
    E("memory: timeline insert failed: %s", mysql_error(v->conn));
    return 0;
  }
  long long id = (long long)mysql_insert_id(v->conn);
  if(payloadtext &&
      !MEMORY_WRITEPAYLOAD(v, "timeline", id, kind, payloadtext))
  {
    return 0;
  }
  return id;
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

  /* Databases created by step 3 carry the outbox stage
     enum without 'embedding' (the datamodel predates
     decision 5); widen it in place. On a fresh database
     the CREATE above already has both values, so this is
     a no-op rewrite of the same definition. A failure is
     logged, not fatal: the llm reports keep flowing, and
     an embedding report that cannot be stored logs its
     own error at insert time. */
  if(mysql_query(v->conn,
                 "ALTER TABLE outbox MODIFY stage "
                 "ENUM('llm','embedding') NOT NULL DEFAULT 'llm'") != 0)
  {
    E("memory: outbox stage widening failed: %s", mysql_error(v->conn));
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

/* The persons row id for one name, through its blind-index
   lookup token; 0 when the clone has no model of this
   person yet. */
static long long MEMORY_PERSONID(MEMORY *v, const char *name)
{
  unsigned char token[32];
  MEMORY_PERSONTOKEN(v, name, token);
  char *tokenhex = MEMORY_HEXLITERAL(token, 32);
  if(!tokenhex)
  {
    return 0;
  }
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
  return personid;
}

BOOL MEMORY_PERSONTOUCH(MEMORY *v, const char *name)
{
  if(!v || !name || !name[0])
  {
    return FALSE;
  }

  unsigned char token[32];
  MEMORY_PERSONTOKEN(v, name, token);

  char now[32];
  MEMORY_NOWUTC(now, (int)sizeof(now));

  char sql[512];
  long long personid = MEMORY_PERSONID(v, name);

  if(personid > 0)
  {
    /* Known person: refresh the name and lastseen, keep
       firstseen - and, since v2 layer 7, keep the whole
       model: the payload is edited in place, never
       rebuilt from scratch, so the model fields and the
       circle history that consolidation maintains
       survive a touch. Read, update, re-encrypt with a
       fresh nonce, as every rewrite does. */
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
    cJSON *json = NULL;
    if(row)
    {
      char aad[160];
      MEMORY_AAD(aad, (int)sizeof(aad), "persons", personid, "");
      char *plain = MEMORY_DECRYPT(v, aad, (const unsigned char *)row[0], (int)lengths[0]);
      if(plain)
      {
        json = cJSON_Parse(plain);
        free(plain);
      }
    }
    mysql_free_result(result);
    if(!json)
    {
      /* A stored person model that does not decrypt is
         never overwritten blind - that would destroy the
         model to save a timestamp. */
      E("memory: person record %lld does not decrypt; not updating it", personid);
      return FALSE;
    }
    cJSON_DeleteItemFromObjectCaseSensitive(json, "name");
    cJSON_AddStringToObject(json, "name", name);
    if(!cJSON_GetObjectItemCaseSensitive(json, "firstseen"))
    {
      cJSON_AddStringToObject(json, "firstseen", now);
    }
    cJSON_DeleteItemFromObjectCaseSensitive(json, "lastseen");
    cJSON_AddStringToObject(json, "lastseen", now);

    /* Decision 13's starting chapter, at the first own
       meeting: a person who stands in the inherited
       circle only (the clone-side labels still NULL)
       gets his own standing opened at the inherited
       kind, tier and significance - his own life must
       now make it true, and the opening is recorded in
       the circle history like every change. A clone
       without a biography has no such rows; the branch
       is written for the import that will make them
       (layer 8) and stays inert until then. */
    char labelsql[256];
    snprintf(labelsql, sizeof(labelsql),
             "SELECT IFNULL(clonecloseness, ''), IFNULL(originalkind, ''), "
             "IFNULL(originalcloseness, ''), IFNULL(originalsignificance, -1) "
             "FROM persons WHERE id = %lld", personid);
    if(mysql_query(v->conn, labelsql) == 0)
    {
      MYSQL_RES *labels = mysql_store_result(v->conn);
      if(labels)
      {
        MYSQL_ROW labelrow = mysql_fetch_row(labels);
        if(labelrow && labelrow[0][0] == '\0' && labelrow[2][0] != '\0')
        {
          char escapedkind[64];
          char escapedtier[64];
          MEMORY_ESCAPE(v, escapedkind, labelrow[1]);
          MEMORY_ESCAPE(v, escapedtier, labelrow[2]);
          char updatesql[384];
          snprintf(updatesql, sizeof(updatesql),
                   "UPDATE persons SET clonekind = '%s', clonecloseness = '%s', "
                   "clonesignificance = %d WHERE id = %lld",
                   escapedkind, escapedtier,
                   (int)strtol(labelrow[3], NULL, 10), personid);
          if(MEMORY_QUERY(v, updatesql))
          {
            cJSON *history =
              cJSON_GetObjectItemCaseSensitive(json, "circlehistory");
            if(!history)
            {
              history = cJSON_AddArrayToObject(json, "circlehistory");
            }
            if(history)
            {
              cJSON *entry = cJSON_CreateObject();
              if(entry)
              {
                cJSON_AddStringToObject(entry, "life", "clone");
                cJSON_AddStringToObject(entry, "field", "standing");
                cJSON_AddStringToObject(entry, "old", "");
                cJSON_AddStringToObject(entry, "new", labelrow[2]);
                cJSON_AddStringToObject(entry, "when", now);
                cJSON_AddNumberToObject(entry, "experienceid", 0);
                cJSON_AddStringToObject(entry, "reason",
                                        "opened from the inherited standing "
                                        "(the starting chapter)");
                cJSON_AddItemToArray(history, entry);
              }
            }
            cJSON_DeleteItemFromObjectCaseSensitive(json, "inherited");
            cJSON_AddBoolToObject(json, "inherited", TRUE);
            E("memory: person %lld's own standing opened from the inherited "
              "one (the starting chapter)", personid);
          }
        }
        mysql_free_result(labels);
      }
    }

    char *plain = cJSON_PrintUnformatted(json);
    cJSON_Delete(json);
    if(!plain)
    {
      return FALSE;
    }
    BOOL ok = MEMORY_WRITEPAYLOAD(v, "persons", personid, "", plain);
    free(plain);
    return ok;
  }

  /* New person: the row enters at the metonce tier of the
     clone's own circle (design v2 section 4.8), the kind
     set by how they met - someone met in conversation is
     an acquaintance - with its lookup token written
     alongside. The payload carries the model fields of
     datamodel section 4.4 from the start, empty. */
  if(!MEMORY_QUERY(v, "INSERT INTO persons (clonekind, clonecloseness, payload) "
                      "VALUES ('acquaintance', 'metonce', X'')"))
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
  cJSON_AddBoolToObject(payload, "inherited", FALSE);
  cJSON_AddStringToObject(payload, "knows", "");
  cJSON_AddStringToObject(payload, "cares", "");
  cJSON_AddStringToObject(payload, "lastmeetings", "");
  cJSON_AddStringToObject(payload, "pending", "");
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

BOOL MEMORY_OUTBOXADD(MEMORY *v, const char *requestid, const char *stage,
                      const char *route, long long units, const char *reportedat)
{
  if(!v || !requestid || !stage || !route || !reportedat)
  {
    return FALSE;
  }
  char escapedid[160];
  char escapedstage[64];
  char escapedroute[64];
  char escapedat[64];
  MEMORY_ESCAPE(v, escapedid, requestid);
  MEMORY_ESCAPE(v, escapedstage, stage);
  MEMORY_ESCAPE(v, escapedroute, route);
  MEMORY_ESCAPE(v, escapedat, reportedat);
  char sql[640];
  snprintf(sql, sizeof(sql),
           "INSERT INTO outbox (requestid, stage, route, units, reportedat) "
           "VALUES ('%s', '%s', '%s', %lld, '%s')",
           escapedid, escapedstage, escapedroute, units, escapedat);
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
                 "SELECT id, requestid, stage, route, units FROM outbox "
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
  snprintf(out->stage, sizeof(out->stage), "%s", row[2]);
  snprintf(out->route, sizeof(out->route), "%s", row[3]);
  out->units = strtoll(row[4], NULL, 10);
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

BOOL MEMORY_PERSONKNOWN(MEMORY *v, const char *name)
{
  if(!v || !name || !name[0])
  {
    return FALSE;
  }
  return MEMORY_PERSONID(v, name) > 0;
}

int MEMORY_STATEGET(MEMORY *v, const char *statekey, char **out)
{
  if(!v || !statekey || !out)
  {
    return -1;
  }
  *out = NULL;
  char escaped[160];
  MEMORY_ESCAPE(v, escaped, statekey);
  char sql[512];
  snprintf(sql, sizeof(sql), "SELECT id, payload FROM state WHERE statekey = '%s'", escaped);
  if(mysql_query(v->conn, sql) != 0)
  {
    E("memory: state read for '%s' failed: %s", statekey, mysql_error(v->conn));
    return -1;
  }
  MYSQL_RES *result = mysql_store_result(v->conn);
  if(!result)
  {
    return -1;
  }
  MYSQL_ROW row = mysql_fetch_row(result);
  if(!row)
  {
    mysql_free_result(result);
    return 0; /* no row yet - a fresh state, not an error */
  }
  long long id = strtoll(row[0], NULL, 10);
  unsigned long *lengths = mysql_fetch_lengths(result);
  char aad[160];
  MEMORY_AAD(aad, (int)sizeof(aad), "state", id, statekey);
  char *plain = MEMORY_DECRYPT(v, aad, (const unsigned char *)row[1], (int)lengths[1]);
  mysql_free_result(result);
  if(!plain)
  {
    return -1; /* the row exists but does not decrypt */
  }
  *out = plain;
  return 1;
}

BOOL MEMORY_STATESET(MEMORY *v, const char *statekey, const char *plaintext)
{
  if(!v || !statekey || !plaintext)
  {
    return FALSE;
  }
  char escaped[160];
  MEMORY_ESCAPE(v, escaped, statekey);
  char sql[512];
  snprintf(sql, sizeof(sql), "SELECT id FROM state WHERE statekey = '%s'", escaped);
  if(mysql_query(v->conn, sql) != 0)
  {
    E("memory: state write for '%s' failed: %s", statekey, mysql_error(v->conn));
    return FALSE;
  }
  MYSQL_RES *result = mysql_store_result(v->conn);
  if(!result)
  {
    return FALSE;
  }
  MYSQL_ROW row = mysql_fetch_row(result);
  long long id = row ? strtoll(row[0], NULL, 10) : 0;
  mysql_free_result(result);
  if(id == 0)
  {
    /* First write of this key: the insert carries an empty
       payload so the row id exists for the authenticated
       data; the real payload lands with the update - the
       same two-step as every content row. */
    snprintf(sql, sizeof(sql),
             "INSERT INTO state (statekey, payload) VALUES ('%s', X'')", escaped);
    if(!MEMORY_QUERY(v, sql))
    {
      return FALSE;
    }
    id = (long long)mysql_insert_id(v->conn);
  }
  return MEMORY_WRITEPAYLOAD(v, "state", id, statekey, plaintext);
}

/* ------------------------------------------------------------------ */
/* v2 layer 3: experiences, embeddings and hybrid retrieval.          */
/*                                                                    */
/* The word tokeniser below is the one normalisation the write        */
/* path (MEMORY_EXPERIENCEADD) and the query path (MEMORY_RECALL)     */
/* share: lowercase, split on anything that is not a letter or a       */
/* digit, drop words under three characters and the Dutch/English     */
/* function words, dedupe. Names and places survive - the design      */
/* retrieves on "context words, names and places" (section 5.3).       */
/* ------------------------------------------------------------------ */

#define MEMORY_WORDCAP 32
#define MEMORY_MAXWORDS 64

static const char *MEMORY_STOPWORDS[] = {
  "the", "and", "for", "are", "but", "not", "you", "all", "any", "can",
  "had", "her", "was", "one", "our", "out", "has", "have", "this", "that",
  "with", "they", "them", "then", "than", "what", "when", "your", "about",
  "would", "there", "their", "will", "just", "over", "such", "into",
  "een", "het", "van", "dat", "die", "zijn", "maar", "ook", "als", "bij",
  "nog", "wel", "zou", "dit", "deze", "tot", "uit", "waar", "hoe", "wie",
  "wat", "waarom", "toen", "veel", "meer", "naar", "door", "onder",
  "tussen", "zonder", "tegen", "sinds", "tijdens", "mijn", "haar", "hun",
  "wij", "jij", "zij", "ons", "hem", "daar", "hier", "ben", "bent", "heb",
  "heeft", "hebben", "wordt", "worden", "waren", "welke", "eens", "even",
  "weer", "toch", "dus", "want", "omdat", "terwijl", "niet", "geen", "nou",
  "aan", "met", "kan", "per",
  NULL
};

static BOOL MEMORY_ISSTOPWORD(const char *word)
{
  for(int i = 0; MEMORY_STOPWORDS[i]; i++)
  {
    if(strcmp(MEMORY_STOPWORDS[i], word) == 0)
    {
      return TRUE;
    }
  }
  return FALSE;
}

static int MEMORY_WORDS(const char *text, char words[][MEMORY_WORDCAP], int maxwords)
{
  int count = 0;
  const unsigned char *p = (const unsigned char *)(text ? text : "");
  while(*p && count < maxwords)
  {
    while(*p && !isalnum(*p))
    {
      p++;
    }
    char word[MEMORY_WORDCAP];
    int len = 0;
    while(*p && isalnum(*p))
    {
      if(len < MEMORY_WORDCAP - 1)
      {
        word[len++] = (char)tolower(*p);
      }
      p++;
    }
    word[len] = '\0';
    if(len < 3 || MEMORY_ISSTOPWORD(word))
    {
      continue;
    }
    BOOL seen = FALSE;
    for(int i = 0; i < count; i++)
    {
      if(strcmp(words[i], word) == 0)
      {
        seen = TRUE;
        break;
      }
    }
    if(seen)
    {
      continue;
    }
    snprintf(words[count], MEMORY_WORDCAP, "%s", word);
    count++;
  }
  return count;
}

static void MEMORY_WORDTOKEN(MEMORY *v, const char *word, unsigned char token[32])
{
  unsigned int tokenlen = 0;
  HMAC(EVP_sha256(), v->blindkey, 32, (const unsigned char *)word,
       strlen(word), token, &tokenlen);
}

static long long MEMORY_EXPERIENCEID(MEMORY *v, const char *escapedrequestid)
{
  char sql[512];
  snprintf(sql, sizeof(sql),
           "SELECT id FROM experiences WHERE requestid = '%s'", escapedrequestid);
  if(mysql_query(v->conn, sql) != 0)
  {
    return 0;
  }
  MYSQL_RES *result = mysql_store_result(v->conn);
  if(!result)
  {
    return 0;
  }
  MYSQL_ROW row = mysql_fetch_row(result);
  long long id = row ? strtoll(row[0], NULL, 10) : 0;
  mysql_free_result(result);
  return id;
}

long long MEMORY_EXPERIENCEADD(MEMORY *v, const char *requestid, const char *text,
                               const char *aboutname, int importance,
                               const MEMORYSNAPSHOT *snapshot, long long worldid)
{
  if(!v || !requestid || !text || !snapshot)
  {
    return 0;
  }
  if(importance < 0)
  {
    importance = 0;
  }
  if(importance > 100)
  {
    importance = 100;
  }

  char escapedid[160];
  MEMORY_ESCAPE(v, escapedid, requestid);

  /* An already-recorded requestid returns its id - the
     datamodel's duplicate protection, as in history. */
  long long existing = MEMORY_EXPERIENCEID(v, escapedid);
  if(existing > 0)
  {
    return existing;
  }

  cJSON *payload = cJSON_CreateObject();
  if(!payload)
  {
    return 0;
  }
  cJSON_AddStringToObject(payload, "text", text);
  cJSON_AddStringToObject(payload, "aboutname", aboutname ? aboutname : "");
  cJSON *participants = cJSON_CreateArray();
  if(participants)
  {
    if(aboutname && aboutname[0])
    {
      cJSON_AddItemToArray(participants, cJSON_CreateString(aboutname));
    }
    cJSON_AddItemToObject(payload, "participants", participants);
  }
  cJSON_AddNumberToObject(payload, "worldid", (double)worldid);
  cJSON_AddStringToObject(payload, "emotionmain", snapshot->emotionmain);
  cJSON_AddStringToObject(payload, "emotionsub", snapshot->emotionsub);
  cJSON_AddStringToObject(payload, "emotionnuance", snapshot->emotionnuance);
  cJSON_AddNumberToObject(payload, "emotionintensity", snapshot->emotionintensity);
  cJSON_AddNumberToObject(payload, "valence", snapshot->valence);
  cJSON *body = cJSON_CreateObject();
  if(body)
  {
    cJSON_AddNumberToObject(body, "energy", snapshot->energy);
    cJSON_AddNumberToObject(body, "sleepneed", snapshot->sleepneed);
    cJSON_AddNumberToObject(body, "warmth", snapshot->warmth);
    cJSON_AddNumberToObject(body, "comfort", snapshot->comfort);
    cJSON_AddNumberToObject(body, "pain", snapshot->pain);
    cJSON_AddNumberToObject(body, "tension", snapshot->tension);
    cJSON_AddNumberToObject(body, "socialsaturation", snapshot->socialsaturation);
    cJSON_AddItemToObject(payload, "body", body);
  }
  cJSON_AddStringToObject(payload, "source", "direct");
  cJSON_AddStringToObject(payload, "certainty", "stated");
  char *plain = cJSON_PrintUnformatted(payload);
  cJSON_Delete(payload);
  if(!plain)
  {
    return 0;
  }

  char now[32];
  MEMORY_NOWUTC(now, (int)sizeof(now));
  char sql[1024];
  snprintf(sql, sizeof(sql),
           "INSERT INTO experiences (requestid, lifeowner, origin, kind, agency, "
           "importance, eventtime, payload) VALUES ('%s', 'clone', 'lived', 'event', "
           "'mine', %d, '%s', X'')",
           escapedid, importance, now);
  if(mysql_query(v->conn, sql) != 0)
  {
    free(plain);
    if(mysql_errno(v->conn) == 1062)
    {
      return MEMORY_EXPERIENCEID(v, escapedid);
    }
    E("memory: experience insert failed: %s", mysql_error(v->conn));
    return 0;
  }
  long long id = (long long)mysql_insert_id(v->conn);
  if(!MEMORY_WRITEPAYLOAD(v, "experiences", id, "event", plain))
  {
    free(plain);
    return 0;
  }
  free(plain);

  /* The blind-index keyword tokens over the text, written
     with the record itself (datamodel section 6). */
  char words[MEMORY_MAXWORDS][MEMORY_WORDCAP];
  int wordcount = MEMORY_WORDS(text, words, MEMORY_MAXWORDS);
  for(int i = 0; i < wordcount; i++)
  {
    unsigned char token[32];
    MEMORY_WORDTOKEN(v, words[i], token);
    char *tokenhex = MEMORY_HEXLITERAL(token, 32);
    if(!tokenhex)
    {
      continue;
    }
    char tokensql[256];
    snprintf(tokensql, sizeof(tokensql),
             "INSERT INTO memorytokens (recordtype, recordid, token) "
             "VALUES ('experience', %lld, %s)",
             id, tokenhex);
    free(tokenhex);
    if(!MEMORY_QUERY(v, tokensql))
    {
      E("memory: experience %lld keyword token write failed", id);
    }
  }
  /* The spine entry (v2 layer 8, design v2 section 4.6
     rule 3): every lived experience is placed in the
     life as it is written. A failed entry is logged,
     never silent - the backfill rebuilds the spine
     from the records themselves. */
  if(!MEMORY_TIMELINEINSERT(v, "clone", "event", now, NULL,
                            "experience", id, NULL))
  {
    E("memory: experience %lld has no timeline entry; the backfill "
      "will rebuild it", id);
  }
  E("memory: experience %lld stored (%d keyword tokens)", id, wordcount);
  return id;
}

BOOL MEMORY_EMBEDDINGSET(MEMORY *v, long long experienceid, const char *model,
                         const float *vector, int dimension)
{
  if(!v || experienceid <= 0 || !model || !model[0] || !vector || dimension <= 0)
  {
    return FALSE;
  }

  /* Serialise as dimension x float32 little-endian, the
     datamodel's embeddings payload shape. */
  unsigned char *raw = (unsigned char *)malloc((size_t)dimension * 4);
  if(!raw)
  {
    return FALSE;
  }
  for(int i = 0; i < dimension; i++)
  {
    uint32_t bits = 0;
    float value = vector[i];
    memcpy(&bits, &value, 4);
    raw[4 * i] = (unsigned char)(bits & 0xff);
    raw[4 * i + 1] = (unsigned char)((bits >> 8) & 0xff);
    raw[4 * i + 2] = (unsigned char)((bits >> 16) & 0xff);
    raw[4 * i + 3] = (unsigned char)((bits >> 24) & 0xff);
  }

  char escapedmodel[160];
  MEMORY_ESCAPE(v, escapedmodel, model);
  char sql[512];
  snprintf(sql, sizeof(sql),
           "SELECT id FROM embeddings WHERE recordtype = 'experience' AND recordid = %lld",
           experienceid);
  if(mysql_query(v->conn, sql) != 0)
  {
    E("memory: embedding lookup failed: %s", mysql_error(v->conn));
    free(raw);
    return FALSE;
  }
  MYSQL_RES *result = mysql_store_result(v->conn);
  if(!result)
  {
    free(raw);
    return FALSE;
  }
  MYSQL_ROW row = mysql_fetch_row(result);
  long long id = row ? strtoll(row[0], NULL, 10) : 0;
  mysql_free_result(result);

  if(id == 0)
  {
    snprintf(sql, sizeof(sql),
             "INSERT INTO embeddings (recordtype, recordid, model, dimension, payload) "
             "VALUES ('experience', %lld, '%s', %d, X'')",
             experienceid, escapedmodel, dimension);
    if(!MEMORY_QUERY(v, sql))
    {
      free(raw);
      return FALSE;
    }
    id = (long long)mysql_insert_id(v->conn);
  }
  else
  {
    /* One row per record (uqrecord): a re-embed under a
       changed model replaces model and dimension, then the
       payload below. */
    snprintf(sql, sizeof(sql),
             "UPDATE embeddings SET model = '%s', dimension = %d WHERE id = %lld",
             escapedmodel, dimension, id);
    if(!MEMORY_QUERY(v, sql))
    {
      free(raw);
      return FALSE;
    }
  }

  BOOL ok = MEMORY_WRITEPAYLOADBIN(v, "embeddings", id, "experience",
                                   raw, dimension * 4);
  free(raw);
  return ok;
}

typedef struct {
    long long id;
    int matched;
} MEMORYCANDIDATE;

static void MEMORY_CANDIDATEADD(MEMORYCANDIDATE *list, int *count, int cap,
                                long long id, int matched)
{
  for(int i = 0; i < *count; i++)
  {
    if(list[i].id == id)
    {
      if(matched > list[i].matched)
      {
        list[i].matched = matched;
      }
      return;
    }
  }
  if(*count < cap)
  {
    list[*count].id = id;
    list[*count].matched = matched;
    (*count)++;
  }
}

/* One slice of the candidate query (the importance slice or
   the recent slice) into the candidate list. FALSE on a
   database failure. */
static BOOL MEMORY_CANDIDATESLICE(MEMORY *v, MEMORYCANDIDATE *list, int *count,
                                  int cap, const char *sql)
{
  if(mysql_query(v->conn, sql) != 0)
  {
    E("memory: recall candidate query failed: %s", mysql_error(v->conn));
    return FALSE;
  }
  MYSQL_RES *result = mysql_store_result(v->conn);
  if(!result)
  {
    return FALSE;
  }
  MYSQL_ROW row;
  while((row = mysql_fetch_row(result)) != NULL)
  {
    MEMORY_CANDIDATEADD(list, count, cap, strtoll(row[0], NULL, 10), 0);
  }
  mysql_free_result(result);
  return TRUE;
}

static double MEMORY_EMOTIONMATCH(const char *snapshotmain, int snapshotvalence,
                                  const char *querymain, int queryvalence)
{
  if(!snapshotmain[0] || !querymain[0])
  {
    return 0.0;
  }
  if(strcmp(snapshotmain, querymain) == 0)
  {
    return 1.0;
  }
  if((snapshotvalence > 0 && queryvalence > 0) ||
     (snapshotvalence < 0 && queryvalence < 0))
  {
    return 0.5;
  }
  if(snapshotvalence == 0 || queryvalence == 0)
  {
    return 0.25;
  }
  return 0.0;
}

static int MEMORY_RECALLCOMPARE(const void *a, const void *b)
{
  const MEMORYRECALL *ra = (const MEMORYRECALL *)a;
  const MEMORYRECALL *rb = (const MEMORYRECALL *)b;
  if(ra->score < rb->score)
  {
    return 1;
  }
  if(ra->score > rb->score)
  {
    return -1;
  }
  return 0;
}

int MEMORY_RECALL(MEMORY *v, const char *querytext, const float *queryvector,
                  int querydimension, const char *model, const char *emotionmain,
                  int valence, int candidates, int top, const double weights[5],
                  MEMORYRECALL *out)
{
  if(!v || !out || !weights || top <= 0)
  {
    return -1;
  }
  if(candidates < 1)
  {
    candidates = 1;
  }
  if(candidates > 5000)
  {
    candidates = 5000;
  }

  char words[MEMORY_MAXWORDS][MEMORY_WORDCAP];
  int wordcount = MEMORY_WORDS(querytext ? querytext : "", words, MEMORY_MAXWORDS);

  MEMORYCANDIDATE *list = (MEMORYCANDIDATE *)calloc((size_t)candidates,
                                                    sizeof(MEMORYCANDIDATE));
  MEMORYRECALL *scored = (MEMORYRECALL *)calloc((size_t)candidates,
                                                sizeof(MEMORYRECALL));
  if(!list || !scored)
  {
    free(list);
    free(scored);
    return -1;
  }
  int listcount = 0;

  /* Candidate selection, stage one of section 5.3: the
     blind-index keyword hits, then the bounded
     importance and recency slices. Since v2 layer 8
     both lives are candidates (see memory.h): the
     provenance is not a filter here - it is carried on
     every recall and rendered by the caller, so an
     inherited memory surfaces AS an inherited memory,
     never dressed as the clone's own. */
  if(wordcount > 0)
  {
    char inlist[8192];
    int inlen = 0;
    inlist[0] = '\0';
    for(int i = 0; i < wordcount; i++)
    {
      unsigned char token[32];
      MEMORY_WORDTOKEN(v, words[i], token);
      char *tokenhex = MEMORY_HEXLITERAL(token, 32);
      if(!tokenhex)
      {
        continue;
      }
      inlen += snprintf(inlist + inlen, sizeof(inlist) - (size_t)inlen,
                        "%s%s", inlen > 0 ? ", " : "", tokenhex);
      free(tokenhex);
    }
    char sql[9216];
    snprintf(sql, sizeof(sql),
             "SELECT t.recordid, COUNT(*) FROM memorytokens t "
             "JOIN experiences e ON e.id = t.recordid "
             "WHERE t.recordtype = 'experience' AND t.token IN (%s) "
             "GROUP BY t.recordid ORDER BY COUNT(*) DESC LIMIT %d",
             inlist, candidates);
    if(mysql_query(v->conn, sql) != 0)
    {
      E("memory: recall keyword query failed: %s", mysql_error(v->conn));
      free(list);
      free(scored);
      return -1;
    }
    MYSQL_RES *result = mysql_store_result(v->conn);
    if(!result)
    {
      free(list);
      free(scored);
      return -1;
    }
    MYSQL_ROW row;
    while((row = mysql_fetch_row(result)) != NULL)
    {
      MEMORY_CANDIDATEADD(list, &listcount, candidates,
                          strtoll(row[0], NULL, 10), (int)strtoll(row[1], NULL, 10));
    }
    mysql_free_result(result);
  }

  char sql[512];
  snprintf(sql, sizeof(sql),
           "SELECT id FROM experiences "
           "ORDER BY importance DESC, createdat DESC LIMIT %d",
           candidates);
  if(!MEMORY_CANDIDATESLICE(v, list, &listcount, candidates, sql))
  {
    free(list);
    free(scored);
    return -1;
  }
  int recent = candidates / 2;
  if(recent < 1)
  {
    recent = 1;
  }
  snprintf(sql, sizeof(sql),
           "SELECT id FROM experiences "
           "ORDER BY createdat DESC LIMIT %d",
           recent);
  if(!MEMORY_CANDIDATESLICE(v, list, &listcount, candidates, sql))
  {
    free(list);
    free(scored);
    return -1;
  }

  char escapedmodel[160];
  MEMORY_ESCAPE(v, escapedmodel, model ? model : "");
  long long now = (long long)time(NULL);
  int scoredcount = 0;

  for(int i = 0; i < listcount; i++)
  {
    long long id = list[i].id;
    char querysql[512];
    snprintf(querysql, sizeof(querysql),
             "SELECT kind, origin, importance, createdat, "
             "UNIX_TIMESTAMP(createdat), payload, lifeowner, "
             "DATE_FORMAT(eventtime, '%%Y-%%m-%%d %%H:%%i:%%s') "
             "FROM experiences WHERE id = %lld",
             id);
    if(mysql_query(v->conn, querysql) != 0)
    {
      E("memory: recall candidate read failed: %s", mysql_error(v->conn));
      free(list);
      free(scored);
      return -1;
    }
    MYSQL_RES *result = mysql_store_result(v->conn);
    if(!result)
    {
      free(list);
      free(scored);
      return -1;
    }
    MYSQL_ROW row = mysql_fetch_row(result);
    if(!row)
    {
      mysql_free_result(result);
      continue;
    }
    char kind[32];
    char origin[16];
    char createdat[32];
    char lifeowner[16];
    char eventtime[32];
    snprintf(kind, sizeof(kind), "%s", row[0]);
    snprintf(origin, sizeof(origin), "%s", row[1]);
    int importance = (int)strtoll(row[2], NULL, 10);
    snprintf(createdat, sizeof(createdat), "%s", row[3]);
    long long epoch = strtoll(row[4], NULL, 10);
    snprintf(lifeowner, sizeof(lifeowner), "%s", row[6]);
    snprintf(eventtime, sizeof(eventtime), "%s", row[7]);
    unsigned long *lengths = mysql_fetch_lengths(result);
    char aad[160];
    MEMORY_AAD(aad, (int)sizeof(aad), "experiences", id, kind);
    char *plain = MEMORY_DECRYPT(v, aad, (const unsigned char *)row[5], (int)lengths[5]);
    mysql_free_result(result);
    if(!plain)
    {
      E("memory: recall candidate %lld does not decrypt - treating the memory as unusable", id);
      free(list);
      free(scored);
      return -1;
    }

    char text[MEMORY_RECALLTEXT];
    char snapshotmain[32] = "";
    char source[16] = "";
    char certainty[16] = "";
    int snapshotvalence = 0;
    text[0] = '\0';
    cJSON *json = cJSON_Parse(plain);
    if(json)
    {
      cJSON *textvalue = cJSON_GetObjectItemCaseSensitive(json, "text");
      cJSON *mainvalue = cJSON_GetObjectItemCaseSensitive(json, "emotionmain");
      cJSON *valencevalue = cJSON_GetObjectItemCaseSensitive(json, "valence");
      cJSON *sourcevalue = cJSON_GetObjectItemCaseSensitive(json, "source");
      cJSON *certaintyvalue = cJSON_GetObjectItemCaseSensitive(json, "certainty");
      if(textvalue && cJSON_IsString(textvalue))
      {
        snprintf(text, sizeof(text), "%s", textvalue->valuestring);
      }
      if(mainvalue && cJSON_IsString(mainvalue))
      {
        snprintf(snapshotmain, sizeof(snapshotmain), "%s", mainvalue->valuestring);
      }
      if(valencevalue && cJSON_IsNumber(valencevalue))
      {
        snapshotvalence = valencevalue->valueint;
      }
      if(sourcevalue && cJSON_IsString(sourcevalue))
      {
        snprintf(source, sizeof(source), "%s", sourcevalue->valuestring);
      }
      if(certaintyvalue && cJSON_IsString(certaintyvalue))
      {
        snprintf(certainty, sizeof(certainty), "%s", certaintyvalue->valuestring);
      }
      cJSON_Delete(json);
    }
    free(plain);

    /* The vector component: only a vector stored under the
       current embedding model counts (section 5.2 - a model
       change makes the old index rebuildable, not wrong
       data to score with). */
    double vector = 0.0;
    if(queryvector && querydimension > 0 && model && model[0])
    {
      char embquerysql[640];
      snprintf(embquerysql, sizeof(embquerysql),
               "SELECT id, dimension, payload FROM embeddings "
               "WHERE recordtype = 'experience' AND recordid = %lld AND model = '%s'",
               id, escapedmodel);
      if(mysql_query(v->conn, embquerysql) != 0)
      {
        E("memory: recall embedding read failed: %s", mysql_error(v->conn));
        free(list);
        free(scored);
        return -1;
      }
      MYSQL_RES *embresult = mysql_store_result(v->conn);
      if(!embresult)
      {
        free(list);
        free(scored);
        return -1;
      }
      MYSQL_ROW embrow = mysql_fetch_row(embresult);
      if(embrow)
      {
        long long embid = strtoll(embrow[0], NULL, 10);
        int dimension = (int)strtoll(embrow[1], NULL, 10);
        unsigned long *emblengths = mysql_fetch_lengths(embresult);
        char embaad[160];
        MEMORY_AAD(embaad, (int)sizeof(embaad), "embeddings", embid, "experience");
        int rawlen = 0;
        unsigned char *raw = MEMORY_DECRYPTBIN(v, embaad,
                                               (const unsigned char *)embrow[2],
                                               (int)emblengths[2], &rawlen);
        if(raw)
        {
          if(dimension == querydimension && rawlen == dimension * 4)
          {
            double dot = 0.0;
            double querynorm = 0.0;
            double storednorm = 0.0;
            for(int d = 0; d < dimension; d++)
            {
              uint32_t bits = (uint32_t)raw[4 * d] |
                              ((uint32_t)raw[4 * d + 1] << 8) |
                              ((uint32_t)raw[4 * d + 2] << 16) |
                              ((uint32_t)raw[4 * d + 3] << 24);
              float value = 0.0f;
              memcpy(&value, &bits, 4);
              dot += (double)value * (double)queryvector[d];
              storednorm += (double)value * (double)value;
              querynorm += (double)queryvector[d] * (double)queryvector[d];
            }
            if(storednorm > 0.0 && querynorm > 0.0)
            {
              vector = dot / (sqrt(storednorm) * sqrt(querynorm));
              if(vector < 0.0)
              {
                vector = 0.0;
              }
            }
          }
          free(raw);
        }
      }
      mysql_free_result(embresult);
    }

    double emotion = MEMORY_EMOTIONMATCH(snapshotmain, snapshotvalence,
                                         emotionmain ? emotionmain : "", valence);
    double keyword = wordcount > 0 ? (double)list[i].matched / (double)wordcount : 0.0;
    double importancescore = (double)importance / 100.0;
    long long age = now - epoch;
    if(age < 0)
    {
      age = 0;
    }
    double halflife = strcmp(origin, "thought") == 0 ? 7.0 * 86400.0 : 30.0 * 86400.0;
    double recency = pow(0.5, (double)age / halflife);

    /* The textual-link gate (see memory.h): emotion,
       importance and recency rank linked memories, they do
       not surface an unrelated one. */
    if(vector <= 0.0 && list[i].matched == 0)
    {
      continue;
    }

    MEMORYRECALL *recall = &scored[scoredcount++];
    memset(recall, 0, sizeof(MEMORYRECALL));
    recall->id = id;
    recall->vector = vector;
    recall->emotion = emotion;
    recall->keyword = keyword;
    recall->importance = importancescore;
    recall->recency = recency;
    recall->score = weights[0] * vector + weights[1] * emotion +
                    weights[2] * keyword + weights[3] * importancescore +
                    weights[4] * recency;
    snprintf(recall->origin, sizeof(recall->origin), "%s", origin);
    snprintf(recall->createdat, sizeof(recall->createdat), "%s", createdat);
    snprintf(recall->lifeowner, sizeof(recall->lifeowner), "%s", lifeowner);
    snprintf(recall->source, sizeof(recall->source), "%s", source);
    snprintf(recall->certainty, sizeof(recall->certainty), "%s", certainty);
    snprintf(recall->eventtime, sizeof(recall->eventtime), "%s", eventtime);
    snprintf(recall->text, sizeof(recall->text), "%s", text);
  }

  free(list);
  qsort(scored, (size_t)scoredcount, sizeof(MEMORYRECALL), MEMORY_RECALLCOMPARE);
  int count = scoredcount < top ? scoredcount : top;
  for(int i = 0; i < count; i++)
  {
    out[i] = scored[i];
  }
  free(scored);
  return count;
}

/* Store one thought as an experience (v2 layer 4). The
 * payload shape extends the lived experience's: the
 * thought text, its proposal (recorded, never acted on by
 * the think loop itself - decision 7), its trigger, and
 * the ids it reflects on as links. */
/* The one thought-insert body, with the thought's kind
   as a parameter (v2 layer 5): the kind is the record's
   filing label in the kind column and in the payload's
   authenticated data. THOUGHTADD passes "reflection"
   (layer 4); THOUGHTTYPEDADD passes the layer-5 kinds. */
static long long MEMORY_THOUGHTINSERT(MEMORY *v, const char *kind,
                                      const char *requestid, const char *text,
                                      const char *proposal, const char *trigger,
                                      const long long *links, int linkcount,
                                      const char *aboutname, int importance,
                                      const MEMORYSNAPSHOT *snapshot,
                                      long long worldid)
{
  if(!v || !requestid || !requestid[0] || !text)
  {
    return 0;
  }
  char escapedid[160];
  MEMORY_ESCAPE(v, escapedid, requestid);
  char escapedkind[64];
  MEMORY_ESCAPE(v, escapedkind, kind);

  /* An already-recorded requestid returns its id - the
     datamodel's duplicate protection, as in experiences. */
  long long existing = MEMORY_EXPERIENCEID(v, escapedid);
  if(existing > 0)
  {
    return existing;
  }

  cJSON *payload = cJSON_CreateObject();
  if(!payload)
  {
    return 0;
  }
  cJSON_AddStringToObject(payload, "text", text);
  cJSON_AddStringToObject(payload, "proposal",
                          proposal ? proposal : "");
  cJSON_AddStringToObject(payload, "trigger",
                          trigger ? trigger : "");
  cJSON_AddStringToObject(payload, "aboutname",
                          aboutname ? aboutname : "");
  cJSON *participants = cJSON_CreateArray();
  if(participants)
  {
    if(aboutname && aboutname[0])
    {
      cJSON_AddItemToArray(participants, cJSON_CreateString(aboutname));
    }
    cJSON_AddItemToObject(payload, "participants", participants);
  }
  cJSON_AddNumberToObject(payload, "worldid", (double)worldid);
  cJSON *linkarray = cJSON_AddArrayToObject(payload, "links");
  if(linkarray)
  {
    for(int i = 0; i < linkcount; i++)
    {
      cJSON_AddItemToArray(linkarray,
                           cJSON_CreateNumber((double)links[i]));
    }
  }
  /* The snapshot in the same shape EXPERIENCEADD writes,
     so one reader serves both origins. */
  cJSON_AddStringToObject(payload, "emotionmain", snapshot->emotionmain);
  cJSON_AddStringToObject(payload, "emotionsub", snapshot->emotionsub);
  cJSON_AddStringToObject(payload, "emotionnuance", snapshot->emotionnuance);
  cJSON_AddNumberToObject(payload, "emotionintensity", snapshot->emotionintensity);
  cJSON_AddNumberToObject(payload, "valence", snapshot->valence);
  cJSON *body = cJSON_CreateObject();
  if(body)
  {
    cJSON_AddNumberToObject(body, "energy", snapshot->energy);
    cJSON_AddNumberToObject(body, "sleepneed", snapshot->sleepneed);
    cJSON_AddNumberToObject(body, "warmth", snapshot->warmth);
    cJSON_AddNumberToObject(body, "comfort", snapshot->comfort);
    cJSON_AddNumberToObject(body, "pain", snapshot->pain);
    cJSON_AddNumberToObject(body, "tension", snapshot->tension);
    cJSON_AddNumberToObject(body, "socialsaturation", snapshot->socialsaturation);
    cJSON_AddItemToObject(payload, "body", body);
  }
  cJSON_AddStringToObject(payload, "source", "direct");
  cJSON_AddStringToObject(payload, "certainty", "inferred");
  char *plain = cJSON_PrintUnformatted(payload);
  cJSON_Delete(payload);
  if(!plain)
  {
    return 0;
  }

  char now[32];
  MEMORY_NOWUTC(now, (int)sizeof(now));
  char sql[1024];
  snprintf(sql, sizeof(sql),
           "INSERT INTO experiences (requestid, lifeowner, origin, kind, agency, "
           "importance, eventtime, payload) VALUES ('%s', 'clone', 'thought', "
           "'%s', 'mine', %d, '%s', X'')",
           escapedid, escapedkind, importance, now);
  if(mysql_query(v->conn, sql) != 0)
  {
    free(plain);
    if(mysql_errno(v->conn) == 1062)
    {
      return MEMORY_EXPERIENCEID(v, escapedid);
    }
    E("memory: thought insert failed: %s", mysql_error(v->conn));
    return 0;
  }
  long long id = (long long)mysql_insert_id(v->conn);
  if(!MEMORY_WRITEPAYLOAD(v, "experiences", id, kind, plain))
  {
    free(plain);
    return 0;
  }
  free(plain);

  /* The blind-index keyword tokens over the thought text
     and its proposal, written with the record itself, so
     layer 3's retrieval finds the thought by its words
     the same way it finds a lived visit. */
  char tokenbuffer[8192];
  snprintf(tokenbuffer, sizeof(tokenbuffer), "%s %s", text,
           proposal ? proposal : "");
  char words[MEMORY_MAXWORDS][MEMORY_WORDCAP];
  int wordcount = MEMORY_WORDS(tokenbuffer, words, MEMORY_MAXWORDS);
  for(int i = 0; i < wordcount; i++)
  {
    unsigned char token[32];
    MEMORY_WORDTOKEN(v, words[i], token);
    char *tokenhex = MEMORY_HEXLITERAL(token, 32);
    if(!tokenhex)
    {
      continue;
    }
    char tokensql[256];
    snprintf(tokensql, sizeof(tokensql),
             "INSERT INTO memorytokens (recordtype, recordid, token) "
             "VALUES ('experience', %lld, %s)",
             id, tokenhex);
    free(tokenhex);
    if(!MEMORY_QUERY(v, tokensql))
    {
      E("memory: thought %lld keyword token write failed", id);
    }
  }
  /* The spine entry, as for a lived experience: the
     clone's thinking is part of its life, at the time
     it thought it (design v2 section 4.6 rule 3). */
  if(!MEMORY_TIMELINEINSERT(v, "clone", "event", now, NULL,
                            "experience", id, NULL))
  {
    E("memory: thought %lld has no timeline entry; the backfill "
      "will rebuild it", id);
  }
  E("memory: thought %lld stored (%d keyword tokens)", id, wordcount);
  return id;
}

long long MEMORY_THOUGHTADD(MEMORY *v, const char *requestid, const char *text,
                            const char *proposal, const char *trigger,
                            const long long *links, int linkcount,
                            const char *aboutname, int importance,
                            const MEMORYSNAPSHOT *snapshot, long long worldid)
{
  return MEMORY_THOUGHTINSERT(v, "reflection", requestid, text, proposal,
                              trigger, links, linkcount, aboutname,
                              importance, snapshot, worldid);
}

long long MEMORY_THOUGHTTYPEDADD(MEMORY *v, const char *kind,
                                 const char *requestid, const char *text,
                                 const char *proposal, const char *trigger,
                                 const long long *links, int linkcount,
                                 const char *aboutname, int importance,
                                 const MEMORYSNAPSHOT *snapshot,
                                 long long worldid)
{
  /* Only the thought kinds of the experiences kind enum
     may be written through here; anything else is a
     caller bug, refused rather than stored under a kind
     the enum would reject at the INSERT anyway. */
  static const char *kinds[] = {
    "observation", "reflection", "question", "wish",
    "frustration", "plan", "insight", "conclusion"
  };
  BOOL known = FALSE;
  if(kind)
  {
    for(int i = 0; i < 8; i++)
    {
      if(strcmp(kind, kinds[i]) == 0)
      {
        known = TRUE;
      }
    }
  }
  if(!known)
  {
    E("memory: refused a thought of unknown kind '%s'",
      kind ? kind : "");
    return 0;
  }
  return MEMORY_THOUGHTINSERT(v, kind, requestid, text, proposal,
                              trigger, links, linkcount, aboutname,
                              importance, snapshot, worldid);
}

/* The newest experiences of one origin, decrypted. */
int MEMORY_RECENTEXPERIENCES(MEMORY *v, const char *origin, int cap,
                             MEMORYRECENT *out)
{
  if(!v || cap <= 0 || !out)
  {
    return -1;
  }
  char originfilter[96] = "";
  if(origin && origin[0])
  {
    char escapedorigin[64];
    MEMORY_ESCAPE(v, escapedorigin, origin);
    snprintf(originfilter, sizeof(originfilter),
             "AND origin = '%s' ", escapedorigin);
  }
  char sql[512];
  snprintf(sql, sizeof(sql),
           "SELECT id, origin, kind, createdat, payload FROM experiences "
           "WHERE lifeowner = 'clone' %sORDER BY id DESC LIMIT %d",
           originfilter, cap);
  if(mysql_query(v->conn, sql) != 0)
  {
    E("memory: recent experiences read failed: %s", mysql_error(v->conn));
    return -1;
  }
  MYSQL_RES *result = mysql_store_result(v->conn);
  if(!result)
  {
    return -1;
  }
  int count = 0;
  MYSQL_ROW row;
  while((row = mysql_fetch_row(result)) != NULL && count < cap)
  {
    long long id = strtoll(row[0], NULL, 10);
    unsigned long *lengths = mysql_fetch_lengths(result);
    char aad[96];
    MEMORY_AAD(aad, (int)sizeof(aad), "experiences", id, row[2]);
    char *plain = MEMORY_DECRYPT(v, aad,
                                 (const unsigned char *)row[4],
                                 (int)lengths[4]);
    if(!plain)
    {
      E("memory: recent experience %lld payload failed its tag check",
        id);
      mysql_free_result(result);
      return -1;
    }
    MEMORYRECENT *recent = &out[count];
    recent->id = id;
    snprintf(recent->origin, sizeof(recent->origin), "%s", row[1]);
    snprintf(recent->kind, sizeof(recent->kind), "%s", row[2]);
    snprintf(recent->createdat, sizeof(recent->createdat), "%s", row[3]);
    recent->text[0] = '\0';
    recent->proposal[0] = '\0';
    cJSON *json = cJSON_Parse(plain);
    if(json)
    {
      cJSON *textvalue = cJSON_GetObjectItemCaseSensitive(json, "text");
      if(textvalue && cJSON_IsString(textvalue))
      {
        snprintf(recent->text, sizeof(recent->text), "%s",
                 textvalue->valuestring);
      }
      cJSON *proposalvalue = cJSON_GetObjectItemCaseSensitive(json, "proposal");
      if(proposalvalue && cJSON_IsString(proposalvalue))
      {
        snprintf(recent->proposal, sizeof(recent->proposal), "%s",
                 proposalvalue->valuestring);
      }
      cJSON_Delete(json);
    }
    free(plain);
    count++;
  }
  mysql_free_result(result);
  return count;
}

/* The goals store (v2 layer 5, datamodel section 4.5).
   The payload JSON is built and read in exactly one
   place each way, so GOALADD, GOALSLOAD and GOALUPDATE
   can never drift apart on the shape. */
static char *MEMORY_GOALPAYLOAD(const MEMORYGOAL *goal)
{
  cJSON *payload = cJSON_CreateObject();
  if(!payload)
  {
    return NULL;
  }
  cJSON_AddStringToObject(payload, "text", goal->text);
  cJSON *why = cJSON_CreateObject();
  if(why)
  {
    cJSON_AddNumberToObject(why, "sourceid", (double)goal->whysourceid);
    cJSON_AddStringToObject(why, "text", goal->whytext);
    cJSON_AddItemToObject(payload, "why", why);
  }
  cJSON_AddStringToObject(payload, "status", goal->status);
  cJSON_AddStringToObject(payload, "statusreason", goal->statusreason);
  cJSON_AddNumberToObject(payload, "priority", goal->priority);
  cJSON_AddNumberToObject(payload, "blockedcount", goal->blockedcount);
  cJSON_AddStringToObject(payload, "aboutname", goal->aboutname);
  cJSON_AddNumberToObject(payload, "aboutuserid", (double)goal->aboutuserid);
  cJSON_AddStringToObject(payload, "kind", goal->kind);
  char *plain = cJSON_PrintUnformatted(payload);
  cJSON_Delete(payload);
  return plain;
}

static void MEMORY_GOALPARSE(MEMORYGOAL *goal, const char *plain)
{
  cJSON *json = cJSON_Parse(plain);
  if(!json)
  {
    return;
  }
  cJSON *value = NULL;
  if((value = cJSON_GetObjectItemCaseSensitive(json, "text")) && cJSON_IsString(value))
  {
    snprintf(goal->text, sizeof(goal->text), "%s", value->valuestring);
  }
  cJSON *why = cJSON_GetObjectItemCaseSensitive(json, "why");
  if(why)
  {
    if((value = cJSON_GetObjectItemCaseSensitive(why, "sourceid")) && cJSON_IsNumber(value))
    {
      goal->whysourceid = (long long)value->valuedouble;
    }
    if((value = cJSON_GetObjectItemCaseSensitive(why, "text")) && cJSON_IsString(value))
    {
      snprintf(goal->whytext, sizeof(goal->whytext), "%s", value->valuestring);
    }
  }
  if((value = cJSON_GetObjectItemCaseSensitive(json, "status")) && cJSON_IsString(value))
  {
    snprintf(goal->status, sizeof(goal->status), "%s", value->valuestring);
  }
  if((value = cJSON_GetObjectItemCaseSensitive(json, "statusreason")) && cJSON_IsString(value))
  {
    snprintf(goal->statusreason, sizeof(goal->statusreason), "%s", value->valuestring);
  }
  if((value = cJSON_GetObjectItemCaseSensitive(json, "priority")) && cJSON_IsNumber(value))
  {
    goal->priority = value->valuedouble;
  }
  if((value = cJSON_GetObjectItemCaseSensitive(json, "blockedcount")) && cJSON_IsNumber(value))
  {
    goal->blockedcount = (int)value->valuedouble;
  }
  if((value = cJSON_GetObjectItemCaseSensitive(json, "aboutname")) && cJSON_IsString(value))
  {
    snprintf(goal->aboutname, sizeof(goal->aboutname), "%s", value->valuestring);
  }
  if((value = cJSON_GetObjectItemCaseSensitive(json, "aboutuserid")) && cJSON_IsNumber(value))
  {
    goal->aboutuserid = (long long)value->valuedouble;
  }
  if((value = cJSON_GetObjectItemCaseSensitive(json, "kind")) && cJSON_IsString(value))
  {
    snprintf(goal->kind, sizeof(goal->kind), "%s", value->valuestring);
  }
  cJSON_Delete(json);
}

long long MEMORY_GOALADD(MEMORY *v, const char *lifeowner, int importance,
                         const char *horizon, const char *text,
                         const char *whytext, long long whysourceid,
                         const char *status, double priority,
                         const char *aboutname, long long aboutuserid,
                         const char *kind)
{
  if(!v || !text || !text[0] || !whytext || !whytext[0] || whysourceid <= 0)
  {
    /* A goal without a reason is not stored (design
       section 6.1) - the store itself keeps that line,
       not only its callers. */
    E("memory: refused a goal without a reason (source %lld)", whysourceid);
    return 0;
  }
  MEMORYGOAL goal;
  memset(&goal, 0, sizeof(goal));
  snprintf(goal.lifeowner, sizeof(goal.lifeowner), "%s",
           lifeowner ? lifeowner : "clone");
  goal.importance = importance;
  snprintf(goal.horizon, sizeof(goal.horizon), "%s",
           horizon ? horizon : "someday");
  snprintf(goal.text, sizeof(goal.text), "%s", text);
  snprintf(goal.whytext, sizeof(goal.whytext), "%s", whytext);
  goal.whysourceid = whysourceid;
  snprintf(goal.status, sizeof(goal.status), "%s",
           status ? status : "active");
  goal.priority = priority;
  snprintf(goal.aboutname, sizeof(goal.aboutname), "%s",
           aboutname ? aboutname : "");
  goal.aboutuserid = aboutuserid;
  snprintf(goal.kind, sizeof(goal.kind), "%s", kind ? kind : "");
  char *plain = MEMORY_GOALPAYLOAD(&goal);
  if(!plain)
  {
    return 0;
  }
  char escapedowner[32];
  char escapedhorizon[32];
  MEMORY_ESCAPE(v, escapedowner, goal.lifeowner);
  MEMORY_ESCAPE(v, escapedhorizon, goal.horizon);
  char sql[512];
  snprintf(sql, sizeof(sql),
           "INSERT INTO goals (lifeowner, importance, horizon, payload) "
           "VALUES ('%s', %d, '%s', X'')",
           escapedowner, goal.importance, escapedhorizon);
  if(mysql_query(v->conn, sql) != 0)
  {
    free(plain);
    E("memory: goal insert failed: %s", mysql_error(v->conn));
    return 0;
  }
  long long id = (long long)mysql_insert_id(v->conn);
  if(!MEMORY_WRITEPAYLOAD(v, "goals", id, "", plain))
  {
    free(plain);
    return 0;
  }
  free(plain);
  E("memory: goal %lld stored (importance %d, horizon %s)",
    id, goal.importance, goal.horizon);
  return id;
}

int MEMORY_GOALSLOAD(MEMORY *v, MEMORYGOAL *out, int cap)
{
  if(!v || cap <= 0 || !out)
  {
    return -1;
  }
  if(mysql_query(v->conn,
                 "SELECT id, lifeowner, importance, horizon, createdat, "
                 "reviewedat, payload FROM goals ORDER BY id") != 0)
  {
    E("memory: goals read failed: %s", mysql_error(v->conn));
    return -1;
  }
  MYSQL_RES *result = mysql_store_result(v->conn);
  if(!result)
  {
    return -1;
  }
  int count = 0;
  MYSQL_ROW row;
  while((row = mysql_fetch_row(result)) != NULL && count < cap)
  {
    long long id = strtoll(row[0], NULL, 10);
    unsigned long *lengths = mysql_fetch_lengths(result);
    char aad[96];
    MEMORY_AAD(aad, (int)sizeof(aad), "goals", id, "");
    char *plain = MEMORY_DECRYPT(v, aad,
                                 (const unsigned char *)row[6],
                                 (int)lengths[6]);
    if(!plain)
    {
      E("memory: goal %lld payload failed its tag check", id);
      mysql_free_result(result);
      return -1;
    }
    MEMORYGOAL *goal = &out[count];
    memset(goal, 0, sizeof(*goal));
    goal->id = id;
    snprintf(goal->lifeowner, sizeof(goal->lifeowner), "%s", row[1]);
    goal->importance = (int)strtol(row[2], NULL, 10);
    snprintf(goal->horizon, sizeof(goal->horizon), "%s", row[3]);
    snprintf(goal->createdat, sizeof(goal->createdat), "%s", row[4]);
    snprintf(goal->reviewedat, sizeof(goal->reviewedat), "%s", row[5]);
    MEMORY_GOALPARSE(goal, plain);
    free(plain);
    count++;
  }
  mysql_free_result(result);
  return count;
}

BOOL MEMORY_GOALUPDATE(MEMORY *v, const MEMORYGOAL *goal)
{
  if(!v || !goal || goal->id <= 0)
  {
    return FALSE;
  }
  char sql[256];
  snprintf(sql, sizeof(sql),
           "UPDATE goals SET importance = %d, reviewedat = CURRENT_TIMESTAMP "
           "WHERE id = %lld",
           goal->importance, goal->id);
  if(mysql_query(v->conn, sql) != 0)
  {
    E("memory: goal %lld update failed: %s", goal->id, mysql_error(v->conn));
    return FALSE;
  }
  char *plain = MEMORY_GOALPAYLOAD(goal);
  if(!plain)
  {
    return FALSE;
  }
  BOOL ok = MEMORY_WRITEPAYLOAD(v, "goals", goal->id, "", plain);
  free(plain);
  return ok;
}

/* The facts store (v2 layer 7, datamodel section 4.3).
   The payload JSON is built and read in exactly one
   place each way, as with the goals, so FACTADD,
   FACTSLOAD and FACTSUPERSEDE can never drift apart on
   the shape. */
static char *MEMORY_FACTPAYLOAD(const MEMORYFACT *fact)
{
  cJSON *payload = cJSON_CreateObject();
  if(!payload)
  {
    return NULL;
  }
  cJSON_AddStringToObject(payload, "text", fact->text);
  cJSON_AddStringToObject(payload, "aboutname", fact->aboutname);
  cJSON_AddNumberToObject(payload, "aboutuserid", 0);
  cJSON *sourceids = cJSON_CreateArray();
  if(sourceids)
  {
    for(int i = 0; i < fact->sourcecount; i++)
    {
      cJSON_AddItemToArray(sourceids,
                           cJSON_CreateNumber((double)fact->sourceids[i]));
    }
    cJSON_AddItemToObject(payload, "sourceids", sourceids);
  }
  cJSON_AddStringToObject(payload, "source", fact->source);
  cJSON_AddStringToObject(payload, "certainty", fact->certainty);
  cJSON_AddNumberToObject(payload, "supersededby",
                          (double)fact->supersededby);
  cJSON *changedby = cJSON_CreateArray();
  if(changedby)
  {
    cJSON_AddItemToObject(payload, "changedby", changedby);
  }
  /* V2 layer 8: the biography import's bookkeeping rides
     only when it is set, so a fact written by any other
     layer keeps exactly the shape it always had. */
  if(fact->fingerprint[0])
  {
    cJSON_AddStringToObject(payload, "fingerprint", fact->fingerprint);
  }
  if(fact->sourceid > 0)
  {
    cJSON_AddNumberToObject(payload, "sourceid", (double)fact->sourceid);
  }
  if(fact->alternativecount > 0)
  {
    cJSON *alternatives = cJSON_CreateArray();
    if(alternatives)
    {
      for(int i = 0; i < fact->alternativecount; i++)
      {
        cJSON_AddItemToArray(alternatives,
                             cJSON_CreateNumber((double)fact->alternatives[i]));
      }
      cJSON_AddItemToObject(payload, "alternatives", alternatives);
    }
  }
  char *plain = cJSON_PrintUnformatted(payload);
  cJSON_Delete(payload);
  return plain;
}

static void MEMORY_FACTPARSE(MEMORYFACT *fact, const char *plain)
{
  cJSON *json = cJSON_Parse(plain);
  if(!json)
  {
    return;
  }
  cJSON *value = NULL;
  if((value = cJSON_GetObjectItemCaseSensitive(json, "text")) && cJSON_IsString(value))
  {
    snprintf(fact->text, sizeof(fact->text), "%s", value->valuestring);
  }
  if((value = cJSON_GetObjectItemCaseSensitive(json, "aboutname")) && cJSON_IsString(value))
  {
    snprintf(fact->aboutname, sizeof(fact->aboutname), "%s", value->valuestring);
  }
  cJSON *sourceids = cJSON_GetObjectItemCaseSensitive(json, "sourceids");
  if(sourceids && cJSON_IsArray(sourceids))
  {
    int count = cJSON_GetArraySize(sourceids);
    for(int i = 0; i < count && fact->sourcecount < MEMORY_FACTSOURCES; i++)
    {
      cJSON *item = cJSON_GetArrayItem(sourceids, i);
      if(item && cJSON_IsNumber(item))
      {
        fact->sourceids[fact->sourcecount++] = (long long)item->valuedouble;
      }
    }
  }
  if((value = cJSON_GetObjectItemCaseSensitive(json, "source")) && cJSON_IsString(value))
  {
    snprintf(fact->source, sizeof(fact->source), "%s", value->valuestring);
  }
  if((value = cJSON_GetObjectItemCaseSensitive(json, "certainty")) && cJSON_IsString(value))
  {
    snprintf(fact->certainty, sizeof(fact->certainty), "%s", value->valuestring);
  }
  if((value = cJSON_GetObjectItemCaseSensitive(json, "supersededby")) && cJSON_IsNumber(value))
  {
    fact->supersededby = (long long)value->valuedouble;
  }
  if((value = cJSON_GetObjectItemCaseSensitive(json, "fingerprint")) && cJSON_IsString(value))
  {
    snprintf(fact->fingerprint, sizeof(fact->fingerprint), "%s", value->valuestring);
  }
  if((value = cJSON_GetObjectItemCaseSensitive(json, "sourceid")) && cJSON_IsNumber(value))
  {
    fact->sourceid = (long long)value->valuedouble;
  }
  cJSON *alternatives = cJSON_GetObjectItemCaseSensitive(json, "alternatives");
  if(alternatives && cJSON_IsArray(alternatives))
  {
    int count = cJSON_GetArraySize(alternatives);
    for(int i = 0; i < count && fact->alternativecount < MEMORY_FACTSOURCES; i++)
    {
      cJSON *item = cJSON_GetArrayItem(alternatives, i);
      if(item && cJSON_IsNumber(item))
      {
        fact->alternatives[fact->alternativecount++] = (long long)item->valuedouble;
      }
    }
  }
  cJSON_Delete(json);
}

static long long MEMORY_FACTID(MEMORY *v, const char *escapedrequestid)
{
  char sql[512];
  snprintf(sql, sizeof(sql),
           "SELECT id FROM facts WHERE requestid = '%s'", escapedrequestid);
  if(mysql_query(v->conn, sql) != 0)
  {
    return 0;
  }
  MYSQL_RES *result = mysql_store_result(v->conn);
  if(!result)
  {
    return 0;
  }
  MYSQL_ROW row = mysql_fetch_row(result);
  long long id = row ? strtoll(row[0], NULL, 10) : 0;
  mysql_free_result(result);
  return id;
}

long long MEMORY_FACTADD(MEMORY *v, const char *requestid,
                         const char *lifeowner, const char *kind,
                         BOOL self, int importance, const char *text,
                         const char *aboutname, const long long *sourceids,
                         int sourcecount, const char *source,
                         const char *certainty)
{
  if(!v || !requestid || !text || !text[0])
  {
    return 0;
  }
  if(importance < 0)
  {
    importance = 0;
  }
  if(importance > 100)
  {
    importance = 100;
  }
  char escapedid[160];
  MEMORY_ESCAPE(v, escapedid, requestid);
  long long existing = MEMORY_FACTID(v, escapedid);
  if(existing > 0)
  {
    return existing;
  }

  MEMORYFACT fact;
  memset(&fact, 0, sizeof(fact));
  snprintf(fact.lifeowner, sizeof(fact.lifeowner), "%s",
           lifeowner ? lifeowner : "clone");
  snprintf(fact.kind, sizeof(fact.kind), "%s", kind ? kind : "fact");
  fact.self = self;
  fact.importance = importance;
  snprintf(fact.text, sizeof(fact.text), "%s", text);
  snprintf(fact.aboutname, sizeof(fact.aboutname), "%s",
           aboutname ? aboutname : "");
  if(sourceids)
  {
    for(int i = 0; i < sourcecount && i < MEMORY_FACTSOURCES; i++)
    {
      fact.sourceids[fact.sourcecount++] = sourceids[i];
    }
  }
  snprintf(fact.source, sizeof(fact.source), "%s",
           source ? source : "direct");
  snprintf(fact.certainty, sizeof(fact.certainty), "%s",
           certainty ? certainty : "inferred");
  char *plain = MEMORY_FACTPAYLOAD(&fact);
  if(!plain)
  {
    return 0;
  }
  char escapedowner[32];
  char escapedkind[32];
  MEMORY_ESCAPE(v, escapedowner, fact.lifeowner);
  MEMORY_ESCAPE(v, escapedkind, fact.kind);
  char sql[512];
  snprintf(sql, sizeof(sql),
           "INSERT INTO facts (requestid, lifeowner, kind, self, importance, "
           "payload) VALUES ('%s', '%s', '%s', %d, %d, X'')",
           escapedid, escapedowner, escapedkind, self ? 1 : 0, importance);
  if(mysql_query(v->conn, sql) != 0)
  {
    free(plain);
    if(mysql_errno(v->conn) == 1062)
    {
      return MEMORY_FACTID(v, escapedid);
    }
    E("memory: fact insert failed: %s", mysql_error(v->conn));
    return 0;
  }
  long long id = (long long)mysql_insert_id(v->conn);
  /* The facts table's kind column is the record kind the
     authenticated data binds (as the experiences kind
     is), so a fact's ciphertext cannot be transplanted
     onto another kind of fact unnoticed. */
  if(!MEMORY_WRITEPAYLOAD(v, "facts", id, fact.kind, plain))
  {
    free(plain);
    return 0;
  }
  free(plain);

  /* The blind-index keyword tokens over the text,
     written with the record itself, as with
     experiences (datamodel section 6). */
  char words[MEMORY_MAXWORDS][MEMORY_WORDCAP];
  int wordcount = MEMORY_WORDS(text, words, MEMORY_MAXWORDS);
  for(int i = 0; i < wordcount; i++)
  {
    unsigned char token[32];
    MEMORY_WORDTOKEN(v, words[i], token);
    char *tokenhex = MEMORY_HEXLITERAL(token, 32);
    if(!tokenhex)
    {
      continue;
    }
    char tokensql[256];
    snprintf(tokensql, sizeof(tokensql),
             "INSERT INTO memorytokens (recordtype, recordid, token) "
             "VALUES ('fact', %lld, %s)",
             id, tokenhex);
    free(tokenhex);
    if(!MEMORY_QUERY(v, tokensql))
    {
      E("memory: fact %lld keyword token write failed", id);
    }
  }
  E("memory: fact %lld stored (kind %s, self %d, %d source(s))",
    id, fact.kind, self ? 1 : 0, fact.sourcecount);
  return id;
}

int MEMORY_FACTSLOAD(MEMORY *v, MEMORYFACT *out, int cap)
{
  if(!v || cap <= 0 || !out)
  {
    return -1;
  }
  if(mysql_query(v->conn,
                 "SELECT id, lifeowner, kind, self, superseded, importance, "
                 "createdat, payload FROM facts ORDER BY id") != 0)
  {
    E("memory: facts read failed: %s", mysql_error(v->conn));
    return -1;
  }
  MYSQL_RES *result = mysql_store_result(v->conn);
  if(!result)
  {
    return -1;
  }
  int count = 0;
  MYSQL_ROW row;
  while((row = mysql_fetch_row(result)) != NULL && count < cap)
  {
    long long id = strtoll(row[0], NULL, 10);
    unsigned long *lengths = mysql_fetch_lengths(result);
    char aad[96];
    MEMORY_AAD(aad, (int)sizeof(aad), "facts", id, row[2]);
    char *plain = MEMORY_DECRYPT(v, aad,
                                 (const unsigned char *)row[7],
                                 (int)lengths[7]);
    if(!plain)
    {
      E("memory: fact %lld payload failed its tag check", id);
      mysql_free_result(result);
      return -1;
    }
    MEMORYFACT *fact = &out[count];
    memset(fact, 0, sizeof(*fact));
    fact->id = id;
    snprintf(fact->lifeowner, sizeof(fact->lifeowner), "%s", row[1]);
    snprintf(fact->kind, sizeof(fact->kind), "%s", row[2]);
    fact->self = strtol(row[3], NULL, 10) != 0;
    fact->superseded = strtol(row[4], NULL, 10) != 0;
    fact->importance = (int)strtol(row[5], NULL, 10);
    snprintf(fact->createdat, sizeof(fact->createdat), "%s", row[6]);
    MEMORY_FACTPARSE(fact, plain);
    free(plain);
    count++;
  }
  mysql_free_result(result);
  return count;
}

BOOL MEMORY_FACTSUPERSEDE(MEMORY *v, long long oldid, long long newid,
                          const long long *changedby, int changedcount)
{
  if(!v || oldid <= 0 || newid <= 0 || oldid == newid)
  {
    return FALSE;
  }
  char sql[256];
  snprintf(sql, sizeof(sql), "SELECT kind, payload FROM facts WHERE id = %lld",
           oldid);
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
  cJSON *json = NULL;
  char kind[32] = "";
  if(row)
  {
    snprintf(kind, sizeof(kind), "%s", row[0]);
    char aad[96];
    MEMORY_AAD(aad, (int)sizeof(aad), "facts", oldid, kind);
    char *plain = MEMORY_DECRYPT(v, aad,
                                 (const unsigned char *)row[1],
                                 (int)lengths[1]);
    if(plain)
    {
      json = cJSON_Parse(plain);
      free(plain);
    }
  }
  mysql_free_result(result);
  if(!json)
  {
    E("memory: fact %lld does not decrypt; not marking it superseded", oldid);
    return FALSE;
  }
  cJSON_DeleteItemFromObjectCaseSensitive(json, "supersededby");
  cJSON_AddNumberToObject(json, "supersededby", (double)newid);
  cJSON_DeleteItemFromObjectCaseSensitive(json, "changedby");
  cJSON *changed = cJSON_AddArrayToObject(json, "changedby");
  if(changed && changedby)
  {
    for(int i = 0; i < changedcount; i++)
    {
      cJSON_AddItemToArray(changed,
                           cJSON_CreateNumber((double)changedby[i]));
    }
  }
  char *plain = cJSON_PrintUnformatted(json);
  cJSON_Delete(json);
  if(!plain)
  {
    return FALSE;
  }
  snprintf(sql, sizeof(sql),
           "UPDATE facts SET superseded = 1 WHERE id = %lld", oldid);
  if(!MEMORY_QUERY(v, sql))
  {
    free(plain);
    return FALSE;
  }
  BOOL ok = MEMORY_WRITEPAYLOAD(v, "facts", oldid, kind, plain);
  free(plain);
  if(ok)
  {
    E("memory: fact %lld marked superseded by fact %lld (the old value "
      "is kept)", oldid, newid);
  }
  return ok;
}

/* The person models as whole records (v2 layer 7,
   datamodel section 4.4). The payload is parsed into
   the struct's fields in one place and built back in
   one place; the circlehistory is deliberately not a
   struct field - PERSONSAVE carries the stored array
   over verbatim, and PERSONHISTORYADD is its only
   writer, so the reasons cannot be dropped by a caller
   that forgot them. */
static void MEMORY_PERSONPARSE(MEMORYPERSON *person, const char *plain)
{
  cJSON *json = cJSON_Parse(plain);
  if(!json)
  {
    return;
  }
  cJSON *value = NULL;
  if((value = cJSON_GetObjectItemCaseSensitive(json, "name")) && cJSON_IsString(value))
  {
    snprintf(person->name, sizeof(person->name), "%s", value->valuestring);
  }
  if((value = cJSON_GetObjectItemCaseSensitive(json, "firstseen")) && cJSON_IsString(value))
  {
    snprintf(person->firstseen, sizeof(person->firstseen), "%s", value->valuestring);
  }
  if((value = cJSON_GetObjectItemCaseSensitive(json, "lastseen")) && cJSON_IsString(value))
  {
    snprintf(person->lastseen, sizeof(person->lastseen), "%s", value->valuestring);
  }
  if((value = cJSON_GetObjectItemCaseSensitive(json, "inherited")) && cJSON_IsBool(value))
  {
    person->inherited = cJSON_IsTrue(value);
  }
  if((value = cJSON_GetObjectItemCaseSensitive(json, "knows")) && cJSON_IsString(value))
  {
    snprintf(person->knows, sizeof(person->knows), "%s", value->valuestring);
  }
  if((value = cJSON_GetObjectItemCaseSensitive(json, "cares")) && cJSON_IsString(value))
  {
    snprintf(person->cares, sizeof(person->cares), "%s", value->valuestring);
  }
  if((value = cJSON_GetObjectItemCaseSensitive(json, "lastmeetings")) && cJSON_IsString(value))
  {
    snprintf(person->lastmeetings, sizeof(person->lastmeetings), "%s", value->valuestring);
  }
  if((value = cJSON_GetObjectItemCaseSensitive(json, "pending")) && cJSON_IsString(value))
  {
    snprintf(person->pending, sizeof(person->pending), "%s", value->valuestring);
  }
  if((value = cJSON_GetObjectItemCaseSensitive(json, "warmepisodes")) && cJSON_IsNumber(value))
  {
    person->warmepisodes = (int)value->valuedouble;
  }
  if((value = cJSON_GetObjectItemCaseSensitive(json, "episodes")) && cJSON_IsNumber(value))
  {
    person->episodes = (int)value->valuedouble;
  }
  if((value = cJSON_GetObjectItemCaseSensitive(json, "promotedwarm")) && cJSON_IsNumber(value))
  {
    person->promotedwarm = (int)value->valuedouble;
  }
  if((value = cJSON_GetObjectItemCaseSensitive(json, "lastepisodeid")) && cJSON_IsNumber(value))
  {
    person->lastepisodeid = (long long)value->valuedouble;
  }
  if((value = cJSON_GetObjectItemCaseSensitive(json, "lastdrift")) && cJSON_IsString(value))
  {
    snprintf(person->lastdrift, sizeof(person->lastdrift), "%s", value->valuestring);
  }
  if((value = cJSON_GetObjectItemCaseSensitive(json, "lastdriftnight")) && cJSON_IsNumber(value))
  {
    person->lastdriftnight = (long long)value->valuedouble;
  }
  cJSON_Delete(json);
}

/* Read one person row's payload as parsed JSON, for the
   read-modify-write functions. NULL (with the reason
   logged) when the row is missing or does not decrypt:
   such a model is never overwritten blind. */
static cJSON *MEMORY_PERSONJSON(MEMORY *v, long long personid)
{
  char sql[256];
  snprintf(sql, sizeof(sql), "SELECT payload FROM persons WHERE id = %lld",
           personid);
  if(mysql_query(v->conn, sql) != 0)
  {
    return NULL;
  }
  MYSQL_RES *result = mysql_store_result(v->conn);
  if(!result)
  {
    return NULL;
  }
  MYSQL_ROW row = mysql_fetch_row(result);
  unsigned long *lengths = row ? mysql_fetch_lengths(result) : NULL;
  cJSON *json = NULL;
  if(row)
  {
    char aad[160];
    MEMORY_AAD(aad, (int)sizeof(aad), "persons", personid, "");
    char *plain = MEMORY_DECRYPT(v, aad,
                                 (const unsigned char *)row[0],
                                 (int)lengths[0]);
    if(plain)
    {
      json = cJSON_Parse(plain);
      free(plain);
    }
  }
  mysql_free_result(result);
  if(!json)
  {
    E("memory: person record %lld does not decrypt; not updating it", personid);
  }
  return json;
}

int MEMORY_PERSONSLOAD(MEMORY *v, MEMORYPERSON *out, int cap)
{
  if(!v || cap <= 0 || !out)
  {
    return -1;
  }
  if(mysql_query(v->conn,
                 "SELECT id, IFNULL(originalkind, ''), "
                 "IFNULL(originalcloseness, ''), "
                 "IFNULL(originalsignificance, -1), IFNULL(clonekind, ''), "
                 "IFNULL(clonecloseness, ''), "
                 "IFNULL(clonesignificance, -1), payload FROM persons "
                 "ORDER BY id") != 0)
  {
    E("memory: persons read failed: %s", mysql_error(v->conn));
    return -1;
  }
  MYSQL_RES *result = mysql_store_result(v->conn);
  if(!result)
  {
    return -1;
  }
  int count = 0;
  MYSQL_ROW row;
  while((row = mysql_fetch_row(result)) != NULL && count < cap)
  {
    long long id = strtoll(row[0], NULL, 10);
    unsigned long *lengths = mysql_fetch_lengths(result);
    char aad[160];
    MEMORY_AAD(aad, (int)sizeof(aad), "persons", id, "");
    char *plain = MEMORY_DECRYPT(v, aad,
                                 (const unsigned char *)row[7],
                                 (int)lengths[7]);
    if(!plain)
    {
      E("memory: person %lld payload failed its tag check", id);
      mysql_free_result(result);
      return -1;
    }
    MEMORYPERSON *person = &out[count];
    memset(person, 0, sizeof(*person));
    person->id = id;
    person->originalsignificance = -1;
    person->clonesignificance = -1;
    if(row[1][0])
    {
      person->hasoriginal = TRUE;
      snprintf(person->originalkind, sizeof(person->originalkind), "%s", row[1]);
      snprintf(person->originalcloseness, sizeof(person->originalcloseness), "%s", row[2]);
      person->originalsignificance = (int)strtol(row[3], NULL, 10);
    }
    if(row[4][0])
    {
      person->hasclone = TRUE;
      snprintf(person->clonekind, sizeof(person->clonekind), "%s", row[4]);
      snprintf(person->clonecloseness, sizeof(person->clonecloseness), "%s", row[5]);
      person->clonesignificance = (int)strtol(row[6], NULL, 10);
    }
    MEMORY_PERSONPARSE(person, plain);
    free(plain);
    count++;
  }
  mysql_free_result(result);
  return count;
}

BOOL MEMORY_PERSONSAVE(MEMORY *v, const MEMORYPERSON *person)
{
  if(!v || !person || person->id <= 0)
  {
    return FALSE;
  }
  /* The stored payload is read first: the circle
     history it carries is preserved verbatim, and a
     model that does not decrypt is never overwritten
     blind. */
  cJSON *json = MEMORY_PERSONJSON(v, person->id);
  if(!json)
  {
    return FALSE;
  }
  cJSON *history =
    cJSON_DetachItemFromObjectCaseSensitive(json, "circlehistory");
  cJSON_Delete(json);
  cJSON *payload = cJSON_CreateObject();
  if(!payload)
  {
    cJSON_Delete(history);
    return FALSE;
  }
  cJSON_AddStringToObject(payload, "name", person->name);
  cJSON_AddStringToObject(payload, "firstseen", person->firstseen);
  cJSON_AddStringToObject(payload, "lastseen", person->lastseen);
  cJSON_AddBoolToObject(payload, "inherited", person->inherited);
  cJSON_AddStringToObject(payload, "knows", person->knows);
  cJSON_AddStringToObject(payload, "cares", person->cares);
  cJSON_AddStringToObject(payload, "lastmeetings", person->lastmeetings);
  cJSON_AddStringToObject(payload, "pending", person->pending);
  cJSON_AddNumberToObject(payload, "warmepisodes", person->warmepisodes);
  cJSON_AddNumberToObject(payload, "episodes", person->episodes);
  cJSON_AddNumberToObject(payload, "promotedwarm", person->promotedwarm);
  cJSON_AddNumberToObject(payload, "lastepisodeid",
                          (double)person->lastepisodeid);
  cJSON_AddStringToObject(payload, "lastdrift", person->lastdrift);
  cJSON_AddNumberToObject(payload, "lastdriftnight",
                          (double)person->lastdriftnight);
  if(history)
  {
    cJSON_AddItemToObject(payload, "circlehistory", history);
  }
  char *plain = cJSON_PrintUnformatted(payload);
  cJSON_Delete(payload);
  if(!plain)
  {
    return FALSE;
  }
  /* The clone-side labels only: the UPDATE does not
     name an original-side column, so no caller of this
     function can write the inherited standing - it is
     the biography import's to write (layer 8), and
     decision 13's guards are structural here, not a
     promise. */
  char sql[512];
  if(person->hasclone)
  {
    char escapedkind[64];
    char escapedtier[64];
    MEMORY_ESCAPE(v, escapedkind, person->clonekind);
    MEMORY_ESCAPE(v, escapedtier, person->clonecloseness);
    snprintf(sql, sizeof(sql),
             "UPDATE persons SET clonekind = '%s', clonecloseness = '%s', "
             "clonesignificance = %d WHERE id = %lld",
             escapedkind, escapedtier, person->clonesignificance,
             person->id);
  }
  else
  {
    snprintf(sql, sizeof(sql),
             "UPDATE persons SET clonekind = NULL, clonecloseness = NULL, "
             "clonesignificance = NULL WHERE id = %lld",
             person->id);
  }
  if(!MEMORY_QUERY(v, sql))
  {
    free(plain);
    return FALSE;
  }
  BOOL ok = MEMORY_WRITEPAYLOAD(v, "persons", person->id, "", plain);
  free(plain);
  return ok;
}

BOOL MEMORY_PERSONHISTORYADD(MEMORY *v, long long personid,
                             const char *field, const char *oldvalue,
                             const char *newvalue, const char *when,
                             long long experienceid, const char *reason)
{
  if(!v || personid <= 0)
  {
    return FALSE;
  }
  cJSON *json = MEMORY_PERSONJSON(v, personid);
  if(!json)
  {
    return FALSE;
  }
  cJSON *history = cJSON_GetObjectItemCaseSensitive(json, "circlehistory");
  if(!history)
  {
    history = cJSON_AddArrayToObject(json, "circlehistory");
  }
  if(!history)
  {
    cJSON_Delete(json);
    return FALSE;
  }
  cJSON *entry = cJSON_CreateObject();
  if(!entry)
  {
    cJSON_Delete(json);
    return FALSE;
  }
  cJSON_AddStringToObject(entry, "life", "clone");
  cJSON_AddStringToObject(entry, "field", field ? field : "");
  cJSON_AddStringToObject(entry, "old", oldvalue ? oldvalue : "");
  cJSON_AddStringToObject(entry, "new", newvalue ? newvalue : "");
  cJSON_AddStringToObject(entry, "when", when ? when : "");
  cJSON_AddNumberToObject(entry, "experienceid", (double)experienceid);
  cJSON_AddStringToObject(entry, "reason", reason ? reason : "");
  cJSON_AddItemToArray(history, entry);
  char *plain = cJSON_PrintUnformatted(json);
  cJSON_Delete(json);
  if(!plain)
  {
    return FALSE;
  }
  BOOL ok = MEMORY_WRITEPAYLOAD(v, "persons", personid, "", plain);
  free(plain);
  return ok;
}

/* Consolidation's replay and the trait rule's calendar
   (v2 layer 7): the batch read, the importance re-rank
   and the day lookup. */
int MEMORY_EXPERIENCESAFTER(MEMORY *v, long long afterid, int cap,
                            MEMORYDAYEXP *out)
{
  if(!v || cap <= 0 || !out)
  {
    return -1;
  }
  char sql[512];
  snprintf(sql, sizeof(sql),
           "SELECT id, origin, kind, createdat, importance, payload "
           "FROM experiences WHERE lifeowner = 'clone' AND id > %lld "
           "ORDER BY id LIMIT %d",
           afterid, cap);
  if(mysql_query(v->conn, sql) != 0)
  {
    E("memory: consolidation batch read failed: %s", mysql_error(v->conn));
    return -1;
  }
  MYSQL_RES *result = mysql_store_result(v->conn);
  if(!result)
  {
    return -1;
  }
  int count = 0;
  MYSQL_ROW row;
  while((row = mysql_fetch_row(result)) != NULL && count < cap)
  {
    long long id = strtoll(row[0], NULL, 10);
    unsigned long *lengths = mysql_fetch_lengths(result);
    char aad[96];
    MEMORY_AAD(aad, (int)sizeof(aad), "experiences", id, row[2]);
    char *plain = MEMORY_DECRYPT(v, aad,
                                 (const unsigned char *)row[5],
                                 (int)lengths[5]);
    if(!plain)
    {
      E("memory: experience %lld payload failed its tag check", id);
      mysql_free_result(result);
      return -1;
    }
    MEMORYDAYEXP *exp = &out[count];
    memset(exp, 0, sizeof(*exp));
    exp->id = id;
    snprintf(exp->origin, sizeof(exp->origin), "%s", row[1]);
    snprintf(exp->kind, sizeof(exp->kind), "%s", row[2]);
    snprintf(exp->createdat, sizeof(exp->createdat), "%s", row[3]);
    exp->importance = (int)strtol(row[4], NULL, 10);
    cJSON *json = cJSON_Parse(plain);
    if(json)
    {
      cJSON *value = NULL;
      if((value = cJSON_GetObjectItemCaseSensitive(json, "text")) && cJSON_IsString(value))
      {
        snprintf(exp->text, sizeof(exp->text), "%s", value->valuestring);
      }
      if((value = cJSON_GetObjectItemCaseSensitive(json, "aboutname")) && cJSON_IsString(value))
      {
        snprintf(exp->aboutname, sizeof(exp->aboutname), "%s", value->valuestring);
      }
      if((value = cJSON_GetObjectItemCaseSensitive(json, "valence")) && cJSON_IsNumber(value))
      {
        exp->valence = (int)value->valuedouble;
      }
      if((value = cJSON_GetObjectItemCaseSensitive(json, "emotionintensity")) && cJSON_IsNumber(value))
      {
        exp->emotionintensity = (int)value->valuedouble;
      }
      if((value = cJSON_GetObjectItemCaseSensitive(json, "emotionmain")) && cJSON_IsString(value))
      {
        snprintf(exp->emotionmain, sizeof(exp->emotionmain), "%s", value->valuestring);
      }
      cJSON_Delete(json);
    }
    free(plain);
    count++;
  }
  mysql_free_result(result);
  return count;
}

BOOL MEMORY_EXPERIENCEIMPORTANCESET(MEMORY *v, long long id, int importance)
{
  if(!v || id <= 0)
  {
    return FALSE;
  }
  if(importance < 0)
  {
    importance = 0;
  }
  if(importance > 100)
  {
    importance = 100;
  }
  char sql[256];
  snprintf(sql, sizeof(sql),
           "UPDATE experiences SET importance = %d WHERE id = %lld",
           importance, id);
  return MEMORY_QUERY(v, sql);
}

BOOL MEMORY_EXPERIENCEDAY(MEMORY *v, long long id, char *day, int size)
{
  if(!v || id <= 0 || !day || size < 11)
  {
    return FALSE;
  }
  char sql[256];
  snprintf(sql, sizeof(sql),
           "SELECT DATE_FORMAT(createdat, '%%Y-%%m-%%d') FROM experiences "
           "WHERE id = %lld", id);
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
  BOOL ok = FALSE;
  if(row && row[0])
  {
    snprintf(day, (size_t)size, "%s", row[0]);
    ok = TRUE;
  }
  mysql_free_result(result);
  return ok;
}

BOOL MEMORY_EXPERIENCEGETTEXT(MEMORY *v, long long id, char *text,
                              int textsize, char *kind, int kindsize)
{
  if(!v || id <= 0 || !text || textsize <= 0)
  {
    return FALSE;
  }
  text[0] = '\0';
  if(kind && kindsize > 0)
  {
    kind[0] = '\0';
  }
  char sql[256];
  snprintf(sql, sizeof(sql),
           "SELECT kind, payload FROM experiences WHERE id = %lld", id);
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
  char *plain = NULL;
  if(row)
  {
    if(kind && kindsize > 0)
    {
      snprintf(kind, (size_t)kindsize, "%s", row[0]);
    }
    char aad[160];
    MEMORY_AAD(aad, (int)sizeof(aad), "experiences", id, row[0]);
    plain = MEMORY_DECRYPT(v, aad, (const unsigned char *)row[1],
                           (int)lengths[1]);
  }
  mysql_free_result(result);
  if(!plain)
  {
    return FALSE;
  }
  cJSON *json = cJSON_Parse(plain);
  free(plain);
  if(!json)
  {
    return FALSE;
  }
  cJSON *value = cJSON_GetObjectItemCaseSensitive(json, "text");
  BOOL ok = value && cJSON_IsString(value);
  if(ok)
  {
    snprintf(text, (size_t)textsize, "%s", value->valuestring);
  }
  cJSON_Delete(json);
  return ok;
}

/* ---- v2 layer 8: the timeline, the sources, and the
   biography import's writers (datamodel sections 4.10
   and 4.11, design v2 sections 4.6 and 4.7) ---- */

long long MEMORY_TIMELINEADD(MEMORY *v, const char *lifeowner,
                             const char *kind, const char *eventtime,
                             const char *endtime, const char *recordtype,
                             long long recordid, const char *payloadtext)
{
  return MEMORY_TIMELINEINSERT(v, lifeowner, kind, eventtime, endtime,
                               recordtype, recordid, payloadtext);
}

int MEMORY_TIMELINEBACKFILL(MEMORY *v)
{
  if(!v)
  {
    return -1;
  }
  /* Collect first, insert after: the inserts run on the
     same connection the select is still walking. */
  if(mysql_query(v->conn,
                 "SELECT e.id, e.lifeowner, "
                 "DATE_FORMAT(e.eventtime, '%Y-%m-%d %H:%i:%s') "
                 "FROM experiences e LEFT JOIN timeline t "
                 "ON t.recordtype = 'experience' AND t.recordid = e.id "
                 "WHERE t.id IS NULL ORDER BY e.id") != 0)
  {
    E("memory: timeline backfill read failed: %s", mysql_error(v->conn));
    return -1;
  }
  MYSQL_RES *result = mysql_store_result(v->conn);
  if(!result)
  {
    return -1;
  }
  int cap = 64;
  int count = 0;
  long long *ids = (long long *)malloc(sizeof(long long) * (size_t)cap);
  char (*owners)[16] = (char (*)[16])malloc(sizeof(char[16]) * (size_t)cap);
  char (*times)[32] = (char (*)[32])malloc(sizeof(char[32]) * (size_t)cap);
  if(!ids || !owners || !times)
  {
    free(ids);
    free(owners);
    free(times);
    mysql_free_result(result);
    return -1;
  }
  MYSQL_ROW row;
  while((row = mysql_fetch_row(result)) != NULL)
  {
    if(count >= cap)
    {
      cap *= 2;
      ids = (long long *)realloc(ids, sizeof(long long) * (size_t)cap);
      owners = (char (*)[16])realloc(owners, sizeof(char[16]) * (size_t)cap);
      times = (char (*)[32])realloc(times, sizeof(char[32]) * (size_t)cap);
      if(!ids || !owners || !times)
      {
        free(ids);
        free(owners);
        free(times);
        mysql_free_result(result);
        return -1;
      }
    }
    ids[count] = strtoll(row[0], NULL, 10);
    snprintf(owners[count], sizeof(owners[count]), "%s", row[1]);
    snprintf(times[count], sizeof(times[count]), "%s", row[2]);
    count++;
  }
  mysql_free_result(result);
  int written = 0;
  for(int i = 0; i < count; i++)
  {
    if(MEMORY_TIMELINEINSERT(v, owners[i], "event", times[i], NULL,
                             "experience", ids[i], NULL))
    {
      written++;
    }
  }
  free(ids);
  free(owners);
  free(times);
  if(written > 0)
  {
    E("memory: timeline backfilled: %d spine entr%s written for the "
      "experiences that predated the spine",
      written, written == 1 ? "y" : "ies");
  }
  return written;
}

int MEMORY_TIMELINELOAD(MEMORY *v, const char *lifeowner,
                        MEMORYTIMELINE **out, int *count)
{
  if(!v || !out || !count)
  {
    return -1;
  }
  *out = NULL;
  *count = 0;
  char sql[640];
  if(lifeowner && lifeowner[0])
  {
    char escapedowner[32];
    MEMORY_ESCAPE(v, escapedowner, lifeowner);
    snprintf(sql, sizeof(sql),
             "SELECT id, lifeowner, kind, "
             "DATE_FORMAT(eventtime, '%%Y-%%m-%%d %%H:%%i:%%s'), "
             "IFNULL(DATE_FORMAT(endtime, '%%Y-%%m-%%d %%H:%%i:%%s'), ''), "
             "sequence, IFNULL(recordtype, ''), IFNULL(recordid, 0), "
             "payload FROM timeline WHERE lifeowner = '%s' "
             "ORDER BY eventtime, sequence, id",
             escapedowner);
  }
  else
  {
    /* Both lives: the original's stretch first, then the
       activation, then the clone's - the FIELD order
       puts the seam where the data puts it. */
    snprintf(sql, sizeof(sql),
             "SELECT id, lifeowner, kind, "
             "DATE_FORMAT(eventtime, '%%Y-%%m-%%d %%H:%%i:%%s'), "
             "IFNULL(DATE_FORMAT(endtime, '%%Y-%%m-%%d %%H:%%i:%%s'), ''), "
             "sequence, IFNULL(recordtype, ''), IFNULL(recordid, 0), "
             "payload FROM timeline "
             "ORDER BY FIELD(lifeowner, 'original', 'clone'), "
             "eventtime, sequence, id");
  }
  if(mysql_query(v->conn, sql) != 0)
  {
    E("memory: timeline read failed: %s", mysql_error(v->conn));
    return -1;
  }
  MYSQL_RES *result = mysql_store_result(v->conn);
  if(!result)
  {
    return -1;
  }
  int cap = 64;
  int n = 0;
  MEMORYTIMELINE *entries =
    (MEMORYTIMELINE *)calloc((size_t)cap, sizeof(MEMORYTIMELINE));
  if(!entries)
  {
    mysql_free_result(result);
    return -1;
  }
  MYSQL_ROW row;
  while((row = mysql_fetch_row(result)) != NULL)
  {
    if(n >= cap)
    {
      cap *= 2;
      MEMORYTIMELINE *grown = (MEMORYTIMELINE *)realloc(
        entries, sizeof(MEMORYTIMELINE) * (size_t)cap);
      if(!grown)
      {
        MEMORY_TIMELINEFREE(entries, n);
        mysql_free_result(result);
        return -1;
      }
      memset(grown + n, 0, sizeof(MEMORYTIMELINE) * (size_t)(cap - n));
      entries = grown;
    }
    MEMORYTIMELINE *entry = &entries[n];
    entry->id = strtoll(row[0], NULL, 10);
    snprintf(entry->lifeowner, sizeof(entry->lifeowner), "%s", row[1]);
    snprintf(entry->kind, sizeof(entry->kind), "%s", row[2]);
    snprintf(entry->eventtime, sizeof(entry->eventtime), "%s", row[3]);
    snprintf(entry->endtime, sizeof(entry->endtime), "%s", row[4]);
    entry->sequence = strtoll(row[5], NULL, 10);
    snprintf(entry->recordtype, sizeof(entry->recordtype), "%s", row[6]);
    entry->recordid = strtoll(row[7], NULL, 10);
    unsigned long *lengths = mysql_fetch_lengths(result);
    if(row[8])
    {
      char aad[160];
      MEMORY_AAD(aad, (int)sizeof(aad), "timeline", entry->id, entry->kind);
      entry->payload = MEMORY_DECRYPT(v, aad,
                                      (const unsigned char *)row[8],
                                      (int)lengths[8]);
      if(!entry->payload)
      {
        E("memory: timeline entry %lld payload failed its tag check",
          entry->id);
        MEMORY_TIMELINEFREE(entries, n);
        mysql_free_result(result);
        return -1;
      }
    }
    n++;
  }
  mysql_free_result(result);
  *out = entries;
  *count = n;
  return n;
}

void MEMORY_TIMELINEFREE(MEMORYTIMELINE *entries, int count)
{
  if(!entries)
  {
    return;
  }
  for(int i = 0; i < count; i++)
  {
    free(entries[i].payload);
  }
  free(entries);
}

BOOL MEMORY_TIMELINEACTIVATION(MEMORY *v, char *when, int whensize)
{
  if(!v)
  {
    return FALSE;
  }
  if(mysql_query(v->conn,
                 "SELECT DATE_FORMAT(eventtime, '%Y-%m-%d %H:%i:%s') "
                 "FROM timeline WHERE kind = 'activation' "
                 "ORDER BY id LIMIT 1") != 0)
  {
    return FALSE;
  }
  MYSQL_RES *result = mysql_store_result(v->conn);
  if(!result)
  {
    return FALSE;
  }
  MYSQL_ROW row = mysql_fetch_row(result);
  BOOL found = row != NULL;
  if(found && when && whensize > 0)
  {
    snprintf(when, (size_t)whensize, "%s", row[0]);
  }
  mysql_free_result(result);
  return found;
}

static long long MEMORY_SOURCEID(MEMORY *v, const char *escapedrequestid)
{
  char sql[512];
  snprintf(sql, sizeof(sql),
           "SELECT id FROM sources WHERE requestid = '%s'", escapedrequestid);
  if(mysql_query(v->conn, sql) != 0)
  {
    return 0;
  }
  MYSQL_RES *result = mysql_store_result(v->conn);
  if(!result)
  {
    return 0;
  }
  MYSQL_ROW row = mysql_fetch_row(result);
  long long id = row ? strtoll(row[0], NULL, 10) : 0;
  mysql_free_result(result);
  return id;
}

long long MEMORY_SOURCEADD(MEMORY *v, const char *requestid,
                           const char *kind, const char *lifeowner,
                           int version, const char *title,
                           const char *text, const char *note)
{
  if(!v || !requestid || !kind || !lifeowner || !text)
  {
    return 0;
  }
  char escapedid[160];
  MEMORY_ESCAPE(v, escapedid, requestid);
  long long existing = MEMORY_SOURCEID(v, escapedid);
  if(existing > 0)
  {
    return existing;
  }
  cJSON *payload = cJSON_CreateObject();
  if(!payload)
  {
    return 0;
  }
  cJSON_AddStringToObject(payload, "title", title ? title : "");
  cJSON_AddStringToObject(payload, "text", text);
  cJSON_AddStringToObject(payload, "note", note ? note : "");
  char *plain = cJSON_PrintUnformatted(payload);
  cJSON_Delete(payload);
  if(!plain)
  {
    return 0;
  }
  char escapedkind[32];
  char escapedowner[32];
  MEMORY_ESCAPE(v, escapedkind, kind);
  MEMORY_ESCAPE(v, escapedowner, lifeowner);
  char sql[512];
  snprintf(sql, sizeof(sql),
           "INSERT INTO sources (requestid, kind, lifeowner, version, "
           "payload) VALUES ('%s', '%s', '%s', %d, X'')",
           escapedid, escapedkind, escapedowner, version);
  if(mysql_query(v->conn, sql) != 0)
  {
    free(plain);
    if(mysql_errno(v->conn) == 1062)
    {
      return MEMORY_SOURCEID(v, escapedid);
    }
    E("memory: source insert failed: %s", mysql_error(v->conn));
    return 0;
  }
  long long id = (long long)mysql_insert_id(v->conn);
  if(!MEMORY_WRITEPAYLOAD(v, "sources", id, kind, plain))
  {
    free(plain);
    return 0;
  }
  free(plain);
  E("memory: source %lld stored (kind %s, life %s, version %d)",
    id, kind, lifeowner, version);
  return id;
}

BOOL MEMORY_SOURCELOAD(MEMORY *v, long long id, char **title,
                       char **text, char **note)
{
  if(!v || id <= 0)
  {
    return FALSE;
  }
  if(title)
  {
    *title = NULL;
  }
  if(text)
  {
    *text = NULL;
  }
  if(note)
  {
    *note = NULL;
  }
  char sql[256];
  snprintf(sql, sizeof(sql),
           "SELECT kind, payload FROM sources WHERE id = %lld", id);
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
  char *plain = NULL;
  if(row)
  {
    char aad[160];
    MEMORY_AAD(aad, (int)sizeof(aad), "sources", id, row[0]);
    plain = MEMORY_DECRYPT(v, aad, (const unsigned char *)row[1],
                           (int)lengths[1]);
  }
  mysql_free_result(result);
  if(!plain)
  {
    E("memory: source %lld does not decrypt", id);
    return FALSE;
  }
  cJSON *json = cJSON_Parse(plain);
  free(plain);
  if(!json)
  {
    return FALSE;
  }
  cJSON *value = NULL;
  if(title && (value = cJSON_GetObjectItemCaseSensitive(json, "title")) &&
      cJSON_IsString(value))
  {
    *title = strdup(value->valuestring);
  }
  if(text && (value = cJSON_GetObjectItemCaseSensitive(json, "text")) &&
      cJSON_IsString(value))
  {
    *text = strdup(value->valuestring);
  }
  if(note && (value = cJSON_GetObjectItemCaseSensitive(json, "note")) &&
      cJSON_IsString(value))
  {
    *note = strdup(value->valuestring);
  }
  cJSON_Delete(json);
  return TRUE;
}

BOOL MEMORY_SOURCELATESTIMPORT(MEMORY *v, long long *id, int *version)
{
  if(!v)
  {
    return FALSE;
  }
  if(mysql_query(v->conn,
                 "SELECT id, version FROM sources WHERE kind = 'import' "
                 "ORDER BY version DESC, id DESC LIMIT 1") != 0)
  {
    return FALSE;
  }
  MYSQL_RES *result = mysql_store_result(v->conn);
  if(!result)
  {
    return FALSE;
  }
  MYSQL_ROW row = mysql_fetch_row(result);
  BOOL found = row != NULL;
  if(found)
  {
    if(id)
    {
      *id = strtoll(row[0], NULL, 10);
    }
    if(version)
    {
      *version = (int)strtol(row[1], NULL, 10);
    }
  }
  mysql_free_result(result);
  return found;
}

int MEMORY_SOURCECOUNT(MEMORY *v, const char *kind, const char *lifeowner)
{
  if(!v || !kind || !lifeowner)
  {
    return -1;
  }
  char escapedkind[32];
  char escapedowner[32];
  MEMORY_ESCAPE(v, escapedkind, kind);
  MEMORY_ESCAPE(v, escapedowner, lifeowner);
  char sql[256];
  snprintf(sql, sizeof(sql),
           "SELECT COUNT(*) FROM sources WHERE kind = '%s' AND "
           "lifeowner = '%s'", escapedkind, escapedowner);
  if(mysql_query(v->conn, sql) != 0)
  {
    return -1;
  }
  MYSQL_RES *result = mysql_store_result(v->conn);
  if(!result)
  {
    return -1;
  }
  MYSQL_ROW row = mysql_fetch_row(result);
  int count = row ? (int)strtol(row[0], NULL, 10) : 0;
  mysql_free_result(result);
  return count;
}

long long MEMORY_EXPERIENCEADDIMPORT(MEMORY *v, const char *requestid,
                                     const char *text, const char *eventtime,
                                     const char *endtime,
                                     long long sourceid,
                                     const char *sourcepassage,
                                     const char *fingerprint,
                                     const char *certainty, int importance,
                                     const char *aboutname)
{
  if(!v || !requestid || !text || !eventtime)
  {
    return 0;
  }
  if(importance < 0)
  {
    importance = 0;
  }
  if(importance > 100)
  {
    importance = 100;
  }
  char escapedid[160];
  MEMORY_ESCAPE(v, escapedid, requestid);
  long long existing = MEMORY_EXPERIENCEID(v, escapedid);
  if(existing > 0)
  {
    return existing;
  }

  cJSON *payload = cJSON_CreateObject();
  if(!payload)
  {
    return 0;
  }
  cJSON_AddStringToObject(payload, "text", text);
  cJSON_AddStringToObject(payload, "aboutname", aboutname ? aboutname : "");
  cJSON *participants = cJSON_CreateArray();
  if(participants)
  {
    if(aboutname && aboutname[0])
    {
      cJSON_AddItemToArray(participants, cJSON_CreateString(aboutname));
    }
    cJSON_AddItemToObject(payload, "participants", participants);
  }
  cJSON_AddNumberToObject(payload, "worldid", 0);
  /* No snapshot: the feeling in the snapshot is the
     clone's own at encoding time, and this life was
     never his to feel. The shape is kept, the fields
     empty, so one reader serves both lives. */
  cJSON_AddStringToObject(payload, "emotionmain", "");
  cJSON_AddStringToObject(payload, "emotionsub", "");
  cJSON_AddStringToObject(payload, "emotionnuance", "");
  cJSON_AddNumberToObject(payload, "emotionintensity", 0);
  cJSON_AddNumberToObject(payload, "valence", 0);
  cJSON *body = cJSON_CreateObject();
  if(body)
  {
    cJSON_AddNumberToObject(body, "energy", 0);
    cJSON_AddNumberToObject(body, "sleepneed", 0);
    cJSON_AddNumberToObject(body, "warmth", 0);
    cJSON_AddNumberToObject(body, "comfort", 0);
    cJSON_AddNumberToObject(body, "pain", 0);
    cJSON_AddNumberToObject(body, "tension", 0);
    cJSON_AddNumberToObject(body, "socialsaturation", 0);
    cJSON_AddItemToObject(payload, "body", body);
  }
  cJSON_AddStringToObject(payload, "source", "biography");
  cJSON_AddStringToObject(payload, "certainty",
                          certainty ? certainty : "stated");
  cJSON_AddNumberToObject(payload, "sourceid", (double)sourceid);
  cJSON_AddStringToObject(payload, "sourcepassage",
                          sourcepassage ? sourcepassage : "");
  cJSON_AddStringToObject(payload, "fingerprint",
                          fingerprint ? fingerprint : "");
  if(endtime && endtime[0])
  {
    cJSON_AddStringToObject(payload, "endtime", endtime);
  }
  char *plain = cJSON_PrintUnformatted(payload);
  cJSON_Delete(payload);
  if(!plain)
  {
    return 0;
  }

  char escapedtime[64];
  MEMORY_ESCAPE(v, escapedtime, eventtime);
  char sql[1024];
  snprintf(sql, sizeof(sql),
           "INSERT INTO experiences (requestid, lifeowner, origin, kind, "
           "agency, importance, eventtime, payload) VALUES ('%s', "
           "'original', 'lived', 'event', 'witnessed', %d, '%s', X'')",
           escapedid, importance, escapedtime);
  if(mysql_query(v->conn, sql) != 0)
  {
    free(plain);
    if(mysql_errno(v->conn) == 1062)
    {
      return MEMORY_EXPERIENCEID(v, escapedid);
    }
    E("memory: imported experience insert failed: %s", mysql_error(v->conn));
    return 0;
  }
  long long id = (long long)mysql_insert_id(v->conn);
  if(!MEMORY_WRITEPAYLOAD(v, "experiences", id, "event", plain))
  {
    free(plain);
    return 0;
  }
  free(plain);

  char words[MEMORY_MAXWORDS][MEMORY_WORDCAP];
  int wordcount = MEMORY_WORDS(text, words, MEMORY_MAXWORDS);
  for(int i = 0; i < wordcount; i++)
  {
    unsigned char token[32];
    MEMORY_WORDTOKEN(v, words[i], token);
    char *tokenhex = MEMORY_HEXLITERAL(token, 32);
    if(!tokenhex)
    {
      continue;
    }
    char tokensql[256];
    snprintf(tokensql, sizeof(tokensql),
             "INSERT INTO memorytokens (recordtype, recordid, token) "
             "VALUES ('experience', %lld, %s)",
             id, tokenhex);
    free(tokenhex);
    if(!MEMORY_QUERY(v, tokensql))
    {
      E("memory: imported experience %lld keyword token write failed", id);
    }
  }
  /* The spine entry, its payload the passage reference
     (design v2 section 4.6). */
  if(!MEMORY_TIMELINEINSERT(v, "original", "event", eventtime,
                            endtime && endtime[0] ? endtime : NULL,
                            "experience", id,
                            sourcepassage ? sourcepassage : ""))
  {
    E("memory: imported experience %lld has no timeline entry; the "
      "backfill will rebuild it", id);
  }
  E("memory: imported experience %lld stored (source %lld, certainty %s)",
    id, sourceid, certainty ? certainty : "stated");
  return id;
}

long long MEMORY_FACTADDIMPORT(MEMORY *v, const char *requestid,
                               const char *lifeowner, const char *kind,
                               BOOL self, int importance, const char *text,
                               const char *aboutname,
                               const char *fingerprint, long long sourceid,
                               const char *certainty)
{
  if(!v || !requestid || !text || !text[0])
  {
    return 0;
  }
  if(importance < 0)
  {
    importance = 0;
  }
  if(importance > 100)
  {
    importance = 100;
  }
  char escapedid[160];
  MEMORY_ESCAPE(v, escapedid, requestid);
  long long existing = MEMORY_FACTID(v, escapedid);
  if(existing > 0)
  {
    return existing;
  }

  MEMORYFACT fact;
  memset(&fact, 0, sizeof(fact));
  snprintf(fact.lifeowner, sizeof(fact.lifeowner), "%s",
           lifeowner ? lifeowner : "original");
  snprintf(fact.kind, sizeof(fact.kind), "%s", kind ? kind : "fact");
  fact.self = self;
  fact.importance = importance;
  snprintf(fact.text, sizeof(fact.text), "%s", text);
  snprintf(fact.aboutname, sizeof(fact.aboutname), "%s",
           aboutname ? aboutname : "");
  snprintf(fact.source, sizeof(fact.source), "%s", "biography");
  snprintf(fact.certainty, sizeof(fact.certainty), "%s",
           certainty ? certainty : "stated");
  snprintf(fact.fingerprint, sizeof(fact.fingerprint), "%s",
           fingerprint ? fingerprint : "");
  fact.sourceid = sourceid;
  char *plain = MEMORY_FACTPAYLOAD(&fact);
  if(!plain)
  {
    return 0;
  }
  char escapedowner[32];
  char escapedkind[32];
  MEMORY_ESCAPE(v, escapedowner, fact.lifeowner);
  MEMORY_ESCAPE(v, escapedkind, fact.kind);
  char sql[512];
  snprintf(sql, sizeof(sql),
           "INSERT INTO facts (requestid, lifeowner, kind, self, "
           "importance, payload) VALUES ('%s', '%s', '%s', %d, %d, X'')",
           escapedid, escapedowner, escapedkind, self ? 1 : 0, importance);
  if(mysql_query(v->conn, sql) != 0)
  {
    free(plain);
    if(mysql_errno(v->conn) == 1062)
    {
      return MEMORY_FACTID(v, escapedid);
    }
    E("memory: imported fact insert failed: %s", mysql_error(v->conn));
    return 0;
  }
  long long id = (long long)mysql_insert_id(v->conn);
  if(!MEMORY_WRITEPAYLOAD(v, "facts", id, fact.kind, plain))
  {
    free(plain);
    return 0;
  }
  free(plain);

  char words[MEMORY_MAXWORDS][MEMORY_WORDCAP];
  int wordcount = MEMORY_WORDS(text, words, MEMORY_MAXWORDS);
  for(int i = 0; i < wordcount; i++)
  {
    unsigned char token[32];
    MEMORY_WORDTOKEN(v, words[i], token);
    char *tokenhex = MEMORY_HEXLITERAL(token, 32);
    if(!tokenhex)
    {
      continue;
    }
    char tokensql[256];
    snprintf(tokensql, sizeof(tokensql),
             "INSERT INTO memorytokens (recordtype, recordid, token) "
             "VALUES ('fact', %lld, %s)",
             id, tokenhex);
    free(tokenhex);
    if(!MEMORY_QUERY(v, tokensql))
    {
      E("memory: imported fact %lld keyword token write failed", id);
    }
  }
  E("memory: imported fact %lld stored (source %lld, certainty %s)",
    id, sourceid, certainty ? certainty : "stated");
  return id;
}

/* Read one record's payload as parsed JSON, for the
   alternatives read-modify-write: the record's own kind
   column supplies the authenticated data, as everywhere.
   NULL (with the reason logged) when the record is
   missing or does not decrypt - such a record is never
   rewritten blind. */
static cJSON *MEMORY_RECORDJSON(MEMORY *v, const char *table, long long id)
{
  char sql[256];
  snprintf(sql, sizeof(sql), "SELECT kind, payload FROM %s WHERE id = %lld",
           table, id);
  if(mysql_query(v->conn, sql) != 0)
  {
    return NULL;
  }
  MYSQL_RES *result = mysql_store_result(v->conn);
  if(!result)
  {
    return NULL;
  }
  MYSQL_ROW row = mysql_fetch_row(result);
  unsigned long *lengths = row ? mysql_fetch_lengths(result) : NULL;
  cJSON *json = NULL;
  char kind[32] = "";
  if(row)
  {
    snprintf(kind, sizeof(kind), "%s", row[0]);
    char aad[160];
    MEMORY_AAD(aad, (int)sizeof(aad), table, id, kind);
    char *plain = MEMORY_DECRYPT(v, aad,
                                 (const unsigned char *)row[1],
                                 (int)lengths[1]);
    if(plain)
    {
      json = cJSON_Parse(plain);
      free(plain);
    }
  }
  mysql_free_result(result);
  if(!json)
  {
    E("memory: %s record %lld does not decrypt; not linking it", table, id);
  }
  return json;
}

/* Add otherid to one record's alternatives array, if it
   is not already there. Read, append, re-encrypt - the
   rest of the payload is carried verbatim. */
static BOOL MEMORY_RECORDLINKONE(MEMORY *v, const char *table,
                                 long long id, long long otherid)
{
  char sql[256];
  snprintf(sql, sizeof(sql), "SELECT kind FROM %s WHERE id = %lld",
           table, id);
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
  char kind[32] = "";
  if(row)
  {
    snprintf(kind, sizeof(kind), "%s", row[0]);
  }
  mysql_free_result(result);
  if(!kind[0])
  {
    return FALSE;
  }
  cJSON *json = MEMORY_RECORDJSON(v, table, id);
  if(!json)
  {
    return FALSE;
  }
  cJSON *alternatives = cJSON_GetObjectItemCaseSensitive(json, "alternatives");
  if(!alternatives)
  {
    alternatives = cJSON_AddArrayToObject(json, "alternatives");
  }
  if(!alternatives)
  {
    cJSON_Delete(json);
    return FALSE;
  }
  int count = cJSON_GetArraySize(alternatives);
  for(int i = 0; i < count; i++)
  {
    cJSON *item = cJSON_GetArrayItem(alternatives, i);
    if(item && cJSON_IsNumber(item) &&
        (long long)item->valuedouble == otherid)
    {
      cJSON_Delete(json);
      return TRUE;
    }
  }
  cJSON_AddItemToArray(alternatives, cJSON_CreateNumber((double)otherid));
  char *plain = cJSON_PrintUnformatted(json);
  cJSON_Delete(json);
  if(!plain)
  {
    return FALSE;
  }
  BOOL ok = MEMORY_WRITEPAYLOAD(v, table, id, kind, plain);
  free(plain);
  return ok;
}

static BOOL MEMORY_LINKALTERNATIVES(MEMORY *v, const char *table,
                                    long long firstid, long long secondid)
{
  if(!v || firstid <= 0 || secondid <= 0 || firstid == secondid)
  {
    return FALSE;
  }
  BOOL ok = MEMORY_RECORDLINKONE(v, table, firstid, secondid);
  ok = MEMORY_RECORDLINKONE(v, table, secondid, firstid) && ok;
  if(ok)
  {
    E("memory: %s records %lld and %lld kept as contradiction "
      "alternatives (neither merged, neither resolved)",
      table, firstid, secondid);
  }
  return ok;
}

BOOL MEMORY_EXPERIENCELINKALTERNATIVES(MEMORY *v, long long firstid,
                                       long long secondid)
{
  return MEMORY_LINKALTERNATIVES(v, "experiences", firstid, secondid);
}

BOOL MEMORY_FACTLINKALTERNATIVES(MEMORY *v, long long firstid,
                                 long long secondid)
{
  return MEMORY_LINKALTERNATIVES(v, "facts", firstid, secondid);
}

int MEMORY_IMPORTINDEXLOAD(MEMORY *v, const char *table,
                           MEMORYIMPORTREF *out, int cap)
{
  if(!v || !table || !out || cap <= 0)
  {
    return -1;
  }
  if(strcmp(table, "experiences") != 0 && strcmp(table, "facts") != 0)
  {
    return -1;
  }
  char sql[512];
  snprintf(sql, sizeof(sql),
           "SELECT id, kind, payload FROM %s WHERE lifeowner = 'original' "
           "ORDER BY id", table);
  if(mysql_query(v->conn, sql) != 0)
  {
    E("memory: import index read failed: %s", mysql_error(v->conn));
    return -1;
  }
  MYSQL_RES *result = mysql_store_result(v->conn);
  if(!result)
  {
    return -1;
  }
  int count = 0;
  MYSQL_ROW row;
  while((row = mysql_fetch_row(result)) != NULL)
  {
    long long id = strtoll(row[0], NULL, 10);
    unsigned long *lengths = mysql_fetch_lengths(result);
    char aad[160];
    MEMORY_AAD(aad, (int)sizeof(aad), table, id, row[1]);
    char *plain = MEMORY_DECRYPT(v, aad,
                                 (const unsigned char *)row[2],
                                 (int)lengths[2]);
    if(!plain)
    {
      E("memory: %s record %lld payload failed its tag check", table, id);
      mysql_free_result(result);
      return -1;
    }
    cJSON *json = cJSON_Parse(plain);
    free(plain);
    if(!json)
    {
      continue;
    }
    cJSON *fingerprint = cJSON_GetObjectItemCaseSensitive(json, "fingerprint");
    if(fingerprint && cJSON_IsString(fingerprint) &&
        fingerprint->valuestring[0] && count < cap)
    {
      MEMORYIMPORTREF *ref = &out[count];
      memset(ref, 0, sizeof(*ref));
      ref->id = id;
      snprintf(ref->fingerprint, sizeof(ref->fingerprint), "%s",
               fingerprint->valuestring);
      cJSON *text = cJSON_GetObjectItemCaseSensitive(json, "text");
      if(text && cJSON_IsString(text))
      {
        snprintf(ref->text, sizeof(ref->text), "%s", text->valuestring);
      }
      count++;
    }
    cJSON_Delete(json);
  }
  mysql_free_result(result);
  return count;
}

long long MEMORY_PERSONSEEDIMPORT(MEMORY *v, const char *name,
                                  const char *originalkind,
                                  const char *originalcloseness,
                                  int originalsignificance,
                                  const char *knows, long long sourceid,
                                  BOOL *created)
{
  if(created)
  {
    *created = FALSE;
  }
  if(!v || !name || !name[0])
  {
    return 0;
  }
  if(originalsignificance < 0)
  {
    originalsignificance = 0;
  }
  if(originalsignificance > 100)
  {
    originalsignificance = 100;
  }

  long long existing = MEMORY_PERSONID(v, name);
  if(existing > 0)
  {
    /* Not seeded twice: a still-empty original side is
       filled (a fuller biography re-imported), a standing
       already given is left exactly as it stands. */
    char sql[256];
    snprintf(sql, sizeof(sql),
             "SELECT IFNULL(originalkind, '') FROM persons WHERE id = %lld",
             existing);
    if(mysql_query(v->conn, sql) == 0)
    {
      MYSQL_RES *result = mysql_store_result(v->conn);
      if(result)
      {
        MYSQL_ROW row = mysql_fetch_row(result);
        if(row && !row[0][0])
        {
          char escapedkind[64];
          char escapedtier[64];
          MEMORY_ESCAPE(v, escapedkind,
                        originalkind ? originalkind : "acquaintance");
          MEMORY_ESCAPE(v, escapedtier,
                        originalcloseness ? originalcloseness : "metonce");
          snprintf(sql, sizeof(sql),
                   "UPDATE persons SET originalkind = '%s', "
                   "originalcloseness = '%s', originalsignificance = %d "
                   "WHERE id = %lld",
                   escapedkind, escapedtier, originalsignificance,
                   existing);
          MEMORY_QUERY(v, sql);
          E("memory: person %lld: the inherited standing was filled in "
            "by a later import", existing);
        }
        mysql_free_result(result);
      }
    }
    return existing;
  }

  char escapedkind[64];
  char escapedtier[64];
  MEMORY_ESCAPE(v, escapedkind, originalkind ? originalkind : "acquaintance");
  MEMORY_ESCAPE(v, escapedtier,
                originalcloseness ? originalcloseness : "metonce");
  char sql[512];
  snprintf(sql, sizeof(sql),
           "INSERT INTO persons (originalkind, originalcloseness, "
           "originalsignificance, clonekind, clonecloseness, "
           "clonesignificance, payload) VALUES ('%s', '%s', %d, '%s', "
           "'%s', %d, X'')",
           escapedkind, escapedtier, originalsignificance,
           escapedkind, escapedtier, originalsignificance);
  if(mysql_query(v->conn, sql) != 0)
  {
    E("memory: person seed insert failed: %s", mysql_error(v->conn));
    return 0;
  }
  long long id = (long long)mysql_insert_id(v->conn);

  /* The name's lookup token, as PERSONTOUCH writes it:
     the seeded model is found by the same blind index
     as any other person. */
  unsigned char token[32];
  MEMORY_PERSONTOKEN(v, name, token);
  char *tokenhex = MEMORY_HEXLITERAL(token, 32);
  if(tokenhex)
  {
    char tokensql[256];
    snprintf(tokensql, sizeof(tokensql),
             "INSERT INTO memorytokens (recordtype, recordid, token) "
             "VALUES ('person', %lld, %s)",
             id, tokenhex);
    free(tokenhex);
    if(!MEMORY_QUERY(v, tokensql))
    {
      E("memory: seeded person %lld lookup token write failed", id);
    }
  }

  char now[32];
  MEMORY_NOWUTC(now, (int)sizeof(now));
  char today[16];
  snprintf(today, sizeof(today), "%.10s", now);
  char standing[96];
  snprintf(standing, sizeof(standing), "%s/%s/%d",
           originalkind ? originalkind : "acquaintance",
           originalcloseness ? originalcloseness : "metonce",
           originalsignificance);
  char reason[192];
  snprintf(reason, sizeof(reason),
           "from the biography (source %lld)", sourceid);
  cJSON *payload = cJSON_CreateObject();
  if(!payload)
  {
    return 0;
  }
  cJSON_AddStringToObject(payload, "name", name);
  cJSON_AddStringToObject(payload, "firstseen", now);
  cJSON_AddStringToObject(payload, "lastseen", now);
  cJSON_AddBoolToObject(payload, "inherited", TRUE);
  cJSON_AddStringToObject(payload, "knows", knows ? knows : "");
  cJSON_AddStringToObject(payload, "cares", "");
  cJSON_AddStringToObject(payload, "lastmeetings", "");
  cJSON_AddStringToObject(payload, "pending", "");
  cJSON_AddNumberToObject(payload, "warmepisodes", 0);
  cJSON_AddNumberToObject(payload, "episodes", 0);
  cJSON_AddNumberToObject(payload, "promotedwarm", 0);
  cJSON_AddNumberToObject(payload, "lastepisodeid", 0);
  cJSON_AddStringToObject(payload, "lastdrift", "");
  cJSON_AddNumberToObject(payload, "lastdriftnight", 0);
  /* The circle history opens with both standings: the
     original's, as the biography gives it, and the
     clone's, opening at the same values - the starting
     chapter of decision 13, recorded as an opening,
     not as something the clone earned or chose. */
  cJSON *history = cJSON_AddArrayToObject(payload, "circlehistory");
  if(history)
  {
    cJSON *given = cJSON_CreateObject();
    if(given)
    {
      cJSON_AddStringToObject(given, "life", "original");
      cJSON_AddStringToObject(given, "field", "standing");
      cJSON_AddStringToObject(given, "old", "");
      cJSON_AddStringToObject(given, "new", standing);
      cJSON_AddStringToObject(given, "when", today);
      cJSON_AddNumberToObject(given, "experienceid", 0);
      cJSON_AddStringToObject(given, "reason", reason);
      cJSON_AddItemToArray(history, given);
    }
    cJSON *opening = cJSON_CreateObject();
    if(opening)
    {
      cJSON_AddStringToObject(opening, "life", "clone");
      cJSON_AddStringToObject(opening, "field", "standing");
      cJSON_AddStringToObject(opening, "old", "");
      cJSON_AddStringToObject(opening, "new", standing);
      cJSON_AddStringToObject(opening, "when", today);
      cJSON_AddNumberToObject(opening, "experienceid", 0);
      cJSON_AddStringToObject(opening, "reason",
                              "the starting chapter: the clone's own "
                              "standing opens at the inherited one "
                              "(decision 13)");
      cJSON_AddItemToArray(history, opening);
    }
  }
  char *plain = cJSON_PrintUnformatted(payload);
  cJSON_Delete(payload);
  if(!plain)
  {
    return 0;
  }
  if(!MEMORY_WRITEPAYLOAD(v, "persons", id, "", plain))
  {
    free(plain);
    return 0;
  }
  free(plain);
  if(created)
  {
    *created = TRUE;
  }
  E("memory: person %lld seeded from the biography: the inherited "
    "standing, and the clone's own opening at the same values "
    "(decision 13)", id);
  return id;
}
