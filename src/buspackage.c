#include "buspackage.h"

BOOL BUSPACKAGE_TEST(BUSPACKAGE *bp)
{
  if(!bp)
  {
    return FALSE;
  }

  if (bp->fixed == BUSPACKAGE_FIXED)
  {
    return TRUE;
  }

  return FALSE;
}

BUSPACKAGE *BUSPACKAGE_CREATE()
{
  BUSPACKAGE *v = malloc(sizeof(BUSPACKAGE));
  if(!v)
  {
    return NULL;
  }
  memset(v, 0, sizeof(BUSPACKAGE));
  v->fixed = BUSPACKAGE_FIXED;
  v->version = BUSPACKAGE_VERSION;
  return v;
}

void BUSPACKAGE_DESTROY(BUSPACKAGE *v)
{
  if(v)
  {
    free(v);
  }
}

void BUSPACKAGE_INIT(BUSPACKAGE *v, uint16_t type, uint32_t serial, const void *payload, uint32_t payloadlen)
{
  if(!v)
  {
    return;
  }

  memset(v, 0, sizeof(BUSPACKAGE));
  v->fixed = BUSPACKAGE_FIXED;
  v->version = BUSPACKAGE_VERSION;
  v->type = type;
  v->serial = serial;

  if(payload && payloadlen > 0)
  {
    if(payloadlen > BUSPACKAGE_MAXPAYLOAD)
    {
      payloadlen = BUSPACKAGE_MAXPAYLOAD;
    }
    memcpy(v->payload, payload, payloadlen);
    v->payloadlen = payloadlen;
  }
}

/* Control payloads (types 7 and up) are JSON objects: bounded,
   no NUL bytes inside, first byte an opening brace. */
static BOOL BUSPACKAGE_JSONOK(BUSPACKAGE *bp)
{
  if(bp->payloadlen == 0 || bp->payloadlen > BUSPACKAGE_MAXPAYLOAD)
  {
    return FALSE;
  }
  if(bp->payload[0] != '{')
  {
    return FALSE;
  }
  if(memchr(bp->payload, '\0', bp->payloadlen) != NULL)
  {
    return FALSE;
  }
  return TRUE;
}

BOOL BUSPACKAGE_VALIDATE(BUSPACKAGE *bp)
{
  if(!bp)
  {
    return FALSE;
  }

  if(bp->fixed != BUSPACKAGE_FIXED)
  {
    return FALSE;
  }

  /* Accept the current and the previous protocol version. */
  if(bp->version > BUSPACKAGE_VERSION)
  {
    return FALSE;
  }

  if(bp->payloadlen > BUSPACKAGE_MAXPAYLOAD)
  {
    return FALSE;
  }

  switch(bp->type)
  {
    case BUSPACKAGEMT_CHAT:
      /* Server -> client chat always carries the speaker
         header; the text after it may be any bytes without
         NUL (the brain bounds and copies it before use). */
      if(bp->payloadlen < sizeof(BUSPACKAGESPEAKERHEADER))
      {
        return FALSE;
      }
      if(memchr(bp->payload + sizeof(BUSPACKAGESPEAKERHEADER), '\0',
                bp->payloadlen - sizeof(BUSPACKAGESPEAKERHEADER)) != NULL)
      {
        return FALSE;
      }
      break;

    case BUSPACKAGEMT_PCM:
      /* Brains never receives PCM in the normal path (design
         section 12), but validate the shape if one arrives:
         speaker header plus whole 16-bit samples. */
      if(bp->payloadlen < sizeof(BUSPACKAGESPEAKERHEADER))
      {
        return FALSE;
      }
      if(((bp->payloadlen - sizeof(BUSPACKAGESPEAKERHEADER)) % 2) != 0)
      {
        return FALSE;
      }
      break;

    case BUSPACKAGEMT_ENDSTREAM:
      /* Empty (Axon's barge-in signal to a clone) or exactly
         one speaker header (a speaker's turn ended). */
      if(bp->payloadlen != 0 && bp->payloadlen != sizeof(BUSPACKAGESPEAKERHEADER))
      {
        return FALSE;
      }
      break;

    case BUSPACKAGEMT_MOVEMENT:
      /* A nearby update: a uint32 count followed by exactly
         that many movement states. */
      if(bp->payloadlen < sizeof(uint32_t))
      {
        return FALSE;
      }
      {
        uint32_t count;
        memcpy(&count, bp->payload, sizeof(count));
        if(bp->payloadlen != sizeof(uint32_t) + count * sizeof(BUSPACKAGEMOVESTATE))
        {
          return FALSE;
        }
      }
      break;

    case BUSPACKAGEMT_WELCOME:
    case BUSPACKAGEMT_ERROR:
    case BUSPACKAGEMT_PRESENCE:
    case BUSPACKAGEMT_SPEAKING:
    case BUSPACKAGEMT_STATE:
    case BUSPACKAGEMT_RECORDING:
      /* Step 4: the recording indicator (design section
         12.3) is a JSON control package like the others.
         The built Axon never sends one server -> client -
         it accepts a client's and ignores it - but the
         receiving path validates the shape so the day a
         relay exists, the package is already legal here. */
      if(!BUSPACKAGE_JSONOK(bp))
      {
        return FALSE;
      }
      break;

    case BUSPACKAGEMT_PONG:
      if(bp->payloadlen != 0)
      {
        return FALSE;
      }
      break;

    default:
      /* HELLO, BYE and PING never legitimately arrive
         from a server; unknown types neither. */
      return FALSE;
  }

  return TRUE;
}

BOOL BUSPACKAGE_SPEAKER(BUSPACKAGE *bp, uint32_t *participant, const uint8_t **text, uint32_t *textlen)
{
  if(!bp || bp->payloadlen < sizeof(BUSPACKAGESPEAKERHEADER))
  {
    return FALSE;
  }

  BUSPACKAGESPEAKERHEADER header;
  memcpy(&header, bp->payload, sizeof(header));
  if(participant)
  {
    *participant = header.participant;
  }
  if(text)
  {
    *text = bp->payload + sizeof(BUSPACKAGESPEAKERHEADER);
  }
  if(textlen)
  {
    *textlen = bp->payloadlen - (uint32_t)sizeof(BUSPACKAGESPEAKERHEADER);
  }
  return TRUE;
}
