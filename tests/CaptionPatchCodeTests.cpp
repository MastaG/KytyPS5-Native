// The code that "Examine texts at what you look at" brings (beta/patches/PPSA01556.xml): written by the loader (loader/gamePatch.cpp), beside the file's other
// patch, into a made-up executable that has the title's bytes at the places they replace, and run on this processor with made-up captions. What it calls of the
// title are stand-ins that note what they were given and leave nothing in a register that a function may change.

#include "loader/gamePatch.h"

#include "common/file.h"

#include "kernel/memory.h"
#include "loader/elf.h"
#include "loader/runtimeLinker.h"
#include "loader/symbolDatabase.h"
#include "loader/systemContent.h"

#include <algorithm>
#include <bit>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <regex>
#include <string>
#include <sys/mman.h>
#include <unistd.h>
#include <vector>

// What gamePatch.cpp asks of the rest of the loader.
namespace Loader {
Program::Program()  = default;
Program::~Program() = default;
ThreadLocalStorage::~ThreadLocalStorage() = default;
bool SystemContentParamSfoGetString(const char* name, std::string* value) {
	*value = std::strcmp(name, "TITLE_ID") == 0 ? "PPSA01556" : "01.210.000";
	return true;
}
} // namespace Loader
namespace Libs::LibKernel::Memory {
uint64_t AllocateRuntimeMemory(uint64_t, uint64_t, Common::VirtualMemory::Mode, const char*, bool) { return 0; } // (these patches need no memory of their own)
bool     FreeGuestMemory(uint64_t, uint64_t) { return false; }
} // namespace Libs::LibKernel::Memory

