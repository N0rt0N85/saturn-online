/******************************************************************************/
/* Mednafen Sega Saturn Emulation Module                                      */
/******************************************************************************/
/* nlmodem.cpp - the Sega NetLink modem cartridge (CART_NLMODEM), bridged to TCP.
**  Mednafen 1.32.1 reserves CART_NLMODEM but does not implement it.
**
** This program is free software; you can redistribute it and/or
** modify it under the terms of the GNU General Public License
** as published by the Free Software Foundation; either version 2
** of the License, or (at your option) any later version.
**
** - A 16550 UART on A-bus CS2: base 0x25895001, a register every 4 bytes on
**   the odd byte (Yabause's netlink.c, the Disasteroids NetLink driver). The
**   drivers' extra write to 0x2582503D (offset 0x3D) is ignored.
** - Command mode: AT, ATZ, ATE, ATV, ATX, AT&, ATS answer OK; ATH hangs up;
**   ATD dials. Every number reaches MDFN_NLMODEM (host:port, default
**   127.0.0.1:4822), unless it holds Yabause's "*a,b,c,d*port". Then
**   "CONNECT <rate>", and data both ways (no +++).
** - Timing as on a console: 115200 / divisor baud, the bits LCR asks for (10
**   a byte in 8N1: 2880 bytes/s at 28800), 16-byte FIFOs, overrun (LSR OE)
**   when a byte reaches a full receive FIFO, RTS flow control from the modem
**   (AT&K3; what the real NetLink does with RTS is not verified).
** - Interrupt: IER/IIR as on a 16550 (received data at the FCR trigger level
**   or after a 4-character timeout, THRE, line status), on the SCU's external
**   interrupt 12 (vector 0x5C).
** - Environment: MDFN_NLMODEM_SECRET sends the DreamPi's AUTH handshake to
**   the relay after dialing; MDFN_NLMODEM_DELAY_MS delays what the line
**   brings (one way); MDFN_NLMODEM_LINE=bps limits the line's rate;
**   MDFN_NLMODEM_DTE=baud is the fastest the modem takes from the UART
**   (default 28800, 14400 for a Japanese NetLink: faster, every character is
**   garbage).
** - stderr: bytes in and out, losses and FIFO depths every 10 s of emulation
**   and at each hang-up.
** - Save states keep the registers, not the connection or the buffers.
*/

#include "common.h"
#include "nlmodem.h"
#include "../scu.h"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET NLSock;
#define NL_NOSOCK INVALID_SOCKET
#define NL_CLOSESOCK(s) closesocket(s)
#else
#include <sys/socket.h>
#include <sys/types.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <fcntl.h>
#include <unistd.h>
typedef int NLSock;
#define NL_NOSOCK (-1)
#define NL_CLOSESOCK(s) close(s)
#endif
#include <errno.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

// The socket's last call had nothing to do yet (non-blocking): try again later.
static bool NL_Again(void)
{
#ifdef _WIN32
 return WSAGetLastError() == WSAEWOULDBLOCK;
#else
 return errno == EAGAIN || errno == EWOULDBLOCK;
#endif
}

static void NL_NonBlock(NLSock s)
{
#ifdef _WIN32
 u_long one = 1;

 ioctlsocket(s, FIONBIO, &one);
#else
 fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK);
#endif
}

static void NL_RecvTimeout(NLSock s, unsigned sec)
{
#ifdef _WIN32
 DWORD ms = sec * 1000;

 setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&ms, sizeof(ms));
#else
 struct timeval tv = { (time_t)sec, 0 };

 setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
#endif
}

// Winsock wants WSAStartup once before any socket; POSIX nothing.
static bool NL_NetUp(void)
{
#ifdef _WIN32
 static bool up = false;

 if(!up)
 {
  WSADATA w;

  up = (WSAStartup(MAKEWORD(2, 2), &w) == 0);
 }
 return up;
#else
 return true;
#endif
}

