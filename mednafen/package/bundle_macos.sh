#!/bin/sh
# bundle_macos.sh BINARY OUT: puts BINARY in OUT/bin, stripped, with the libraries it needs from outside the system in
# OUT/lib (found again by @executable_path/../lib), and signs them ad hoc so that they run on Apple Silicon.
set -eu
[ $# -eq 2 ] || { echo "usage: bundle_macos.sh BINARY OUT"; exit 2; }
out=$2
brew=$(brew --prefix 2>/dev/null || echo /opt/homebrew)      # where Homebrew keeps the libraries
mkdir -p "$out/bin" "$out/lib"
exe="$out/bin/$(basename "$1")"
strip -o "$exe" "$1"
outside() { otool -L "$1" | awk 'NR > 1 {print $1}' | grep -v -e '^/usr/lib/' -e '^/System/' -e '^@executable_path' || true; }
todo=$(outside "$exe")
while [ -n "$todo" ]; do
  next=""
  for d in $todo; do
    n=$(basename "$d")
    [ -f "$out/lib/$n" ] && continue
    src=$d
    case "$d" in @rpath/*|@loader_path/*) src=$brew/lib/$n ;; esac
    [ -f "$src" ] || { echo "not found: $d"; exit 1; }
    cp -L "$src" "$out/lib/$n"
    chmod u+w "$out/lib/$n"
    next="$next $(outside "$out/lib/$n")"
  done
  todo=$next
done
# Homebrew's SDL2 is sdl2-compat: it loads SDL3 at run time from beside itself, so otool does not list it
if [ -f "$out/lib/libSDL2-2.0.0.dylib" ] && grep -q '@loader_path/libSDL3.dylib' "$out/lib/libSDL2-2.0.0.dylib"; then
  cp -L "$brew/lib/libSDL3.dylib" "$out/lib/libSDL3.dylib"
  chmod u+w "$out/lib/libSDL3.dylib"
fi
for f in "$exe" "$out"/lib/*.dylib; do
  for d in $(outside "$f"); do
    install_name_tool -change "$d" "@executable_path/../lib/$(basename "$d")" "$f" 2>/dev/null
  done
  case "$f" in *.dylib) install_name_tool -id "@executable_path/../lib/$(basename "$f")" "$f" ;; esac
  codesign --force -s - "$f" 2>/dev/null
done
otool -L "$exe"
