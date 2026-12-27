# E4 for PlayStation 5

A native PS5 port of *Every Extend Extra Extreme* (Xbox LIVE Arcade, 2007). The game's code is statically
recompiled with [ReXGlue](https://github.com/rexglue/rexglue-sdk) and runs as an installed title, in 4K at 60 fps.

**This repository has no game code and no game data.** You need your own package of the game (title ID `58410872`).
Do not publish a build: it contains code made from the game.

## State

It runs on a jailbroken PS5. For now you build it on a PC from your own package. A version that converts the package
on the console, and can be shared, is planned and does not exist yet.

| | |
|---|---|
| Single player, sound, vibration | works |
| 4K at 60 fps | works; `scale=1` or `scale=2` in `args.txt` for less |
| Online leaderboards | work, on this project's own server |
| Versus, player match | hosting and joining work, through the project's relay |
| Versus, ranked match | not tried yet, and results do not reach the leaderboards |
| Invites, voice chat, trophies | not there |

It also changes what the player sees: PlayStation button pictures, a start screen, port credits, and no Xbox screens.

## Settings

`userdata/args.txt` next to `eboot.bin`, one per line:

- `scale=1`, `2` or `3`: draws in 720p, 1440p or 4K (the default)
- `rumble=0` to `100`: vibration strength in percent, 35 without it
- `online=0`: no leaderboards or versus, and nothing is sent

**Online play sends your PS5 profile name, your scores, and which versus games you host or join** to the server set in
`src/e4_online.cpp`. The name is public on the leaderboards.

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

Copy `build/ps5-title/dist/PPSA58410` to a `homebrew` folder on the console, and your package next to its `eboot.bin`.

## What is where

- `src/e4_hooks.cpp`: start screens, texts, boot cache and frame rate log
- `src/e4_ps5_look.cpp`: button pictures, texts and credits
- `src/e4_online.cpp`: leaderboards
- `src/e4_versus.cpp`, `src/e4_relay.cpp`: versus sessions and their connection
- `src/e4_https.cpp`: HTTPS for an installed title, which cannot load the system's
- `ps5/`: the PS5 program start and build scripts
- `patches/`: changes to ReXGlue and its FFmpeg
- `art/`: scripts that draw the pictures in `src/e4_art.bin`
- `tools/`: scripts for looking into the package and the program

## License

GPL-3.0-or-later, see [LICENSE](LICENSE). The patches change ReXGlue and FFmpeg and follow those projects' licenses.
`src/cacert.pem` is Mozilla's list of certificate authorities (MPL-2.0).

This is a fan project. It is not connected with Q Entertainment, Microsoft or Sony.
