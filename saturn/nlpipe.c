#include "nlpipe.h"

/*
 * nlpipe.c: over a plain byte pipe, two protocols that need no modem.
 *
 * The call to a PC bridge (bridge/serial_bridge.py; Aguzzino's discs speak it too):
 *  - the console sends "AGZCALL1", again every second, until the bridge answers "AGZw" (it is there and joins the relay),
 *    3 s at most: no bridge, or no cartridge (its bus then reads anything), is known in 3 s, not after a modem's 40.
 *  - then it waits, 15 s at most, for "AGZo" (the relay took it: from the next byte on, the pipe carries the relay's
 *    frames both ways, untouched, as after a modem's CONNECT), "AGZu" (the relay cannot be reached) or "AGZr" (it refused
 *    the bridge's secret).
 *  - the line's end, either way: a frame of type 0 and length 0, a type no frame has. The bridge sends it when the relay
 *    closes; the console when it hangs up, and the bridge then leaves the relay, which tells the others ('Q').
 *
 * The link cable: two consoles, no relay and no PC, so each plays the relay's part for the other.
 *  - the call: each sends "AGZ1" and a number of 4 bytes every 100 ms, until it has the other's; then "AGZ2" and its number,
 *    once. Every byte after the other's "AGZ2" is a frame. The lower number (of the two "AGZ2") is player 0. A console
 *    that receives its own number draws another.
 *  - the hellos: each console's 'B' goes to the other as it is. The game starts when both are alike (protocol 2, the same
 *    delay and game id, two players allowed): each console makes the relay's 'W' and 'G' itself. Unlike, the line closes:
 *    the other console plays another game, or other settings.
 *  - then the other console's frames, [type][length][payload], are given to netplay.c as the relay gives them,
 *    [type][length + 1][sender][payload], and its line's end (type 0, length 0) as the relay's 'Q'.
 */

#define NLP_CALL_FIELDS   60            /* "AGZCALL1" again every second */
#define NLP_BRIDGE_FIELDS (60 * 3)      /* for "AGZw" */
#define NLP_RELAY_FIELDS  (60 * 15)     /* then for "AGZo" */
#define NLP_CABLE_FIELDS  (60 * 60)     /* for the other console */

/* nl_idle once a field: 1 = the game cancels */
static int nlpTick(unsigned long *last)
{
    if (nl_fields == *last)
        return 0;
    *last = nl_fields;
    return nl_idle && nl_idle();
}

static int nlpIs(const unsigned char *w, const char *s, int n)
{
    int i;
    for (i = 0; i < n; i++)
        if (w[i] != (unsigned char)s[i])
            return 0;
    return 1;
}

static void nlpPut(nl_pipe *p, const unsigned char *d, int n)
{
    int i;
    for (i = 0; i < n && p->out_n < (int)sizeof(p->out); i++)
        p->out[p->out_n++] = d[i];
}

/* ---- the PC bridge ---------------------------------------------------------------------------------------------- */

int nlp_pc_call(nl_pipe *p)
{
    static const unsigned char call[8] = {'A', 'G', 'Z', 'C', 'A', 'L', 'L', '1'};
    unsigned char w[4] = {0, 0, 0, 0};
    unsigned long t0 = nl_fields, sent = nl_fields - NLP_CALL_FIELDS, last = nl_fields;
    int joining = 0, b, k;
    p->cable = 0;
    p->closed = 1;
    for (;;)
    {
        if (!joining && (long)(nl_fields - sent) >= NLP_CALL_FIELDS)
        {
            p->put(call, 8);
            sent = nl_fields;
        }
        if ((long)(nl_fields - t0) >= (joining ? NLP_RELAY_FIELDS : NLP_BRIDGE_FIELDS))
        {
            nl_error = joining ? NL_ERR_RELAY : NL_ERR_NO_ANSWER;
            return 0;
        }
        if (nlpTick(&last))
        {
            nl_error = NL_ERR_CANCELLED;
            return 0;
        }
        for (k = 0; k < 64 && (b = p->get()) >= 0; k++)  /* 64 a turn: with no cartridge the bus may read "a byte" for ever */
        {
            w[0] = w[1];
            w[1] = w[2];
            w[2] = w[3];
            w[3] = (unsigned char)b;
            if (!nlpIs(w, "AGZ", 3))
                continue;
            if (w[3] == 'w' && !joining)
            {
                joining = 1;            /* the bridge is there: 15 s for the relay from now */
                t0 = nl_fields;
            }
            else if (joining && w[3] == 'o')
            {
                p->at = 0;
                p->closed = 0;
                return 1;
            }
            else if (joining && (w[3] == 'u' || w[3] == 'r'))
            {
                nl_error = NL_ERR_RELAY;
                return 0;
            }
        }
    }
}

