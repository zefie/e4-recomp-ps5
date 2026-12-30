#!/bin/bash
# Links, signs and stages the PS5 title into build/ps5-title/dist/PPSA58410, with the game's code in it.
# With --public: into build/ps5-public/dist/PPSA58410, without any. That one makes the code on the console from the
# player's package, and is the only one to share. It needs the LLVM libraries of ../super-odyssey-ps5.
# Uses the tools and link recipe of ../super-odyssey-ps5 (GPL-3.0-or-later) and writes nothing there.
set -euo pipefail
[ ! -f "$(dirname "$0")/../private.env" ] || source "$(dirname "$0")/../private.env"
# The online server's address, from .env (.env.example)
[ ! -f "$(dirname "$0")/../.env" ] || source "$(dirname "$0")/../.env"
server=(); [ -z "${E4_SERVER_URL:-}" ] || server+=("-DE4_SERVER_URL=\"$E4_SERVER_URL\""); [ -z "${E4_SERVER_NAME:-}" ] || server+=("-DE4_SERVER_NAME=\"$E4_SERVER_NAME\"")
public=; [ "${1:-}" != --public ] || public=1
P=$(cd "$(dirname "$0")/.." && pwd); O=$(cd "$P/../super-odyssey-ps5" && pwd); G=$P/rexglue-sdk
sdk=$(readlink -f "${PS5_PAYLOAD_SDK:-$O/.deps/ps5/sdk-with-platform}"); export PS5_PAYLOAD_SDK=$sdk
native=$O/ps5/tooling/native; build=$P/build/ps5-${public:+public}; [ $public ] || build=$P/build/ps5-title; app=$build/dist/PPSA58410; L=$P/build/ps5-rex/lib
mkdir -p $build/obj $build/stubs
cc18() { sh $O/ps5/tooling/prospero-clang18 "$@"; }
tool=$build/ps5-native-tool
[ -x $tool ] || clang++-18 -std=c++20 -O2 $native/{native_app_builder,self_container,elf_object,sce_module_writer}.cpp -lz -o $tool
cxx="clang++-22 --target=x86_64-sie-ps5 -fvisibility-nodllstorageclass=default -isysroot $sdk -fno-stack-protector -fno-plt -femulated-tls -DREX_TARGET_PS5=1 -march=znver2 -nostdinc++ -isystem $sdk/target/include/c++/v1 -isystem $sdk/target/include -fexperimental-library -fexceptions -frtti -include $P/ps5/compat/ps5_cxx_compat.h -std=gnu++23 -fPIC -fno-strict-aliasing -ffp-model=strict -fno-char8_t -DNDEBUG -O2 -g1 -fvisibility=hidden -DREX_PHYSICAL_OFFSET_IN_CODE=1 -DIMGUI_USER_CONFIG=\"rex/ui/imgui_config.h\" -I$P/build/gen -I$P/build/gen/generated/default -I$G/include -I$P/build/ps5-rex/include -I$G/thirdparty/imgui -I$G/thirdparty/simde -I$G/thirdparty/simde/simde"
[ ! $public ] || E4_FLAGS="-DE4_ON_CONSOLE -I$P/ondevice"
$cxx -I$P/src ${E4_FLAGS-} -c $P/ps5/main_ps5.cpp -o $build/obj/main_ps5.o &
$cxx -c $P/src/e4_hooks.cpp -o $build/obj/e4_hooks.o &
$cxx "${server[@]}" -c $P/src/e4_online.cpp -o $build/obj/e4_online.o &
$cxx -c $P/src/e4_relay.cpp -o $build/obj/e4_relay.o &
$cxx -c $P/src/e4_versus.cpp -o $build/obj/e4_versus.o &
$cxx -c $P/src/e4_achievements.cpp -o $build/obj/e4_achievements.o &
$cxx -c $P/src/e4_network.cpp -o $build/obj/e4_network.o &
$cxx -c $P/src/e4_preset.cpp -o $build/obj/e4_preset.o &
$cxx -c $P/src/e4_songs.cpp -o $build/obj/e4_songs.o &
$cxx -c $P/src/e4_tempo.cpp -o $build/obj/e4_tempo.o &
$cxx "${server[@]}" -DE4_ART=\"$P/src/e4_art.bin\" -c $P/src/e4_ps5_look.cpp -o $build/obj/e4_ps5_look.o &
$cxx -c $P/src/e4_online_ps5.cpp -o $build/obj/e4_online_ps5.o &
# mbedTLS (Apache-2.0) from thirdparty: built once, for the leaderboards' HTTPS
M=$P/thirdparty/mbedtls-3.6.7; tls="-I$M/include -I$P/src -DMBEDTLS_USER_CONFIG_FILE=\"e4_mbedtls_config.h\""
$cxx $tls -DE4_CACERT=\"$P/src/cacert.pem\" -c $P/src/e4_https.cpp -o $build/obj/e4_https.o &
if [ ! -f $build/libmbedtls.a ] || [ $P/src/e4_mbedtls_config.h -nt $build/libmbedtls.a ]; then
  mkdir -p $build/tls; export -f cc18; export O sdk
  ls $M/library/*.c | xargs -P 8 -I{} bash -c 'cc18 -std=c99 -O2 -ffunction-sections -fdata-sections '"${tls//\"/\\\"}"' -I'$M'/library -c {} -o '$build'/tls/$(basename {} .c).o'
  llvm-ar-18 rcs $build/libmbedtls.a $build/tls/*.o
fi
cc18 -std=c++20 -O2 -fno-exceptions -fno-rtti -c $native/app_crt.cpp -o $build/obj/app_crt.o &
cc18 -std=c++20 -O2 -fexceptions -fno-rtti -c $native/app_cpp_runtime.cpp -o $build/obj/app_cpp_runtime.o &
if [ $public ]; then
  llvm=$O/build/ps5/llvm; llvm_src=$llvm/llvm-project-18.1.8.src
  [ -f $llvm/target/lib/libclangCodeGen.a ] || { echo "build LLVM first: $O/ps5/tools/build-llvm-ps5.sh"; exit 1; }
  $cxx -I$P/ondevice -c $P/ondevice/gamecode_link.cpp -o $build/obj/gamecode_link.o &
  $cxx -I$P/ondevice -c $P/ps5/progress_screen.cpp -o $build/obj/progress_screen.o &
  $cxx -I$P/ondevice -c $P/ps5/progress_music.cpp -o $build/obj/progress_music.o &
  $cxx -I$P/ondevice -I$G/thirdparty/FFmpeg -c $P/ondevice/stage_loop.cpp -o $build/obj/gamecode_stage_loop.o &
  $cxx -DE4_PROGRESS_TEXT=\"$P/ps5/progress_text.bin\" -c $P/ps5/progress_draw.cpp -o $build/obj/progress_draw.o &
  $cxx -I$P/ondevice -c $P/ondevice/gamecode_build.cpp -o $build/obj/gamecode_build.o &
  $cxx -I$P/ondevice -I$G/src -I$G/src/codegen -I$G/thirdparty/tomlplusplus/include -I$G/thirdparty/inja/single_include \
    -I$G/thirdparty/inja/third_party/include -c $P/ondevice/gamecode_generate.cpp -o $build/obj/gamecode_generate.o &
  cc18 -I$P/ondevice -I$llvm_src/clang/include -I$llvm/target/tools/clang/include -I$llvm_src/llvm/include -I$llvm/target/include \
    -std=c++20 -O2 -fno-rtti -D__STDC_CONSTANT_MACROS -D__STDC_FORMAT_MACROS -D__STDC_LIMIT_MACROS \
    -c $P/ondevice/gamecode_compile.cpp -o $build/obj/gamecode_compile.o &
  cc18 -O2 -c $O/ps5/probe/s8_compat.c -o $build/obj/s8_compat.o &
  $P/ondevice/make-embedded.sh $build/embed $P/build/gen/generated/default $P/e4_manifest.toml ${cxx/clang++-22/clang++-18} -g0
  clang-18 --target=x86_64-sie-ps5 -c $build/embed/embedded.S -o $build/obj/embedded.o
fi
failed=; for j in $(jobs -p); do wait $j || failed=1; done; [ ! $failed ]
stub() { cc18 -std=c11 -O2 -fPIC -c $O/ps5/tooling/ps5-stubs/$2 -o $build/obj/$1.o; $sdk/bin/prospero-lld --shared -soname $1.prx -o $build/stubs/$1.so $build/obj/$1.o; }
stub libSceAgc agc_link_stub.c; stub libSceAgcDriver agc_driver_link_stub.c
agc="$build/stubs/libSceAgc.so $build/stubs/libSceAgcDriver.so"
source $O/ps5/tools/link-recipe.sh
link_recipe $sdk $build $O/.deps/ps5/radv/libvulkan_radeon.ps5.a
mods=; for m in rexapu rexapu-ps5 rexhid rexhid-ps5 rexui rexui-ps5 rexkernel rexxam rexxbdm rexfilesystem rexgpu rexgpu-xenos-vulkan; do mods="$mods $L/lib$m.a"; done
game=$P/build/ps5-game/libe4game.a
if [ $public ]; then
  python3 $P/ondevice/make-bridge.py llvm-nm-22 $P/ondevice/needs-ps5.txt $build/bridge.S \
    $build/obj/{main_ps5,e4_hooks,e4_online,e4_relay,e4_versus,e4_achievements,e4_network,e4_preset,e4_songs,e4_tempo,e4_online_ps5,e4_ps5_look}.o
  clang-18 --target=x86_64-sie-ps5 -c $build/bridge.S -o $build/obj/bridge.o
  game="$build/obj/bridge.o $(ls $build/obj/{gamecode_,progress_}*.o) $build/obj/embedded.o $build/obj/s8_compat.o $L/librexcodegen.a $llvm/target/lib/*.a"
fi
rest=$(ls $L/*.a | grep -vE "rexcodegen|xenos-null|$(echo $mods | xargs -n1 basename | paste -sd'|')"; find $P/build/ps5-rex -name '*.a' -not -path "$L/*")
$sdk/bin/prospero-lld -T $native/ps5-pie-unwind.ld -L $native --eh-frame-hdr --error-limit=${ERRS:-0} --Map=$build/title.map \
  --version-script $native/app-symbols.map --exclude-libs=ALL "${link_flags[@]}" -e _start -o $build/llvm-pie.elf \
  $build/obj/{app_crt,app_cpp_runtime,main_ps5,e4_hooks,e4_online,e4_relay,e4_versus,e4_achievements,e4_network,e4_preset,e4_songs,e4_tempo,e4_online_ps5,e4_https,e4_ps5_look}.o --gc-sections --whole-archive $mods --no-whole-archive \
  --start-group $game $build/libmbedtls.a $rest --end-group "${link_inputs[@]}" $agc --as-needed "${link_stubs[@]}"
if [ $public ]; then
  names=$(llvm-nm-22 --defined-only $build/llvm-pie.elf | grep -cE ' [tTwWdDrR] _?_?(imp__)?sub_[0-9A-F]{8}$' || true)
  [ $names -lt 400 ] || { echo "$names game functions are in the public build"; exit 1; }
fi
python3 $O/ps5/tools/check-title-imports.py $build/llvm-pie.elf $native/runtime/api-surface.txt $agc "${link_stubs[@]}"
$tool link --in $build/llvm-pie.elf --out $build/eboot.elf --stub-dir $sdk/target/lib --stub $build/stubs/libSceAgc.so \
  --stub $build/stubs/libSceAgcDriver.so --stub $build/stubs/libSceIme.so --module-sdk 0x02000009 --companion-sdk 0x08050001 --file-name eboot.elf
rm -rf $app; mkdir -p $app/sce_sys $app/sce_module
$tool self --sign --in $build/eboot.elf --out $app/eboot.bin --magic 0x1D3D154F
# S4's third preset, zefie's own song. The app does without it when the file is not there.
[ ! -d $P/music/presets ] || { rm -f $app/music/new-genesis-remaster.flac; mkdir -p $app/music/presets; cp $P/music/presets/* $app/music/presets/; }
cp $P/ps5/sce_sys/{param.json,icon0.png} $app/sce_sys/; cp $O/ps5/runtime/libc.prx $app/sce_module/
$tool self --inspect --file $app/eboot.bin > /dev/null
if [ $public ]; then
  mkdir -p $app/notices; cp $P/LICENSE $app/notices/E4-GPL-3.0.txt; cp $G/LICENSE $app/notices/ReXGlue.txt
  for n in FFmpeg/COPYING.LGPLv2.1 excrypt/LICENSE glslang/LICENSE.txt imgui/LICENSE.txt inja/LICENSE simde/COPYING spdlog/LICENSE \
    tomlplusplus/LICENSE VulkanMemoryAllocator/LICENSE.txt xxHash/LICENSE; do cp $G/thirdparty/$n $app/notices/${n%%/*}.txt; done
  cp $M/LICENSE $app/notices/MbedTLS.txt; cp $llvm_src/llvm/LICENSE.TXT $app/notices/LLVM.txt
  cp $O/ps5/release/notices/{MESA,PS5-PAYLOAD-SDK}.txt $app/notices/
fi
find $app -type f -printf '%s %P\n'; echo $app
