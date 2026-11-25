#include "nlpipe.h"

/*
 * nlserial.c: the Saturn's rear serial port (the "communications connector": the master SH-2's own SCI), as two links.
 *  - nl_serial: to a PC through a USB serial adapter, whose bridge (bridge/serial_bridge.py) joins the relay: nlpipe.c's
 *    call to a PC bridge.
 *  - nl_taisen: to another Saturn by the link cable (the Taisen cable, HSS-0107): two players, no relay, no PC; each
 *    console plays the relay's part (nlpipe.c).
 *
 * Hardware (SH7604 hardware manual ADE-602-085C, section 13; Aguzzino's NETSCI.C; Jo Engine's serial.c drives the same
 * registers, polled):
 *  - SMR 0x00: asynchronous, 8 bits, no parity, 1 stop bit, the baud generator at the CPU's clock (n = 0).
 *  - B = f / (128 (BRR + 1)) bit/s, f the CPU's clock: 26.8741 MHz in the 320 and 640 modes, 28.6364 in 352 and 704
 *    (NTSC; PAL 26.6875 and 28.4375). With NL_SCI_BRR 3: 52 489 or 55 930 bit/s. The two ends of a cable share the rate
 *    when both games use the same mode; a USB adapter must take a rate that is not a standard one (a CP2102N does).
 *  - one byte of receive buffer: read by the RXI interrupt into a ring, never polled (a console drawing for tens of ms
 *    would lose all but two bytes). Sent by the TXI interrupt from a ring: nl_send never waits for the line.
 *  - the interrupts: priority in IPRB bits 15-12 (NL_SCI_LEVEL), vectors set by VCRA (ERI, RXI) and VCRB (TXI, TEI) to
 *    0x60-0x63 (libyaul's names), installed by the BIOS call at 0x06000310 (SGL's SYS_SETSINT). There the handler is
 *    the vector itself, so it returns with rte: GCC's interrupt_handler attribute.
 *  - levels (table 15.2): an input is high from 2.2 V, an output gives 3.5 V at least, Vcc 5 V: a 3.3 V adapter's RX must
 *    take 5 V. The connector's pins: README.md.
 * No carrier on a serial line: the bridge says when the relay closes (nlpipe.c), and netplay.c's NP_SILENT_SECONDS
 * notices a cable pulled out.
 */

#ifndef NL_SCI_BRR
#define NL_SCI_BRR   3                  /* 52 489 bit/s in the 320 modes, 55 930 in the 352 ones */
#endif
#ifndef NL_SCI_LEVEL
#define NL_SCI_LEVEL 15                 /* the interrupts' priority: only NMI and IRL 15 (V-blank in) come before */
#endif
#ifndef NL_SCI_HZ
#define NL_SCI_HZ    26874100ul         /* the CPU's clock, for nl_baud only: 28636360 in the 352 and 704 modes */
#endif

#if defined(__sh__) || defined(__SH2__)
#define NL_ISR __attribute__((interrupt_handler))
#else
#define NL_ISR                          /* compiled on another CPU (a syntax check): plain functions */
#endif

typedef void (*nlsHandler)(void);
#define BIOS_SET_VEC(n, h) ((**(void (**)(unsigned long, nlsHandler))0x06000310)((n), (h)))
#define BIOS_GET_VEC(n)    ((**(nlsHandler (**)(unsigned long))0x06000314)(n))

#define SCI_SMR   (*(volatile unsigned char *)0xfffffe00)
#define SCI_BRR   (*(volatile unsigned char *)0xfffffe01)
#define SCI_SCR   (*(volatile unsigned char *)0xfffffe02)
#define SCI_TDR   (*(volatile unsigned char *)0xfffffe03)
#define SCI_SSR   (*(volatile unsigned char *)0xfffffe04)
#define SCI_RDR   (*(volatile unsigned char *)0xfffffe05)
#define FRT_FRCH  (*(volatile unsigned char *)0xfffffe12)
#define FRT_FRCL  (*(volatile unsigned char *)0xfffffe13)
#define INTC_IPRB (*(volatile unsigned short *)0xfffffe60)
#define INTC_VCRA (*(volatile unsigned short *)0xfffffe62)
#define INTC_VCRB (*(volatile unsigned short *)0xfffffe64)
#define SSR_TDRE  0x80
#define SSR_RDRF  0x40
#define SSR_ORER  0x20
#define SSR_FER   0x10
#define SSR_PER   0x08
#define SSR_TEND  0x04
#define SCR_TIE   0x80
#define SCR_RIE   0x40                  /* RXI and ERI */
#define SCR_TE    0x20
#define SCR_RE    0x10
#define NLS_VEC   0x60                  /* ERI, RXI, TXI, TEI */

