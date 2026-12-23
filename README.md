# mini_light_player

[![build](https://github.com/computergeek1507/mini_light_player/actions/workflows/build.yml/badge.svg)](https://github.com/computergeek1507/mini_light_player/actions/workflows/build.yml)

A small, headless player for [xLights](https://xlights.org/) `.fseq` sequence files. It is a player only, for a Raspberry Pi, a Linux box or a Windows PC: upload sequences in a browser, arrange them into playlists, and schedule them. It reads a show folder's `xlights_networks.xml`, streams sequence data to E1.31, Art-Net and DDP controllers over UDP, and plays the matching audio track in sync. No Qt, no desktop needed — meant to sit on a Pi or a spare box near the controllers and just run the show.

## Features

- **Web interface** (`--web`) for uploading sequences and audio, building playlists, scheduling them, and starting or stopping the show from a phone. It is compiled into the binary and needs no internet access.
- Reads xLights `xlights_networks.xml` and drives **E1.31 (sACN)**, **Art-Net** and **DDP** outputs, splitting a single network row across multiple universes when it needs more than 512 channels.
- Plays **musical sequences** (`.fseq` + audio) with the light data locked to the audio playback position, and **animation sequences** (`.fseq` alone) on a steady wall-clock timer.
- Reads and writes `mini_light_player.json` playlists and day/time schedules, so the player can run unattended and pick up a show automatically at the scheduled time. `scottplayer.json`, the name the original Qt player used, is also recognized for shows that already have one.
- Can act as an **FPP multisync** master, broadcasting start/sync/stop packets to remote FPP players on the network.
- Optional live terminal dashboard (`--tui`, in builds compiled with `-DMINIPLAYER_ENABLE_TUI=ON`) showing what's playing, progress, the active schedule and a log tail.
- Sends a blackout frame and handles Ctrl+C cleanly, so stopping the player doesn't leave props stuck lit on the last frame shown.

## Raspberry Pi and Linux

On a Raspberry Pi use Raspberry Pi OS **Lite**, Bookworm or newer. The desktop version also works, but its sound server tends to hold on to the sound card.

On a 64-bit Pi, download `mini_light_player-linux-arm64.tar.gz` from [releases](../../releases), then:

```
tar xzf mini_light_player-linux-arm64.tar.gz
cd mini_light_player
sudo ./install.sh
```

That installs a systemd service which starts at boot, and prints the address of the web interface. Run it again with a newer version to update; the show is left alone. `--port 8080` picks another port than 80, `--show /path` uses an existing show folder (the service user, `lightplayer`, needs write access to it) and `--uninstall` removes the service but not the show.

On 32-bit Raspberry Pi OS or any other Linux, [build](#building) it on the machine first and pass the binary: `sudo packaging/linux/install.sh build/mini_light_player`. Building takes a while on a Pi and `cmake --build build -j1` avoids running out of memory on a 1 GB one.

`journalctl -u mini_light_player -f` follows the log. A Pi has no battery backed clock, so without a network at boot the time, and with it the schedule, will be wrong. The web interface shows the player's clock.

## Windows

```
mini_light_player.exe C:\path\to\show --web
```

Then open <http://localhost:8080>. Allow it through the firewall when Windows asks, to reach it from a phone. To start it with Windows, put a shortcut to that command in the folder that `shell:startup` opens. File names with accents need Windows 10 version 1903 or newer.

## Web interface

- **Files** — takes `.fseq`, `.mp3`, `.wav`, `.flac` and `xlights_networks.xml`. Uploads go into `sequences/` and `music/` in the show folder, or over an existing file of the same name. Files copied in some other way show up too.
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
- `--web[=port]` — serve the web interface, on port 8080 unless given. Cannot be combined with `--tui` or a single sequence.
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

Every push to `main` builds a Windows `.exe`, a Linux x86_64 AppImage and a Linux arm64 archive for the Raspberry Pi — see the [Actions tab](../../actions) for the latest build's artifacts. Pushing a `v*` tag additionally publishes them to a [GitHub release](../../releases):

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

- Serial output covers Enttec-style DMX and Renard; other serial types are skipped.
- Audio is mp3, wav or flac. There is no video.
- Art-Net broadcast/multicast discovery isn't supported; unicast Art-Net works normally.
- FPP multisync only sends to the standard multicast group; there's no unicast target list.

## License

GPL-3.0 — see [LICENSE](LICENSE).