namespace {

int g_failures = 0;
#define CHECK(x)                                                                                                                                              \
	do {                                                                                                                                                      \
		if (!(x)) {                                                                                                                                           \
			std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #x);                                                                                          \
			g_failures++;                                                                                                                                     \
		}                                                                                                                                                     \
	} while (false)

namespace Patch = Loader::GamePatch;
constexpr uint64_t kConsoleBase = 0x400000;
constexpr char     kName[] = "VR sign text fix", kOther[] = "VR start fix";

// The title's places, from the executable's start.
constexpr uint64_t kShow = 0x7a2cb4, kView = 0x2c99e96, kNearest = 0x3861100, kPiece = 0x9b4b880;                                          // code
constexpr uint64_t kAfterView = 0x2c99ea1, kAfterNearest = 0x3861108, kNew = 0x6460930, kSetView = 0x949de0, kFind = 0x646d4d0, kCreate = 0x646d300;
constexpr uint64_t kInteract = 0xf111338, kWallRule = 0xf0abb00, kHeadTurn = 0xf0abb68, kViewData = 0xf0f7e10, kSettings = 0xf0d24b0, kTypes = 0xf151270;
constexpr uint64_t kManager = 0xf100f00, kQuarter = 0xab02b2c, kTwoFifths = 0xa94fb24; // and words of its data
constexpr uint64_t kSize = 0xf154000;

// The title's objects, as far as the code uses them.
struct Error { uint64_t pad[3], error; };
struct Context { uint64_t pad[10]; Error* error; };
struct ViewData { void* type; uint64_t count; uint32_t view; uint8_t depth, overlay, tone, mark; uint32_t reprojection, more, last; };
struct Gui { uint64_t pad[14]; void* view; };
struct ViewSetter { uint64_t pad[2]; void* object; Gui* gui; uint64_t more; ViewData* data; };
struct Manager { uint64_t pad[6]; uint8_t flat; };
struct RuleType { void* type; };
struct Rule { RuleType* type; uint64_t pad[2]; float most, size; };
struct Turn { RuleType* type; uint64_t pad[2]; uint8_t first, inverted; };
struct TrackData { uint64_t pad[4]; float x, y, z, w; };
struct Track { uint64_t pad[3]; TrackData* data; };
struct Rules { uint64_t pad[3]; Track* track; Rule* place; Turn* turn; };
struct Controller { void** type; uint64_t pad; void* object; uint64_t more[8]; ViewSetter* view; Rules* rules; };
struct Kind { uint64_t pad[2]; uint32_t id; };
struct Work { uint64_t pad[4]; uint32_t trigger, more; void* speaker; };
struct Message { uint64_t pad[2]; Kind* kind; uint64_t more[5]; Work* work; };
struct Caption { uint64_t pad[33]; Controller* controller; uint64_t more[10]; Message* message; };
struct Settings { uint64_t pad[6]; uint32_t target; };
static_assert(offsetof(Context, error) == 0x50 && offsetof(Error, error) == 0x18 && offsetof(ViewData, view) == 0x10 && offsetof(ViewData, last) == 0x20);
static_assert(offsetof(ViewSetter, data) == 0x28 && offsetof(Rule, most) == 0x18 && offsetof(Turn, inverted) == 0x19 && offsetof(Rules, place) == 0x20);
static_assert(offsetof(Controller, object) == 0x10 && offsetof(Controller, view) == 0x58 && offsetof(Controller, rules) == 0x60 && offsetof(Kind, id) == 0x10);
static_assert(offsetof(Message, kind) == 0x10 && offsetof(Message, work) == 0x40 && offsetof(Work, trigger) == 0x20 && offsetof(Work, speaker) == 0x28 &&
              offsetof(Track, data) == 0x18 && offsetof(TrackData, w) == 0x2c && offsetof(Rules, track) == 0x18 && offsetof(Manager, flat) == 0x30 &&
              offsetof(ViewSetter, object) == 0x10 && offsetof(ViewSetter, gui) == 0x18 && offsetof(Gui, view) == 0x70 && offsetof(ViewData, mark) == 0x17 &&
              offsetof(Caption, controller) == 0x108 && offsetof(Caption, message) == 0x160 && offsetof(Settings, target) == 0x30);

// One caption as the title has it: on the panel, with the rule that looks for walls. Data is shared with others.
struct World {
	Error      error {};
	Context    context {.pad = {}, .error = &error};
	int        types[8] {};
	RuleType   wall {&types[0]}, camera {&types[1]}, head {&types[6]}, other_turn {&types[7]};
	ViewData   shared {&types[2], 1, 0, 1, 0, 1, 0, 7, 8, 9}, made[2] {};
	Gui        gui {.pad = {}, .view = &types[5]}, child {.pad = {}, .view = &types[5]};
	ViewSetter setter {.pad = {}, .object = &types[3], .gui = &gui, .more = 0, .data = &shared}, set[2] {};
	Manager    manager {};
	Rule       rule {&wall, {}, 1.0f, 0.07f};
	Turn       turn {&head, {}, 0, 0};
	TrackData  offset {.pad = {}, .x = -0.13052620f, .y = 0, .z = 0, .w = 0.99144489f}; // as the title has it for all its captions: leaned back by 15 degrees
	Track      track {.pad = {}, .data = &offset};
	Rules      rules {.pad = {}, .track = &track, .place = &rule, .turn = &turn};
	void*      methods[4] {};
	void*      vtable[1] {};
	Controller controller {.type = nullptr, .pad = 0, .object = &types[3], .more = {}, .view = &setter, .rules = &rules};
	Kind       interact {.pad = {}, .id = 0x1234}, subtitle {.pad = {}, .id = 0x77};
	Kind       kind {.pad = {}, .id = 0x1234};
	Work       work {};
	Message    message {.pad = {}, .kind = &kind, .more = {}, .work = &work};
	Caption    caption {.pad = {}, .controller = &controller, .more = {}, .message = &message};
	Settings   settings {.pad = {}, .target = 3};
	// what the title's table of types says of GUIVRSettings
	uint32_t   index = 0xabc40005;
	void*      table[8] {};
	uint64_t   about[3] {}, runtime[9] {};
	// what the stand-ins do and have noted
	bool has_settings = true, error_in_show = false, error_in_new = false, error_in_set = false;
	int  shows = 0, news = 0, sets = 0, finds = 0;
};
World* g_world = nullptr;

} // namespace

