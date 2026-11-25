#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""apply_patch.py MEDNAFEN_SRC [--msys2]: add saturn-online's links to an unpacked Mednafen 1.32.1 source.

- The NetLink modem cartridge (-ss.cart nlmodem): copies nlmodem.cpp and nlmodem.h to src/ss/cart/, then enables the lines
  Mednafen already has, commented out, for CART_NLMODEM (src/ss/cart.cpp, the "nlmodem" value of ss.cart in src/ss/ss.cpp).
- antime's USB dev cartridge (-ss.cart usbcart): copies usbcart.cpp and usbcart.h to src/ss/cart/ and adds CART_USBCART
  (src/ss/cart.h, cart.cpp, ss.cpp).
- The rear serial port (MDFN_SCILINK): copies scilink.cpp to src/ss/, includes it from ss.cpp, and turns on the SH-2's
  SCI in src/ss/sh7095.inc and sh7095.h. Mednafen has its registers and its interrupt code, compiled out (#if 0); this
  enables them, fixes how a flag of SSR clears (written 0 after read 1), gates ERI by RIE, and times the bytes (SCI_Update,
  from the free-running timer's update, which it brings to every 1000 cycles at most while the SCI runs: Mednafen
  otherwise updates that timer only at its next compare or overflow, often once a frame).
- tcpend.h, the TCP end both use, to src/ss/.
No Makefile changes: cart.cpp includes the cartridges' .cpp, ss.cpp includes scilink.cpp. Every change is checked before
any file is written: a source already patched, or of another version, is refused and left as it was.

--msys2: two more changes, only to build with MSYS2's MINGW64 toolchain:
  - define mingw_app_type, which its C runtime no longer provides;
  - remove the check that quits on Windows NT when UNICODE is not defined.
"""
import os
import shutil
import sys

HERE = os.path.dirname(os.path.abspath(__file__))

SCI_WRITE_OLD = (
    "#if 0\n   //\n   // SCI registers.\n   //\n   case 0x00:\n\tSCI.SMR = V;\n\tbreak;\n\n   case 0x01:\n\tSCI.BRR = V;\n\tbreak;\n\n"
    "   case 0x02:\n\tSCI.SCR = V;\n\tRecalcPendingIntPEX();\n\tbreak;\n\n   case 0x03:\n\tSCI.TDR = V;\n\tbreak;\n\n   case 0x04:\n"
    "\tSCI.SSR = (SCI.SSR & ~SCI.SSRM & 0xF8) | (SCI.SSR & 0x06) | (V & 0x01);\n\tSCI.SSRM = 0;\n\tRecalcPendingIntPEX();\n"
    "\tbreak;\n#endif")
SCI_WRITE_NEW = (
    "   //\n   // SCI registers (saturn-online: on, timed by SCI_Update).\n   //\n"
    "   case 0x00:\n\tSCI_Update();\n\tSCI.SMR = V;\n\tbreak;\n\n"
    "   case 0x01:\n\tSCI_Update();\n\tSCI.BRR = V;\n\tbreak;\n\n"
    "   case 0x02:\n\tFRT_WDT_Update();\t// the SCI's too\n\tif(!(V & 0x20))\n\t{\n\t SCI.SSR |= 0x84;\t// TE off: the transmitter idles, TDRE and TEND set\n"
    "\t SCI_TxLeft = 0;\n\t}\n\tSCI.SCR = V;\n\tSCI_Update();\n\tFRT_WDT_Recalc_NET();\t// TE or RE on: an update every 1000 cycles at most\n"
    "\tRecalcPendingIntPEX();\n\tbreak;\n\n"
    "   case 0x03:\n\tSCI_Update();\n\tSCI.TDR = V;\n\tbreak;\n\n"
    "   case 0x04:\n\tSCI_Update();\n\t{\n\t const uint8 clear = SCI.SSRM & ~V & 0xF8;\t// a flag clears when written 0 after it was read 1\n\n"
    "\t SCI.SSR = (SCI.SSR & ~clear & 0xF8) | (SCI.SSR & 0x06) | (V & 0x01);\n"
    "\t if(clear & 0x80)\n\t  SCI.SSR &= ~0x04;\t// TDR holds a byte to send: TEND goes too\n\t}\n"
    "\tSCI.SSRM = 0;\n\tSCI_Update();\n\tRecalcPendingIntPEX();\n\tbreak;")
SCI_READ_OLD = (
    "#if 0\n   //\n   // SCI registers.\n   //\n   case 0x00:\n\tret = SCI.SMR;\n\tbreak;\n\n   case 0x01:\n\tret = SCI.BRR;\n\tbreak;\n\n"
    "   case 0x02:\n\tret = SCI.SCR;\n\tbreak;\n\n   case 0x03:\n\tret = SCI.TDR;\n\tbreak;\n\n   case 0x04:\n\tret = SCI.SSR;\n"
    "\tSCI.SSRM = SCI.SSR & 0xF8;\n\tbreak;\n\n   case 0x05:\n\tret = SCI.RDR;\n\tbreak;\n#endif")
SCI_READ_NEW = (
    "   //\n   // SCI registers (saturn-online: on, timed by SCI_Update).\n   //\n"
    "   case 0x00:\n\tret = SCI.SMR;\n\tbreak;\n\n   case 0x01:\n\tret = SCI.BRR;\n\tbreak;\n\n   case 0x02:\n\tret = SCI.SCR;\n\tbreak;\n\n"
    "   case 0x03:\n\tret = SCI.TDR;\n\tbreak;\n\n"
    "   case 0x04:\n\tSCI_Update();\n\tret = SCI.SSR;\n\tSCI.SSRM = SCI.SSR & 0xF8;\n\tbreak;\n\n"
    "   case 0x05:\n\tSCI_Update();\n\tret = SCI.RDR;\n\tbreak;")
SCI_UPDATE = r"""

// saturn-online: the SCI's bytes, timed, to and from scilink.cpp (the master's SCI only: the Saturn's rear port).
// Asynchronous: a bit lasts 128 x 4^n x (BRR + 1) CPU cycles (n: SMR's CKS; SH7604 manual, table 13.6: 224 218 bit/s at
// 28.7 MHz, BRR 0); a byte is its start bit, 7 or 8 data bits, a parity bit or none, 1 or 2 stop bits. The clocked
// synchronous mode is timed the same with 8 bits (not modelled further).
int32 SH7095::SCI_ByteCycles(void)
{
 const unsigned bits = (SCI.SMR & 0x80) ? 8 : 1 + ((SCI.SMR & 0x40) ? 7 : 8) + ((SCI.SMR & 0x20) ? 1 : 0) + ((SCI.SMR & 0x08) ? 2 : 1);

 return (int32)(bits * (128u << (2 * (SCI.SMR & 3))) * (SCI.BRR + 1u));
}

void SH7095::SCI_Update(void)
{
 if(!SCI_Link)
  return;

 int32 clocks = timestamp - SCI_LastTS;
 bool changed = false;
 const int32 bc = SCI_ByteCycles();

 SCI_LastTS = timestamp;
 if(clocks < 0)
  clocks = 0;
 if(timestamp - SCI_PollTS >= 28000 || timestamp < SCI_PollTS)
 {
  SCI_PollTS = timestamp;
  SCILink_Poll();
 }

 //
 // The transmitter: the byte in TSR leaves, then TDR's goes to TSR, and TDRE says TDR is free (TXI).
 //
 if(SCI.SCR & 0x20)
 {
  int32 left = clocks;

  for(;;)
  {
   if(SCI_TxLeft > 0)
   {
    if(left < SCI_TxLeft)
    {
     SCI_TxLeft -= left;
     break;
    }
    left -= SCI_TxLeft;
    SCI_TxLeft = 0;
    SCILink_Put(SCI.TSR);
   }
   if(SCI.SSR & 0x80)
   {
    if(!(SCI.SSR & 0x04))
    {
     SCI.SSR |= 0x04;	// TEND: the last bit is out (TEI)
     changed = true;
    }
    break;
   }
   SCI.TSR = SCI.TDR;
   SCI.SSR |= 0x80;
   SCI_TxLeft = bc;
   changed = true;
  }
 }

 //
 // The receiver: a byte at most every byte time. RDRF still set when the next one is whole: overrun (ORER), the byte is
 // lost; and nothing more is received while ORER, FER or PER is set.
 //
 if(SCI.SCR & 0x10)
 {
  SCI_RxWait -= clocks;
  while(SCI_RxWait <= 0)
  {
   const int b = SCILink_Get();

   if(b < 0)
   {
    SCI_RxWait = 0;
    break;
   }
   if(SCI.SSR & 0x38)
    SCILink_Lost();
   else if(SCI.SSR & 0x40)
   {
    SCI.SSR |= 0x20;
    SCILink_Lost();
    changed = true;
   }
   else
   {
    SCI.RDR = (uint8)b;
    SCI.SSR |= 0x40;
    changed = true;
   }
   SCI_RxWait += bc;
  }
 }
 else
 {
  SCI_RxWait = 0;
  while(SCILink_Get() >= 0)
   ;			// the receiver off: what comes is lost
 }

 if(changed)
  RecalcPendingIntPEX();
}
"""


def changed(path, pairs):
    """The file's new text, every change checked; exits (nothing written yet) if one does not fit."""
    s = open(path, encoding="latin-1").read()
    for old, new in pairs:
        if s.count(old) != 1:
            sys.exit("%s: %r found %d times, expected once (already patched, or not Mednafen 1.32.1): nothing changed"
                     % (path, old[:60], s.count(old)))
        s = s.replace(old, new)
    return s


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    src = os.path.join(sys.argv[1], "src")
    ss = os.path.join(src, "ss")
    if not os.path.isfile(os.path.join(ss, "cart.cpp")):
        sys.exit("%s: not a Mednafen source (no src/ss/cart.cpp)" % sys.argv[1])
    copies = [(f, os.path.join(ss, "cart", f)) for f in ("nlmodem.cpp", "nlmodem.h", "usbcart.cpp", "usbcart.h")] + \
             [(f, os.path.join(ss, f)) for f in ("scilink.cpp", "tcpend.h")]
    for f, to in copies:
        if os.path.exists(to):
            sys.exit("%s: %s is there already (already patched): nothing changed" % (sys.argv[1], to))

    new = {}
    new[os.path.join(ss, "cart.h")] = changed(os.path.join(ss, "cart.h"), [
        (" CART_NLMODEM\t = 0x600,\n", " CART_NLMODEM\t = 0x600,\n\n CART_USBCART\t = 0x700,\t// saturn-online\n")])
    new[os.path.join(ss, "cart.cpp")] = changed(os.path.join(ss, "cart.cpp"), [
        ('//#include "cart/nlmodem.h"\n',
         '#include "cart/nlmodem.h"\n#include "cart/nlmodem.cpp"\n#include "cart/usbcart.h"\n#include "cart/usbcart.cpp"\n'),
        ("//  case CART_NLMODEM:\n//\tCART_NLModem_Init(&Cart);\n//\tbreak;\n",
         "  case CART_NLMODEM:\n\tCART_NLModem_Init(&Cart);\n\tbreak;\n\n  case CART_USBCART:\n\tCART_USBCart_Init(&Cart);\n\tbreak;\n")])
    new[os.path.join(ss, "ss.cpp")] = changed(os.path.join(ss, "ss.cpp"), [
        (' /* { "nlmodem", CART_NLMODEM, gettext_noop("NetLink Modem") }, */\n',
         ' { "nlmodem", CART_NLMODEM, gettext_noop("NetLink Modem") },\t\\\n'      # the last line of CART_LIST_BASE
         ' { "usbcart", CART_USBCART, gettext_noop("USB Dev Cartridge (antime)") },\n'),
        ('   { CART_NLMODEM, _("Netlink Modem"), nullptr },\n',
         '   { CART_NLMODEM, _("Netlink Modem"), nullptr },\n   { CART_USBCART, _("USB Dev Cartridge"), nullptr },\n'),
        ('#include "db.h"\n\nnamespace MDFN_IEN_SS\n', '#include "db.h"\n#include "scilink.cpp"\n\nnamespace MDFN_IEN_SS\n')])
    new[os.path.join(ss, "sh7095.h")] = changed(os.path.join(ss, "sh7095.h"), [
        (" } SCI;\n\n void SCI_Reset(void) MDFN_COLD;\n",
         " } SCI;\n\n void SCI_Reset(void) MDFN_COLD;\n"
         " // saturn-online: the SCI's line (scilink.cpp), the master's only (the Saturn's rear port)\n"
         " void SCI_Update(void);\n int32 SCI_ByteCycles(void);\n"
         " sscpu_timestamp_t SCI_LastTS, SCI_PollTS;\n"
         " int32 SCI_TxLeft;\t// cycles before TSR's byte has left; 0: TSR is free\n"
         " int32 SCI_RxWait;\t// cycles before the receiver takes the next byte\n"
         " bool SCI_Link;\n")])
    new[os.path.join(ss, "sh7095.inc")] = changed(os.path.join(ss, "sh7095.inc"), [
        (SCI_WRITE_OLD, SCI_WRITE_NEW),
        (SCI_READ_OLD, SCI_READ_NEW),
        ("#if 0\n {\n  const uint32 sci_ip_tmp = (SCI.SSR & SCI.SCR & 0xC4) | (SCI.SSR & 0x38);\n",
         "#if 1\t// saturn-online: on, ERI only with RIE\n {\n"
         "  const uint32 sci_ip_tmp = (SCI.SSR & SCI.SCR & 0xC4) | ((SCI.SCR & 0x40) ? (SCI.SSR & 0x38) : 0);\n"),
        (" SCI.TSR = 0x00;\n\n RecalcPendingIntPEX();\n}\n",
         " SCI.TSR = 0x00;\n SCI_LastTS = SCI_PollTS = timestamp;\n SCI_TxLeft = SCI_RxWait = 0;\n"
         " SCI_Link = (this == &CPU[0]) && SCILink_On();\n\n RecalcPendingIntPEX();\n}\n" + SCI_UPDATE),
        ("void SH7095::FRT_WDT_Update(void)\n{\n",
         "void SH7095::FRT_WDT_Update(void)\n{\n SCI_Update();\t// saturn-online: the SCI's bytes, timed\n"),
        ("  rt = std::min<int32>(rt, wdt_rt);\n }\n\n assert(rt > 0);\n",
         "  rt = std::min<int32>(rt, wdt_rt);\n }\n\n if(SCI_Link && (SCI.SCR & 0x30))\n"
         "  rt = std::min<int32>(rt, 1000);\t// saturn-online: while the SCI runs, SCI_Update every 1000 cycles at most\n\n"
         " assert(rt > 0);\n"),
        (" ATSD(BSC.last_mem_time);\n", " ATSD(BSC.last_mem_time);\n ATSD(SCI_LastTS);\n ATSD(SCI_PollTS);\n"),
        ("  SFVAR(SCI.TSR),\n", "  SFVAR(SCI.TSR),\n  SFVAR(SCI_TxLeft),\n  SFVAR(SCI_RxWait),\n")])
    if "--msys2" in sys.argv[2:]:
        new[os.path.join(src, "drivers", "main.cpp")] = changed(os.path.join(src, "drivers", "main.cpp"), [
            (" extern int mingw_app_type;\n", " int mingw_app_type;\t// MSYS2: its C runtime no longer defines it\n"),
            ("        #if defined(WIN32) && !defined(UNICODE)\n",
             "        #if defined(WIN32) && !defined(UNICODE) && 0\t// MSYS2 builds without UNICODE\n")])

    for path, text in new.items():
        open(path + ".tmp", "w", encoding="latin-1", newline="").write(text)
        os.replace(path + ".tmp", path)
    for f, to in copies:
        shutil.copy(os.path.join(HERE, f), to)
    print("patched:", sys.argv[1])


if __name__ == "__main__":
    main()
