#!/bin/bash
# Links, signs and stages the PS5 title into build/ps5-title/dist/PPSA58410.
# Uses the tools and link recipe of ../super-odyssey-ps5 (GPL-3.0-or-later) and writes nothing there.
set -euo pipefail
[ ! -f "$(dirname "$0")/../private.env" ] || source "$(dirname "$0")/../private.env"
P=$(cd "$(dirname "$0")/.." && pwd); O=$(cd "$P/../super-odyssey-ps5" && pwd); G=$P/rexglue-sdk
sdk=$(readlink -f "${PS5_PAYLOAD_SDK:-$O/.deps/ps5/sdk-with-platform}"); export PS5_PAYLOAD_SDK=$sdk
native=$O/ps5/tooling/native; build=$P/build/ps5-title; app=$build/dist/PPSA58410; L=$P/build/ps5-rex/lib
mkdir -p $build/obj $build/stubs
cc18() { sh $O/ps5/tooling/prospero-clang18 "$@"; }
tool=$build/ps5-native-tool
[ -x $tool ] || clang++-18 -std=c++20 -O2 $native/{native_app_builder,self_container,elf_object,sce_module_writer}.cpp -lz -o $tool
cxx="clang++-22 --target=x86_64-sie-ps5 -fvisibility-nodllstorageclass=default -isysroot $sdk -fno-stack-protector -fno-plt -femulated-tls -DREX_TARGET_PS5=1 -march=znver2 -nostdinc++ -isystem $sdk/target/include/c++/v1 -isystem $sdk/target/include -fexperimental-library -fexceptions -frtti -include $P/ps5/compat/ps5_cxx_compat.h -std=gnu++23 -fPIC -fno-strict-aliasing -ffp-model=strict -fno-char8_t -DNDEBUG -O2 -g1 -fvisibility=hidden -DREX_PHYSICAL_OFFSET_IN_CODE=1 -DIMGUI_USER_CONFIG=\"rex/ui/imgui_config.h\" -I$P/build/gen -I$P/build/gen/generated/default -I$G/include -I$P/build/ps5-rex/include -I$G/thirdparty/imgui -I$G/thirdparty/simde -I$G/thirdparty/simde/simde"
$cxx ${E4_FLAGS-} -c $P/ps5/main_ps5.cpp -o $build/obj/main_ps5.o &
$cxx -c $P/src/e4_hooks.cpp -o $build/obj/e4_hooks.o &
$cxx -c $P/src/e4_online.cpp -o $build/obj/e4_online.o &
$cxx -c $P/src/e4_relay.cpp -o $build/obj/e4_relay.o &
$cxx -c $P/src/e4_versus.cpp -o $build/obj/e4_versus.o &
$cxx -DE4_ART=\"$P/src/e4_art.bin\" -c $P/src/e4_ps5_look.cpp -o $build/obj/e4_ps5_look.o &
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
for j in $(jobs -p); do wait $j; done
stub() { cc18 -std=c11 -O2 -fPIC -c $O/ps5/tooling/ps5-stubs/$2 -o $build/obj/$1.o; $sdk/bin/prospero-lld --shared -soname $1.prx -o $build/stubs/$1.so $build/obj/$1.o; }
stub libSceAgc agc_link_stub.c; stub libSceAgcDriver agc_driver_link_stub.c
agc="$build/stubs/libSceAgc.so $build/stubs/libSceAgcDriver.so"
source $O/ps5/tools/link-recipe.sh
link_recipe $sdk $build $O/.deps/ps5/radv/libvulkan_radeon.ps5.a
mods=; for m in rexapu rexapu-ps5 rexhid rexhid-ps5 rexui rexui-ps5 rexkernel rexxam rexxbdm rexfilesystem rexgpu rexgpu-xenos-vulkan; do mods="$mods $L/lib$m.a"; done
rest=$(ls $L/*.a | grep -vE "rexcodegen|xenos-null|$(echo $mods | xargs -n1 basename | paste -sd'|')"; find $P/build/ps5-rex -name '*.a' -not -path "$L/*")
$sdk/bin/prospero-lld -T $native/ps5-pie-unwind.ld -L $native --eh-frame-hdr --error-limit=${ERRS:-0} --Map=$build/title.map \
  --version-script $native/app-symbols.map --exclude-libs=ALL "${link_flags[@]}" -e _start -o $build/llvm-pie.elf \
  $build/obj/{app_crt,app_cpp_runtime,main_ps5,e4_hooks,e4_online,e4_relay,e4_versus,e4_online_ps5,e4_https,e4_ps5_look}.o --gc-sections --whole-archive $mods --no-whole-archive \
  --start-group $P/build/ps5-game/libe4game.a $build/libmbedtls.a $rest --end-group "${link_inputs[@]}" $agc --as-needed "${link_stubs[@]}"
python3 $O/ps5/tools/check-title-imports.py $build/llvm-pie.elf $native/runtime/api-surface.txt $agc "${link_stubs[@]}"
$tool link --in $build/llvm-pie.elf --out $build/eboot.elf --stub-dir $sdk/target/lib --stub $build/stubs/libSceAgc.so \
  --stub $build/stubs/libSceAgcDriver.so --stub $build/stubs/libSceIme.so --module-sdk 0x02000009 --companion-sdk 0x08050001 --file-name eboot.elf
rm -rf $app; mkdir -p $app/sce_sys $app/sce_module
$tool self --sign --in $build/eboot.elf --out $app/eboot.bin --magic 0x1D3D154F
cp $P/ps5/sce_sys/{param.json,icon0.png} $app/sce_sys/; cp $O/ps5/runtime/libc.prx $app/sce_module/
$tool self --inspect --file $app/eboot.bin > /dev/null
find $app -type f -printf '%s %P\n'; echo $app
