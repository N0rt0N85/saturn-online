saturn-online: Mednafen with the NetLink, the USB cartridge, the serial port
===========================================================================

Mednafen 1.32.1, the Sega Saturn emulator, with saturn-online's links:
the NetLink modem cartridge (a game that dials reaches a relay over TCP),
antime's USB dev cartridge and the rear serial port (both reach the PC
bridge, or for the serial port another Mednafen: a link cable).
Built from https://github.com/N0rt0N85/saturn-online (its mednafen/ folder).

WHAT YOU NEED
- A Saturn BIOS of your own, which cannot be given here: mpr-17933.bin (US or
  Europe) or sega_101.bin (Japan), in mednafen_home/firmware.
- A disc that uses the NetLink (.cue and its files) in disc/. The Squares
  example is on the same Releases page.
- A relay: relay/relay.py of saturn-online on your computer (127.0.0.1:4822,
  the default), or the address someone gives you.

START
Windows: double-click play.bat. macOS: double-click play.command.
It asks for the relay's address (Enter: 127.0.0.1:4822) and its secret
(Enter: none). Two consoles on one computer: copy the whole folder, one copy
per console (Mednafen locks its mednafen_home folder).

Keys: Alt+Shift+1 sets the pad of port 1 (press it in the emulator window and
follow the prompts). Alt+Enter: full screen.

play.bat and play.command start the NetLink. By hand: MDFN_NLMODEM=host:port,
MDFN_NLMODEM_SECRET=secret (if the relay has one),
MEDNAFEN_HOME=<this folder>/mednafen_home, then
  mednafen -ss.cart nlmodem disc/game.cue
The USB cartridge: MDFN_USBCART=listen:4831 and -ss.cart usbcart, then the
bridge with --port socket://127.0.0.1:4831. The link cable: MDFN_SCILINK=
listen:4832 on one copy, MDFN_SCILINK=127.0.0.1:4832 on the other.
More settings: the README of saturn-online/mednafen.

macOS: Apple Silicon only (arm64). macOS blocks what comes from the Internet:
run once in Terminal  xattr -dr com.apple.quarantine <this folder>
or right-click play.command > Open > Open.

LICENCE AND SOURCE
GPL-2.0-or-later (COPYING). source/SOURCE.txt tells how to rebuild this exact
program; the Mednafen source it starts from is on the same Releases page.
Documentation/ is Mednafen's own manual: its last section holds the licences
and notices of the code that Mednafen contains. The libraries that come with
the program, with their versions, licences and sources: licenses/README.txt.
