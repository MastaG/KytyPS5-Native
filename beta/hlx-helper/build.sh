#!/usr/bin/env bash
# Builds hlx_server.exe(.so), the Winelib HLX helper, with the system's wineg++ (64-bit). The FidelityFX API headers
# come from deps/ffx-2.4.0 (MIT; where it is from: its LICENSE.txt). NVIDIA NGX SDK headers are proprietary and must be supplied separately.
set -euo pipefail
cd "$(dirname "$0")"
H=deps/ffx-2.4.0
N=${NGX_HEADERS:-deps/nvngx_dlss_sdk}
K=${KYTY_SRC:-../..} # Kyty's source tree, for the messages the two share: named by whoever builds in a copy of this folder
if [[ ! -f "$N/nvsdk_ngx.h" ]]; then
  echo "Supply NVIDIA NGX SDK headers under $N/ (separate vendor license required)." >&2
  exit 2
fi
wineg++ -m64 -DWIDL_EXPLICIT_AGGREGATE_RETURNS -std=c++20 -O2 -I$H/upscalers/include -I$H/api/include -I$H/api/include/vk -Ideps/vulkan-headers -I$N -I"$K/src" \
  hlx_server.cpp hlx_vulkan.cpp hlx_framegen.cpp -o hlx_server.exe -ld3d12 -ldxgi -luuid -ldl
echo "built $(sha256sum hlx_server.exe.so | cut -c1-16)"
