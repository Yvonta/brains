#include "emotion.h"

#include <math.h>
#include <cjson/cJSON.h>

/* The taxonomy of design section 3.1 as data: eight main
   emotions (Plutchik), their sub-emotions, and the nuances
   under each sub-emotion. The clone's state is always
   expressed at the nuance level; sub and main are read off
   these tables. Valence (-100..100) and arousal (0..100)
   are per-main summary weights for section 3.2's two
   numbers - an implementation choice, as the design fixes
   the ranges and that the numbers are computed from the
   active entries, not the weights themselves. */
static const char *EMOTION_MAINNAMES[8] = {
  "joy", "trust", "fear", "surprise", "sadness", "disgust", "anger", "anticipation"
};
static const char *EMOTION_MAINADJECTIVES[8] = {
  "joyful", "trusting", "fearful", "surprised", "sad", "disgusted", "angry", "expectant"
};
static const int EMOTION_MAINVALENCE[8] = {80, 55, -65, 0, -75, -55, -70, 15};
static const int EMOTION_MAINAROUSAL[8] = {45, 25, 80, 85, 25, 40, 85, 55};

static const char *EMOTION_SUBNAMES[30] = {
  "contentment", "cheerfulness", "pride", "tenderness",          /* joy */
  "acceptance", "admiration", "reliance", "closeness",           /* trust */
  "anxiety", "dread", "insecurity", "overwhelm",                 /* fear */
  "amazement", "confusion", "startle",                           /* surprise */
  "grief", "loneliness", "disappointment", "shame",              /* sadness */
  "aversion", "disapproval", "boredom",                          /* disgust */
  "irritation", "resentment", "envy", "contempt",                /* anger */
  "interest", "expectation", "desire", "vigilance"               /* anticipation */
};
static const int EMOTION_SUBMAIN[30] = {
  0, 0, 0, 0,
  1, 1, 1, 1,
  2, 2, 2, 2,
  3, 3, 3,
  4, 4, 4, 4,
  5, 5, 5,
  6, 6, 6, 6,
  7, 7, 7, 7
};

static const char *EMOTION_NUANCENAMES[90] = {
  "calm", "ease", "relief",                       /* contentment */
  "playfulness", "amusement", "delight",          /* cheerfulness */
  "satisfaction", "confidence", "triumph",        /* pride */
  "fondness", "gratitude", "warmth",              /* tenderness */
  "openness", "tolerance", "belonging",           /* acceptance */
  "respect", "appreciation", "esteem",            /* admiration */
  "safety", "loyalty", "confidence in another",   /* reliance */
  "intimacy", "attachment", "sympathy",           /* closeness */
  "worry", "unease", "nervousness",               /* anxiety */
  "apprehension", "foreboding", "panic",          /* dread */
  "self-doubt", "vulnerability", "shyness",       /* insecurity */
  "tension", "vigilance", "feeling flooded",      /* overwhelm */
  "wonder", "astonishment", "awe",                /* amazement */
  "puzzlement", "disorientation", "doubt",        /* confusion */
  "shock", "jolt", "disbelief",                   /* startle */
  "sorrow", "mourning", "heartache",              /* grief */
  "isolation", "homesickness", "emptiness",       /* loneliness */
  "regret", "letdown", "resignation",             /* disappointment */
  "guilt", "shame", "remorse",                    /* shame */
  "distaste", "revulsion", "nausea",              /* aversion */
  "scorn", "dismissiveness", "disdain",           /* disapproval */
  "restlessness", "dullness", "indifference",     /* boredom */
  "annoyance", "frustration", "impatience",       /* irritation */
  "indignation", "bitterness", "grievance",       /* resentment */
  "jealousy", "covetousness", "spite",            /* envy */
  "hostility", "scorn", "outrage",                /* contempt */
  "curiosity", "attentiveness", "fascination",    /* interest */
  "hope", "optimism", "eagerness",                /* expectation */
  "longing", "craving", "ambition",               /* desire */
  "caution", "wariness", "suspense"               /* vigilance */
};
static const int EMOTION_NUANCESUB[90] = {
  0, 0, 0, 1, 1, 1, 2, 2, 2, 3, 3, 3,
  4, 4, 4, 5, 5, 5, 6, 6, 6, 7, 7, 7,
  8, 8, 8, 9, 9, 9, 10, 10, 10, 11, 11, 11,
  12, 12, 12, 13, 13, 13, 14, 14, 14,
  15, 15, 15, 16, 16, 16, 17, 17, 17, 18, 18, 18,
  19, 19, 19, 20, 20, 20, 21, 21, 21,
  22, 22, 22, 23, 23, 23, 24, 24, 24, 25, 25, 25,
  26, 26, 26, 27, 27, 27, 28, 28, 28, 29, 29, 29
};

