#include "graphics/native_gpu/frameLedgerStamp.h"

#include "graphics/picture/gpu/emit.h"
#include "graphics/shader/shaderBindings.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>

namespace Picture {

namespace {
using Texture = Libs::Graphics::ShaderTextureResource;

std::atomic<const Gpu::ControlPage*>& Page() {
	static std::atomic<const Gpu::ControlPage*> page {nullptr};
	return page;
}

struct Made { // RECORD's own: the image of the call that is being translated
	bool     waits = false;
	uint32_t texture[8] {};
	Size     used;
};
Made& Now() {
	static Made m;
	return m;
}

// Why an image cannot be stamped; null: it can.
const char* Refused(const Texture& t, Size used) {
	if (t.IsNull()) return "no image";
	if (t.Type() != Libs::Graphics::Prospero::ImageType::kColor2D || t.BaseLevel() != 0 || t.Depth() != 0 || t.BaseArray5() != 0) return "not a plain 2D view";
	// (a view that reads compressed colour and does not write it: a store through it leaves stale metadata behind)
	if (t.MetaCompress() && !t.WriteCompress()) return "compressed, and not written through this view";
	if (!StampFor(used, 0, 1)) return "too small";
	return nullptr;
}
} // namespace

StampCheck& FrameStamp() {
	static auto* const check = new StampCheck; // (never freed, as the ledger)
	return *check;
}

void StampInstall(const Gpu::ControlPage* page) {
	Page().store(page, std::memory_order_release);
	LogJson("{\"event\":\"frame_stamp_ready\",\"ok\":%d}", page != nullptr ? 1 : 0);
}

void StampMadeOf(const uint32_t* texture, uint32_t w, uint32_t h) {
	Made&   m = Now();
	Texture t;
	std::memcpy(t.fields, texture, sizeof(t.fields));
	const Size whole {t.Width5() + 1u, t.Height5() + 1u};
	m.used = w == 0 || h == 0 ? whole : Size {std::min(w, whole.w), std::min(h, whole.h)};
	std::memcpy(m.texture, texture, sizeof(m.texture));
	const char* why = Refused(t, m.used);
	m.waits         = why == nullptr && Page().load(std::memory_order_acquire) != nullptr;
	static std::atomic<uint32_t> told {0};
	if (why != nullptr && told.fetch_add(1, std::memory_order_relaxed) < 4) {
		LogJson("{\"event\":\"frame_stamp_refused\",\"why\":\"%s\",\"size\":[%u,%u],\"format\":%u,\"words\":[%u,%u,%u,%u,%u,%u,%u,%u]}", why, whole.w, whole.h,
		        static_cast<unsigned>(t.Format()), texture[0], texture[1], texture[2], texture[3], texture[4], texture[5], texture[6], texture[7]);
	}
}
void StampOutputWritten(const uint32_t (&output)[8]) {
	if (!LedgerRecords()) return;
	Texture t;
	std::memcpy(t.fields, output, sizeof(t.fields));
	LedgerRecord(LedgerCall::Write)->Write(t.Base40(), t.Base40() + 1);
	StampMade(output);
}
void StampForget() { Now().waits = false; }
bool StampWaits() { return Now().waits; }

bool StampWords(std::vector<uint32_t>& ib) {
	Made& m = Now();
	if (!m.waits) return false;
	m.waits              = false;
	const uint64_t frame = LedgerShadow().Frame();
	const auto     job   = StampFor(m.used, static_cast<uint8_t>(frame), FrameStamp().White());
	if (frame == 0 || !job) return false;
	const Gpu::ControlPage& page  = *Page().load(std::memory_order_acquire);
	const uint32_t          entry = static_cast<uint32_t>(frame % Get(Gpu::SetId::FrameStamp).count);
	StampTable              table = job->table;
	std::memcpy(table.picture, m.texture, sizeof(table.picture));
	std::array<uint32_t, sizeof(table) / 4> words;
	std::memcpy(words.data(), &table, sizeof(table));
	std::copy(words.begin(), words.end(), page.Table(Gpu::SetId::FrameStamp, entry));
	__builtin_ia32_sfence();
	Gpu::Dispatch(ib, page, {.program = Gpu::ProgramId::Stamp, .table_va = page.TableVa(Gpu::SetId::FrameStamp, entry), .w = job->grid.w, .h = job->grid.h});
	FrameStamp().Wrote(frame);
	return true;
}

namespace {
void Tell() {
	for (std::string line; FrameStamp().Line(&line);) LogJson("%s", line.c_str());
}
} // namespace
void StampNames(uint64_t request, const Shown& shown) {
	FrameStamp().Names(request, shown);
	Tell();
}
void StampCopied(uint64_t request, StampCopy copy) {
	FrameStamp().Copies(request, copy);
	Tell();
}
void StampRead(uint64_t request, const uint8_t* texels, StampForm form, uint32_t ways) {
	FrameStamp().Reads(request, ReadStamp(texels, form, ways));
	Tell();
}

} // namespace Picture
