#include "axonclient.h"

static AXONCLIENT *axonclienttick = NULL;

/* A periodic scheduled event (sul) keeps lws_service waking
   on a steady cadence even while the connection is idle: with
   this libwebsockets build the service poll otherwise sleeps
   until the next socket event, which would stall the brain's
   timers (final-text grace, settle) behind Axon traffic. The
   callback only re-arms itself; all real work stays in the
   main loop. The same fix Axon's server carries. */
static void AXONCLIENT_TICKSUL(lws_sorted_usec_list_t *sul)
{
  (void)sul;
  AXONCLIENT *v = axonclienttick;
  if(v && v->context)
  {
    lws_sul_schedule(v->context, 0, &v->sul, AXONCLIENT_TICKSUL, 50000);
  }
}

/* One queued outbound package, with the LWS_PRE headroom
   libwebsockets needs in front of the bytes it writes. */
typedef struct axonclientout {
    struct axonclientout *next;
    int len;
    unsigned char buffer[LWS_PRE + sizeof(BUSPACKAGE)];
} AXONCLIENTOUT;

static void AXONCLIENT_OUTCLEAR(AXONCLIENT *v)
{
  AXONCLIENTOUT *out = (AXONCLIENTOUT *)v->outhead;
  while(out)
  {
    AXONCLIENTOUT *next = out->next;
    free(out);
    out = next;
  }
  v->outhead = NULL;
  v->outtail = NULL;
}

static int AXONCLIENT_CALLBACK(struct lws *wsi, enum lws_callback_reasons reason,
                               void *user, void *in, size_t len)
{
  AXONCLIENT *v = (AXONCLIENT *)user;
  if(!v)
  {
    return 0;
  }

  switch(reason)
  {
    case LWS_CALLBACK_CLIENT_ESTABLISHED:
    {
      v->connected = TRUE;
      v->recvbytes = 0;
      if(v->onestablished)
      {
        v->onestablished(v->owner);
      }
      if(v->outhead)
      {
        lws_callback_on_writable(wsi);
      }
      break;
    }

    case LWS_CALLBACK_CLIENT_WRITEABLE:
    {
      while(v->outhead)
      {
        AXONCLIENTOUT *out = (AXONCLIENTOUT *)v->outhead;
        int written = lws_write(wsi, out->buffer + LWS_PRE, (size_t)out->len, LWS_WRITE_BINARY);
        if(written < 0)
        {
          return -1;
        }
        v->outhead = out->next;
        if(!v->outhead)
        {
          v->outtail = NULL;
        }
        free(out);
      }
      break;
    }

    case LWS_CALLBACK_CLIENT_RECEIVE:
    {
      /* Axon sends whole buspackages, but a WebSocket message
         may still arrive in fragments: accumulate bytes until
         one full package is present, then dispatch it. */
      const uint8_t *data = (const uint8_t *)in;
      size_t offset = 0;
      while(offset < len)
      {
        size_t space = sizeof(BUSPACKAGE) - (size_t)v->recvbytes;
        size_t take = len - offset;
        if(take > space)
        {
          take = space;
        }
        memcpy(v->recvbuffer + v->recvbytes, data + offset, take);
        v->recvbytes += (int)take;
        offset += take;

        if(v->recvbytes == (int)sizeof(BUSPACKAGE))
        {
          BUSPACKAGE *bp = (BUSPACKAGE *)v->recvbuffer;
          if(BUSPACKAGE_TEST(bp))
          {
            if(v->onpackage)
            {
              v->onpackage(v->owner, bp);
            }
            v->recvbytes = 0;
          }
          else
          {
            /* Resync: drop bytes until the fixed marker leads
               the buffer again (same approach as Axon's
               server receive path). */
            int found = -1;
            for(size_t off = 1; off + sizeof(uint32_t) <= sizeof(BUSPACKAGE); off++)
            {
              uint32_t marker;
              memcpy(&marker, v->recvbuffer + off, sizeof(marker));
              if(marker == BUSPACKAGE_FIXED)
              {
                found = (int)off;
                break;
              }
            }
            if(found > 0)
            {
              size_t keep = sizeof(BUSPACKAGE) - (size_t)found;
              memmove(v->recvbuffer, v->recvbuffer + found, keep);
              v->recvbytes = (int)keep;
            }
            else
            {
              v->recvbytes = 0;
            }
          }
        }
      }
      break;
    }

    case LWS_CALLBACK_CLIENT_CONNECTION_ERROR:
    case LWS_CALLBACK_CLIENT_CLOSED:
    {
      v->wsi = NULL;
      v->connected = FALSE;
      AXONCLIENT_OUTCLEAR(v);
      if(!v->disconnectreported)
      {
        v->disconnectreported = TRUE;
        if(v->ondisconnect)
        {
          v->ondisconnect(v->owner);
        }
      }
      break;
    }

    default:
      break;
  }
  return 0;
}

static const struct lws_protocols AXONCLIENT_PROTOCOLS[] = {
  {"persona-protocol", AXONCLIENT_CALLBACK, 0, sizeof(BUSPACKAGE), 0, NULL, 0},
  {NULL, NULL, 0, 0, 0, NULL, 0}
};

/* Split an endpoint URL (ws://host[:port][/path] or wss://...)
   into the pieces a WebSocket client connect needs. */