namespace MDFN_IEN_SS
{

enum { MBUFSIZE = 8192, FIFOSIZE = 16 };
enum : sscpu_timestamp_t { NL_PAST = -0x1000000 };     // older than this is as old as anything (AdjustTS clamps to it)

static uint8 IER, LCR, MCR, SCR, DLL, DLM, FCR;
static bool Echo;
static NLSock Sock = NL_NOSOCK;
static bool Connected;
static char Line[128];
static unsigned LineLen;

// The modem's buffer: what the line brought (or the modem's own answers), each byte with the time it is there.
static uint8 MBuf[MBUFSIZE];
static sscpu_timestamp_t MTime[MBUFSIZE];
static unsigned MHead, MTail;

// The UART.
static uint8 RXF[FIFOSIZE];
static unsigned RXN, RXR;                // characters in the receive FIFO, the next to read
static bool RXBusy;                      // a character on its way from the modem ...
static uint8 RXByte;
static sscpu_timestamp_t RXDone;         // ... whole at RXDone
static sscpu_timestamp_t RXFree;         // since when the receiver could take the next one (its last end, RTS raised)
static sscpu_timestamp_t RXQuiet;        // the last character in or read: the timeout counts from it
static bool OE;
static uint8 TXF[FIFOSIZE];
static unsigned TXN, TXR;
static bool TXBusy;
static uint8 TXByte;
static sscpu_timestamp_t TXDone;
static bool THRInt;                      // the THRE interrupt, pending
static bool IntLine;

static sscpu_timestamp_t Now, LastTS, NextPoll, LineFree;
static sscpu_timestamp_t Scheduled = SS_EVENT_DISABLED_TS;   // the event's time as last set: set again only when it moves
static int64 CPUHz = 28636363;           // SetCPUClock: the master clock over the CPU's divider
static unsigned LineBps, DteMax = 28800, DelayMs;
static uint64 StatIn, StatOut, StatOE;
static unsigned StatDeep, StatMDeep, Frames, StatOEShown;

static unsigned NL_FifoSize(void) { return (FCR & 1) ? FIFOSIZE : 1; }
static unsigned NL_Trigger(void) { static const uint8 t[4] = { 1, 4, 8, 14 }; return (FCR & 1) ? t[FCR >> 6] : 1; }
static unsigned NL_Divisor(void) { const unsigned d = DLL | (DLM << 8); return d ? d : 65536; }
static unsigned NL_Baud(void) { return 115200 / NL_Divisor(); }

static int32 NL_CharCycles(void)
{
 const unsigned bits = 1 + 5 + (LCR & 3) + ((LCR & 8) ? 1 : 0) + ((LCR & 4) ? 2 : 1);
 const int64 c = CPUHz * bits * NL_Divisor() / 115200;

 return (c < 1) ? 1 : (int32)c;
}

// A character either way through a UART faster than the modem takes: garbage, never 'A', 'T', 'O' or 'K'.
static uint8 NL_Mangle(uint8 v)
{
 return (NL_Baud() > DteMax) ? (uint8)((v ^ 0x5A) | 0x80) : v;
}

static unsigned NL_MCount(void) { return (MHead + MBUFSIZE - MTail) % MBUFSIZE; }

static void NL_MPush(const uint8* s, unsigned n, sscpu_timestamp_t t, bool line)
{
 const int32 lc = LineBps ? (int32)(CPUHz * 8 / LineBps) : 0;

 if(line)
  t += (sscpu_timestamp_t)(CPUHz * DelayMs / 1000);
 for(unsigned i = 0; i < n; i++)
 {
  if(((MHead + 1) % MBUFSIZE) == MTail)
   break;
  sscpu_timestamp_t a = t;
  if(line && lc)
  {
   if(a < LineFree + lc)
    a = LineFree + lc;
   LineFree = a;
  }
  MBuf[MHead] = s[i];
  MTime[MHead] = a;
  MHead = (MHead + 1) % MBUFSIZE;
 }
 if(NL_MCount() > StatMDeep)
  StatMDeep = NL_MCount();
}

static void Reply(const char* s)
{
 NL_MPush((const uint8*)"\r\n", 2, Now, false);
 NL_MPush((const uint8*)s, strlen(s), Now, false);
 NL_MPush((const uint8*)"\r\n", 2, Now, false);
}

static void NL_Stats(const char* why)
{
 fprintf(stderr, "nlmodem: %s: %u baud, line %u, in %llu out %llu, lost %llu (OE), FIFO deepest %u, modem deepest %u\n",
	why, NL_Baud(), LineBps, (unsigned long long)StatIn, (unsigned long long)StatOut, (unsigned long long)StatOE,
	StatDeep, StatMDeep);
 fflush(stderr);
}

static void HangUp(void)
{
 if(Sock != NL_NOSOCK)
 {
  NL_CLOSESOCK(Sock);
  NL_Stats("hang-up");
 }
 Sock = NL_NOSOCK;
 if(Connected)
  MHead = MTail = 0;                     // what the line had brought goes with it
 Connected = false;
}

static void NL_Poll(sscpu_timestamp_t t)
{
 if(!Connected || Sock == NL_NOSOCK)
  return;

 for(;;)
 {
  uint8 buf[512];
  unsigned room = MBUFSIZE - 1 - NL_MCount();

  if(room == 0)
   return;

  ssize_t n = recv(Sock, (char*)buf, (room < sizeof(buf)) ? room : sizeof(buf), 0);

  if(n > 0)
  {
   NL_MPush(buf, (unsigned)n, t, true);
   continue;
  }

  if(n == 0 || !NL_Again())
  {
   HangUp();
   Reply("NO CARRIER");
  }
  return;
 }
}

static bool Dial(const char* number)
{
 char host[64] = "127.0.0.1";
 int port = 4822;
 const char* env = getenv("MDFN_NLMODEM");
 const char* star = strchr(number, '*');

 if(star)       // Yabause's "*a,b,c,d*port"
 {
  unsigned i = 0;
  const char* p = star + 1;

  while(*p && *p != '*' && i < sizeof(host) - 1)
  {
   host[i++] = (*p == ',') ? '.' : *p;
   p++;
  }
  host[i] = 0;
  if(*p == '*' && p[1])
   port = atoi(p + 1);
 }
 else if(env && *env)
 {
  const char* colon = strrchr(env, ':');
  size_t hl = colon ? (size_t)(colon - env) : strlen(env);

  if(hl >= sizeof(host))
   hl = sizeof(host) - 1;
  memcpy(host, env, hl);
  host[hl] = 0;
  if(colon)
   port = atoi(colon + 1);
 }

 struct addrinfo hints, *res = nullptr;
 char ps[16];

 memset(&hints, 0, sizeof(hints));
 hints.ai_family = AF_INET;
 hints.ai_socktype = SOCK_STREAM;
 snprintf(ps, sizeof(ps), "%d", port);

 if(!NL_NetUp() || getaddrinfo(host, ps, &hints, &res) || !res)
  return false;

 NLSock s = socket(res->ai_family, res->ai_socktype, res->ai_protocol);

 if(s == NL_NOSOCK || connect(s, res->ai_addr, res->ai_addrlen) < 0)
 {
  if(s != NL_NOSOCK)
   NL_CLOSESOCK(s);
  freeaddrinfo(res);
  return false;
 }
 freeaddrinfo(res);

 const char* sec = getenv("MDFN_NLMODEM_SECRET");

 if(sec && *sec)                         // the DreamPi's handshake (relay.py --secret)
 {
  uint8 h[5 + 255];
  const size_t sl = strlen(sec) > 255 ? 255 : strlen(sec);
  uint8 ok = 0;

  memcpy(h, "AUTH", 4);
  h[4] = (uint8)sl;
  memcpy(h + 5, sec, sl);
  NL_RecvTimeout(s, 5);
  if(send(s, (const char*)h, 5 + sl, 0) != (ssize_t)(5 + sl) || recv(s, (char*)&ok, 1, 0) != 1 || ok != 0x01)
  {
   fprintf(stderr, "nlmodem: the relay refused the secret\n");
   NL_CLOSESOCK(s);
   return false;
  }
 }

 int one = 1;
 setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char*)&one, sizeof(one));
 NL_NonBlock(s);
 Sock = s;
 Connected = true;
 LineFree = Now;
 return true;
}