extern "C" {
uint64_t g_stack = 0; // of the last call to a stand-in
int      g_crooked = 0;

void do_show(Context* context, Controller* controller) { // the last step: the title builds the rules anew
	auto& w = *g_world;
	CHECK(context == &w.context && controller == &w.controller);
	w.shows++;
	w.rule.most = 1.0f, w.rule.size = 0.07f, w.turn.inverted = 0;
	if (w.error_in_show) w.error.error = 1;
}
void* do_new(Context* context, void* type, uint64_t flags) {
	auto& w = *g_world;
	CHECK(context == &w.context && type == &w.types[2] && static_cast<uint32_t>(flags) == 0 && w.news < 2);
	if (w.error_in_new) {
		w.error.error = 1;
		return nullptr;
	}
	auto& made = w.made[w.news++];
	made       = {&w.types[2], 0x80000000, 0, 0, 0, 0, 0, 0, 0, 0};
	return &made;
}
void do_set(Context* context, Controller* controller, ViewData* data) { // createViewUpdater
	auto& w = *g_world;
	CHECK(context == &w.context && controller == &w.controller && w.sets < 2);
	if (w.error_in_set) {
		w.error.error = 1;
		return;
	}
	auto& set       = w.set[w.sets++];
	set             = {.pad = {}, .object = controller->object, .gui = &w.gui, .more = 0, .data = data};
	controller->view = &set;
}
void* do_find(void* object, void* type) {
	auto& w = *g_world;
	CHECK(object == w.controller.object && type == &w.types[4]);
	w.finds++;
	return w.has_settings ? &w.settings : nullptr;
}
// The title's createComponent, beside its look-up and with the same arguments: it gives nothing where there is such a component, and makes one where there is none.
void* do_create(void*, void*) {
	CHECK(!"a component is made");
	return nullptr;
}
void     stand_in_show();
void     stand_in_new();
void     stand_in_set();
void     stand_in_find();
void     stand_in_create();
void     after_view();
void     run_view(void* code, Context* context, ViewSetter* setter, Gui* gui, uint64_t* out); // out: rcx, r9, rdi, rsi, rdx as the title goes on with them
float    run_nearest(void* code, const Rule* rule, float distance);
uint64_t run_show(void* code, Context* context, Caption* caption, void* method_table); // 0: every register that has to be kept was kept
}
asm(R"(
.macro STAND_IN name, to
.globl \name
\name:
	testq $15, %rsp
	jz 1f
	movq %rsp, g_stack(%rip)
	subq $8, %rsp
	call \to
	addq $8, %rsp
	jmp 2f
1:	incl g_crooked(%rip)
	call \to
2:	movq $-1, %rcx
	movq $-1, %rdx
	movq $-1, %rsi
	movq $-1, %rdi
	movq $-1, %r8
	movq $-1, %r9
	movq $-1, %r10
	movq $-1, %r11
	vpcmpeqd %xmm0, %xmm0, %xmm0
	vmovdqa %xmm0, %xmm1
	ret
.endm
.text
STAND_IN stand_in_show, do_show
STAND_IN stand_in_new, do_new
STAND_IN stand_in_set, do_set
STAND_IN stand_in_find, do_find
STAND_IN stand_in_create, do_create

# As the title comes to the place: rbp, r14 and rbx are on the stack, rbx is the context, r14 the caption, rdi and rsi are the last step's arguments.
.globl run_show
run_show:
	pushq %rbx
	pushq %rbp
	pushq %r12
	pushq %r13
	pushq %r14
	pushq %r15
	subq $8, %rsp
	movq $0x1111, %rbx
	movq $0x2222, %rbp
	movq $0x3333, %r12
	movq $0x4444, %r13
	movq $0x5555, %r14
	movq $0x6666, %r15
	call 1f
	xorl %eax, %eax
	cmpq $0x1111, %rbx
	jne 2f
	cmpq $0x2222, %rbp
	jne 2f
	cmpq $0x3333, %r12
	jne 2f
	cmpq $0x4444, %r13
	jne 2f
	cmpq $0x5555, %r14
	jne 2f
	cmpq $0x6666, %r15
	je 3f
2:	movl $1, %eax
3:	addq $8, %rsp
	popq %r15
	popq %r14
	popq %r13
	popq %r12
	popq %rbp
	popq %rbx
	ret
1:	pushq %rbp
	movq %rsp, %rbp
	pushq %r14
	pushq %rbx
	movq %rdi, %r11
	movq %rsi, %rbx
	movq %rdx, %r14
	movq %rcx, %rax
	movq %rbx, %rdi
	movq 0x108(%r14), %rsi
	jmp *%r11

.globl run_view
run_view:
	pushq %r8
	movq %rdi, %rax
	movq %rsi, %rdi
	movq %rdx, %rsi
	movq %rcx, %rdx
	movq $-1, %rcx
	movq $-1, %r9
	call 1f
	popq %r8
	movq %rcx, (%r8)
	movq %r9, 8(%r8)
	movq %rdi, 16(%r8)
	movq %rsi, 24(%r8)
	movq %rdx, 32(%r8)
	ret
1:	jmp *%rax
.globl after_view
after_view:
	ret

.globl run_nearest
run_nearest:
	pushq %rbx
	movq %rsi, %rbx
	call *%rdi
	vmovaps %xmm3, %xmm0
	popq %rbx
	ret
)");

