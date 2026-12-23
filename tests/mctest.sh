#!/bin/bash
# Host-test van de mc-commando's met een nagemaakte kaart (tests/fakecard) en een echte ssh-client. Gebruik: tests/mctest.sh
cd "$(dirname "$0")/.." || exit 1
T=$(mktemp -d); trap 'kill $P 2>/dev/null; rm -rf "$T"' EXIT
make -s -B -f Makefile.host || exit 1
mkdir -p "$T/root/gcsh"; ssh-keygen -qt ed25519 -N '' -f "$T/k"; cp "$T/k.pub" "$T/root/gcsh/authorized_keys"
PORT=2299; bad=0
start() { [ -n "$P" ] && { kill $P; wait $P 2>/dev/null; }; env $1 ./hosttest "$T/root" $PORT 2>"$T/log" & P=$!; sleep 0.5; }
g() { ssh -F none -i "$T/k" -o IdentitiesOnly=yes -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR -p $PORT 127.0.0.1 "$@"; }
t() { local want=$1 what=$2; shift 2; "$@" >"$T/out" 2>&1; local rc=$?; if [ $rc = "$want" ]; then echo "ok    $what"; else echo "FAIL  $what (exit $rc, expected $want)"; cat "$T/out"; bad=1; fi; }
gci() { python3 -c "
import sys,os,struct
n,code,name,seed=int(sys.argv[1]),sys.argv[2].encode(),sys.argv[3].encode(),int(sys.argv[4])
sys.stdout.buffer.write(code+b'\xff\x02'+name.ljust(32,b'\0')+struct.pack('>IIHHBBHHHI',1234,64,5,5,0x1c,0,5,n,0xffff,4)+bytes((i*seed>>3)&255 for i in range(n*8192)))" "$@"; }
gci 3 GALE01 SuperSmash 7 >"$T/a.gci"; gci 5 GALE01 SuperSmash 9 >"$T/b.gci"; gci 2 GZLE01 SuperSmash 3 >"$T/c.gci"
gci 1 GALE01 12345678901234567890123456789012 3 >"$T/n32.gci"; gci 60 GALE01 big 3 >"$T/big.gci"; head -c 5000 /dev/urandom >"$T/r"
start X=1
t 0 "ls, both slots" g mc ls;              grep -q "slot A: 59 of 59" "$T/out" && grep -q "slot B: no memory card" "$T/out" || { echo FAIL text; bad=1; }
t 1 "ls B: no card" g mc ls B
t 0 "put gci" g mc put A <"$T/a.gci"
t 0 "get gci is identical" bash -c "$(declare -f g); T=$T PORT=$PORT; g mc get A SuperSmash | cmp - $T/a.gci"
t 0 "get -r gives the data" bash -c "$(declare -f g); T=$T PORT=$PORT; g mc get -r A GALE01/SuperSmash | cmp - <(tail -c +65 $T/a.gci)"
t 1 "put existing without -f" g mc put A <"$T/b.gci"
t 0 "put -f with another size" g mc put -f A <"$T/b.gci"
t 0 "same name, other game" g mc put A <"$T/c.gci"
t 1 "ambiguous name" g mc get A SuperSmash
t 0 "get by @number" bash -c "$(declare -f g); T=$T PORT=$PORT; g mc get A @1 | cmp - $T/c.gci"
t 0 "32-character name" g mc put A <"$T/n32.gci"
t 1 "too large for the card" g mc put A <"$T/big.gci"
t 1 "no gci" g mc put A <"$T/r"
t 1 "raw put without game id" g mc put -r A list <"$T/r"
t 0 "raw put" g mc put -r A SCGC00/list <"$T/r"
t 0 "raw data comes back, padded" bash -c "$(declare -f g); T=$T PORT=$PORT; g mc get -r A list >$T/r2; [ \$(stat -c %s $T/r2) = 8192 ] && cmp -n 5000 $T/r $T/r2"
t 0 "rm" g mc rm A SCGC00/list
t 1 "rm again" g mc rm A SCGC00/list
t 2 "usage" g mc
t 0 "date" g date
t 0 "date set" g date 2026-12-23 09:08:07;  grep -q "klok: $(TZ= date -d "$(date -d '2026-12-23 09:08:07' '+@%s')" +%s)" "$T/log" || { echo FAIL text; bad=1; }
t 1 "impossible date" g date 2026-02-30 10:00:00
t 2 "date usage" g date 2026-02-03
start FAKECARD_FAIL=2
g mc put A <"$T/a.gci" >/dev/null
t 1 "failed write" g mc put -f A <"$T/b.gci"; grep -q "old version put back" "$T/out" || { echo FAIL text; bad=1; }
t 0 "old version is still there" bash -c "$(declare -f g); T=$T PORT=$PORT; g mc get A SuperSmash | cmp - $T/a.gci"
exit $bad
