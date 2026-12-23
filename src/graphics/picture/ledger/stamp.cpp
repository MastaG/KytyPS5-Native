#include "graphics/picture/ledger/stamp.h"

#include <algorithm>
#include <cinttypes>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace Picture {

namespace {
constexpr float kContrast = 0.12f; // between the references, of the full range
constexpr float kPair     = 0.4f;  // between the two blocks of a bit, of what the references differ by
constexpr Size  kSmallest {640, 360};

float Level(const uint8_t* texel, StampForm form) {
	if (form == StampForm::Half) {
		float sum = 0;
		for (int c = 0; c < 3; c++) {
			uint16_t half = 0;
			std::memcpy(&half, texel + 2 * c, sizeof(half));
			const float v = HalfToFloat(half);
			sum += v > 0 ? std::min(v, 1.0f) : 0.0f; // (a NaN is not above 0)
		}
		return sum / 3;
	}
	uint32_t v = 0;
	std::memcpy(&v, texel, sizeof(v));
	if (form == StampForm::Ten) return static_cast<float>((v & 0x3ffu) + ((v >> 10u) & 0x3ffu) + ((v >> 20u) & 0x3ffu)) / (3 * 1023.0f);
	return static_cast<float>((v & 0xffu) + ((v >> 8u) & 0xffu) + ((v >> 16u) & 0xffu)) / (3 * 255.0f);
}

StampReading ReadWay(const uint8_t* texels, StampForm form, uint8_t way) {
	constexpr size_t                kTexels = static_cast<size_t>(kStampSide) * kStampSide;
	std::array<float, kStampBlocks> level {};
	for (float& l: level) {
		for (size_t i = 0; i < kTexels; i++, texels += StampBytes(form)) l += Level(texels, form);
		l /= static_cast<float>(kTexels);
	}
	StampReading r {StampReading::What::Dim, 0, way, level[0], level[kStampColumns]};
	if (!(r.white - r.black >= kContrast)) return r;
	r.what = StampReading::What::Blocks;
	for (uint32_t c = 1; c < kStampColumns; c++) {
		const float d = level[c] - level[kStampColumns + c];
		if (!(std::fabs(d) >= kPair * (r.white - r.black))) return r;
		r.number = static_cast<uint8_t>(r.number * 2u + (d > 0 ? 1u : 0u));
	}
	r.what = StampReading::What::Number;
	return r;
}

const char* WayName(uint8_t way) {
	static constexpr const char* kNames[] = {"upright", "mirrored", "upside down", "turned"};
	return kNames[way & 3u];
}
} // namespace

std::optional<StampJob> StampFor(Size picture, uint8_t number, float white) {
	if (picture.w < kSmallest.w || picture.h < kSmallest.h) return std::nullopt;
	StampJob    job;
	const float w = static_cast<float>(picture.w) / kStampAcross, h = static_cast<float>(picture.h) / kStampDown;
	job.table.x      = static_cast<uint32_t>(kStampX * w);
	job.table.y      = static_cast<uint32_t>(kStampY * h);
	job.table.column = 1 / w;
	job.table.row    = 1 / h;
	job.table.white  = white;
	job.grid         = {static_cast<uint32_t>(kStampColumns * w), static_cast<uint32_t>(kStampRows * h)};
	for (uint32_t bit = 0; bit < 8; bit++) job.table.top |= ((number >> bit) & 1u) << (8u - bit); // (column 0, the reference, stays black)
	return job;
}
float StampTexelOf(const StampJob& job, uint32_t x, uint32_t y) {
	const auto column = static_cast<uint32_t>((static_cast<float>(x) + 0.5f) * job.table.column);
	const auto row    = static_cast<uint32_t>((static_cast<float>(y) + 0.5f) * job.table.row);
	return static_cast<float>(((job.table.top >> column) ^ row) & 1u) * job.table.white;
}

