// The QSSR library as a file (picture/upscale/qssr/library.h): what is taken for a known build, and the copy Kyty keeps. Every library here is made up;
// the real one is never part of a test.
#include "graphics/picture/upscale/qssr/library.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <set>
#include <string>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>
#include <zarchive/zarchivewriter.h>

#include "graphics/picture/base/ownedFd.h"
#include "loader/elf.h"
#include "picture/check.h"

namespace {
using namespace Picture::Upscale::Qssr;
namespace fs = std::filesystem;
using Bytes  = std::vector<uint8_t>;
using Step   = Taken::Step;
using Is     = Loaded::State;

// ---- Made-up libraries ----
constexpr size_t kCodeAt = 0x400, kDataAt = 0x600, kModuleAt = 32 + 3 * 32; // in the file; the module's headers after the SELF's and three segments

struct Options {
	std::string text       = "1.2.3.4 build 5";
	uint8_t     content_id = 0; // what differs between two games with the same library
	uint8_t     filler     = 0x11;
};
template <class T>
void Put(Bytes* file, size_t at, const T& value) {
	std::memcpy(file->data() + at, &value, sizeof(value));
}
// A SELF with code (0x180 bytes), a part without bytes in the file, and data (0x80 bytes) that holds the build text.
Bytes Library(const Options& o = {}) {
	using namespace Loader;
	Bytes      file(kDataAt + 0x80 + 0x20, 0);
	SelfHeader self {};
	const uint8_t ident[12] = {0x54, 0x14, 0xf5, 0xee, 0x10, 1, 1, 0x12, 1, 1, 0, 0x10};
	std::memcpy(self.ident, ident, sizeof(ident));
	self.file_size    = kDataAt + 0x80;
	self.segments_num = 3;
	self.unknown      = 0x32;
	Put(&file, 0, self);
	Put(&file, 32, SelfSegment {0x110004, 0x3c0, 0x20, 0x20}); // (digests: no bytes of the module)
	Put(&file, 64, SelfSegment {0x2804, kCodeAt, 0x180, 0x180});
	Put(&file, 96, SelfSegment {0x202804, kDataAt, 0x80, 0x80});
	Elf64_Ehdr elf {};
	std::memcpy(elf.e_ident, "\x7f" "ELF\x02\x01\x01\x09\x02", 9);
	elf.e_type      = ET_DYNAMIC;
	elf.e_machine   = EM_X86_64;
	elf.e_version   = 1;
	elf.e_phoff     = sizeof(Elf64_Ehdr);
	elf.e_ehsize    = sizeof(Elf64_Ehdr);
	elf.e_phentsize = sizeof(Elf64_Phdr);
	elf.e_phnum     = 4;
	Put(&file, kModuleAt, elf);
	const Elf64_Phdr programs[] = {{PT_LOAD, PF_X, 0x4000, 0, 0, 0x180, 0x180, 0x4000},
	                               {PT_LOAD, PF_R, 0x8000, 0x4000, 0x4000, 0, 0x100, 0x4000},
	                               {PT_OS_RELRO, PF_R | PF_W, 0xc000, 0x8000, 0x8000, 0x80, 0x100, 0x4000},
	                               {PT_DYNAMIC, PF_R, 0xc000, 0x8000, 0x8000, 0x10, 0x10, 8}};
	Put(&file, kModuleAt + sizeof(elf), programs);
	file[0x390] = o.content_id;
	std::fill_n(file.begin() + kCodeAt, 0x180, o.filler);
	std::copy(o.text.begin(), o.text.end(), file.begin() + kDataAt + 8);
	return file;
}
constexpr size_t ProgramAt(size_t i) {
	return kModuleAt + sizeof(Loader::Elf64_Ehdr) + i * sizeof(Loader::Elf64_Phdr);
}
Bytes With(Bytes file, size_t at, uint8_t value) {
	file.at(at) = value;
	return file;
}
KnownBuild BuildOf(const Bytes& file, int rank = 1) { // the row that a table would have for it
	auto found = Recognise(file, {});
	CHECK(found.verdict == Verdict::UnknownBuild);
	found.build.rank                = rank;
	found.build.tested              = true;
	found.build.may_stay_unanswered = {"abc"};
	found.build.weights_at          = 0x4000;
	found.build.weights_bytes       = 0x100;
	return found.build;
}
std::string CopyName(const KnownBuild& build) {
	return build.checksum.substr(0, 12) + ".prx";
}

// ---- A folder of the test's own ----
struct Place {
	fs::path root;
	Place() {
		std::string name = (fs::temp_directory_path() / "kyty-qssr-XXXXXX").string();
		CHECK(mkdtemp(name.data()) != nullptr);
		root = name;
	}
	~Place() {
		std::error_code ec;
		fs::remove_all(root, ec);
	}
	[[nodiscard]] fs::path Folder() const { return root / "share" / "qssr"; }
	[[nodiscard]] fs::path Copy(const KnownBuild& build) const { return Folder() / CopyName(build); }
};
void WriteFile(const fs::path& path, const Bytes& bytes) {
	fs::create_directories(path.parent_path());
	std::ofstream(path, std::ios::binary | std::ios::trunc).write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}
void WriteText(const fs::path& path, const std::string& text) {
	WriteFile(path, Bytes(text.begin(), text.end()));
}
Bytes ReadFile(const fs::path& path) {
	std::ifstream in(path, std::ios::binary);
	return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}
std::string ReadText(const fs::path& path) {
	const Bytes bytes = ReadFile(path);
	return {bytes.begin(), bytes.end()};
}
fs::path Game(const Place& place, const std::string& name, const Bytes& library, const std::string& folder = "") {
	WriteFile(place.root / name / folder / kLibraryName, library);
	return place.root / name;
}
std::set<std::string> Names(const fs::path& folder) {
	std::set<std::string> out;
	for (const auto& e: fs::directory_iterator(folder)) out.insert(e.path().filename().string());
	return out;
}
unsigned Rights(const fs::path& path) {
	struct stat st {};
	CHECK(lstat(path.c_str(), &st) == 0);
	return st.st_mode & 0777u;
}
bool Holds(const std::string& text, const std::string& part) {
	return text.find(part) != std::string::npos;
}

// ---- Recognising ----
PICTURE_TEST(QssrKnownBuild) {
	const Bytes file  = Library();
	const auto  build = BuildOf(file, 7);
	const auto  found = Recognise(file, {BuildOf(Library({.text = "1.2.3.4 build 6"})), build});
	CHECK(found.verdict == Verdict::Known && found.reason.empty());
	CHECK(found.build.rank == 7 && found.build.build_text == "1.2.3.4 build 5" && found.build.may_stay_unanswered.size() == 1);
	// Made by a program apart from this one, by the words of beta/qssr/README.md.
	CHECK(build.checksum == "872139bdb65352f2206892385aa0a641a2bc587675ff4a3a09366e94a1bd9188");
}
PICTURE_TEST(QssrChecksumIsOfTheModuleAlone) {
	const auto build = BuildOf(Library());
	CHECK(BuildOf(Library({.content_id = 9})).checksum == build.checksum);                  // another game's SELF header
	CHECK(BuildOf(With(Library(), 0x3c4, 1)).checksum == build.checksum);                   // its digests
	CHECK(BuildOf(With(Library(), ProgramAt(0) + 4, 7)).checksum != build.checksum);        // access rights
	CHECK(BuildOf(With(Library(), ProgramAt(1) + 17, 0x41)).checksum != build.checksum);    // the address of a part without bytes
	CHECK(BuildOf(With(Library(), kModuleAt + 24, 0x10)).checksum != build.checksum);       // the start function
	CHECK(BuildOf(With(Library(), kCodeAt + 5, 0)).checksum != build.checksum);
	CHECK(BuildOf(With(Library(), kDataAt + 0x7f, 1)).checksum != build.checksum);
}
PICTURE_TEST(QssrUnknownAndChanged) {
	const std::vector table = {BuildOf(Library())};
	const auto        other = Recognise(Library({.text = "1.2.3.4 build 61"}), table);
	CHECK(other.verdict == Verdict::UnknownBuild && other.build.build_text == "1.2.3.4 build 61" && Holds(other.reason, "1.2.3.4 build 61"));
	CHECK(other.build.may_stay_unanswered.empty());
	const auto changed = Recognise(With(Library(), kCodeAt, 0), table);
	CHECK(changed.verdict == Verdict::UnknownBuild && changed.build.changed && !changed.build.tested && changed.build.checksum != table[0].checksum);
	CHECK(Holds(changed.reason, "1.2.3.4 build 5") && Holds(changed.reason, "changed") && changed.build.may_stay_unanswered.empty() && !other.build.changed);
	CHECK(Recognise(With(Library(), ProgramAt(0) + 4, 7), table).build.changed);
	for (const char* none: {"", "1.2.3 build 5", "1.2.3.4 build ", ".1.2.3 build 5", "a build x"}) {
		const auto found = Recognise(Library({.text = none}), table);
		CHECK(found.verdict == Verdict::UnknownBuild && found.build.build_text.empty() && !found.reason.empty());
	}
}
PICTURE_TEST(QssrEncrypted) {
	const std::vector table = {BuildOf(Library())};
	Bytes             file  = With(Library(), 64, 0x06); // the code's segment type 0x2804, with bit 1
	CHECK(Recognise(file, table).verdict == Verdict::Encrypted);
	std::fill(file.begin() + kModuleAt, file.end(), 0xee); // nothing behind the table of segments is looked at
	CHECK(Recognise(file, table).verdict == Verdict::Encrypted);
}
PICTURE_TEST(QssrCutShortAnywhere) {
	const Bytes       whole = Library();
	const std::vector table = {BuildOf(whole)};
	for (size_t size = 0; size < kDataAt + 0x80; size++) { // (the file goes on after that, with what is not part of the SELF)
		const auto found = Recognise(std::span(whole).first(size), table);
		CHECK(found.verdict == Verdict::Damaged && !found.reason.empty());
	}
	CHECK(Recognise(std::span(whole).first(kDataAt + 0x80), table).verdict == Verdict::Known);
}
// Any one byte of the headers, with values that break lengths: never a read outside the file (the tests run with the sanitizers too), never "known".
PICTURE_TEST(QssrDamagedHeaders) {
	const Bytes       whole = Library();
	const std::vector table = {BuildOf(whole)};
	for (size_t at = 0; at < ProgramAt(4); at++) {
		for (const uint8_t value: {uint8_t {0}, uint8_t {1}, uint8_t {0x7f}, uint8_t {0xff}}) {
			const Bytes file  = With(whole, at, value);
			const auto  found = Recognise(file, table);
			CHECK((found.verdict == Verdict::Known) == found.reason.empty());
			if (at >= kModuleAt && value != whole[at]) CHECK(found.verdict != Verdict::Known);
		}
	}
	Bytes twice = whole; // the digests' segment says that it has the code's bytes too
	Put(&twice, 32, Loader::SelfSegment {0x2804, kCodeAt, 0x180, 0x180});
	CHECK(Holds(Recognise(twice, table).reason, "one that has its own"));
	CHECK(Holds(Recognise(With(whole, 64, 0x0c), table).reason, "compressed"));
	CHECK(Recognise(With(whole, 65, 0x20), table).verdict == Verdict::Damaged); // no bytes for the code
	CHECK(Recognise(Bytes(kMostBytes + 1, 0), table).verdict == Verdict::Damaged);
	CHECK(Recognise({}, table).verdict == Verdict::Damaged);
}

// ---- The table of known builds ----
PICTURE_TEST(QssrTableAsShipped) {
	const auto known = ReadKnownBuilds(KYTY_QSSR_KNOWN_BUILDS);
	CHECK(known.error.empty() && !known.builds.empty());
}
PICTURE_TEST(QssrTableRefused) {
	const Place       place;
	const fs::path    file = place.root / "known-builds.json";
	const std::string sum(64, 'a'), other = std::string(12, 'a') + std::string(52, 'b');
	const auto        row   = [](const std::string& checksum, const std::string& rest) { return R"({"checksum":")" + checksum + "\"," + rest + "}"; };
	const auto        table = [](const std::string& rows) { return R"({"schema":"kyty-qssr-builds","builds":[)" + rows + "]}"; };
	const std::string place_of = R"("weights":{"at":16384,"bytes":256},)";
	const std::string good     = place_of + R"("build":"1.2.3.4 build 5","rank":3,"may_stay_unanswered":["x"])";
	const auto        read  = [&file](const std::string& text) {
		WriteText(file, text);
		return ReadKnownBuilds(file);
	};
	CHECK(ReadKnownBuilds(file).error.size() > 5); // (not there)
	const auto fine = read(table(row(sum, good)));
	CHECK(fine.error.empty() && fine.builds.size() == 1 && fine.builds[0].rank == 3 && fine.builds[0].may_stay_unanswered[0] == "x");
	CHECK(fine.builds[0].weights_at == 16384 && fine.builds[0].weights_bytes == 256);
	for (const std::string& bad: {std::string(), std::string("{"), std::string("[]"), table(""), R"({"builds":[)" + row(sum, good) + "]}",
	                              table(row(sum.substr(1), good)), table(row(std::string(64, 'A'), good)), table(row(sum, good) + "," + row(other, good)),
	                              table(row(sum, place_of + R"("build":"new","rank":3,"may_stay_unanswered":[])")),
	                              table(row(sum, place_of + R"("build":"1.2.3.4 build 5","rank":-1,"may_stay_unanswered":[])")),
	                              table(row(sum, place_of + R"("build":"1.2.3.4 build 5","rank":"3","may_stay_unanswered":[])")),
	                              table(row(sum, place_of + R"("build":"1.2.3.4 build 5","rank":3)")),
	                              table(row(sum, place_of + R"("build":"1.2.3.4 build 5","rank":3,"may_stay_unanswered":[7])")), table("7"),
	                              table(row(sum, R"("build":"1.2.3.4 build 5","rank":3,"may_stay_unanswered":[])")),
	                              table(row(sum, R"("weights":{"at":1,"bytes":0},"build":"1.2.3.4 build 5","rank":3,"may_stay_unanswered":[])")),
	                              table(row(sum, good)) + std::string(70'000, ' ')}) {
		const auto known = read(bad);
		CHECK(!known.error.empty() && known.builds.empty());
	}
}

// ---- Taking it out of a game ----
PICTURE_TEST(QssrTakenFromFolders) {
	const Place place;
	const Bytes library = Library();
	const auto  build   = BuildOf(library);
	const Store store(place.Folder(), {build});
	CHECK(store.Load().state == Is::NoCopy);
	CHECK(!fs::exists(place.Folder())); // (looking makes nothing)

	CHECK(store.TakeFrom(place.root / "none", How::GameStart).step == Step::Failed);
	CHECK(store.TakeFrom(Game(place, "backported", library, "fakelib"), How::LookedFor).step == Step::NotThere);
	fs::create_directories(place.root / "odd" / kLibraryName); // a folder of that name
	CHECK(store.TakeFrom(place.root / "odd", How::GameStart).step == Step::NotThere);
	CHECK(!fs::exists(place.Folder()));

	const auto taken = store.TakeFrom(Game(place, "game", library), How::GameStart);
	CHECK(taken.step == Step::Stored && taken.found.verdict == Verdict::Known && taken.reason.empty());
	CHECK(Rights(place.Folder()) == 0700 && Rights(place.Copy(build)) == 0600 && Rights(place.Folder() / "state.json") == 0600);
	CHECK(ReadFile(place.Copy(build)) == library);
	CHECK(ReadText(place.Folder() / "CACHEDIR.TAG").starts_with("Signature: 8a477f597d28d172789f06886806bc55\n"));
	const std::string state = ReadText(place.Folder() / "state.json");
	CHECK(Holds(state, build.checksum) && Holds(state, build.build_text) && Holds(state, "game start"));
	CHECK(!Holds(state, place.root.filename().string())); // where it came from is written nowhere

	fs::remove_all(place.root / "game"); // the game may go
	const auto loaded = store.Load();
	CHECK(loaded.state == Is::Ready && loaded.reason.empty());
	CHECK(loaded.library->bytes == library && loaded.library->build.checksum == build.checksum && loaded.library->build.may_stay_unanswered.size() == 1);
	CHECK(store.TakeFrom(Game(place, "second", Library({.content_id = 9}), "sce_module"), How::GameStart).step == Step::AlreadyThere);
	CHECK(ReadFile(place.Copy(build)) == library);
}
PICTURE_TEST(QssrBothPlacesAndTheOverlay) {
	const Place place;
	const Bytes library = Library();
	const Store store(place.Folder(), {BuildOf(library)});
	Game(place, "game", With(library, kCodeAt, 0));
	CHECK(store.TakeFrom(place.root / "game", How::GameStart).found.build.changed);
	CHECK(store.TakeFrom(Game(place, "game", library, "sce_module"), How::GameStart).step == Step::Stored); // the good one of two
	fs::remove_all(place.Folder());
	// What lies in the game's overlay is what the game gets.
	const fs::path other = Game(place, "other", With(library, kCodeAt, 0));
	WriteText(other / "sce_sys" / "param.json", R"({"titleId":"TEST00001"})");
	WriteFile(place.root / "TEST00001.overlay" / kLibraryName, library);
	CHECK(store.TakeFrom(other, How::LookedFor).step == Step::Stored);
}
PICTURE_TEST(QssrTakenFromAnArchive) {
	const Place    place;
	const Bytes    library = Library();
	const Store    store(place.Folder(), {BuildOf(library)});
	const auto     pack = [&place](const char* name, const char* folder, const Bytes& bytes) {
		const fs::path path = place.root / name;
		std::ofstream  out(path, std::ios::binary);
		ZArchiveWriter writer([](int32_t, void*) {}, [](const void* data, size_t size, void* to) {
			static_cast<std::ofstream*>(to)->write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
		}, &out);
		const std::string member = std::string(folder) + kLibraryName;
		CHECK(writer.MakeDir("sce_module", true) && writer.MakeDir("fakelib", true) && writer.StartNewFile(member.c_str()));
		writer.AppendData(bytes.data(), bytes.size());
		writer.Finalize();
		return path;
	};
	CHECK(store.TakeFrom(pack("backported.zar", "fakelib/", library), How::LookedFor).step == Step::NotThere);
	CHECK(store.TakeFrom(pack("game.zar", "sce_module/", library), How::LookedFor).step == Step::Stored);
	CHECK(Holds(ReadText(place.Folder() / "state.json"), "looked for"));
	fs::path root = pack("root.zar", "", library);
	root += "!";
	CHECK(store.TakeFrom(root, How::GameStart).step == Step::AlreadyThere);
	WriteText(place.root / "broken.zar", "no archive");
	CHECK(store.TakeFrom(place.root / "broken.zar", How::LookedFor).step == Step::Failed);
}
PICTURE_TEST(QssrRefusedIsNotStored) {
	const Place place;
	const Bytes library = Library();
	const Store store(place.Folder(), {BuildOf(library)});
	const std::pair<Bytes, Verdict> refused[] = {{Library({.text = "1.2.3.4 build 6"}), Verdict::UnknownBuild},
	                                             {With(library, kCodeAt, 0), Verdict::UnknownBuild},
	                                             {Bytes(library.begin(), library.begin() + 0x500), Verdict::Damaged},
	                                             {Bytes(), Verdict::Damaged},
	                                             {Bytes(kMostBytes + 1, 0), Verdict::Damaged},
	                                             {With(library, 64, 0x06), Verdict::Encrypted}};
	for (const auto& [bytes, verdict]: refused) {
		const auto taken = store.TakeFrom(Game(place, "game", bytes), How::LookedFor);
		CHECK(taken.step == Step::Refused && taken.found.verdict == verdict && !taken.reason.empty());
	}
	CHECK(Names(place.Folder()) == std::set<std::string>({"state.json"})); // (why, and nothing of the file)
}
// What the menu goes by: the last file that was of no use is remembered for other games, for as long as there is no copy and this Kyty does not know it.
PICTURE_TEST(QssrWhatIsKnownOfTheCopy) {
	const Place place;
	const Bytes library = Library(), other = Library({.text = "1.2.3.4 build 6"});
	const auto  build = BuildOf(library);
	const Store store(place.Folder(), {build});
	const auto  is = [&](Copy copy, const std::string& detail = "") { return store.Facts("a") == CopyFacts {.copy = copy, .detail = detail}; };
	CHECK(is(Copy::None) && !fs::exists(place.Folder()));
	(void)store.TakeFrom(Game(place, "game", other), How::GameStart);
	CHECK(is(Copy::UnknownBuild, "1.2.3.4 build 6"));
	CHECK(Store(place.Folder(), {build, BuildOf(other)}).Facts("a").copy == Copy::None); // (a later Kyty: it needs the game once more)
	(void)store.TakeFrom(Game(place, "game", With(library, kCodeAt, 0)), How::GameStart);
	CHECK(is(Copy::UnknownBuild, "1.2.3.4 build 5, changed"));
	CHECK(Store(place.Folder(), {build}, Untested::Take).Facts("a").copy == Copy::None); // (the player allows it now: it needs the game once more)
	(void)store.TakeFrom(Game(place, "game", Bytes(library.begin(), library.begin() + 0x500)), How::GameStart);
	CHECK(is(Copy::Damaged));
	(void)store.TakeFrom(Game(place, "game", With(library, 64, 0x06)), How::GameStart);
	CHECK(is(Copy::Encrypted));
	const auto before = ReadText(place.Folder() / "state.json");
	(void)store.TakeFrom(Game(place, "game", With(library, 64, 0x06)), How::GameStart);
	CHECK(ReadText(place.Folder() / "state.json") == before); // (nothing new: not written)

	const fs::path game = Game(place, "game", library);
	CHECK(store.TakeFrom(game, How::GameStart).step == Step::Stored && is(Copy::Unchecked) && !Holds(ReadText(place.Folder() / "state.json"), "refused"));
	(void)store.TakeFrom(Game(place, "another", other), How::GameStart);
	CHECK(is(Copy::Unchecked)); // (there is a copy: what another game brings is no reason)
	ContextSizes sizes {0, 0, "a", {}};
	CHECK(store.KeepContextSizes(build.checksum, sizes).empty() && is(Copy::Refused) && store.Facts("b").copy == Copy::Unchecked); // (another Kyty looks again)
	sizes.dispatch_rule = kDispatchRule;
	CHECK(store.KeepContextSizes(build.checksum, sizes).empty() && is(Copy::Ready));
	CHECK(store.Mark("TEST00001").empty() && store.Facts("a").bad_end.size() == 20 && store.Facts("a").copy == Copy::Ready);
	CHECK(store.ClearMark().empty() && is(Copy::Ready));
	WriteFile(place.Copy(build), {1});
	CHECK(store.Facts("a").copy == Copy::Unusable && !store.Facts("a").detail.empty());
}

// ---- The copy ----
PICTURE_TEST(QssrCopyIsCheckedBeforeUse) {
	const Place    place;
	const Bytes    library = Library();
	const auto     build   = BuildOf(library);
	const Store    store(place.Folder(), {build});
	const fs::path game = Game(place, "game", library), copy = place.Copy(build);
	const auto     unusable = [&store](const char* why) {
		const auto loaded = store.Load();
		CHECK(loaded.state == Is::Unusable && !loaded.library && Holds(loaded.reason, why));
	};
	CHECK(store.TakeFrom(game, How::GameStart).step == Step::Stored);
	WriteFile(copy, With(library, kCodeAt, 0));
	unusable("another checksum");
	WriteFile(copy, Bytes(library.begin(), library.begin() + 0x500));
	unusable("cut short");
	WriteFile(copy, Bytes(kMostBytes + 1, 0));
	unusable("too large");
	CHECK(store.TakeFrom(game, How::GameStart).step == Step::Stored); // the next start of the game puts it right
	CHECK(store.Load().state == Is::Ready);
	// A link in its place, even to the same bytes: what it leads to is not Kyty's.
	WriteFile(place.root / "elsewhere", library);
	fs::remove(copy);
	fs::create_symlink(place.root / "elsewhere", copy);
	unusable("link");
	CHECK(store.TakeFrom(game, How::GameStart).step == Step::Stored && !fs::is_symlink(copy));
	CHECK(ReadFile(place.root / "elsewhere") == library && Rights(copy) == 0600);
	fs::remove(copy);
	CHECK(mkfifo(copy.c_str(), 0600) == 0); // (does not wait for a writer)
	unusable("no file");
}
// What is in the folder when the power went while a file was written, between the copy and its entry, or before a copy too many was deleted.
PICTURE_TEST(QssrPowerLoss) {
	const Place    place;
	const Bytes    library = Library();
	const auto     build   = BuildOf(library);
	const Store    store(place.Folder(), {build});
	const fs::path game = Game(place, "game", library), unfinished = place.Copy(build).string() + ".tmp";
	WriteFile(unfinished, Bytes(library.begin(), library.begin() + 0x500)); // while it was written
	WriteFile(place.Folder() / "0123456789ab.prx.tmp", {1});                // ... and one of another build
	CHECK(store.Load().state == Is::NoCopy);
	CHECK(store.TakeFrom(game, How::GameStart).step == Step::Stored);
	CHECK((Names(place.Folder()) == std::set<std::string> {CopyName(build), "CACHEDIR.TAG", "state.json"}));
	fs::remove(place.Folder() / "state.json"); // after the copy, before its entry
	CHECK(store.Load().state == Is::Ready);
	CHECK(store.TakeFrom(game, How::GameStart).step == Step::Stored);
	CHECK(store.TakeFrom(game, How::GameStart).step == Step::AlreadyThere);
	for (const char* name: {"state.json", "CACHEDIR.TAG"}) { // while one of these was written
		fs::remove(place.Folder() / name);
		WriteText(place.Folder() / (std::string(name) + ".tmp"), "{");
	}
	fs::remove(place.Copy(build)); // (the tag is written before the copy: without the one there is not the other)
	CHECK(store.TakeFrom(game, How::GameStart).step == Step::Stored);
	CHECK((Names(place.Folder()) == std::set<std::string> {CopyName(build), "CACHEDIR.TAG", "state.json"}));
	for (const char* name: {"000000000000.prx", "000000000001.prx", "000000000002.prx"}) WriteFile(place.Folder() / name, {1}); // three more: one too many
	CHECK(store.TakeFrom(game, How::GameStart).step == Step::AlreadyThere);
	CHECK(Names(place.Folder()).size() == 5 && store.Load().state == Is::Ready);
}
PICTURE_TEST(QssrThreeBuildsAtMost) {
	const Place             place;
	std::vector<KnownBuild> builds;
	std::vector<Bytes>      files;
	for (const int rank: {5, 2, 4, 3, 1}) {
		files.push_back(Library({.text = "1.2.3.4 build " + std::to_string(rank)}));
		builds.push_back(BuildOf(files.back(), rank));
	}
	const Store store(place.Folder(), builds);
	const auto  take = [&](size_t i) { return store.TakeFrom(Game(place, "game", files[i]), How::GameStart).step; };
	const auto  has  = [&](size_t i) { return fs::exists(place.Copy(builds[i])); };
	CHECK(take(0) == Step::Stored && take(1) == Step::Stored && take(2) == Step::Stored);
	CHECK(store.Load().library->build.rank == 5);
	CHECK(take(3) == Step::Stored && has(0) && !has(1) && has(2) && has(3)); // rank 2 has gone
	CHECK(!Holds(ReadText(place.Folder() / "state.json"), builds[1].checksum));
	CHECK(take(4) == Step::Outranked && !has(4));
	// The best one is damaged: the next is used, and that is said.
	WriteFile(place.Copy(builds[0]), {1, 2, 3});
	const auto loaded = store.Load();
	CHECK(loaded.state == Is::Ready && loaded.library->build.rank == 4 && Holds(loaded.reason, "1.2.3.4 build 5"));
	// Copies that this Kyty does not know (a later one stored them) make room first, and are never used.
	const Store older(place.Folder(), {builds[1]});
	CHECK(older.Load().state == Is::NoCopy);
	CHECK(older.TakeFrom(Game(place, "game", files[1]), How::GameStart).step == Step::Stored && has(1));
	CHECK(older.Load().library->build.rank == 2);
}

// ---- state.json ----
// Builds that are not in the table, where Kyty may try them (Untested::Take).
PICTURE_TEST(QssrUntestedIsTaken) {
	const Place      place;
	const Bytes      library = Library(), sixth = Library({.text = "1.2.3.4 build 6"}), tenth = Library({.text = "1.2.3.4 build 10"});
	const Bytes      nameless = Library({.text = ""}), newer = Library({.text = "1.2.10.4 build 1"});
	const auto       known    = BuildOf(library);
	const Store      store(place.Folder(), {known}, Untested::Take, "a"), strict(place.Folder(), {known});
	const auto       take = [&](const Bytes& file) { return store.TakeFrom(Game(place, "game", file), How::GameStart); };
	const auto       sum  = [](const Bytes& file) { return BuildOf(file).checksum; };
	const auto       best = [&] { return store.Load().library->build.checksum; };
	const auto       has  = [&](const Bytes& file) { return fs::exists(place.Copy(BuildOf(file))); };
	const auto       says = [&](const Bytes& file, uint32_t rule) { return store.KeepContextSizes(sum(file), {1, 0, "a", {}, rule}).empty(); };
	const auto       is   = [&](Copy copy, const std::string& untested, const std::string& detail = "") {
        return store.Facts("a") == CopyFacts {.copy = copy, .detail = detail, .untested = untested};
	};
	const auto first = take(sixth);
	CHECK(first.step == Step::Stored && first.found.verdict == Verdict::UnknownBuild && !first.found.build.tested);
	CHECK(is(Copy::Unchecked, "1.2.3.4 build 6") && !store.Load().library->build.tested && best() == sum(sixth) && take(sixth).step == Step::AlreadyThere);
	// The switch off: not used, and not stored.
	CHECK(strict.Load().state == Is::NoCopy && !strict.KeepContextSizes(sum(sixth), {1, 0, "a", {}}).empty());
	CHECK(strict.TakeFrom(Game(place, "game", tenth), How::GameStart).step == Step::Refused && !has(tenth) && strict.Facts("a").copy == Copy::UnknownBuild);
	CHECK(is(Copy::Unchecked, "1.2.3.4 build 6")); // (what that one refused does not matter here)

	// Among those that nobody has looked at the higher number, as a number; then one with a yes, and last one with a no.
	CHECK(take(tenth).step == Step::Stored && best() == sum(tenth));
	CHECK(take(nameless).step == Step::Stored && best() == sum(tenth) && store.Load(sum(nameless)).library->build.build_text.empty());
	CHECK(says(sixth, kDispatchRule) && best() == sum(sixth) && is(Copy::Ready, "1.2.3.4 build 6"));
	CHECK(says(sixth, 0) && best() == sum(tenth));
	CHECK(says(tenth, 0) && best() == sum(nameless) && is(Copy::Unchecked, "without a name"));
	CHECK(says(nameless, 0) && best() == sum(tenth) && is(Copy::Refused, "1.2.3.4 build 10"));
	CHECK(store.KeepWhy(sum(tenth), "a", "start: it lacks something").empty() && is(Copy::Refused, "1.2.3.4 build 10", "start: it lacks something"));
	CHECK(store.KeepWhy(sum(tenth), "b", "not this one").empty() && is(Copy::Refused, "1.2.3.4 build 10", "start: it lacks something")); // (that Kyty gave no answer)
	const Store later(place.Folder(), {known}, Untested::Take, "b");
	CHECK(says(tenth, kDispatchRule) && is(Copy::Ready, "1.2.3.4 build 10") && later.Facts("b").copy == Copy::Unchecked && later.Load().dispatch_rule == 0); // (nor its yes)
	std::string error;
	CHECK(later.BeginLook("b", &error) == Store::Look::Yes && error.empty());
	CHECK(says(tenth, 0) && later.Load().library->build.checksum == sum(tenth) && later.Facts("b").copy == Copy::Unchecked); // (another Kyty begins anew)
	CHECK(later.KeepContextSizes(sum(tenth), {1, 0, "b", {}}).empty() && later.Load().library->build.checksum == sum(sixth));
	CHECK(says(tenth, 0) && says(tenth, kDispatchRule) && store.KeepWhy(sum(tenth), "a", "no").empty() && is(Copy::Ready, "1.2.3.4 build 10")); // (a yes has no such reason)

	// Three at most: the last in order goes, and one that would be the last is not stored.
	CHECK(take(newer).step == Step::Stored && has(newer) && has(tenth) && has(sixth) && !has(nameless) && best() == sum(tenth));
	CHECK(take(nameless).step == Step::Outranked && !has(nameless)); // (its no is remembered: it does not come back to be looked at once more)
	CHECK(take(Library({.text = "1.2.3.4 build 2"})).step == Step::Stored && !has(sixth) && take(sixth).step == Step::Outranked);

	// A file that is not what its name says is passed over, and that is told.
	WriteFile(place.Copy(BuildOf(tenth)), Bytes(tenth.begin(), tenth.begin() + 0x500));
	CHECK(best() == sum(newer) && Holds(store.Load().reason, "an untested version") && store.Load(sum(tenth)).state != Is::Ready);
	CHECK(!store.KeepContextSizes(sum(tenth), {1, 0, "a", {}}).empty());
	WriteFile(place.Copy(BuildOf(tenth)), {1, 2, 3});
	CHECK(best() == sum(newer));

	// A tested one always goes first, whatever the look said, and beside it none is stored.
	CHECK(take(library).step == Step::Stored && best() == known.checksum && is(Copy::Unchecked, ""));
	CHECK(says(newer, kDispatchRule) && says(library, 0) && best() == known.checksum && is(Copy::Refused, ""));
	const auto late = take(sixth);
	CHECK(late.step == Step::Outranked && Holds(late.reason, "tested") && !has(sixth) && take(library).step == Step::AlreadyThere);
	WriteFile(place.Copy(known), {1});
	CHECK(best() == sum(newer) && is(Copy::Ready, "1.2.10.4 build 1") && Holds(store.Load().reason, "1.2.3.4 build 5"));
	fs::remove(place.Copy(BuildOf(tenth)));
	CHECK(take(sixth).step == Step::Stored && best() == sum(newer)); // (a tested copy that is broken is no reason)
	CHECK(take(library).step == Step::Stored && best() == known.checksum);
}
// A changed file is the player's matter: it is used as any build that nobody has tested, and told of.
PICTURE_TEST(QssrChangedIsTaken) {
	const Place place;
	const Bytes library = Library(), changed = With(library, kCodeAt, 0), twice = With(changed, kCodeAt + 1, 0);
	const auto  known = BuildOf(library);
	const Store store(place.Folder(), {known}, Untested::Take, "a"), strict(place.Folder(), {known});
	const auto  take  = [&](const Bytes& file) { return store.TakeFrom(Game(place, "game", file), How::GameStart); };
	const auto  sum   = [](const Bytes& file) { return BuildOf(file).checksum; };
	const auto  is    = [&](const Bytes& file, uint32_t rule) {
        const auto loaded = store.Load();
        return loaded.state == Is::Ready && loaded.library->bytes == file && loaded.library->build.checksum == sum(file) && loaded.library->build.changed && !loaded.library->build.tested &&
               loaded.dispatch_rule == rule && Names(place.Folder()) == std::set<std::string> {CopyName(BuildOf(file)), "CACHEDIR.TAG", "state.json"};
	};
	const auto first = take(changed);
	CHECK(first.step == Step::Stored && Holds(first.found.reason, "changed") && is(changed, 0));
	CHECK((store.Facts("a") == CopyFacts {.copy = Copy::Unchecked, .untested = "1.2.3.4 build 5, changed"}));
	CHECK(store.KeepContextSizes(sum(changed), {1, 0, "a", {}, kDispatchRule}).empty() && is(changed, kDispatchRule) && store.Facts("a").copy == Copy::Ready);
	CHECK(strict.Load().state == Is::NoCopy); // (who wants the tested ones alone has it so)
	// Changed where it lies: it is used all the same, without the yes that was for the other bytes.
	CHECK(store.NameChanged().empty());
	WriteFile(place.Copy(BuildOf(changed)), twice);
	CHECK(store.Load().state == Is::Unusable && Holds(store.Load().reason, "another checksum"));
	const auto named = store.NameChanged();
	CHECK(named.size() == 1 && named[0].from == CopyName(BuildOf(changed)) && named[0].to == CopyName(BuildOf(twice)) && named[0].error.empty() && Holds(named[0].reason, "another checksum"));
	CHECK(is(twice, 0) && store.KeepContextSizes(sum(twice), {1, 0, "a", {}, kDispatchRule}).empty() && is(twice, kDispatchRule));
	// The tested one goes before it. Changed in its turn it is one more untested copy, until a game brings it as it was.
	CHECK(take(library).step == Step::Stored && store.Load().library->build.tested);
	fs::remove(place.Copy(BuildOf(twice)));
	WriteFile(place.Copy(known), changed);
	CHECK(strict.NameChanged().empty() && strict.Load().state == Is::Unusable && ReadFile(place.Copy(known)) == changed); // (nothing is renamed then)
	CHECK(store.NameChanged().size() == 1);
	CHECK(is(changed, 0)); // (the yes that it once had went with its copy: it is looked at again)
	CHECK(take(library).step == Step::Stored && store.Load().library->build.tested);
	// Two copies with the same bytes become one.
	CHECK(store.KeepContextSizes(sum(changed), {1, 0, "a", {}, kDispatchRule}).empty());
	WriteFile(place.Copy(known), changed);
	CHECK(store.NameChanged().size() == 1 && is(changed, kDispatchRule));
	// One under the name of another that has a wrong name too: that one goes first, and none is lost. Two with each other's names stay, and that is told.
	const auto at = [&](const Bytes& file) { return place.Copy(BuildOf(file)); };
	const Bytes third = With(changed, kCodeAt + 2, 0);
	WriteFile(at(changed), twice);
	WriteFile(at(twice), third);
	CHECK(store.NameChanged().size() == 2 && ReadFile(at(twice)) == twice && ReadFile(at(third)) == third && !fs::exists(at(changed)));
	WriteFile(at(twice), third);
	WriteFile(at(third), twice);
	const auto stay = store.NameChanged();
	CHECK(stay.size() == 2 && !stay[0].error.empty() && !stay[1].error.empty() && ReadFile(at(twice)) == third && ReadFile(at(third)) == twice);
}
PICTURE_TEST(QssrNoesOfCopiesThatAreGone) {
	const Place place;
	const Store store(place.Folder(), {}, Untested::Take, "a");
	const auto  entries = [&] {
		const auto text = ReadText(place.Folder() / "state.json");
		size_t     n    = 0;
		for (size_t at = text.find("\"checksum\""); at != std::string::npos; at = text.find("\"checksum\"", at + 1)) n++;
		return n;
	};
	for (int i = 1; i <= 20; i++) { // each a higher version, and each gets a no
		const Bytes file = Library({.text = "1.2.3.4 build " + std::to_string(i)});
		CHECK(store.TakeFrom(Game(place, "game", file), How::GameStart).step == Step::Stored);
		CHECK(store.KeepContextSizes(BuildOf(file).checksum, {1, 0, "a", {}}).empty());
	}
	CHECK(entries() == 3 + 8); // (not one for each version there ever was)
	CHECK(store.TakeFrom(Game(place, "game", Library({.text = "1.2.3.4 build 17"})), How::GameStart).step == Step::Outranked);
}
PICTURE_TEST(QssrUntestedHasToBeWhole) {
	const Place place;
	const Bytes library = Library(), other = Library({.text = "1.2.3.4 build 6"});
	const Store store(place.Folder(), {BuildOf(library)}, Untested::Take, "a");
	const auto  take = [&](const Bytes& file) { return store.TakeFrom(Game(place, "game", file), How::GameStart).step; };
	CHECK(take(With(other, 64, 0x06)) == Step::Refused && store.Facts("a").copy == Copy::Encrypted);
	CHECK(take(Bytes(other.begin(), other.begin() + kDataAt)) == Step::Refused && store.Facts("a").copy == Copy::Damaged);
	CHECK(store.Load().state == Is::NoCopy);
	// Of the two places in a game a tested build goes first, then one that is whole.
	const auto two = [&](const Bytes& root, const Bytes& modules) {
		const fs::path game = place.root / "two";
		fs::remove_all(game);
		WriteFile(game / kLibraryName, root);
		WriteFile(game / "sce_module" / kLibraryName, modules);
		return store.TakeFrom(game, How::GameStart).found;
	};
	CHECK(two(With(library, 64, 0x06), other).build.build_text == "1.2.3.4 build 6" && store.Facts("a").copy == Copy::Unchecked);
	CHECK(two(other, library).verdict == Verdict::Known && store.Load().library->build.tested);
}
PICTURE_TEST(QssrStateUnreadable) {
	const Place    place;
	const Bytes    library = Library();
	const Store    store(place.Folder(), {BuildOf(library)});
	const fs::path game = Game(place, "game", library), state = place.Folder() / "state.json";
	CHECK(store.TakeFrom(game, How::GameStart).step == Step::Stored);
	for (const char* bad: {"", "{", "[1]", "7"}) {
		WriteText(state, bad);
		CHECK(store.Load().state == Is::Ready); // the copy speaks for itself
		CHECK(store.TakeFrom(game, How::GameStart).step == Step::Stored && store.TakeFrom(game, How::GameStart).step == Step::AlreadyThere);
	}
	WriteText(state, R"({"copies":[7,{"checksum":3},{}],"another part":{"kept":true}})"); // values of other kinds, and what others wrote
	CHECK(store.TakeFrom(game, How::GameStart).step == Step::Stored);
	CHECK(Holds(ReadText(state), "\"kept\": true"));
}
PICTURE_TEST(QssrContextSizes) {
	const Place    place;
	const Bytes    library = Library();
	const auto     build   = BuildOf(library);
	const Store    store(place.Folder(), {build});
	const fs::path game = Game(place, "game", library);
	const auto     kept = [&](const char* number) { return Holds(ReadText(place.Folder() / "state.json"), number); };
	const ContextSizes asked {1, 0, "abc123", {{{2560, 1440}, 1000}, {{3840, 2160}, 5'000'000'000ull}}};
	CHECK(!store.KeepContextSizes(build.checksum, asked).empty()); // no copy, and none is made for it
	CHECK(!fs::exists(place.Folder()));
	CHECK(store.TakeFrom(game, How::GameStart).step == Step::Stored);
	CHECK(store.KeepContextSizes(build.checksum, asked).empty());
	CHECK(kept("\"width\": 2560") && kept("\"height\": 2160") && kept("\"bytes\": 5000000000"));
	CHECK(kept("\"color_space\": 1") && kept("\"kyty\": \"abc123\"") && kept("game start"));
	CHECK(!store.KeepContextSizes(std::string(64, 'a'), asked).empty());
	const auto rules = [&](uint32_t dispatch, uint32_t resize) { // two answers, each for itself
		auto both          = asked;
		both.dispatch_rule = dispatch, both.resize_rule = resize;
		CHECK(store.KeepContextSizes(build.checksum, both).empty());
		return store.Load().dispatch_rule == dispatch && store.Load().resize_rule == resize;
	};
	CHECK(rules(2, 1) && rules(2, 0) && rules(0, 0));
	CHECK(rules(2, 0) && store.KeepResizeRule(build.checksum, "abc123", 1).empty() && store.Load().dispatch_rule == 2 && store.Load().resize_rule == 1);
	CHECK(kept("\"bytes\": 5000000000"));
	WriteFile(place.Copy(build), {1}); // a copy that is made good again keeps them: they are the build's
	CHECK(!store.KeepContextSizes(build.checksum, asked).empty());
	CHECK(store.TakeFrom(game, How::GameStart).step == Step::Stored && kept("\"bytes\": 5000000000"));
	// A whole copy without an entry gets one, also when its game has gone.
	fs::remove(place.Folder() / "state.json");
	fs::remove_all(game);
	CHECK(store.KeepContextSizes(build.checksum, asked).empty() && kept("\"bytes\": 5000000000") && kept(build.checksum.c_str()));
}
// Whether Kyty has to look by itself: once for each Kyty, and no more than so many that ended badly. One that its game's end cut off says nothing about the copy.
PICTURE_TEST(QssrLookOfItsOwn) {
	using Look = Store::Look;
	const Place place;
	const Bytes library = Library();
	const auto  build   = BuildOf(library);
	const Store store(place.Folder(), {build});
	std::string error;
	const auto  look = [&](const char* kyty) { return store.BeginLook(kyty, &error); };
	CHECK(look("a") == Look::No && error.empty() && !fs::exists(place.Folder())); // no copy
	CHECK(store.TakeFrom(Game(place, "game", library), How::GameStart).step == Step::Stored);
	for (uint32_t i = 0; i < 2 * Store::kMostTries; i++) CHECK(look("a") == Look::Yes);
	CHECK(store.Facts("a").copy == Copy::Unchecked);
	for (uint32_t i = 0; i < Store::kMostTries; i++) CHECK(look("a") == Look::Yes && store.LookFailed(build.checksum, "a", "signal 11").empty());
	CHECK(look("a") == Look::No && look("b") == Look::Yes);
	ContextSizes no {1, 0, "b", {}};
	CHECK(store.KeepContextSizes(build.checksum, no).empty() && look("b") == Look::No && look("a") == Look::Yes);
	no.dispatch_rule = kDispatchRule;
	CHECK(store.KeepContextSizes(build.checksum, no).empty() && look("b") == Look::No && look("a") == Look::Yes); // one yes of two
	CHECK(store.KeepResizeRule(build.checksum, "a", kResizeRule).empty() && look("a") == Look::No && look("b") == Look::No && look("c") == Look::No);
	WriteText(place.Folder() / "state.json", R"({"copies":[{"checksum":")" + build.checksum + R"(","looked":{"kyty":"a","rules":[2],"done":true}}]})"); // by other rules
	CHECK(look("a") == Look::Yes);
	WriteFile(place.Copy(build), {1});
	CHECK(look("a") == Look::Unknown && !error.empty());
}
PICTURE_TEST(QssrMarkOfARun) {
	const Place    place;
	const Bytes    library = Library();
	const auto     build   = BuildOf(library);
	const Store    store(place.Folder(), {build});
	const fs::path game = Game(place, "game", library), state = place.Folder() / "state.json";
	CHECK(!store.LastMark() && store.ClearMark().empty() && !store.Mark("TEST00001").empty()); // no folder: no mark, and none is made for it
	CHECK(!fs::exists(place.Folder()));
	CHECK(store.TakeFrom(game, How::GameStart).step == Step::Stored);
	const std::string before = ReadText(state);
	CHECK(!store.LastMark() && store.ClearMark().empty() && ReadText(state) == before);
	CHECK(store.Mark("TEST00001").empty());
	const auto mark = Store(place.Folder(), {build}).LastMark(); // (another process, the next time)
	CHECK(mark && mark->title == "TEST00001" && mark->since.size() == 20);
	CHECK(store.TakeFrom(game, How::GameStart).step == Step::AlreadyThere && store.KeepContextSizes(build.checksum, {}).empty() && store.LastMark());
	CHECK(store.Load().state == Is::Ready); // (it says nothing of the copy)
	CHECK(store.ClearMark().empty() && !store.LastMark() && Holds(ReadText(state), build.checksum));
	// One that cannot be written is an answer, for without it nobody is to start.
	fs::remove(state);
	fs::create_directories(state / "in the way");
	CHECK(!store.Mark("TEST00001").empty());
}

// ---- The folder ----
PICTURE_TEST(QssrFolder) {
	const Place    place;
	const Bytes    library = Library();
	const std::vector table = {BuildOf(library)};
	const fs::path game    = Game(place, "game", library);
	CHECK(Store({}, table).TakeFrom(game, How::GameStart).step == Step::Failed && Store({}, table).Load().state == Is::Unusable);
	fs::create_directories(place.Folder());
	CHECK(chmod(place.Folder().c_str(), 0755) == 0);
	CHECK(Store(place.Folder(), table).TakeFrom(game, How::GameStart).step == Step::Stored && Rights(place.Folder()) == 0700);
	fs::create_directory_symlink(place.Folder(), place.root / "link");
	const Store linked(place.root / "link", table);
	CHECK(linked.Load().state == Is::Unusable && linked.TakeFrom(game, How::GameStart).step == Step::Failed);
	WriteText(place.root / "file", "");
	CHECK(Store(place.root / "file", table).TakeFrom(game, How::GameStart).step == Step::Failed);
	// Another Kyty has the folder's lock and keeps it.
	const Picture::OwnedFd other(open(place.Folder().c_str(), O_RDONLY | O_DIRECTORY));
	CHECK(flock(other.Get(), LOCK_EX) == 0);
	const Store store(place.Folder(), table);
	CHECK(Holds(store.TakeFrom(game, How::GameStart).reason, "another Kyty") && store.Load().state == Is::Ready);
}
} // namespace