/* The decay of section 3.4, as numbers: a nuance entry's
   half-life is five minutes ("nuances decay in minutes"),
   a quarter of what decays settles into the mood of its
   main emotion ("what remains settles into mood"), and
   mood itself has a half-life of four hours toward the
   baseline ("a half-life of hours"). */
#define EMOTION_NUANCEHALFLIFE 300.0
#define EMOTION_MOODHALFLIFE 14400.0
#define EMOTION_SETTLESHARE 0.25
#define EMOTION_ENTRYFLOOR 2.0

static int EMOTION_MAINOF(int nuance)
{
  return EMOTION_SUBMAIN[EMOTION_NUANCESUB[nuance]];
}

static int EMOTION_MAINFIND(const char *name)
{
  for(int i = 0; i < 8; i++)
  {
    if(strcmp(EMOTION_MAINNAMES[i], name) == 0)
    {
      return i;
    }
  }
  return -1;
}

static int EMOTION_ENTRYFIND(EMOTION *v, int nuance)
{
  for(int i = 0; i < v->count; i++)
  {
    if(v->nuance[i] == nuance)
    {
      return i;
    }
  }
  return -1;
}

/* Let an amount of one nuance settle into the mood of its
   main emotion (section 3.4). */
static void EMOTION_SETTLE(EMOTION *v, int nuance, double amount)
{
  int main = EMOTION_MAINOF(nuance);
  v->mood[main] += amount;
  if(v->mood[main] > 100.0)
  {
    v->mood[main] = 100.0;
  }
}

/* The one place intensity is added: saturation first (the
   rise slows as the feeling nears its ceiling), the
   handful-of-entries cap of section 3.2 second (a new
   nuance displaces the weakest entry only when it arrives
   stronger; the displaced entry settles into mood, like
   any decay). Logging is the caller's choice - appraisals
   log, the body's quiet drips do not. */
static void EMOTION_ADD(EMOTION *v, int nuance, double delta, const char *reason, BOOL log)
{
  if(delta <= 0.0)
  {
    return;
  }
  int index = EMOTION_ENTRYFIND(v, nuance);
  if(index < 0)
  {
    if(v->count >= EMOTION_MAXENTRIES)
    {
      int weakest = 0;
      for(int i = 1; i < v->count; i++)
      {
        if(v->intensity[i] < v->intensity[weakest])
        {
          weakest = i;
        }
      }
      if(delta <= v->intensity[weakest])
      {
        return; /* not stronger than the weakest feeling he already has */
      }
      EMOTION_SETTLE(v, v->nuance[weakest], v->intensity[weakest] * EMOTION_SETTLESHARE);
      index = weakest;
    }
    else
    {
      index = v->count++;
    }
    v->nuance[index] = nuance;
    v->intensity[index] = 0.0;
    v->since[index] = (long long)time(NULL);
  }
  double applied = delta * (1.0 - v->intensity[index] / 100.0);
  v->intensity[index] += applied;
  if(v->intensity[index] > 100.0)
  {
    v->intensity[index] = 100.0;
  }
  if(log)
  {
    E("emotion: appraised %s +%.0f -> %.0f (%s)",
      EMOTION_NUANCENAMES[nuance], applied, v->intensity[index],
      reason ? reason : "appraisal");
  }
}

