#include "graphics/picture/gpu/emit.h"

#if defined(__linux__)
#include <bit>

namespace Picture::Gpu {
namespace {
// Packets, and shader registers by their dword offset from 0x2c00.
constexpr uint32_t kSetShReg = 0x76, kDispatchDirect = 0x15, kCondExec = 0x22, kEventWrite = 0x46, kAcquireMem = 0x58;
constexpr uint32_t kStart = 0x204, kPgmLo = 0x20C, kPgmRsrc1 = 0x212, kPgmRsrc3 = 0x228, kUserData0 = 0x240;
constexpr uint32_t kPixelUserData0 = 0x00C;

constexpr uint32_t Lo(uint64_t v) {
	return static_cast<uint32_t>(v);
}
constexpr uint32_t Hi(uint64_t v) {
	return static_cast<uint32_t>(v >> 32u);
}

void SetSh(Words& out, uint32_t reg, std::initializer_list<uint32_t> values) {
	out.push_back(Pkt3(kSetShReg, 1u + static_cast<uint32_t>(values.size()), true));
	out.push_back(reg);
	out.insert(out.end(), values.begin(), values.end());
}
} // namespace

void Dispatch(Words& out, const ControlPage& page, const Job& job) {
	const Program& program = Get(job.program);
	const uint64_t code    = page.Code(job.program) >> 8u;
	const uint32_t rsrc1   = (program.vgprs / 4u - 1u) | (0xc0u << 12u) | (1u << 21u) | (1u << 30u); // VGPRs (wave64), denormals, DX10_CLAMP, MEM_ORDERED
	const uint32_t rsrc2   = (program.user_sgprs << 1u) | (1u << 7u) | (1u << 8u);                  // user SGPRs, TGID_X, TGID_Y
	SetSh(out, kPgmLo, {Lo(code), Hi(code)});
	SetSh(out, kPgmRsrc1, {rsrc1, rsrc2});
	SetSh(out, kPgmRsrc3, {0u});
	SetSh(out, kStart, {0u, 0u, 0u, 64u, 1u, 1u}); // first group (3), threads a group (3)
	if (program.user_sgprs == 6) {
		SetSh(out, kUserData0, {Lo(job.table_va), Hi(job.table_va), job.w, job.h, job.s4, job.s5});
	} else {
		SetSh(out, kUserData0, {Lo(job.table_va), Hi(job.table_va), job.w, job.h, job.s4});
	}
	out.push_back(Pkt3(kDispatchDirect, 4, job.compute_ring));
	out.push_back((job.w + 7u) / 8u);
	out.push_back((job.h + 7u) / 8u);
	out.push_back(1u);
	out.push_back(1u | (1u << 2u) | (1u << 6u)); // COMPUTE_SHADER_EN, FORCE_START_AT_000, ORDER_MODE
}

void SetPixelUserData(Words& out, uint32_t first, std::span<const uint32_t> values) {
	out.push_back(Pkt3(kSetShReg, 1u + static_cast<uint32_t>(values.size()), false));
	out.push_back(kPixelUserData0 + first);
	out.insert(out.end(), values.begin(), values.end());
}

void RunIf(Words& out, uint64_t flag_va, const Words& work, bool compute_ring) {
	out.insert(out.end(), {Pkt3(kCondExec, 4, compute_ring), Lo(flag_va), Hi(flag_va), 0u, static_cast<uint32_t>(work.size())});
	out.insert(out.end(), work.begin(), work.end());
}

void WaitForWrites(Words& out, bool compute_ring) {
	out.insert(out.end(), {Pkt3(kEventWrite, 1, compute_ring), 7u | (4u << 8u)}); // CS_PARTIAL_FLUSH
	// GCR_CNTL: GLM and GL2 written back and invalidated, GLV and GL1 invalidated, as in the translator's own barrier. The whole address range.
	constexpr uint32_t kCaches = (1u << 4u) | (1u << 5u) | (1u << 8u) | (1u << 9u) | (1u << 14u) | (1u << 15u);
	out.insert(out.end(), {Pkt3(kAcquireMem, 7, compute_ring), 0u, 0xffffffffu, 0x00ffffffu, 0u, 0u, 0xau, kCaches});
}

ProgramId CopyFor(uint32_t format) {
	// By channels: the hardware converts each side's encoding. 11_11_10 (36) holds three.
	return format == 71 || format == 36 ? ProgramId::Copy4 : format == 29 ? ProgramId::Copy2 : ProgramId::Copy1;
}

void WriteImages(volatile uint32_t* table, std::initializer_list<const Texture*> images) {
	for (const Texture* image: images) {
		for (const uint32_t word: image->fields) *table++ = word;
	}
}

void WriteImageAndPlane(volatile uint32_t* table, const Texture& image, const LinearPlane& plane, uint64_t plane_va) {
	WriteImages(table, {&image});
	const auto words = BufferWords(plane_va, plane);
	for (unsigned i = 0; i < 4; i++) table[8 + i] = words[i];
	for (unsigned i = 12; i < 16; i++) table[i] = 0; // (the entry's unused end)
}

void WriteScale(volatile uint32_t* table, const Texture& from, Size from_used, Shift shift, const Texture& to, Size to_used) {
	namespace Prospero = Libs::Graphics::Prospero;
	WriteImages(table, {&from, &to});
	// The sampler: bilinear, clamped to the edge, level 0 only.
	const auto clamp  = static_cast<uint32_t>(Prospero::SamplerClampMode::kClampLastTexel);
	const auto linear = static_cast<uint32_t>(Prospero::SamplerFilter::kBilinear);
	table[16]         = clamp | (clamp << 3u) | (clamp << 6u);
	table[17]         = 0u;
	table[18]         = (linear << 20u) | (linear << 22u);
	table[19]         = 0u;
	// Output pixels to input pixels, input pixels to the image's 0..1, and the last input pixel that may be read.
	table[20] = std::bit_cast<uint32_t>(static_cast<float>(from_used.w) / static_cast<float>(to_used.w));
	table[21] = std::bit_cast<uint32_t>(static_cast<float>(from_used.h) / static_cast<float>(to_used.h));
	table[22] = std::bit_cast<uint32_t>(1.0f / static_cast<float>(from.Width5() + 1u));
	table[23] = std::bit_cast<uint32_t>(1.0f / static_cast<float>(from.Height5() + 1u));
	table[24] = from_used.w - 1u;
	table[25] = from_used.h - 1u;
	table[28] = std::bit_cast<uint32_t>(shift.x); // (26: the factor of Scale4ExposedA1)
	table[29] = std::bit_cast<uint32_t>(shift.y);
}

} // namespace Picture::Gpu
#endif