static void Command(void)
{
 Line[LineLen] = 0;
 LineLen = 0;

 // Upper case, spaces out.
 char c[128];
 unsigned n = 0;

 for(unsigned i = 0; Line[i] && n < sizeof(c) - 1; i++)
  if(Line[i] != ' ')
   c[n++] = (Line[i] >= 'a' && Line[i] <= 'z') ? Line[i] - 32 : Line[i];
 c[n] = 0;

 if(n < 2 || c[0] != 'A' || c[1] != 'T')
  return;

 const char* p = c + 2;

 while(*p)
 {
  const char k = *p++;
  int v = -1;

  if(k == 'D')
  {
   char con[32];

   if(*p == 'T' || *p == 'P')
    p++;
   snprintf(con, sizeof(con), "CONNECT %u", LineBps ? LineBps : 28800);
   Reply(Dial(p) ? con : "NO CARRIER");
   return;
  }
  if(k == '&' && *p)
   p++;                                  // &K3, &C1, &D2 ...: the letter after &
  if(k == 'S')
  {
   while(*p >= '0' && *p <= '9')
    p++;
   if(*p == '=' || *p == '?')
    p++;
  }
  if(*p >= '0' && *p <= '9')
  {
   v = 0;
   while(*p >= '0' && *p <= '9')
    v = v * 10 + (*p++ - '0');
  }
  if(k == 'H')
   HangUp();
  else if(k == 'E')
   Echo = (v != 0);
  else if(k == 'Z')
  {
   HangUp();
   Echo = true;
  }
  // X3, V1, Q0, M0, A ...: accepted, nothing to model.
 }
 Reply("OK");
}

