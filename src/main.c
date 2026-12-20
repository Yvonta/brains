#include <curl/curl.h>

#include "config.h"
#include "brain.h"
#include "axonclient.h"
#include "biography.h"
#include "cortex.h"
#include "memory.h"
#include "yvontaapi.h"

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

/* The biography file of the --import-biography mode, or
   NULL for the normal run. */
static const char *MAIN_IMPORTPATH(int argc, char **argv)
{
  for(int i = 1; i + 1 < argc; i++)
  {
    if(strcmp(argv[i], "--import-biography") == 0)
    {
      return argv[i + 1];
    }
  }
  return NULL;
}

/* V2 layer 8: the biography import mode - a local,
   maintainer-operated one-shot, run at the clone's
   creation (importing is how a clone is made, design v2
   section 4.7). It resolves the clone through the API
   like the normal startup does, opens the clone's
   memory under the configured memorykey (the canary
   gates everything: a wrong key imports nothing), and
   runs the import pipeline. There is deliberately NO
   export mode beside it: exporting a biography is the
   clone's own decision alone (decision 12), reachable
   only through his own think loop's review. */
static int MAIN_RUNIMPORT(CONFIG *config, const char *path)
{
  YVONTAAPI *api = YVONTAAPI_CREATE(config->apibaseurl, config->apikey,
                                    config->userid);
  if(!api)
  {
    E("biography import: the api client could not be created");
    return 1;
  }
  YVONTAAPICLONE clone;
  char message[256];
  if(!YVONTAAPI_CLONEGET(api, &clone, message, (int)sizeof(message)))
  {
    E("biography import: the clone record could not be resolved "
      "through the api (%s) - check apibaseurl, apikey and userid",
      message);
    YVONTAAPI_DESTROY(api);
    return 1;
  }
  E("biography import: clone %lld ('%s') resolved through the api",
    clone.id, clone.name);

  MEMORY *memory = MEMORY_CREATE(config->memoryhost, config->memoryport,
                                 config->memoryuser,
                                 config->memorypassword,
                                 config->memorykey, clone.id);
  if(!memory)
  {
    E("biography import: the clone memory could not be opened - "
      "check the memory settings in the config");
    YVONTAAPI_DESTROY(api);
    return 1;
  }
  if(!MEMORY_CANARY(memory))
  {
    E("biography import: the memory canary failed - a wrong "
      "memorykey or a damaged memory; nothing was imported");
    MEMORY_DESTROY(memory);
    YVONTAAPI_DESTROY(api);
    return 1;
  }

  /* The parse pass runs on the think model (decision 6:
     the same model thinks and parses), through Cortex
     when one is configured; without one the source is
     stored and the parse deferred, which the import
     reports plainly. Metering is NULL: this is operator
     work at creation time, not the clone's thinking. */
  CORTEX *cortex = NULL;
  if(config->cortexbaseurl[0])
  {
    const char *model = config->thinkmodel[0] ? config->thinkmodel
                                              : config->llmmodel;
    cortex = CORTEX_CREATE(config->cortexbaseurl, config->cortexapikey,
                           model);
  }
  BIOGRAPHY *biography = BIOGRAPHY_CREATE(memory, cortex, NULL,
                                          config->llmroute,
                                          config->biographypath,
                                          clone.name);
  if(!biography)
  {
    E("biography import: the biography module could not be created");
    CORTEX_DESTROY(cortex);
    MEMORY_DESTROY(memory);
    YVONTAAPI_DESTROY(api);
    return 1;
  }
  BIOGRAPHYIMPORTRESULT result;
  int status = BIOGRAPHY_IMPORTFILE(biography, path, &result);
  int exitcode = status == 0 ? 0 : 1;
  if(status == 0 && result.deferred)
  {
    E("biography import: the source stands stored (sources %lld, "
      "version %d) with its parse deferred - run the import again "
      "with a model configured to complete it",
      result.sourceid, result.version);
  }
  BIOGRAPHY_DESTROY(biography);
  CORTEX_DESTROY(cortex);
  MEMORY_DESTROY(memory);
  YVONTAAPI_DESTROY(api);
  return exitcode;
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

  /* The one-shot biography import mode (v2 layer 8):
     with --import-biography the binary imports and
     exits; it never connects to Axon. */
  const char *importpath = MAIN_IMPORTPATH(argc, argv);
  if(importpath)
  {
    int exitcode = MAIN_RUNIMPORT(config, importpath);
    CONFIG_DESTROY(config);
    LOG_DESTROY();
    return exitcode;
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
