#include "netlink.h"

/*
 * netlink.c: the Sega NetLink modem as a byte pipe (nl_netlink), and the nl_* functions, which go through the link the
 * game chose (nl_use, netlink.h).
 *
 * Hardware (Yabause's netlink.c, the Disasteroids NetLink driver):
 *  - a 16550 UART on the A-bus at 0x25895001, one register every 4 bytes;
 *  - powered by SMPC command 0x0A (0x0B: off), which SGL's slRequestCommand cannot send;
 *  - 0xFF must be written to 0x2582503D after every register access (undocumented, needed on a console);
 *  - 115200 / divisor baud: 28800 (divisor 4), 14400 at most on a Japanese NetLink;
 *  - its interrupt is the A-bus one, SCU vector 0x5C. The receive FIFO holds 16 bytes, about 5.5 ms of line: from the
 *    dial on, the interrupt moves them to nlRx whatever the game is doing (polling would lose bytes while the game
 *    draws, loads, or waits in nl_idle). The AT dialog before that is polled: its answers are a few bytes.
 * Interrupts go through the BIOS, as in SGL's SEGA_SYS.H and Yaul: calls at 0x06000300 (set a handler), 0x06000304 (get
 * it) and 0x06000344 (change the SCU's interrupt mask); the mask itself is a variable at 0x06000348.
 */

typedef void (*nlHandler)(void);
#define BIOS_SET_IRQ(n, h)   ((**(void (**)(unsigned long, nlHandler))0x06000300)((n), (h)))
#define BIOS_GET_IRQ(n)      ((**(nlHandler (**)(unsigned long))0x06000304)(n))
#define BIOS_MASK(and_, or_) ((**(void (**)(unsigned long, unsigned long))0x06000344)((and_), (or_)))  /* IMS = IMS & and | or */
#define BIOS_MASK_NOW        (*(volatile unsigned long *)0x06000348)   /* the BIOS keeps the mask here (IMS is write-only) */
#define IRQ_OFF(m)           BIOS_MASK(~0ul, (m))           /* a set bit of the SCU's IMS masks its interrupt */
#define IRQ_ON(m)            BIOS_MASK(~(unsigned long)(m), 0)
#define IRQ_VBLANK           ((1ul << 0) | (1ul << 1))      /* V-blank in and out */
#define IRQ_ABUS             (1ul << 15)

#define NL_REG(n)    (*(volatile unsigned char *)(0x25895001 + 4 * (n)))
#define NL_QUIRK     (*(volatile unsigned char *)0x2582503D)
#define NL_RBR 0     /* RBR, THR, DLL */
#define NL_THR 0
#define NL_DLL 0
#define NL_IER 1     /* IER, DLM */
#define NL_DLM 1
#define NL_FCR 2     /* FCR when written, IIR when read */
#define NL_LCR 3
#define NL_MCR 4
#define NL_LSR 5
#define NL_MSR 6
#define NL_SCR 7
#define NL_VEC       0x5c
#define NL_IACK      (*(volatile unsigned long *)0x25fe00a8)   /* SCU A-bus interrupt acknowledge */
#define SMPC_COMREG  (*(volatile unsigned char *)0x2010001F)
#define SMPC_SF      (*(volatile unsigned char *)0x20100063)

typedef char nlCheckRx[(NL_RX_BYTES >= 64 && (NL_RX_BYTES & (NL_RX_BYTES - 1)) == 0) ? 1 : -1];  /* powers of two */
typedef char nlCheckTx[(NL_TX_BYTES >= 64 && (NL_TX_BYTES & (NL_TX_BYTES - 1)) == 0) ? 1 : -1];

volatile unsigned long nl_fields;
int (*nl_idle)(void);
int nl_baud, nl_error;
volatile int nl_bytes_in, nl_lost;

static int nlState;                     /* 0 off, 1 powered on, 2 connected */
static volatile int nlArmed;            /* the interrupt takes received bytes into nlRx */
static unsigned char nlRx[NL_RX_BYTES], nlTx[NL_TX_BYTES];
static volatile int nlRxHead, nlRxTail, nlTxHead, nlTxTail;
static volatile int nlTxOn;             /* the THRE interrupt is on: nlTx holds bytes */
static int nlFifo = 1;                  /* bytes the transmit FIFO takes at a THRE: 16 on a 16550 */
static nlHandler nlIsrWas;

void nl_vblank(void)
{
    nl_fields = nl_fields + 1;         /* not ++: C++20 deprecates it on a volatile */
}

static unsigned char nlGet(int r)
{
    unsigned char v = NL_REG(r);
    NL_QUIRK = 0xff;
    return v;
}

