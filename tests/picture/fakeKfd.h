// Buffers without a GPU: ordinary shared memory, at an address the test chooses.
#pragma once
#include "graphics/picture/gpu/kfd.h"

#include <cstdint>
#include <sys/mman.h>
#include <unistd.h>

namespace PictureTests {

struct FakeKfd {
	static constexpr uint64_t kVa = 0x612345678000ull;

	uint64_t va = kVa; // where the next buffer is
	int      created = 0, freed = 0;
	uint64_t bytes    = 0;
	bool     uncached = false;
	uint32_t freed_handle = 0;
	bool     refuse   = false;
	bool     unmappable = false; // the buffer's file cannot be mapped
	int      last_fd  = -1;

	static FakeKfd& The() {
		static FakeKfd one;
		return one;
	}
	// A clean one, asked by the module from now on.
	static FakeKfd& Install(int drm = -1) { // `drm`: the graphics device's file
		static int drm_fd;
		drm_fd = drm;
		The() = FakeKfd {};
		Picture::Gpu::SetKfdOps({
		    .create = [](uint64_t bytes, bool uncached, uint32_t* handle, int* fd, uint64_t* va, uint64_t* kfd) {
			    FakeKfd& f = The();
			    if (f.refuse) {
				    *va = f.va;
				    return false;
			    }
			    if (f.unmappable) {
				    int ends[2];
				    if (pipe(ends) != 0) return false;
				    close(ends[1]);
				    *fd = ends[0];
			    } else {
				    *fd = memfd_create("picture-test", MFD_CLOEXEC);
				    if (*fd < 0 || ftruncate(*fd, static_cast<off_t>(bytes)) != 0) return false;
			    }
			    f.created++;
			    f.bytes    = bytes;
			    f.uncached = uncached;
			    f.last_fd  = *fd;
			    *handle    = static_cast<uint32_t>(f.created);
			    *va        = f.va;
			    *kfd       = 100u + static_cast<uint64_t>(f.created);
			    return true;
		    },
		    .free = [](uint32_t handle, int fd, uint64_t kfd) {
			    FakeKfd& f = The();
			    f.freed++;
			    f.freed_handle = kfd == 100u + handle ? handle : 0;
			    close(fd);
		    },
		    .drm_fd = [] { return drm_fd; },
		    .gpu_id = [] { return 0u; },
		});
		return The();
	}
};

} // namespace PictureTests
