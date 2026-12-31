# E4 for PlayStation 5

A native PS5 port of *Every Extend Extra Extreme* (Xbox LIVE Arcade, 2007). The game's code is statically
recompiled with [ReXGlue](https://github.com/rexglue/rexglue-sdk) and runs as an installed title, in 4K at 60 fps.

**This repository has no game code and no game data.** You need your own package of the game (title ID `58410872`).
Only publish builds made with `--public`: the others contain code made from the game.

## State

It runs on a jailbroken PS5. The public build has nothing of the game in it: on its first start it converts and
compiles the game's code from the package next to it, on the console, and keeps the result. That takes under three
minutes, once.

| | |
|---|---|
| Single player, sound, vibration | works |
| 4K at 60 fps | works; `scale=1` or `scale=2` in `args.txt` for less |
| S4 with the built-in songs | works, and more can be added |
| S4 with your own music | works |
| Online leaderboards | work, on a server of your own |
| Versus, player match | hosting and joining work, through the server's relay |
| Versus, ranked match | not offered: its results would be too easy to make up |
| Invites, voice chat, trophies | not there |

It also changes what the player sees: PlayStation button pictures, a start screen, port credits, and no Xbox screens.

## Settings

`userdata/args.txt` next to `eboot.bin`, one per line:

- `scale=1`, `2` or `3`: draws in 720p, 1440p or 4K (the default)
- `rumble=0` to `100`: vibration strength in percent, 35 without it
- `online=0`: no leaderboards or versus, and nothing is sent. `online=1`: both are on. Without this line the game asks at
  the title screen, and connects to nothing before the answer. Also in the game: Help & Options, Network
- `name=Someone`: your name on the leaderboards, in place of your PS5 profile name: 2 to 15 letters, digits, spaces, `_`, `.`
  or `-`. If someone has it already, the app says so and you keep the name you had.
  Also in the game: Help & Options, Network
- `log=1`: full logs of the last ten starts in `userdata/logs`, for finding a fault. Without it only warnings and errors are
  kept there, of the last three starts
- `server=https://games.example.org/e4/api.php`: another server than the one the app was built for. Each server gets its
  own player and key.
- `server_name=My Server`: what the game calls it

## Your own music in S4

Put MP3, FLAC or WAV files into the `music` folder next to `eboot.bin` and choose "Play Wiz Ur Muzik". The game finds
the tempo of each by itself. If it is wrong, put the right one in the file's name, like `Song [128].mp3`. Songs whose
tempo changes drift off the beat, and those over 5:14 fade out there.

**Online play sends your PS5 profile name, your scores, and which versus games you host or join** to the server the app
was built for. The name is public on the leaderboards.

This repository does not name a server, so a build from it has no leaderboards and no versus until you give it yours.
[server/README.md](server/README.md) tells how to run one. Then copy `.env.example` to `.env`, fill it in, and build:

```sh
E4_SERVER_URL="https://games.example.org/e4/api.php"
E4_SERVER_NAME="My Server"
```

Git ignores `.env`. The address ends up in the app, where anyone who has the app can find it.

## Building

These are the steps used on Debian. They have not been tried from nothing on another computer.

You need Clang 22 with lld, CMake, Ninja, and Python 3 with Pillow. The PS5 build also needs Clang 18 and a set up
checkout of `super-odyssey-ps5` next to this folder: its PS5 SDK, graphics driver and title tools are used from there.

### 1. ReXGlue

```sh
git clone --recursive https://github.com/rexglue/rexglue-sdk.git
git -C rexglue-sdk checkout $(cat rexglue-commit.txt)
git -C rexglue-sdk submodule update --init --recursive
```

For the PS5:

```sh
git -C rexglue-sdk apply ../patches/rexglue-ps5.patch
git -C rexglue-sdk/thirdparty/FFmpeg apply ../../../patches/ffmpeg-ps5.patch
```

For Linux, only `patches/rexglue-4k-window.patch` is needed, and only to draw in 4K.

### 2. The game

```sh
mkdir game && python3 tools/extract.py <your package> game
```

### 3. Linux

```sh
cmake -S . -B build/linux -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_CXX_COMPILER=clang++-22 -DREXSDK_DIR=$PWD/rexglue-sdk
ninja -C build/linux
```

This also writes the recompiled code to `generated/`. `run-linux.sh` expects the program and its libraries in `linux/`.

### 4. PS5

Put the recompiled code in `build/gen/generated`, and [Mbed TLS](https://github.com/Mbed-TLS/mbedtls) 3.6.7 in
`thirdparty/mbedtls-3.6.7`. Then:

```sh
ps5/configure.sh && ninja -C build/ps5-rex
ps5/build-gamecode.sh
ps5/build-title.sh
```

That app has the game's code in it, for your own use. For one to share, with LLVM 18 built by
`../super-odyssey-ps5/ps5/tools/build-llvm-ps5.sh`:

```sh
ps5/build-title.sh --public
python3 ondevice/check-clean.py build/ps5-public/eboot.elf game
```

The second command looks for pieces of the game in the app. A few counting sequences and one text of Microsoft's
compiler are in both and mean nothing.

Copy `build/ps5-title/dist/PPSA58410`, or the one in `build/ps5-public`, to a `homebrew` folder on the console, and your package next to its `eboot.bin`.

The added preset songs of S4 are in `music/presets`, and the list is in `E4PresetStart` in `src/e4_preset.cpp`. Without
the files S4 shows its own two.

## What is where

- `src/e4_hooks.cpp`: start screens, texts, boot cache and frame rate log
- `src/e4_ps5_look.cpp`: button pictures, texts and credits
- `src/e4_online.cpp`: leaderboards
- `src/e4_achievements.cpp`: achievement list and notifications
- `src/e4_network.cpp`: Network in Help & Options: online on or off, and the leaderboard name
- `src/e4_preset.cpp`: S4's song list, its waveform, and a fix for music that restarts by mistake
- `src/e4_songs.cpp`, `src/e4_tempo.cpp`: the player's own songs for S4 and their tempo
- `src/e4_versus.cpp`, `src/e4_relay.cpp`: versus sessions and their connection
- `src/e4_https.cpp`: HTTPS for an installed title, which cannot load the system's
- `ondevice/`: converts, compiles and links the game's code on the console
- `ps5/`: the PS5 program start and build scripts
- `server/`: the leaderboards, match list and relay, in PHP
- `music/presets/`: the added songs of S4
- `patches/`: changes to ReXGlue and its FFmpeg
- `art/`: scripts that draw the pictures in `src/e4_art.bin`
- `tools/`: scripts for looking into the package and the program

## License

GPL-3.0-or-later, see [LICENSE](LICENSE). The songs in `music/presets` are not under it: they are © zefie and come with
this app by the author's permission. The patches change ReXGlue and FFmpeg and follow those projects' licenses.
`src/cacert.pem` is Mozilla's list of certificate authorities (MPL-2.0).

This is a fan project. It is not connected with Q Entertainment, Microsoft or Sony.