std::vector<StampAt> StampSquares(Size display, uint32_t ways) {
	std::vector<StampAt> out;
	if (display.w < kSmallest.w || display.h < kSmallest.h) return out;
	const float w = static_cast<float>(display.w) / kStampAcross, h = static_cast<float>(display.h) / kStampDown;
	for (uint32_t way = 0; way < 4; way++) {
		if (((ways >> way) & 1u) == 0) continue;
		for (uint32_t row = 0; row < kStampRows; row++) {
			for (uint32_t column = 0; column < kStampColumns; column++) {
				float x = (static_cast<float>(kStampX + column) + 0.5f) * w, y = (static_cast<float>(kStampY + row) + 0.5f) * h;
				if ((way & 1u) != 0) x = static_cast<float>(display.w) - x;
				if ((way & 2u) != 0) y = static_cast<float>(display.h) - y;
				out.push_back({static_cast<uint32_t>(x) - kStampSide / 2, static_cast<uint32_t>(y) - kStampSide / 2});
			}
		}
	}
	return out;
}

StampReading ReadStamp(const uint8_t* texels, StampForm form, uint32_t ways) {
	std::optional<StampReading> first;
	for (uint8_t way = 0; way < 4; way++) {
		if (((ways >> way) & 1u) == 0) continue;
		const StampReading r = ReadWay(texels, form, way);
		if (r.what == StampReading::What::Number) return r;
		if (!first) first = r;
		texels += static_cast<size_t>(kStampBlocks) * kStampSide * kStampSide * StampBytes(form);
	}
	return first.value_or(StampReading {});
}

StampCheck::Pair& StampCheck::At(uint64_t flip) {
	Pair& p = m_pairs[flip % m_pairs.size()];
	if (p.flip != flip) {
		if (p.shown) NotRead(p); // (64 flips ago: its reading does not come any more)
		p      = {};
		p.flip = flip;
	}
	return p;
}
void StampCheck::NotRead(Pair& p) {
	m_counts.not_read[static_cast<size_t>(p.copy)]++;
	p = {};
	Judged();
}
void StampCheck::Names(uint64_t flip, const Shown& shown) {
	std::lock_guard lock(m_mutex);
	Pair&           p = At(flip);
	p.shown           = shown;
	if (p.reading) {
		Judge(p);
	} else if (p.copy != StampCopy::NotAsked && p.copy != StampCopy::Recorded) {
		NotRead(p);
	}
}
void StampCheck::Copies(uint64_t flip, StampCopy copy) {
	std::lock_guard lock(m_mutex);
	Pair&           p = At(flip);
	p.copy            = copy;
	if (copy == StampCopy::Recorded) {
		m_counts.recorded++;
	} else if (p.shown) {
		NotRead(p);
	}
}
void StampCheck::Reads(uint64_t flip, const StampReading& reading) {
	std::lock_guard lock(m_mutex);
	Pair&           p = At(flip);
	p.reading         = reading;
	if (p.shown) Judge(p);
}

