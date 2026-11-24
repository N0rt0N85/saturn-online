#include "netlink.h"
#include "netplay.h"

/*
 * netplay.c: online lockstep, the way Doom's modem games played. Every console runs the whole game; only inputs travel.
 *
 *  - Step s: each console sends its input for step s+NP_DELAY, then waits for every player's input for step s. The delay
 *    hides the line's latency.
 *  - Every step lasts the same game time on every console: each record carries how many fields its console took for its
 *    last step, and every console plays player 0's value. A game whose physics scales by its own frame time would
 *    otherwise drift from the first image. The game keeps player 0's real time; a faster console waits.
 *  - Every NP_SUM_EVERY steps the consoles exchange checksums of their state: np_desync is the first step that differed.
 *
 * Relay frames are [type][length][payload] (PROTOCOL.md). To the relay: 'B' hello, protocol 2:
 * [2][flags][delay][min][max][game id]. From the relay: 'W' [number][players], 'L' [hall info], 'G' [players],
 * 'Q' [number of a console that left]. Any other frame goes to the other consoles as [type][length+1][sender][payload]:
 *   'I' [step lo][step hi][fields][record]       a player's input for a step
 *   'H' [step lo][step hi][NP_SUMS x 4 bytes]    checksums after a step (little endian)
 */

#define NP_RING      16                 /* records kept per player: more than 2 * NP_DELAY + 1 steps */
#define NP_SRING     4                  /* checksums kept per player */
#define NP_TIMEOUT   (60 * 30)          /* fields without input before the game ends (long enough for a level load) */

/* the settings fit the relay's frames (254 payload bytes, one taken by the sender) and the rings */
typedef char npCheckRec[(NP_REC_BYTES >= 1 && 3 + NP_REC_BYTES <= 254) ? 1 : -1];
typedef char npCheckSums[(NP_SUMS >= 1 && 2 + 4 * NP_SUMS <= 254) ? 1 : -1];
typedef char npCheckDelay[(NP_DELAY >= 1 && 2 * NP_DELAY + 1 < NP_RING) ? 1 : -1];

int np_on, np_players, np_local, np_step_n, np_desync = -1, np_desync_which, np_sums_checked, np_end, np_bot;
unsigned long np_waited;
unsigned char np_hall[5];

static unsigned char npRecs[NP_MAXP][NP_RING][NP_REC_BYTES];
static unsigned char npRecFields[NP_MAXP][NP_RING];
static int npRecStep[NP_MAXP][NP_RING];
static int npCur;                       /* the step np_step returned last */

static int npSumStep[NP_MAXP][NP_SRING];
static unsigned long npSumVal[NP_MAXP][NP_SRING][NP_SUMS];

static unsigned char npIn[600];         /* received, not yet a whole frame */
static int npInLen, npWelcome, npGo;

static void npCopy(void *to, const void *from, int n)
{
    unsigned char *d = (unsigned char *)to;
    const unsigned char *s = (const unsigned char *)from;
    while (n-- > 0)
        *d++ = *s++;
}

static int npFull(int s16)              /* a 16-bit step back to the full one near np_step_n */
{
    return np_step_n + (short)(s16 - (np_step_n & 0xffff));
}

static unsigned long npGet32(const unsigned char *p)
{
    return (unsigned long)p[0] | ((unsigned long)p[1] << 8) | ((unsigned long)p[2] << 16) | ((unsigned long)p[3] << 24);
}

static void npSend(int type, const void *p, int n)
{
    unsigned char f[2 + 254];
    f[0] = (unsigned char)type;
    f[1] = (unsigned char)n;
    npCopy(f + 2, p, n);
    nl_send(f, n + 2);
}

static void npSumCompare(int p, int slot)
{
    int k, diff = 0;
    if (p == np_local || npSumStep[p][slot] < 0 || npSumStep[p][slot] != npSumStep[np_local][slot])
        return;
    np_sums_checked++;
    for (k = 0; k < NP_SUMS; k++)
        if (npSumVal[p][slot][k] != npSumVal[np_local][slot][k])
            diff |= 1 << k;
    if (diff && np_desync < 0)
    {
        np_desync = npSumStep[p][slot];
        np_desync_which = diff;
    }
}

static void npFrame(int type, const unsigned char *p, int n)
{
    int k, s, slot;
    switch (type)
    {
        case 'W':
            if (n >= 1)
                npWelcome = p[0];       /* the last one before 'G' is final */
            break;
        case 'G':
            if (n >= 1)
            {
                np_players = p[0];
                npGo = 1;
            }
            break;
        case 'L':
            if (n >= 5)
                npCopy(np_hall, p, 5);
            break;
        case 'Q':
            if (np_on)
                np_end = NP_END_LEFT;
            break;
        case 'I':                       /* [sender][step lo][step hi][fields][record] */
            if (n < 4 + NP_REC_BYTES || p[0] >= NP_MAXP)
                break;
            s = npFull(p[1] | (p[2] << 8));
            slot = s & (NP_RING - 1);
            npRecStep[p[0]][slot] = s;
            npRecFields[p[0]][slot] = p[3];
            npCopy(npRecs[p[0]][slot], p + 4, NP_REC_BYTES);
            break;
        case 'H':                       /* [sender][step lo][step hi][sums] */
            if (n < 3 + 4 * NP_SUMS || p[0] >= NP_MAXP)
                break;
            s = npFull(p[1] | (p[2] << 8));
            slot = (s / NP_SUM_EVERY) & (NP_SRING - 1);
            npSumStep[p[0]][slot] = s;
            for (k = 0; k < NP_SUMS; k++)
                npSumVal[p[0]][slot][k] = npGet32(p + 3 + 4 * k);
            npSumCompare(p[0], slot);
            break;
    }
}

