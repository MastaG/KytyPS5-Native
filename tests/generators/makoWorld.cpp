#include "generators/makoWorld.h"

#include "common/assert.h"
#include "generators/standInProgram.h"
#include "graphics/host_gpu/renderer/commandScheduler.h"
#include "graphics/host_gpu/renderer/commandBuffer.h"
#include "picture/check.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <thread>
#include <utility>
#include <vector>

#include <fcntl.h>
#include <stdlib.h>
#include <unistd.h>

namespace {
GeneratorTests::MakoWorld* g_world = nullptr; // (what the runtime asks is plain functions)
GeneratorTests::Books      g_books;

void WriteWords(const std::string& path, const std::vector<uint32_t>& words, const std::string& before = {}) {
	FILE* f = std::fopen(path.c_str(), "wb");
	CHECK(f != nullptr);
	std::fwrite(before.data(), 1, before.size(), f);
	std::fwrite(words.data(), 4, words.size(), f);
	std::fclose(f);
}
bool Take(uint64_t after, Picture::FrameGen::GuideFrame* out, uint64_t /*wanted*/) {
	if (!g_world->has_guides || g_books.frame <= after) return false;
	const auto [w, h] = g_world->guides;
	*out              = {};
	out->seq          = g_books.frame;
	out->set          = static_cast<int>(g_books.frame % 6);
	out->depth        = {4096, w, h, w};
	out->motion       = {8192, w, h, w};
	out->mv_scale[0] = out->mv_scale[1] = 1.0f;
	const auto hudless                  = g_world->hudless.width != 0 ? g_world->hudless : g_world->size;
	out->hudless                        = {1u << 20u, hudless.width, hudless.height, hudless.width};
	out->hudless_ok                     = g_world->has_way && g_world->hud_free;
	CHECK(g_books.held.insert(out->set).second);
	return true;
}
void Release(int set) {
	CHECK(g_books.held.erase(set) == 1);
}
void AllSignalled() {
	for (int ms = 0; !FakeVulkan::AllSignalled(); ms++) {
		CHECK(ms < 5000);
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
}
int BufferFd(uint64_t* bytes, uint64_t* number) {
	if (g_books.buffer == 0) return -1;
	*bytes  = 64u << 20u;
	*number = g_books.buffer;
	return ::open("/dev/null", O_RDONLY | O_CLOEXEC);
}
} // namespace

namespace GeneratorTests {

Books& TheBooks() {
	return g_books;
}

// (Only asked whether a submission is done, below: there is nothing of it to make.)
Libs::Graphics::CommandScheduler& Scheduler() {
	alignas(Libs::Graphics::CommandScheduler) static std::byte scheduler[sizeof(Libs::Graphics::CommandScheduler)];
	return reinterpret_cast<Libs::Graphics::CommandScheduler&>(scheduler);
}

Picture::FrameGen::GuideSource Guides() {
	return {.take = Take, .release = Release, .buffer_fd = BufferFd, .depth_flags = [] { return 1u; }, .has_hudless = [] { return g_world->has_way; }};
}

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

void MakoWorld::Begin(long fail_at) {
	CHECK(g_world == nullptr);
	g_world = this;
	std::destroy_at(&g_books);
	std::construct_at(&g_books);
	FakeVulkan::Restart(fail_at);
	FakeVulkan::Prepare(m_graphics);
}

MakoWorld::MakoWorld(Mako::RuntimeSettings settings, bool title_hudless, long fail_at): has_way(title_hudless) {
	Begin(fail_at);
	settings.model_dir = Folder();
	if (settings.own_queue) FakeVulkan::HasOwnQueue(m_graphics);
	m_generator        = Mako::MakeRuntime(m_graphics, Scheduler(), m_errands, Guides(), [](Picture::FrameGen::Unfit what) { g_world->unusable.push_back(what); }, std::move(settings));
}

MakoWorld::MakoWorld(OwnProgram how, long fail_at) {
	Begin(fail_at);
	m_program = true;
	Mako::ProgramSettings settings;
	settings.host    = "stand-in";
	settings.patient = how.patient;
	m_generator   = Mako::MakeProgram(m_graphics, Scheduler(), m_errands, std::move(settings));
}

MakoWorld::MakoWorld(const Lsfg::Settings& settings, const Lsfg::Api* api, bool title_hudless, long fail_at): has_way(title_hudless) {
	Begin(fail_at);
	m_program   = true;
	m_generator = Lsfg::Make(m_graphics, Scheduler(), m_errands, Guides(), [](Picture::FrameGen::Unfit what) { g_world->unusable.push_back(what); }, settings, api);
}

MakoWorld::~MakoWorld() {
	Drop();
	StandInProgram::Leave();
	CHECK(g_books.held.empty());
	g_world = nullptr;
}

void MakoWorld::Leave() {
	m_generator.reset();
}

void MakoWorld::Turns(int n) {
	for (; n > 0; n--) {
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
		if (g_books.goes_on && FakeVulkan::AllSignalled()) g_books.done = g_books.tick.load();
		m_errands.Turn();
	}
}

void MakoWorld::Settle() {
	m_errands.Turn();
	for (int ms = 0; !Settled(); ms++) {
		CHECK(ms < 5000);
		Turns(1);
	}
}

void MakoWorld::Pause() {
	m_generator->Reset();
}

Mako::FrameRef MakoWorld::Frame(bool generated) {
	Mako::FrameRef f;
	f.image  = FakeVulkan::PresenterImage(size, format, generated ? vk::ImageLayout::eGeneral : vk::ImageLayout::eShaderReadOnlyOptimal); // (as the presenter hands them over)
	f.view   = FakeVulkan::PresenterView(f.image);
	f.extent = size;
	f.format = format;
	f.hdr    = format == vk::Format::eA2B10G10R10UnormPack32;
	f.guides = g_books.frame;
	return f;
}

// The GPU is done with it at once, but for what it, or one before it in the queue, waits for.
void MakoWorld::Submit(const Libs::Graphics::SubmitInfo& submit) {
	for (uint32_t i = 0; i < submit.num_wait_semaphores; i++) FakeVulkan::Await(submit.wait_ticks[i]);
	for (uint32_t i = 0; i < submit.num_signal_semaphores; i++) FakeVulkan::SignalInOrder(submit.signal_ticks[i]);
	m_generator->Submitted(++g_books.tick);
}

// As FixedFrameGen::FlipMako drives it. (The program gets its context with the first real frame of a size, and the next one is its first.)
bool MakoWorld::Fixed() {
	if (at_once) return Flip();
	Settle();
	const bool made = Flip();
	if (made || !m_program || m_errands.Empty()) return made;
	Settle();
	return Flip();
}

bool MakoWorld::Flip() {
	if (!m_generator->Ready()) return false;
	const vk::CommandBuffer    command(reinterpret_cast<VkCommandBuffer>(0x77));
	Libs::Graphics::SubmitInfo input, output;
	g_books.frame++;
	m_generator->SetHudMoves(Picture::FrameGen::Hud::WishFor(hud_moves, hud_skip));
	const bool recorded = m_generator->RecordInput(command, Frame(), &input);
	Submit(input);
	if (after_input) std::exchange(after_input, nullptr)();
	if (!recorded || !m_generator->Schedule()) return false;
	m_generator->RecordOutput(command, Frame(true), &output);
	Submit(output);
	return true;
}

bool MakoWorld::Dynamic(float phase) {
	if (!at_once) Settle();
	if (!m_generator->Ready()) return false;
	const vk::CommandBuffer         command(reinterpret_cast<VkCommandBuffer>(0x78));
	Picture::FrameGen::GuideFrame f;
	g_books.frame++;
	m_generator->SetHudMoves(Picture::FrameGen::Hud::WishFor(hud_moves, hud_skip));
	const bool guided = m_generator->TakeGuides(&f, g_books.frame);
	const bool ready  = m_generator->RecordInputDynamic(command, Frame(), guided ? &f : nullptr) && m_generator->Schedule();
	if (ready) m_generator->RecordOutputAt(command, Frame(true), phase);
	m_generator->Submitted(++g_books.tick);
	return ready;
}

} // namespace GeneratorTests

// ---- What the runtime calls of the emulator
namespace Libs::Graphics {
bool CommandScheduler::IsFree(uint64_t tick) {
	const uint64_t last = g_books.tick;
	return tick <= std::max(g_books.done.load(), last > g_books.behind ? last - g_books.behind : 0);
}
void CommandScheduler::Wait(uint64_t tick) {
	CHECK(tick <= g_books.tick); // else it would wait for ever
	g_books.waits.push_back(tick);
	AllSignalled();
	g_books.done = std::max(g_books.done.load(), tick);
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