typedef char nlsCheckRx[(NL_RX_BYTES >= 64 && (NL_RX_BYTES & (NL_RX_BYTES - 1)) == 0) ? 1 : -1];
typedef char nlsCheckTx[(NL_TX_BYTES >= 64 && (NL_TX_BYTES & (NL_TX_BYTES - 1)) == 0) ? 1 : -1];

static unsigned char nlsRx[NL_RX_BYTES], nlsTx[NL_TX_BYTES];
static volatile int nlsRxHead, nlsRxTail, nlsTxHead, nlsTxTail;  /* Rx's head and Tx's tail move in the interrupts */
static nlsHandler nlsWas[4];
static unsigned short nlsIprbWas;
static int nlsOn;                       /* the SCI set and its vectors in place */
static nl_pipe nlsPipe;

/* ---- the interrupts --------------------------------------------------------------------------------------------- */

static void NL_ISR nlsEri(void)         /* a receive error: the byte is lost, and reception stops until the flag clears */
{
    unsigned char s = SCI_SSR;
    if (s & (SSR_ORER | SSR_FER | SSR_PER))
        nl_lost = nl_lost + 1;
    SCI_SSR = (unsigned char)(s & ~(SSR_ORER | SSR_FER | SSR_PER));     /* a flag clears when written 0 after read 1 */
}

static void NL_ISR nlsRxi(void)
{
    unsigned char s = SCI_SSR;
    if (s & SSR_RDRF)
    {
        unsigned char b = SCI_RDR;
        int h = (nlsRxHead + 1) & (NL_RX_BYTES - 1);
        SCI_SSR = (unsigned char)(s & ~SSR_RDRF);
        if (h != nlsRxTail)
        {
            nlsRx[nlsRxHead] = b;
            nlsRxHead = h;
            nl_bytes_in = nl_bytes_in + 1;
        }
        else
            nl_lost = nl_lost + 1;
    }
}

static void NL_ISR nlsTxi(void)
{
    unsigned char s = SCI_SSR;
    if ((s & SSR_TDRE) && nlsTxTail != nlsTxHead)
    {
        SCI_TDR = nlsTx[nlsTxTail];
        nlsTxTail = (nlsTxTail + 1) & (NL_TX_BYTES - 1);
        SCI_SSR = (unsigned char)(s & ~SSR_TDRE);                       /* TDRE written 0: the byte goes */
    }
    if (nlsTxTail == nlsTxHead)
        SCI_SCR = (unsigned char)(SCI_SCR & ~SCR_TIE);
}

static void NL_ISR nlsTei(void)         /* never enabled (SCR's TEIE stays 0) */
{
}

/* ---- the pipe --------------------------------------------------------------------------------------------------- */

static int nlsGet(void)
{
    int b;
    if (nlsRxTail == nlsRxHead)
        return -1;
    b = nlsRx[nlsRxTail];
    nlsRxTail = (nlsRxTail + 1) & (NL_RX_BYTES - 1);
    return b;
}

static void nlsPut(const unsigned char *d, int n)
{
    int i;
    for (i = 0; i < n; i++)
    {
        int h = (nlsTxHead + 1) & (NL_TX_BYTES - 1);
        if (h == nlsTxTail)
        {
            unsigned long t0 = nl_fields;
            SCI_SCR = (unsigned char)(SCI_SCR | SCR_TIE);
            while (h == nlsTxTail && (long)(nl_fields - t0) < 120)
                ;
            if (h == nlsTxTail)
                return;                 /* never drained in 2 s: the rest is dropped rather than wait more */
        }
        nlsTx[nlsTxHead] = d[i];
        nlsTxHead = h;
    }
    SCI_SCR = (unsigned char)(SCI_SCR | SCR_TIE);                       /* TXI comes at once: TDRE is set */
}

