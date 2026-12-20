#include "metering.h"

#include <openssl/rand.h>

#define METERING_BALANCEPERIOD 60.0
#define METERING_BACKOFFFIRST 5.0
#define METERING_BACKOFFMAX 300.0

static double METERING_NOW()
{
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (double)ts.tv_sec + (double)ts.tv_nsec / 1000000000.0;
}

void METERING_NEWREQUESTID(const char *prefix, long long cloneid,
                           char *out, int outsize)
{
  static unsigned long sequence = 0;
  unsigned long next = __sync_add_and_fetch(&sequence, 1);
  unsigned char random[4];
  char randomhex[9] = "00000000";
  if(RAND_bytes(random, (int)sizeof(random)) == 1)
  {
    snprintf(randomhex, sizeof(randomhex), "%02x%02x%02x%02x",
             random[0], random[1], random[2], random[3]);
  }
  snprintf(out, (size_t)outsize, "%s-%lld-%lld-%lu-%s",
           prefix ? prefix : "llm", cloneid, (long long)time(NULL), next, randomhex);
}

/* One outbox sweep: send the pending reports oldest first
   until one fails. An acknowledged report (recorded now,
   or already recorded earlier - the API's duplicate
   answer) is deleted; a failure arms the backoff and ends
   the sweep. Runs on the sender thread only. */
static void METERING_SWEEP(METERING *v)
{
  for(;;)
  {
    MEMORYOUTBOX row;
    if(!MEMORY_OUTBOXNEXT(v->memory, &row))
    {
      return;
    }
    BOOL duplicate = FALSE;
    char message[256];
    if(!YVONTAAPI_USAGEREPORT(v->api, row.requestid, row.stage, row.route, row.units,
                              v->cloneid, &duplicate, message, (int)sizeof(message)))
    {
      double backoff;
      pthread_mutex_lock(&v->lock);
      backoff = v->backoff;
      v->nextattempt = METERING_NOW() + backoff;
      v->backoff = backoff * 2.0;
      if(v->backoff > METERING_BACKOFFMAX)
      {
        v->backoff = METERING_BACKOFFMAX;
      }
      pthread_mutex_unlock(&v->lock);
      E("metering: usage report %s not acknowledged (%s); retry in %d s",
        row.requestid, message, (int)backoff);
      return;
    }
    MEMORY_OUTBOXDELETE(v->memory, row.id);
    pthread_mutex_lock(&v->lock);
    v->backoff = METERING_BACKOFFFIRST;
    v->nextattempt = 0;
    pthread_mutex_unlock(&v->lock);
    E("metering: usage report %s acknowledged by the api%s",
      row.requestid, duplicate ? " (already recorded; no second debit)" : "");
  }
}

static void *METERING_THREAD(void *arg)
{
  METERING *v = (METERING *)arg;

  for(;;)
  {
    pthread_mutex_lock(&v->lock);
    if(v->stop)
    {
      pthread_mutex_unlock(&v->lock);
      break;
    }
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += 1;
    pthread_cond_timedwait(&v->cond, &v->lock, &ts);
    BOOL stop = v->stop;
    pthread_mutex_unlock(&v->lock);
    if(stop)
    {
      break;
    }

    double now = METERING_NOW();

    /* The periodic balance recheck (design section 11.4:
       at start, and periodically in long sessions - never
       on the latency path). */
    if(now - v->lastbalancecheck >= METERING_BALANCEPERIOD)
    {
      v->lastbalancecheck = now;
      long long balance = 0;
      char message[256];
      if(YVONTAAPI_BALANCE(v->api, &balance, message, (int)sizeof(message)))
      {
        pthread_mutex_lock(&v->lock);
        BOOL changed = !v->balanceknown || v->balance != balance;
        v->balance = balance;
        v->balanceknown = TRUE;
        pthread_mutex_unlock(&v->lock);
        if(changed)
        {
          E("metering: balance recheck: %lld credits", balance);
        }
      }
    }

    pthread_mutex_lock(&v->lock);
    BOOL due = v->nextattempt == 0 || now >= v->nextattempt;
    pthread_mutex_unlock(&v->lock);
    if(due)
    {
      METERING_SWEEP(v);
    }
  }
  return NULL;
}