static void nlSet(int r, unsigned char v)
{
    NL_REG(r) = v;
    NL_QUIRK = 0xff;
}

static unsigned char nlLsr(void)
{
    unsigned char v = nlGet(NL_LSR);
    if (v & 2)
        nl_lost = nl_lost + 1;          /* overrun: a byte came to a full FIFO */
    return v;
}

/* the SDKs send the pads' INTBACK from a V-blank interrupt: masked so the two SMPC commands never cross. With the
   V-blank masked the field clock stops, so the waits count turns: a last resort, the SMPC answers long before */
static void nlSmpc(int c)
{
    unsigned long was = BIOS_MASK_NOW & IRQ_VBLANK;
    int t;
    IRQ_OFF(IRQ_VBLANK);
    for (t = 0; (SMPC_SF & 1) && t < 1000000; t++)
        ;
    SMPC_SF = 1;
    SMPC_COMREG = (unsigned char)c;
    for (t = 0; (SMPC_SF & 1) && t < 1000000; t++)
        ;
    BIOS_MASK(~IRQ_VBLANK, was);        /* as they were: a V-blank the SDK keeps masked has no handler */
}

/* nl_idle once a field: 1 = the game cancels */
static int nlTick(unsigned long *last)
{
    if (nl_fields == *last)
        return 0;
    *last = nl_fields;
    return nl_idle && nl_idle();
}

/* 1 = cancelled (only when `hooked`) */
static int nlWaitFields(int n, int hooked)
{
    unsigned long t0 = nl_fields, last = t0;
    while ((int)(nl_fields - t0) < n)
        if (hooked && nlTick(&last))
            return 1;
    return 0;
}

/* the receive FIFO into nlRx */
static void nlTake(void)
{
    int n;
    for (n = 0; n < 64 && (nlLsr() & 1); n++)
    {
        int h = (nlRxHead + 1) & (NL_RX_BYTES - 1);
        unsigned char b = nlGet(NL_RBR);
        if (h == nlRxTail)
        {
            nl_lost = nl_lost + 1;
            continue;
        }
        nlRx[nlRxHead] = b;
        nlRxHead = h;
        nl_bytes_in = nl_bytes_in + 1;
    }
}

static void nlIsr(void)
{
    int n, k;
    for (n = 0; n < 8; n++)             /* every pending cause, highest first */
    {
        unsigned char iir = nlGet(NL_FCR);
        if (iir & 1)
            break;
        switch (iir & 0x0e)
        {
            case 0x02:                  /* transmit FIFO empty: refill it from nlTx */
                for (k = 0; k < nlFifo && nlTxTail != nlTxHead; k++)
                {
                    nlSet(NL_THR, nlTx[nlTxTail]);
                    nlTxTail = (nlTxTail + 1) & (NL_TX_BYTES - 1);
                }
                if (nlTxTail == nlTxHead)
                {
                    nlTxOn = 0;
                    nlSet(NL_IER, 0x05);
                }
                break;
            case 0x06:                  /* line status */
                nlLsr();
                break;
            default:                    /* received data, or its timeout */
                nlTake();
                break;
        }
    }
    NL_IACK = 1;
}

static void nlIrqArm(int on)
{
    if (on)
    {
        nlIsrWas = BIOS_GET_IRQ(NL_VEC);
        BIOS_SET_IRQ(NL_VEC, nlIsr);
        nlSet(NL_FCR, 0x01);            /* FIFOs on but not cleared (bytes may be waiting), interrupt at the first byte */
        nlSet(NL_MCR, 0x0b);            /* DTR, RTS, OUT2 */
        nlTxHead = 0;
        nlTxTail = 0;
        nlTxOn = 0;
        nlArmed = 1;
        nlSet(NL_IER, 0x05);            /* received data, line status; THRE only while nlTx holds bytes */
        NL_IACK = 1;
        IRQ_ON(IRQ_ABUS);
    }
    else
    {
        IRQ_OFF(IRQ_ABUS);
        nlSet(NL_IER, 0);
        BIOS_SET_IRQ(NL_VEC, nlIsrWas);
        nlArmed = 0;
    }
}

/* the THRE interrupt on when bytes wait */
static void nlKick(void)
{
    IRQ_OFF(IRQ_ABUS);
    if (!nlTxOn && nlTxTail != nlTxHead)
    {
        nlTxOn = 1;
        nlSet(NL_IER, 0x07);            /* comes at once: the transmit FIFO is empty */
    }
    IRQ_ON(IRQ_ABUS);
}

