#pragma once

// The installer for loader/pssrUnlock.h (KYTY_PSSR_BASE=1). Included once, by runtimeLinker.cpp; runs before guest
// entry. Every check comes before the first write, and a refused install changes nothing and does not stop the launch
// (one "[pssr-base] not installed: <reason>" line; the title then runs as without the switch). Only a failed instruction
// cache flush after the writes began stops it. Method and PPSA38500 data: David (dmorazasanchez), beta d1deec7bd,
// 1c53e545a, e3c55e44e, bf81e0d2a (his PSSR install header).

#include "common/emulatorConfig.h"
#include "common/virtualMemory.h"
#include "graphics/picture/control/fallbackStore.h"
#include "graphics/picture/control/imageOptionsCatalog.h"
#include "graphics/picture/control/makoVariant.h"
#include "graphics/picture/control/optionValues.h"
#include "graphics/picture/control/switches.h"
#include "kernel/memory.h"
#include "loader/elf.h"
#include "loader/loadedCode.h"
#include "loader/pssrUnlock.h"
#include "loader/pssrUnlockFile.h"
#include "loader/renderDrsBounds.h"
#include "loader/renderModeTable.h"
#include "loader/renderResolution.h"
#include "loader/renderStepTable.h"
#include "loader/runtimeLinker.h"
#include "loader/systemContent.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace Loader::PssrUnlock {

inline Renderer ReadRenderer(uintptr_t base, const Title& t) {
	if (t.title_render_size) return {}; // (no renderer state on this kind of entry)
	const auto u32 = [base](uint32_t off) {
		return __atomic_load_n(reinterpret_cast<const uint32_t*>(base + off), __ATOMIC_RELAXED);
	};
	return {u32(t.soc) & 255u, u32(t.support), u32(t.mode), u32(t.render_w), u32(t.render_h),
	        u32(t.post_w),     u32(t.post_h),  u32(t.display_w), u32(t.display_h), u32(t.pool)};
}

// KYTY_PSSR_BASE_FREE (on by default since 2026-12-18; acts only on the KYTY_PSSR_BASE path, PPSA38500 01.002.001): unset,
// empty or 1: on; any other value, 0 included: off. See CheckStage.
inline bool FreeWanted() {
	static const bool on = [] {
		const char* v  = std::getenv("KYTY_PSSR_BASE_FREE");
		const bool  r  = v == nullptr || *v == '\0' || std::strcmp(v, "1") == 0;
		if (!r) std::fprintf(stderr, "[pssr-base] KYTY_PSSR_BASE_FREE=%s: off, the PSSR library's unused direct memory stays taken\n", v);
		return r;
	}();
	return on;
}

// libPsml's calls on this path: the renderer is on its PSSR mode at the chosen size, and (shared, context) the blocks, if any,
// are one direct-memory allocation of the type the title uses, inside its direct memory. The title ignores allocation
// errors, so the kernel's own record is checked. One log line per stage call (they are few: init, two allocations, the
// first dispatch, releases).
inline bool CheckStage(Stage stage, uint64_t addr, uint64_t bytes) {
	namespace Mem  = Libs::LibKernel::Memory;
	const auto* s  = Active();
	if (s == nullptr) return false;
	const auto state = ReadRenderer(s->base, *s->title);
	const auto stats = Mem::GetDebugStats();
	const auto used  = stats.direct_allocated + stats.automatic_allocated + stats.pooled_allocated;
	bool       ok    = state.soc == 0 && used <= stats.direct_total;
	const bool one_piece = (stage == Stage::Shared || stage == Stage::Context) && bytes != 0 && !s->title->blocks_apart; // (apart: TakeBlocksStage; 0: no blocks)
	if (one_piece) {
		struct {
			int64_t start, end;
			int     type;
		} block {};
		ok = ok && Mem::KernelDirectMemoryQuery(static_cast<int64_t>(addr), 0, &block, sizeof(block)) == 0 &&
		     block.start == static_cast<int64_t>(addr) && block.end == static_cast<int64_t>(addr + bytes) &&
		     block.type == s->title->memory_type;
	}
	if (stage == Stage::Shared || stage == Stage::Context || stage == Stage::Dispatch) {
		ok = ok && Ready(*s->title, state, WantedRenderHeight());
	}
	// KYTY_PSSR_BASE_FREE (on by default): the library's blocks are the title's direct memory, resident from their allocation, and
	// Kyty's PSSR library never reads or writes them (the packets go to the native upscaler): their host pages go back.
	uint64_t released = 0;
	if (ok && one_piece && FreeWanted()) {
		released = Mem::ReleaseUnusedDirectBacking(addr, bytes);
	}
	char freed[40] = "";
	if (one_piece && FreeWanted()) {
		std::snprintf(freed, sizeof(freed), " released_MiB=%llu", static_cast<unsigned long long>(released / kMiB));
	}
	static constexpr const char* kNames[] = {"init", "shared", "context", "dispatch", "release_context", "release_shared"};
	std::fprintf(stderr,
	             "[pssr-base] %s ok=%d soc=%u support=%x mode=%u render=%ux%u post=%ux%u display=%ux%u pool=%u "
	             "block_KiB=%llu used_MiB=%llu direct_MiB=%llu%s\n",
	             kNames[static_cast<unsigned>(stage)], ok ? 1 : 0, state.soc, state.support, state.mode, state.render_w,
	             state.render_h, state.post_w, state.post_h, state.display_w, state.display_h, state.pages,
	             static_cast<unsigned long long>(bytes / 1024), static_cast<unsigned long long>(used / kMiB),
	             static_cast<unsigned long long>(stats.direct_total / kMiB), freed);
	return ok;
}