EMOTION *EMOTION_CREATE(void)
{
  EMOTION *v = (EMOTION *)calloc(1, sizeof(EMOTION));
  if(!v)
  {
    return NULL;
  }
  for(int i = 0; i < EMOTION_MAXENTRIES; i++)
  {
    v->nuance[i] = -1;
  }
  /* The baseline is all zero in this layer: the persona
     and life material that would give the clone a baseline
     mood of his own arrives with the later layers. */
  return v;
}

void EMOTION_DESTROY(EMOTION *v)
{
  free(v);
}

int EMOTION_MAINCOUNT(void)
{
  return 8;
}

int EMOTION_SUBCOUNT(void)
{
  return 30;
}

int EMOTION_NUANCECOUNT(void)
{
  return 90;
}

int EMOTION_NUANCEFIND(const char *name)
{
  if(!name)
  {
    return -1;
  }
  for(int i = 0; i < 90; i++)
  {
    if(strcmp(EMOTION_NUANCENAMES[i], name) == 0)
    {
      return i;
    }
  }
  return -1;
}

const char *EMOTION_NUANCENAME(int nuance)
{
  if(nuance < 0 || nuance >= 90)
  {
    return "";
  }
  return EMOTION_NUANCENAMES[nuance];
}

const char *EMOTION_NUANCESUBNAME(int nuance)
{
  if(nuance < 0 || nuance >= 90)
  {
    return "";
  }
  return EMOTION_SUBNAMES[EMOTION_NUANCESUB[nuance]];
}

const char *EMOTION_NUANCEMAINNAME(int nuance)
{
  if(nuance < 0 || nuance >= 90)
  {
    return "";
  }
  return EMOTION_MAINNAMES[EMOTION_MAINOF(nuance)];
}

void EMOTION_RAISE(EMOTION *v, const char *nuance, double delta, const char *reason)
{
  if(!v)
  {
    return;
  }
  int index = EMOTION_NUANCEFIND(nuance);
  if(index < 0)
  {
    E("emotion: appraisal named an unknown nuance '%s'; ignored", nuance ? nuance : "");
    return;
  }
  EMOTION_ADD(v, index, delta, reason, TRUE);
}

void EMOTION_APPRAISE(EMOTION *v, int event, const char *reason)
{
  if(!v)
  {
    return;
  }
  /* The event deltas of section 3.3, first source (events).
     The amounts are this layer's calibration: one event is
     a noticeable feeling, never a flood - saturation does
     the rest when events repeat. */
  switch(event)
  {
    case EMOTION_EVENT_ARRIVED:
      /* someone arrives: anticipation / interest */
      EMOTION_RAISE(v, "curiosity", 14.0, reason);
      break;

    case EMOTION_EVENT_ARRIVEDKNOWN:
      /* someone he knows arrives: interest, and joy -
         the design's "or joy if a loved person", with the
         circle's significance weighting still to come */
      EMOTION_RAISE(v, "curiosity", 10.0, reason);
      EMOTION_RAISE(v, "warmth", 10.0, reason);
      break;

    case EMOTION_EVENT_LEFTAFTERVISIT:
      /* someone leaves, and the visit mattered:
         sadness / loneliness */
      EMOTION_RAISE(v, "emptiness", 12.0, reason);
      break;

    case EMOTION_EVENT_ADDRESSED:
      /* spoken to: anticipation / interest, the
         attentiveness of being addressed */
      EMOTION_RAISE(v, "attentiveness", 8.0, reason);
      break;

    case EMOTION_EVENT_INTERRUPTED:
      /* cut off mid-speech: surprise / startle first,
         then a flash of anger / irritation - the shape
         section 7.4 gives a sudden event */
      EMOTION_RAISE(v, "jolt", 16.0, reason);
      EMOTION_RAISE(v, "annoyance", 6.0, reason);
      break;

    case EMOTION_EVENT_CONFLICT:
      /* a shouting-shaped text: anger / irritation */
      EMOTION_RAISE(v, "frustration", 8.0, reason);
      break;

    case EMOTION_EVENT_PRAISE:
      /* praise: joy / pride (named in the design; no
         free-text detector is wired to it in this layer) */
      EMOTION_RAISE(v, "satisfaction", 14.0, reason);
      break;

    case EMOTION_EVENT_CRITICISM:
      /* criticism: sadness / shame (named in the design;
         not wired to free text in this layer) */
      EMOTION_RAISE(v, "guilt", 10.0, reason);
      break;

    default:
      break;
  }
}

