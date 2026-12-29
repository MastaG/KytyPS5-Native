#!/bin/bash
# Builds fg_bench and up_bench with this tree's FidelityFX  in the toolchain image: build.sh [output folder].
# Only what changed is made again.
set -e
W=$(cd "$(dirname "$0")/../.." && pwd); O=${1:-$W/_Build/fg-bench}; mkdir -p "$O"
docker run --rm -u "$(id -u):$(id -g)" -v "$W:$W" -v "$O:$O" -w "$W" --cpus=8 kyty-build:current bash -c '
set -e; O=$1; F=3rdparty/fidelityfx; S=$F/src
flags="-O2 -march=znver2 -std=c++20 -w -DFFX_FI -DFFX_OF -DFFX_FSR3UPSCALER -I$F/include -I$S -I$S/backends/shared -I$S/components -I$S/shared"
if [ ! -s $O/blobs.cpp ] || [ -n "$(find $F/gen_shaderblobs.py $F/include/FidelityFX/gpu $S/backends/vk/shaders -newer $O/blobs.cpp -type f | head -1)" ]; then
  # (Of the upscaler only the option sets up_bench asks for: HDR, small motion vectors, inverted depth.)
  sed -e "s/^FSR3_ALL_OPTIONS = .*/FSR3_ALL_OPTIONS = [FSR3_OPTIONS[0], FSR3_OPTIONS[5], (1 << 7, HALF)]/" -e "s/^FSR3_BASE = \[/FSR3_BASE = [*(f\"-D{FSR3_OPTIONS[i][1]}={v}\" for i, v in ((1, 1), (2, 1), (3, 0), (4, 1))),/" $F/gen_shaderblobs.py > $O/gen.py
  python3 -I $O/gen.py glslangValidator $F $O/blobs.cpp; fi
jobs=()
for f in $S/backends/vk/ffx_vk.cpp $S/backends/vk/kyty_swapchain_stub.cpp $S/backends/shared/ffx_shader_blobs.cpp $S/components/frameinterpolation/ffx_frameinterpolation.cpp \
  $S/components/opticalflow/ffx_opticalflow.cpp $S/components/fsr3upscaler/ffx_fsr3upscaler.cpp $S/shared/*.cpp $O/blobs.cpp; do
  o=$O/$(basename $f .cpp).o; [ $o -nt $f ] || { clang++ $flags -include $S/ffx_linux_compat.h -c $f -o $o & jobs+=($!); }; done
for b in fg_bench up_bench; do clang++ $flags -I$2 -c tools/bc250-fg-bench/$b.cpp -o $O/$b.main & jobs+=($!); done
for j in "${jobs[@]}"; do wait $j; done
for b in fg_bench up_bench; do clang++ -x none $O/*.o $O/$b.main -lvulkan -o $O/$b; done' _ "$O" "${JSON:-3rdparty/nlohmann_json/include}"
ls -l "$O"/*_bench
