#include "graphics/presentation/window/passTimes.h"

#include <cstdio>

namespace Libs::Graphics {

PassTimes::~PassTimes() {
	if (m_pool != nullptr) m_graphics.device.destroyQueryPool(m_pool, nullptr);
}

bool PassTimes::Make() {
	if (m_pool != nullptr || m_failed) return m_pool != nullptr;
	vk::QueryPoolCreateInfo create {};
	create.queryType  = vk::QueryType::eTimestamp;
	create.queryCount = kSlots * 2;
	m_failed          = m_graphics.device.createQueryPool(&create, nullptr, &m_pool) != vk::Result::eSuccess;
	if (m_failed) std::fprintf(stderr, "presenter: KYTY_PRESENT_QUEUE: no time stamps: it is not noticed when the own queue starves\n");
	return !m_failed;
}

void PassTimes::Begin(vk::CommandBuffer command, uint64_t number) {
	if (!Make()) return;
	const auto slot = static_cast<uint32_t>(number % kSlots);
	uint64_t   last[2] {}; // (value, there or not)
	const auto read = m_graphics.device.getQueryPoolResults(m_pool, slot * 2, 1, sizeof(last), last, sizeof(last), vk::QueryResultFlagBits::e64 | vk::QueryResultFlagBits::eWithAvailability);
	m_before[slot]  = number >= kSlots && read == vk::Result::eSuccess && last[1] != 0 ? last[0] : 0;
	command.resetQueryPool(m_pool, slot * 2, 2);
	command.writeTimestamp2(vk::PipelineStageFlagBits2::eTopOfPipe, m_pool, slot * 2);
}

void PassTimes::End(vk::CommandBuffer command, uint64_t number) {
	if (m_pool != nullptr) command.writeTimestamp2(vk::PipelineStageFlagBits2::eAllCommands, m_pool, static_cast<uint32_t>(number % kSlots) * 2 + 1);
}

OwnQueueWatch::Pass PassTimes::Of(uint64_t number) {
	using State = OwnQueueWatch::Pass::State;
	if (m_pool == nullptr) return {State::Waits, 0};
	const auto slot = static_cast<uint32_t>(number % kSlots);
	uint64_t   v[4] {}; // begin, there or not, end, there or not
	const auto read = m_graphics.device.getQueryPoolResults(m_pool, slot * 2, 2, sizeof(v), v, sizeof(uint64_t) * 2, vk::QueryResultFlagBits::e64 | vk::QueryResultFlagBits::eWithAvailability);
	if ((read != vk::Result::eSuccess && read != vk::Result::eNotReady) || v[1] == 0 || v[0] == m_before[slot]) return {State::Waits, 0};
	if (v[3] == 0) return {State::Runs, 0};
	return {State::Done, static_cast<double>(v[2] - v[0]) * m_graphics.physical_device_properties.limits.timestampPeriod * 1e-9};
}

} // namespace Libs::Graphics