namespace {

using Bytes = std::vector<uint8_t>;
struct Line {
	uint64_t rva = 0;
	Bytes    from, to;
};
Bytes Unhex(const std::string& text) {
	Bytes out;
	for (size_t i = 0; i + 1 < text.size(); i += 2) out.push_back(static_cast<uint8_t>(std::stoul(text.substr(i, 2), nullptr, 16)));
	return out;
}
std::vector<Line> LinesOf(const std::string& xml, const std::string& name) {
	std::vector<Line> lines;
	const auto        at = xml.find("Name=\"" + name + "\"");
	CHECK(at != std::string::npos);
	const auto       block = xml.substr(at, xml.find("</Metadata>", at) - at);
	const std::regex line(R"re(<Line\s+Type="bytes"\s+Address="0x([0-9a-f]+)"\s+Expect="([0-9a-f]+)"\s+Value="([0-9a-f]+)")re");
	for (std::sregex_iterator i(block.begin(), block.end(), line), end; i != end; ++i) {
		lines.push_back({std::stoull((*i)[1], nullptr, 16) - kConsoleBase, Unhex((*i)[2]), Unhex((*i)[3])});
		CHECK(lines.back().from.size() == lines.back().to.size());
	}
	return lines;
}

class Title {
public:
	Title(const std::string& xml, const std::vector<Line>& lines)
	    : lines_(lines), dir_(std::filesystem::temp_directory_path() / ("kyty-caption-patch-" + std::to_string(getpid()))) {
		std::filesystem::create_directories(dir_);
		image_ = static_cast<uint8_t*>(::mmap(nullptr, kSize, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0));
		CHECK(image_ != MAP_FAILED);
		Loader::Elf64_Ehdr e {};
		std::memcpy(e.e_ident, "\x7f"
		                       "ELF\x02\x01\x01\x09",
		            8);
		e.e_type = Loader::ET_DYNEXEC, e.e_machine = Loader::EM_X86_64, e.e_version = 1, e.e_phoff = sizeof(e);
		e.e_phentsize = sizeof(Loader::Elf64_Phdr), e.e_phnum = 1;
		const Loader::Elf64_Phdr segment = {Loader::PT_LOAD, 5, 0, 0, 0, 0, kSize, 0x4000};
		std::string              file(reinterpret_cast<const char*>(&e), sizeof(e));
		file.append(reinterpret_cast<const char*>(&segment), sizeof(segment));
		std::ofstream(dir_ / "eboot.bin", std::ios::binary) << file;
		program_.file_name = dir_ / "eboot.bin";
		program_.elf       = std::make_unique<Loader::Elf64>();
		program_.elf->Open(program_.file_name);
		program_.base_vaddr  = reinterpret_cast<uint64_t>(image_);
		program_.mapped_size = kSize;
		std::ofstream(dir_ / "patch.xml") << xml;
		for (const auto& line: lines_) std::copy(line.from.begin(), line.from.end(), image_ + line.rva);
		for (const auto& [at, to]: {std::pair {kNew, &stand_in_new}, {kSetView, &stand_in_set}, {kFind, &stand_in_find}, {kCreate, &stand_in_create}, {kAfterView, &after_view}, {kAfterNearest, &after_view}}) {
			const uint8_t jump[6] = {0xff, 0x25, 0, 0, 0, 0};
			const auto    there   = reinterpret_cast<uint64_t>(to);
			std::memcpy(image_ + at, jump, sizeof(jump));
			std::memcpy(image_ + at + sizeof(jump), &there, sizeof(there));
		}
	}
	~Title() {
		Patch::Clear();
		::munmap(image_, kSize);
		std::filesystem::remove_all(dir_);
	}
	bool Apply(const std::string& enabled) {
		Patch::Clear();
		std::ofstream(dir_ / "patch.xml.enabled") << enabled;
		return Patch::Apply({dir_ / "patch.xml"}, &program_, {&program_});
	}
	[[nodiscard]] bool Is(const std::vector<Line>& lines, bool patched) const {
		return std::all_of(lines.begin(), lines.end(), [&](const Line& l) { return std::memcmp(image_ + l.rva, (patched ? l.to : l.from).data(), l.to.size()) == 0; });
	}
	// The words of the title's data for this caption.
	void Into(World* w) {
		g_world           = w;
		w->methods[3]     = reinterpret_cast<void*>(&stand_in_show);
		w->runtime[8]     = reinterpret_cast<uint64_t>(&w->types[4]);
		w->about[2]       = reinterpret_cast<uint64_t>(w->runtime);
		w->table[5]       = w->about;
		const auto put = [&](uint64_t at, const void* what) { std::memcpy(image_ + at, &what, sizeof(what)); };
		put(kInteract, &w->interact), put(kWallRule, w->wall.type), put(kHeadTurn, w->head.type), put(kViewData, &w->types[2]), put(kSettings, &w->index), put(kTypes, w->table), put(kManager, &w->manager);
		const float quarter = 0.25f, two_fifths = 0.4f;
		std::memcpy(image_ + kQuarter, &quarter, 4), std::memcpy(image_ + kTwoFifths, &two_fifths, 4);
	}
	// The caption is shown; the title's code goes to the last step through [rax-18h]+18h.
	void Show(World* w) {
		void* const  around[4] = {w->methods, nullptr, nullptr, nullptr};
		const int    shows     = w->shows, crooked = g_crooked;
		CHECK(run_show(image_ + kShow, &w->context, &w->caption, const_cast<void**>(around + 3)) == 0);
		CHECK(w->shows == shows + 1 && g_crooked == crooked);
		if (w->error.error == 0 && w->controller.view != nullptr && w->controller.view->data != nullptr) Update(w, &w->gui);
	}
	// The title goes over each GUI's view at each update.
	void Update(World* w, Gui* gui) {
		uint64_t  out[5] = {};
		const int crooked = g_crooked;
		run_view(image_ + kView, &w->context, w->controller.view, gui, out);
		const uint64_t wanted[5] = {reinterpret_cast<uint64_t>(&w->manager), reinterpret_cast<uint64_t>(gui->view), reinterpret_cast<uint64_t>(&w->context),
		                            reinterpret_cast<uint64_t>(w->controller.view), reinterpret_cast<uint64_t>(gui)};
		CHECK(std::equal(out, out + 5, wanted) && g_crooked == crooked);
	}
	float Nearest(float most, float distance) {
		const Rule rule {nullptr, {}, most, 0};
		return run_nearest(image_ + kNearest, &rule, distance);
	}
	uint8_t* image() { return image_; }

private:
	std::vector<Line>     lines_;
	std::filesystem::path dir_;
	uint8_t*              image_ = nullptr;
	Loader::Program       program_;
};

bool SharedIsAsItWas(const World& w, uint32_t view = 0) {
	return w.shared.view == view && w.shared.depth == 1 && w.shared.overlay == 0 && w.shared.tone == 1 && w.shared.mark == 0 && w.shared.reprojection == 7 &&
	       w.shared.more == 8 && w.shared.last == 9;
}
bool RuleIsTheTitles(const World& w) { return w.rule.most == 1.0f && w.rule.size == 0.07f && w.turn.inverted == 0; }
bool Untouched(const World& w) {
	return w.settings.target == 3 && w.controller.view == &w.setter && w.sets == 0 && w.news == 0 && SharedIsAsItWas(w) && RuleIsTheTitles(w);
}
bool InTheWorld(const World& w, uint32_t target = 0) {
	const auto& d = *w.controller.view->data;
	return w.settings.target == target && d.view == 1 && &d != &w.shared && d.type == &w.types[2] && d.depth == 0 && d.overlay == 1 && d.tone == 1 &&
	       d.reprojection == 7 && d.more == 8 && d.last == 9 && SharedIsAsItWas(w) && w.rule.most == 1.8f && w.rule.size == std::bit_cast<float>(0x3e2aaaabu) &&
	       w.turn.inverted == 1;
}
bool BackOnThePanel(const World& w) { return w.settings.target == 3 && w.controller.view->data->view == 0 && RuleIsTheTitles(w) && SharedIsAsItWas(w); }

void TestTexts(Title& title) {
	World w;
	title.Into(&w);
	title.Show(&w);
	CHECK(InTheWorld(w) && w.news == 1 && w.sets == 1);
	title.Show(&w); // the same caption again: the title has built the rules anew, the view is as it was left
	CHECK(InTheWorld(w) && w.news == 1 && w.sets == 1);
	w.kind.id = w.subtitle.id; // a subtitle by the same caption: on the panel, by the title's rule
	title.Show(&w);
	CHECK(BackOnThePanel(w) && w.sets == 1);
	title.Show(&w);
	CHECK(BackOnThePanel(w) && w.sets == 1);
	w.kind.id = w.interact.id;
	title.Show(&w);
	CHECK(InTheWorld(w) && w.news == 1 && w.sets == 1);
	w.work.trigger = 5, w.work.speaker = &w.types[0]; // spoken
	title.Show(&w);
	CHECK(BackOnThePanel(w));

	World other; // a subtitle by a caption that never had another text: nothing is touched
	title.Into(&other);
	other.kind.id = other.subtitle.id;
	title.Show(&other);
	CHECK(Untouched(other) && other.finds == 0);
}

// Spoken is what has a sound and a speaker.
void TestSpoken(Title& title) {
	for (int i = 0; i < 4; i++) {
		World w;
		title.Into(&w);
		w.work.trigger = (i & 1) != 0 ? 5 : 0, w.work.speaker = (i & 2) != 0 ? &w.types[0] : nullptr;
		title.Show(&w);
		CHECK(i == 3 ? Untouched(w) : InTheWorld(w));
	}
	World w;
	title.Into(&w);
	w.message.work = nullptr;
	title.Show(&w);
	CHECK(InTheWorld(w));
}

// The title's flat mode (menus, films) makes every view flat: the panel has to be there as long as it lasts.
void TestFlatMode(Title& title) {
	World w;
	title.Into(&w);
	w.manager.flat = 1;
	title.Show(&w);
	CHECK(InTheWorld(w, 3));
	w.manager.flat = 0;
	title.Update(&w, &w.gui);
	CHECK(InTheWorld(w));
	w.manager.flat = 1; // it begins while the text is there
	title.Update(&w, &w.gui);
	CHECK(InTheWorld(w, 3));
	w.kind.id = w.subtitle.id;
	title.Show(&w);
	CHECK(BackOnThePanel(w));
	w.manager.flat = 0;
	title.Update(&w, &w.gui);
	CHECK(BackOnThePanel(w));
}

// What the title itself has set is the title's: a view in the world, a caption without a panel, other GUIs.
void TestTheTitlesOwn(Title& title) {
	for (const bool sign: {true, false}) {
		World w;
		title.Into(&w);
		w.shared.view = 1, w.settings.target = 0;
		if (!sign) w.kind.id = w.subtitle.id;
		title.Show(&w);
		CHECK(SharedIsAsItWas(w, 1) && w.settings.target == 0 && w.controller.view == &w.setter && w.news == 0 && RuleIsTheTitles(w));
		w.manager.flat = 1;
		title.Update(&w, &w.gui);
		CHECK(SharedIsAsItWas(w, 1) && w.settings.target == 0);
	}
	for (const uint32_t target: {0u, 1u, 2u}) {
		World w;
		title.Into(&w);
		w.settings.target = target;
		title.Show(&w);
		CHECK(w.settings.target == target && w.news == 0 && SharedIsAsItWas(w) && RuleIsTheTitles(w));
	}
	World w;
	title.Into(&w);
	title.Show(&w);
	w.settings.target = 2;
	title.Update(&w, &w.child); // a GUI below the caption
	CHECK(w.settings.target == 2);
	w.gui.view = nullptr;
	title.Update(&w, &w.gui);
	CHECK(w.settings.target == 2);
}

// What may be missing or other than expected: the caption stays on the panel, and nothing is read through a null pointer.
void TestNotOurs(Title& title) {
	const auto stays = [&](auto change) {
		World w;
		title.Into(&w);
		change(w);
		title.Show(&w);
		CHECK(Untouched(w));
	};
	stays([](World& w) { w.rule.type = &w.camera; });
	stays([](World& w) { w.rules.place = nullptr; });
	stays([](World& w) { w.rules.track = nullptr; });
	stays([](World& w) { w.track.data = nullptr; });
	stays([](World& w) { w.offset.w = 0.5f; });
	stays([](World& w) { w.offset.w = 0.9499f; });
	stays([](World& w) { w.offset.w = 0; });
	stays([](World& w) { w.offset.w = -1.0f; });
	stays([](World& w) { w.rules.turn = nullptr; });
	stays([](World& w) { w.turn.type = &w.other_turn; });
	stays([](World& w) { w.controller.rules = nullptr; });
	stays([](World& w) { w.setter.object = nullptr; });
	stays([](World& w) { w.caption.message = nullptr; });
	stays([](World& w) { w.message.kind = nullptr; });
	stays([](World& w) { w.has_settings = false; });
	stays([](World& w) { w.error_in_show = true; });
	World w;
	title.Into(&w);
	w.controller.view = nullptr;
	title.Show(&w);
	CHECK(w.controller.view == nullptr && w.settings.target == 3 && w.finds == 0);
	World empty;
	title.Into(&empty);
	empty.setter.data = nullptr;
	title.Show(&empty);
	CHECK(empty.setter.data == nullptr && empty.settings.target == 3 && empty.finds == 0);
	const uint64_t none = 0;
	World          early; // the word for "Interact" is not there yet
	title.Into(&early);
	std::memcpy(title.image() + kInteract, &none, sizeof(none));
	title.Show(&early);
	CHECK(Untouched(early));
}

// After an error the caption is as the title has it.
void TestErrors(Title& title) {
	World w;
	title.Into(&w);
	w.error_in_new = true;
	title.Show(&w);
	CHECK(Untouched(w) && w.error.error == 1);
	World late;
	title.Into(&late);
	late.error_in_set = true;
	title.Show(&late);
	CHECK(late.settings.target == 3 && late.controller.view == &late.setter && SharedIsAsItWas(late) && RuleIsTheTitles(late));
}

// 0.4 m at the nearest for what this has made, 0.25 as before for all else.
void TestNearest(Title& title) {
	CHECK(title.Nearest(1.8f, 0.1f) == 0.4f && title.Nearest(1.8f, 0.3f) == 0.4f && title.Nearest(1.8f, 0.7f) == 0.7f);
	CHECK(title.Nearest(1.0f, 0.1f) == 0.25f && title.Nearest(1.0f, 0.3f) == 0.3f && title.Nearest(1.0f, 0.7f) == 0.7f);
}

} // namespace

