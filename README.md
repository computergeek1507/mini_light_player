# mini_light_player

[![build](https://github.com/computergeek1507/mini_light_player/actions/workflows/build.yml/badge.svg)](https://github.com/computergeek1507/mini_light_player/actions/workflows/build.yml)

A small, headless player for [xLights](https://xlights.org/) `.fseq` sequence files. It is a player only, for a Raspberry Pi, a Linux box or a Windows PC: upload sequences in a browser, arrange them into playlists, and schedule them. It reads a show folder's `xlights_networks.xml`, streams sequence data to E1.31, Art-Net and DDP controllers over UDP, and plays the matching audio track in sync. No Qt, no desktop needed — meant to sit on a Pi or a spare box near the controllers and just run the show.

![The web interface with a playlist running](docs/images/playlists.png)

| Schedule | Files | Remote Falcon |
| --- | --- | --- |
| ![Schedules on a phone](docs/images/phone-schedule.png) | ![Uploaded sequences on a phone](docs/images/phone-files.png) | ![Remote Falcon settings on a phone](docs/images/phone-settings.png) |

## Features

- **FPP Connect** — xLights can send sequences, audio, controllers and playlists straight to it.
- **Remote Falcon** — viewers can request or vote for sequences from their phones.
- **Web interface** (`--web`) for uploading sequences and audio, building playlists, scheduling them, and starting or stopping the show from a phone. It is compiled into the binary and needs no internet access.
- Reads xLights `xlights_networks.xml` and drives **E1.31 (sACN)**, **Art-Net** and **DDP** outputs, splitting a single network row across multiple universes when it needs more than 512 channels.
- Drives **LED panels** on a Colorlight receiver card from a network port of its own.
- Plays **musical sequences** (`.fseq` + audio) with the light data locked to the audio playback position, and **animation sequences** (`.fseq` alone) on a steady wall-clock timer.
- Reads and writes `mini_light_player.json` playlists and day/time schedules, so the player can run unattended and pick up a show automatically at the scheduled time. `scottplayer.json`, the name the original Qt player used, is also recognized for shows that already have one.
- Can act as an **FPP multisync** master, broadcasting start/sync/stop packets to remote FPP players on the network, or as a **remote** that follows one.
- Optional live terminal dashboard (`--tui`, in builds compiled with `-DMINIPLAYER_ENABLE_TUI=ON`) showing what's playing, progress, the active schedule and a log tail.
- Sends a blackout frame and handles Ctrl+C cleanly, so stopping the player doesn't leave props stuck lit on the last frame shown.

## Raspberry Pi and Linux

### SD card image

The quickest way to a Raspberry Pi 3, 4, 5 or Zero 2 W. The image is Raspberry Pi OS Lite (64-bit) with the player installed and I2C turned on for an [OLED](#oled-status-screen).

1. Install [Raspberry Pi Imager](https://www.raspberrypi.com/software/) 2 or newer.
2. Download [mini_light_player-pi.rpi-imager-manifest](../../releases/download/latest/mini_light_player-pi.rpi-imager-manifest) and open it with Imager. It downloads the image by itself, and with this file it offers to set up Wi-Fi, a user and SSH. Get the file again each time, as the latest build is replaced.
3. Choose the board, *Mini Light Player* and the card, and write it.
4. Start the Pi and open <http://lightplayer.local>, or the name given in Imager. The first start takes a few minutes.

With a network cable, none of the customisation is needed. Then `mini_light_player-pi-arm64.img.xz` can also be written directly, with *Use custom* in Imager or another program. Under Settings, set the clock once, which also sets the time zone.

Writing the card again erases the show on it. To update the player and keep the show, log in with SSH and run the installer below.

### Installer

On a Raspberry Pi use Raspberry Pi OS **Lite**, Bookworm or newer. The desktop version also works, but its sound server tends to hold on to the sound card.

On a 64-bit Pi, download `mini_light_player-linux-arm64.tar.gz` from the [latest build](../../releases/tag/latest), then as below. On a PC with Ubuntu, Kubuntu or Debian, use `mini_light_player-linux-amd64.tar.gz` instead.

```
tar xzf mini_light_player-linux-arm64.tar.gz
cd mini_light_player
sudo ./install.sh
```

That installs a systemd service which starts at boot, and prints the address of the web interface. Run it again with a newer version to update; the show is left alone. `--port 8080` picks another port than 80, `--show /path` uses an existing show folder (the service user, `lightplayer`, needs write access to it) and `--uninstall` removes the service but not the show.

On 32-bit Raspberry Pi OS, [build](#building) it on the machine first and pass the binary: `sudo packaging/linux/install.sh build/mini_light_player`. Building takes a while on a Pi and `cmake --build build -j1` avoids running out of memory on a 1 GB one.

`journalctl -u mini_light_player -f` follows the log. See [Clock](#clock) if the Pi has no internet connection.

### Ubuntu and Kubuntu

22.10 and newer work, including 26.04. On the desktop editions:

- The service runs outside your login, so it cannot use the desktop's sound system. Under Settings, pick the sound card itself instead of *System default*, ideally one the desktop does not use.
- Turn off automatic suspend in the power settings, or the show stops with the computer.

On Ubuntu Server, install `libasound2t64` for sound. The network settings in the web interface need NetworkManager, which the desktop editions use and Ubuntu Server does not.

## Windows

```
mini_light_player.exe C:\path\to\show --web
```

Then open the address it prints, normally <http://localhost:8080>. If another program has that port, the next free one up to 8089 is used; `--web=8090` picks one yourself. Allow it through the firewall when Windows asks, to reach it from a phone. To start it with Windows, put a shortcut to that command in the folder that `shell:startup` opens. File names with accents need Windows 10 version 1903 or newer.

## FPP Connect

xLights sees the player as an FPP, so *Tools > FPP Connect* can fill it directly:

- Tick the player, choose the sequences and set **UDP Out** to *All*. That sends the E1.31, Art-Net and DDP controllers.
- FSEQ types *V2 zstd*, both *V2 Sparse* types and *V1* work. Sequences and audio that have not changed are skipped.
- **Playlist** adds the sequences to a playlist here.
- *Models* and *Controller* uploads are for FPP hardware and overlays, which this player does not have. Leave them off.

If the player does not show up, use *Add FPP* with its address. FPP Connect assumes port 80, and only newer versions of xLights find a player on another port, so prefer port 80. The player reports itself as FPP 9.5.

What FPP Connect sends is kept in `co-universes.json`, FPP's own format, and replaces the network controllers of `xlights_networks.xml`. The same file from an existing FPP can be uploaded on the Files page. Uploading `xlights_networks.xml` there goes back to that one.

## FPP remote mode

Set *Mode* to *Remote* under Settings, and the player plays whatever an FPP player plays, in step with it. The main player can also be another mini_light_player.

- On the main FPP, turn on MultiSync. On a mini_light_player, that is *FPP MultiSync* under Settings.
- Put the same sequences on this player, under the same names. If several folders here hold one of that name, the newest plays. FPP Connect sees that it is a remote and leaves the audio out. If one is missing, the web interface names it.
- Set up this player's own controllers here, with FPP Connect or `xlights_networks.xml`.

It plays lights only, no sound or video. Its own playlists, schedule and Remote Falcon are off in this mode. A remote that is switched on during a sequence joins in, and if the main player disappears, the sequence runs to its end. Both must be on the same network, and Wi-Fi may delay or drop MultiSync packets, so a cable is better.

## Remote Falcon

The player can take requests and votes from [Remote Falcon](https://remotefalcon.com) itself, without the FPP plugin. Under Settings:

1. Turn on *Use Remote Falcon* and enter the show token from your Remote Falcon account.
2. Pick the playlist viewers choose from and press *Sync playlist*. This replaces the active sequences on Remote Falcon. Later changes to that playlist are synced by themselves.

Whether viewers request or vote is set on Remote Falcon. A few seconds before a sequence ends, the player asks for the next request or the winner, plays it, and then goes on with the show. Alternatively a request can start right away; the interrupted sequence is not resumed, the show goes on with the one after it.

This works while a schedule or a playlist is running, not when idle. It needs an internet connection, and when that fails the show simply goes on. Song titles and artists are not sent, so set those on Remote Falcon. The token is stored in `player_settings.json` in the show folder; leave that file out when sharing a show.

Use one player per show token: turn off the plugin on an FPP that uses the same one, or they will take each other's requests.

## Serial DMX and Renard

Serial outputs always come from `xlights_networks.xml`, also next to controllers sent by FPP Connect:

- **DMX** — Enttec USB Pro and compatibles
- **OpenDMX** — bare USB to RS485 adapters, up to 512 channels
- **Renard** — at the baud rate set in xLights

The port names in that file are those of the computer xLights runs on. Under Settings, choose which adapter `COM7` stands for on this machine. A port too slow for the frame rate skips frames and stays in time with the music.

## Colorlight LED panels

The player can drive LED panels through a Colorlight receiver card (5A-75B, 5A-75E and similar) by itself, without [ddp2colorlight](https://github.com/computergeek1507/ddp2colorlight) or another player in between.

1. Set up the card for your panels with Colorlight's own software, once.
2. Connect it to a gigabit network port that has nothing else on it. The Raspberry Pi 4 and 5 have one, a Pi 3 and older do not. Use Wi-Fi or a second (USB) network adapter for the web interface and other controllers.
3. Under Settings, choose that port at *Colorlight LED panels*, then enter the size in pixels and the start channel.

Neither `xlights_networks.xml` nor FPP Connect describes these panels, so the start channel has to be the one the matrix has in xLights. The matrix has to run in rows from the top left. In xLights, export the sequence so that those channels are in it.

On Linux this needs the right to send raw network packets. The installer takes care of that; after an update from an older version, run it again. Otherwise start the player as root or use `sudo setcap cap_net_raw+ep mini_light_player`. On Windows, install [Npcap](https://npcap.com).

## OLED status screen

On Linux and Raspberry Pi, a small I2C screen can show the address, what is playing and what is next. SSD1306 (128x64 and 128x32) and SH1106 (128x64) are supported. This is a rendering of what the 128x64 ones show:

<img src="docs/images/oled.png" alt="Address, clock, song, playlist and progress on the OLED screen" width="384">

Wire it to 3.3V, ground, SDA (pin 3) and SCL (pin 5) of the Pi, run the installer once with `--i2c`, and choose the type under Settings. If the picture is shifted by two columns, it is the other of the two chips.

## Network settings

On systems with NetworkManager, such as Raspberry Pi OS Bookworm and newer and desktop Ubuntu, Settings can switch Ethernet and Wi-Fi between DHCP and a fixed address.

A change is a trial. Open the player at its new address and press **Keep** within two minutes, or the old settings come back. They also come back after a power cut in between.

For an Ethernet port that only leads to controllers, use a fixed address and leave the gateway and DNS empty, so that internet traffic keeps using Wi-Fi. Joining a Wi-Fi network is not possible here, use `sudo nmtui` for that.

## Clock

Schedules follow the clock of the machine. Most Raspberry Pis have no battery backed clock, so one without internet access continues after a power cut from about when it lost power.

The web interface shows a warning when the player's clock differs from the phone or computer it is open on. **Set clock**, there or under Settings, copies the time and the time zone from that device. The time zone is remembered, and only used by the player. The time is lost again at the next power cut.

To keep it through power cuts, add a DS3231 clock module. It shares the I2C pins with an OLED. Run the installer with `--i2c`, add `dtoverlay=i2c-rtc,ds3231` to `/boot/firmware/config.txt`, reboot, and once the time is right store it with `sudo hwclock -w`. A Raspberry Pi 5 has a clock already and only needs its battery.

A schedule for every day, from 12:00 AM to 12:00 AM, runs all the time and does not depend on the clock.

## Web interface

- **Files** — takes `.fseq`, `.mp3`, `.wav`, `.flac`, `.m4a`, `.mp4` and `xlights_networks.xml`. Uploads go into `sequences/` and `music/` in the show folder, or over an existing file of the same name. Files copied in some other way show up too.
- **Playlists** — a sequence uses the audio named inside it unless another file is picked.
- **Schedule** — a playlist repeats from its start time until its end time, and the song playing at the end finishes. Where two overlap, the higher one in the list wins. A window past midnight belongs to the day it starts on.
- Playing something by hand takes over from the schedule until it ends. **Stop** also holds the running schedule until its window closes, or until **Resume schedule**.

There is no login: anyone who can reach the port can change the show, so keep it on your own network and do not forward the port.

The API behind it is plain JSON, see [`src/web/WebServer.cpp`](src/web/WebServer.cpp). Anything but a `GET` needs an `X-Mini-Player` header, which stops other web sites from sending commands through your browser:

```
curl -X POST -H "X-Mini-Player: 1" -d '{"playlist":"Main","repeat":true}' http://player/api/play
curl -X PUT -H "X-Mini-Player: 1" -T Song.fseq "http://player/api/files?name=Song.fseq"
```

## Usage

```
mini_light_player <show_folder> --web[=port] [--multisync]
mini_light_player <show_folder> [sequence.fseq] [media_file] [--multisync]
```

- `show_folder` — an xLights show directory containing `xlights_networks.xml` (and optionally a `mini_light_player.json` or `scottplayer.json`).
- `sequence.fseq` — play this sequence once and exit. May be an absolute path or just a file name, in which case the show folder is searched for it. Omit this to instead follow the schedules in `mini_light_player.json`/`scottplayer.json` until interrupted.
- `media_file` — override the audio file named inside the `.fseq`.
- `--web[=port]` — serve the web interface, on port 8080 unless given, or the next free one up to 8089. Cannot be combined with `--tui` or a single sequence.
- `--multisync` — act as an FPP multisync master, sending start/sync/stop packets to `239.70.80.80:32320` for remote FPP players to follow. Off by default.
- `--tui` — show a live status dashboard (current sequence and progress, active schedule, log tail) instead of plain log lines. Only available in builds compiled with `-DMINIPLAYER_ENABLE_TUI=ON` (see [Building](#building)); a build without it logs a warning and falls back to plain output.

```
# Play one sequence and exit
mini_light_player /path/to/show MySequence.fseq

# Follow the show's own playlists/schedule, driving remote FPP players too
mini_light_player /path/to/show --multisync
```

## Building

Requires CMake 3.20+ and a C++23 compiler (MSVC 2022, or gcc 12 and newer). On Debian, Ubuntu and Raspberry Pi OS: `sudo apt install build-essential cmake git`. Dependencies are fetched automatically at configure time via [CPM](https://github.com/cpm-cmake/CPM.cmake) — nothing needs to be installed beforehand beyond the compiler and CMake itself.

```
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
```

The binary is built at `build/mini_light_player` (`build/Release/mini_light_player.exe` on Windows with the Visual Studio generator).

`python3 tests/web_test.py build/mini_light_player` runs a show end to end against the binary and checks what it sends.

### Windows with Visual Studio

```
cmake -S . -B build -G "Visual Studio 17 2022"
cmake --build build --config Release
```

(`VS2022.bat` does the same, generating into `cmake_vs/`.)

### Optional terminal dashboard (`--tui`)

Off by default - a headless box has no use for it, and it needs a real attached terminal. To build it in:

```
cmake -S . -B build -DMINIPLAYER_ENABLE_TUI=ON
cmake --build build --config Release
```

This fetches [FTXUI](https://github.com/ArthurSonzogni/FTXUI) (MIT licensed, no other dependencies) and enables `--tui`. Windows terminal support is community-contributed rather than a first-class target of that library, so if the dashboard misbehaves on Windows, plain output (the default) is the reliable fallback.

## Prebuilt binaries

Every push to `main` builds a Windows `.exe`, a Linux x86_64 AppImage, and Linux archives with an installer for the Raspberry Pi (arm64) and PCs (amd64), and an SD card image for the Raspberry Pi — and once all tests pass, publishes them as the [latest prerelease](../../releases/tag/latest), replacing the one before. Pushing a `v*` tag makes a permanent [release](../../releases):

```
git tag v0.1.0
git push origin v0.1.0
```

The AppImage is built on Ubuntu 24.04 and needs glibc 2.39 or newer on the machine that runs it.

## Show folder layout

The player expects the same folder xLights itself uses:

```
show_folder/
├── xlights_networks.xml     # controller/output configuration (required)
├── mini_light_player.json   # playlists and schedules (optional)
├── player_settings.json     # audio output, volume, multisync (from the web interface)
└── Sequences.../*.fseq      # sequence files, referenced by name or path
```

If both `mini_light_player.json` and `scottplayer.json` are present, `mini_light_player.json` wins. Whichever one was loaded is the one saved back to, so an existing `scottplayer.json` show isn't forced to rename anything.

`mini_light_player.json` holds playlists of `{seq, media}` items and schedules with a day-of-week list, a date range and a time-of-day window. A working example is at [`examples/mini_light_player.json`](examples/mini_light_player.json):

```json
{
    "playlists": [
        { "name": "Main", "items": [ { "seq": "Show.fseq", "media": "Show.mp3" } ] }
    ],
    "schedules": [
        {
            "playList": "Main",
            "enabled": true,
            "startDate": "2020-01-01", "endDate": "2099-12-31",
            "startTime": "17:00:00.000", "endTime": "22:00:00.000",
            "days": ["Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun"]
        }
    ]
}
```

An end time earlier than the start time is treated as running past midnight.

## Known limitations

- Serial output covers DMX, OpenDMX and Renard; other serial types are skipped. So are KiNet and Twinkly.
- One Colorlight card (or chain of cards acting as one screen) per player.
- Audio is mp3, wav, flac, or the AAC sound track of an mp4, m4a or mov file. There is no picture, and other sound in such files (AC-3, Opus, ALAC) does not play.
- Art-Net broadcast/multicast discovery isn't supported; unicast Art-Net works normally.
- FPP multisync only sends to the standard multicast group; there's no unicast target list. As a remote it receives both, but does not take FPP commands.

## License

GPL-3.0 — see [LICENSE](LICENSE).

It has to be the GPL, version 3, as long as it uses [Minimal-Socket](https://github.com/andreacasalino/Minimal-Socket) (GPL 3) and [FAAD2](https://github.com/knik0/faad2) (GPL 2 or later). Code from FAAD2 is copyright (c) Nero AG, www.nero.com. The fseq reader comes from FPP (LGPL 2.1 or later), the Colorlight output from ddp2colorlight (MIT). The other libraries have permissive licences.
