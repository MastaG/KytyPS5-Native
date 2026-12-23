// sk-native-poc: the first feature cut (ours) in superkeka's safe-forms scan (graphics/native_gpu/nativeSafeForms.h):
// with Options::kyty_features a PSSR NOP (Kyty's NOP type R_PSSR) becomes an Item::Feature cut, and the SH registers the
// PSSR route's boundary sets back (kScanFeatSh, via Options::keep_sh) are recorded with their segment. Synthetic PM4,
// CPU only.

#include "graphics/guest_gpu/pm4.h"
#include "graphics/native_gpu/nativePassthrough.h"
#include "graphics/native_gpu/nativeSafeForms.h"
#include "graphics/native_gpu/nativeScanFeatures.h"
#include "graphics/native_gpu/nativeScanShadow.h"

#include <bitset>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <utility>
#include <vector>

namespace SF = Libs::Graphics::NativeGpu::SafeForms;
namespace NG = Libs::Graphics::NativeGpu;

static_assert(SF::kKytyNopPssr == Libs::Graphics::Pm4::R_PSSR, "the scan's PSSR NOP type is Kyty's R_PSSR");

namespace {

int g_checks = 0, g_failures = 0;

void Check(bool value, const char* message) {
	g_checks++;
	if (!value) {
		std::fprintf(stderr, "NativeScanFeatureCutTests: failed: %s\n", message);
		g_failures++;
	}
}

constexpr uint64_t kTop   = 0x100000000ull;
constexpr uint64_t kIb    = 0x200000000ull;
constexpr uint64_t kLabel = 0x400000000ull;

uint32_t Pkt3(uint32_t op, uint32_t body, uint32_t type = 0) {
	return 0xc0000000u | (((body - 1u) & 0x3fffu) << 16u) | (op << 8u) | (type << 2u);
}

struct Scan {
	std::map<uint64_t, std::vector<uint32_t>> mem;
	SF::Options                               opt;
	SF::BufferResult                          res;
	std::bitset<1024>                         keep, none;

