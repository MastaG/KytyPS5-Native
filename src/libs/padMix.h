#ifndef EMULATOR_SRC_LIBS_PADMIX_H_
#define EMULATOR_SRC_LIBS_PADMIX_H_

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace Libs::Controller {

// What a title plays on one pad by several ports at once, made one sound: left and right by turns. A port that says nothing for a while is not waited for. Any
// clock in microseconds. No lock of its own.
class PadMix {
public:
	static constexpr uint64_t GONE_US = 60000;

	// The next piece of `port` (only compared), `rate` a second each way. Gives what all of them have by now; it stays until the next call.
	std::span<const float> Add(uint64_t now_us, const void* port, std::span<const float> stereo, uint32_t rate) {
		Port* own = nullptr;
		for (auto& p: m_ports) {
			if (p.port != nullptr && p.port != port && now_us - p.last_us > GONE_US) {
				p = {};
			}
			own = p.port == port ? &p : own;
		}
		for (auto& p: m_ports) {
			if (own == nullptr && p.port == nullptr) {
				own  = &p;
				*own = {.port = port, .last_us = 0, .waits = {}};
			}
		}
		m_mixed.clear();
		if (own == nullptr) {
			return m_mixed; // (more of them than a title has)
		}
		if (now_us - own->last_us > GONE_US) {
			own->waits.clear();
		}
		own->last_us = now_us;
		own->waits.insert(own->waits.end(), stereo.begin(), stereo.end());
		size_t all = own->waits.size();
		for (const auto& p: m_ports) {
			all = p.port != nullptr ? std::min(all, p.waits.size()) : all;
		}
		m_mixed.assign(all, 0.0f);
		// Nothing makes up for a gap in another port, so what waits for it would come later and later: the oldest is left out.
		const size_t most = size_t {rate} * GONE_US / 1000000 * 2;
		for (auto& p: m_ports) {
			if (p.port != nullptr) {
				std::transform(m_mixed.begin(), m_mixed.end(), p.waits.begin(), m_mixed.begin(), [](float a, float b) { return a + b; });
				const size_t late = p.waits.size() - all > most ? p.waits.size() - all - most : 0;
				p.waits.erase(p.waits.begin(), p.waits.begin() + static_cast<std::ptrdiff_t>(all + late));
			}
		}
		return m_mixed;
	}

private:
	struct Port {
		const void*        port    = nullptr;
		uint64_t           last_us = 0;
		std::vector<float> waits; // for the others; at most GONE_US of it
	};
	std::array<Port, 4> m_ports;
	std::vector<float>  m_mixed;
};

} // namespace Libs::Controller

#endif // EMULATOR_SRC_LIBS_PADMIX_H_
