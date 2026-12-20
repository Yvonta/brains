#include <curl/curl.h>

#include "config.h"
#include "brain.h"
#include "axonclient.h"

static BOOL loop = TRUE;
static BRAIN *brain = NULL;

int logfun(char *msg)
{
  struct timespec ts;

  clock_gettime(CLOCK_REALTIME, &ts);

  struct tm *tminfo = localtime(&ts.tv_sec);

  char timebuf[32];
  strftime(timebuf, sizeof(timebuf), "[%Y-%m-%d %H:%M:%S", tminfo);

  int subsec = (int)(ts.tv_nsec / 100000);

  printf("%s:%04d] ", timebuf, subsec);
  printf("%s\n", msg);
  fflush(stdout);
  return 0;
}

static void siginthandler(int sig)
{
  (void)sig;
  loop = FALSE;
}

static const char *MAIN_CONFIGPATH(int argc, char **argv)
{
  for(int i = 1; i + 1 < argc; i++)
  {
    if(strcmp(argv[i], "--config") == 0)
    {
      return argv[i + 1];
    }
  }
  const char *envpath = getenv("BRAINS_CONFIG");
  if(envpath && envpath[0])
  {
    return envpath;
  }
  return "brains.conf";
}

int main(int argc, char **argv)
{
  LOG_CREATE(FALSE, FALSE, FALSE, logfun);

  /* Once, before any thread exists (the cortex module's
     chats run on a worker thread) - the same place Axon
     initialises it. */
  curl_global_init(CURL_GLOBAL_DEFAULT);

  CONFIG *config = CONFIG_CREATE(MAIN_CONFIGPATH(argc, argv));

  /* Empty credentials mean do not connect (the same rule
     Aura uses); Axon refuses credentials under 8 characters
     anyway, so fail here with a clear message instead. The
     credential values themselves are never logged. */
  if(strlen(config->apikey) < 8 || strlen(config->userid) < 8)
  {
    E("ERROR: apikey and userid must be set in brains.conf (or BRAINS_APIKEY / BRAINS_USERID)!");
    CONFIG_DESTROY(config);
    LOG_DESTROY();
    return 1;
  }

  brain = BRAIN_CREATE(config);
  if(!brain)
  {
    E("ERROR: Creating brain failed!");
    CONFIG_DESTROY(config);
    LOG_DESTROY();
    return 1;
  }

  // Vang Ctrl+C af
  signal(SIGINT, siginthandler);
  signal(SIGTERM, siginthandler);

  E("Brains started, connecting to %s", config->axonurl);

  while(loop && !BRAIN_FAILED(brain))
  {
    AXONCLIENT_TICK(brain->client, 10);
    BRAIN_TICK(brain);
  }

  int exitcode = BRAIN_FAILED(brain) ? 1 : 0;

  /* Clean shutdown: bye first, then pump the connection
     briefly so the bye is really written out before the
     context goes away. */
  BRAIN_STOP(brain);
  for(int i = 0; i < 50 && !AXONCLIENT_FLUSHED(brain->client); i++)
  {
    AXONCLIENT_TICK(brain->client, 10);
  }

  BRAIN_DESTROY(brain);
  brain = NULL;

  CONFIG_DESTROY(config);

  LOG_DESTROY();
  return exitcode;
}
