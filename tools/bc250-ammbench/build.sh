#!/bin/sh
# Builds ammbench next to this script. CC and CFLAGS may be overridden; STATIC=1 links statically (to copy the
# binary to a machine without a compiler).
set -eu
cd "$(dirname "$0")"
CC="${CC:-cc}"
CFLAGS="${CFLAGS:--O2 -g -std=gnu11 -Wall -Wextra -Wno-unused-parameter}"
[ "${STATIC:-0}" = 1 ] && CFLAGS="$CFLAGS -static"
# Where the kernel's DRM headers exist, check the copied ioctl numbers and flags against them (nothing is linked).
# UAPI_INC=<dir>: headers of another kernel (make headers_install INSTALL_HDR_PATH=X gives X/include); the window
# map's numbers (patch 0044) are checked only where that header has DRM_IOCTL_AMDGPU_BC250_WINMAP.
UAPI="${UAPI_INC:+-isystem $UAPI_INC}"
if printf '#include <drm/amdgpu_drm.h>\n' | "$CC" $UAPI -E -x c - >/dev/null 2>&1; then
	"$CC" $CFLAGS $UAPI -DAMMBENCH_CHECK_UAPI -fsyntax-only ammbench.c
	if printf '#include <drm/amdgpu_drm.h>\nDRM_IOCTL_AMDGPU_BC250_WINMAP\n' | "$CC" $UAPI -E -x c - 2>/dev/null | grep -q DRM_IOCTL_AMDGPU_BC250_WINMAP; then
		echo "uapi check against <drm/amdgpu_drm.h>: ok (without the window map: this header does not have it)"
	else
		echo "uapi check against <drm/amdgpu_drm.h>: ok (window map included)"
	fi
fi
# The same for the ammwin module's uapi, where its source is next to this tool.
if [ -f ../bc250-ammwin/ammwin.h ]; then
	"$CC" $CFLAGS -DAMMBENCH_CHECK_AMMWIN -I../bc250-ammwin -fsyntax-only ammbench.c
	echo "uapi check against ../bc250-ammwin/ammwin.h: ok"
fi
"$CC" $CFLAGS -pthread ammbench.c -o ammbench -lm
echo "built $(pwd)/ammbench"