// A character the UART has sent, at the modem.
static void NL_Deliver(uint8 V)
{
 StatOut++;
 if(Connected && Sock != NL_NOSOCK)
 {
  ssize_t n = send(Sock, (const char*)&V, 1, 0);

  if(n < 0 && !NL_Again())
  {
   HangUp();
   Reply("NO CARRIER");
  }
  return;
 }

 if(Echo)
  NL_MPush(&V, 1, Now, false);

 if(V == '\r')
  Command();
 else if(V != '\n' && LineLen < sizeof(Line) - 1)
  Line[LineLen++] = (char)V;
}

static bool NL_Timeout(sscpu_timestamp_t ts)
{
 return (FCR & 1) && RXN && ts >= RXQuiet + 4 * NL_CharCycles();
}

// When the receiver's next character starts, or SS_EVENT_DISABLED_TS: idle, the modem holding a character and RTS up.
static sscpu_timestamp_t NL_RXStart(void)
{
 if(RXBusy || MHead == MTail || !(MCR & 2))
  return SS_EVENT_DISABLED_TS;
 return (MTime[MTail] > RXFree) ? MTime[MTail] : RXFree;
}

// Everything that happens up to ts, in its order.
static void NL_Update(sscpu_timestamp_t ts)
{
 if(ts < LastTS)
  ts = LastTS;
 for(;;)
 {
  const sscpu_timestamp_t rs = NL_RXStart();
  sscpu_timestamp_t t = SS_EVENT_DISABLED_TS;
  int what = 0;

  if(RXBusy && RXDone < t) { t = RXDone; what = 1; }
  if(rs < t) { t = rs; what = 2; }
  if(TXBusy && TXDone < t) { t = TXDone; what = 3; }
  if(!what || t > ts)
   break;
  Now = t;
  if(what == 1)                          // a character in: to the FIFO, or lost
  {
   RXBusy = false;
   RXFree = t;
   RXQuiet = t;
   if(RXN < NL_FifoSize())
   {
    RXF[(RXR + RXN) % FIFOSIZE] = RXByte;
    RXN++;
    if(RXN > StatDeep)
     StatDeep = RXN;
   }
   else
   {
    OE = true;
    StatOE++;
    if(StatOEShown < 5)
    {
     StatOEShown++;
     fprintf(stderr, "nlmodem: a character lost (OE) at frame %u, FIFO %u full\n", Frames, RXN);
     fflush(stderr);
    }
   }
  }
  else if(what == 2)                     // the modem starts the next one
  {
   RXByte = NL_Mangle(MBuf[MTail]);
   MTail = (MTail + 1) % MBUFSIZE;
   RXBusy = true;
   RXDone = t + NL_CharCycles();
   StatIn++;
  }
  else                                   // a character out: at the modem; the shift register takes the next
  {
   TXBusy = false;
   NL_Deliver(NL_Mangle(TXByte));
   if(TXN)
   {
    TXByte = TXF[TXR];
    TXR = (TXR + 1) % FIFOSIZE;
    TXN--;
    TXBusy = true;
    TXDone = t + NL_CharCycles();
    if(!TXN && (IER & 2))
     THRInt = true;
   }
  }
 }
 Now = ts;
 LastTS = ts;
}

static uint8 NL_IIR(sscpu_timestamp_t ts)
{
 uint8 v = 0x01;

 if((IER & 4) && OE)
  v = 0x06;
 else if((IER & 1) && RXN >= NL_Trigger())
  v = 0x04;
 else if((IER & 1) && NL_Timeout(ts))
  v = 0x0C;
 else if((IER & 2) && THRInt)
  v = 0x02;
 return v | ((FCR & 1) ? 0xC0 : 0x00);
}