static void nlsDrain(int fields)        /* the ring empty and its last bit out */
{
    unsigned long t0 = nl_fields;
    while ((nlsTxTail != nlsTxHead || !(SCI_SSR & SSR_TEND)) && (long)(nl_fields - t0) < fields)
        ;
}

/* ---- the links -------------------------------------------------------------------------------------------------- */

static void nlsClose(void)
{
    int i;
    if (!nlsOn)
        return;
    nlp_hangup(&nlsPipe);
    SCI_SCR = 0;
    INTC_IPRB = nlsIprbWas;
    for (i = 0; i < 4; i++)
        BIOS_SET_VEC(NLS_VEC + i, nlsWas[i]);
    nlsOn = 0;
}

static int nlsOpen(void)
{
    int i;
    nlsClose();
    SCI_SCR = 0;
    SCI_SMR = 0x00;
    SCI_BRR = (unsigned char)NL_SCI_BRR;
    for (i = 0; i < 2000; i++)
        (void)SCI_SSR;                  /* a bit's time at least before TE and RE (section 13.3.2) */
    nlsRxHead = 0;
    nlsRxTail = 0;
    nlsTxHead = 0;
    nlsTxTail = 0;
    for (i = 0; i < 4; i++)
        nlsWas[i] = BIOS_GET_VEC(NLS_VEC + i);
    BIOS_SET_VEC(NLS_VEC, nlsEri);
    BIOS_SET_VEC(NLS_VEC + 1, nlsRxi);
    BIOS_SET_VEC(NLS_VEC + 2, nlsTxi);
    BIOS_SET_VEC(NLS_VEC + 3, nlsTei);
    INTC_VCRA = (unsigned short)((NLS_VEC << 8) | (NLS_VEC + 1));
    INTC_VCRB = (unsigned short)(((NLS_VEC + 2) << 8) | (NLS_VEC + 3));
    nlsIprbWas = INTC_IPRB;
    INTC_IPRB = (unsigned short)((nlsIprbWas & 0x0fff) | (NL_SCI_LEVEL << 12));
    SCI_SSR = (unsigned char)(SCI_SSR & ~(SSR_ORER | SSR_FER | SSR_PER | SSR_RDRF));
    SCI_SCR = SCR_TE | SCR_RE | SCR_RIE;
    nlsPipe.get = nlsGet;
    nlsPipe.put = nlsPut;
    nlsPipe.drain = nlsDrain;
    nlsPipe.closed = 1;
    nl_baud = (int)(NL_SCI_HZ / 128 / (NL_SCI_BRR + 1));
    nlsOn = 1;
    return 1;
}

static int nlsSerialDial(const char *number)
{
    (void)number;                       /* the bridge knows its relay */
    return nlsOn && nlp_pc_call(&nlsPipe);
}

static int nlsTaisenDial(const char *number)
{
    unsigned long frc;
    (void)number;
    frc = (unsigned long)FRT_FRCH << 8;     /* FRCH first: it latches FRCL */
    frc |= FRT_FRCL;
    nlsPipe.seed = frc ^ (nl_fields << 16) ^ (nl_fields * 2654435761ul);   /* two consoles never run in step */
    return nlsOn && nlp_cable_call(&nlsPipe);
}

static int nlsConnected(void)
{
    return nlsOn && nlp_connected(&nlsPipe);
}

static int nlsSend(const void *data, int n)
{
    return nlsOn ? nlp_send(&nlsPipe, data, n) : 0;
}

static int nlsRecv(void *data, int max)
{
    return nlsOn ? nlp_recv(&nlsPipe, data, max) : 0;
}

const nl_link nl_serial = {"serial", nlsOpen, nlsSerialDial, nlsConnected, nlsSend, nlsRecv, nlsClose};
const nl_link nl_taisen = {"taisen", nlsOpen, nlsTaisenDial, nlsConnected, nlsSend, nlsRecv, nlsClose};
