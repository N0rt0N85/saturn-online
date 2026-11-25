/******************************************************************************/
/* Mednafen Sega Saturn Emulation Module                                      */
/******************************************************************************/
/* scilink.cpp - the Saturn's rear serial port (the master SH-2's SCI, emulated in sh7095.inc) bridged to TCP.
**
** This program is free software; you can redistribute it and/or
** modify it under the terms of the GNU General Public License
** as published by the Free Software Foundation; either version 2
** of the License, or (at your option) any later version.
**
** MDFN_SCILINK: unset, nothing is plugged into the port (as in Mednafen 1.32.1). "listen:PORT" waits for one
** connection on 127.0.0.1: saturn-online's bridge (serial_bridge.py --port socket://127.0.0.1:PORT, the PC at the end of a
** serial cable), or another emulated Saturn. "HOST:PORT" connects to it, again every second until it answers: two
** Mednafens, one listening and one connecting, are two Saturns and a link cable.
** The bytes keep the SCI's timing (sh7095.inc SCI_Update): one at most per byte time each way, an overrun when the game
** has not read the one before.
*/

#include "tcpend.h"

namespace MDFN_IEN_SS
{

static TcpEnd SL_End;
static int SL_State = -1;               // -1 not read yet, 0 unplugged, 1 plugged
static uint8 SL_In[8192];
static unsigned SL_InN, SL_InR;
static uint64 SL_StatIn, SL_StatOut, SL_StatLost, SL_StatShown;

static bool SCILink_On(void)
{
 if(SL_State < 0)
  SL_State = TE_Init(&SL_End, "scilink", getenv("MDFN_SCILINK"), "4832") ? 1 : 0;
 return SL_State > 0;
}

static void SCILink_Poll(void)          // about once a millisecond of emulation
{
 if(SL_State <= 0)
  return;
 if(SL_InR == SL_InN)
  SL_InR = SL_InN = 0;
 SL_InN += TE_Recv(&SL_End, SL_In + SL_InN, sizeof(SL_In) - SL_InN);
}

static int SCILink_Get(void)            // the next byte that came, -1 none
{
 if(SL_InR == SL_InN)
  return -1;
 SL_StatIn++;
 return SL_In[SL_InR++];
}

static void SCILink_Put(uint8 v)
{
 if(SL_State <= 0)
  return;
 SL_StatOut++;
 if(!TE_Send(&SL_End, &v, 1))
  SL_StatLost++;                        // nobody at the other end, or it does not read
}

static void SCILink_Lost(void)          // a byte the SCI could not take (overrun, or reception stopped by an error)
{
 SL_StatLost++;
 if(SL_StatShown < 5)
 {
  SL_StatShown++;
  fprintf(stderr, "scilink: a byte lost at the SCI (%llu in, %llu out)\n", (unsigned long long)SL_StatIn,
	(unsigned long long)SL_StatOut);
 }
}

}