static int nlmRecv(void *data, int max)
{
    unsigned char *d = (unsigned char *)data;
    int n = 0;
    while (n < max && nlRxTail != nlRxHead)
    {
        d[n++] = nlRx[nlRxTail];
        nlRxTail = (nlRxTail + 1) & (NL_RX_BYTES - 1);
    }
    return n;
}

static int nlmSend(const void *data, int n)
{
    const unsigned char *d = (const unsigned char *)data;
    int i;
    if (nlState != 2)
        return 0;
    for (i = 0; i < n; i++)
    {
        int h = (nlTxHead + 1) & (NL_TX_BYTES - 1);
        if (h == nlTxTail)
        {
            unsigned long t0 = nl_fields;
            nlKick();
            while (h == nlTxTail && (int)(nl_fields - t0) < 120)
                ;
            if (h == nlTxTail)
                return i;               /* never drained in 2 s: give up rather than overwrite */
        }
        nlTx[nlTxHead] = d[i];
        nlTxHead = h;
    }
    nlKick();
    return n;
}

/* the AT dialog: the modem's answers are polled into nlRx until the dial arms the interrupt */
static int nlGetc(void)
{
    unsigned char c;
    if (!nlArmed && nlRxTail == nlRxHead)
        nlTake();
    if (nlRxTail == nlRxHead)
        return -1;
    c = nlRx[nlRxTail];
    nlRxTail = (nlRxTail + 1) & (NL_RX_BYTES - 1);
    return c;
}

static void nlSendStr(const char *s)
{
    int t;
    for (; *s; s++)
    {
        for (t = 0; !(nlLsr() & 0x20) && t < 100000; t++)
            if (!nlArmed)
                nlTake();
        nlSet(NL_THR, (unsigned char)*s);
        if (!nlArmed)
            nlTake();
    }
}

static int nlStartsWith(const char *s, const char *p)
{
    while (*p)
        if (*s++ != *p++)
            return 0;
    return 1;
}

/* 1 = a line starting with `want` came within `fields` fields. 0: nl_error says why (`timeout` if nothing came) */
static int nlAnswer(const char *want, int fields, int timeout)
{
    static const char *const fail[4] = {"ERROR", "NO CARRIER", "BUSY", "NO DIALTONE"};
    static const int why[4] = {NL_ERR_NO_MODEM, NL_ERR_NO_ANSWER, NL_ERR_BUSY, NL_ERR_NO_DIALTONE};
    char line[48];
    int len = 0, c, i;
    unsigned long t0 = nl_fields, last = t0;
    while ((int)(nl_fields - t0) < fields)
    {
        if (nlTick(&last))
        {
            nl_error = NL_ERR_CANCELLED;
            return 0;
        }
        while ((c = nlGetc()) >= 0)
        {
            if (c != '\r' && c != '\n')
            {
                if (len < (int)sizeof(line) - 1)
                    line[len++] = (char)c;
                continue;
            }
            line[len] = 0;
            if (len && nlStartsWith(line, want))
                return 1;
            for (i = 0; i < 4; i++)
                if (nlStartsWith(line, fail[i]))
                {
                    nl_error = why[i];
                    return 0;
                }
            len = 0;
        }
    }
    nl_error = timeout;
    return 0;
}

static int nlAt(const char *cmd, int fields)
{
    nlRxHead = 0;
    nlRxTail = 0;
    nlSendStr(cmd);
    nlSendStr("\r");
    return nlAnswer("OK", fields, NL_ERR_NO_MODEM);
}

static int nlOpenFails(int why)
{
    nlSet(NL_MCR, 0x00);
    nlSmpc(0x0B);                       /* off again */
    nlState = nl_baud = 0;
    nl_error = why;
    return 0;
}