void EMOTION_BODYFEEL(EMOTION *v, double pain, double energy, double sleepneed,
                      double comfort, double warmth, double seconds)
{
  if(!v || seconds <= 0.0)
  {
    return;
  }

  /* Pain appraises as startle (section 3.3, second
     source): once per crossing into the high band, not
     per tick - the band memory is what makes it once. */
  int band = pain >= 25.0 ? 1 : 0;
  if(band == 1 && v->painband == 0)
  {
    EMOTION_ADD(v, EMOTION_NUANCEFIND("shock"), 12.0, "pain (body appraisal)", TRUE);
  }
  v->painband = band;

  /* Deep fatigue drags toward boredom and irritation: a
     slow drip while the body stays in that state (per
     minute: restlessness +0.4, annoyance +0.2 - quiet, and
     saturation keeps it a background feeling). */
  if(energy <= 20.0 || sleepneed >= 70.0)
  {
    EMOTION_ADD(v, EMOTION_NUANCEFIND("restlessness"), seconds * 0.4 / 60.0, NULL, FALSE);
    EMOTION_ADD(v, EMOTION_NUANCEFIND("annoyance"), seconds * 0.2 / 60.0, NULL, FALSE);
  }

  /* Warmth and comfort feed contentment, just as slowly
     (per minute: calm +0.3). */
  if(comfort >= 75.0 && warmth >= -5.0 && warmth <= 15.0)
  {
    EMOTION_ADD(v, EMOTION_NUANCEFIND("calm"), seconds * 0.3 / 60.0, NULL, FALSE);
  }
}

void EMOTION_TICK(EMOTION *v, double seconds)
{
  if(!v || seconds <= 0.0)
  {
    return;
  }

  double factor = pow(0.5, seconds / EMOTION_NUANCEHALFLIFE);
  int kept = 0;
  for(int i = 0; i < v->count; i++)
  {
    double decayed = v->intensity[i] * (1.0 - factor);
    EMOTION_SETTLE(v, v->nuance[i], decayed * EMOTION_SETTLESHARE);
    v->intensity[i] -= decayed;
    if(v->intensity[i] < EMOTION_ENTRYFLOOR)
    {
      /* What is left of a faded feeling settles into mood
         too; the entry itself is done. */
      EMOTION_SETTLE(v, v->nuance[i], v->intensity[i] * EMOTION_SETTLESHARE);
      continue;
    }
    v->nuance[kept] = v->nuance[i];
    v->intensity[kept] = v->intensity[i];
    v->since[kept] = v->since[i];
    kept++;
  }
  for(int i = kept; i < v->count; i++)
  {
    v->nuance[i] = -1;
    v->intensity[i] = 0.0;
    v->since[i] = 0;
  }
  v->count = kept;

  double moodfactor = pow(0.5, seconds / EMOTION_MOODHALFLIFE);
  for(int m = 0; m < 8; m++)
  {
    v->mood[m] = v->baseline[m] + (v->mood[m] - v->baseline[m]) * moodfactor;
    if(v->mood[m] < 0.0)
    {
      v->mood[m] = 0.0;
    }
    if(v->mood[m] > 100.0)
    {
      v->mood[m] = 100.0;
    }
  }
}