static void NL_IntUpdate(sscpu_timestamp_t ts)
{
 const bool l = !(NL_IIR(ts) & 1);

 if(l != IntLine)
 {
  IntLine = l;
  SCU_SetInt(SCU_INT_EXT0 + 12, l);
 }
}

static sscpu_timestamp_t NL_NextEvent(sscpu_timestamp_t ts)
{
 sscpu_timestamp_t t = SS_EVENT_DISABLED_TS;
 const sscpu_timestamp_t rs = NL_RXStart();

 if(RXBusy && RXDone < t) t = RXDone;
 if(rs < t) t = rs;
 if(TXBusy && TXDone < t) t = TXDone;
 if(Connected && NextPoll < t) t = NextPoll;
 if((IER & 1) && (FCR & 1) && RXN && RXN < NL_Trigger() && !NL_Timeout(ts))
 {
  const sscpu_timestamp_t to = RXQuiet + 4 * NL_CharCycles();
  if(to < t) t = to;
 }
 if(t != SS_EVENT_DISABLED_TS && t <= ts)
  t = ts + 1;
 return t;
}

static sscpu_timestamp_t NL_EventHandler(const sscpu_timestamp_t timestamp)
{
 NL_Update(timestamp);
 if(Connected && timestamp >= NextPoll)
 {
  NL_Poll(timestamp);
  NextPoll = timestamp + (sscpu_timestamp_t)(CPUHz / 1000);     // the socket every millisecond of emulation
 }
 NL_IntUpdate(timestamp);
 Scheduled = NL_NextEvent(timestamp);
 return Scheduled;
}

static void NL_Reschedule(void)
{
 const sscpu_timestamp_t n = NL_NextEvent(Now);

 NL_IntUpdate(Now);
 if(n != Scheduled)
 {
  Scheduled = n;
  SS_SetEventNT(&events[SS_EVENT_CART], n);
 }
}

static void NL_AdjustTS(const int32 delta)
{
 sscpu_timestamp_t* const v[] = { &RXDone, &RXFree, &RXQuiet, &TXDone, &Now, &LastTS, &NextPoll, &LineFree };

 for(auto p : v)
 {
  *p += delta;
  if(*p < NL_PAST)
   *p = NL_PAST;
 }
 if(Scheduled != SS_EVENT_DISABLED_TS)
  Scheduled += delta;                    // as Mednafen moves the event itself
 for(unsigned i = MTail; i != MHead; i = (i + 1) % MBUFSIZE)
 {
  MTime[i] += delta;
  if(MTime[i] < NL_PAST)
   MTime[i] = NL_PAST;
 }
}

static void NL_SetCPUClock(const int32 master_clock, const int32 cpu_divider)
{
 CPUHz = (int64)master_clock / cpu_divider;
 if(++Frames % 600 == 0 && (Connected || StatIn))
  NL_Stats("10 s");
}

static uint8 RegRead(unsigned reg)
{
 NL_Update(SH7095_mem_timestamp);
 uint8 r = 0xFF;

 switch(reg)
 {
  case 0:
	if(LCR & 0x80)
	 r = DLL;
	else if(RXN)
	{
	 r = RXF[RXR];
	 RXR = (RXR + 1) % FIFOSIZE;
	 RXN--;
	 RXQuiet = Now;
	}
	else
	 r = 0;
	break;

  case 1: r = (LCR & 0x80) ? DLM : IER; break;
  case 2:
	r = NL_IIR(Now);
	if((r & 0x0F) == 0x02)
	 THRInt = false;                 // reading IIR clears the THRE interrupt it reports
	break;
  case 3: r = LCR; break;
  case 4: r = MCR; break;
  case 5:
	r = (RXN ? 0x01 : 0x00) | (OE ? 0x02 : 0x00) | (TXN ? 0x00 : 0x20) | ((TXN || TXBusy) ? 0x00 : 0x40);
	OE = false;
	break;
  case 6: r = Connected ? 0xB0 : 0x30; break;          // DCD | DSR | CTS, or DSR | CTS
  case 7: r = SCR; break;
 }
 NL_Reschedule();
 return r;
}