/* a byte from the bridge once the relay joined: 1 it is the game's, 0 the line's end (taken out) */
static int nlpFilter(nl_pipe *p, unsigned char b)
{
    if (p->at == 0)
    {
        p->type = b;
        p->at = 1;
        return p->type != 0;
    }
    if (p->at == 1)
    {
        p->left = b;
        p->at = p->left ? 2 : 0;
        if (p->type)
            return 1;
        if (!p->left)
            p->closed = 1;              /* the bridge: the relay has closed */
        return 0;
    }
    if (--p->left == 0)
        p->at = 0;
    return p->type != 0;
}

/* ---- the link cable --------------------------------------------------------------------------------------------- */

int nlp_cable_call(nl_pipe *p)
{
    unsigned char w[8] = {0}, me[8];
    unsigned long mine = (p->seed ^ 0x9e3779b9ul) & 0xfffffffful, theirs;
    unsigned long t0 = nl_fields, sent = nl_fields - 6, last = nl_fields;
    int have = 0, sent2 = 0, n = 0, b, i;
    p->cable = 1;
    p->closed = 1;
    p->started = p->peer_gone = 0;
    p->hello[0] = p->their[0] = 0;
    p->raw_n = p->out_n = 0;
    for (i = 0; i < 4; i++)
        me[4 + i] = (unsigned char)(mine >> (24 - 8 * i));
    while ((long)(nl_fields - t0) < NLP_CABLE_FIELDS)
    {
        if (!have && (long)(nl_fields - sent) >= 6)
        {
            me[0] = 'A'; me[1] = 'G'; me[2] = 'Z'; me[3] = '1';
            p->put(me, 8);
            sent = nl_fields;
        }
        if (nlpTick(&last))
        {
            nl_error = NL_ERR_CANCELLED;
            return 0;
        }
        while ((b = p->get()) >= 0)
        {
            for (i = 0; i < 7; i++)
                w[i] = w[i + 1];
            w[7] = (unsigned char)b;
            if (++n < 8 || !(nlpIs(w, "AGZ1", 4) || nlpIs(w, "AGZ2", 4)))
                continue;
            theirs = ((unsigned long)w[4] << 24) | ((unsigned long)w[5] << 16) | ((unsigned long)w[6] << 8) | w[7];
            if (theirs == mine)
            {
                /* the same draw: two identical consoles (two emulators started alike) draw the same number from the
                   same clocks. Draw again from now, which differs between consoles started apart. (The other may pair
                   with the new number before it sees the old one: then it never draws again, and its number, the old
                   one, is no longer ours.) A cable looped back to its own console would pair it with itself */
                if (!have)
                {
                    mine = (mine * 2654435761ul + nl_fields * 40503ul + (unsigned long)n) & 0xfffffffful;
                    for (i = 0; i < 4; i++)
                        me[4 + i] = (unsigned char)(mine >> (24 - 8 * i));
                }
                continue;
            }
            have = 1;
            if (!sent2)
            {
                me[0] = 'A'; me[1] = 'G'; me[2] = 'Z'; me[3] = '2';
                p->put(me, 8);
                sent2 = 1;
            }
            if (w[3] == '2')
            {
                p->me = mine < theirs ? 0 : 1;
                p->peer = 1 - p->me;
                p->closed = 0;
                return 1;
            }
        }
    }
    nl_error = NL_ERR_NO_ANSWER;
    return 0;
}

