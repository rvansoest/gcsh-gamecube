# gcsh — an SSH server for the GameCube

Develop GameCube homebrew without swapping SD cards. Start `gcsh.dol` once; after that a normal `ssh`, `scp` or `sftp` client gives you a shell, file transfer, screenshots, and the ability to **upload and run a `.dol` over the network**.

![icon](icon.png)

> Status: login, shell, `scp`/`sftp`, `screenshot` and `run` are verified on real hardware (GameCube + PicoBoot + LaserBear ETH2SP1 + SD2SP2). Pairing with the A button and `reset` are verified too. `runfile` (`run <path on SD>`) is verified as well.

## Features
**Remote access**
- SSH-2 server on port 22 with ed25519 public-key login; no passwords.
- Interactive shell, one-off commands (`ssh <ip> <command>`), SFTP and `scp`.
- Pairing with one button: press A and the next key that connects is trusted and stored on the SD card.

**Files on the SD card** (SD2SP2, or SD Gecko in slot A or B)
- Browse and manage: `pwd`, `cd`, `ls`, `cat`, `cp`, `mv`, `rm`, `mkdir`.
- Upload and download with `scp`, `sftp` or `ssh <ip> 'put /path' < file`; resume an interrupted upload with `sftp reput`.

**Developing and testing**
- `run < app.dol`: send a program over the network and start it right away, without touching the SD card (up to 6 MB).
- `run /path/app.dol`: start a program that is already on the card.
- `screenshot`: the current screen as a PNG, to your computer or saved on the card.
- `reset`: back to your menu (starts `/swiss-gc.dol`, otherwise a hot reset).
- `info`: version, IP address and whether an SD card was found. `speed [MB]`: measure the encrypted transfer rate
  (`tools/netspeed.py` measures the raw network speed).

**On the console**
- Shows the IP address, a status bar (waiting, pairing, connected) with who is connected, and a log.
- **A** starts pairing for 60 seconds, **START** returns to the boot menu; any controller port.

**On your computer**
- Any normal SSH client works. `client/gcsh` is an optional small wrapper:
  `gcsh -H <ip> info | ls | get | put | put -r | screenshot | run | runfile | reset | shell`.

## What you need
- A GameCube that runs homebrew `.dol` files (e.g. via Swiss).
- A network adapter supported by [libogc2](https://github.com/extremscorner/libogc2): Nintendo BBA, LaserBear ETH2SP1, ETH2GC, … (DHCP on your LAN).
- An SD card in an SD2SP2 / SD Gecko slot adapter for file access and to store your SSH key. Without an SD, only `run`, `screenshot`, `reset` and `info` work (and the host key and keys are not persisted).

## Install and first use
1. Put `gcsh.dol` on the SD card as `apps/gcsh/default.dol` together with `opening.bnr` (the banner Swiss shows; same layout as Dolphin Depot apps; `./deploy.sh /path/to/sd` does it) and start it from Swiss. The screen shows the IP address and a status bar (**WAITING** / **PAIRING** / **CONNECTED**).
2. Press **A** on the controller (any port): *pairing mode*, 60 seconds. Connect with `ssh <ip>` — your public key (ed25519) is accepted and saved in `SD:/gcsh/authorized_keys`. You can also paste ed25519 public keys into that file yourself.
3. From now on: `ssh <ip>` for an interactive shell (`help` lists the commands).

```
ssh <ip> screenshot > shot.png            # PNG of the current screen
ssh <ip> run < app.dol                    # load and start a .dol over the network (no SD write)
ssh <ip> 'put /dir/file.bin' < file.bin   # upload to the SD
ssh <ip> cat /dir/file.bin > file.bin     # download from the SD
scp file.bin <ip>:/dir/                   # scp/sftp work too (SFTP v3)
ssh <ip> reset                            # starts /swiss-gc.dol from the SD (back to your menu); falls back to a hot reset (original IPL)
```
Shell commands: `help pwd cd ls cat cp mv rm mkdir info screenshot [path] run <path> reset exit`.

## Large files (ISOs) and fragmentation
- `put` over `scp` restarts from zero. `gcsh put -r <local> <remote>` resumes an interrupted upload (`sftp reput`, writes from the current remote size). Verify the tail afterwards, because FAT only records the size on a clean close.
- A resumed or interrupted upload can leave the file fragmented, and Swiss then refuses it ("too fragmented"). Fix: `cp` the file on the card to a new name, `rm` the old one, `mv` the copy back (sequential rewrite, ~17 min for 1.4 GB). This worked for a GameCube ISO on 2026-12-02.
- Paths with spaces need `"double quotes"` inside the command; the client does this for you.

## Security notes
- Only **ed25519 public-key** logins; no passwords. The host key is generated on the first start and stored in `SD:/gcsh/hostkey` — it is per console, nothing secret is in the `.dol`, so you can share the build.
- Pairing mode accepts the **first** key that connects for 60 seconds: only press A when you are in front of the console.
- The crypto is [Monocypher](https://monocypher.org); entropy on a GameCube is weak (timing jitter), so this is for your LAN, not for the internet.

## Limits
- One connection at a time, one channel. `.dol` files up to 6 MB; their sections must stay below `0x810FF000`.
- After `run`, the server is gone (the new program owns the console). `gcsh` ≥ 0.4 hands over the heap start address correctly, so large programs start fine.
- The server only knows its own screen; to screenshot your own program, link an SSH server into it (future work).

## Building
Docker or podman is enough (toolchain from the `ghcr.io/extremscorner/libogc2` image):
```
./build.sh                 # → gcsh.dol
make -f Makefile.host && ./hosttest /tmp/root 2222    # the same server on a PC, to test with real ssh/scp/sftp
```

## License
MIT (see `LICENSE`). Uses Monocypher (BSD-2-Clause / CC0). Not affiliated with Nintendo.