/* whole frames from the line */
static void npPump(void)
{
    int used = 0;
    npInLen += nl_recv(npIn + npInLen, sizeof(npIn) - npInLen);
    while (npInLen - used >= 2 && npInLen - used >= 2 + npIn[used + 1])
    {
        npFrame(npIn[used], npIn + used + 2, npIn[used + 1]);
        used += 2 + npIn[used + 1];
    }
    npCopy(npIn, npIn + used, npInLen - used);    /* forward: the overlap is safe */
    npInLen -= used;
}

static void npReset(void)
{
    int p, s;
    np_on = np_end = npGo = npWelcome = npInLen = 0;
    np_players = np_local = np_step_n = npCur = 0;
    np_desync = -1;
    np_desync_which = np_sums_checked = 0;
    np_waited = 0;
    for (s = 0; s < 4; s++)
        np_hall[s] = 0;
    np_hall[4] = 255;
    for (p = 0; p < NP_MAXP; p++)
    {
        for (s = 0; s < NP_RING; s++)
            npRecStep[p][s] = -1;
        for (s = 0; s < NP_SRING; s++)
            npSumStep[p][s] = -1;
    }
}

/* idle(state), at most once a field */
static int npIdle(int (*idle)(int), int state, unsigned long *last)
{
    while (nl_fields == *last)
        ;
    *last = nl_fields;
    return idle(state);
}

int np_connect(const char *number, const char *game_id, int min_players, int max_players, int (*idle)(int state))
{
    unsigned char b[5 + 16];
    int n = 0;
    unsigned long t0, last;
    npReset();
    last = nl_fields - 1;
    if (npIdle(idle, NP_ST_MODEM, &last))
        return -1;
    if (!nl_open())
        return 0;
    if (npIdle(idle, NP_ST_DIAL, &last))
    {
        nl_close();
        return -1;
    }
    if (!nl_dial(number))
    {
        nl_close();
        return 0;
    }
    while (n < 16 && game_id[n])
    {
        b[5 + n] = (unsigned char)game_id[n];
        n++;
    }
    b[0] = 2;                           /* protocol 2 */
    b[1] = np_bot ? 1 : 0;
    b[2] = NP_DELAY;
    b[3] = (unsigned char)min_players;
    b[4] = (unsigned char)max_players;
    npSend('B', b, 5 + n);
    t0 = nl_fields;
    while (!npGo)
    {
        if (npIdle(idle, NP_ST_HALL, &last))
        {
            nl_close();
            return -1;
        }
        npPump();
        if (!npGo && (!nl_connected() || (long)(nl_fields - t0) > 60L * NP_HALL_SECONDS))
        {
            nl_close();
            return 0;
        }
    }
    if (np_players < 2 || np_players > NP_MAXP || npWelcome >= np_players)
    {
        nl_close();
        return 0;
    }
    np_local = npWelcome;
    np_on = 1;
    return 1;
}

static void npSendRec(int s, const void *rec, int fields)
{
    unsigned char b[3 + NP_REC_BYTES];
    int slot = s & (NP_RING - 1);
    npRecStep[np_local][slot] = s;
    npRecFields[np_local][slot] = (unsigned char)fields;
    npCopy(npRecs[np_local][slot], rec, NP_REC_BYTES);
    b[0] = (unsigned char)s;
    b[1] = (unsigned char)(s >> 8);
    b[2] = (unsigned char)fields;
    npCopy(b + 3, rec, NP_REC_BYTES);
    npSend('I', b, sizeof(b));
}

int np_step(const void *rec, int fields)
{
    int s = np_step_n, slot = s & (NP_RING - 1), p, all, f;
    unsigned long t0 = nl_fields;
    if (!np_on || np_end)
        return 0;
    if (fields < 1)
        fields = 1;
    if (s == 0)
        for (p = 0; p < NP_DELAY; p++)
            npSendRec(p, rec, fields);
    npSendRec(s + NP_DELAY, rec, fields);
    for (;;)
    {
        npPump();
        for (all = 1, p = 0; p < np_players; p++)
            all &= npRecStep[p][slot] == s;
        if (all)
            break;
        if (np_end)
            return 0;
        if (!nl_connected())
            np_end = NP_END_LINE;
        else if ((int)(nl_fields - t0) > NP_TIMEOUT)
            np_end = NP_END_SILENT;
        if (np_end)
            return 0;
    }
    np_waited += nl_fields - t0;
    npCur = s;
    np_step_n++;
    f = npRecFields[0][slot];
    return f < 1 ? 1 : f > 10 ? 10 : f;
}

const unsigned char *np_rec(int player)
{
    return npRecs[player][npCur & (NP_RING - 1)];
}

int np_sums_due(void)
{
    return np_on && npCur % NP_SUM_EVERY == 0;
}

void np_sums(const unsigned long *sums)
{
    unsigned char b[2 + 4 * NP_SUMS];
    int k, p, slot = (npCur / NP_SUM_EVERY) & (NP_SRING - 1);
    npSumStep[np_local][slot] = npCur;
    b[0] = (unsigned char)npCur;
    b[1] = (unsigned char)(npCur >> 8);
    for (k = 0; k < NP_SUMS; k++)
    {
        npSumVal[np_local][slot][k] = sums[k];
        b[2 + 4 * k] = (unsigned char)sums[k];
        b[3 + 4 * k] = (unsigned char)(sums[k] >> 8);
        b[4 + 4 * k] = (unsigned char)(sums[k] >> 16);
        b[5 + 4 * k] = (unsigned char)(sums[k] >> 24);
    }
    npSend('H', b, sizeof(b));
    for (p = 0; p < np_players; p++)
        npSumCompare(p, slot);
}

void np_stop(void)
{
    nl_close();
    np_on = 0;
}