static BOOL AXONCLIENT_TARGET(const char *url, char *host, int hostsize,
                              int *port, BOOL *usessl, char *path, int pathsize)
{
  const char *p = url;
  *usessl = FALSE;
  if(strncmp(p, "ws://", 5) == 0)
  {
    p += 5;
  }
  else if(strncmp(p, "wss://", 6) == 0)
  {
    p += 6;
    *usessl = TRUE;
  }
  else
  {
    return FALSE;
  }

  const char *slash = strchr(p, '/');
  const char *colon = strchr(p, ':');
  size_t hostlen;
  if(colon && (!slash || colon < slash))
  {
    hostlen = (size_t)(colon - p);
    *port = atoi(colon + 1);
  }
  else
  {
    hostlen = slash ? (size_t)(slash - p) : strlen(p);
    *port = *usessl ? 443 : 80;
  }
  if(hostlen == 0 || hostlen >= (size_t)hostsize)
  {
    return FALSE;
  }
  memcpy(host, p, hostlen);
  host[hostlen] = '\0';

  if(slash)
  {
    snprintf(path, (size_t)pathsize, "%s", slash);
  }
  else
  {
    snprintf(path, (size_t)pathsize, "/");
  }
  return TRUE;
}

AXONCLIENT *AXONCLIENT_CREATE(const char *url, void *owner,
    void (*onpackage)(void *owner, BUSPACKAGE *bp),
    void (*onestablished)(void *owner),
    void (*ondisconnect)(void *owner))
{
  char host[256];
  char path[512];
  int port = 80;
  BOOL usessl = FALSE;
  if(!url || !AXONCLIENT_TARGET(url, host, (int)sizeof(host), &port, &usessl, path, (int)sizeof(path)))
  {
    E("axonclient: bad axon url");
    return NULL;
  }

  AXONCLIENT *v = malloc(sizeof(AXONCLIENT));
  if(!v)
  {
    return NULL;
  }
  memset(v, 0, sizeof(AXONCLIENT));
  v->owner = owner;
  v->onpackage = onpackage;
  v->onestablished = onestablished;
  v->ondisconnect = ondisconnect;

  struct lws_context_creation_info info;
  memset(&info, 0, sizeof(info));
  info.port = CONTEXT_PORT_NO_LISTEN;
  info.protocols = AXONCLIENT_PROTOCOLS;
  info.gid = -1;
  info.uid = -1;
  /* Never proxy the Axon connection: Axon is a local or LAN
     service, and an http_proxy setting in the environment
     would hijack the connect (the same fix Axon's Cortex
     stream client carries). */
  info.http_proxy_address = "";
  v->context = lws_create_context(&info);
  if(!v->context)
  {
    E("axonclient: could not create libwebsockets context");
    free(v);
    return NULL;
  }
  axonclienttick = v;
  lws_sul_schedule(v->context, 0, &v->sul, AXONCLIENT_TICKSUL, 50000);

  struct lws_client_connect_info connectinfo;
  memset(&connectinfo, 0, sizeof(connectinfo));
  connectinfo.context = v->context;
  connectinfo.address = host;
  connectinfo.port = port;
  connectinfo.path = path;
  connectinfo.host = host;
  connectinfo.origin = host;
  connectinfo.protocol = AXONCLIENT_PROTOCOLS[0].name;
  connectinfo.userdata = v;
  if(usessl)
  {
    connectinfo.ssl_connection = LCCSCF_USE_SSL;
  }
  v->wsi = lws_client_connect_via_info(&connectinfo);
  if(!v->wsi)
  {
    E("axonclient: could not start connect to %s:%d", host, port);
    lws_context_destroy(v->context);
    free(v);
    return NULL;
  }
  return v;
}

void AXONCLIENT_DESTROY(AXONCLIENT *v)
{
  if(!v)
  {
    return;
  }
  if(axonclienttick == v)
  {
    axonclienttick = NULL;
  }
  if(v->context)
  {
    lws_context_destroy(v->context);
  }
  AXONCLIENT_OUTCLEAR(v);
  free(v);
}

void AXONCLIENT_TICK(AXONCLIENT *v, int timeoutms)
{
  if(!v || !v->context)
  {
    return;
  }
  lws_service(v->context, timeoutms);
}

BOOL AXONCLIENT_SEND(AXONCLIENT *v, BUSPACKAGE *bp)
{
  if(!v || !bp)
  {
    return FALSE;
  }
  AXONCLIENTOUT *out = malloc(sizeof(AXONCLIENTOUT));
  if(!out)
  {
    return FALSE;
  }
  out->next = NULL;
  out->len = (int)sizeof(BUSPACKAGE);
  memcpy(out->buffer + LWS_PRE, bp, sizeof(BUSPACKAGE));

  if(v->outtail)
  {
    ((AXONCLIENTOUT *)v->outtail)->next = out;
  }
  else
  {
    v->outhead = out;
  }
  v->outtail = out;

  if(v->wsi && v->connected)
  {
    lws_callback_on_writable(v->wsi);
  }
  return TRUE;
}

BOOL AXONCLIENT_CONNECTED(AXONCLIENT *v)
{
  if(!v)
  {
    return FALSE;
  }
  return v->connected;
}

BOOL AXONCLIENT_FLUSHED(AXONCLIENT *v)
{
  if(!v)
  {
    return TRUE;
  }
  return v->outhead == NULL;
}
