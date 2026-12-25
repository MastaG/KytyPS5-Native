#ifndef EMULATOR_SRC_LIBS_STEAMPADORDER_H_
#define EMULATOR_SRC_LIBS_STEAMPADORDER_H_

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <string>
#include <string_view>

// The order of the controllers in Steam (its "Reorder Controllers"), from the file Steam Input keeps for SDL
// (virtualgamepadinfo.txt; SDL_steam_virtual_gamepad.c reads the same one). It stays when Steam has quit, which is how a
// title is started here. A section a slot:
//   [slot 0]
//   name=...
//   VID=0x28de
//   PID=0x1302
//   handle=...
//   type=steam
// Two pads of one model cannot be told apart by it.
namespace Libs::Controller {

class SteamPadOrder {
public:
	static constexpr int UNKNOWN = std::numeric_limits<int>::max();

	SteamPadOrder() = default;
	explicit SteamPadOrder(std::string_view text) {
		int slot = -1;
		while (!text.empty()) {
			const size_t end  = text.find_first_of("\r\n");
			std::string  line = std::string(text.substr(0, end));
			text.remove_prefix(end == std::string_view::npos ? text.size() : end + 1);
			int number = 0;
			if (std::sscanf(line.c_str(), "[slot %d]", &number) == 1) {
				slot = number >= 0 && number < MAX_SLOTS ? number : -1;
			} else if (slot >= 0 && line.starts_with("VID=")) {
				m_slots[slot].vendor = Id(line);
			} else if (slot >= 0 && line.starts_with("PID=")) {
				m_slots[slot].product = Id(line);
			}
		}
	}

	// The file Steam names in the variable it gives a game, else the one of the user's Steam. No file: no order.
	static SteamPadOrder Read() {
		const char* named = std::getenv("SteamVirtualGamepadInfo");
		const char* home  = std::getenv("HOME");
		std::string file  = named != nullptr ? named : "";
		if (file.empty() && home != nullptr) {
			file = std::string(home) + "/.steam/steam/config/virtualgamepadinfo.txt"; // (.steam/steam: a link to wherever it is)
		}
		std::ifstream in(file, std::ios::binary);
		return in ? SteamPadOrder(std::string(std::istreambuf_iterator<char>(in), {}).substr(0, MAX_BYTES)) : SteamPadOrder();
	}

	// The pad's slot, UNKNOWN when Steam has none for it. Valve's own pads have another product id behind their receiver than in
	// the file, so any of theirs will do; 28de:11ff is Steam's virtual pad, which stands for some other one.
	[[nodiscard]] int SlotOf(uint16_t vendor, uint16_t product) const {
		int valve = UNKNOWN;
		for (const auto& [slot, pad]: m_slots) {
			if (pad.vendor == vendor && pad.product == product && vendor != 0) {
				return slot;
			}
			if (valve == UNKNOWN && vendor == VALVE && pad.vendor == VALVE && product != VIRTUAL_PAD) {
				valve = slot;
			}
		}
		return valve;
	}

private:
	struct Pad {
		uint16_t vendor  = 0;
		uint16_t product = 0;
	};
	static constexpr int      MAX_SLOTS   = 16;
	static constexpr size_t   MAX_BYTES   = 65536;
	static constexpr uint16_t VALVE       = 0x28de;
	static constexpr uint16_t VIRTUAL_PAD = 0x11ff;

	static uint16_t Id(const std::string& line) { return static_cast<uint16_t>(std::strtoul(line.c_str() + 4, nullptr, 0)); }

	std::map<int, Pad> m_slots;
};

} // namespace Libs::Controller

#endif // EMULATOR_SRC_LIBS_STEAMPADORDER_H_