	Scan(bool features, SF::Ring ring = SF::Ring::Dcb) {
		opt.ring          = ring;
		opt.plan          = true;
		opt.acb_plan      = ring == SF::Ring::Acb;
		opt.kyty_features = features;
		for (const uint32_t off: NG::kScanFeatSh) {
			keep.set(off);
		}
		opt.keep_ctx = &none;
		opt.keep_sh  = &keep;
		opt.read    = [this](uint64_t va, void* dst, size_t bytes) -> size_t {
            for (const auto& [base, w]: mem) {
                const uint64_t end = base + 4ull * w.size();
                if (va >= base && va < end) {
                    const size_t n = std::min<size_t>(bytes, end - va);
                    std::memcpy(dst, reinterpret_cast<const uint8_t*>(w.data()) + (va - base), n);
                    return n;
                }
            }
            return 0;
		};
	}
	const SF::Plan& Run(const std::vector<uint32_t>& top) {
		mem[kTop] = top;
		res       = SF::ScanBuffer(kTop, static_cast<uint32_t>(top.size()), opt);
		return res.plan;
	}
	std::vector<SF::Item> Kinds() const {
		std::vector<SF::Item> k;
		for (const SF::PlanItem& i: res.plan.items) {
			k.push_back(i.kind);
		}
		return k;
	}
};

using K = SF::Item;

std::vector<uint32_t> Cat(std::initializer_list<std::vector<uint32_t>> parts) {
	std::vector<uint32_t> out;
	for (const auto& p: parts) {
		out.insert(out.end(), p.begin(), p.end());
	}
	return out;
}
std::vector<uint32_t> Draw() {
	return {Pkt3(0x2D, 2), 3, 2};
}
std::vector<uint32_t> Dispatch() {
	return {Pkt3(0x15, 4), 1, 1, 1, 1};
}
// SET_SH_REG of `values` from `off` (offset from 0x2c00).
std::vector<uint32_t> SetSh(uint32_t off, std::initializer_list<uint32_t> values) {
	std::vector<uint32_t> v {Pkt3(0x76, 1u + static_cast<uint32_t>(values.size())), off};
	v.insert(v.end(), values);
	return v;
}
// A PSSR NOP: Kyty's NOP type R_PSSR, `body` dwords of request.
std::vector<uint32_t> Pssr(uint32_t body = 6) {
	std::vector<uint32_t> v {Pkt3(0x10, body, SF::kKytyNopPssr)};
	for (uint32_t i = 0; i < body; i++) {
		v.push_back(0x50000000u + i);
	}
	return v;
}
std::vector<uint32_t> Ib(uint64_t addr, uint32_t size) {
	return {Pkt3(0x3F, 3), static_cast<uint32_t>(addr), static_cast<uint32_t>(addr >> 32u), size | (1u << 23u)};
}

// The last SH write of `off` in the plan before item `item`.
bool ShBefore(const SF::Plan& p, uint32_t item, uint32_t off, uint32_t* value) {
	bool found = false;
	for (const SF::PlanReg& r: p.regs) {
		if (r.item < item && r.space == SF::PlanReg::kSh && r.reg == off) {
			*value = r.value;
			found  = true;
		}
	}
	return found;
}

void TestOff() {
	Scan s(false);
	const auto top = Cat({Dispatch(), Pssr(), Draw()});
	s.Run(top);
	Check(s.res.plan.built && s.res.plan.refuse == SF::Refuse::None, "off: planned");
	Check(s.Kinds() == std::vector<K> {K::Segment}, "off: the PSSR NOP stays in its segment, as before");
	Check(s.res.plan.Direct(4), "off: direct from stage 4 as before");
}

void TestCut() {
	Scan s(true);
	const auto top = Cat({SetSh(0x240u, {0x11u, 0x22u}), SetSh(0x20Cu, {0xabc00u, 0x1u}), Dispatch(), Pssr(), Draw()});
	const SF::Plan& p = s.Run(top);
	Check(p.built && p.refuse == SF::Refuse::None, "on: planned");
	Check(s.Kinds() == (std::vector<K> {K::Segment, K::Feature, K::Segment}), "on: segment, the PSSR cut, segment");
	const uint64_t nop_va = kTop + 4ull * (top.size() - Pssr().size() - Draw().size());
	Check(p.items.size() == 3 && p.items[1].va == nop_va && p.items[1].packet_dw == Pssr().size() && p.items[1].op == 0x10,
	      "on: the cut is the NOP, at its address");
	Check(p.Count(K::Feature) == 1 && !p.Direct(4) && SF::ItemStage(K::Feature) == 5, "on: a feature cut needs stage 5");
	Check(p.FirstLater(4) == K::Feature, "on: the first item stage 4 lacks is the feature cut");
	uint32_t v = 0;
	Check(ShBefore(p, 1, 0x240u, &v) && v == 0x11u && ShBefore(p, 1, 0x241u, &v) && v == 0x22u, "on: USER_DATA_0/1 before the cut");
	Check(ShBefore(p, 1, 0x20Cu, &v) && v == 0xabc00u && ShBefore(p, 1, 0x20Du, &v) && v == 0x1u, "on: PGM_LO/HI before the cut");
	Check(!ShBefore(p, 1, 0x212u, &v), "on: a register the buffer does not set is not known");
	Check(p.segment_dw + p.cut_dw == top.size(), "on: segments and cut cover the buffer");
}

void TestTwoAndOtherNops() {
	Scan s(true);
	// Two PSSR dispatches, and Kyty NOPs of other types (push marker 0x0B) and a plain NOP between.
	const auto top = Cat({Pssr(), {Pkt3(0x10, 2, 0x0B), 0, 0}, {Pkt3(0x10, 1), 0}, Dispatch(), Pssr(3)});
	s.Run(top);
	Check(s.Kinds() == (std::vector<K> {K::Feature, K::Segment, K::Feature}), "two PSSR cuts; other NOPs stay in the segment");
}

void TestInCalledBuffer() {
	Scan s(true);
	const auto ib = Cat({SetSh(0x244u, {0x77u}), Pssr()});
	s.mem[kIb]    = ib;
	s.Run(Cat({Draw(), Ib(kIb, static_cast<uint32_t>(ib.size())), Draw()}));
	const auto& p = s.res.plan;
	bool        found = false;
	for (uint32_t i = 0; i < p.items.size(); i++) {
		if (p.items[i].kind == K::Feature) {
			found = p.items[i].va == kIb + 4ull * SetSh(0x244u, {0x77u}).size();
			uint32_t v = 0;
			Check(ShBefore(p, i, 0x244u, &v) && v == 0x77u, "in a called buffer: its SH write before the cut");
		}
	}
	Check(found && p.refuse == SF::Refuse::None, "in a called buffer: the cut at the NOP's address there");
}

void TestCondExec() {
	Scan s(true);
	// A COND_EXEC over a dispatch and the PSSR NOP: planned (or refused for a reason other than the cut), never crashes.
	const auto range = Cat({Dispatch(), Pssr()});
	const auto top   = Cat({{Pkt3(0x22, 4), static_cast<uint32_t>(kLabel), static_cast<uint32_t>(kLabel >> 32u), 0,
	                         static_cast<uint32_t>(range.size())},
	                        range, Draw()});
	s.Run(top);
	const auto& p = s.res.plan;
	Check(p.built, "in a COND_EXEC range: planned");
	Check(p.refuse == SF::Refuse::None || p.refuse == SF::Refuse::CondRange, "in a COND_EXEC range: no other refusal");
	Check(p.refuse != SF::Refuse::None || !p.Direct(4), "in a COND_EXEC range: not direct at stage 4 (the feature)");
}

void TestAcb() {
	Scan s(true, SF::Ring::Acb);
	s.Run(Cat({Dispatch(), Pssr(), Dispatch()}));
	bool feature = false;
	for (const auto& i: s.res.plan.items) {
		feature = feature || i.kind == K::Feature;
	}
	Check(feature, "compute buffer: the PSSR NOP is the feature cut, not a passthrough packet");
	Scan off(false, SF::Ring::Acb);
	off.Run(Cat({Dispatch(), Pssr(), Dispatch()}));
	bool packet = false;
	for (const auto& i: off.res.plan.items) {
		packet = packet || i.kind == K::Packet;
	}
	Check(packet, "compute buffer, off: a marker NOP's passthrough packet as before");
}

// superkeka's PassthroughLayout (8bdeda063) with our Feature cut: the PSSR NOP goes into the stream the translator walks,
// the segments around it become spans before and after it, with the SH writes the copy keeps.
void TestLayout() {
	Scan s(true);
	s.opt.keep_ctx = &NG::PassthroughKeepContext();
	s.opt.keep_sh  = &NG::PassthroughKeepSh();
	const auto head = Cat({SetSh(0x240u, {0x11u}), Dispatch()});
	const auto top  = Cat({head, Pssr(), Draw()});
	s.Run(top);
	NG::PassthroughLayout lay;
	NG::PassthroughLayout::Guest guest;
	guest.read       = [&](uint64_t va, void* dst, size_t bytes) { return s.opt.read(va, dst, bytes); };
	guest.gpu_mapped = [](uint64_t) { return true; };
	std::vector<uint32_t> stream;
	const char* why = lay.Lay(s.res.plan, 0, guest, &stream);
	Check(why == nullptr, "layout: laid out");
	Check(stream == Pssr(), "layout: the stream is the PSSR NOP alone");
	Check(lay.spans.size() == 2 && lay.spans[0].dw == 0 && lay.spans[0].va == kTop && lay.spans[0].guest_dw == head.size(),
	      "layout: the segment before it is a span before the NOP");
	Check(lay.spans.size() == 2 && lay.spans[1].dw == Pssr().size() && lay.spans[1].va == kTop + 4ull * (head.size() + Pssr().size()) &&
	          lay.spans[1].guest_dw == Draw().size(),
	      "layout: the segment after it is a span after the NOP");
	Check(lay.features == 1, "layout: one feature cut");
	bool kept = false;
	for (uint32_t i = lay.spans[0].reg_first; i < lay.spans[0].reg_first + lay.spans[0].reg_count; i++) {
		kept = kept || (lay.regs[i].space == SF::PlanReg::kSh && lay.regs[i].reg == 0x240u && lay.regs[i].value == 0x11u);
	}
	Check(kept == NG::HeadSetsSh(0x240u), "layout: USER_DATA_0 kept with the first span exactly when a head SETs it");
	guest.gpu_mapped = [](uint64_t) { return false; };
	Check(lay.Lay(s.res.plan, 0, guest, &stream) != nullptr, "layout: a segment the GPU VM does not map refuses it");
}

// Stage 4.4 (G69): the scan shadow reads what a buffer calls in place (ScanShadow::ViewFn, superkeka's guest view)
// and lays it out the same as through copies.
void TestScanShadowView() {
	const std::vector<uint32_t> ib   = Cat({SetSh(0x244u, {0x77u}), Pssr(), Draw()});
	const uint64_t              ibva = reinterpret_cast<uint64_t>(ib.data());
	const std::vector<uint32_t> top  = Cat({Draw(), Ib(ibva, static_cast<uint32_t>(ib.size())), Draw()});
	auto in_ib = [&](uint64_t a, uint64_t bytes) { return a >= ibva && a + bytes <= ibva + 4ull * ib.size(); };
	uint32_t copies = 0, views = 0;
	const NG::ScanShadow::ReadFn copy = [&](uint64_t a, void* dst, size_t bytes) -> size_t {
		copies++;
		if (!in_ib(a, bytes)) {
			return 0;
		}
		std::memcpy(dst, reinterpret_cast<const void*>(a), bytes);
		return bytes;
	};
	const NG::ScanShadow::ReadFn none = [&](uint64_t, void*, size_t) -> size_t {
		copies++;
		return 0;
	};
	const NG::ScanShadow::ViewFn view = [&](uint64_t a, uint64_t dwords) -> const uint32_t* {
		views++;
		return in_ib(a, 4ull * dwords) ? reinterpret_cast<const uint32_t*>(a) : nullptr;
	};
	const NG::ScanShadow::MappedFn mapped = [](uint64_t) { return true; };
	struct Out {
		bool                         ok = false;
		std::vector<uint32_t>        stream;
		std::vector<NG::DirectSpan>  spans;
		std::vector<NG::DirectWait>  waits;
		std::vector<NG::DirectReg>   regs;
		std::vector<NG::DirectWrite> writes;
	};
	auto run = [&](const NG::ScanShadow::ReadFn& read, const NG::ScanShadow::ViewFn& v) {
		NG::ScanShadow sh;
		Out            o;
		sh.Scan(top, false, false, read, 0, mapped, v);
		o.ok = sh.TakeLayout(reinterpret_cast<uint64_t>(top.data()), 0, &o.stream, &o.spans, &o.waits, &o.regs, &o.writes);
		return o;
	};
	copies           = 0;
	const Out by_copy = run(copy, {});
	Check(by_copy.ok && by_copy.stream == Pssr() && copies != 0, "scan view: through copies, the called buffer's PSSR cut is in the stream");
	copies = 0;
	views  = 0;
	const Out by_view = run(none, view);
	Check(by_view.ok && views != 0 && copies == 0, "scan view: in place, nothing is copied");
	bool same = by_view.stream == by_copy.stream && by_view.spans.size() == by_copy.spans.size() && by_view.regs.size() == by_copy.regs.size();
	for (size_t k = 0; same && k < by_copy.spans.size(); k++) {
		same = by_view.spans[k].va == by_copy.spans[k].va && by_view.spans[k].guest_dw == by_copy.spans[k].guest_dw &&
		       by_view.spans[k].dw == by_copy.spans[k].dw;
	}
	Check(same, "scan view: the same stream, spans and kept registers as through copies");
	const Out unread = run(none, {});
	Check(!unread.ok || unread.stream != by_copy.stream, "scan view: without view or copies the called buffer is not seen");
}

// G69 (user, "dedupe them"): the copy's kept writes, the last only. A segment keeps one write per register, the last
// (Options::kept_last); over the spans at one stream dword an SH register keeps its last write only, a context register
// one per span (PassthroughLayout::last_at_point). The copy the translator holds at the stream dword is the same.
std::vector<uint32_t> SetCtx(uint32_t off, std::initializer_list<uint32_t> values) {
	std::vector<uint32_t> v {Pkt3(0x69, 1u + static_cast<uint32_t>(values.size())), off};
	v.insert(v.end(), values);
	return v;
}
void TestKeptLast() {
	uint32_t ctx = 0;
	while (ctx < 1024 && !NG::PassthroughKeepContext()[ctx]) {
		ctx++;
	}
	Check(ctx < 1024, "kept last: a context register the passthrough keeps");
	auto writes = [](const SF::Plan& p, uint8_t space, uint32_t reg, uint32_t* last) {
		uint32_t n = 0;
		for (const SF::PlanReg& r: p.regs) {
			if (r.space == space && r.reg == reg) {
				n++;
				*last = r.value;
			}
		}
		return n;
	};
	const auto top = Cat({SetSh(0x244u, {1u}), Dispatch(), SetSh(0x244u, {2u}), Dispatch(), SetCtx(ctx, {5u}), Draw(), SetCtx(ctx, {6u}), Draw()});
	{
		Scan s(true);
		s.opt.keep_ctx = &NG::PassthroughKeepContext();
		s.Run(top);
		uint32_t v = 0;
		Check(writes(s.res.plan, SF::PlanReg::kSh, 0x244u, &v) == 2 && v == 2u, "kept last off: every SH write, in order");
	}
	{
		Scan s(true);
		s.opt.keep_ctx  = &NG::PassthroughKeepContext();
		s.opt.kept_last = true;
		s.Run(top);
		uint32_t v = 0, c = 0;
		Check(writes(s.res.plan, SF::PlanReg::kSh, 0x244u, &v) == 1 && v == 2u, "kept last: one SH write in the segment, the last value");
		Check(writes(s.res.plan, SF::PlanReg::kContext, ctx, &c) == 1 && c == 6u, "kept last: one context write in the segment, the last value");
	}
	// Spans at one stream dword: a segment, a called buffer's, the segment after the call (no cut between them).
	{
		Scan s(true);
		s.opt.keep_ctx  = &NG::PassthroughKeepContext();
		s.opt.kept_last = true;
		const auto ib   = Cat({SetSh(0x244u, {2u}), SetCtx(ctx, {7u}), Draw()});
		s.mem[kIb]      = ib;
		s.Run(Cat({SetSh(0x244u, {1u}), SetCtx(ctx, {8u}), Draw(), Ib(kIb, static_cast<uint32_t>(ib.size())), SetSh(0x244u, {3u}), Draw()}));
		NG::PassthroughLayout        lay;
		NG::PassthroughLayout::Guest guest;
		guest.read       = [&](uint64_t va, void* dst, size_t bytes) { return s.opt.read(va, dst, bytes); };
		guest.gpu_mapped = [](uint64_t) { return true; };
		std::vector<uint32_t> stream;
		Check(lay.Lay(s.res.plan, 0, guest, &stream) == nullptr && lay.spans.size() >= 2, "kept at point: laid out in spans");
		bool one_point = true;
		for (const auto& sp: lay.spans) {
			one_point = one_point && sp.dw == lay.spans[0].dw;
		}
		Check(one_point, "kept at point: the spans are at one stream dword");
		auto count = [&](uint8_t space, uint32_t reg, uint32_t* last, uint32_t* spans_with) {
			uint32_t n = 0;
			*spans_with = 0;
			for (const auto& sp: lay.spans) {
				bool in = false;
				for (uint32_t k = sp.reg_first; k < sp.reg_first + sp.reg_count; k++) {
					if (lay.regs[k].space == space && lay.regs[k].reg == reg) {
						n++;
						*last = lay.regs[k].value;
						in    = true;
					}
				}
				*spans_with += in ? 1u : 0u;
			}
			return n;
		};
		uint32_t sh_last = 0, sh_spans = 0, cx_last = 0, cx_spans = 0;
		const uint32_t sh_n = count(SF::PlanReg::kSh, 0x244u, &sh_last, &sh_spans);
		const uint32_t cx_n = count(SF::PlanReg::kContext, ctx, &cx_last, &cx_spans);
		lay.last_at_point = true;
		Check(lay.Lay(s.res.plan, 0, guest, &stream) == nullptr, "kept at point: laid out again");
		uint32_t sh_last2 = 0, sh_spans2 = 0, cx_last2 = 0, cx_spans2 = 0;
		Check(sh_n == 3 && count(SF::PlanReg::kSh, 0x244u, &sh_last2, &sh_spans2) == 1 && sh_last2 == 3u && sh_last == 3u,
		      "kept at point: the SH register once at the stream dword, its last value");
		Check(cx_n == 2 && count(SF::PlanReg::kContext, ctx, &cx_last2, &cx_spans2) == 2 && cx_spans2 == cx_spans && cx_last2 == cx_last,
		      "kept at point: the context register once per span, as before");
		bool tail = false;
		const auto& last_span = lay.spans.back();
		for (uint32_t k = last_span.reg_first; k < last_span.reg_first + last_span.reg_count; k++) {
			tail = tail || (lay.regs[k].space == SF::PlanReg::kSh && lay.regs[k].reg == 0x244u);
		}
		Check(tail, "kept at point: the SH write stays with the last span that wrote it");
	}
}


// G69 stage 5 (ours): the draws and dispatches our upscaler and frame-generation hooks act on (Options::hook_cut) are
// Feature cuts, found by the shader address and colour targets the walk tracks from the kept writes and the ring state
// (Options::hook_regs); the others run as written. Batched and one by one alike. The layout says where the stream's
// dwords come from, so the translator's hooks find a cut draw by its guest address.
void TestHookCut() {
	std::bitset<1024> sh, cx;
	sh.set(0x008u);
	sh.set(0x009u);
	sh.set(0x20Cu);
	sh.set(0x20Du);
	for (uint32_t i = 0; i < 8; i++) {
		cx.set(0x318u + 0xFu * i);
		cx.set(0x390u + i);
	}
	const std::function<uint32_t(const SF::HookQuery&)> hook = [](const SF::HookQuery& q) -> uint32_t {
		if (q.shader == 0x12345600ull || q.shader == 0xABCDEF00ull) {
			return SF::kHookCut;
		}
		return !q.dispatch && q.cb[0] == 0x500000ull ? 1u << SF::kHookDisplayShift : 0u; // CB_COLOR0 in a display buffer
	};
	const auto top = Cat({SetSh(0x008u, {0x777777u, 0u}), Draw(), SetSh(0x008u, {0x123456u, 0u}), Draw(), Draw(), SetSh(0x20Cu, {0xABCDEFu, 0u}),
	                      Dispatch(), SetSh(0x20Cu, {0x1u, 0u}), Dispatch(), SetCtx(0x318u, {0x5000u}), SetSh(0x008u, {0x777777u, 0u}), Draw(), Draw(), Pssr(), Draw()});
	auto features = [](const SF::Plan& p, std::vector<uint8_t>* ops) {
		uint32_t n = 0;
		for (const SF::PlanItem& i: p.items) {
			if (i.kind == SF::Item::Feature) {
				n++;
				ops->push_back(i.op);
			}
		}
		return n;
	};
	std::vector<SF::Item> batched_kinds;
	for (const bool one_by_one: {false, true}) {
		Scan            s(true);
		SF::HookRegs    regs;
		s.opt.keep_ctx   = &cx;
		s.opt.keep_sh    = &sh;
		s.opt.hook_cut   = &hook;
		s.opt.hook_regs  = &regs;
		s.opt.one_by_one = one_by_one;
		const SF::Plan&      p = s.Run(top);
		std::vector<uint8_t> ops;
		Check(features(p, &ops) == 6, "hook cut: the draws with the hooked PS, the hooked dispatch, the first draw into the display "
		                              "and the first after the PSSR cut are cut, with the PSSR NOP");
		Check(ops == std::vector<uint8_t>({0x2D, 0x2D, 0x15, 0x2D, 0x10, 0x2D}), "hook cut: in walk order; the second draw into the display is not cut");
		Check(regs.sh[0x008u] == 0x777777u && regs.sh[0x20Cu] == 0x1u && regs.ctx[0x318u] == 0x5000u, "hook cut: the ring state as the buffer leaves it");
		if (!one_by_one) {
			batched_kinds = s.Kinds();
		} else {
			Check(s.Kinds() == batched_kinds, "hook cut: one by one, the same plan as batched");
		}
		// The next buffer: the colour target is still the display, and the boundary the same: no cut. After a new
		// boundary (the epoch HookRegs carries, cleared as a kHookCut would) its first draw is cut.
		{
			SF::HookRegs same = regs;
			Scan         s3(true);
			s3.opt.keep_ctx  = &cx;
			s3.opt.keep_sh   = &sh;
			s3.opt.hook_cut  = &hook;
			s3.opt.hook_regs = &same;
			std::vector<uint8_t> ops3;
			Check(features(s3.Run(Draw()), &ops3) == 0, "hook cut: the same boundary's next buffer cuts no second draw into the display");
		}
		regs.disp_n = 0;
		Scan s2(true);
		s2.opt.keep_ctx  = &cx;
		s2.opt.keep_sh   = &sh;
		s2.opt.hook_cut  = &hook;
		s2.opt.hook_regs = &regs;
		std::vector<uint8_t> ops2;
		Check(features(s2.Run(Draw()), &ops2) == 1, "hook cut: the ring state carries into the next buffer");
		// The layout: the cuts in the stream, each with its guest address.
		NG::PassthroughLayout        lay;
		NG::PassthroughLayout::Guest guest;
		guest.read       = [&](uint64_t va, void* dst, size_t bytes) { return s.opt.read(va, dst, bytes); };
		guest.gpu_mapped = [](uint64_t) { return true; };
		std::vector<uint32_t> stream;
		Check(lay.Lay(p, 0, guest, &stream) == nullptr && lay.hooks == 5, "hook cut: laid out, five hook cuts in the stream");
		bool mapped = true;
		for (const SF::PlanItem& i: p.items) {
			if (i.kind != SF::Item::Feature || i.op == 0x10u) {
				continue;
			}
			bool found = false;
			for (const auto& src: lay.sources) {
				found = found || (src.va == i.va && src.len == i.dw && src.dw + src.len <= stream.size() &&
				                  std::memcmp(stream.data() + src.dw, s.mem[kTop].data() + (i.va - kTop) / 4u, 4ull * src.len) == 0);
			}
			mapped = mapped && found;
		}
		Check(mapped, "hook cut: each cut's stream dwords are mapped to its guest address");
	}
	{
		Scan s(true);
		s.opt.keep_ctx = &cx;
		s.opt.keep_sh  = &sh;
		std::vector<uint8_t> ops;
		Check(features(s.Run(top), &ops) == 1 && ops == std::vector<uint8_t>({0x10}), "hook cut off: no draw or dispatch is cut (the PSSR NOP is)");
	}
}


// G69 stage 5 (ours): kHookOnce cuts the first such draw since the last kHookCut or PSSR NOP, each kHookOnce class on
// its own; the state is the ring's (HookRegs), so a later buffer of the same boundary cuts none.
void TestHookOnce() {
	std::bitset<1024> sh, cx;
	sh.set(0x008u);
	sh.set(0x009u);
	const std::function<uint32_t(const SF::HookQuery&)> hook = [](const SF::HookQuery& q) -> uint32_t {
		return q.shader == 0x11111100ull ? SF::kHookOnce : q.shader == 0x22222200ull ? SF::kHookOnceB : q.shader == 0x33333300ull ? SF::kHookCut : 0u;
	};
	auto run = [&](SF::HookRegs& regs, const std::vector<uint32_t>& buf) {
		Scan s(true);
		s.opt.keep_ctx  = &cx;
		s.opt.keep_sh   = &sh;
		s.opt.hook_cut  = &hook;
		s.opt.hook_regs = &regs;
		std::vector<uint8_t> ops;
		for (const SF::PlanItem& i: s.Run(buf).items) {
			if (i.kind == SF::Item::Feature) {
				ops.push_back(i.op);
			}
		}
		return ops;
	};
	SF::HookRegs regs;
	const auto   a = run(regs, Cat({SetSh(0x008u, {0x111111u, 0u}), Draw(), Draw(), SetSh(0x008u, {0x222222u, 0u}), Draw(), Draw(),
	                                SetSh(0x008u, {0x111111u, 0u}), Draw()}));
	Check(a.size() == 2, "hook once: the first draw of each class is cut, the rest run as written");
	const auto b = run(regs, Cat({Draw(), SetSh(0x008u, {0x333333u, 0u}), Draw(), SetSh(0x008u, {0x111111u, 0u}), Draw(), Draw()}));
	Check(b.size() == 2, "hook once: none again in a later buffer of the same boundary; after a kHookCut the first is cut again");
	const auto c = run(regs, Cat({Pssr(), Draw(), Draw()}));
	Check(c == std::vector<uint8_t>({0x10, 0x2D}), "hook once: a PSSR NOP starts a new boundary too");
}


// G69 stage 5 (ours): a class cut at its first draw per boundary (kHookOnceC) and at its first draw into each display
// buffer, tracked apart from the plain display note (kHookDisplayHlShift): a UI draw into the display first does not
// hide the composite's draw into it.
void TestHookHl() {
	std::bitset<1024> sh, cx;
	sh.set(0x008u);
	sh.set(0x009u);
	cx.set(0x318u);
	cx.set(0x390u);
	const std::function<uint32_t(const SF::HookQuery&)> hook = [](const SF::HookQuery& q) -> uint32_t {
		const uint32_t disp = q.cb[0] == 0x500000ull ? 1u : 0u;
		if (q.shader == 0x44444400ull) {
			return SF::kHookOnceC | (disp << SF::kHookDisplayShift) | (disp << SF::kHookDisplayHlShift);
		}
		return disp << SF::kHookDisplayShift;
	};
	Scan         s(true);
	SF::HookRegs regs;
	s.opt.keep_ctx  = &cx;
	s.opt.keep_sh   = &sh;
	s.opt.hook_cut  = &hook;
	s.opt.hook_regs = &regs;
	const auto buf = Cat({SetCtx(0x318u, {0x6000u}), SetSh(0x008u, {0x444444u, 0u}), Draw(), Draw(), SetCtx(0x318u, {0x5000u}),
	                      SetSh(0x008u, {0x555555u, 0u}), Draw(), Draw(), SetSh(0x008u, {0x444444u, 0u}), Draw(), Draw()});
	std::vector<uint32_t> at;
	uint32_t              n = 0;
	for (const SF::PlanItem& i: s.Run(buf).items) {
		if (i.op == 0x2D) {
			at.push_back(i.kind == SF::Item::Feature ? 1u : 0u);
		}
		n += i.kind == SF::Item::Feature ? 1u : 0u;
	}
	Check(n == 3, "hook hl: three cuts: the class's first draw, the first UI draw into the display, the class's first into it");
	(void)at;
}

// (ours) Options::watch (KYTY_FRAME_LEDGER): every draw into a display buffer is told once, with the targets the CP has there: a push, pop and
// clear of the context followed, slots without a format or masked off left out, two runs of one IB told apart. Of the draws that run as written
// one behind the other the first is told alone. Draws elsewhere are not told, and where they go is asked only when a target changed. The plan is
// the same as without it.
void TestWatch() {
	constexpr uint32_t kFormat = 9u << 2u; // CB_COLOR0_INFO.FORMAT
	const auto state  = [](uint32_t command) { return std::vector<uint32_t> {Pkt3(0x12, 1), command}; };
	const auto target = [&](uint32_t base) { return Cat({SetCtx(0x318u, {base}), SetCtx(0x31Cu, {kFormat})}); };
	const auto two    = std::vector<uint32_t> {Pkt3(0x35, 4), 3, 0, 3, 0}; // DRAW_INDEX_OFFSET_2, which no batch takes
	const auto ib     = Cat({Draw(), SetSh(0x240u, {1u})});
	const auto table  = std::vector<uint32_t> {0x31Cu, kFormat, 0x318u, 0x7000u, 0x08Eu, 0xfu, 0xffffffffu, 0u};
	const auto call   = Ib(kIb, static_cast<uint32_t>(ib.size()));
	const auto top    = Cat({target(0x5000u), Draw(), Draw(), state(1), target(0x6000u), Draw(), state(2), Draw(), // the pushed target again
	                         SetCtx(0x08Eu, {0u}), Draw(), SetCtx(0x08Eu, {0xfu}), two,                             // masked off, and on
	                         call, call, state(3), Draw(), {Pkt3(0x9F, 4), static_cast<uint32_t>(kLabel), static_cast<uint32_t>(kLabel >> 32u), 0x80000000u, 4u},
	                         Draw(), state(2), Draw(), SetCtx(0x31Cu, {0u}), Draw()});
	const std::vector<uint64_t> want {0x500000u, 0x500000u, 0x500000u, 0x500000u, 0x500000u, 0x500000u, 0x700000u, 0x500000u}; // (0x600000 is none)
	constexpr uint32_t          kAsked = 8; // the first draw; the push, its new target, the pop; push and clear, the table, the pop; no format
	const std::function<uint32_t(const SF::HookQuery&)> hook = [](const SF::HookQuery& q) -> uint32_t { return q.op == 0x2Du ? SF::kHookCut : 0u; };
	const std::bitset<1024>                             none;
	for (int way = 0; way < 4; way++) { // batched or one by one, the draws in the segments or cut by a hook
		const auto scan = [&](SF::TargetWatch* watch, SF::HookRegs* regs) {
			auto s = std::make_unique<Scan>(true);
			s->mem[kIb]       = ib;
			s->mem[kLabel]    = table;
			s->opt.keep_ctx   = &none;
			s->opt.one_by_one = (way & 1) != 0;
			s->opt.watch      = watch;
			s->opt.view       = [m = &s->mem](uint64_t va, uint64_t dwords) -> const uint32_t* {
                const auto it = m->find(va);
                return it != m->end() && dwords <= it->second.size() ? it->second.data() : nullptr;
			};
			if ((way & 2) != 0) {
				s->opt.hook_cut  = &hook;
				s->opt.hook_regs = regs;
			}
			s->Run(top);
			return s;
		};
		std::vector<uint64_t> seen, at;
		std::vector<uint32_t> runs;
		SF::TargetWatch       watch;
		uint32_t              asked = 0;
		watch.display = [&](const uint64_t(&targets)[8]) {
			asked++;
			return targets[0] == 0x500000u || targets[0] == 0x700000u ? 1u : 0u;
		};
		watch.draw = [&](uint64_t va, uint32_t run, const uint64_t(&targets)[8]) {
			seen.push_back(targets[0]);
			at.push_back(va);
			runs.push_back(run);
		};
		watch.Begin(0x500000u, 0x800000u);
		SF::HookRegs a, b;
		const auto   with = scan(&watch, &a), without = scan(nullptr, &b);
		std::vector<uint64_t> expect = want;
		if (way == 0) expect.erase(expect.begin()); // (the first two draws are one stretch; one by one, or cut, each is told)
		Check(seen == expect, "watch: each draw once, with its target");
		const size_t ibs = way == 0 ? 3 : 4;
		Check(at[ibs] == at[ibs + 1] && runs[ibs] != runs[ibs + 1] && runs[0] == runs[1], "watch: two runs of one IB");
		Check(asked <= kAsked && asked >= 5, "watch: asked where a target changed, not at each draw");
		const SF::Plan &p = with->res.plan, &q = without->res.plan;
		Check(p.refuse == SF::Refuse::None && p.items.size() == q.items.size() && p.regs.size() == q.regs.size(), "watch: the same plan");
		bool same = p.items.size() == q.items.size() && p.regs.size() == q.regs.size();
		for (size_t i = 0; same && i < p.items.size(); i++) {
			same = p.items[i].kind == q.items[i].kind && p.items[i].va == q.items[i].va && p.items[i].dw == q.items[i].dw;
		}
		for (size_t i = 0; same && i < p.regs.size(); i++) {
			same = p.regs[i].item == q.regs[i].item && p.regs[i].reg == q.regs[i].reg && p.regs[i].value == q.regs[i].value;
		}
		Check(same, "watch: the same cuts and kept registers");
	}
	{ // Long runs of draws elsewhere, taken many at a time, with the target and the mask changed in between: none into the display is missed.
		std::vector<uint32_t> buf = target(0x9000u);
		size_t                want = 0;
		for (uint32_t i = 0; i < 40; i++) {
			for (uint32_t k = 0; k < 1u + 7u * i % 50u; k++) buf = Cat({buf, SetCtx(0x08Eu, {k % 2u != 0 ? 0xfu : 0xffu}), Draw()});
			buf = Cat({buf, SetCtx(0x08Eu, {i % 3u == 0 ? 0u : 0xfu}), target(0x5000u), Draw(), Draw(), target(0x9000u)});
			want += i % 3u == 0 ? 0 : 1; // (behind each other, and of these the first; none when its mask is off)
		}
		for (const bool one_by_one: {false, true}) {
			std::vector<uint64_t> at;
			SF::TargetWatch       watch;
			watch.display = [](const uint64_t(&targets)[8]) { return targets[0] == 0x500000u ? 1u : 0u; };
			watch.draw    = [&](uint64_t va, uint32_t, const uint64_t(&)[8]) { at.push_back(va); };
			watch.Begin(0x500000u, 0x800000u);
			const std::bitset<1024> none;
			Scan                    s(true);
			s.opt.keep_ctx   = &none;
			s.opt.watch      = &watch;
			s.opt.one_by_one = one_by_one;
			s.Run(buf);
			Check(at.size() == (one_by_one ? 2 * want : want), "watch: no draw into the display is missed among many elsewhere");
		}
	}
	{ // The CP's own writes into the range, with their place: inside a stretch as well, by their whole length, and none that lies beside it.
		const auto dma = [](uint32_t to, uint32_t bytes, uint32_t dst = 0) { return std::vector<uint32_t> {Pkt3(0x50, 6), (1u << 31u) | (dst << 20u), 0x100000u, 0, to, 0, bytes}; };
		const auto wr  = [](uint32_t to, uint32_t dst = 5) { return std::vector<uint32_t> {Pkt3(0x37, 5), dst << 8u, to, 0, 1, 2}; };
		struct Copied {
			uint64_t lo, hi;
			bool     operator==(const Copied&) const = default;
		};
		const auto buf = Cat({dma(0x100000u, 64), Draw(), dma(0x400000u, 0x2000000u), dma(0x4fff00u, 0x100u), dma(0x500000u, 64, 1), wr(0x7ffffcu), wr(0x800000u),
		                      wr(0x500000u, 0), dma(0x600000u, 64, 3)});
		for (const bool one_by_one: {false, true}) {
			std::vector<Copied>   seen;
			std::vector<uint64_t> at;
			SF::TargetWatch       watch;
			watch.display = [](const uint64_t(&)[8]) { return 0u; };
			watch.draw    = [](uint64_t, uint32_t, const uint64_t(&)[8]) {};
			watch.copy    = [&](uint64_t va, uint32_t, uint64_t lo, uint64_t hi) { seen.push_back({lo, hi}), at.push_back(va); };
			watch.Begin(0x500000u, 0x800000u);
			const std::bitset<1024> none;
			Scan                    s(true);
			s.opt.keep_ctx   = &none;
			s.opt.watch      = &watch;
			s.opt.one_by_one = one_by_one;
			s.Run(buf);
			Check(seen == std::vector<Copied> {{0x400000u, 0x2400000u}, {0x7ffffcu, 0x800004u}, {0x600000u, 0x600040u}}, "watch: the CP's writes into the display");
			Check(at.size() == 3 && at[0] == kTop + 4ull * (7 + Draw().size()), "watch: where they are");
		}
	}
	{ // The scan is given up in the middle of a buffer: the targets from before it are not taken for the ones after it.
		uint32_t        draws = 0;
		SF::TargetWatch watch;
		watch.display = [](const uint64_t(&)[8]) { return 1u; };
		watch.draw    = [&](uint64_t, uint32_t, const uint64_t(&)[8]) { draws++; };
		watch.Begin(0x500000u, 0x800000u);
		const auto run = [&](const std::vector<uint32_t>& buf) {
			Scan s(true);
			s.opt.watch = &watch;
			s.Run(buf);
			return std::exchange(draws, 0u);
		};
		Check(run(Cat({target(0x5000u), Draw(), state(1)})) == 1 && run(Draw()) == 1, "watch: a target lasts from buffer to buffer");
		watch.Forget();
		Check(run(Draw()) == 0 && run(Cat({state(2), Draw()})) == 0 && run(Cat({target(0x5000u), Draw()})) == 1, "watch: known again when it is set again");
	}
	{ // A buffer cut at a stop: what follows is the next job's, told when that is walked.
		uint32_t        draws = 0;
		SF::TargetWatch watch;
		watch.display = [](const uint64_t(&)[8]) { return 1u; };
		watch.draw    = [&](uint64_t, uint32_t, const uint64_t(&)[8]) { draws++; };
		watch.Begin(0x500000u, 0x800000u);
		Scan s(true);
		s.opt.watch   = &watch;
		s.opt.stop_va = kTop + 4ull * Cat({target(0x5000u), Draw()}).size();
		s.Run(Cat({target(0x5000u), Draw(), {Pkt3(0x59, 1), 0x80000000u}, Draw()}));
		Check(draws == 1, "watch: not past a stop");
	}
}

} // namespace

