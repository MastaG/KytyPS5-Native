#include "graphics/native_gpu/frameLedgerStamp.h"

#include "graphics/native_gpu/upscaler/upscalerShaders.h"
#include "graphics/shader/shaderBindings.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <initializer_list>

#if defined(__linux__)
#include "graphics/native_gpu/gemBacking.h"
#include "kernel/memory.h"

#include <sys/mman.h>
#endif

namespace Picture {

namespace {
using Texture = Libs::Graphics::ShaderTextureResource;

constexpr uint32_t kTables = 64; // by the frame: more than the ring is ever behind
constexpr uint64_t kCode   = kTables * sizeof(StampTable);
constexpr uint64_t kBytes  = 0x2000;
static_assert(kCode % 256 == 0 && kCode + sizeof(k_upscaler_stamp) <= kBytes);

// A buffer of its own, not a place in the upscaler's control buffer: a game with its own upscaler and no frame generation never makes that.
struct Memory {
	uint8_t*              cpu = nullptr;
	std::atomic<uint64_t> va {0}; // set last
};
Memory& Mem() {
	static Memory m; // (never freed: the GPU may still run the program when the process ends)
	return m;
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

void SetSh(std::vector<uint32_t>& ib, uint32_t reg, std::initializer_list<uint32_t> v) { // for compute
	ib.push_back((3u << 30u) | (static_cast<uint32_t>(v.size()) << 16u) | (0x76u << 8u) | 2u);
	ib.push_back(reg);
	ib.insert(ib.end(), v.begin(), v.end());
}
} // namespace

StampCheck& FrameStamp() {
	static auto* const check = new StampCheck; // (never freed, as the ledger)
	return *check;
}

void StampPrepare() {
	if (!LedgerStampOn() || Mem().va.load(std::memory_order_acquire) != 0) return;
	bool ok = false;
#if defined(__linux__)
	auto*    gem    = Libs::LibKernel::Memory::GetGemBacking();
	uint32_t handle = 0;
	int      fd     = -1;
	uint64_t va = 0, kfd = 0;
	if (gem != nullptr && gem->CreateKfdBuffer(kBytes, true, &handle, &fd, &va, &kfd)) {
		if (void* p = mmap(nullptr, kBytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0); p != MAP_FAILED) {
			Mem().cpu = static_cast<uint8_t*>(p);
			std::memset(Mem().cpu, 0, kBytes);
			std::memcpy(Mem().cpu + kCode, k_upscaler_stamp, sizeof(k_upscaler_stamp));
			__builtin_ia32_sfence();
			Mem().va.store(va, std::memory_order_release);
			ok = true;
		}
	}
#endif
	LogJson("{\"event\":\"frame_stamp_ready\",\"ok\":%d}", ok ? 1 : 0);
}

void StampMadeOf(const uint32_t* texture, uint32_t w, uint32_t h) {
	Made&   m = Now();
	Texture t;
	std::memcpy(t.fields, texture, sizeof(t.fields));
	const Size whole {t.Width5() + 1u, t.Height5() + 1u};
	m.used = w == 0 || h == 0 ? whole : Size {std::min(w, whole.w), std::min(h, whole.h)};
	std::memcpy(m.texture, texture, sizeof(m.texture));
	const char* why = Refused(t, m.used);
	m.waits         = why == nullptr && Mem().va.load(std::memory_order_acquire) != 0;
	static std::atomic<uint32_t> told {0};
	if (why != nullptr && told.fetch_add(1, std::memory_order_relaxed) < 4) {
		LogJson("{\"event\":\"frame_stamp_refused\",\"why\":\"%s\",\"size\":[%u,%u],\"format\":%u,\"words\":[%u,%u,%u,%u,%u,%u,%u,%u]}", why, whole.w, whole.h,
		        static_cast<unsigned>(t.Format()), texture[0], texture[1], texture[2], texture[3], texture[4], texture[5], texture[6], texture[7]);
	}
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
	StampTable table = job->table;
	std::memcpy(table.picture, m.texture, sizeof(table.picture));
	const uint64_t at = (frame % kTables) * sizeof(StampTable), va = Mem().va.load(std::memory_order_acquire), code = va + kCode;
	std::memcpy(Mem().cpu + at, &table, sizeof(table));
	__builtin_ia32_sfence();
	// As the upscaler's dispatches (nativeUpscaler.cpp, EmitDispatch): 8 VGPRs, wave64, five user SGPRs, TGID_X and TGID_Y.
	SetSh(ib, 0x20Cu, {static_cast<uint32_t>(code >> 8u), static_cast<uint32_t>(code >> 40u)});
	SetSh(ib, 0x212u, {1u | (0xc0u << 12u) | (1u << 21u) | (1u << 30u), (5u << 1u) | (1u << 7u) | (1u << 8u)});
	SetSh(ib, 0x228u, {0u});
	SetSh(ib, 0x204u, {0u, 0u, 0u, 64u, 1u, 1u});
	SetSh(ib, 0x240u, {static_cast<uint32_t>(va + at), static_cast<uint32_t>((va + at) >> 32u), job->grid.w, job->grid.h, 0u});
	ib.insert(ib.end(), {(3u << 30u) | (3u << 16u) | (0x15u << 8u), (job->grid.w + 7u) / 8u, (job->grid.h + 7u) / 8u, 1u, 1u | (1u << 2u) | (1u << 6u)});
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
void StampRead(uint64_t request, const uint8_t* texels, StampForm form, uint32_t ways) {
	FrameStamp().Reads(request, ReadStamp(texels, form, ways));
	Tell();
}

} // namespace Picture
