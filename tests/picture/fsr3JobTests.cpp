// A job of a game's own FSR 3 in guest memory (adapters/fsr3Job.h): which one counts, and what it binds.
#include "graphics/picture/adapters/fsr3Job.h"

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "picture/check.h"

namespace {
using namespace Picture;
using Adapters::Fsr3::Job;

// The memory of a game whose executor has a job on its stack (this process's own: guest reads take it).
struct Game {
	std::vector<uint8_t> stack = std::vector<uint8_t>(0x1000), job = std::vector<uint8_t>(0xa000), pipeline = std::vector<uint8_t>(0x20), cache = std::vector<uint8_t>(0x20),
	                     header = std::vector<uint8_t>(0x20), backend = std::vector<uint8_t>(0x40), table = std::vector<uint8_t>(0x1000);
	uint64_t         host[1] {};
	Facts::Fsr3Calls calls;

	static uint64_t Of(const std::vector<uint8_t>& v) { return reinterpret_cast<uint64_t>(v.data()); }
	template <class T>
	static void Put(std::vector<uint8_t>& at, size_t offset, T v) {
		std::memcpy(at.data() + offset, &v, sizeof(v));
	}
	uint64_t Frame() const { return Of(stack) + 0x800; }

	Game() {
		calls.job_slot = -0x40, calls.backend_slot = -0x48, calls.description_slot = -0x100, calls.dispatcher_return = 0x401000;
		calls.header_first = Of(header), calls.header_last = Of(header), calls.header_magic = 0x34333231;
		host[0] = Frame();
		Put(stack, 0x800, Of(stack) + 0xc00); // the dispatcher's frame
		Put<uint64_t>(stack, 0x808, 0x401000);
		Put(stack, 0x7c0, Of(job));
		Put(stack, 0x7b8, Of(backend));
		Put<uint64_t>(stack, 0xb00, 0x123456789000);
		Put<uint32_t>(job, 0, 2);
		Put(job, 0xa0, Of(pipeline));
		Put<uint32_t>(pipeline, 0, 17);
		Put<uint32_t>(pipeline, 4, 5);
		Put(pipeline, 8, Of(cache));
		Put(cache, 8, Of(header));
		Put<uint32_t>(header, 0, 0x34333231);
		Put<uint64_t>(header, 16, 0xabcd00);
		Put(backend, 0x30, Of(table));
	}
	void Bind(bool written, unsigned i, const std::string& name, int32_t index) {
		for (size_t c = 0; c < name.size(); c++) Put<uint16_t>(job, (written ? 0xcc : 0x23cc) + i * 0x8c + 12 + 2 * c, static_cast<uint8_t>(name[c]));
		Put(job, written ? 0x9408 + i * 8 : 0x8f04 + i * 4, index);
		Put<uint32_t>(job, written ? 0xa8 : 0xac, i + 1);
	}
	Job Now() { return {reinterpret_cast<uint64_t>(host), calls}; }
};
bool All(const std::string&) { return true; }
} // namespace

PICTURE_TEST(Fsr3JobOfTheDispatcher) {
	Game    m;
	const Job job = m.Now();
	CHECK(job.OfUpscaler() && job.Known() && job.Pass() == 5);
	CHECK(job.Description() == 0x123456789000 && job.Shader() == 0xabcd00);
	CHECK(job.Images(All)->empty());

	Game other;
	other.calls.dispatcher_return = 0x401004; // called from elsewhere
	CHECK(other.Now().OfUpscaler() && !other.Now().Known());
	Game effect;
	Game::Put<uint32_t>(effect.pipeline, 0, 16);
	CHECK(!effect.Now().OfUpscaler() && !effect.Now().Known());
	Game no_dispatch;
	Game::Put<uint32_t>(no_dispatch.job, 0, 1);
	CHECK(!no_dispatch.Now().OfUpscaler());
	Game shader;
	Game::Put<uint32_t>(shader.header, 0, 0);
	CHECK(!shader.Now().Known());
	shader.calls.header_first++, shader.calls.header_magic = 0;
	CHECK(!shader.Now().Known());
	Game nothing; // no memory there
	nothing.host[0] = 0;
	CHECK(!nothing.Now().OfUpscaler() && !nothing.Now().Known());
}

PICTURE_TEST(Fsr3JobImages) {
	Game m;
	m.Bind(false, 0, "r_input_depth", 3);
	m.Bind(false, 1, "r_reactive_mask", 7);
	m.Bind(true, 0, "rw_upscaled_output", 1);
	m.Bind(true, 1, "rw_dilated_depth", -1);
	m.Bind(true, 2, std::string(64, 'x'), 65536);
	for (uint32_t w = 0; w < 21; w++) {
		Game::Put(m.table, 3 * 0x54 + 4 * w, 0x300 + w);
		Game::Put(m.table, 1 * 0x54 + 4 * w, 0x100 + w);
	}
	const auto images = m.Now().Images(All);
	CHECK(images && images->size() == 5);
	const auto& depth = images->at(0);
	CHECK(depth.name == "r_input_depth" && !depth.written && depth.index == 3 && depth.known && depth.words[20] == 0x314 && depth.Image().fields[7] == 0x307);
	CHECK(images->at(1).name == "r_reactive_mask" && images->at(1).index == 7);
	const auto& output = images->at(2);
	CHECK(output.name == "rw_upscaled_output" && output.written && output.known && output.words[0] == 0x100);
	CHECK(!images->at(3).known && images->at(3).index == -1);
	CHECK(images->at(4).name.size() == 64 && !images->at(4).known);

	const auto some = m.Now().Images([](const std::string& name) { return name == "r_input_depth"; }); // the others' names alone
	CHECK(some->at(0).known && !some->at(1).known && !some->at(2).known && some->at(2).name == "rw_upscaled_output");

	Game::Put<uint32_t>(m.job, 0xa8, 65);
	CHECK(!m.Now().Images(All));
}
