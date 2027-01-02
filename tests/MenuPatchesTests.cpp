// The patches that come with Kyty (beta/patches), from the file to the row on the menu's Patches page: each patch that names the bytes it replaces
// (Expect), one at a time in a copy of its file without the others. The version it is for, those bytes, the variable that turns it off, that off stays off, and another file used in its place. Title, version,
// names, addresses and bytes are read from the file. The real gamePatch.cpp and gameMenu.cpp; the title is a made-up executable that has the bytes there.
// What the test does not reach is left without a definition (nativeGpu.cmake).
//   menu_patches_tests [folder]   also writes pictures of the page there (BMP)
#include "graphics/presentation/gameMenu.cpp"

#include "MenuPicture.h"
#include "common/file.h"
#include "common/virtualMemory.h"
#include "loader/elf.h"
#include "loader/runtimeLinker.h"
#include "loader/symbolDatabase.h"
#include "loader/systemContent.h"

#include <fstream>
#include <iterator>
#include <regex>
#include <sstream>
#include <sys/mman.h>
#include <unistd.h>

#define CHECK(x)                                                                                                       \
	do {                                                                                                               \
		if (!(x)) {                                                                                                    \
			std::printf("MenuPatchesTests.cpp:%d: failed: %s\n", __LINE__, #x);                                        \
			std::fflush(stdout);                                                                                       \
			_exit(1);                                                                                                  \
		}                                                                                                              \
	} while (false)

static std::string g_version, g_title; // of the title that runs

// What the loader and the menu ask of the rest.
namespace Loader {
Program::Program()  = default;
Program::~Program() = default;
ThreadLocalStorage::~ThreadLocalStorage() = default;
bool SystemContentParamSfoGetString(const char* name, std::string* value) {
	*value = std::string_view(name) == "TITLE_ID" ? g_title : g_version;
	return true;
}
namespace GraphicsSettings {
MenuSnapshot Snapshot() { return {}; }
} // namespace GraphicsSettings
namespace PadGlyphs {
bool TitleSupported() { return false; }
} // namespace PadGlyphs
bool TitleUsesHeadset() { return true; }
bool TitleSupportsVr() { return true; }
} // namespace Loader
namespace Libs::LibKernel::Memory {
uint64_t AllocateRuntimeMemory(uint64_t, uint64_t, Common::VirtualMemory::Mode, const char*, bool) { return 0; } // (no patch here needs room beside the program)
bool     FreeGuestMemory(uint64_t, uint64_t) { return false; }
} // namespace Libs::LibKernel::Memory
namespace Libs::Controller {
void HoldHeadsetPads(uint32_t, bool) {}
bool HeadsetPadsUsedLast() { return false; }
bool PlayerOneIsApps() { return false; }
namespace PadProfiles {
const std::string& Title() { return g_title; }
std::string PadKind(int) { return "dualsense"; }
} // namespace PadProfiles
} // namespace Libs::Controller
namespace Libs::Graphics {
int RestartExitCode() { return 0; }
namespace DeckyBundle {
bool Available() { return false; }
} // namespace DeckyBundle
void NotifySystemMessage(std::string_view, std::string_view) {}
void NotifyOutsideMenu(std::string_view, std::string_view) {}
} // namespace Libs::Graphics

namespace {

namespace Patch = Loader::GamePatch;
using Bytes     = std::vector<uint8_t>;

struct Place {
	uint64_t at;
	Bytes    before, after;
};
Bytes FromHex(std::string_view hex) {
	Bytes out;
	for (size_t i = 0; i + 1 < hex.size(); i += 2) out.push_back(static_cast<uint8_t>(std::stoul(std::string(hex.substr(i, 2)), nullptr, 16)));
	return out;
}
struct PatchFile {
	std::string        text, id, version, name, note, variable; // text: the file with this patch alone
	std::vector<Place> places;
};
std::string TextOf(const std::string& path) {
	std::ifstream file(path);
	return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}
// The patches of a file, but for those that name no bytes: this test is not for them. names: of all.
std::vector<PatchFile> Read(const std::string& path, std::vector<std::string>* names) {
	const std::string text      = TextOf(path);
	const auto        attribute = [](const std::string& tag, const char* name) {
		std::smatch m;
		return std::regex_search(tag, m, std::regex(std::string("\\s") + name + "=\"([^\"]*)\"")) ? m[1].str() : std::string();
	};
	const auto tags = [](const std::string& in, const char* name) {
		const std::regex         tag(std::string("<") + name + "\\s[^>]*>");
		std::vector<std::string> all;
		for (std::sregex_iterator i(in.begin(), in.end(), tag), end; i != end; ++i) all.push_back(i->str());
		return all;
	};
	std::smatch id;
	CHECK(std::regex_search(text, id, std::regex("<ID>(\\w+)</ID>")));
	const std::string open = "<Metadata ", close = "</Metadata>";
	const size_t      first = text.find(open), last = text.rfind(close);
	CHECK(first != std::string::npos && last != std::string::npos);
	std::vector<PatchFile> files;
	for (size_t at = first, end = 0; at != std::string::npos; at = text.find(open, end)) {
		end = text.find(close, at);
		CHECK(end != std::string::npos);
		end += close.size();
		const std::string block = text.substr(at, end - at), code = std::regex_replace(block, std::regex("<!--[^]*?-->"), ""), tag = tags(code, "Metadata").at(0);
		PatchFile         file  = {text.substr(0, first) + block + text.substr(last + close.size()), id[1], attribute(tag, "AppVer"), attribute(tag, "Name"),
		                           attribute(tag, "Note"), attribute(tag, "Switch"), {}};
		names->push_back(file.name);
		for (const auto& line: tags(code, "Line")) {
			if (attribute(line, "Expect").empty()) {
				file.places.clear();
				break;
			}
			file.places.push_back({std::stoull(attribute(line, "Address"), nullptr, 16) - 0x400000, FromHex(attribute(line, "Expect")), FromHex(attribute(line, "Value"))});
		}
		if (!file.places.empty()) files.push_back(std::move(file));
	}
	return files;
}

class Title {
public:
	explicit Title(PatchFile patch): file(std::move(patch)), dir_(std::filesystem::temp_directory_path() / ("kyty-menu-patches-" + std::to_string(::getpid()))) {
		std::filesystem::create_directories(dir_);
		std::ofstream(File()) << file.text;
		g_title = file.id, g_version = file.version;
		// A piece of zeros lies behind the code, in its last page.
		uint64_t code_end = 0;
		for (const auto& p: file.places) {
			const bool behind = std::all_of(p.before.begin(), p.before.end(), [](uint8_t b) { return b == 0; });
			code_end          = std::max(code_end, behind ? p.at - 4 : p.at + p.before.size());
		}
		size_ = (code_end + 0x7fff) & ~uint64_t {0x3fff};
		FreshInstall();
		auto* p = ::mmap(nullptr, size_, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
		CHECK(p != MAP_FAILED);
		image_ = static_cast<uint8_t*>(p);
		Loader::Elf64_Ehdr e {};
		std::memcpy(e.e_ident, "\x7f"
		                       "ELF\x02\x01\x01\x09",
		            8);
		e.e_type = Loader::ET_DYNEXEC, e.e_machine = Loader::EM_X86_64, e.e_version = 1, e.e_phoff = sizeof(e);
		e.e_phentsize = sizeof(Loader::Elf64_Phdr), e.e_phnum = 1;
		const Loader::Elf64_Phdr code = {Loader::PT_LOAD, 1, 0x1000, 0, 0, code_end, code_end, 0x4000};
		std::ofstream            out(dir_ / "eboot.bin", std::ios::binary);
		out.write(reinterpret_cast<const char*>(&e), sizeof(e));
		out.write(reinterpret_cast<const char*>(&code), sizeof(code));
		out.close();
		std::filesystem::resize_file(dir_ / "eboot.bin", 0x1000 + code_end); // (nothing of it takes room)
		program_.file_name = dir_ / "eboot.bin";
		program_.elf       = std::make_unique<Loader::Elf64>();
		program_.elf->Open(program_.file_name);
		program_.base_vaddr  = reinterpret_cast<uint64_t>(image_);
		program_.mapped_size = size_;
	}
	~Title() {
		Patch::Clear();
		::munmap(image_, size_);
		std::filesystem::remove_all(dir_);
	}
	void FreshInstall() { std::ofstream(File() + ".enabled") << file.name << "\n"; } // the patch is on
	// A start of the title; other: this place (from 1) has another byte; more: the patch files behind Kyty's.
	void Start(size_t other = 0, const std::vector<std::string>& more = {}) {
		Patch::Clear();
		for (const auto& p: file.places) std::copy(p.before.begin(), p.before.end(), image_ + p.at);
		if (other != 0) image_[file.places[other - 1].at + file.places[other - 1].before.size() - 1] ^= 1;
		before_.clear();
		for (const auto& p: file.places) before_.emplace_back(image_ + p.at, image_ + p.at + p.before.size());
		std::vector<std::filesystem::path> files {File()};
		files.insert(files.end(), more.begin(), more.end());
		CHECK(Patch::Apply(files, &program_, {&program_})); // (false would end the title)
	}
	bool In() const {
		return std::all_of(file.places.begin(), file.places.end(), [this](const Place& p) { return std::equal(p.after.begin(), p.after.end(), image_ + p.at); });
	}
	bool Untouched() const {
		for (size_t i = 0; i < file.places.size(); i++) {
			if (!std::equal(before_[i].begin(), before_[i].end(), image_ + file.places[i].at)) return false;
		}
		return true;
	}
	std::string File() const { return (dir_ / (file.id + ".xml")).string(); }
	std::string Beside(const char* name) const { return (dir_ / name).string(); }

	const PatchFile file;

private:
	std::filesystem::path dir_;
	uint8_t*              image_ = nullptr;
	size_t                size_  = 0;
	std::vector<Bytes>    before_;
	Loader::Program       program_;
};

} // namespace

namespace Libs::Graphics {

static std::vector<V2Row> Rows() {
	V2Page p;
	V2PatchRows(p);
	return p.rows;
}
static V2Row Row() {
	const auto rows = Rows();
	CHECK(rows.size() == 1 && !rows[0].label.empty());
	return rows[0];
}
static bool Says(const V2Row& r, const std::string& text) { return r.desc.find(text) != std::string::npos; }

static void OnFromTheStart(Title& title) {
	title.Start();
	CHECK(title.In());
	const auto r = Row();
	CHECK(r.label == title.file.name && r.value == "On" && !r.next && !title.file.note.empty() && Says(r, title.file.note) && Says(r, "works from the next start"));
}
static void AnotherVersion(Title& title) {
	for (const char* version: {"99.999.000", "00.001.000", "1.2"}) {
		g_version = version;
		title.Start();
		CHECK(title.Untouched() && Row().value == "Not applied" && Says(Row(), "Another version of the game?"));
	}
	g_version = title.file.version;
}
static void OtherBytes(Title& title) {
	for (size_t place = 1; place <= title.file.places.size(); place++) { // one wrong byte, and none of its places is written
		title.Start(place);
		CHECK(title.Untouched() && Row().value == "Not applied" && Says(Row(), "the game's code is not what this patch was made for"));
	}
}
static void OffStaysOff(Title& title) {
	title.Start();
	Row().activate();
	CHECK(title.In() && Row().value == "Off at next start" && Row().next);
	SetCheatMessage("");
	for (int start = 0; start < 2; start++) {
		title.Start();
		CHECK(title.Untouched() && Row().value == "Off" && !Row().next);
	}
	Row().activate();
	CHECK(title.Untouched() && Row().value == "On at next start");
	SetCheatMessage("");
	title.Start();
	CHECK(title.In() && Row().value == "On");
}
// The variable against the row: 0 wins, and the row says so. Nothing else that it can hold turns a patch on that is off.
static void TheVariable(Title& title) {
	if (title.file.variable.empty()) return;
	const char* variable = title.file.variable.c_str();
	setenv(variable, "0", 1);
	title.Start();
	CHECK(title.Untouched() && Row().value == "Not applied" && Says(Row(), title.file.variable + "=0"));
	unsetenv(variable);
	title.Start(); // and the choice is as it was
	CHECK(title.In() && Row().value == "On");
	Row().activate();
	SetCheatMessage("");
	for (const char* value: {"0", "1", ""}) {
		setenv(variable, value, 1);
		title.Start();
		CHECK(title.Untouched() && Row().value == "Off");
	}
	title.FreshInstall();
	for (const char* value: {"1", ""}) {
		setenv(variable, value, 1);
		title.Start();
		CHECK(title.In());
	}
	unsetenv(variable);
}

// Beside other patch files: all are used, each row changes its own file, and one that the player's own file has too is that file's.
static void OtherFiles(Title& title) {
	const auto own = title.Beside("own.xml"), decky = title.Beside("decky.json");
	const auto patch = [&](const std::string& name, const std::string& address) {
		std::ofstream(own) << "<Patch><TitleID><ID>" << title.file.id << "</ID></TitleID><Metadata Name=\"" << name << "\" AppVer=\"" << title.file.version
		                   << "\" AppElf=\"eboot.bin\"><PatchList><Line Type=\"bytes\" Address=\"" << address << "\" Value=\"0102\"/></PatchList></Metadata></Patch>";
	};
	const auto selection = [](const std::string& file) {
		std::ifstream in(file + ".enabled");
		return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
	};
	std::ofstream(own + ".enabled") << "Mine\n";
	std::ofstream(decky) << R"({"id":")" << title.file.id << R"(","version":")" << title.file.version << R"(","process":"eboot.bin","mods":[]})";
	patch("Mine", "0x400100");
	title.Start(0, {decky, own});
	CHECK(title.In() && Rows().size() == 2 && Rows()[0].label == title.file.name && Rows()[0].value == "On" && Rows()[1].label == "Mine" && Rows()[1].value == "On");
	Rows()[1].activate();
	CHECK(selection(own).find("Mine\n") == std::string::npos && selection(title.File()).find(title.file.name) != std::string::npos && Rows()[1].value == "Off at next start");
	SetCheatMessage("");
	std::ofstream(own + ".enabled") << "Mine\n"; // the same place: Kyty's stays
	char at[32];
	std::snprintf(at, sizeof(at), "0x%llx", static_cast<unsigned long long>(0x400000 + title.file.places[0].at));
	patch("Mine", at);
	title.Start(0, {own});
	CHECK(title.In() && Rows()[1].value == "Not applied" && Says(Rows()[1], "another patch") && Patch::TakeNotice() == "Mine");
	patch(title.file.name, "0x400100"); // the player's file has the patch itself: one row, and that file decides
	title.Start(0, {own});
	CHECK(title.Untouched() && Row().value == "Off" && Says(Row(), "Kyty's patch of this name is not used"));
	title.Start();
	CHECK(title.In() && Row().value == "On" && !Says(Row(), "is not used"));
}

static void Pictures(Title& title, const char* folder) {
	IMGUI_CHECKVERSION();
	ImGui::CreateContext();
	auto& io = ImGui::GetIO();
	io.IniFilename = nullptr;
	io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
	for (const char* path: {"/usr/share/fonts/TTF/DejaVuSans.ttf", "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", "/usr/share/fonts/noto/NotoSans-Regular.ttf"}) {
		if (std::filesystem::exists(path) && g_menu_font == nullptr) SetGameMenuFont(io.Fonts->AddFontFromFileTTF(path));
	}
	const auto picture = [&](const char* name) {
		for (const auto& [w, h]: {std::pair {1920, 1080}, std::pair {1280, 800}}) {
			io.DisplaySize = {static_cast<float>(w), static_cast<float>(h)};
			SetState(V2SettingsState(static_cast<int>(V2Tab::Patches)));
			for (int i = 0; i < 2; i++) {
				ImGui::NewFrame();
				TvOnly::NewFrame();
				DrawGameMenu({static_cast<uint32_t>(w), static_cast<uint32_t>(h)});
				ImGui::Render();
				if (i == 0) MenuPicture textures(1, 1, 0);
			}
			MenuPicture drawn(w, h, IM_COL32(70, 96, 120, 255));
			SetState({});
			CHECK(drawn.Save(std::string(folder) + "/patches-" + name + "-" + std::to_string(w) + ".bmp"));
		}
	};
	title.FreshInstall();
	title.Start();
	picture("on");
	Row().activate();
	SetCheatMessage("");
	picture("off-next");
	title.FreshInstall();
	setenv(title.file.variable.c_str(), "0", 1);
	title.Start();
	picture("variable");
	unsetenv(title.file.variable.c_str());
	g_version = "99.999.000";
	title.Start();
	picture("version");
	g_version = title.file.version;
}

static void All(PatchFile file, const char* folder) {
	Title title(std::move(file));
	OnFromTheStart(title);
	AnotherVersion(title);
	OtherBytes(title);
	OffStaysOff(title);
	title.FreshInstall();
	OtherFiles(title);
	TheVariable(title);
	if (folder != nullptr) Pictures(title, folder);
}

} // namespace Libs::Graphics

int main(int argc, char** argv) {
	int tested = 0;
	for (const auto& entry: std::filesystem::directory_iterator(KYTY_PATCH_DIR)) {
		const auto path = entry.path().string();
		if (entry.path().extension() != ".xml" || !std::filesystem::exists(path + ".enabled")) continue;
		std::vector<std::string> names;
		for (auto& file: Read(path, &names)) {
			std::printf("%s\n", file.name.c_str());
			Libs::Graphics::All(std::move(file), argc > 1 ? argv[1] : nullptr);
			tested++;
		}
		// What is on from the start, as the run script puts it there, is a patch of the file.
		std::istringstream enabled(TextOf(path + ".enabled"));
		for (std::string line; std::getline(enabled, line);) CHECK(line.empty() || line[0] == '#' || std::ranges::find(names, line) != names.end());
	}
	CHECK(tested > 0);
	std::printf("menu_patches_tests: ok, %d patches\n", tested);
	std::fflush(stdout);
	_exit(0);
}
