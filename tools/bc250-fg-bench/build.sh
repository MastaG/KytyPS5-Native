#!/bin/bash
# Builds fg_bench with this tree's FidelityFX (frame interpolation and optical flow only) and its HUD step in the toolchain image: build.sh [output folder].
# Only what changed is made again.
set -e
W=$(cd "$(dirname "$0")/../.." && pwd); O=${1:-$W/_Build/fg-bench}; mkdir -p "$O"
docker run --rm -u "$(id -u):$(id -g)" -v "$W:$W" -v "$O:$O" -w "$W" --cpus=8 kyty-build:current bash -c '
set -e; O=$1; F=3rdparty/fidelityfx; S=$F/src
flags="-O2 -march=znver2 -std=c++20 -w -DFFX_FI -DFFX_OF -I$F/include -I$S -I$S/backends/shared -I$S/components -I$S/shared"
if [ ! -s $O/blobs.cpp ] || [ -n "$(find $F/gen_shaderblobs.py $F/include/FidelityFX/gpu $S/backends/vk/shaders -newer $O/blobs.cpp -type f | head -1)" ]; then
  sed "s/^FSR3_PASSES = \[/FSR3_PASSES = []\nNOT_HERE = [/" $F/gen_shaderblobs.py > $O/gen.py; python3 -I $O/gen.py glslangValidator $F $O/blobs.cpp; fi
jobs=()
for f in $S/backends/vk/ffx_vk.cpp $S/backends/vk/kyty_swapchain_stub.cpp $S/backends/shared/ffx_shader_blobs.cpp $S/components/frameinterpolation/ffx_frameinterpolation.cpp \
  $S/components/opticalflow/ffx_opticalflow.cpp $S/shared/*.cpp $O/blobs.cpp; do
  o=$O/$(basename $f .cpp).o; [ $o -nt $f ] || { clang++ $flags -include $S/ffx_linux_compat.h -c $f -o $o & jobs+=($!); }; done
clang++ $flags -I$2 -c tools/bc250-fg-bench/fg_bench.cpp -o $O/fg_bench.o & jobs+=($!)
printf "#define KYTY_%s\n" "PLATFORM KYTY_PLATFORM_LINUX" "COMPILER KYTY_COMPILER_CLANG" "BUILD KYTY_BUILD_RELEASE" > $O/cmake_config.h # (all that these files want of CMake)
for f in tools/bc250-fg-bench/hud_put.cpp src/graphics/picture/framegen/hud/{memoryNeed,moves,rules}.cpp; do
  clang++ -O2 -march=znver2 -std=c++20 -w -fno-exceptions -DFMT_HEADER_ONLY -I$O -Isrc -I3rdparty/VulkanMemoryAllocator/include -I3rdparty/fmt/include -I3rdparty/magic_enum/include/magic_enum \
    -I3rdparty/Vulkan-Headers/include -c $f -o $O/hud_$(basename $f .cpp).o & jobs+=($!); done
for j in "${jobs[@]}"; do wait $j; done
clang++ $O/*.o -lvulkan -o $O/fg_bench' _ "$O" "${JSON:-3rdparty/nlohmann_json/include}"
ls -l "$O/fg_bench"
