// The QSSR library as a file: whether one is a build that Kyty knows, and the copy that Kyty keeps of it.
//
// The library comes out of a game of the player's that brings it. It is code that runs inside Kyty, so a file has to be readable as such a library, and what was
// read is what is loaded: `CheckedLibrary` holds the bytes, and nobody reads the file a second time. Its checksum is a name and no condition: one that is not in the
// table, or that was changed, is used as an untested one and told of.
// Nothing here logs or reads a setting: each answer carries its reason, for the caller's log line. It says neither a game nor a path, and of the
// library nothing but its checksum and its build text.
#pragma once
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "graphics/picture/base/base.h"
#include "graphics/picture/upscale/qssr/copyFacts.h"

namespace Picture::Upscale::Qssr {

// One build of the library. beta/qssr/README.md says what the fields mean and where they come from.
struct KnownBuild {
	std::string              checksum, build_text;
	int                      rank = 0;
	std::vector<std::string> may_stay_unanswered;
	uint64_t                 weights_at = 0, weights_bytes = 0; // of the network, in the module
	bool                     tested  = true;  // false: it is not in the table, and Kyty knows of it what the file says: checksum and build text
	bool                     changed = false; // ... and that text is a listed build's: somebody or something has changed the file
};
// The bytes that were checked; the module is loaded from these.
struct CheckedLibrary {
	std::vector<uint8_t> bytes;
	KnownBuild           build;
};

inline constexpr const char* kLibraryName = "libScePsmlMfsr2b.prx";
inline constexpr size_t      kMostBytes   = 4u << 20; // of a library. (The known one has 0.9 MiB)
inline constexpr size_t      kMostCopies  = 3;

// ---- The builds Kyty knows ----
struct KnownBuilds {
	std::vector<KnownBuild> builds;
	std::string             error; // not empty: the file cannot be used, and there are no builds
};
KnownBuilds ReadKnownBuilds(const std::filesystem::path& file); // beta/qssr/known-builds.json as it was shipped

// ---- Recognising ----
enum class Verdict {
	Known,
	UnknownBuild, // a library that is not in the table as it is: another build, or a changed one (KnownBuild::changed)
	Damaged,      // cut short, or no such library at all: it cannot be read as one
	Encrypted,    // as it is on a console's disk: nothing in it can be read
};
struct Recognised {
	Verdict     verdict = Verdict::Damaged;
	KnownBuild  build;  // Known: the table's. UnknownBuild: its checksum, and its build text if it has one; not `tested`
	std::string reason; // empty when it is known
};
Recognised Recognise(std::span<const uint8_t> file, const std::vector<KnownBuild>& builds);

// ---- The copy ----
// What becomes of a whole library of a build that is not in the table. Take: it is stored where there is no tested one, and used once Kyty's own look at it
// (lookByItself.h) has said yes, as for any other.
enum class Untested : uint8_t { Refuse, Take };
struct Order { // what decides which copy goes first, beside state.json
	std::vector<KnownBuild> builds; // the table
	std::string             kyty;
};
enum class How { GameStart, LookedFor }; // how a copy came, for state.json: with a game that was started, or because Kyty was told to look there

struct Taken {
	enum class Step {
		Stored,
		AlreadyThere,  // the same build is stored and whole
		NotThere,      // the game does not bring the library
		Refused,       // it does, and `found` says what is wrong with it
		Outranked,     // it is of use, but kMostCopies better ones are stored, or, for an untested one, a tested one
		Failed,        // a file could not be read or written
	};
	Step        step = Step::Failed;
	Recognised  found;  // what the game brings; without meaning for NotThere, and for Failed when the game's file could not be read
	std::string reason; // empty for Stored, AlreadyThere and NotThere
};

struct Loaded {
	enum class State { Ready, NoCopy, Unusable };
	State                         state = State::NoCopy;
	std::optional<CheckedLibrary> library; // when Ready
	std::string                   reason;  // Unusable: why. Ready: not empty when a better copy was passed over
	uint32_t                      dispatch_rule = 0; // Ready: what ContextSizes::dispatch_rule was the last time
	uint32_t                      resize_rule   = 0; // the same of ContextSizes::resize_rule
	std::string                   looked;            // Ready: which Kyty has looked by the rules of today and will not do so again (BeginLook); "": none
	std::string                   look_failed;       // Ready, and `looked` never got an answer: what became of the last look
	std::string                   refused_why;       // Ready, and the answer was a no: why, where that is known
};

// The rule by which LookAtDispatch (dispatchLook.h) says yes; the store keeps the number with the yes, and the host takes no other. Raise it when the rule changes.
// 1: a bare `true`, without what the GPU writes, at one size and in one color space.
inline constexpr uint32_t kDispatchRule = 2;
// The same for contexts whose network makes less than the output: a number of its own, so that a copy without this yes still runs the other ways.
inline constexpr uint32_t kResizeRule = 1;

struct ContextSize {
	Size     output;
	uint64_t bytes = 0; // what the library asks for at that output size
};
// What the library answered (check.h), and to what question: a build of Kyty whose functions are wrong gets wrong sizes, and the next one has to see that.
struct ContextSizes {
	uint32_t                 color_space = 0, profile = 0;
	std::string              kyty; // the build that asked
	std::vector<ContextSize> sizes;
	uint32_t                 dispatch_rule = 0; // a dispatch does what the host takes for granted, by the rule of this number (kDispatchRule, dispatchLook.h); 0: it does not. It is
	                                            // the library's: another Kyty with the same rule need not ask again
	uint32_t                 resize_rule = 0;   // the same for contexts whose pictures the library resizes itself (kResizeRule)
};

// Which game had QSSR running, and since when. It is written before the library's code runs and taken away when QSSR has stopped or the game has ended in
// order. So one that is there at a start is of a run that ended badly: after a hang of the GPU nothing else is left to say so.
struct RunMark {
	std::string title, since;
};

// The folder with the copies, `<first 12 digits of the checksum>.prx`, and what is known of them, `state.json`. A copy counts by its bytes alone:
// without state.json it still loads. Any thread, and any number of Kyty processes: who writes has the folder's lock. All of it waits for the disk.
class Store {
public:
	// `kyty`: this build of it. What another one has found out about an untested copy does not count: it may have functions that this one lacks, or lack some that this one
	// has. Empty: any counts.
	Store(std::filesystem::path folder, std::vector<KnownBuild> builds, Untested untested = Untested::Refuse, std::string kyty = {})
	    : folder_(std::move(folder)), order_ {std::move(builds), std::move(kyty)}, untested_(untested) {}

