#include "netlink.h"

/*
 * netlink.c: the Sega NetLink modem as a byte pipe.
 *
 * Hardware (Yabause's netlink.c, the Disasteroids NetLink driver):
 *  - a 16550 UART on the A-bus at 0x25895001, one register every 4 bytes;
 *  - powered by SMPC command 0x0A (0x0B: off), which SGL's slRequestCommand cannot send;
 *  - 0xFF must be written to 0x2582503D after every register access (undocumented, needed on a console);
 *  - 115200 / divisor baud: 28800 (divisor 4), 14400 at most on a Japanese NetLink;
 *  - its interrupt is the A-bus one, SCU vector 0x5C. The receive FIFO holds 16 bytes, about 5.5 ms of line: once
 *    connected, the interrupt moves them to nlRx whatever the game is doing. Polling would lose bytes while the game draws
 *    or loads. The AT dialog before that is polled.
 * Interrupts go through the BIOS, as in SGL's SEGA_SYS.H and Yaul: calls at 0x06000300 (set a handler), 0x06000304 (get
 * it) and 0x06000344 (change the SCU's interrupt mask); the mask itself is a variable at 0x06000348.
 */

#define BIOS_SET_IRQ(n, h)   ((**(void (**)(unsigned long, void *))0x06000300)((n), (h)))
#define BIOS_GET_IRQ(n)      ((**(void *(**)(unsigned long))0x06000304)(n))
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

volatile unsigned long nl_fields;
int nl_baud, nl_bytes_in, nl_lost;

static int nlState;                     /* 0 off, 1 the modem answers, 2 connected */
static unsigned char nlRx[512], nlTx[512];
static volatile int nlRxHead, nlRxTail, nlTxHead, nlTxTail;
static volatile int nlTxOn;             /* the THRE interrupt is on: nlTx holds bytes */
static int nlFifo = 1;                  /* bytes the transmit FIFO takes at a THRE: 16 on a 16550 */
static void *nlIsrWas;

void nl_vblank(void)
{
    nl_fields++;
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
        nl_lost++;                      /* overrun: a byte came to a full FIFO */
    return v;
}

/* the SDKs send the pads' INTBACK from a V-blank interrupt: masked so the two SMPC commands never cross */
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

static void nlWaitFields(int n)
{
    unsigned long t0 = nl_fields;
    while ((int)(nl_fields - t0) < n)
        ;
}

