// sk-native-poc: the first feature cut (ours) in superkeka's safe-forms scan (graphics/native_gpu/nativeSafeForms.h):
// with Options::kyty_features a PSSR NOP (Kyty's NOP type R_PSSR) becomes an Item::Feature cut, and the SH registers the
// PSSR route's boundary sets back (kScanFeatSh, via Options::keep_sh) are recorded with their segment. Synthetic PM4,
// CPU only.

#include "graphics/guest_gpu/pm4.h"
#include "graphics/native_gpu/nativePassthrough.h"
#include "graphics/native_gpu/nativeSafeForms.h"
#include "graphics/native_gpu/nativeScanFeatures.h"

#include <bitset>
#include <cstdio>
#include <cstring>
#include <map>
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

} // namespace

int main() {
	TestLayout();
	TestOff();
	TestCut();
	TestTwoAndOtherNops();
	TestInCalledBuffer();
	TestCondExec();
	TestAcb();
	if (g_failures != 0) {
		std::fprintf(stderr, "NativeScanFeatureCutTests: %d of %d checks failed\n", g_failures, g_checks);
		return 1;
	}
	std::printf("NativeScanFeatureCutTests: %d checks passed\n", g_checks);
	return 0;
}