// blocks_apart entries (PPSA07631): each block is a direct-memory allocation of its own in the kernel's record (any
// memory type: the type is logged, not required; PPSA38500's 11 was David's observation for his title), and with
// KYTY_PSSR_BASE_FREE its host pages go back (Kyty's PSSR library never reads or writes them). One log line per call.
inline bool TakeBlocksStage(Stage stage, const uint64_t* offsets, uint64_t count) {
	namespace Mem = Libs::LibKernel::Memory;
	bool     ok   = offsets != nullptr && count != 0;
	uint64_t released = 0;
	int      type0 = -1, types_differ = 0;
	for (uint64_t i = 0; ok && i < count; ++i) {
		struct {
			int64_t start, end;
			int     type;
		} block {};
		const auto off = static_cast<int64_t>(offsets[i]);
		ok = Mem::KernelDirectMemoryQuery(off, 0, &block, sizeof(block)) == 0 && block.start <= off &&
		     block.end >= off + static_cast<int64_t>(BlockBytes());
		if (!ok) break;
		if (type0 < 0) type0 = block.type;
		if (block.type != type0) types_differ = 1;
	}
	if (ok && FreeWanted()) {
		for (uint64_t i = 0; i < count; ++i) released += Mem::ReleaseUnusedDirectBacking(offsets[i], BlockBytes());
	}
	std::fprintf(stderr, "[pssr-base] %s blocks=%llu apart ok=%d type=%d%s released_MiB=%llu\n",
	             stage == Stage::Shared ? "shared" : "context", static_cast<unsigned long long>(count), ok ? 1 : 0, type0,
	             types_differ ? " (types differ)" : "", static_cast<unsigned long long>(released / kMiB));
	return ok;
}

// title_render_size entries: the largest render size the title's dynamic resolution allows now, as the backend of the Render resolution rows
// knows it: from its bounds (PPSA07631: percent of the 3840x2160 output per axis), its table of modes (PPSA01341), or the best step of the graphics mode it is in (PPSA03671);
// the entry's default height at 16:9 until that is read, and where nothing reads it.
inline void MaxRenderNow(uint32_t* w, uint32_t* h) {
	const auto* s = Active();
	const auto  d = RenderDrsBounds::State();
	const auto  t = RenderStepTable::State();
	if (d.status == 1 && d.max > 0) {
		*w = static_cast<uint32_t>(std::ceil(3840.0 * d.max / 100.0));
		*h = static_cast<uint32_t>(std::ceil(2160.0 * d.max / 100.0));
	} else if (const auto m = RenderModeTable::State(); m.decided && m.width > 0 && m.height > 0) { // (the size written for this start, or in play)
		*w = static_cast<uint32_t>(m.width);
		*h = static_cast<uint32_t>(m.height);
	} else if (t.status == 1 && t.ready) {
		*w = static_cast<uint32_t>(RenderResolution::StepWidth(t.base));
		*h = static_cast<uint32_t>(RenderResolution::StepHeight(t.base));
	} else if (s != nullptr) {
		*h = s->title->default_render_h;
		*w = (s->title->default_render_h * s->title->output_w + s->title->output_h - 1) / s->title->output_h;
	} else {
		*w = *h = 0;
	}
}

