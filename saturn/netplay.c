#include "netplay.h"

/*
 * netplay.c: online lockstep, the way Doom's modem games played. Every console runs the whole game; only inputs travel.
 *
 *  - Step s: each console sends its input for step s+delay, then waits for every player's input for step s. The delay
 *    hides the line's latency.
 *  - Every step lasts the same game time on every console: each record carries how many fields its console took for its
 *    last step, and every console plays the value of the first player present (player 0 while it plays). A game whose
 *    physics scales by its own frame time would otherwise drift from the first image.
 *  - Every NP_SUM_EVERY steps the consoles exchange checksums of their state: np_desync is the first step that differed.
 *  - A console that leaves: the relay forwards everything it sent, then its 'Q' (PROTOCOL.md). So every console knows the
 *    same last step for it: the game ends at the next one, or with np_play_on goes on without it, the same everywhere.
 *
 * Relay frames are [type][length][payload] (PROTOCOL.md). To the relay: 'B' hello, protocol 3:
 * [3][flags][delay, 0: the relay's choice][min][max][NP_DELAY_MAX][ms per step][game id]. From the relay: 'P' [n] in the
 * hall (answered with the same 'P': the relay times the line), 'W' [number][players], 'L' [hall info], 'G' [players]
 * [delay], 'Q' [number of a console that left][its last step lo][hi]. A console's 'I' [step lo][step hi][fields][record]
 * reaches the others grouped by step: 'J' [step lo][step hi], then [sender << 4 | fields][record] for each. Any other
 * frame goes to the other consoles as [type][length+1][sender][payload]:
 *   'H' [step lo][step hi][NP_SUMS x 4 bytes]    checksums after a step (little endian)
 *   'S' [data]                                   np_share, from player 0
 * On the link cable (nlpipe.c), 'I' comes as such, [sender][step lo][step hi][fields][record].
 */

#if NP_DELAY_MAX <= 7
#define NP_RING      16                 /* records kept per player: 2 * delay + 2 steps at least */
#elif NP_DELAY_MAX <= 15
#define NP_RING      32
#else
#define NP_RING      64
#endif
#define NP_SRING     4                  /* checksums kept per player */

/* What the others can send while this console does not read (a level load): 2 * delay + 2 records each, and a few
   checks, 'Q' and 'S'. netlink.c must hold it: raise NL_RX_BYTES if this fails */
#define NP_RX_NEED   ((NP_MAXP - 1) * ((2 * NP_DELAY_MAX + 2) * (6 + NP_REC_BYTES) + 2 * (6 + 4 * NP_SUMS) + 3) + 257)

/* the settings fit the relay's frames (254 payload bytes, one taken by the sender), the rings and the relay's seats */
typedef char npCheckRec[(NP_REC_BYTES >= 1 && 3 + NP_REC_BYTES <= 254) ? 1 : -1];
typedef char npCheckSums[(NP_SUMS >= 1 && 2 + 4 * NP_SUMS <= 254) ? 1 : -1];
typedef char npCheckDelay[(NP_DELAY >= 0 && NP_DELAY <= NP_DELAY_MAX && NP_DELAY_MAX >= 1 && NP_DELAY_MAX <= 31) ? 1 : -1];
typedef char npCheckPlayers[(NP_MAXP >= 2 && NP_MAXP <= 16) ? 1 : -1];
typedef char npCheckRx[(NP_RX_NEED <= NL_RX_BYTES) ? 1 : -1];

int np_on, np_players, np_local, np_step_n, np_desync = -1, np_desync_which, np_sums_checked, np_end, np_fail, np_bot;
int np_delay = NP_DELAY, np_play_on, np_hello_wait = NP_HELLO_WAIT, np_step_ms = NP_STEP_MS, np_game_delay;
int (*np_waiting)(int fields);
unsigned long np_waited;
unsigned char np_hall[5];