static int nlmOpen(void)
{
    static const unsigned char divisor[2] = {4, 8};     /* 28800, 14400 baud */
    static const char *const setup[4] = {"ATZ", "ATE0", "ATV1", "AT&K3"};   /* reset, no echo, answers in words, RTS/CTS */
    int d, i;
    nl_error = nl_baud = 0;
    nlState = 1;
    nlSmpc(0x0B);                       /* off, then on: the modem boots from its EEPROM (~700 ms) */
    if (nlWaitFields(6, 1))
        return nlOpenFails(NL_ERR_CANCELLED);
    nlSmpc(0x0A);
    if (nlWaitFields(42, 1))
        return nlOpenFails(NL_ERR_CANCELLED);
    for (d = 0; d < 2 && !nl_baud; d++)
    {
        nlSet(NL_LCR, 0x80);            /* DLAB: set the divisor */
        nlSet(NL_DLL, divisor[d]);
        nlSet(NL_DLM, 0);
        nlSet(NL_LCR, 0x03);            /* 8N1 */
        nlSet(NL_FCR, 0x07);            /* FIFOs on and cleared */
        nlSet(NL_IER, 0);
        nlSet(NL_MCR, 0x03);            /* DTR, RTS */
        if (!d)
        {
            nlSet(NL_SCR, 0x55);        /* no NetLink in the slot: nothing holds the value */
            if (nlGet(NL_SCR) != 0x55)
                return nlOpenFails(NL_ERR_NO_NETLINK);
            nlFifo = (nlGet(NL_FCR) & 0xc0) == 0xc0 ? 16 : 1;
        }
        if (nlWaitFields(6, 1))
            return nlOpenFails(NL_ERR_CANCELLED);
        if (nlAt("AT", 60) || (nl_error != NL_ERR_CANCELLED && nlAt("AT", 60)))
            nl_baud = d ? 14400 : 28800;
        else if (nl_error == NL_ERR_CANCELLED)
            return nlOpenFails(NL_ERR_CANCELLED);
    }
    if (!nl_baud)
        return nlOpenFails(NL_ERR_NO_MODEM);
    for (i = 0; i < 4; i++)             /* their answers do not matter, but a cancel does */
        if (!nlAt(setup[i], i ? 60 : 120) && nl_error == NL_ERR_CANCELLED)
            return nlOpenFails(NL_ERR_CANCELLED);
    nl_error = 0;
    return 1;
}

static int nlmDial(const char *number)
{
    unsigned long t0;
    nl_error = 0;
    if (nlState != 1 || !nl_baud)
    {
        nl_error = NL_ERR_NO_MODEM;
        return 0;
    }
    nlRxHead = 0;
    nlRxTail = 0;
    nl_bytes_in = 0;
    nlSendStr("ATDT");
    nlSendStr(number);
    nlSendStr("\r");
    nlIrqArm(1);                        /* the answer, and the relay after it, come by interrupt: nl_idle may be slow */
    if (!nlAnswer("CONNECT", 60 * 40, NL_ERR_NO_ANSWER))
    {
        if (nl_error == NL_ERR_CANCELLED)
            nlSendStr("\r");            /* any character stops a modem that dials; nl_close then hangs up */
        nlIrqArm(0);
        return 0;
    }
    /* nlAnswer stopped at the '\r' of "CONNECT 28800\r\n": drop the '\n', or it would read as the first byte of data.
       What follows it (the relay may already speak) stays in nlRx */
    t0 = nl_fields;
    while (nlRxTail == nlRxHead && (int)(nl_fields - t0) < 10)
        ;
    if (nlRxTail != nlRxHead && nlRx[nlRxTail] == '\n')
        nlRxTail = (nlRxTail + 1) & (NL_RX_BYTES - 1);
    nlState = 2;
    return 1;
}

static int nlmConnected(void)
{
    return nlState == 2 && (nlGet(NL_MSR) & 0x80);    /* carrier detect */
}

static void nlmClose(void)
{
    unsigned long t0 = nl_fields;
    if (nlState == 2)                   /* what is queued goes out first (the last records of a game), then a little
                                           time for the modem to pass it to the line */
    {
        nlKick();
        while ((nlTxTail != nlTxHead || !(nlGet(NL_LSR) & 0x40)) && (int)(nl_fields - t0) < 60)
            ;
        nlWaitFields(10, 0);
    }
    if (nlArmed)
        nlIrqArm(0);
    if (nlState)
    {
        nlSet(NL_MCR, 0x00);            /* DTR down: hang up */
        nlWaitFields(60, 0);
        nlSmpc(0x0B);
    }
    nlState = 0;
}

/* ---- the link the nl_* functions go through -------------------------------------------------------------------- */

const nl_link nl_netlink = {"netlink", nlmOpen, nlmDial, nlmConnected, nlmSend, nlmRecv, nlmClose};
const nl_link *nl_use;
static const nl_link *nlNow;            /* the link nl_open opened (nl_use may change meanwhile) */

int nl_open(void)
{
    if (nlNow)
        nl_close();
    nlNow = nl_use ? nl_use : &nl_netlink;
    nl_error = nl_baud = 0;
    return nlNow->open();
}

int nl_dial(const char *number)
{
    nl_error = nlNow ? 0 : NL_ERR_NO_MODEM;
    return nlNow ? nlNow->dial(number) : 0;
}

int nl_connected(void)
{
    return nlNow && nlNow->connected();
}

int nl_send(const void *data, int n)
{
    return nlNow ? nlNow->send(data, n) : 0;
}

int nl_recv(void *data, int max)
{
    return nlNow ? nlNow->recv(data, max) : 0;
}

void nl_close(void)
{
    if (nlNow)
        nlNow->close();
    nlNow = 0;
}
