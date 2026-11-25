/******************************************************************************/
/* Mednafen Sega Saturn Emulation Module                                      */
/******************************************************************************/
/* usbcart.cpp - antime's USB dev cartridge (CART_USBCART), its PC side bridged to TCP.
**
** This program is free software; you can redistribute it and/or
** modify it under the terms of the GNU General Public License
** as published by the Free Software Foundation; either version 2
** of the License, or (at your option) any later version.
**
** - An FTDI FT245R on A-bus CS0 (antime.kapsi.fi/sega/usbcart/usbcart.html): its FIFO at 0x02100001 (the SH-2's
**   0x22100001), its flags at 0x02200001. Flags bit 0 set: nothing to read (RXF#); bit 1 set: no room to write (TXE#).
** - The chip's buffers: 128 bytes towards the Saturn, 256 towards the PC. While the one towards the Saturn is full, the
**   PC waits (USB's flow control): nothing is lost. Here the PC is a TCP connection, read and written every millisecond
**   of emulation.
** - MDFN_USBCART: "listen:PORT" (the default, 4831) waits for the PC side on 127.0.0.1, normally saturn-online's bridge
**   (serial_bridge.py --port socket://127.0.0.1:PORT); "HOST:PORT" connects to it instead.
** - Not modelled: the cartridge's flash (nothing boots from it), and the chip's latency timer (16 ms by default on a real
**   one, 1 ms once set: here what the Saturn writes reaches the PC within a millisecond).
** - Save states keep nothing of the buffers or the connection.
*/

#include "common.h"
#include "usbcart.h"
#include "../tcpend.h"

namespace MDFN_IEN_SS
{

enum { UC_RXMAX = 128, UC_TXMAX = 256 };

static TcpEnd UC_End;
static bool UC_On;
static uint8 UC_RX[UC_RXMAX], UC_TX[UC_TXMAX];
static unsigned UC_RXN, UC_RXR, UC_TXN;
static int64 UC_CPUHz = 28636363;
static sscpu_timestamp_t UC_Scheduled = SS_EVENT_DISABLED_TS;

// the PC's side, every millisecond: what it sent while the chip has room, what the Saturn wrote
static void UC_Poll(void)
{
 if(!UC_On)
  return;
 if(UC_RXN < UC_RXMAX)
 {
  uint8 b[UC_RXMAX];
  const unsigned n = TE_Recv(&UC_End, b, UC_RXMAX - UC_RXN);

  for(unsigned i = 0; i < n; i++)
   UC_RX[(UC_RXR + UC_RXN++) % UC_RXMAX] = b[i];
 }
 if(UC_TXN)
 {
  const unsigned k = TE_Send(&UC_End, UC_TX, UC_TXN);

  memmove(UC_TX, UC_TX + k, UC_TXN - k);
  UC_TXN -= k;
 }
}

static sscpu_timestamp_t UC_EventHandler(const sscpu_timestamp_t timestamp)
{
 UC_Poll();
 UC_Scheduled = timestamp + (sscpu_timestamp_t)(UC_CPUHz / 1000);
 return UC_Scheduled;
}

static void UC_Start(void)              // the poll's event, from the first access on
{
 if(UC_Scheduled == SS_EVENT_DISABLED_TS)
 {
  UC_Scheduled = SH7095_mem_timestamp + 1;
  SS_SetEventNT(&events[SS_EVENT_CART], UC_Scheduled);
 }
}

// The SCU reads the A-bus 32 bits at a time, as two 16-bit reads (scu.inc ABus_Read): a byte read at 0x22100001 reads
// 0x02100000 then 0x02100002. The cartridge answers the first only, where the address's two low bits are 01 (antime's
// page): the second must not take a byte from the FIFO.
static MDFN_HOT void UC_Read16(uint32 A, uint16* DB)
{
 uint8 v = 0xFF;

 UC_Start();
 if(A & 2)
  ;
 else if((A & 0xFFF00000) == 0x02200000)
  v = (UC_RXN ? 0x00 : 0x01) | ((UC_TXN >= UC_TXMAX) ? 0x02 : 0x00);
 else if(UC_RXN)
 {
  v = UC_RX[UC_RXR];
  UC_RXR = (UC_RXR + 1) % UC_RXMAX;
  UC_RXN--;
 }
 *DB = 0xFF00 | v;
}

static MDFN_HOT void UC_Write8(uint32 A, uint16* DB)
{
 UC_Start();
 if((A & 0xFFF00000) == 0x02100000 && UC_TXN < UC_TXMAX)
  UC_TX[UC_TXN++] = (uint8)*DB;          // a write over a full buffer is lost, as on the chip
}

static MDFN_HOT void UC_Write16(uint32 A, uint16* DB)
{
 UC_Write8(A, DB);
}

static void UC_AdjustTS(const int32 delta)
{
 if(UC_Scheduled != SS_EVENT_DISABLED_TS)
  UC_Scheduled += delta;
}

static void UC_SetCPUClock(const int32 master_clock, const int32 cpu_divider)
{
 UC_CPUHz = (int64)master_clock / cpu_divider;
}

static MDFN_COLD void UC_Reset(bool powering_up)
{
 UC_RXN = UC_RXR = UC_TXN = 0;
 UC_Scheduled = SS_EVENT_DISABLED_TS;   // the next access schedules the poll again
}

static MDFN_COLD void UC_Kill(void)
{
 TE_Kill(&UC_End);
 UC_On = false;
}

static MDFN_COLD void UC_StateAction(StateMem* sm, const unsigned load, const bool data_only)
{
}

void CART_USBCart_Init(CartInfo* c)
{
 const char* e = getenv("MDFN_USBCART");

 c->CS01_SetRW8W16(0x02100000, 0x022FFFFF, UC_Read16, UC_Write8, UC_Write16);
 c->Reset = UC_Reset;
 c->Kill = UC_Kill;
 c->StateAction = UC_StateAction;
 c->EventHandler = UC_EventHandler;
 c->AdjustTS = UC_AdjustTS;
 c->SetCPUClock = UC_SetCPUClock;
 UC_On = TE_Init(&UC_End, "usbcart", (e && *e) ? e : "listen:4831", "4831");
 UC_Reset(true);
}

}