void EMOTION_SLEEPRESET(EMOTION *v)
{
  if(!v)
  {
    return;
  }
  /* "Most of the way" (section 3.4): three quarters of
     the distance to baseline closes in the one night;
     what a whole season built does not vanish by
     morning, and the baseline itself never moves here. */
  for(int m = 0; m < 8; m++)
  {
    v->mood[m] = v->baseline[m] + (v->mood[m] - v->baseline[m]) * 0.25;
    if(v->mood[m] < 0.0)
    {
      v->mood[m] = 0.0;
    }
    if(v->mood[m] > 100.0)
    {
      v->mood[m] = 100.0;
    }
  }
  E("emotion: a night's sleep reset the mood most of the way to baseline");
}

static void EMOTION_SUMS(EMOTION *v, double *valence, double *arousal)
{
  double weightsum = 0.0;
  double valencesum = 0.0;
  double arousalsum = 0.0;
  for(int i = 0; i < v->count; i++)
  {
    int main = EMOTION_MAINOF(v->nuance[i]);
    double w = v->intensity[i];
    valencesum += EMOTION_MAINVALENCE[main] * w;
    arousalsum += EMOTION_MAINAROUSAL[main] * w;
    weightsum += w;
  }
  for(int m = 0; m < 8; m++)
  {
    double w = v->mood[m] * 0.5; /* mood counts at half weight */
    valencesum += EMOTION_MAINVALENCE[m] * w;
    arousalsum += EMOTION_MAINAROUSAL[m] * w;
    weightsum += w;
  }
  if(weightsum <= 0.0)
  {
    *valence = 0.0;
    *arousal = 10.0; /* an empty state is a calm one */
    return;
  }
  *valence = valencesum / weightsum;
  *arousal = arousalsum / weightsum;
}

int EMOTION_VALENCE(EMOTION *v)
{
  if(!v)
  {
    return 0;
  }
  double valence = 0.0;
  double arousal = 0.0;
  EMOTION_SUMS(v, &valence, &arousal);
  return (int)lround(valence);
}

int EMOTION_AROUSAL(EMOTION *v)
{
  if(!v)
  {
    return 0;
  }
  double valence = 0.0;
  double arousal = 0.0;
  EMOTION_SUMS(v, &valence, &arousal);
  return (int)lround(arousal);
}

BOOL EMOTION_STRONGEST(EMOTION *v, char *nuancename, int namesize, int *intensity)
{
  if(!v || v->count == 0)
  {
    return FALSE;
  }
  int best = 0;
  for(int i = 1; i < v->count; i++)
  {
    if(v->intensity[i] > v->intensity[best])
    {
      best = i;
    }
  }
  if(nuancename && namesize > 0)
  {
    snprintf(nuancename, (size_t)namesize, "%s", EMOTION_NUANCENAMES[v->nuance[best]]);
  }
  if(intensity)
  {
    *intensity = (int)lround(v->intensity[best]);
  }
  return TRUE;
}

BOOL EMOTION_MOODSTRONGEST(EMOTION *v, char *mainname, int namesize, int *intensity)
{
  if(!v)
  {
    return FALSE;
  }
  int best = -1;
  for(int m = 0; m < 8; m++)
  {
    if(v->mood[m] >= 1.0 && (best < 0 || v->mood[m] > v->mood[best]))
    {
      best = m;
    }
  }
  if(best < 0)
  {
    return FALSE;
  }
  if(mainname && namesize > 0)
  {
    snprintf(mainname, (size_t)namesize, "%s", EMOTION_MAINNAMES[best]);
  }
  if(intensity)
  {
    *intensity = (int)lround(v->mood[best]);
  }
  return TRUE;
}

/* A main emotion's felt strength: its strongest entry plus
   its mood residue - what the blend check reads. */
