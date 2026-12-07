#!/usr/bin/env python3
"""Meet de effectieve TCP-snelheid van de GameCube-netwerkadapter via gcsh (poort 22 met "SEND/RECV" i.p.v. een SSH-banner; RAM↔netwerk, geen SD/encryptie).
Gebruik: netspeed.py <ip> [MB]   — meet beide richtingen (pc→GameCube en GameCube→pc), plus de SSH-snelheid (versleuteld)."""
import socket, subprocess, sys, time
ip = sys.argv[1]; mb = int(sys.argv[2]) if len(sys.argv) > 2 else 4; n = mb * 1024 * 1024
def conn():
    s = socket.create_connection((ip, 22), timeout=30); s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
    buf = b""
    while not buf.endswith(b"\n"): buf += s.recv(1)   # de SSH-banner van de server negeren
    return s
# pc -> GameCube
s = conn(); s.sendall(b"RECV %d\n" % n)
while not s.recv(3).startswith(b"GO"): pass
data = bytes(range(256)) * 32; sent = 0; t0 = time.time()
while sent < n: s.sendall(data[:min(len(data), n - sent)]); sent += min(len(data), n - sent)
rep = s.recv(64).decode().split(); dt = time.time() - t0; s.close()
gc_ms = int(rep[2]) if len(rep) == 3 else 0
print(f"pc → GameCube : {n/1024/dt:7.0f} KB/s (pc-meting)   {n/1024*1000/gc_ms if gc_ms else 0:7.0f} KB/s (GameCube-meting) = {n*8/dt/1e6:5.2f} Mbit/s")
# GameCube -> pc
s = conn(); s.sendall(b"SEND %d\n" % n); got = 0; t0 = time.time()
while got < n:
    c = s.recv(65536)
    if not c: break
    got += len(c)
dt = time.time() - t0; s.close()
print(f"GameCube → pc : {got/1024/dt:7.0f} KB/s (pc-meting)                                = {got*8/dt/1e6:5.2f} Mbit/s")
# SSH (versleuteld, RAM)
t0 = time.time(); p = subprocess.run(["ssh", "-o", "BatchMode=yes", ip, f"speed {mb}"], stdout=subprocess.PIPE); dt = time.time() - t0
print(f"SSH (versleuteld): {len(p.stdout)/1024/dt:7.0f} KB/s ({len(p.stdout)/1024/1024:.1f} MB in {dt:.1f} s) = {len(p.stdout)*8/dt/1e6:5.2f} Mbit/s")