// G69 stage 5 (ours): a compute buffer's dispatches are asked too (the ACB passthrough): a hooked one is a Feature cut,
// the others run as written, a TUNNEL dispatch the hook leaves is still not as written.
void TestHookAcb() {
	std::bitset<1024> all;
	all.set();
	const std::function<uint32_t(const SF::HookQuery&)> hook = [](const SF::HookQuery& q) -> uint32_t {
		return q.dispatch && q.shader == 0xABCDEF00ull ? SF::kHookCut : 0u;
	};
	const std::vector<uint32_t> tunnel {Pkt3(0x15, 4), 1, 1, 1, 1u | (1u << 13u)};
	const auto top = Cat({SetSh(0x20Cu, {0xABCDEFu, 0u}), Dispatch(), SetSh(0x20Cu, {0x1u, 0u}), Dispatch(), tunnel});
	auto count = [&](bool with_hook, uint32_t* features, uint32_t* others) {
		Scan         s(true, SF::Ring::Acb);
		SF::HookRegs regs;
		s.opt.keep_sh = &all;
		if (with_hook) {
			s.opt.hook_cut  = &hook;
			s.opt.hook_regs = &regs;
		}
		*features = *others = 0;
		for (const SF::PlanItem& i: s.Run(top).items) {
			if (i.kind == SF::Item::Feature) {
				(*features)++;
			} else if (i.kind != SF::Item::Segment) {
				(*others)++;
			}
		}
	};
	uint32_t f = 0, o = 0, f0 = 0, o0 = 0;
	count(true, &f, &o);
	count(false, &f0, &o0);
	Check(f == 1, "compute hook: the hooked dispatch is a Feature cut");
	Check(f0 == 0 && o == o0, "compute hook: without the hook nothing is a Feature; the TUNNEL dispatch is cut as before either way");
}