static double EMOTION_MAINSTRENGTH(EMOTION *v, int main)
{
  double best = 0.0;
  for(int i = 0; i < v->count; i++)
  {
    if(EMOTION_MAINOF(v->nuance[i]) == main && v->intensity[i] > best)
    {
      best = v->intensity[i];
    }
  }
  return best + v->mood[main];
}

static BOOL EMOTION_HASNUANCEOFSUB(EMOTION *v, const char *subname)
{
  for(int i = 0; i < v->count; i++)
  {
    if(strcmp(EMOTION_SUBNAMES[EMOTION_NUANCESUB[v->nuance[i]]], subname) == 0)
    {
      return TRUE;
    }
  }
  return FALSE;
}

/* The named blends of section 3.1: two mains standing high
   together (each at 30 or more) have a name people use.
   Guilt is checked first: it shares fear with awe, and
   its shame entry is the sharper signal. */
static BOOL EMOTION_BLEND(EMOTION *v, char *name, int namesize, int *maina, int *mainb)
{
  int joy = EMOTION_MAINFIND("joy");
  int trust = EMOTION_MAINFIND("trust");
  int fear = EMOTION_MAINFIND("fear");
  int surprise = EMOTION_MAINFIND("surprise");
  int sadness = EMOTION_MAINFIND("sadness");

  if(EMOTION_MAINSTRENGTH(v, sadness) >= 30.0 && EMOTION_MAINSTRENGTH(v, fear) >= 30.0
     && EMOTION_HASNUANCEOFSUB(v, "shame"))
  {
    snprintf(name, (size_t)namesize, "guilt");
    *maina = sadness;
    *mainb = fear;
    return TRUE;
  }
  if(EMOTION_MAINSTRENGTH(v, joy) >= 30.0 && EMOTION_MAINSTRENGTH(v, trust) >= 30.0)
  {
    snprintf(name, (size_t)namesize, "love");
    *maina = joy;
    *mainb = trust;
    return TRUE;
  }
  if(EMOTION_MAINSTRENGTH(v, surprise) >= 30.0 && EMOTION_MAINSTRENGTH(v, fear) >= 30.0)
  {
    snprintf(name, (size_t)namesize, "awe");
    *maina = surprise;
    *mainb = fear;
    return TRUE;
  }
  return FALSE;
}

/* How strong a feeling sounds in words: the invars line
   grades intensity the way the design's own example does
   ("quietly sad", "a little tense"). */
static const char *EMOTION_ADVERB(double intensity)
{
  if(intensity >= 75.0)
  {
    return "deeply ";
  }
  if(intensity >= 50.0)
  {
    return "";
  }
  if(intensity >= 25.0)
  {
    return "quietly ";
  }
  if(intensity >= 10.0)
  {
    return "a little ";
  }
  return "faintly ";
}