METERING *METERING_CREATE(MEMORY *memory, YVONTAAPI *api, long long cloneid,
                          long long initialbalance, BOOL initialknown)
{
  if(!memory || !api)
  {
    return NULL;
  }
  METERING *v = (METERING *)calloc(1, sizeof(METERING));
  if(!v)
  {
    return NULL;
  }
  v->memory = memory;
  v->api = api;
  v->cloneid = cloneid;
  v->balance = initialbalance;
  v->balanceknown = initialknown;
  v->lastbalancecheck = METERING_NOW();
  if(!initialknown)
  {
    /* No starting value: the first recheck is due at once,
       not after a full period. */
    v->lastbalancecheck -= METERING_BALANCEPERIOD;
  }
  v->backoff = METERING_BACKOFFFIRST;
  v->nextattempt = 0; /* drain any leftover reports at once */
  pthread_mutex_init(&v->lock, NULL);
  pthread_cond_init(&v->cond, NULL);
  if(pthread_create(&v->thread, NULL, METERING_THREAD, v) != 0)
  {
    pthread_mutex_destroy(&v->lock);
    pthread_cond_destroy(&v->cond);
    free(v);
    return NULL;
  }
  v->threadrunning = TRUE;
  return v;
}

void METERING_DESTROY(METERING *v)
{
  if(!v)
  {
    return;
  }
  if(v->threadrunning)
  {
    pthread_mutex_lock(&v->lock);
    v->stop = TRUE;
    pthread_cond_signal(&v->cond);
    pthread_mutex_unlock(&v->lock);
    pthread_join(v->thread, NULL);
    v->threadrunning = FALSE;
  }
  pthread_mutex_destroy(&v->lock);
  pthread_cond_destroy(&v->cond);
  free(v);
}

BOOL METERING_REPORT(METERING *v, MEMORY *memory, const char *stage, const char *prefix,
                     const char *route, long long units,
                     char *requestidout, int requestidoutsize)
{
  if(!v || !memory || !stage || !route || units <= 0)
  {
    return FALSE;
  }
  char requestid[65];
  METERING_NEWREQUESTID(prefix, v->cloneid, requestid, (int)sizeof(requestid));

  /* reportedat in local time, the stamp the API checks its
     24-hour window against - the same convention as the
     report call itself. */
  char reportedat[32];
  time_t now = time(NULL);
  struct tm tminfo;
  localtime_r(&now, &tminfo);
  strftime(reportedat, sizeof(reportedat), "%Y-%m-%d %H:%M:%S", &tminfo);

  if(!MEMORY_OUTBOXADD(memory, requestid, stage, route, units, reportedat))
  {
    E("metering: could not persist usage report %s in the outbox", requestid);
    return FALSE;
  }
  if(requestidout)
  {
    snprintf(requestidout, (size_t)requestidoutsize, "%s", requestid);
  }
  pthread_mutex_lock(&v->lock);
  if(v->nextattempt == 0 || v->nextattempt > METERING_NOW())
  {
    v->nextattempt = 0; /* a fresh report is attempted at once */
  }
  pthread_cond_signal(&v->cond);
  pthread_mutex_unlock(&v->lock);
  return TRUE;
}

BOOL METERING_BALANCE(METERING *v, long long *balance)
{
  if(!v || !balance)
  {
    return FALSE;
  }
  pthread_mutex_lock(&v->lock);
  BOOL known = v->balanceknown;
  if(known)
  {
    *balance = v->balance;
  }
  pthread_mutex_unlock(&v->lock);
  return known;
}
