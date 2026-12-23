#include "graphics/picture/adapters/fsr3Job.h"

#if defined(__linux__)
#include <algorithm>
#include <cstring>

#include "graphics/picture/gpu/guestRead.h"

namespace Picture::Adapters::Fsr3 {
namespace {
// Of the job, in bytes. What it binds stands in two lists, of what is read and of what is written: records that hold the names, and as many indices into the
// backend's table of descriptors.
constexpr uint32_t kJobPipeline = 0xa0;
constexpr uint32_t kDispatch    = 2; // the job's first word
struct List {
	uint32_t count, records, indices, index_step;
};
constexpr List     kRead {.count = 0xac, .records = 0x23cc, .indices = 0x8f04, .index_step = 4}, kWritten {.count = 0xa8, .records = 0xcc, .indices = 0x9408, .index_step = 8};
constexpr uint32_t kMostBound = 64, kRecordBytes = 0x8c, kRecordName = 12, kNameChars = 64; // (two bytes a character)

// Of the pipeline, the shader it names, the backend.
constexpr uint32_t kUpscaler = 17; // the pipeline's first word: whose pass it is
constexpr uint32_t kPipelinePass = 4, kPipelineShader = 8, kShaderHeader = 8, kHeaderCode = 16;
constexpr uint32_t kBackendTable = 0x30;

using Gpu::At;
using Gpu::Read;

std::string NameAt(const uint8_t* record) {
	std::string name;
	for (uint32_t i = 0; i < kNameChars; i++) {
		uint16_t c = 0;
		std::memcpy(&c, record + kRecordName + 2 * i, sizeof(c));
		if (c == 0 || c >= 128) break;
		name += static_cast<char>(c);
	}
	return name;
}
} // namespace

Gpu::Texture Bound::Image() const {
	Gpu::Texture t {};
	std::memcpy(t.fields, words.data(), sizeof(t.fields));
	return t;
}

Job::Job(uint64_t host_frame, const Facts::Fsr3Calls& calls)
    : calls_(calls), frame_(At<uint64_t>(host_frame)), job_(At<uint64_t>(frame_ + calls.job_slot)), pipeline_(At<uint64_t>(job_ + kJobPipeline)),
      pass_(At<uint32_t>(pipeline_ + kPipelinePass)), of_upscaler_(At<uint32_t>(job_) == kDispatch && At<uint32_t>(pipeline_) == kUpscaler) {}

uint64_t Job::Header() const {
	return At<uint64_t>(At<uint64_t>(pipeline_ + kPipelineShader) + kShaderHeader);
}
bool Job::Known() const {
	if (!of_upscaler_ || !calls_.IsDispatcherReturn(At<uint64_t>(frame_ + 8))) return false; // (behind the frame's first word: where it returns to)
	const uint64_t header = Header();
	return header >= calls_.header_first && header <= calls_.header_last && At<uint32_t>(header) == calls_.header_magic;
}
uint64_t Job::Description() const {
	return At<uint64_t>(At<uint64_t>(frame_) + calls_.description_slot);
}
uint64_t Job::Shader() const {
	return At<uint64_t>(Header() + kHeaderCode);
}

std::optional<std::vector<Bound>> Job::Images(bool (*wanted)(const std::string& name)) const {
	const uint64_t     table = At<uint64_t>(At<uint64_t>(frame_ + calls_.backend_slot) + kBackendTable);
	std::vector<Bound> images;
	for (const List* list: {&kRead, &kWritten}) {
		const uint32_t n = At<uint32_t>(job_ + list->count);
		if (n > kMostBound) return std::nullopt;
		std::vector<uint8_t> records(size_t {n} * kRecordBytes), indices(size_t {n} * list->index_step);
		if (n != 0 && (!Read(job_ + list->records, records.data(), records.size()) || !Read(job_ + list->indices, indices.data(), indices.size()))) continue;
		for (uint32_t i = 0; i < n; i++) {
			Bound& b  = images.emplace_back();
			b.name    = NameAt(records.data() + size_t {i} * kRecordBytes);
			b.written = list == &kWritten;
			std::memcpy(&b.index, indices.data() + size_t {i} * list->index_step, sizeof(b.index));
			b.known = wanted(b.name) && b.index >= 0 && b.index < Bound::kMostIndex && Read(table + static_cast<uint64_t>(b.index) * sizeof(b.words), b.words.data(), sizeof(b.words));
		}
	}
	return images;
}

} // namespace Picture::Adapters::Fsr3
#endif
