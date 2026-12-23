#include "generators/makoWorld.h"

#include "common/assert.h"
#include "graphics/host_gpu/renderer/commandScheduler.h"
#include "graphics/host_gpu/renderer/render.h"
#include "graphics/native_gpu/nativeUpscaler.h"
#include "picture/check.h"

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <vector>

#include <fcntl.h>
#include <stdlib.h>
#include <unistd.h>

namespace {
GeneratorTests::MakoWorld* g_world    = nullptr; // (what the runtime asks is plain functions)
uint64_t                   g_boundary = 0, g_tick = 0, g_done = 0;
int                        g_held = 0; // guide sets taken and not given back

void WriteWords(const std::string& path, const std::vector<uint32_t>& words, const std::string& before = {}) {
	FILE* f = std::fopen(path.c_str(), "wb");
	CHECK(f != nullptr);
	std::fwrite(before.data(), 1, before.size(), f);
	std::fwrite(words.data(), 4, words.size(), f);
	std::fclose(f);
}
} // namespace

namespace GeneratorTests {

std::string MakoWorld::Folder() {
	struct Made { // (gone with the test program)
		std::string path;
		~Made() { std::filesystem::remove_all(path); }
	};
	static const Made folder {[] {
		char name[] = "/tmp/kyty-generator-tests-XXXXXX";
		CHECK(mkdtemp(name) != nullptr);
		const std::string dir = name;
		// One storage image (rgba8), which is all the loader looks at.
		WriteWords(dir + "/transport.spv", {0x07230203, 0x10500, 0, 9, 0, (9u << 16u) | 25u, 1, 2, 1, 0, 0, 0, 2, 4, (1u << 16u) | 253u});
		std::vector<uint32_t> weights;
		const auto            tensor = [&](const char* text, uint32_t in, uint32_t out) { // 9 letters do not fill words: written as bytes below
			std::string bytes(16 + 4 + std::strlen(text), '\0');
			const uint32_t head[] = {static_cast<uint32_t>(std::strlen(text))}, shape[] = {in, out, 0, 0};
			std::memcpy(bytes.data(), head, 4);
			std::memcpy(bytes.data() + 4, text, std::strlen(text));
			std::memcpy(bytes.data() + 4 + std::strlen(text), shape, 16);
			return bytes + std::string((in * out + out) * 4u, '\0');
		};
		const uint32_t count = 2;
		std::string    file  = std::string("MFGTVQ\1\0", 8) + std::string(reinterpret_cast<const char*>(&count), 4);
		WriteWords(dir + "/weights.bin", {}, file + tensor("mixture.0", 22, 8) + tensor("mixture.2", 8, 3));
		return dir;
	}()};
	return folder.path;
}

MakoWorld::MakoWorld(Mako::RuntimeSettings settings, bool title_hudless, long fail_at) {
	CHECK(g_world == nullptr);
	g_world = this;
	has_way = title_hudless;
	g_held = 0, g_tick = 0, g_done = 0, g_boundary = 100;
	FakeVulkan::Restart(fail_at);
	FakeVulkan::Prepare(m_graphics);
	settings.model_dir = Folder();
	// (Only asked whether a submission is done, below: there is nothing of it to make.)
	alignas(Libs::Graphics::CommandScheduler) static std::byte scheduler[sizeof(Libs::Graphics::CommandScheduler)];
	m_generator = Mako::MakeRuntime(m_graphics, reinterpret_cast<Libs::Graphics::CommandScheduler&>(scheduler), std::move(settings));
}

MakoWorld::~MakoWorld() {
	m_generator.reset();
	CHECK(g_held == 0);
	g_world = nullptr;
}

void MakoWorld::Pause() {
	m_generator->Reset();
}

Mako::FrameRef MakoWorld::Frame() {
	Mako::FrameRef f;
	f.image  = FakeVulkan::PresenterImage(size, format, vk::ImageLayout::eGeneral);
	f.view   = reinterpret_cast<VkImageView>(0x55);
	f.extent = size;
	f.format = format;
	f.hdr    = format == vk::Format::eA2B10G10R10UnormPack32;
	f.guides = g_boundary;
	return f;
}

bool MakoWorld::Fixed() {
	const vk::CommandBuffer    command(reinterpret_cast<VkCommandBuffer>(0x77));
	Libs::Graphics::SubmitInfo submit;
	g_boundary++;
	const bool recorded = m_generator->RecordInput(command, Frame(), &submit);
	m_generator->Submitted(++g_tick);
	if (!recorded || !m_generator->Schedule()) return false;
	m_generator->RecordOutput(command, Frame(), &submit);
	m_generator->Submitted(++g_tick);
	return true;
}

bool MakoWorld::Dynamic(float phase) {
	const vk::CommandBuffer         command(reinterpret_cast<VkCommandBuffer>(0x78));
	Picture::FrameGen::GuideFrame f;
	g_boundary++;
	const bool guided = m_generator->TakeGuides(&f, g_boundary);
	const bool ready  = m_generator->RecordInputDynamic(command, Frame(), guided ? &f : nullptr) && m_generator->Schedule();
	if (ready) m_generator->RecordOutputAt(command, Frame(), phase);
	m_generator->Submitted(++g_tick);
	return ready;
}

} // namespace GeneratorTests

// ---- What the runtime calls of the emulator
namespace Libs::Graphics {
bool CommandScheduler::IsFree(uint64_t tick) {
	return tick <= std::max(g_done, g_tick > 2 ? g_tick - 2 : 0); // (the GPU is two submissions behind)
}
void CommandScheduler::Wait(uint64_t tick) {
	CHECK(tick <= g_tick); // else it would wait for ever
	g_done = std::max(g_done, tick);
}
} // namespace Libs::Graphics

namespace Common {
void DbgExitHandler(char const*, int, std::string_view) {
	std::abort();
}
void DbgExitIfHandler(char const*, char const*, int) {
	std::abort();
}
} // namespace Common

namespace NativeUpscaler {
bool FgHasHudless() {
	return g_world->has_way;
}
uint32_t FgDepthFlags() {
	return 1;
}
int FgBufferFd(uint64_t* size, uint64_t* generation) {
	*size       = 64u << 20u;
	*generation = 1;
	return ::open("/dev/null", O_RDONLY | O_CLOEXEC);
}
bool FgTake(uint64_t after, FgFrame* out, uint64_t /*want*/) {
	if (!g_world->has_guides || g_boundary <= after) return false;
	const auto [w, h] = g_world->guides;
	*out              = {};
	out->seq          = g_boundary;
	out->set          = static_cast<int>(g_boundary % 6);
	out->depth        = {4096, w, h, w};
	out->motion       = {8192, w, h, w};
	out->mv_scale[0] = out->mv_scale[1] = 1.0f;
	out->hudless                        = {1u << 20u, g_world->size.width, g_world->size.height, g_world->size.width};
	out->hudless_ok                     = g_world->has_way && g_world->hud_free;
	g_held++;
	return true;
}
void FgRelease(int /*set*/) {
	g_held--;
}
} // namespace NativeUpscaler
