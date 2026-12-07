#!/bin/sh
# Bouwt gcsh.dol en zet hem op een SD volgens de Swiss/Dolphin Depot-indeling: ./deploy.sh /pad/naar/sd
# → <sd>/apps/gcsh/default.dol + opening.bnr (eenmalig; daarna gaat alles via het netwerk, zie `gcsh run`/`put`)
set -e
cd "$(dirname "$0")"
./build.sh
[ -f opening.bnr ] || python3 tools/mkbanner.py make opening.bnr
if [ -n "$1" ]; then mkdir -p "$1/apps/gcsh" && cp -v gcsh.dol "$1/apps/gcsh/default.dol" && cp -v opening.bnr "$1/apps/gcsh/" && sync
else echo "Gebouwd: $PWD/gcsh.dol (+ opening.bnr); op de SD: apps/gcsh/default.dol + apps/gcsh/opening.bnr"; fi