static unsigned char npRecs[NP_MAXP][NP_RING][NP_REC_BYTES];
static unsigned char npRecFields[NP_MAXP][NP_RING];
static int npRecStep[NP_MAXP][NP_RING];
static const unsigned char npZero[NP_REC_BYTES] = {0};
static int npCur;                       /* the step np_step returned last */
static int npD;                         /* this game's delay (0 until the relay's 'G' gives it, when it chooses) */
static int npLast[NP_MAXP];             /* the last step whose record came from each player */
static unsigned char npGone[NP_MAXP];   /* its 'Q' came: it has no record after npLast */
static int npLost0;                     /* nl_lost once connected */

static int npSumStep[NP_MAXP][NP_SRING];
static unsigned long npSumVal[NP_MAXP][NP_SRING][NP_SUMS];

static unsigned char npShared[254];
static int npSharedLen;                 /* -1: player 0's 'S' has not come */

static unsigned char npIn[600];         /* received, not yet a whole frame */
static int npInLen, npWelcome, npGo;

static int (*npIdleFn)(int);
static int npIdleState;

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

/* player p plays step s with a record of its own */
static int npPresent(int p, int s)
{
    return p == np_local || !npGone[p] || s <= npLast[p];
}

/* a frame that cannot be: a byte was lost, or the other disc is not the same game */
static void npGarbled(void)
{
    if (!np_end)
        np_end = NP_END_LOST;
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

/* another player's record for step s */
static void npRecord(int sender, int s, int fields, const unsigned char *rec)
{
    int slot = s & (NP_RING - 1);
    /* waiting at step n, this console has sent records up to n + delay; another can then enter step n + delay + 1 and
       send its record for n + 2 * delay + 1. Every record before n has come */
    if (sender >= np_players || sender == npWelcome || s < np_step_n || s > np_step_n + 2 * npD + 1)
    {
        npGarbled();
        return;
    }
    npRecStep[sender][slot] = s;
    npRecFields[sender][slot] = (unsigned char)fields;
    npCopy(npRecs[sender][slot], rec, NP_REC_BYTES);
    if (s > npLast[sender])
        npLast[sender] = s;
}

static void npFrame(int type, const unsigned char *p, int n)
{
    int k, s, slot;
    switch (type)
    {
        case 'P':                       /* the relay times the line: the same frame back, at once */
            if (!npGo && n == 1)
                npSend('P', p, 1);
            break;
        case 'W':
            if (n >= 1)
                npWelcome = p[0];       /* the last one before 'G' is final */
            break;
        case 'G':                       /* [players][delay] */
            if (n >= 1)
            {
                np_players = p[0];
                npD = n >= 2 ? p[1] : 0;    /* checked by np_connect */
                npGo = 1;
            }
            break;
        case 'L':
            if (n >= 5)
                npCopy(np_hall, p, 5);
            break;
        case 'Q':                       /* [number][its last step lo][hi]: its records up to there are still played */
            if (npGo && n >= 1 && p[0] < np_players && p[0] != npWelcome)
            {
                npGone[p[0]] = 1;
                if (n >= 3 && (s = npFull(p[1] | (p[2] << 8))) > npLast[p[0]])
                    npLast[p[0]] = s;   /* they may come after the 'Q', grouped with later records of the others */
            }
            break;
        case 'J':                       /* [step lo][step hi], then [sender << 4 | fields][record] per player */
            if (!npGo)
                break;
            if (n < 2 || (n - 2) % (1 + NP_REC_BYTES))
            {
                npGarbled();
                break;
            }
            s = npFull(p[0] | (p[1] << 8));
            for (k = 2; k < n && !np_end; k += 1 + NP_REC_BYTES)
                npRecord(p[k] >> 4, s, p[k] & 15, p + k + 1);
            break;
        case 'I':                       /* the cable: [sender][step lo][step hi][fields][record] */
            if (!npGo)
                break;
            if (n != 4 + NP_REC_BYTES)
            {
                npGarbled();
                break;
            }
            npRecord(p[0], npFull(p[1] | (p[2] << 8)), p[3], p + 4);
            break;
        case 'H':                       /* [sender][step lo][step hi][sums] */
            if (!npGo)
                break;
            if (n != 3 + 4 * NP_SUMS || p[0] >= np_players || p[0] == npWelcome)
            {
                npGarbled();
                break;
            }
            s = npFull(p[1] | (p[2] << 8));
            slot = (s / NP_SUM_EVERY) & (NP_SRING - 1);
            npSumStep[p[0]][slot] = s;
            for (k = 0; k < NP_SUMS; k++)
                npSumVal[p[0]][slot][k] = npGet32(p + 3 + 4 * k);
            npSumCompare(p[0], slot);
            break;
        case 'S':                       /* [sender][data] */
            if (npGo && n >= 1 && p[0] == 0 && npWelcome != 0 && npSharedLen < 0)
            {
                npSharedLen = n - 1;
                npCopy(npShared, p + 1, n - 1);
            }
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
    if (npGo && nl_lost != npLost0)
        npGarbled();
}

static void npReset(void)
{
    int p, s;
    np_on = np_end = np_fail = npGo = npWelcome = npInLen = npD = np_game_delay = 0;
    np_players = np_local = np_step_n = npCur = 0;
    np_desync = -1;
    np_desync_which = np_sums_checked = 0;
    np_waited = 0;
    npSharedLen = -1;
    for (s = 0; s < 4; s++)
        np_hall[s] = 0;
    np_hall[4] = 255;
    for (p = 0; p < NP_MAXP; p++)
    {
        npLast[p] = -1;
        npGone[p] = 0;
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

static int npNlIdle(void)               /* the game's idle while netlink.c waits */
{
    return npIdleFn(npIdleState);
}

static int npNoGame(int why)
{
    nl_close();
    np_fail = why;
    return 0;
}

int np_connect(const char *number, const char *game_id, int min_players, int max_players, int (*idle)(int state))
{
    unsigned char b[7 + 16];
    int n = 0, ok, why, ask;
    unsigned long t0, last;
    npReset();
    ask = np_delay < 1 ? 0 : np_delay > NP_DELAY_MAX ? NP_DELAY_MAX : np_delay;
    max_players = max_players < 2 ? 2 : max_players > NP_MAXP ? NP_MAXP : max_players;
    min_players = min_players < 2 ? 2 : min_players > max_players ? max_players : min_players;
    last = nl_fields - 1;
    if (npIdle(idle, NP_ST_MODEM, &last))
        return -1;
    npIdleFn = idle;
    npIdleState = NP_ST_MODEM;
    nl_idle = npNlIdle;
    ok = nl_open();
    if (ok)
    {
        npIdleState = NP_ST_DIAL;
        ok = nl_dial(number);
    }
    nl_idle = 0;
    if (!ok)
    {
        why = nl_error;
        nl_close();
        if (why == NL_ERR_CANCELLED)
            return -1;
        np_fail = why;
        return 0;
    }
    npLost0 = nl_lost;
    t0 = nl_fields;                     /* a DreamPi empties its serial input after CONNECT: a hello sent then is lost */
    while ((long)(nl_fields - t0) < np_hello_wait)
    {
        if (npIdle(idle, NP_ST_DIAL, &last))
        {
            nl_close();
            return -1;
        }
        if (!nl_connected())
            return npNoGame(NP_FAIL_RELAY);
    }
    while (n < 16 && game_id[n])
    {
        b[7 + n] = (unsigned char)game_id[n];
        n++;
    }
    b[0] = 3;                           /* protocol 3 */
    b[1] = np_bot ? 1 : 0;
    b[2] = (unsigned char)ask;
    b[3] = (unsigned char)min_players;
    b[4] = (unsigned char)max_players;
    b[5] = NP_DELAY_MAX;
    b[6] = (unsigned char)(np_step_ms < 1 ? 1 : np_step_ms > 255 ? 255 : np_step_ms);
    npSend('B', b, 7 + n);
    t0 = nl_fields;
    while (!npGo)
    {
        if (npIdle(idle, NP_ST_HALL, &last))
        {
            nl_close();
            return -1;
        }
        npPump();
        if (npGo)
            break;
        if (nl_lost != npLost0)
            return npNoGame(NP_FAIL_LOST);
        if (!nl_connected())
            return npNoGame(NP_FAIL_RELAY);
        if ((long)(nl_fields - t0) > 60L * NP_HALL_SECONDS)
            return npNoGame(NP_FAIL_HALL);
    }
    if (np_players < 2 || np_players > max_players || npWelcome >= np_players || npD < 1 || npD > NP_DELAY_MAX ||
        (ask && npD != ask))
        return npNoGame(NP_FAIL_RELAY);
    np_game_delay = npD;
    np_local = npWelcome;
    np_on = 1;
    return 1;
}

/* while np_step or np_share waits: 1 = the game must end (np_end says why) */
static int npStuck(unsigned long t0, unsigned long *last)
{
    if (!np_end)
    {
        if (!nl_connected())
            np_end = NP_END_LINE;
        else if ((long)(nl_fields - t0) > 60L * NP_SILENT_SECONDS)
            np_end = NP_END_SILENT;
        else if (np_waiting && nl_fields != *last)
        {
            *last = nl_fields;
            if (np_waiting((int)(nl_fields - t0)))
                np_end = NP_END_QUIT;
        }
    }
    return np_end != 0;
}

int np_share(void *data, int n)
{
    unsigned long t0 = nl_fields, last = t0;
    if (!np_on || np_end)
        return 0;
    n = n < 0 ? 0 : n > 254 ? 254 : n;
    if (np_local == 0)
    {
        npSend('S', data, n);
        return 1;
    }
    for (;;)
    {
        npPump();
        if (npSharedLen >= 0)
        {
            npCopy(data, npShared, npSharedLen < n ? npSharedLen : n);
            return 1;
        }
        if (npGone[0] && !np_end)
            np_end = NP_END_LEFT;
        if (npStuck(t0, &last))
            return 0;
    }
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
    unsigned long t0 = nl_fields, last = t0;
    if (!np_on || np_end)
        return 0;
    fields = fields < 1 ? 1 : fields > 255 ? 255 : fields;
    if (s == 0)
        for (p = 0; p < npD; p++)
            npSendRec(p, rec, fields);
    npSendRec(s + npD, rec, fields);
    for (;;)
    {
        npPump();
        if (np_end)
            return 0;
        for (all = 1, p = 0; p < np_players; p++)
            if (npRecStep[p][slot] != s && npPresent(p, s))
                all = 0;
        if (all)
            break;
        if (npStuck(t0, &last))
            return 0;
    }
    if (!np_play_on)
        for (p = 0; p < np_players; p++)
            if (!npPresent(p, s))
            {
                np_end = NP_END_LEFT;   /* the first step a console that left did not send */
                return 0;
            }
    np_waited += nl_fields - t0;
    npCur = s;
    np_step_n++;
    for (p = 0; !npPresent(p, s); p++)  /* the first player present (this console at worst) gives the length */
        ;
    f = npRecFields[p][slot];
    return f < 1 ? 1 : f > 10 ? 10 : f;
}

int np_present(int player)
{
    return np_on && player >= 0 && player < np_players && npPresent(player, npCur);
}

const unsigned char *np_ahead(int k)
{
    int s = npCur + k, slot = s & (NP_RING - 1);
    if (!np_on || k < 1 || k > npD || npRecStep[np_local][slot] != s)
        return npZero;
    return npRecs[np_local][slot];
}

const unsigned char *np_rec(int player)
{
    int slot = npCur & (NP_RING - 1);
    if (!np_present(player) || npRecStep[player][slot] != npCur)
        return npZero;
    return npRecs[player][slot];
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
