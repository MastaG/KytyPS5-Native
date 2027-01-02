#include "graphics/picture/upscale/qssr/library.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <compare>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <functional>
#include <sha_256.h> // ZArchive's
#include <string_view>
#include <sys/file.h>
#include <sys/stat.h>
#include <system_error>
#include <unistd.h>

#include "common/appOverlay.h"
#include "common/archive.h"
#include "common/file.h"
#include "graphics/picture/base/ownedFd.h"
#include "graphics/picture/facts/json.h"
#include "loader/selfImage.h"

namespace Picture::Upscale::Qssr {
namespace {
using namespace Facts;
namespace fs = std::filesystem;

constexpr size_t      kMostText         = 64u << 10; // of a JSON file here
constexpr size_t      kNameDigits       = 12;        // of the checksum, in a copy's name
constexpr const char* kCopyEnding       = ".prx";
constexpr const char* kUnfinishedEnding = ".tmp";
constexpr const char* kStateName        = "state.json";
constexpr const char* kMark             = "in_use"; // in state.json
constexpr const char* kRefused          = "refused"; // likewise: what the last game with a file that is of no use has brought
constexpr const char* kTagName          = "CACHEDIR.TAG";
constexpr const char* kTag              = "Signature: 8a477f597d28d172789f06886806bc55\n" // (the convention's own line, bford.info/cachedir)
                                          "# Kyty took these files out of a game of yours. It can do that again only while you have such a game.\n";

std::string FailedTo(const std::string& what) { // with errno's words
	const int error = errno;
	return "cannot " + what + ": " + std::generic_category().message(error);
}

// ---- Recognising ----

// Over the module's headers and what is loaded, each part with its address and length. The loader takes addresses, access rights and the start function
// from the headers. The SELF's own header is left out: the same library has another one in each game.
std::string ChecksumOf(const Loader::SelfImage& image) {
	uint8_t sum[SIZE_OF_SHA_256_HASH];
	Sha_256 sha;
	sha_256_init(&sha, sum);
	sha_256_write(&sha, &image.header, sizeof(image.header));
	sha_256_write(&sha, image.programs.data(), image.programs.size() * sizeof(image.programs[0]));
	for (size_t i = 0; i < image.programs.size(); i++) {
		if (!Loader::IsLoaded(image.programs[i])) continue;
		const uint64_t place[] = {image.programs[i].p_vaddr, image.programs[i].p_filesz}; // (little-endian, as everything in the file)
		sha_256_write(&sha, place, sizeof(place));
		if (const auto& bytes = image.contents[i]; bytes && !bytes->empty()) sha_256_write(&sha, bytes->data(), bytes->size());
	}
	sha_256_close(&sha);
	std::string text;
	for (const uint8_t byte: sum) {
		text += "0123456789abcdef"[byte >> 4u];
		text += "0123456789abcdef"[byte & 15u];
	}
	return text;
}

// "<four numbers with dots> build <number>", as the library's own messages have it. Empty: there is none.
std::string BuildTextIn(std::string_view text) {
	constexpr std::string_view kBuild = " build ";
	const auto                 digit  = [](char c) { return c >= '0' && c <= '9'; };
	for (size_t at = text.find(kBuild); at != std::string_view::npos; at = text.find(kBuild, at + 1)) {
		size_t from = at, to = at + kBuild.size();
		while (from > 0 && at - from < 24 && (digit(text[from - 1]) || text[from - 1] == '.')) from--;
		while (to < text.size() && to - at < 16 && digit(text[to])) to++;
		const auto version = text.substr(from, at - from);
		if (to > at + kBuild.size() && !version.empty() && digit(version.front()) && digit(version.back()) && std::ranges::count(version, '.') == 3) {
			return std::string(text.substr(from, to - from));
		}
	}
	return {};
}
std::string BuildTextOf(const Loader::SelfImage& image) {
	for (size_t i = 0; i < image.programs.size(); i++) {
		if (!Loader::IsLoaded(image.programs[i]) || !image.contents[i]) continue;
		const auto bytes = *image.contents[i];
		if (auto text = BuildTextIn({reinterpret_cast<const char*>(bytes.data()), bytes.size()}); !text.empty()) return text;
	}
	return {};
}

// ---- Reading a file of the game or of Kyty's, out of an archive too ----
struct FileRead {
	std::vector<uint8_t> bytes;
	bool                 missing = false;
	bool                 large   = false; // larger than asked for: not read
	std::string          error;           // not empty: there are no bytes
};

FileRead ReadFile(const fs::path& path, size_t most) {
	FileRead   out;
	const auto info = Common::File::GetInfo(path);
	if (!info || !info->is_file) {
		out.missing = true;
		out.error   = "there is no such file";
		return out;
	}
	Common::File file;
	if (!file.Open(path, Common::File::Mode::Read)) {
		out.error = "it cannot be opened";
		return out;
	}
	const uint64_t size = file.Size();
	if (size > most) {
		out.large = true;
		out.error = "it is too large";
	} else {
		uint32_t got = 0;
		out.bytes.resize(size);
		if (size != 0) file.Read(out.bytes.data(), static_cast<uint32_t>(size), &got);
		if (got != size) {
			out.bytes.clear();
			out.error = "it cannot be read to its end";
		}
	}
	file.Close();
	return out;
}

// What the game brings: a tested build, else what it has first that is of use, else what is wrong with its first. In its root or in sce_module/, as the loader would
// find it; never in fakelib/, which is not the game's own.
Taken Find(const fs::path& game, const std::vector<KnownBuild>& builds, Untested untested, std::vector<uint8_t>* bytes) {
	Taken best {.step = Taken::Step::NotThere, .found = {}, .reason = {}};
	const bool     packed  = !Common::IsArchivePath(game) && Common::IsSupportedArchive(game) && !Common::File::IsDirectoryExisting(game);
	const fs::path root    = packed ? Common::MakeArchivePath(game) : game;
	const auto     kept    = Common::OpenArchive(root); // (its index is read once for all the files asked for; null for a folder)
	if (kept == nullptr && !Common::File::IsDirectoryExisting(root)) {
		return {.step = Taken::Step::Failed, .found = {}, .reason = "there is no such folder or archive, or it cannot be read"};
	}
	const fs::path overlay = Common::AppOverlayForGame(root);
	for (const char* folder: {"", "sce_module/"}) {
		const std::string name = std::string(folder) + kLibraryName;
		const fs::path    over = Common::AppOverlayFile(overlay, name);
		FileRead          file = ReadFile(over.empty() ? root / name : over, kMostBytes);
		if (file.missing) continue;
		Taken here;
		if (file.error.empty()) {
			here.found = Recognise(file.bytes, builds);
		} else if (file.large) {
			here.found = {Verdict::Damaged, {}, "it is larger than any such library"};
		}
		here.step   = file.error.empty() || file.large ? Taken::Step::Refused : Taken::Step::Failed;
		here.reason = here.step == Taken::Step::Failed ? file.error : here.found.reason;
		const bool known = here.found.verdict == Verdict::Known, usable = known || (here.found.verdict == Verdict::UnknownBuild && untested == Untested::Take);
		if (here.step == Taken::Step::Refused && usable) here.step = Taken::Step::Stored; // (what it is to become)
		if (here.step != Taken::Step::Stored) {
			if (best.step == Taken::Step::NotThere) best = std::move(here);
		} else if (known || best.step != Taken::Step::Stored) {
			best   = std::move(here);
			*bytes = std::move(file.bytes);
			if (known) return best;
		}
	}
	return best;
}

// ---- The folder ----
std::string NameOf(const KnownBuild& build) {
	return build.checksum.substr(0, kNameDigits) + kCopyEnding;
}
bool IsHex(std::string_view text) {
	return text.find_first_not_of("0123456789abcdef") == std::string_view::npos;
}
bool IsCopyName(std::string_view name) {
	return name.size() == kNameDigits + std::strlen(kCopyEnding) && name.ends_with(kCopyEnding) && IsHex(name.substr(0, kNameDigits));
}

// The store's folder, open. Its files are reached through it alone and never through a link: Kyty has made none.
class Folder {
public:
	// Empty: open. Without `make` a folder that is not there is no error: Missing().
	std::string Open(const fs::path& path, bool make) {
		if (path.empty()) return "there is no folder for the player's data";
		std::error_code ec;
		if (make) {
			fs::create_directories(path.parent_path(), ec);
			if (ec) return "cannot make the folder: " + ec.message();
			if (mkdir(path.c_str(), 0700) != 0 && errno != EEXIST) return FailedTo("make the folder");
		}
		fd_ = OwnedFd(open(path.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
		if (!fd_ && errno == ENOENT && !make) return {};
		if (!fd_) return FailedTo("open the folder");
		struct stat st {};
		if (fstat(fd_.Get(), &st) != 0) return FailedTo("read the folder");
		if (st.st_uid != geteuid()) return "the folder belongs to another user";
		if ((st.st_mode & 0777u) != 0700 && fchmod(fd_.Get(), 0700) != 0) return FailedTo("close the folder to others");
		path_ = path;
		return {};
	}
	[[nodiscard]] bool Missing() const { return !fd_; }

	// For whoever writes, until this object goes. A few seconds at most: another Kyty needs milliseconds.
	std::string Lock() {
		for (int tries = 0; tries < 30; tries++) {
			if (flock(fd_.Get(), LOCK_EX | LOCK_NB) == 0) return {};
			if (errno != EWOULDBLOCK && errno != EINTR) return FailedTo("lock the folder");
			usleep(100'000);
		}
		return "another Kyty is busy with the folder";
	}

	[[nodiscard]] FileRead Read(const std::string& name, size_t most) const {
		FileRead      out;
		const OwnedFd file(openat(fd_.Get(), name.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
		if (!file) {
			out.missing = errno == ENOENT;
			out.error   = errno == ELOOP ? "it is a link" : FailedTo("open it");
			return out;
		}
		struct stat st {};
		if (fstat(file.Get(), &st) != 0) {
			out.error = FailedTo("read it");
		} else if (!S_ISREG(st.st_mode)) {
			out.error = "it is no file";
		} else if (static_cast<uint64_t>(st.st_size) > most) {
			out.large = true;
			out.error = "it is too large";
		} else {
			out.bytes.resize(static_cast<size_t>(st.st_size));
			if (!ReadAll(file.Get(), &out.bytes)) {
				out.bytes.clear();
				out.error = "it cannot be read to its end";
			}
		}
		return out;
	}

	// Whole or not at all, also when the power goes: under another name, to the disk, read again, and only then under its own. Empty: done.
	[[nodiscard]] std::string Write(const std::string& name, std::span<const uint8_t> bytes) const {
		const std::string unfinished = name + kUnfinishedEnding;
		unlinkat(fd_.Get(), unfinished.c_str(), 0); // (left by one that did not get to its end)
		const OwnedFd file(openat(fd_.Get(), unfinished.c_str(), O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
		if (!file) return FailedTo("write " + name);
		std::string error;
		if (std::vector<uint8_t> again(bytes.size()); !WriteAll(file.Get(), bytes) || fsync(file.Get()) != 0) {
			error = FailedTo("write " + name);
		} else if (!ReadAll(file.Get(), &again) || !std::ranges::equal(again, bytes)) {
			error = name + " was not written as it should be";
		} else if (renameat(fd_.Get(), unfinished.c_str(), fd_.Get(), name.c_str()) != 0) {
			error = FailedTo("name " + name);
		}
		if (!error.empty()) {
			unlinkat(fd_.Get(), unfinished.c_str(), 0);
			return error;
		}
		return Flush();
	}
	[[nodiscard]] std::string Write(const std::string& name, const std::string& text) const {
		return Write(name, std::span(reinterpret_cast<const uint8_t*>(text.data()), text.size()));
	}

	[[nodiscard]] std::string Delete(const std::string& name) const {
		return unlinkat(fd_.Get(), name.c_str(), 0) == 0 || errno == ENOENT ? std::string() : FailedTo("delete " + name);
	}
	[[nodiscard]] std::string Rename(const std::string& from, const std::string& to) const {
		return renameat(fd_.Get(), from.c_str(), fd_.Get(), to.c_str()) == 0 ? Flush() : FailedTo("name " + to);
	}
	[[nodiscard]] std::string Flush() const { return fsync(fd_.Get()) == 0 ? std::string() : FailedTo("write the folder"); }

	// The names of the copies; `unfinished`: of those that were never finished, instead.
	[[nodiscard]] std::vector<std::string> Copies(bool unfinished = false) const {
		std::vector<std::string> out;
		std::error_code          ec;
		for (fs::directory_iterator it(path_, ec), end; !ec && it != end; it.increment(ec)) {
			std::string name = it->path().filename().string();
			if (name.ends_with(kUnfinishedEnding) != unfinished) continue;
			if (IsCopyName(unfinished ? std::string_view(name).substr(0, name.size() - std::strlen(kUnfinishedEnding)) : std::string_view(name))) {
				out.push_back(std::move(name));
			}
		}
		return out;
	}
	[[nodiscard]] std::string DeleteUnfinished() const {
		std::string error;
		for (const auto& name: Copies(true)) {
			if (auto e = Delete(name); error.empty()) error = std::move(e);
		}
		return error;
	}

private:
	static bool ReadAll(int file, std::vector<uint8_t>* bytes) {
		for (size_t at = 0; at < bytes->size();) {
			const ssize_t n = pread(file, bytes->data() + at, bytes->size() - at, static_cast<off_t>(at));
			if (n < 0 && errno == EINTR) continue;
			if (n <= 0) return false;
			at += static_cast<size_t>(n);
		}
		return true;
	}
	static bool WriteAll(int file, std::span<const uint8_t> bytes) {
		while (!bytes.empty()) {
			const ssize_t n = write(file, bytes.data(), bytes.size());
			if (n < 0 && errno == EINTR) continue;
			if (n == 0) errno = EIO;
			if (n <= 0) return false;
			bytes = bytes.subspan(static_cast<size_t>(n));
		}
		return true;
	}

	OwnedFd  fd_;
	fs::path path_;
};

// ---- state.json ----
// What stands in it; an object without members where there is none, or none that can be read: the copies count without it, and the next one stored makes
// a new one. What others wrote into it stays in it.
Json ReadState(const Folder& folder) {
	const FileRead file = folder.Read(kStateName, kMostText);
	Json           read = Json::parse(file.bytes.begin(), file.bytes.end(), nullptr, false);
	return file.error.empty() && read.is_object() ? read : Json::object();
}
std::string WriteState(const Folder& folder, Json* state) {
	(*state)["schema"] = "kyty-qssr-state";
	return folder.Write(kStateName, state->dump(1, '\t', false, Json::error_handler_t::replace) + "\n");
}
std::string Now() {
	char         text[32];
	const time_t now = time(nullptr);
	struct tm    utc {};
	gmtime_r(&now, &utc);
	std::strftime(text, sizeof(text), "%Y-%m-%dT%H:%M:%SZ", &utc);
	return text;
}

const Json* EntryOf(const Json& state, const std::string& checksum) { // null: none
	const Json* copies = JGet(&state, "copies");
	if (copies == nullptr || !copies->is_array()) return nullptr;
	const auto it = std::ranges::find_if(*copies, [&](const Json& e) { return JStr(JGet(&e, "checksum")) == checksum; });
	return it == copies->end() ? nullptr : &*it;
}
uint32_t RuleIn(const Json& entry, const char* key) { // 0: none; so is a yes from before the rule had a number, which is `true`
	const Json* const passed = JGet(&entry, key);
	return passed != nullptr && passed->is_number_unsigned() ? passed->get<uint32_t>() : 0;
}
// "looked" in a copy's entry: which Kyty has looked, by which rules, how often that came to a bad end and to which, and whether it got to an answer.
Json LookedBy(const std::string& kyty, uint64_t tries, bool done, const std::string& why = "") {
	return {{"kyty", kyty}, {"rules", {kDispatchRule, kResizeRule}}, {"tries", tries}, {"done", done}, {"why", why}};
}
struct LookSoFar {
	uint64_t           tries = 0;
	bool               done  = false; // there was an answer
	std::string        why;
	[[nodiscard]] bool Over() const { return done || tries >= Store::kMostTries; }
};
// Of that Kyty, by the rules of today.
LookSoFar LooksOf(const Json* entry, const std::string& kyty) {
	const Json* const looked = JGet(entry, "looked");
	const Json        now    = LookedBy(kyty, 0, false);
	LookSoFar         so_far;
	if (looked == nullptr || !looked->is_object() || JStr(JGet(looked, "kyty")) != kyty || JGet(looked, "rules") == nullptr || *JGet(looked, "rules") != now["rules"]) return so_far;
	const Json* const done = JGet(looked, "done");
	(void)JU64(JGet(looked, "tries"), &so_far.tries);
	so_far.done = done != nullptr && done->is_boolean() && done->get<bool>();
	so_far.why  = JStr(JGet(looked, "why"));
	return so_far;
}
// `entry` for the copy of that checksum. A copy that is gone has none, but for a no: else a game that brings it again would have it stored and looked at at each start.
void PutEntry(Json* state, const std::string& checksum, Json entry, const std::vector<std::string>& copies) {
	constexpr size_t  kMostGone = 8;
	Json              all       = Json::array();
	const Json* const old       = JGet(state, "copies");
	size_t            gone      = 0;
	for (size_t i = old != nullptr && old->is_array() ? old->size() : 0; i-- > 0;) { // (the newest first)
		const Json&       e     = (*old)[i];
		const std::string other = JStr(JGet(&e, "checksum"));
		const bool        there = std::ranges::find(copies, other.substr(0, kNameDigits) + kCopyEnding) != copies.end();
		const bool        no    = RuleIn(e, "dispatch_checked") != kDispatchRule && LooksOf(&e, JStr(JGet(JGet(&e, "looked"), "kyty"))).Over();
		if (other != checksum && (there || (no && gone++ < kMostGone))) all.insert(all.begin(), e);
	}
	all.push_back(std::move(entry));
	(*state)["copies"] = std::move(all);
}
void TakeLooks(const Json* entry, Loaded* out) {
	const std::string kyty   = JStr(JGet(JGet(entry, "looked"), "kyty"));
	const LookSoFar   so_far = LooksOf(entry, kyty);
	if (!so_far.Over()) return;
	out->looked = kyty;
	(so_far.done ? out->refused_why : out->look_failed) = so_far.why;
}

// ---- The store ----

const KnownBuild* TestedOf(const std::string& name, const std::vector<KnownBuild>& builds) { // null: that copy is of none in the table
	const auto it = std::ranges::find_if(builds, [&](const KnownBuild& b) { return NameOf(b) == name; });
	return it == builds.end() ? nullptr : &*it;
}

// A copy, read and held against the build it should be. Its reason is empty when it is that.
struct CopyRead {
	std::vector<uint8_t> bytes;
	KnownBuild           build;
	bool                 missing = false;
	std::string          reason;
	std::string          should_be {}; // not empty: it is a library, but another one than its name says; this is its own
};
// An untested one is whole when its checksum is the one that its name is made of.
CopyRead ReadCopy(const Folder& folder, const std::string& name, const std::vector<KnownBuild>& builds) {
	const KnownBuild* const tested = TestedOf(name, builds);
	FileRead                file   = folder.Read(name, kMostBytes);
	const auto              what   = "the stored copy of " + (tested != nullptr ? tested->build_text : std::string("an untested version")) + ": ";
	if (!file.error.empty()) return {.bytes = {}, .build = {}, .missing = file.missing, .reason = what + file.error};
	Recognised found = Recognise(file.bytes, builds);
	if (found.verdict != Verdict::Known && found.verdict != Verdict::UnknownBuild) return {.bytes = {}, .build = {}, .missing = false, .reason = what + found.reason};
	if (const auto is = NameOf(found.build); is != name) {
		return {.bytes = {}, .build = {}, .missing = false, .reason = what + "it has another checksum (" + found.build.checksum.substr(0, kNameDigits) + ")", .should_be = is};
	}
	return {.bytes = std::move(file.bytes), .build = std::move(found.build), .missing = false, .reason = {}};
}

// Whether the yes to an untested copy counts for that Kyty ("": any): it says that the copy calls none of the functions that this one lacks, and another may lack more.
bool LookedAtBy(const Json* entry, const std::string& kyty) {
	return kyty.empty() || JStr(JGet(JGet(entry, "looked"), "kyty")) == kyty;
}

// ---- Which copy goes first ----
// By its name, the table and state.json: nothing of the copy is read for it.
struct Standing {
	int                     rank = -1; // -1: untested, and behind every one of the table
	int                     look = 0;  // of an untested one. 2: it has passed Kyty's look, 1: nobody has an answer yet, 0: the last answer was a no, or there will be none
	std::array<uint32_t, 5> version {};
	auto                    operator<=>(const Standing&) const = default;
};
Standing StandingOf(const std::string& name, const Order& order, const Json& state) {
	Standing out;
	if (const auto* tested = TestedOf(name, order.builds); tested != nullptr) {
		out.rank = tested->rank;
		return out;
	}
	const Json* const copies = JGet(&state, "copies");
	const Json*       entry  = nullptr;
	if (copies != nullptr && copies->is_array()) {
		const auto it = std::ranges::find_if(*copies, [&](const Json& e) { return JStr(JGet(&e, "checksum")).substr(0, kNameDigits) + kCopyEnding == name; });
		if (it != copies->end()) entry = &*it;
	}
	const std::string kyty   = !order.kyty.empty() ? order.kyty : JStr(JGet(JGet(entry, "looked"), "kyty"));
	const bool        passed = entry != nullptr && RuleIn(*entry, "dispatch_checked") == kDispatchRule && LookedAtBy(entry, order.kyty);
	out.look                 = passed ? 2 : LooksOf(entry, kyty).Over() ? 0 : 1;
	auto& v                  = out.version;
	if (std::sscanf(JStr(JGet(entry, "build")).c_str(), "%u.%u.%u.%u build %u", &v[0], &v[1], &v[2], &v[3], &v[4]) != 5) v = {};
	return out;
}
// The names of the copies, the best first.
std::vector<std::string> InOrder(const Folder& folder, const Order& order, const Json& state) {
	auto names = folder.Copies();
	std::ranges::sort(names); // (the folder has no order of its own)
	std::ranges::stable_sort(names, std::greater {}, [&](const std::string& n) { return StandingOf(n, order, state); });
	return names;
}

// No more copies than there may be, the last in order first, and none that was never finished. Whoever calls it has the folder's lock. Empty: done.
std::string Tidy(const Folder& folder, const Order& order, const Json& state) {
	if (auto error = folder.DeleteUnfinished(); !error.empty()) return error;
	const auto copies = InOrder(folder, order, state);
	for (size_t i = kMostCopies; i < copies.size(); i++) {
		if (auto error = folder.Delete(copies[i]); !error.empty()) return error;
	}
	return {};
}

// Puts the copy, which is one of the best kMostCopies by `state`, into the folder, whose lock the caller has. Empty: done.
std::string StoreCopy(const Folder& folder, const KnownBuild& build, std::span<const uint8_t> bytes, const Order& order, const Json& state) {
	if (folder.Read(kTagName, kMostText).missing) {
		if (auto error = folder.Write(kTagName, std::string(kTag)); !error.empty()) return error;
	}
	if (auto error = folder.Write(NameOf(build), bytes); !error.empty()) return error;
	return Tidy(folder, order, state);
}

bool ReadBuild(const Json& from, KnownBuild* out) {
	int64_t rank    = 0;
	out->checksum   = JStr(JGet(&from, "checksum"));
	out->build_text = JStr(JGet(&from, "build"));
	if (out->checksum.size() != 64 || !IsHex(out->checksum)) return false;
	if (out->build_text.empty() || BuildTextIn(out->build_text) != out->build_text) return false;
	if (!JI64(JGet(&from, "rank"), &rank) || rank < 0 || rank > 1000) return false;
	out->rank            = static_cast<int>(rank);
	const Json* weights  = JGet(&from, "weights");
	if (!JU64(JGet(weights, "at"), &out->weights_at) || !JU64(JGet(weights, "bytes"), &out->weights_bytes) || out->weights_bytes == 0) return false;
	const Json* may_stay = JGet(&from, "may_stay_unanswered");
	if (may_stay == nullptr || !may_stay->is_array()) return false;
	for (const Json& import: *may_stay) {
		if (JStr(&import).empty()) return false;
		out->may_stay_unanswered.push_back(JStr(&import));
	}
	return true;
}
} // namespace

KnownBuilds ReadKnownBuilds(const fs::path& path) {
	const auto     unusable = [](const std::string& why) { return KnownBuilds {.builds = {}, .error = "Kyty's table of QSSR builds: " + why}; };
	const FileRead file     = ReadFile(path, kMostText);
	if (!file.error.empty()) return unusable(file.error);
	const Json  json   = Json::parse(file.bytes.begin(), file.bytes.end(), nullptr, false);
	const Json* builds = JGet(&json, "builds");
	if (JStr(JGet(&json, "schema")) != "kyty-qssr-builds" || builds == nullptr || !builds->is_array() || builds->empty()) {
		return unusable("it is no such table");
	}
	KnownBuilds out;
	for (const Json& from: *builds) {
		KnownBuild build;
		if (!ReadBuild(from, &build)) return unusable("entry " + std::to_string(out.builds.size() + 1) + " is not complete");
		// (a copy has its name from the checksum's first digits)
		if (std::ranges::any_of(out.builds, [&](const KnownBuild& b) { return NameOf(b) == NameOf(build); })) return unusable("two entries are alike");
		out.builds.push_back(std::move(build));
	}
	return out;
}

Recognised Recognise(std::span<const uint8_t> file, const std::vector<KnownBuild>& builds) {
	if (file.size() > kMostBytes) return {Verdict::Damaged, {}, "it is larger than any such library"};
	const Loader::SelfImage image = Loader::ReadSelf(file);
	if (!image.error.empty()) return {image.encrypted ? Verdict::Encrypted : Verdict::Damaged, {}, image.error};
	const std::string checksum = ChecksumOf(image);
	if (const auto it = std::ranges::find(builds, checksum, &KnownBuild::checksum); it != builds.end()) return {Verdict::Known, *it, {}};
	const std::string text  = BuildTextOf(image);
	const std::string begin = checksum.substr(0, kNameDigits);
	Recognised out {.verdict = Verdict::UnknownBuild, .build = {}, .reason = {}};
	out.build.changed    = std::ranges::find(builds, text, &KnownBuild::build_text) != builds.end();
	out.build.tested     = false;
	out.build.checksum   = checksum;
	out.build.build_text = text;
	out.reason           = out.build.changed ? "it calls itself " + text + ", but has another checksum (" + begin + "): changed, or a variant that Kyty does not know"
	                                         : (text.empty() ? "a build without a name" : text) + " is not known (checksum " + begin + ")";
	return out;
}

namespace {
constexpr std::pair<Verdict, const char*> kWhys[] = {{Verdict::UnknownBuild, "unknown"}, {Verdict::Damaged, "damaged"}, {Verdict::Encrypted, "encrypted"}};

// The player reads why there is no copy in other games too, so it is kept. Not worth a word when it cannot be: he reads then that he needs such a game.
void KeepRefusal(const fs::path& in, const Recognised& found) {
	const auto why = std::ranges::find(kWhys, found.verdict, &std::pair<Verdict, const char*>::first);
	Folder     folder;
	if (why == std::end(kWhys) || !folder.Open(in, true).empty() || !folder.Lock().empty()) return;
	Json       state = ReadState(folder);
	Json       now {{"why", why->second}, {"build", found.build.build_text}, {"checksum", found.build.checksum}};
	if (found.build.changed) now["changed"] = true;
	if (const Json* const was = JGet(&state, kRefused); was != nullptr && *was == now) return;
	state[kRefused] = now;
	(void)WriteState(folder, &state);
}
} // namespace

Taken Store::TakeFrom(const fs::path& game, How how) const {
	std::vector<uint8_t> bytes;
	Taken                out = Find(game, order_.builds, untested_, &bytes);
	if (out.step == Taken::Step::Refused) KeepRefusal(folder_, out.found);
	if (out.step != Taken::Step::Stored) return out;
	const KnownBuild& build = out.found.build;
	const auto        ends  = [&out](Taken::Step step, std::string reason) {
		out.step   = step;
		out.reason = std::move(reason);
		return out;
	};
	Folder folder;
	if (auto error = folder.Open(folder_, true); !error.empty()) return ends(Taken::Step::Failed, std::move(error));
	if (auto error = folder.Lock(); !error.empty()) return ends(Taken::Step::Failed, std::move(error));
	Json state = ReadState(folder);
	if (auto error = Tidy(folder, order_, state); !error.empty()) return ends(Taken::Step::Failed, std::move(error));

	const auto  is_whole = [&](const KnownBuild& b) { return ReadCopy(folder, NameOf(b), order_.builds).reason.empty(); };
	if (!build.tested && std::ranges::any_of(order_.builds, is_whole)) return ends(Taken::Step::Outranked, "a tested version is stored");
	const bool  whole = is_whole(build);
	const Json* entry = EntryOf(state, build.checksum);
	if (whole && entry != nullptr) return ends(Taken::Step::AlreadyThere, {});
	Json made = entry != nullptr ? *entry : Json::object(); // (the context sizes are the build's: they stay)
	made["checksum"] = build.checksum;
	made["build"]    = build.build_text;
	made["came"]     = how == How::GameStart ? "game start" : "looked for";
	made["at"]       = Now();
	if (!whole) {
		Json with = state; // (as it will be: an untested one has its place by its version)
		PutEntry(&with, build.checksum, made, folder.Copies());
		const auto mine   = StandingOf(NameOf(build), order_, with);
		const auto better = [&](const std::string& name) { return name != NameOf(build) && StandingOf(name, order_, with) >= mine; };
		if (static_cast<size_t>(std::ranges::count_if(folder.Copies(), better)) >= kMostCopies) {
			return ends(Taken::Step::Outranked, "better versions are stored");
		}
		if (auto error = StoreCopy(folder, build, bytes, order_, with); !error.empty()) return ends(Taken::Step::Failed, std::move(error));
	}
	PutEntry(&state, build.checksum, std::move(made), folder.Copies());
	state.erase(kRefused);
	if (auto error = WriteState(folder, &state); !error.empty()) return ends(Taken::Step::Failed, std::move(error));
	return ends(Taken::Step::Stored, {});
}

std::vector<Store::Renamed> Store::NameChanged() const {
	std::vector<Renamed> out;
	Folder               folder;
	if (untested_ == Untested::Refuse || !folder.Open(folder_, false).empty() || folder.Missing()) return out; // (a folder that cannot be opened: Load says so)
	const auto wrong = [&](const std::string& name) { return ReadCopy(folder, name, order_.builds); };
	const auto names = folder.Copies();
	if (std::ranges::all_of(names, [&](const std::string& n) { return wrong(n).should_be.empty(); })) return out; // (as nearly always: without the lock)
	if (auto error = folder.Lock(); !error.empty()) return {{.from = {}, .to = {}, .reason = {}, .error = std::move(error)}};
	// Not onto a copy that has a wrong name itself: that one goes first, and two that have each other's stay.
	for (bool again = true; again;) {
		again = false;
		out.erase(std::remove_if(out.begin(), out.end(), [](const Renamed& r) { return !r.error.empty(); }), out.end());
		for (const auto& name: folder.Copies()) {
			auto copy = wrong(name);
			if (copy.should_be.empty()) continue;
			Renamed one {.from = name, .to = copy.should_be, .reason = std::move(copy.reason), .error = {}};
			one.error = !wrong(one.to).should_be.empty() ? "a copy of that name is another one too" : folder.Rename(one.from, one.to);
			again |= one.error.empty();
			out.push_back(std::move(one));
		}
	}
	return out;
}

Loaded Store::Load(const std::string& checksum) const {
	using Is = Loaded::State;
	Folder folder;
	if (auto error = folder.Open(folder_, false); !error.empty()) return {.state = Is::Unusable, .library = {}, .reason = std::move(error)};
	if (folder.Missing()) return {};
	const Json state = ReadState(folder);
	Loaded     out;
	for (const auto& name: InOrder(folder, order_, state)) {
		if (untested_ == Untested::Refuse && TestedOf(name, order_.builds) == nullptr) continue;
		if (!checksum.empty() && checksum.substr(0, kNameDigits) + kCopyEnding != name) continue;
		CopyRead copy = ReadCopy(folder, name, order_.builds);
		if (copy.missing) continue;
		if (copy.reason.empty() && (checksum.empty() || copy.build.checksum == checksum)) {
			out.state   = Is::Ready;
			const Json* const entry = EntryOf(state, copy.build.checksum);
			const bool        counts = entry != nullptr && (copy.build.tested || LookedAtBy(entry, order_.kyty));
			out.library              = CheckedLibrary {std::move(copy.bytes), std::move(copy.build)};
			out.dispatch_rule        = counts ? RuleIn(*entry, "dispatch_checked") : 0;
			out.resize_rule          = counts ? RuleIn(*entry, "resize_checked") : 0;
			TakeLooks(entry, &out);
			return out;
		}
		out.state = Is::Unusable;
		if (out.reason.empty()) out.reason = std::move(copy.reason);
	}
	return out;
}

namespace {
// `change` gets the entry of the copy of that checksum, which has to be there and whole; false: nothing is written. Empty: done.
std::string ChangeEntry(const fs::path& in, const std::vector<KnownBuild>& builds, Untested untested, const std::string& checksum, const std::function<bool(Json&)>& change) {
	const std::string name = checksum.substr(0, kNameDigits) + kCopyEnding;
	if (!IsCopyName(name) || (untested == Untested::Refuse && std::ranges::find(builds, checksum, &KnownBuild::checksum) == builds.end())) {
		return "no build that Kyty knows has that checksum";
	}
	Folder folder;
	if (auto error = folder.Open(in, false); !error.empty()) return error;
	if (folder.Missing()) return "there is no stored copy";
	if (auto error = folder.Lock(); !error.empty()) return error;
	const CopyRead copy = ReadCopy(folder, name, builds);
	if (!copy.reason.empty()) return copy.reason;
	if (copy.build.checksum != checksum) return "the stored copy has another checksum";
	// Without an entry (the power went before it was written) the copy gets one here: the game that would make it may have gone.
	Json        state = ReadState(folder);
	const Json* entry = EntryOf(state, checksum);
	Json        with  = entry != nullptr ? *entry : Json {{"checksum", checksum}, {"build", copy.build.build_text}};
	if (!change(with)) return {};
	PutEntry(&state, checksum, std::move(with), folder.Copies());
	return WriteState(folder, &state);
}
} // namespace

std::string Store::KeepContextSizes(const std::string& checksum, const ContextSizes& asked) const {
	return ChangeEntry(folder_, order_.builds, untested_, checksum, [&](Json& with) {
		Json list = Json::array();
		for (const auto& s: asked.sizes) list.push_back({{"width", s.output.w}, {"height", s.output.h}, {"bytes", s.bytes}});
		with["dispatch_checked"] = asked.dispatch_rule;
		with["resize_checked"]   = asked.resize_rule;
		with["looked"]           = LookedBy(asked.kyty, 0, true);
		with["context"] = {{"color_space", asked.color_space}, {"profile", asked.profile}, {"kyty", asked.kyty}, {"sizes", std::move(list)}};
		return true;
	});
}

std::string Store::KeepResizeRule(const std::string& checksum, const std::string& kyty, uint32_t rule) const {
	return ChangeEntry(folder_, order_.builds, untested_, checksum, [&](Json& with) {
		with["resize_checked"] = rule;
		with["looked"]         = LookedBy(kyty, 0, true);
		return true;
	});
}

Store::Look Store::BeginLook(const std::string& kyty, std::string* error) const {
	const Loaded copy = Load();
	if (!copy.library) {
		*error = copy.reason;
		return copy.state == Loaded::State::NoCopy ? Look::No : Look::Unknown;
	}
	if (copy.dispatch_rule == kDispatchRule && copy.resize_rule == kResizeRule) return Look::No;
	bool wanted = false;
	*error      = ChangeEntry(folder_, order_.builds, untested_, copy.library->build.checksum, [&](Json& with) {
		const LookSoFar so_far = LooksOf(&with, kyty);
		if (so_far.Over()) return false;
		wanted         = true;
		with["looked"] = LookedBy(kyty, so_far.tries, false, so_far.why);
		return true;
	});
	return !error->empty() ? Look::Unknown : wanted ? Look::Yes : Look::No;
}
std::string Store::LookFailed(const std::string& checksum, const std::string& kyty, const std::string& why) const {
	return ChangeEntry(folder_, order_.builds, untested_, checksum, [&](Json& with) {
		const LookSoFar so_far = LooksOf(&with, kyty);
		if (so_far.Over()) return false; // (there was an answer after all)
		with["looked"] = LookedBy(kyty, so_far.tries + 1, false, why);
		return true;
	});
}

std::string Store::KeepWhy(const std::string& checksum, const std::string& kyty, const std::string& why) const {
	return ChangeEntry(folder_, order_.builds, untested_, checksum, [&](Json& with) {
		if (!LooksOf(&with, kyty).done || RuleIn(with, "dispatch_checked") == kDispatchRule) return false; // (there is no such no)
		with["looked"] = LookedBy(kyty, 0, true, why);
		return true;
	});
}

namespace {
std::string TextOf(const std::string& build, bool changed = false) { // for the player
	return (build.empty() ? "without a name" : build) + (changed ? ", changed" : "");
}
} // namespace

CopyFacts Store::Facts(const std::string& kyty) const {
	CopyFacts facts;
	if (const auto mark = LastMark()) facts.bad_end = mark->since;
	const Loaded copy = Load();
	if (copy.state == Loaded::State::Unusable) {
		facts.copy   = Copy::Unusable;
		facts.detail = copy.reason;
		return facts;
	}
	if (copy.state == Loaded::State::Ready) {
		facts.copy = copy.dispatch_rule == kDispatchRule ? Copy::Ready : copy.looked != kyty ? Copy::Unchecked : copy.look_failed.empty() ? Copy::Refused : Copy::LookFailed;
		if (facts.copy == Copy::LookFailed) facts.detail = copy.look_failed;
		if (facts.copy == Copy::Refused) facts.detail = copy.refused_why;
		if (!copy.library->build.tested) facts.untested = TextOf(copy.library->build.build_text, copy.library->build.changed);
		return facts;
	}
	facts.copy = Copy::None;
	Folder folder;
	if (!folder.Open(folder_, false).empty() || folder.Missing()) return facts;
	const Json        state    = ReadState(folder);
	const Json* const refused  = JGet(&state, kRefused);
	const auto        checksum = JStr(JGet(refused, "checksum"));
	if (refused == nullptr || (!checksum.empty() && std::ranges::find(order_.builds, checksum, &KnownBuild::checksum) != order_.builds.end())) return facts; // (this Kyty knows it)
	const auto why = std::ranges::find_if(kWhys, [text = JStr(JGet(refused, "why"))](const auto& w) { return text == w.second; });
	if (why == std::end(kWhys) || (why->first == Verdict::UnknownBuild && untested_ == Untested::Take)) return facts; // (an earlier start would not have it: it needs the game once more)
	facts.copy = why->first == Verdict::UnknownBuild ? Copy::UnknownBuild : why->first == Verdict::Damaged ? Copy::Damaged : Copy::Encrypted;
	if (facts.copy == Copy::UnknownBuild) facts.detail = TextOf(JStr(JGet(refused, "build")), JGet(refused, "changed") != nullptr);
	return facts;
}

std::optional<RunMark> Store::LastMark() const {
	Folder folder;
	if (!folder.Open(folder_, false).empty() || folder.Missing()) return std::nullopt;
	const Json  state = ReadState(folder);
	const Json* mark  = JGet(&state, kMark);
	if (mark == nullptr) return std::nullopt;
	return RunMark {JStr(JGet(mark, "title")), JStr(JGet(mark, "since"))};
}
std::string Store::Mark(const std::string& title) const { return WriteMark(RunMark {title, Now()}); }
std::string Store::ClearMark() const { return WriteMark(std::nullopt); }

std::string Store::WriteMark(const std::optional<RunMark>& mark) const {
	Folder folder;
	if (auto error = folder.Open(folder_, false); !error.empty()) return error;
	if (folder.Missing()) return mark ? "there is no folder for it" : ""; // (without a folder there is no mark)
	if (auto error = folder.Lock(); !error.empty()) return error;
	Json state = ReadState(folder);
	if (mark) {
		state[kMark] = {{"title", mark->title}, {"since", mark->since}};
	} else if (state.erase(kMark) == 0) {
		return {};
	}
	return WriteState(folder, &state);
}

} // namespace Picture::Upscale::Qssr
