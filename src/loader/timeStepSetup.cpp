#include "common/shippedFile.h"
#include "loader/elf.h"
#include "loader/runtimeLinker.h"
#include "loader/systemContent.h"
#include "loader/timeStep.h"

#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string_view>

namespace Loader::TimeStep {

namespace {

std::mutex              g_mutex; // the loader's thread and the vblanks'
std::optional<Smallest> g_smallest;
std::atomic<bool>       g_active {false};

bool Wanted() {
	const char* v = std::getenv("KYTY_REAL_TIME_STEP");
	return v == nullptr || std::string_view(v) != "0";
}

} // namespace

void Setup(const Program* program) {
	Clear();
	if (!Wanted() || program == nullptr || program->elf == nullptr) return;
	std::string title_id;
	if (!SystemContentParamSfoGetString("TITLE_ID", &title_id) || title_id.empty()) return;
	const auto file = Common::TitleDefaultsFile(title_id);
	if (file.empty()) return;
	std::string problem;
	const auto  place = ReadPlace(file, &problem);
	if (!place) {
		if (!problem.empty()) std::fprintf(stderr, "time step: %s: \"time_step\" cannot be used: %s\n", file.c_str(), problem.c_str());
		return;
	}
	std::vector<Part> parts;
	const auto*       ehdr = program->elf->GetEhdr();
	const auto*       phdr = program->elf->GetPhdr();
	for (Elf64_Half i = 0; ehdr != nullptr && phdr != nullptr && i < ehdr->e_phnum; i++) {
		if (phdr[i].p_type != PT_LOAD) continue;
		const bool code = (phdr[i].p_flags & PF_X) != 0;
		parts.push_back({phdr[i].p_vaddr, code ? phdr[i].p_filesz : phdr[i].p_memsz, code, (phdr[i].p_flags & PF_W) != 0});
	}
	const auto number = FindNumber(reinterpret_cast<const uint8_t*>(program->base_vaddr), parts, *place, &problem);
	if (!number) {
		std::fprintf(stderr, "time step: not in this executable (%s): the game runs too fast above its own frame rate\n", problem.c_str());
		return;
	}
	auto*                 at = reinterpret_cast<uint32_t*>(program->base_vaddr + *number);
	const std::lock_guard lock(g_mutex);
	g_smallest.emplace(at);
	g_active.store(true, std::memory_order_release);
	std::fprintf(stderr, "time step: the game's smallest is at 0x%llx, now %.4f ms; it follows the frame rate cap\n",
	             static_cast<unsigned long long>(*number), static_cast<double>(std::bit_cast<float>(*at)) * 1e3);
}

void Clear() {
	const std::lock_guard lock(g_mutex);
	g_smallest.reset();
	g_active.store(false, std::memory_order_release);
}

void Keep(double frame) {
	if (!Active()) return;
	const std::lock_guard lock(g_mutex);
	if (!g_smallest) return;
	switch (g_smallest->Keep(frame)) {
		case Smallest::Change::None: break;
		case Smallest::Change::Lowered:
			std::fprintf(stderr, "time step: frames may come every %.1f ms, the game's smallest step was %.1f ms: it takes the real one now\n",
			             frame * 1e3, static_cast<double>(g_smallest->Own()) * 1e3);
			break;
		case Smallest::Change::GivenBack: std::fprintf(stderr, "time step: the game's own smallest step again\n"); break;
		case Smallest::Change::NotANumber:
			std::fprintf(stderr, "time step: what the game holds there is no time step: left alone, the game runs too fast above its own frame rate\n");
			g_smallest.reset();
			g_active.store(false, std::memory_order_release);
			break;
	}
}

bool Active() {
	return g_active.load(std::memory_order_acquire);
}

} // namespace Loader::TimeStep
