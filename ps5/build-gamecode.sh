#!/bin/bash
# Compiles the pre-generated game code for the private test build into build/ps5-game/libe4game.a.
# Never part of a build that is shared: that one generates and compiles it on the console.
set -euo pipefail
P=$(cd "$(dirname "$0")/.." && pwd); G=$P/rexglue-sdk; SDK=$(readlink -f ${PS5_PAYLOAD_SDK:-$P/../super-odyssey-ps5/.deps/ps5/sdk-with-platform})
O=$P/build/ps5-game; mkdir -p $O
export O CC="clang++-22 --target=x86_64-sie-ps5 -fvisibility-nodllstorageclass=default -isysroot $SDK -fno-stack-protector -fno-plt -femulated-tls -DREX_TARGET_PS5=1 -march=znver2 -nostdinc++ -isystem $SDK/target/include/c++/v1 -isystem $SDK/target/include -fexperimental-library -fexceptions -frtti -include $P/ps5/compat/ps5_cxx_compat.h -std=gnu++23 -fPIC -fno-strict-aliasing -ffp-model=strict -fno-char8_t -DNDEBUG -O2 -g0 -fasynchronous-unwind-tables -fvisibility=hidden -DIMGUI_USER_CONFIG=\"rex/ui/imgui_config.h\" -DREX_PHYSICAL_OFFSET_IN_CODE=1 -I$P/build/gen -I$P/src -I$P/build/gen/generated/default -I$G/include -I$P/build/ps5-rex/include -I$G/thirdparty/imgui -I$G/thirdparty/simde -I$G/thirdparty/simde/simde"
one() { o=$O/$(basename $1 .cpp).o; [ $o -nt $1 ] && exit 0; $CC -include $(dirname $1)/e4_pch.h -c $1 -o $o.tmp && mv $o.tmp $o || { echo "FAIL $1"; exit 1; }; }
export -f one
ls $P/build/gen/generated/default/*.cpp | xargs -P 14 -I{} bash -c 'one {}'
rm -f $O/libe4game.a; llvm-ar-22 rcs $O/libe4game.a $O/*.o; ls -la $O/libe4game.a