/* the receive FIFO into nlRx */
static void nlTake(void)
{
    int n;
    for (n = 0; n < 64 && (nlLsr() & 1); n++)
    {
        int h = (nlRxHead + 1) & (sizeof(nlRx) - 1);
        unsigned char b = nlGet(NL_RBR);
        if (h == nlRxTail)
        {
            nl_lost++;
            continue;
        }
        nlRx[nlRxHead] = b;
        nlRxHead = h;
        nl_bytes_in++;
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
                    nlTxTail = (nlTxTail + 1) & (sizeof(nlTx) - 1);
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
        BIOS_SET_IRQ(NL_VEC, (void *)nlIsr);
        nlSet(NL_FCR, 0x01);            /* FIFOs on but not cleared (the relay may already speak), interrupt at the first byte */
        nlSet(NL_MCR, 0x0b);            /* DTR, RTS, OUT2 */
        nlTxHead = nlTxTail = nlTxOn = 0;
        nlSet(NL_IER, 0x05);            /* received data, line status; THRE only while nlTx holds bytes */
        NL_IACK = 1;
        IRQ_ON(IRQ_ABUS);
    }
    else
    {
        IRQ_OFF(IRQ_ABUS);
        nlSet(NL_IER, 0);
        BIOS_SET_IRQ(NL_VEC, nlIsrWas);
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

int nl_recv(void *data, int max)
{
    unsigned char *d = (unsigned char *)data;
    int n = 0;
    while (n < max && nlRxTail != nlRxHead)
    {
        d[n++] = nlRx[nlRxTail];
        nlRxTail = (nlRxTail + 1) & (sizeof(nlRx) - 1);
    }
    return n;
}

int nl_send(const void *data, int n)
{
    const unsigned char *d = (const unsigned char *)data;
    int i, t;
    if (nlState != 2)
        return 0;
    for (i = 0; i < n; i++)
    {
        int h = (nlTxHead + 1) & (sizeof(nlTx) - 1);
        if (h == nlTxTail)
        {
            nlKick();
            for (t = 0; h == nlTxTail && t < 1000000; t++)
                ;
            if (h == nlTxTail)
                return i;               /* never drained: give up rather than overwrite */
        }
        nlTx[nlTxHead] = d[i];
        nlTxHead = h;
    }
    nlKick();
    return n;
}

/* the AT dialog, polled: the modem's echo and answers are read into nlRx while a command goes out */
static int nlGetc(void)
{
    unsigned char c;
    if (nlRxTail == nlRxHead)
        nlTake();
    if (nlRxTail == nlRxHead)
        return -1;
    c = nlRx[nlRxTail];
    nlRxTail = (nlRxTail + 1) & (sizeof(nlRx) - 1);
    return c;
}

static void nlSendStr(const char *s)
{
    int t;
    for (; *s; s++)
    {
        for (t = 0; !(nlLsr() & 0x20) && t < 100000; t++)
            nlTake();
        nlSet(NL_THR, (unsigned char)*s);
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

/* 1 = a line starting with `want` came before an error line and within `fields` fields */
static int nlAnswer(const char *want, int fields)
{
    static const char *const fail[4] = {"ERROR", "NO CARRIER", "BUSY", "NO DIALTONE"};
    char line[48];
    int len = 0, c, i;
    unsigned long t0 = nl_fields;
    while ((int)(nl_fields - t0) < fields)
    {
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
                    return 0;
            len = 0;
        }
    }
    return 0;
}

static int nlAt(const char *cmd, int fields)
{
    nlRxHead = nlRxTail = 0;
    nlSendStr(cmd);
    nlSendStr("\r");
    return nlAnswer("OK", fields);
}

int nl_open(void)
{
    static const unsigned char divisor[2] = {4, 8};     /* 28800, 14400 baud */
    int d;
    nlState = nl_baud = 0;
    nlSmpc(0x0B);                       /* off, then on: the modem boots from its EEPROM (~700 ms) */
    nlWaitFields(6);
    nlSmpc(0x0A);
    nlWaitFields(42);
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
                return 0;
            nlFifo = (nlGet(NL_FCR) & 0xc0) == 0xc0 ? 16 : 1;
        }
        nlWaitFields(6);
        nlState = 1;
        if (nlAt("AT", 60) || nlAt("AT", 60))
            nl_baud = d ? 14400 : 28800;
    }
    if (!nl_baud)
    {
        nlState = 0;
        return 0;
    }
    nlAt("ATZ", 120);
    nlAt("ATE0", 60);                   /* no echo */
    nlAt("ATV1", 60);                   /* answers in words */
    nlAt("AT&K3", 60);                  /* RTS/CTS flow control */
    return 1;
}

int nl_dial(const char *number)
{
    unsigned long t0;
    if (nlState < 1)
        return 0;
    nlRxHead = nlRxTail = 0;
    nl_bytes_in = 0;
    nlSendStr("ATDT");
    nlSendStr(number);
    nlSendStr("\r");
    if (!nlAnswer("CONNECT", 60 * 40))
        return 0;
    /* nlAnswer stopped at the '\r' of "CONNECT 28800\r\n": drop the '\n', or it would read as the first byte of data.
       What follows it (the relay may already speak) stays in nlRx */
    t0 = nl_fields;
    while (nlRxTail == nlRxHead && (int)(nl_fields - t0) < 10)
        nlTake();
    if (nlRxTail != nlRxHead && nlRx[nlRxTail] == '\n')
        nlRxTail = (nlRxTail + 1) & (sizeof(nlRx) - 1);
    nlState = 2;
    nlIrqArm(1);
    return 1;
}

int nl_connected(void)
{
    return nlState == 2 && (nlGet(NL_MSR) & 0x80);    /* carrier detect */
}

void nl_close(void)
{
    if (nlState == 2)
        nlIrqArm(0);
    if (nlState)
    {
        nlSet(NL_MCR, 0x00);            /* DTR down: hang up */
        nlWaitFields(60);
        nlSmpc(0x0B);
    }
    nlState = 0;
}
