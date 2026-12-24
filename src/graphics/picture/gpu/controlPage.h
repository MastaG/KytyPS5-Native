// The control buffer: one small piece of memory, uncached on the GPU, with Kyty's compute programs, the descriptor tables they read, and
// the flags and marks that GPU and CPU leave for each other (controlLayout.h says where).
#pragma once
#include <atomic>
#include <cstdint>
#include <mutex>

#include "graphics/picture/gpu/controlLayout.h"
#include "graphics/picture/gpu/kfd.h"

namespace Picture::Gpu {

// Where a table lies: in entry `i` of a set, below its count (Get(set).count), or `offset` bytes further when an entry holds several.
struct TableRef {
	SetId    set;
	uint32_t i = 0, offset = 0;
};

// One for the process. Once open it stays: the GPU reads it until the process ends.
class ControlPage {
public:
	struct Options {
		// SetId::TransparentUi with alpha 1 instead of 0: for a composite that computes ui.rgb + scene.rgb * ui.a.
		bool transparent_ui_alpha_one = false;
	};
	// Makes the buffer with the programs in it, everything else zero. The first call that works decides the options; later ones only
	// answer true. It allocates: not on a thread that translates, marks or presents.
	bool Open(const Options& options);

	// Any thread. Once Ready says true, that thread sees everything Open wrote, and the rest of these are valid.
	[[nodiscard]] bool     Ready() const { return Cpu() != nullptr; }
	[[nodiscard]] uint64_t Va() const { return Ready() ? buffer_.Va() : 0; } // where the GPU reads it; 0: not open
	// Write-combined memory: written in whole dwords through a volatile pointer, slow to read. Null: not open.
	[[nodiscard]] uint8_t* Cpu() const { return cpu_.load(std::memory_order_acquire); }

	[[nodiscard]] uint64_t           Code(ProgramId id) const { return Va() + Get(id).at; }
	[[nodiscard]] uint64_t           TableVa(SetId set, uint32_t i) const { return Va() + Place(set, i); }
	[[nodiscard]] volatile uint32_t* Table(SetId set, uint32_t i) const { return reinterpret_cast<volatile uint32_t*>(Cpu() + Place(set, i)); }
	[[nodiscard]] uint64_t           TableVa(TableRef at) const { return TableVa(at.set, at.i) + at.offset; }
	[[nodiscard]] volatile uint32_t* Table(TableRef at) const { return Table(at.set, at.i) + at.offset / 4u; }

private:
	static uint32_t Place(SetId set, uint32_t i);

	std::mutex            open_mutex_;
	OwnedBuffer           buffer_; // written under open_mutex_ before cpu_ is, never after
	std::atomic<uint8_t*> cpu_ {nullptr};
};

} // namespace Picture::Gpu
