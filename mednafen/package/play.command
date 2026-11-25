#!/bin/bash
# saturn-online: starts Mednafen with the NetLink modem cartridge on the disc in disc/.
root="$(cd "$(dirname "$0")" && pwd)"
exe="$root/bin/mednafen"
mhome="$root/mednafen_home"
addr_file="$root/relay_address.txt"
fail() { echo; echo "ERROR: $1"; read -r -p "Press Enter to close" _; exit 1; }

[ -x "$exe" ] || fail "bin/mednafen is missing or not executable. Unzip with Finder or 'ditto -x -k'."
[ -f "$mhome/firmware/mpr-17933.bin" ] || [ -f "$mhome/firmware/sega_101.bin" ] ||
  fail "No Saturn BIOS. Put mpr-17933.bin (US/EU) or sega_101.bin (Japan) in: $mhome/firmware"
cue=""
for f in "$root"/disc/*.cue "$root"/disc/*.CUE; do [ -f "$f" ] && { cue="$f"; break; }; done
[ -n "$cue" ] || fail "No .cue file. Put the disc (.cue and its files) in: $root/disc"

saved="127.0.0.1:4822"
[ -f "$addr_file" ] && saved="$(head -n 1 "$addr_file" | tr -d '\r\n ')"
read -r -p "Relay address host:port [$saved]: " addr
addr="$(printf '%s' "${addr:-$saved}" | tr -d ' ')"
case "$addr" in ?*:[0-9]*) ;; *) fail "The address must look like host:port." ;; esac
if [ "$addr" != "$saved" ]; then
  read -r -p "Remember this address? (y/N) " a
  case "$a" in [yY]*) printf '%s\n' "$addr" > "$addr_file" ;; esac
fi
read -rs -p "The relay's secret (Enter: none, not shown): " secret; echo

echo "Starting Mednafen with $(basename "$cue"), relay $addr ..."
if [ -n "$secret" ]; then export MDFN_NLMODEM_SECRET="$secret"; else unset MDFN_NLMODEM_SECRET; fi
MDFN_NLMODEM="$addr" MEDNAFEN_HOME="$mhome" "$exe" -ss.cart nlmodem "$cue"