void EMOTION_INVARS(EMOTION *v, char *buffer, int size)
{
  if(!buffer || size <= 0)
  {
    return;
  }
  buffer[0] = '\0';
  if(!v)
  {
    snprintf(buffer, (size_t)size, "Right now I feel calm and even.");
    return;
  }

  /* the strongest and the runner-up entry */
  int best = -1;
  int second = -1;
  for(int i = 0; i < v->count; i++)
  {
    if(best < 0 || v->intensity[i] > v->intensity[best])
    {
      second = best;
      best = i;
    }
    else if(second < 0 || v->intensity[i] > v->intensity[second])
    {
      second = i;
    }
  }
  if(second >= 0 && best >= 0
     && (v->intensity[second] < 10.0 || v->intensity[second] < v->intensity[best] * 0.5))
  {
    second = -1; /* too faint to name beside the strongest */
  }

  /* the strongest mood, when it is worth naming */
  int moodmain = -1;
  for(int m = 0; m < 8; m++)
  {
    if(v->mood[m] >= 10.0 && (moodmain < 0 || v->mood[m] > v->mood[moodmain]))
    {
      moodmain = m;
    }
  }

  char blend[32] = "";
  int blenda = -1;
  int blendb = -1;
  BOOL hasblend = EMOTION_BLEND(v, blend, (int)sizeof(blend), &blenda, &blendb);

  char moodclause[96] = "";
  if(moodmain >= 0 && moodmain != blenda && moodmain != blendb
     && (best < 0 || EMOTION_MAINOF(v->nuance[best]) != moodmain))
  {
    snprintf(moodclause, sizeof(moodclause), "; underneath, my mood is %s%s",
             EMOTION_ADVERB(v->mood[moodmain]), EMOTION_MAINADJECTIVES[moodmain]);
  }

  if(hasblend)
  {
    snprintf(buffer, (size_t)size, "Right now I feel %s (%s and %s together)%s.",
             blend, EMOTION_MAINNAMES[blenda], EMOTION_MAINNAMES[blendb], moodclause);
  }
  else if(best >= 0)
  {
    if(second >= 0)
    {
      snprintf(buffer, (size_t)size, "Right now I feel %s%s, and %s%s%s.",
               EMOTION_ADVERB(v->intensity[best]), EMOTION_NUANCENAMES[v->nuance[best]],
               EMOTION_ADVERB(v->intensity[second]), EMOTION_NUANCENAMES[v->nuance[second]],
               moodclause);
    }
    else
    {
      snprintf(buffer, (size_t)size, "Right now I feel %s%s%s.",
               EMOTION_ADVERB(v->intensity[best]), EMOTION_NUANCENAMES[v->nuance[best]],
               moodclause);
    }
  }
  else if(moodmain >= 0)
  {
    snprintf(buffer, (size_t)size,
             "Right now I feel calm on the surface; underneath, my mood is %s%s.",
             EMOTION_ADVERB(v->mood[moodmain]), EMOTION_MAINADJECTIVES[moodmain]);
  }
  else
  {
    snprintf(buffer, (size_t)size, "Right now I feel calm and even.");
  }
}

BOOL EMOTION_SERIALISESTATE(EMOTION *v, char *buffer, int size)
{
  if(!v || !buffer || size <= 0)
  {
    return FALSE;
  }
  cJSON *json = cJSON_CreateObject();
  if(!json)
  {
    return FALSE;
  }
  cJSON *entries = cJSON_AddArrayToObject(json, "entries");
  if(entries)
  {
    for(int i = 0; i < v->count; i++)
    {
      cJSON *entry = cJSON_CreateObject();
      if(!entry)
      {
        continue;
      }
      cJSON_AddStringToObject(entry, "nuance", EMOTION_NUANCENAMES[v->nuance[i]]);
      cJSON_AddNumberToObject(entry, "intensity", v->intensity[i]);
      cJSON_AddNumberToObject(entry, "since", (double)v->since[i]);
      cJSON_AddItemToArray(entries, entry);
    }
  }
  cJSON_AddNumberToObject(json, "savedat", (double)time(NULL));
  char *printed = cJSON_PrintUnformatted(json);
  cJSON_Delete(json);
  if(!printed)
  {
    return FALSE;
  }
  snprintf(buffer, (size_t)size, "%s", printed);
  free(printed);
  return TRUE;
}

BOOL EMOTION_SERIALISEMOOD(EMOTION *v, char *buffer, int size)
{
  if(!v || !buffer || size <= 0)
  {
    return FALSE;
  }
  cJSON *json = cJSON_CreateObject();
  if(!json)
  {
    return FALSE;
  }
  cJSON *mood = cJSON_AddObjectToObject(json, "mood");
  cJSON *baseline = cJSON_AddObjectToObject(json, "baseline");
  if(mood && baseline)
  {
    for(int m = 0; m < 8; m++)
    {
      cJSON_AddNumberToObject(mood, EMOTION_MAINNAMES[m], v->mood[m]);
      cJSON_AddNumberToObject(baseline, EMOTION_MAINNAMES[m], v->baseline[m]);
    }
  }
  cJSON_AddNumberToObject(json, "savedat", (double)time(NULL));
  char *printed = cJSON_PrintUnformatted(json);
  cJSON_Delete(json);
  if(!printed)
  {
    return FALSE;
  }
  snprintf(buffer, (size_t)size, "%s", printed);
  free(printed);
  return TRUE;
}