int main() {
	std::ifstream     in(KYTY_PATCHES_DIR "/PPSA01556.xml", std::ios::binary);
	const std::string xml {std::istreambuf_iterator<char>(in), {}};
	const auto        ours = LinesOf(xml, kName), other = LinesOf(xml, kOther);
	CHECK(ours.size() == 4 && other.size() == 3);
	if (g_failures != 0) return 1;
	CHECK(ours[0].rva == kShow && ours[1].rva == kView && ours[2].rva == kNearest && ours[3].rva == kPiece && ours[3].from == Bytes(ours[3].from.size()));
	for (const auto& a: ours) {
		for (const auto& b: other) CHECK(a.rva + a.to.size() <= b.rva || b.rva + b.to.size() <= a.rva);
	}
	auto all = ours;
	all.insert(all.end(), other.begin(), other.end());
	Title title(xml, all);

	// As it is shipped: the other one alone.
	std::ifstream     on(KYTY_PATCHES_DIR "/PPSA01556.xml.enabled", std::ios::binary);
	const std::string shipped {std::istreambuf_iterator<char>(on), {}};
	CHECK(title.Apply(shipped) && title.Is(ours, false) && title.Is(other, true));
	Patch::Clear();
	for (const auto& line: all) std::copy(line.from.begin(), line.from.end(), title.image() + line.rva);
	CHECK(title.Apply(shipped + kName + "\n") && title.Is(ours, true) && title.Is(other, true));
	const auto list = Patch::ListCheats();
	CHECK(list.size() == 2 && std::all_of(list.begin(), list.end(), [](const auto& c) { return c.applied && c.refused.empty(); }));

	const auto run = [&] { TestTexts(title), TestSpoken(title), TestFlatMode(title), TestTheTitlesOwn(title), TestNotOurs(title), TestErrors(title), TestNearest(title); };
	run();
	// And alone.
	Patch::Clear();
	for (const auto& line: all) std::copy(line.from.begin(), line.from.end(), title.image() + line.rva);
	CHECK(title.Apply(std::string(kName) + "\n") && title.Is(ours, true) && title.Is(other, false));
	run();
	std::printf(g_failures == 0 ? "caption_patch_code_tests: ok\n" : "caption_patch_code_tests: %d failed\n", g_failures);
	return g_failures == 0 ? 0 : 1;
}
