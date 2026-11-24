#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""apply_patch.py MEDNAFEN_SRC [--msys2]: add the NetLink modem cartridge to an unpacked Mednafen 1.32.1 source.

Copies nlmodem.cpp and nlmodem.h to src/ss/cart/, then enables the lines Mednafen already has, commented out, for CART_NLMODEM:
the include and the case in src/ss/cart.cpp, and the "nlmodem" value of ss.cart in src/ss/ss.cpp. No Makefile changes: cart.cpp
includes nlmodem.cpp. Refuses a source that is already patched or of another version.

--msys2: two more changes, only to build with MSYS2's MINGW64 toolchain:
  - define mingw_app_type, which its C runtime no longer provides;
  - remove the check that quits on Windows NT when UNICODE is not defined.
"""
import os
import shutil
import sys

HERE = os.path.dirname(os.path.abspath(__file__))


def change(path, pairs):
    s = open(path, encoding="latin-1").read()
    for old, new in pairs:
        if s.count(old) != 1:
            sys.exit("%s: %r found %d times, expected once (already patched, or not Mednafen 1.32.1)" % (path, old, s.count(old)))
        s = s.replace(old, new)
    open(path + ".tmp", "w", encoding="latin-1", newline="").write(s)
    os.replace(path + ".tmp", path)


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    src = os.path.join(sys.argv[1], "src")
    if not os.path.isfile(os.path.join(src, "ss", "cart.cpp")):
        sys.exit("%s: not a Mednafen source (no src/ss/cart.cpp)" % sys.argv[1])
    change(os.path.join(src, "ss", "cart.cpp"), [
        ('//#include "cart/nlmodem.h"\n', '#include "cart/nlmodem.h"\n#include "cart/nlmodem.cpp"\n'),
        ("//  case CART_NLMODEM:\n//\tCART_NLModem_Init(&Cart);\n//\tbreak;\n", "  case CART_NLMODEM:\n\tCART_NLModem_Init(&Cart);\n\tbreak;\n")])
    change(os.path.join(src, "ss", "ss.cpp"), [
        (' /* { "nlmodem", CART_NLMODEM, gettext_noop("NetLink Modem") }, */', ' { "nlmodem", CART_NLMODEM, gettext_noop("NetLink Modem") },')])
    if "--msys2" in sys.argv[2:]:
        change(os.path.join(src, "drivers", "main.cpp"), [
            (" extern int mingw_app_type;\n", " int mingw_app_type;\t// MSYS2: its C runtime no longer defines it\n"),
            ("        #if defined(WIN32) && !defined(UNICODE)\n", "        #if defined(WIN32) && !defined(UNICODE) && 0\t// MSYS2 builds without UNICODE\n")])
    for f in ("nlmodem.cpp", "nlmodem.h"):
        shutil.copy(os.path.join(HERE, f), os.path.join(src, "ss", "cart", f))
    print("patched:", sys.argv[1])


if __name__ == "__main__":
    main()