// G69 stage 5a (ours): an observing hook (the depth-target note) sees each draw whose depth target changed, though it
// names nothing: the draw-signature skip keeps the depth registers.
void TestHookObserveDepth() {
	std::bitset<1024> sh, cx;
	sh.set(0x008u);
	sh.set(0x009u);
	for (const uint32_t off: {0x007u, 0x010u, 0x014u, 0x01Cu, 0x200u}) {
		cx.set(off);
	}
	std::vector<uint32_t> seen;
	const std::function<uint32_t(const SF::HookQuery&)> hook = [&seen](const SF::HookQuery& q) -> uint32_t {
		if (!q.dispatch && q.regs != nullptr) {
			seen.push_back(q.regs->ctx[0x014u]);
		}
		return 0u;
	};
	Scan         s(true);
	SF::HookRegs regs;
	s.opt.keep_ctx  = &cx;
	s.opt.keep_sh   = &sh;
	s.opt.hook_cut  = &hook;
	s.opt.hook_regs = &regs;
	const auto& p = s.Run(Cat({SetSh(0x008u, {0x777777u, 0u}), SetCtx(0x014u, {0xA000u}), Draw(), Draw(), SetCtx(0x014u, {0xB000u}), Draw(), Draw()}));
	bool cut = false;
	for (const SF::PlanItem& i: p.items) {
		cut = cut || i.kind == SF::Item::Feature;
	}
	Check(!cut, "observe: no cut");
	Check(seen.size() == 2 && seen[0] == 0xA000u && seen[1] == 0xB000u,
	      "observe: asked at the first draw on each depth target (same PS and targets otherwise skipped)");
}

int main() {
	TestLayout();
	TestOff();
	TestCut();
	TestTwoAndOtherNops();
	TestInCalledBuffer();
	TestCondExec();
	TestAcb();
	TestScanShadowView();
	TestKeptLast();
	TestHookCut();
	TestHookOnce();
	TestHookHl();
	TestWatch();
	TestHookAcb();
	TestHookObserveDepth();
	if (g_failures != 0) {
		std::fprintf(stderr, "NativeScanFeatureCutTests: %d of %d checks failed\n", g_failures, g_checks);
		return 1;
	}
	std::printf("NativeScanFeatureCutTests: %d checks passed\n", g_checks);
	return 0;
}
