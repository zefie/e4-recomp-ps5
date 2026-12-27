#!/bin/bash
# Runs the Linux build. First argument, optional:
#   --hd   draw at 2x (2560x1440), shown at 1920x1080
#   --4k   draw at 3x (3840x2160), needs patches/rexglue-4k-window.patch in ReXGlue
cd "$(dirname "$(readlink -f "$0")")" || exit 1
[ ! -f private.env ] || source ./private.env
scale=1 width=1920 height=1080
case "$1" in
  --hd) scale=2; shift ;;
  --4k) scale=3 width=3840 height=2160; shift ;;
esac
if [ $scale = 1 ]; then
  # Saved by the first boot, about 120 MB. Delete the file to draw the sprites again.
  export E4_BOOT_CACHE="${E4_BOOT_CACHE:-$PWD/boot.cache}"
else
  # No boot cache: it holds the 1x explosion sprites, and these modes draw them larger.
  unset E4_BOOT_CACHE
  set -- --gpu.resolution_scale_x=$scale --gpu.resolution_scale_y=$scale --ui.window_width=$width --ui.window_height=$height "$@"
fi
export E4_PRESET_MUSIC="${E4_PRESET_MUSIC:-$PWD/music/new-genesis-remaster.flac}"
exec linux/e4 --title.game_root="$PWD/game" $E4_LINUX_FLAGS --ui.fullscreen=false "$@"