// The title's jitters in the order of its file's "jitter_order", where it has one; KYTY_PSSR_JITTER_ORDER=0 leaves the title's own. What
// stands in the way leaves it as well: the route itself is not touched by it.
inline bool JitterOrderWanted() {
	const char* v = std::getenv("KYTY_PSSR_JITTER_ORDER");
	return v == nullptr || std::strcmp(v, "0") != 0;
}

// Returns false only when the launch must stop (a write began and its flush failed).
inline bool Install(Program* p) {
	std::string  id, ver, problem;
	const bool   named = SystemContentParamSfoGetString("TITLE_ID", &id) && SystemContentParamSfoGetString("APP_VER", &ver);
	// (a region's copy of a listed title: its entry, if the bytes below are the same; gaps.md G17. Also without the switch: the menu asks for
	// it at every look, and the file is read here, before the game runs.)
	const Title* t     = named ? Find(Picture::Control::Catalog::CanonicalTitle(id.c_str()), ver.c_str(), &problem) : nullptr;
	const char*  opt = std::getenv("KYTY_PSSR_BASE");
	if (opt == nullptr || std::strcmp(opt, "1") != 0 || Enabled()) return true;
	using Picture::Control::Because;
	const auto refuse = [](const char* why, const char* detail = "", Because said = Because::OtherVersion) {
		std::fprintf(stderr, "[pssr-base] not installed: %s%s (the title runs as without KYTY_PSSR_BASE)\n", why, detail);
		// The Upscaling mode row's fallback (gaps.md G47 D2)
		Picture::Control::ReportFallback("source", {.asked = "PS5 Pro", .runs = {"standard", "PS5"}, .why = {said}});
		return true;
	};
	if (p == nullptr || !p->elf || p->elf->IsShared() || p->file_name.filename() != "eboot.bin") return refuse("no executable");
	if (SystemContentIsTrinityMode()) return refuse("Pro mode is on (the title takes its own PSSR path)", "", Because::ProMode);
	if (!named) return refuse("no title id or version");
	if (!problem.empty()) return refuse("its file in title-profiles cannot be used: ", problem.c_str(), Because::FileDamaged);
	if (t == nullptr) return refuse("no file in title-profiles for this title and version: ", (id + " " + ver).c_str());
	// The route's own conditions (what TryPssrHlx needs at the first packet; checked here so a refusal leaves the title
	// on its base path, where the PSSR output is never left unwritten).
	// (Every upscaler of Kyty's is served through the native boundary. Without one nothing would take the PSSR inputs, unless Kyty picks it.)
	namespace Choice = Picture::Control;
	const char* up = std::getenv("KYTY_UPSCALER");
	if (Choice::StartUpscalerOfThisProcess() == Choice::UpscalerKind::Game && !Choice::PicksUpscalerOfThisProcess()) {
		return refuse("the upscaler is not one the native boundary serves: ", up != nullptr ? up : "(unset)", Because::NeedsUpscaler);
	}
	if (std::getenv("KYTY_NATIVE_GPU_NULL") != nullptr) {
		return refuse("nothing renders (KYTY_NATIVE_GPU_NULL)", "", Because::SettingsFile);
	}
	// Frame generation: any that takes the guides and the HUD-less frame that this route provides (Guides::ForPackets), so every one but MAKO FG's own
	// program. A name nobody knows is refused too.
	const char* fg         = std::getenv("KYTY_FRAMEGEN");
	const auto  mode       = Choice::FrameGenOfKey(fg != nullptr ? fg : "");
	const bool  by_program = Choice::IsMako(mode) && Choice::MakoVariant::FromEnv() == Choice::MakoVariant::Kind::Program; // (makoVariant.h)
	if (fg != nullptr && *fg != '\0' && std::strcmp(fg, "off") != 0 && (mode == Choice::FrameGenMode::Off || by_program)) {
		return refuse("frame generation is on and neither FSR 3 nor MAKO FG in Kyty's runtime (the ones ported to this route): ", fg,
		              Because::NotWithMakoProgram);
	}
	// (2160 or a reduced output: the size the upscaler makes, stretched into the title's output, picture/run/upscaler.cpp)
	if (const char* o = std::getenv("KYTY_UPSCALE_OUTPUT");
	    o != nullptr && *o != '\0' && std::strcmp(o, "2160") != 0 && RenderResolution::ReducedOutput(std::atoi(o)) == 0) {
		return refuse("an output size is set that no upscaler of Kyty's has: ", o, Because::SettingsFile);
	}
	if (const char* m = std::getenv("KYTY_NATIVE_PSSR"); m != nullptr && *m != '\0' && std::strcmp(m, "hlx-hdr") != 0 &&
	                                                     std::strcmp(m, "linear") != 0 && std::strcmp(m, "probe") != 0) {
		return refuse("KYTY_NATIVE_PSSR is neither hlx-hdr, linear nor probe: ", m, Because::SettingsFile);
	}
	if (p->mapped_size < t->min_mapped) return refuse("the image is smaller than expected");
	const auto* ph = p->elf->GetPhdr();
	if (ph == nullptr || ph->p_type != PT_LOAD || ph->p_vaddr != 0 || (ph->p_flags & PF_X) == 0) return refuse("no code segment at the start of the image");
	if (std::find(t->code_sizes.begin(), t->code_sizes.end(), ph->p_filesz) == t->code_sizes.end()) {
		char size[32];
		std::snprintf(size, sizeof(size), "0x%llx", static_cast<unsigned long long>(ph->p_filesz));
		return refuse("its file knows no executable of this version with a code segment of ", size);
	}
	const uintptr_t  base = p->base_vaddr;
	const LoadedCode code = CodeOf(p);
	uint8_t* const   text = code.text;
	char            at[32];
	for (size_t i = 0; i < t->sites.size(); i++) {
		const uint32_t off = t->sites[i];
		if (!SiteMatches(text + off, off, t->soc)) {
			std::snprintf(at, sizeof(at), "0x%x", off);
			return refuse("a PSSR-path compare differs at ", at);
		}
	}
	// The loaded bytes must still be the file's (no other patch on them), for every site and the intact spans.
	for (size_t i = 0; i < t->intact.size(); i++) {
		if (!code.AsInFile(t->intact[i].rva, t->intact[i].bytes)) {
			std::snprintf(at, sizeof(at), "0x%x", t->intact[i].rva);
			return refuse("another patch changed the code at ", at, Because::PatchOn);
		}
	}
	for (size_t i = 0; i < t->sites.size(); i++) {
		if (!code.AsInFile(t->sites[i], 7)) return refuse("another patch changed a PSSR-path compare", "", Because::PatchOn);
	}
	for (size_t i = 0; i < t->patches.size(); i++) {
		const auto& pt = t->patches[i];
		std::snprintf(at, sizeof(at), "0x%x", pt.rva);
		const auto place = Look(code, pt);
		if (place == PatchPlace::OtherCode) return refuse("the PSSR plugin's start differs at ", at);
		if (place != PatchPlace::Fits) return refuse("another patch changed the code at ", at, Because::PatchOn);
	}
	if (const auto& c = t->scale_code; WritesScale(*t)) {
		const auto n = static_cast<uint32_t>(c.from.size());
		std::snprintf(at, sizeof(at), "0x%x", c.rva);
		if (!code.AsInFile(c.rva, n)) return refuse("another patch changed the code at ", at, Because::PatchOn);
		if (std::memcmp(text + c.rva, c.from.data(), n) != 0) return refuse("the code of the render scale differs at ", at);
	}
	// The render size: the player's Render resolution choice, else the HLX preset's ratio, else the title's default.
	uint32_t rr_fixed = 0, rr_percent = 0;
	if (const char* rr = std::getenv("KYTY_RENDER_RESOLUTION"); rr != nullptr && *rr != '\0') {
		const auto c = RenderResolution::Parse(rr);
		if (c.kind == RenderResolution::Kind::Fixed) rr_fixed = static_cast<uint32_t>(c.value);
		if (c.kind == RenderResolution::Kind::Scale) rr_percent = static_cast<uint32_t>(c.value);
	}
	// (title_render_size without a scale_code: the title's dynamic resolution, bounded by the Render resolution rows' backend; nothing here)
	const uint32_t h     = t->title_render_size && !WritesScale(*t) ? 0 : RenderHeight(*t, std::getenv("KYTY_UPSCALE_PRESET"), rr_fixed, rr_percent);
	const float    scale = h == 0 ? 0.0f : ScaleFor(*t, h);
	std::array<uint8_t, 16> load {};
	if (!t->title_render_size && !ScaleLoad(reinterpret_cast<uint64_t>(&g_scale), t->scale_site, t->scale_resume, &load)) {
		return refuse("the scale load cannot reach its resume point");
	}
	bool new_order = !t->jitter_order.empty() && JitterOrderWanted();
	if (new_order) {
		const char* why = nullptr;
		for (const auto& pt: t->jitter_order) {
			if (Look(code, pt) != PatchPlace::Fits) why = "the game's code is another one there";
		}
		new_order = why == nullptr;
		std::fprintf(stderr, "[pssr-base] jitter order: %s%s\n", new_order ? "the route's (KYTY_PSSR_JITTER_ORDER=0 leaves the game's own)" : "the game's own order stays: ",
		             new_order ? "" : why);
	}
	// Writes: none above this line.
	if (!t->title_render_size) g_scale = scale;
	for (size_t i = 0; i < t->sites.size(); i++) {
		text[t->sites[i] + 6] = 0;
		if (!Common::VirtualMemory::FlushInstructionCache(base + t->sites[i], 7)) return false;
	}
	for (const auto* list: {&t->patches, new_order ? &t->jitter_order : nullptr}) {
		if (list == nullptr) continue;
		for (const auto& pt: *list) {
			if (!Write(code, pt)) return false;
		}
	}
	if (WritesScale(*t)) {
		const auto bytes = ScaledCode(*t, h);
		std::memcpy(text + t->scale_code.rva, bytes.data(), bytes.size());
		if (!code.flush(t->scale_code.rva, static_cast<uint32_t>(bytes.size()))) return false;
	}
	if (!t->title_render_size) {
		std::memcpy(text + t->scale_site, load.data(), load.size());
		if (!Common::VirtualMemory::FlushInstructionCache(base + t->scale_site, load.size())) return false;
	}
	static Session session {};
	session = {base, t, WritesScale(*t) ? h * t->output_w / t->output_h : static_cast<uint32_t>(static_cast<float>(t->output_w) * scale), h,
	           Libs::LibKernel::Memory::KernelGetDirectMemorySize(), CheckStage, TakeBlocksStage,
	           t->title_render_size ? MaxRenderNow : nullptr};
	g_held_back.store(uint64_t {t->held_back_mib} * kMiB, std::memory_order_release);
	g_active.store(&session, std::memory_order_release);
	if (WritesScale(*t)) {
		std::fprintf(stderr, "[pssr-base] installed: %s %s, %zu patch(es), render size %ux%u (scale %.6f, KYTY_RENDER_RESOLUTION=%s) -> %ux%u, direct memory %llu MiB\n",
		             t->title_id.c_str(), t->app_ver.c_str(), t->patches.size(), session.render_w, h, static_cast<double>(scale),
		             std::getenv("KYTY_RENDER_RESOLUTION") != nullptr ? std::getenv("KYTY_RENDER_RESOLUTION") : "", t->output_w, t->output_h,
		             static_cast<unsigned long long>(session.direct_total / kMiB));
		return true;
	}
	if (t->title_render_size) {
		std::fprintf(stderr,
		             "[pssr-base] installed: %s %s, %zu patch(es), render size: the title's dynamic resolution (the Render "
		             "resolution rows set its bounds), output %ux%u, direct memory %llu MiB; KYTY_NATIVE_PSSR %s\n",
		             t->title_id.c_str(), t->app_ver.c_str(), t->patches.size(), t->output_w, t->output_h,
		             static_cast<unsigned long long>(session.direct_total / kMiB),
		             std::getenv("KYTY_NATIVE_PSSR") != nullptr ? std::getenv("KYTY_NATIVE_PSSR") : "hlx-hdr (implied)");
		return true;
	}
	std::fprintf(stderr,
	             "[pssr-base] installed: %s %s, %zu PSSR-path compares, render %ux%u (scale %.6f) -> %ux%u, direct memory "
	             "%llu MiB; KYTY_NATIVE_PSSR %s\n",
	             t->title_id.c_str(), t->app_ver.c_str(), t->sites.size(), session.render_w, h, static_cast<double>(scale), t->output_w,
	             t->output_h, static_cast<unsigned long long>(session.direct_total / kMiB),
	             std::getenv("KYTY_NATIVE_PSSR") != nullptr ? std::getenv("KYTY_NATIVE_PSSR") : "hlx-hdr (implied)");
	return true;
}

} // namespace Loader::PssrUnlock