long long EMOTION_DESERIALISESTATE(EMOTION *v, const char *json)
{
  if(!v || !json)
  {
    return 0;
  }
  cJSON *parsed = cJSON_Parse(json);
  if(!parsed)
  {
    return 0;
  }
  long long savedat = 0;
  cJSON *saved = cJSON_GetObjectItemCaseSensitive(parsed, "savedat");
  if(cJSON_IsNumber(saved))
  {
    savedat = (long long)saved->valuedouble;
  }
  v->count = 0;
  for(int i = 0; i < EMOTION_MAXENTRIES; i++)
  {
    v->nuance[i] = -1;
    v->intensity[i] = 0.0;
    v->since[i] = 0;
  }
  cJSON *entries = cJSON_GetObjectItemCaseSensitive(parsed, "entries");
  if(cJSON_IsArray(entries))
  {
    cJSON *entry = NULL;
    cJSON_ArrayForEach(entry, entries)
    {
      if(v->count >= EMOTION_MAXENTRIES)
      {
        break;
      }
      cJSON *name = cJSON_GetObjectItemCaseSensitive(entry, "nuance");
      cJSON *intensity = cJSON_GetObjectItemCaseSensitive(entry, "intensity");
      cJSON *since = cJSON_GetObjectItemCaseSensitive(entry, "since");
      if(!cJSON_IsString(name) || !cJSON_IsNumber(intensity))
      {
        continue;
      }
      int nuance = EMOTION_NUANCEFIND(name->valuestring);
      if(nuance < 0)
      {
        continue; /* a nuance the taxonomy no longer knows */
      }
      int index = v->count++;
      v->nuance[index] = nuance;
      v->intensity[index] = intensity->valuedouble;
      if(v->intensity[index] < 0.0)
      {
        v->intensity[index] = 0.0;
      }
      if(v->intensity[index] > 100.0)
      {
        v->intensity[index] = 100.0;
      }
      v->since[index] = cJSON_IsNumber(since) ? (long long)since->valuedouble
                                              : (long long)time(NULL);
    }
  }
  cJSON_Delete(parsed);
  return savedat;
}

long long EMOTION_DESERIALISEMOOD(EMOTION *v, const char *json)
{
  if(!v || !json)
  {
    return 0;
  }
  cJSON *parsed = cJSON_Parse(json);
  if(!parsed)
  {
    return 0;
  }
  long long savedat = 0;
  cJSON *saved = cJSON_GetObjectItemCaseSensitive(parsed, "savedat");
  if(cJSON_IsNumber(saved))
  {
    savedat = (long long)saved->valuedouble;
  }
  cJSON *mood = cJSON_GetObjectItemCaseSensitive(parsed, "mood");
  cJSON *baseline = cJSON_GetObjectItemCaseSensitive(parsed, "baseline");
  for(int m = 0; m < 8; m++)
  {
    if(cJSON_IsObject(mood))
    {
      cJSON *value = cJSON_GetObjectItemCaseSensitive(mood, EMOTION_MAINNAMES[m]);
      if(cJSON_IsNumber(value))
      {
        v->mood[m] = value->valuedouble;
        if(v->mood[m] < 0.0)
        {
          v->mood[m] = 0.0;
        }
        if(v->mood[m] > 100.0)
        {
          v->mood[m] = 100.0;
        }
      }
    }
    if(cJSON_IsObject(baseline))
    {
      cJSON *value = cJSON_GetObjectItemCaseSensitive(baseline, EMOTION_MAINNAMES[m]);
      if(cJSON_IsNumber(value))
      {
        v->baseline[m] = value->valuedouble;
      }
    }
  }
  cJSON_Delete(parsed);
  return savedat;
}