static void RegWrite(unsigned reg, uint8 V)
{
 NL_Update(SH7095_mem_timestamp);

 switch(reg)
 {
  case 0:
	if(LCR & 0x80)
	 DLL = V;
	else
	{
	 THRInt = false;
	 if(!TXBusy)
	 {
	  TXByte = V;
	  TXBusy = true;
	  TXDone = Now + NL_CharCycles();
	 }
	 else if(TXN < NL_FifoSize())
	 {
	  TXF[(TXR + TXN) % FIFOSIZE] = V;
	  TXN++;
	 }
	 // else: a write over a full FIFO is lost, as on the chip
	}
	break;

  case 1:
	if(LCR & 0x80)
	 DLM = V;
	else
	{
	 if((V & 2) && !(IER & 2) && !TXN)
	  THRInt = true;                 // THRE enabled with the FIFO empty: at once
	 IER = V & 0x0F;
	}
	break;

  case 2:
	if((V & 1) != (FCR & 1))
	 RXN = TXN = 0;                  // the FIFOs turned on or off: emptied
	FCR = V & 0xC9;
	if(V & 2)
	 RXN = RXR = 0;
	if(V & 4)
	 TXN = TXR = 0;
	break;

  case 3: LCR = V; break;
  case 4:
	if((V & 2) && !(MCR & 2) && RXFree < Now)
	 RXFree = Now;                   // RTS raised: the modem may send from now
	MCR = V;
	if(!(V & 1) && Connected)
	{
	 HangUp();
	 Reply("NO CARRIER");
	}
	break;
  case 7: SCR = V; break;
 }
 NL_Reschedule();
}

// Offset (A & 0x3F): 0x01 + 4 * reg, the odd byte; 0x3D the drivers' extra write.
static MDFN_HOT void NL_Read16(uint32 A, uint16* DB)
{
 const unsigned o = (A & 0x3F) | 1;

 if(o <= 0x1D && ((o - 1) & 3) == 0)
  *DB = 0xFF00 | RegRead((o - 1) >> 2);
 else
  *DB = 0xFFFF;
}

static MDFN_HOT void NL_Write8(uint32 A, uint16* DB)
{
 const unsigned o = A & 0x3F;

 if((o & 1) && o <= 0x1D && ((o - 1) & 3) == 0)
  RegWrite((o - 1) >> 2, (uint8)*DB);
}

static MDFN_HOT void NL_Write16(uint32 A, uint16* DB)
{
 const unsigned o = (A & 0x3F) | 1;

 if(o <= 0x1D && ((o - 1) & 3) == 0)
  RegWrite((o - 1) >> 2, (uint8)*DB);
}

static MDFN_COLD void Reset(bool powering_up)
{
 HangUp();
 IER = 0; LCR = 0; MCR = 0; SCR = 0; DLL = 0; DLM = 0; FCR = 0;
 Echo = true;
 MHead = MTail = 0;
 RXN = RXR = 0; RXBusy = false; OE = false;
 TXN = TXR = 0; TXBusy = false; THRInt = false;
 IntLine = false;
 RXFree = RXQuiet = Now = LastTS = NextPoll = LineFree = 0;
 LineLen = 0;
}

static MDFN_COLD void Kill(void)
{
 HangUp();
}

static MDFN_COLD void StateAction(StateMem* sm, const unsigned load, const bool data_only)
{
 SFORMAT StateRegs[] =
 {
  SFVAR(IER), SFVAR(LCR), SFVAR(MCR), SFVAR(SCR), SFVAR(DLL), SFVAR(DLM), SFVAR(FCR), SFVAR(Echo),
  SFEND
 };

 MDFNSS_StateAction(sm, load, data_only, StateRegs, "CART_NLMODEM");
}

void CART_NLModem_Init(CartInfo* c)
{
 const char* e;

 c->CS2M_SetRW8W16(0x00, 0x3F, NL_Read16, NL_Write8, NL_Write16);
 c->Reset = Reset;
 c->Kill = Kill;
 c->StateAction = StateAction;
 c->EventHandler = NL_EventHandler;
 c->AdjustTS = NL_AdjustTS;
 c->SetCPUClock = NL_SetCPUClock;
 if((e = getenv("MDFN_NLMODEM_LINE")) && *e)
  LineBps = (unsigned)atoi(e);
 if((e = getenv("MDFN_NLMODEM_DTE")) && *e && atoi(e) > 0)
  DteMax = (unsigned)atoi(e);
 if((e = getenv("MDFN_NLMODEM_DELAY_MS")) && *e)
  DelayMs = (unsigned)atoi(e);
 Reset(true);
}

}
