// Where the game has put new code. It loads and frees shaders while it runs, so an address names one only until the game makes the next there:
// whoever remembers shaders by their address asks here which ones to forget.
#pragma once
#include <cstdint>
#include <optional>
#include <vector>

namespace Picture::Gpu {

// Any thread. The game has made a shader of the code at `address`: its shader library is called for each before it can be used.
void CodeCreated(uint64_t address);

uint32_t CodesCreated(); // how many so far; costs nothing
// The addresses since the count was `*seen`, which becomes the present one. Nothing: more than are kept, so any may be among them.
std::optional<std::vector<uint64_t>> CodesSince(uint32_t* seen);

// Takes out of `known`, a map by address, what the game has replaced since the count was `*seen`. While it makes no shader that is one comparison.
template <class Map>
void ForgetReplaced(Map& known, uint32_t* seen) {
	if (*seen == CodesCreated()) return;
	if (const auto replaced = CodesSince(seen)) {
		for (const uint64_t address: *replaced) known.erase(address);
	} else {
		known.clear();
	}
}

} // namespace Picture::Gpu