void StampCheck::Judge(Pair& p) {
	const StampReading r      = *p.reading;
	const auto* const  id     = std::get_if<FrameId>(&p.shown->frame);
	const uint64_t     frame  = id != nullptr ? static_cast<uint64_t>(*id) : 0, flip = p.flip;
	const bool         number = r.what == StampReading::What::Number, again = p.shown->again;
	const bool         wrote  = frame != 0 && m_wrote[frame % m_wrote.size()].load(std::memory_order_acquire) == frame;
	const auto         off    = static_cast<int8_t>(static_cast<uint8_t>(r.number - static_cast<uint8_t>(frame)));
	p                         = {};
	if (number) {
		m_read_once = true;
		m_dim_run = m_lost_run = 0;
		m_way                  = r.way;
		m_ways.store(1u << r.way, std::memory_order_relaxed);
	}
	if (frame == 0) {
		m_counts.unnamed++;
		m_counts.unnamed_read += number ? 1 : 0;
	} else if (number && off != 0) { // (also when its own stamp was not written: the picture is another frame's)
		m_counts.older += off == -1 ? 1 : 0;
		m_counts.newer += off == 1 ? 1 : 0;
		if (m_counts.differ++ < kTold) {
			char line[256];
			std::snprintf(line, sizeof(line),
			              "{\"event\":\"frame_stamp_differs\",\"flip\":%" PRIu64 ",\"ledger\":%" PRIu64 ",\"ledger_number\":%u,\"picture_number\":%u,"
			              "\"by\":%d,\"again\":%d,\"stamped\":%d,\"levels\":[%.3f,%.3f]}",
			              flip, frame, static_cast<unsigned>(frame & 0xffu), r.number, off, again ? 1 : 0, wrote ? 1 : 0,
			              static_cast<double>(r.black), static_cast<double>(r.white));
			m_lines.emplace_back(line);
		}
	} else if (!wrote) {
		m_counts.unstamped++;
	} else if (number) {
		m_counts.agree++;
	} else {
		Lost(r.what);
	}
	Judged();
}
// A stamp that was written and cannot be read: another white, should the game's exposure make this one dark; and all four ways again.
void StampCheck::Lost(StampReading::What why) {
	(why == StampReading::What::Dim ? m_counts.dim : m_counts.blocks)++;
	if (++m_lost_run >= kTry) m_ways.store(15, std::memory_order_relaxed);
	if (why != StampReading::What::Dim || ++m_dim_run < (m_read_once ? kHold : kTry)) return;
	m_dim_run         = 0;
	const float white = White() * 8;
	m_white.store(white > 60000.0f ? 0.5f : white, std::memory_order_relaxed); // (the largest half float is 65504)
}
void StampCheck::Judged() {
	if (++m_counts.flips % kEvery != 0) return;
	const Counts& c        = m_counts;
	const auto    not_read = [&](StampCopy why) { return c.not_read[static_cast<size_t>(why)]; };
	char          line[1024];
	std::snprintf(line, sizeof(line),
	              "{\"event\":\"frame_stamp\",\"flips\":%" PRIu64 ",\"agree\":%" PRIu64 ",\"differ\":%" PRIu64 ",\"differ_by\":{\"older\":%" PRIu64
	              ",\"newer\":%" PRIu64 ",\"far\":%" PRIu64 "},\"unreadable\":{\"dim\":%" PRIu64 ",\"blocks\":%" PRIu64 "},\"unstamped\":%" PRIu64
	              ",\"unnamed\":%" PRIu64 ",\"unnamed_read\":%" PRIu64 ",\"copied\":%" PRIu64 ",\"not_read\":{\"not_asked\":%" PRIu64 ",\"no_result\":%" PRIu64
	              ",\"format\":%" PRIu64 ",\"small\":%" PRIu64 ",\"no_buffer\":%" PRIu64 ",\"no_memory\":%" PRIu64 "},\"white\":%g,\"way\":\"%s\"}",
	              c.flips, c.agree, c.differ, c.older, c.newer, c.differ - c.older - c.newer, c.dim, c.blocks, c.unstamped, c.unnamed, c.unnamed_read,
	              c.recorded, not_read(StampCopy::NotAsked), not_read(StampCopy::Recorded), not_read(StampCopy::Format), not_read(StampCopy::Small),
	              not_read(StampCopy::NoBuffer), not_read(StampCopy::NoMemory), static_cast<double>(White()),
	              m_read_once ? WayName(m_way) : "not read yet");
	m_lines.emplace_back(line);
}
bool StampCheck::Line(std::string* line) {
	std::lock_guard lock(m_mutex);
	if (m_lines.empty()) return false;
	*line = std::move(m_lines.front());
	m_lines.erase(m_lines.begin());
	return true;
}
StampCheck::Counts StampCheck::Count() const {
	std::lock_guard lock(m_mutex);
	return m_counts;
}

} // namespace Picture
