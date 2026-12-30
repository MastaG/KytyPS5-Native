#include "generators/fsr3World.h"

#include "picture/check.h"

#include <chrono>

#include <fcntl.h>

namespace GeneratorTests {
namespace {

using L = vk::ImageLayout;

Fsr3World* g_world = nullptr; // (the front is plain functions)
uint64_t   g_boundary = 0;
int        g_held = 0; // guide sets taken and not given back

bool Take(uint64_t after, Fsr3::Guides* out, uint64_t /*wanted*/) {
	const Fsr3World& w = *g_world;
	if (!w.has_guides || g_boundary <= after) return false;
	Fsr3::Guides f;
	f.seq        = g_boundary;
	f.set        = static_cast<int>(g_boundary % 6);
	f.depth      = {4096, w.guides.width, w.guides.height, w.guides.width};
	f.motion     = {8192, w.guides.width, w.guides.height, w.guides.width};
	f.capacity_w = 1280;
	f.capacity_h = 720;
	f.output_h   = w.output_h;
	f.mv_scale[0] = f.mv_scale[1] = w.mv_scale;
	f.near_plane = 0.1f;
	f.far_plane  = 1000.0f;
	f.fov_y      = w.fov_y;
	f.frame_ms   = 33.3f;
	f.hudless    = {1u << 20u, w.hudless.width, w.hudless.height, w.hudless.width};
	f.hudless_ok = w.hud_free;
	*out         = f;
	g_held++;
	return true;
}
void Release(int /*set*/) {
	g_held--;
}
int BufferFd(uint64_t* size, uint64_t* generation) {
	*size       = 64u << 20u;
	*generation = g_world->guide_buffer;
	return ::open("/dev/null", O_RDONLY | O_CLOEXEC);
}

} // namespace

Fsr3World::Fsr3World(Fsr3::Settings settings, long fail_at, bool has_half) {
	CHECK(g_world == nullptr);
	g_world    = this;
	g_boundary = 100;
	g_held     = 0;
	FakeVulkan::Restart(fail_at);
	FakeVulkan::Prepare(m_graphics);
	if (has_half) FakeVulkan::HasHalf(m_graphics);
	if (settings.own_queue) FakeVulkan::HasOwnQueue(m_graphics);
	m_setup.settings    = std::move(settings);
	m_setup.frames_told = &m_frames_told;
	m_setup.errands     = &m_errands;
	m_setup.passed      = [this](uint64_t tick) { return tick <= passed; };
	m_setup.started     = std::chrono::steady_clock::now() - std::chrono::seconds(1);
	m_setup.front       = {.guides      = {.take        = Take,
	                                       .release     = Release,
	                                       .buffer_fd   = BufferFd,
	                                       .depth_flags = [] { return g_world->depth_flags; },
	                                       .has_hudless = [] { return g_world->title_hudless; }},
	                       .running     = [] { g_world->off = false, g_world->why = {}, g_world->told_running++; },
	                       .off         = [](Picture::FrameGen::Trouble why) { g_world->off = true, g_world->why = why, g_world->told_off++; },
	                       .unusable    = [](Picture::FrameGen::Unfit what) { g_world->why = TroubleOf(what), g_world->told_unusable++; }};
	Remake();
}

Fsr3World::~Fsr3World() {
	m_generator.reset();
	CHECK(g_held == 0);
	g_world = nullptr;
}

void Fsr3World::Remake() {
	m_generator.reset();
	m_generator = std::make_unique<Fsr3::Generator>(m_graphics, m_setup);
	m_paused    = true;
}

void Fsr3World::Pause() {
	m_generator->Reset();
	m_paused = true;
}

void Fsr3World::Finish(bool dumping) {
	m_generator->Submitted(++m_tick);
	if (dumping) {
		dumps++;
		m_generator->DumpWrite();
	}
	m_generator->Retire([this](uint64_t tick) { return tick < m_tick; }); // (the GPU is one submission behind)
}

bool Fsr3World::Fixed() {
	constexpr auto kUsage = vk::ImageUsageFlagBits::eTransferSrc | vk::ImageUsageFlagBits::eTransferDst | vk::ImageUsageFlagBits::eSampled |
	                        vk::ImageUsageFlagBits::eStorage;
	const vk::CommandBuffer command(reinterpret_cast<VkCommandBuffer>(0x77));
	const Fsr3::Target      real {FakeVulkan::PresenterImage(size, format, L::eTransferSrcOptimal), format, size, kUsage, ++g_boundary};
	const Fsr3::Target      made {FakeVulkan::PresenterImage(size, format, L::eGeneral), format, size, kUsage};
	bool                    shown = false, dumping = false;
	m_generator->SetHudMoves(Picture::FrameGen::Hud::WishFor(hud_moves, hud_skip));
	if (m_generator->Begin(command, real)) {
		FakeVulkan::MoveTo(real.image, L::eShaderReadOnlyOptimal);
		shown   = m_generator->Record(command, real, made);
		dumping = shown && m_generator->DumpRecord(command, real, made);
	}
	Finish(dumping);
	return shown;
}

bool Fsr3World::Dynamic(float phase) {
	constexpr auto kUsage = vk::ImageUsageFlagBits::eTransferSrc | vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eStorage;
	const vk::CommandBuffer command(reinterpret_cast<VkCommandBuffer>(0x78));
	const Fsr3::Target      real {FakeVulkan::PresenterImage(size, format, L::eTransferSrcOptimal), format, size, kUsage, ++g_boundary};
	const Fsr3::Target      made {FakeVulkan::PresenterImage(size, format, L::eGeneral), format, size, kUsage};
	const Fsr3::Target      before {m_before, format, size, kUsage};
	Fsr3::Guides            f;
	const bool              guided = m_generator->TakeGuides(&f, g_boundary);
	bool                    shown = false, dumping = false;
	m_generator->SetHudMoves(Picture::FrameGen::Hud::WishFor(hud_moves, hud_skip));
	if (guided && m_generator->Advance(command, m_paused ? nullptr : &before, real, f, m_paused)) {
		FakeVulkan::MoveTo(real.image, L::eShaderReadOnlyOptimal);
		shown    = m_generator->Generate(command, real, made, phase);
		dumping  = shown && m_generator->DumpRecord(command, real, made);
		m_paused = false;
	} else {
		FakeVulkan::MoveTo(real.image, L::eShaderReadOnlyOptimal);
		m_paused = true;
	}
	m_before = real.image;
	Finish(dumping);
	return shown;
}

} // namespace GeneratorTests