	// Takes the library out of a game: `game` is its folder, its archive, or the root of its archive ("x.zar!"). As the game itself would, it gets the
	// app overlay's file first.
	[[nodiscard]] Taken TakeFrom(const std::filesystem::path& game, How how) const;

	// A copy that was changed where it lies is one under a wrong name: it gets the name that its checksum now makes, and counts as an untested one from then on. What was
	// found out about the former one does not count for it. Once at the start of a game, before the copies are used. What was done, for the log; an entry with an error for
	// what was not.
	struct Renamed {
		std::string from, to, reason, error;
	};
	[[nodiscard]] std::vector<Renamed> NameChanged() const;

	// The best copy there is, read and checked again: the tested ones by rank, then the untested: first one that has passed Kyty's look, last one that has not, and
	// among equals the higher version. `checksum`: that copy and no other.
	[[nodiscard]] Loaded Load(const std::string& checksum = {}) const;

	// What the menu and the start of an upscaler go by, without anything of the library being loaded. `kyty`: as BeginLook's. Not whether the running game brings one.
	[[nodiscard]] CopyFacts Facts(const std::string& kyty) const;

	// Writes them to the copy of that checksum, which has to be there and whole. Empty: done; else what went wrong.
	[[nodiscard]] std::string KeepContextSizes(const std::string& checksum, const ContextSizes& asked) const;
	// Of these answers the one about its own resizing alone; the others stay as they are.
	[[nodiscard]] std::string KeepResizeRule(const std::string& checksum, const std::string& kyty, uint32_t rule) const;

	// Whether Kyty has to look at the best copy by itself (lookByItself.h): a yes is missing, and this build of Kyty (`kyty`) has not looked by the rules of today, nor
	// come to a bad end at it kMostTries times. What is not written here cannot keep an answer either: then there is no look.
	enum class Look { No, Yes, Unknown };
	static constexpr uint32_t kMostTries = 3;
	[[nodiscard]] Look        BeginLook(const std::string& kyty, std::string* error) const; // Unknown: `error` says why
	// That look at the copy of that checksum has come to a bad end of its own, `why`, and counts. Not one that the game's end has cut short: nobody calls this then.
	// Empty: done.
	[[nodiscard]] std::string LookFailed(const std::string& checksum, const std::string& kyty, const std::string& why) const;
	// Its answer was a no, and this is why, for the player. Empty: done.
	[[nodiscard]] std::string KeepWhy(const std::string& checksum, const std::string& kyty, const std::string& why) const;

	// The mark of a run. Mark returns only when it is on the disk; empty: done, else what went wrong. Like the rest it is one for the folder: two games at a
	// time with QSSR are not told apart.
	[[nodiscard]] std::optional<RunMark> LastMark() const;
	[[nodiscard]] std::string            Mark(const std::string& title) const;
	[[nodiscard]] std::string            ClearMark() const;

private:
	[[nodiscard]] std::string WriteMark(const std::optional<RunMark>& mark) const;

	std::filesystem::path folder_;
	Order                 order_;
	Untested              untested_;
};

} // namespace Picture::Upscale::Qssr