/* both hellos known: alike, the relay's 'W' and 'G'; unlike, the line closes */
static void nlpCableStart(nl_pipe *p)
{
    const unsigned char *a = p->hello + 1, *b = p->their + 1;
    int na = p->hello[0] - 1, nb = p->their[0] - 1, i, same;
    unsigned char f[4];
    if (p->started || !p->hello[0] || !p->their[0])
        return;
    same = na >= 5 && na == nb && a[0] == 2 && b[0] == 2 && a[2] == b[2] && a[3] <= 2 && b[3] <= 2 && a[4] >= 2 && b[4] >= 2;
    for (i = 5; same && i < na; i++)
        same = a[i] == b[i];
    if (!same)
    {
        p->closed = 1;
        return;
    }
    p->started = 1;
    f[0] = 'W'; f[1] = 2; f[2] = (unsigned char)p->me; f[3] = 2;
    nlpPut(p, f, 4);
    f[0] = 'G'; f[1] = 1; f[2] = 2;
    nlpPut(p, f, 3);
}

/* the other console's whole frames, as the relay would give them, while out has room for one */
static void nlpCablePump(nl_pipe *p)
{
    unsigned char f[3];
    int b, t, len, i;
    while (p->out_n + 3 + 255 <= (int)sizeof(p->out) && (b = p->get()) >= 0)
    {
        if (p->peer_gone)
            continue;                   /* what it sends after its line's end (a new call) is not this game's */
        p->raw[p->raw_n++] = (unsigned char)b;
        if (p->raw_n < 2 || p->raw_n < 2 + p->raw[1])
            continue;
        t = p->raw[0];
        len = p->raw[1];
        if (t == 0 && len == 0)
        {
            p->peer_gone = 1;           /* it hung up: the relay's 'Q' */
            f[0] = 'Q'; f[1] = 1; f[2] = (unsigned char)p->peer;
            nlpPut(p, f, 3);
        }
        else if (t == 'B' && !p->their[0])
        {
            p->their[0] = (unsigned char)((len > 21 ? 21 : len) + 1);
            for (i = 1; i < p->their[0]; i++)
                p->their[i] = p->raw[1 + i];
            nlpCableStart(p);
        }
        else if (p->started)
        {
            f[0] = (unsigned char)t; f[1] = (unsigned char)(len + 1); f[2] = (unsigned char)p->peer;
            nlpPut(p, f, 3);
            nlpPut(p, p->raw + 2, len);
        }
        p->raw_n = 0;
    }
}

/* ---- either ----------------------------------------------------------------------------------------------------- */

int nlp_recv(nl_pipe *p, void *data, int max)
{
    unsigned char *d = (unsigned char *)data;
    int n = 0, k, b;
    if (!p->cable)
    {
        for (k = 0; n < max && k < 4 * max + 64; k++)
        {
            if ((b = p->get()) < 0)
                break;
            if (!p->closed && nlpFilter(p, (unsigned char)b))
                d[n++] = (unsigned char)b;
        }
        return n;
    }
    nlpCablePump(p);
    n = p->out_n < max ? p->out_n : max;
    for (k = 0; k < n; k++)
        d[k] = p->out[k];
    for (k = n; k < p->out_n; k++)
        p->out[k - n] = p->out[k];
    p->out_n -= n;
    return n;
}

int nlp_send(nl_pipe *p, const void *data, int n)
{
    const unsigned char *d = (const unsigned char *)data;
    int i;
    if (p->closed)
        return 0;
    if (p->cable && !p->hello[0] && n >= 2 && d[0] == 'B' && 2 + d[1] <= n)
    {
        p->hello[0] = (unsigned char)((d[1] > 21 ? 21 : d[1]) + 1);   /* kept to compare with the other's */
        for (i = 1; i < p->hello[0]; i++)
            p->hello[i] = d[1 + i];
    }
    p->put(d, n);
    if (p->cable)
        nlpCableStart(p);
    return n;
}

int nlp_connected(nl_pipe *p)
{
    return !p->closed;
}

void nlp_hangup(nl_pipe *p)
{
    static const unsigned char end[2] = {0, 0};
    if (!p->closed)
    {
        p->put(end, 2);
        p->drain(6);                    /* a tenth of a second at most */
    }
    p->closed = 1;
}
