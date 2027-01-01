#include "loader/gamePatch.h"

#include "common/assert.h"
#include "common/stringUtils.h"
#include "common/virtualMemory.h"
#include "graphics/picture/control/imageOptionsCatalog.h"
#include "kernel/memory.h"
#include "loader/elf.h"
#include "loader/loadedCode.h"
#include "loader/runtimeLinker.h"
#include "loader/systemContent.h"

#include <Zydis/Zydis.h>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <iterator>
#include <mutex>
#include <system_error>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <memory>
#include <nlohmann/json.hpp>
#include <string>
#include <utility>
#include <vector>

namespace Loader::GamePatch {

namespace {

constexpr uint64_t kPageSize = 0x4000;

// Where the console loads a title's executable. A patch's writes are placed by their offsets, wherever the program
// is loaded, but a number inside the patch's own code stays an address of the console's: the class of an object is
// told by comparing its first word with one.
constexpr uint64_t kConsoleBase = 0x400000;

struct Write {
	uint64_t             source_address = 0;
	uint64_t             target_address = 0;
	std::vector<uint8_t> off;
	std::vector<uint8_t> on;
	// PS Patch System XML, Type="mask": the bytes to find in the module (-1 is a wildcard, "??" in the file); the
	// write goes to where they are, plus mask_offset. source_address is set when the module is searched.
	std::vector<int16_t> pattern;
	int64_t              mask_offset = 0;
	std::vector<uint8_t> expected; // XML, Expect: the bytes that must be there; empty: the file says nothing
	size_t               cheat = SIZE_MAX; // in Plan::cheats, for one of Plan::writes
	bool                 room_as_written = false; // XML, CodeRoom="written": of the zeros behind the title's code its patch uses only what it writes
};

struct CheatRecord {
    std::string name;
    bool enabled = false;
    bool suppressed = false; // selected, but left out for this start; `refused` says why
    std::string refused;
    std::vector<Write> writes;
    std::string app_ver;     // XML: the game version the patch is for, "mask" = any (found by pattern)
    std::string note;        // XML, Note: what it does, for the player
    std::string switch_name; // XML, Switch: a variable of the environment; 0 leaves the patch out, whatever is chosen
    bool hidden = false;     // see LiveCheat
    bool replaces = false;   // see CheatInfo
};
struct LiveCheat {
    CheatInfo info;
    bool hidden = false; // a file of the player's own has the patch too and decides: not listed, its selection stays as it is
    uint64_t target = 0;
    uint8_t original = 0;
    uint8_t modified = 0;
};
struct Plan {
    bool strict_rva = false;
    bool relocate_console_immediates = true;
    bool restart_only = false;
    uint64_t source_base = 0;
    std::vector<CheatRecord> cheats;
	std::string              title_id;
	std::string              version;
	std::string              process;
	std::vector<Write>       writes;
	std::vector<std::string> mod_names;
	std::vector<uint64_t>    cave_pages;
	// A PS Patch System XML file: the console's addresses of one executable (AppElf), the original bytes read from the
	// loaded module (the file has none), several title IDs, the selection kept in <file>.enabled.
	bool                     xml = false;
	std::vector<std::string> title_ids;
};

using Json = nlohmann::json;

// What a patch file has written: the bytes that were there, for the files behind it.
struct Written {
	const Program*       program = nullptr;
	uint64_t             address = 0;
	std::vector<uint8_t> before;
	bool                 in_room = false, room_as_written = false; // in the zeros behind the title's code; of those, nothing but what it writes (Write)
};
// The patch files of this start, in the order in which they are applied: what comes with Kyty, then the player's. A patch that needs a place an earlier
// file has written is left out.
struct PatchFile {
	std::filesystem::path  path;
	std::unique_ptr<Plan>  pending; // until its module is loaded
	std::vector<uint64_t>  cave_pages;
	std::vector<Written>   written;
	std::vector<LiveCheat> cheats; // under g_live_mutex
};
std::vector<std::unique_ptr<PatchFile>> g_files;
std::mutex g_live_mutex;
// What the menu shows when the list is empty; the causes are in the log ("Game cheat error").
constexpr const char* kNoPatches = "No patches for this game.";
// Why a patch that is on was not applied, on its row in the menu.
constexpr const char* kOtherCode = "Not applied: the game's code is not what this patch was made for. Another version of the game?";
constexpr const char* kZeros     = "Not applied: the patch file gives zeros for code that is not zero in this game.";
constexpr const char* kNothing   = "Not applied: the patch file does not say what code it replaces.";
constexpr const char* kTwoPlaces = "Not applied: the patch fits more than one place in this game.";
constexpr const char* kFix       = "Not applied: one of Kyty's own fixes needs the same place in the game.";
constexpr const char* kOther     = "Not applied: another patch that is on needs the same place in the game.";
constexpr const char* kPreset    = "Not applied: with a Kyty upscaler the Render resolution row sets the size.";
std::string g_live_status = kNoPatches;
std::string g_unread;   // the player's files that could not be used, for TakeUnread
std::string g_left_out; // the patches that a fix of Kyty's or another file's patch kept out, for TakeNotice

bool Fail(std::string* error, std::string message) {
	*error = std::move(message);
	return false;
}

bool ParseBytes(const std::string& text, std::vector<uint8_t>* bytes) {
	if (text.empty() || (text.size() % 2) != 0 ||
	    !std::all_of(text.begin(), text.end(), [](unsigned char c) { return std::isxdigit(c) != 0; })) {
		return false;
	}

	bytes->resize(text.size() / 2);
	for (size_t index = 0; index < bytes->size(); index++) {
		(*bytes)[index] = static_cast<uint8_t>(std::stoul(text.substr(index * 2, 2), nullptr, 16));
	}
	return true;
}

// --- PS Patch System XML (the format console patch tools read from /data/.../patches/xml_prospero) ---------------
//   <Patch><TitleID><ID>PPSA01234</ID>...</TitleID>
//     <Metadata Title=".." Name=".." AppVer="01.002.001" AppElf="eboot.bin"><PatchList>
//       <Line Type="bytes" Address="0x0045ec831" Value="9090" />                  console address (image at 0x400000)
//       <Line Type="mask" Address="8b 83 ?? 0e" Offset="0x10" Value="b83c00" />   found by pattern, written at +Offset
//     </PatchList></Metadata> ...</Patch>
// Three attributes are Kyty's own; other tools pass over them. <Line Expect="..">: the bytes the line replaces, as many as Value has; others there,
// and the whole patch is left out. <Metadata Switch="KYTY_..">: with that variable at 0 the patch is left out of a start, also when it is on.
// <Metadata CodeRoom="written">: of the zeros behind the title's code the patch uses only what it writes. Without it a patch that writes one of them
// is left out where a fix of Kyty's is there (codeRoom.h).
// A patch with AppVer="mask" is for any version: all its lines are patterns. The file says nothing about which patches
// are on; that is <file>.enabled, one patch Name per line ('#' starts a comment), so the downloaded file stays as it is.

std::string XmlUnescape(std::string text) {
	static const std::pair<const char*, const char*> entities[] = {
	    {"&lt;", "<"}, {"&gt;", ">"}, {"&quot;", "\""}, {"&apos;", "'"}, {"&#39;", "'"}, {"&amp;", "&"}};
	for (const auto& [from, to]: entities) {
		for (size_t at = text.find(from); at != std::string::npos; at = text.find(from, at + std::strlen(to))) {
			text.replace(at, std::strlen(from), to);
		}
	}
	return text;
}

// The attributes of one start tag's text ("Line Type=\"bytes\" Address=...").
std::vector<std::pair<std::string, std::string>> XmlAttributes(const std::string& tag) {
	std::vector<std::pair<std::string, std::string>> out;
	size_t at = tag.find_first_of(" \t\r\n");
	while (at != std::string::npos && at < tag.size()) {
		at = tag.find_first_not_of(" \t\r\n/", at);
		if (at == std::string::npos) break;
		const auto eq = tag.find('=', at);
		if (eq == std::string::npos) break;
		const auto quote_at = tag.find_first_of("\"'", eq);
		if (quote_at == std::string::npos) break;
		const auto close = tag.find(tag[quote_at], quote_at + 1);
		if (close == std::string::npos) break;
		auto name = tag.substr(at, eq - at);
		name.erase(name.find_last_not_of(" \t\r\n") + 1);
		out.emplace_back(name, XmlUnescape(tag.substr(quote_at + 1, close - quote_at - 1)));
		at = close + 1;
	}
	return out;
}

std::string XmlAttribute(const std::vector<std::pair<std::string, std::string>>& attributes, const char* name) {
	for (const auto& [key, value]: attributes) {
		if (Common::EqualNoCase(key, name)) return value;
	}
	return {};
}

bool ParseNumber(const std::string& text, uint64_t* value) {
	if (text.empty()) return false;
	char* end = nullptr;
	errno     = 0;
	*value    = std::strtoull(text.c_str(), &end, 0);
	return errno == 0 && end == text.c_str() + text.size();
}

// The bytes one <Line> writes, by its Type. Hex strings may have spaces.
bool XmlLineBytes(const std::string& type, std::string value, std::vector<uint8_t>* bytes) {
	const auto strip = [](std::string s) {
		s.erase(std::remove_if(s.begin(), s.end(), [](unsigned char c) { return std::isspace(c) != 0; }), s.end());
		if (s.size() >= 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s.erase(0, 2);
		return s;
	};
	const auto little = [&](size_t size) {
		uint64_t number = 0;
		if (!ParseNumber(value, &number)) return false;
		bytes->resize(size);
		std::memcpy(bytes->data(), &number, size);
		return true;
	};
	if (Common::EqualNoCase(type, "bytes") || Common::EqualNoCase(type, "mask")) return ParseBytes(strip(value), bytes);
	if (Common::EqualNoCase(type, "byte")) return little(1);
	if (Common::EqualNoCase(type, "bytes16")) return little(2);
	if (Common::EqualNoCase(type, "bytes32")) return little(4);
	if (Common::EqualNoCase(type, "bytes64")) return little(8);
	if (Common::EqualNoCase(type, "float32") || Common::EqualNoCase(type, "float64")) {
		char*        end    = nullptr;
		const double number = std::strtod(value.c_str(), &end);
		if (value.empty() || end != value.c_str() + value.size()) return false;
		if (Common::EqualNoCase(type, "float32")) {
			const auto f = static_cast<float>(number);
			bytes->resize(4);
			std::memcpy(bytes->data(), &f, 4);
		} else {
			bytes->resize(8);
			std::memcpy(bytes->data(), &number, 8);
		}
		return true;
	}
	if (Common::EqualNoCase(type, "utf8")) {
		bytes->assign(value.begin(), value.end());
		bytes->push_back(0);
		return true;
	}
	return false;
}

bool ParsePattern(const std::string& text, std::vector<int16_t>* pattern) {
	std::string token;
	std::vector<std::string> tokens;
	for (const char c: text + " ") {
		if (std::isspace(static_cast<unsigned char>(c)) != 0) {
			if (!token.empty()) tokens.push_back(token);
			token.clear();
		} else {
			token += c;
		}
	}
	if (tokens.size() == 1 && tokens[0].size() > 2) {   // written without spaces
		const auto all = tokens[0];
		tokens.clear();
		for (size_t at = 0; at < all.size(); at += 2) tokens.push_back(all.substr(at, 2));
	}
	for (const auto& t: tokens) {
		if (t == "?" || t == "??") {
			pattern->push_back(-1);
		} else if (t.size() == 2 && std::isxdigit(static_cast<unsigned char>(t[0])) != 0 &&
		           std::isxdigit(static_cast<unsigned char>(t[1])) != 0) {
			pattern->push_back(static_cast<int16_t>(std::stoi(t, nullptr, 16)));
		} else {
			return false;
		}
	}
	return !pattern->empty();
}

std::filesystem::path SelectionPath(const std::filesystem::path& xml_path) {
	return xml_path.string() + ".enabled";
}

std::vector<std::string> ReadSelection(const std::filesystem::path& xml_path) {
	std::vector<std::string> names;
	std::ifstream            file(SelectionPath(xml_path));
	for (std::string line; std::getline(file, line);) {
		if (const auto hash = line.find('#'); hash != std::string::npos) line.erase(hash);
		line.erase(0, line.find_first_not_of(" \t\r"));
		line.erase(line.find_last_not_of(" \t\r") + 1);
		if (!line.empty()) names.push_back(line);
	}
	return names;
}

bool LoadXmlPlan(const std::filesystem::path& path, Plan* plan, std::string* error) {
	std::ifstream file(path, std::ios::binary);
	if (!file) {
		return Fail(error, "could not read the patch file");
	}
	std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
	for (size_t at = text.find("<!--"); at != std::string::npos; at = text.find("<!--", at)) {
		const auto end = text.find("-->", at);
		text.erase(at, end == std::string::npos ? std::string::npos : end + 3 - at);
	}
	const auto enabled_names = ReadSelection(path);
	const auto is_enabled    = [&](const std::string& name) {
        return std::find(enabled_names.begin(), enabled_names.end(), name) != enabled_names.end();
	};

	plan->xml = true;
	for (size_t at = text.find("<ID>"); at != std::string::npos; at = text.find("<ID>", at + 4)) {
		const auto end = text.find("</ID>", at);
		if (end == std::string::npos) break;
		auto id = text.substr(at + 4, end - at - 4);
		id.erase(0, id.find_first_not_of(" \t\r\n"));
		id.erase(id.find_last_not_of(" \t\r\n") + 1);
		plan->title_ids.push_back(id);
	}

	for (size_t at = text.find("<Metadata"); at != std::string::npos; at = text.find("<Metadata", at + 1)) {
		const auto tag_end = text.find('>', at);
		const auto end     = text.find("</Metadata>", at);
		if (tag_end == std::string::npos || end == std::string::npos) {
			return Fail(error, "unterminated <Metadata> in the patch file");
		}
		const auto  meta = XmlAttributes(text.substr(at + 1, tag_end - at - 1));
		CheatRecord cheat;
		cheat.name    = XmlAttribute(meta, "Name");
		cheat.app_ver = XmlAttribute(meta, "AppVer");
		cheat.note    = XmlAttribute(meta, "Note");
		cheat.switch_name = XmlAttribute(meta, "Switch");
		const auto elf  = XmlAttribute(meta, "AppElf");
		const auto room = XmlAttribute(meta, "CodeRoom");
		if (cheat.name.empty()) {
			return Fail(error, "a patch in the file has no Name");
		}
		if (!cheat.switch_name.empty() && !cheat.switch_name.starts_with("KYTY_")) {
			return Fail(error, "the Switch of patch '" + cheat.name + "' is not a KYTY_ variable");
		}
		if (!room.empty() && room != "written") {
			return Fail(error, "the CodeRoom of patch '" + cheat.name + "' is not 'written'");
		}
		if (plan->process.empty()) {
			plan->process = elf.empty() ? std::string("eboot.bin") : elf;
		} else if (!elf.empty() && !Common::EqualNoCase(elf, plan->process)) {
			::printf("Game patch: '%s' is for %s, only %s is supported in one file: left out\n", cheat.name.c_str(),
			         elf.c_str(), plan->process.c_str());
			continue;
		}
		bool usable = true;
		for (size_t line = text.find("<Line", tag_end); line != std::string::npos && line < end;
		     line        = text.find("<Line", line + 1)) {
			const auto line_end = text.find('>', line);
			const auto attrs    = XmlAttributes(text.substr(line + 1, line_end - line - 1));
			const auto type     = XmlAttribute(attrs, "Type");
			Write      write;
			write.room_as_written = !room.empty();
			if (!XmlLineBytes(type, XmlAttribute(attrs, "Value"), &write.on) || write.on.empty()) {
				::printf("Game patch: '%s' has a line of type '%s' this loader does not write: left out\n",
				         cheat.name.c_str(), type.c_str());
				usable = false;
				break;
			}
			if (Common::EqualNoCase(type, "mask")) {
				uint64_t offset = 0;
				auto     offset_text = XmlAttribute(attrs, "Offset");
				bool     negative    = !offset_text.empty() && offset_text[0] == '-';
				if (!offset_text.empty() && (offset_text[0] == '-' || offset_text[0] == '+')) offset_text.erase(0, 1);
				if (!ParsePattern(XmlAttribute(attrs, "Address"), &write.pattern) ||
				    (!offset_text.empty() && !ParseNumber(offset_text, &offset))) {
					return Fail(error, "invalid mask line in patch '" + cheat.name + "'");
				}
				write.mask_offset = negative ? -static_cast<int64_t>(offset) : static_cast<int64_t>(offset);
			} else if (!ParseNumber(XmlAttribute(attrs, "Address"), &write.source_address) ||
			           write.source_address < kConsoleBase) {
				return Fail(error, "invalid address in patch '" + cheat.name + "'");
			}
			if (const auto expect = XmlAttribute(attrs, "Expect");
			    !expect.empty() && (!XmlLineBytes("bytes", expect, &write.expected) || write.expected.size() != write.on.size())) {
				return Fail(error, "the Expect of a line in patch '" + cheat.name + "' does not have the bytes of its Value");
			}
			write.off.assign(write.on.size(), 0);   // read from the module when it is matched
			cheat.writes.push_back(std::move(write));
		}
		if (!usable || cheat.writes.empty()) {
			continue;
		}
		cheat.enabled = is_enabled(cheat.name);
		plan->cheats.push_back(std::move(cheat));
	}
	if (plan->cheats.empty()) {
		return Fail(error, "no usable patch in the file");
	}
	for (const auto& name: enabled_names) {
		if (std::none_of(plan->cheats.begin(), plan->cheats.end(), [&](const auto& c) { return c.name == name; })) {
			::printf("Game patch: '%s' in %s is not a patch of the file\n", name.c_str(),
			         SelectionPath(path).string().c_str());
		}
	}
	return true;
}

// The open-world title (PPSA38500 and its two regional ids): a fixed render preset (KYTY_RENDER_PRESET_PATCH, written
// before the cheat file is applied) changes the render-scale code at 0x62eadc0, which the community 1080p and 720p
// resolution cheats also patch. Their original bytes no longer match, and the whole cheat file failed ("Failed to apply
// game cheat"). Those cheats are left out for a start with a preset; the preset sets the resolution. By name, as the
// beta fork does it (dmorazasanchez/KytyPS5-Native-beta 08b86013e); there it applied with an HLX upscaler only.
bool RenderPresetOwnsResolution(const std::string& title_id, const std::string& cheat_name) {
    if (title_id != "PPSA38500" && title_id != "PPSA01547" && title_id != "PPSA29660") {
        return false;
    }
    const char* preset = std::getenv("KYTY_RENDER_PRESET_PATCH");
    if (preset == nullptr || *preset == '\0') {
        return false;
    }
    return cheat_name.starts_with("1080p") || cheat_name.starts_with("720p");
}

bool LoadPlan(const std::filesystem::path& path, Plan* plan, std::string* error) {
	if (Common::EqualNoCase(path.extension().string(), ".xml")) {
		return LoadXmlPlan(path, plan, error);
	}
	std::ifstream file(path, std::ios::binary);
	if (!file) {
		return Fail(error, "could not read cheat file");
	}

	const auto root = Json::parse(file, nullptr, false);
	if (!root.is_object() || !root.contains("id") || !root.contains("version") ||
	    !root.contains("process") || !root.contains("mods")) {
		return Fail(error, "expected a GoldHEN-style mods JSON file");
	}
	plan->strict_rva = root.contains("source_base");
    if (plan->strict_rva) plan->source_base = std::stoull(root["source_base"].get<std::string>(), nullptr, 16);
    plan->relocate_console_immediates = root.value("relocate_console_immediates", true);
    plan->restart_only = root.value("restart_only", false);
    plan->title_id = root["id"].get<std::string>();
	plan->version  = root["version"].get<std::string>();
	plan->process  = root["process"].get<std::string>();

    for (const auto& mod: root["mods"]) {
        CheatRecord cheat;
        cheat.name = mod["name"].get<std::string>();
        cheat.enabled = mod.value("enabled", true);
        cheat.suppressed = cheat.enabled && RenderPresetOwnsResolution(plan->title_id, cheat.name);
        if (cheat.suppressed) {
            cheat.refused = kPreset;
            ::printf("Game patch: '%s' left out for this start: the render preset (KYTY_RENDER_PRESET_PATCH) owns the "
                     "resolution; it stays selected\n", cheat.name.c_str());
        }
        if (cheat.enabled && !cheat.suppressed) plan->mod_names.push_back(cheat.name);
        for (const auto& entry: mod["memory"]) {
            Write write;
            write.source_address = std::stoull(entry["offset"].get<std::string>(), nullptr, 16);
            if (!ParseBytes(entry["off"].get<std::string>(), &write.off) ||
                !ParseBytes(entry["on"].get<std::string>(), &write.on) ||
                write.off.size() != write.on.size()) {
                return Fail(error, "invalid mod memory bytes");
            }
            write.cheat = plan->cheats.size();
            if (cheat.enabled && !cheat.suppressed) plan->writes.push_back(write);
            cheat.writes.push_back(std::move(write));
        }
        plan->cheats.push_back(std::move(cheat));
    }
	return true;
}

// A plan made for one region's copy also fits the others the catalog names (beta/image-options.json "region_of"), at the same version.
// Every write still checks the original bytes first, so another executable refuses it.
bool SameTitle(const std::string& running, const std::string& plan) {
	using Picture::Control::Catalog::CanonicalTitle;
	return Common::EqualNoCase(running, plan) || Common::EqualNoCase(CanonicalTitle(running.c_str()), CanonicalTitle(plan.c_str()));
}

bool ValidateGame(const Plan& plan, const Program* main_program, std::string* error) {
	if (main_program == nullptr || main_program->base_vaddr == 0) {
		return Fail(error, "main executable is not loaded");
	}
	std::string title_id;
	std::string version;
	if (plan.xml) {
		if (!SystemContentParamSfoGetString("TITLE_ID", &title_id) ||
		    std::none_of(plan.title_ids.begin(), plan.title_ids.end(),
		                 [&](const std::string& id) { return Common::EqualNoCase(id, title_id); })) {
			return Fail(error, "the patch file is not for this game's title ID");
		}
		return true;
	}
	if (!SystemContentParamSfoGetString("TITLE_ID", &title_id) ||
	    !SystemContentParamSfoGetString("APP_VER", &version) ||
	    !Common::EqualNoCase(main_program->file_name.filename().string(), plan.process) ||
	    !SameTitle(title_id, plan.title_id) || version != plan.version) {
		return Fail(error, "cheat file does not match the loaded game");
	}
	return true;
}

void Translate(const Program& program, uint64_t source_base, uint64_t source_address,
               uint64_t* target_address) {
	if (source_address >= source_base) {
		*target_address = program.base_vaddr + source_address - source_base;
		return;
	}
	*target_address = program.base_vaddr - (source_base - source_address);
}

bool IsInsideProgram(const Program& program, uint64_t address, size_t size) {
	return size != 0 && address >= program.base_vaddr &&
	       address + size <= program.base_vaddr + program.mapped_size;
}

// The bytes at a place as they were before Kyty's own changes and those of the files so far: what a patch is made for.
std::vector<uint8_t> Original(const Program& program, uint64_t target, size_t size) {
	const auto*          at = reinterpret_cast<const uint8_t*>(target);
	std::vector<uint8_t> bytes(at, at + size);
	const uint64_t       rva  = target - program.base_vaddr;
	const auto*          phdr = program.elf->GetPhdr();
	for (const auto& change: program.code_changes) {
		for (size_t i = 0; i < change.len; i++) {
			if (change.rva + i >= rva && change.rva + i - rva < size) bytes[change.rva + i - rva] = change.from[i];
		}
	}
	for (const auto& file: g_files) {
		for (auto it = file->written.rbegin(); it != file->written.rend(); ++it) { // (the last first: a patch may write a place twice)
			const auto& w = *it;
			if (w.program != &program || w.address >= target + size || target >= w.address + w.before.size()) continue;
			const uint64_t from = std::max(w.address, target), to = std::min(w.address + w.before.size(), target + size);
			std::copy_n(w.before.begin() + static_cast<ptrdiff_t>(from - w.address), to - from, bytes.begin() + static_cast<ptrdiff_t>(from - target));
		}
	}
	for (size_t i = 0; program.code_room.Kytys() && i < size; i++) {
		if (rva + i >= phdr->p_filesz && program.code_room.KytysAt(rva + i)) bytes[i] = 0;
	}
	return bytes;
}

bool IsZero(const std::vector<uint8_t>& bytes) {
	return std::all_of(bytes.begin(), bytes.end(), [](uint8_t byte) { return byte == 0; });
}

// Exact-RVA plans may write verified file-backed bytes or zero-filled executable page padding.
bool StrictWriteRange(const Program& program, const Write& w) {
    if (!IsInsideProgram(program, w.target_address, w.off.size())) return false;
    const auto rva = w.target_address - program.base_vaddr;
    const auto end = rva + w.off.size();
    if (end < rva) return false;
    const auto* eh = program.elf->GetEhdr();
    const auto* ph = program.elf->GetPhdr();
    for (Elf64_Half i = 0; i < eh->e_phnum; ++i) {
        const auto& s = ph[i];
        if ((s.p_type != PT_LOAD && s.p_type != PT_OS_RELRO) || s.p_memsz == 0 || rva < s.p_vaddr) continue; // (what the loader maps)
        const auto file_end = s.p_vaddr + s.p_filesz;
        const auto mem_end = s.p_vaddr + s.p_memsz;
        if (end <= file_end) return true;
        if ((s.p_flags & PF_X) && s.p_filesz == s.p_memsz && s.p_align &&
            (s.p_align & (s.p_align-1)) == 0 && rva >= mem_end &&
            end <= ((mem_end+s.p_align-1)&~(s.p_align-1)) && IsZero(w.off)) {
            for (Elf64_Half j=0; j<eh->e_phnum; ++j) {
                if (j != i && ph[j].p_type == PT_LOAD && ph[j].p_memsz &&
                    rva < ph[j].p_vaddr+ph[j].p_memsz && ph[j].p_vaddr < end) return false;
            }
            return true;
        }
    }
    return false;
}

enum class Fit { Fits, OtherCode, Zeros };

// Places the plan's writes and compares the bytes they replace with the module's. Outside of it there is nothing to compare: zeros there are
// a code cave that Kyty makes. Zeros inside it are bytes like any other (Zeros: only such ones differ).
Fit Compare(Plan* plan, const Program& program, uint64_t source_base) {
	Fit fit = Fit::Fits;
	for (auto& write: plan->writes) {
		Translate(program, source_base, write.source_address, &write.target_address);
		const bool zero = IsZero(write.off);
		if (!IsInsideProgram(program, write.target_address, write.off.size())) {
			if (!zero) return Fit::OtherCode;
		} else if (Original(program, write.target_address, write.off.size()) != write.off) {
			if (!zero) return Fit::OtherCode;
			fit = Fit::Zeros;
		}
	}
	return fit;
}

bool TranslateAndValidate(Plan* plan, const Program& program, uint64_t source_base) {
    if (plan->strict_rva) {
        for (auto& w: plan->writes) {
            if (w.source_address < source_base || w.source_address-source_base >= program.mapped_size) return false;
            Translate(program, source_base, w.source_address, &w.target_address);
            if (!StrictWriteRange(program,w) ||
                Original(program, w.target_address, w.off.size()) != w.off) {
                ::printf("Game cheat: strict original-byte mismatch at source 0x%llx\n",
                         static_cast<unsigned long long>(w.source_address));
                return false;
            }
        }
        for (size_t i=0;i<plan->writes.size();++i) for(size_t j=i+1;j<plan->writes.size();++j) {
            const auto& a=plan->writes[i]; const auto& z=plan->writes[j];
            if (a.target_address < z.target_address+z.off.size() && z.target_address < a.target_address+a.off.size()) return false;
        }
        return true;
    }
	return Compare(plan, program, source_base) == Fit::Fits;
}

// The first place in the module's loaded segments where a pattern is, as an offset from the module's start; how many
// places there are in *count (a pattern a patch author made should be there once).
bool FindPattern(const Program& program, const std::vector<int16_t>& pattern, uint64_t* rva, int* count) {
	*count           = 0;
	const auto* ehdr = program.elf->GetEhdr();
	const auto* phdr = program.elf->GetPhdr();
	const auto  same = [](uint8_t byte, int16_t want) { return want < 0 || byte == static_cast<uint8_t>(want); };
	for (Elf64_Half index = 0; index < ehdr->e_phnum; index++) {
		const auto& segment = phdr[index];
		if (segment.p_type != PT_LOAD || segment.p_filesz < pattern.size()) {
			continue;
		}
		const auto* begin = reinterpret_cast<const uint8_t*>(program.base_vaddr + segment.p_vaddr);
		const auto* end   = begin + segment.p_filesz;
		for (const auto* found = std::search(begin, end, pattern.begin(), pattern.end(), same); found != end;
		     found             = std::search(found + 1, end, pattern.begin(), pattern.end(), same)) {
			if ((*count)++ == 0) {
				*rva = static_cast<uint64_t>(found - begin) + segment.p_vaddr;
			}
		}
	}
	// Where one of Kyty's changes, or an earlier file's, is on such a place.
	struct Change {
		uint64_t rva, len;
	};
	std::vector<Change> changes;
	for (const auto& change: program.code_changes) changes.push_back({change.rva, change.len});
	for (const auto& file: g_files) {
		for (const auto& w: file->written) {
			if (w.program == &program && IsInsideProgram(program, w.address, w.before.size())) changes.push_back({w.address - program.base_vaddr, w.before.size()});
		}
	}
	std::vector<uint64_t> found_there; // (two changes beside each other: the place counts once)
	for (const auto& change: changes) {
		const uint64_t before = pattern.size() - 1, from = change.rva > before ? change.rva - before : 0;
		if (from + 2 * pattern.size() + change.len > phdr->p_filesz) continue;
		const auto     bytes = Original(program, program.base_vaddr + from, change.rva - from + change.len + before);
		for (auto found = std::search(bytes.begin(), bytes.end(), pattern.begin(), pattern.end(), same); found != bytes.end();
		     found      = std::search(found + 1, bytes.end(), pattern.begin(), pattern.end(), same)) {
			const uint64_t at = from + static_cast<uint64_t>(found - bytes.begin());
			if (at >= change.rva + change.len || at + pattern.size() <= change.rva || std::find(found_there.begin(), found_there.end(), at) != found_there.end()) continue;
			// (a change that leaves the pattern as it is: found above)
			if (std::equal(pattern.begin(), pattern.end(), reinterpret_cast<const uint8_t*>(program.base_vaddr + at), [&](int16_t want, uint8_t byte) { return same(byte, want); })) continue;
			found_there.push_back(at);
			if ((*count)++ == 0 || at < *rva) *rva = at; // (the first in the title's own code, whoever changed it)
		}
	}
	return *count > 0;
}

// Not in this start: it stays chosen, and its row says why it does nothing.
void LeaveOut(CheatRecord* cheat, std::string refused) {
	cheat->suppressed = true;
	cheat->refused    = std::move(refused);
}

// XML: the patches' executable by its name. Each line is placed (a pattern searched, an address taken as the console's)
// and the bytes it replaces read from the module. A patch with a line that cannot be placed is left out, the others stay.
bool MatchesXml(Plan* plan, const Program& program, uint64_t* source_base) {
	if (!Common::EqualNoCase(program.file_name.filename().string(), plan->process)) {
		return false;
	}
	*source_base = kConsoleBase;
	plan->writes.clear();
	plan->mod_names.clear();
	for (auto& cheat: plan->cheats) {
		std::string problem;
		for (auto& write: cheat.writes) {
			if (!write.pattern.empty()) {
				uint64_t rva   = 0;
				int      count = 0;
				if (!FindPattern(program, write.pattern, &rva, &count)) {
					problem = "its pattern is not in " + plan->process;
					break;
				}
				if (count > 1) {
					::printf("Game patch: '%s': its pattern is in %s %d times, the first is patched\n", cheat.name.c_str(),
					         plan->process.c_str(), count);
				}
				write.source_address = kConsoleBase + rva + static_cast<uint64_t>(write.mask_offset);
			}
			Translate(program, kConsoleBase, write.source_address, &write.target_address);
			if (!IsInsideProgram(program, write.target_address, write.on.size())) {
				problem = "an address is outside " + plan->process;
				break;
			}
			write.off   = Original(program, write.target_address, write.on.size());
			write.cheat = static_cast<size_t>(&cheat - plan->cheats.data());
			if (!write.expected.empty() && write.expected != write.off) {
				char where[32];
				std::snprintf(where, sizeof(where), "0x%llx", static_cast<unsigned long long>(write.source_address));
				problem = plan->process + " has other bytes at " + where + " than it replaces";
				break;
			}
		}
		if (!problem.empty()) {
			if (cheat.enabled && !cheat.suppressed) {
				::printf("Game patch: '%s' left out: %s (another version of the game?)\n", cheat.name.c_str(),
				         problem.c_str());
				LeaveOut(&cheat, kOtherCode);
			}
			cheat.writes.clear();
			continue;
		}
		if (cheat.enabled && !cheat.suppressed) {
			plan->writes.insert(plan->writes.end(), cheat.writes.begin(), cheat.writes.end());
			plan->mod_names.push_back(cheat.name);
		}
	}
	return true;
}

// Whether the plan is for this module, and where its addresses count from. *refused: why the title's own executable is not it.
bool Matches(Plan* plan, const Program& program, uint64_t* source_base, const char** refused) {
	if (plan->xml) {
		return MatchesXml(plan, program, source_base);
	}
    if (plan->strict_rva) {
        if (!Common::EqualNoCase(program.file_name.filename().string(),plan->process)) return false;
        *source_base=plan->source_base;
        return TranslateAndValidate(plan,program,*source_base);
    }
	const auto anchor = std::find_if(plan->writes.begin(), plan->writes.end(),
	                                 [](const Write& write) { return !IsZero(write.off); });
	const bool executable = Common::EqualNoCase(program.file_name.filename().string(), plan->process);
	if (anchor == plan->writes.end() || program.mapped_size < anchor->off.size()) {
		if (executable) *refused = anchor == plan->writes.end() ? kNothing : kOtherCode;
		return false;
	}

	// Every base at which all the bytes fit; two are one too many, for nothing says which was meant.
	std::vector<uint64_t> bases;
	bool                  zeros = false;
	const auto            look  = [&](uint64_t base) {
		if (std::find(bases.begin(), bases.end(), base) != bases.end()) return;
		const Fit fit = Compare(plan, program, base);
		if (fit == Fit::Fits) bases.push_back(base);
		zeros = zeros || fit == Fit::Zeros;
	};
	// The addresses of such files are the console's, or count from the start of the executable. A file that fits at one of the two is not
	// looked for elsewhere: a short original is found in many places by chance.
	look(kConsoleBase);
	look(0);
	const auto* ehdr = program.elf->GetEhdr();
	const auto* phdr = program.elf->GetPhdr();
	for (Elf64_Half index = 0; index < ehdr->e_phnum && bases.empty(); index++) {
		const auto& segment = phdr[index];
		if ((segment.p_type != PT_LOAD && segment.p_type != PT_OS_RELRO) ||
		    segment.p_filesz < anchor->off.size()) {
			continue;
		}

		const auto* begin = reinterpret_cast<const uint8_t*>(program.base_vaddr + segment.p_vaddr);
		const auto* end   = begin + segment.p_filesz;
		for (auto* current = begin; current < end && bases.size() < 2;) {
			const auto* found = std::search(current, end, anchor->off.begin(), anchor->off.end());
			if (found == end) {
				break;
			}
			const auto rva = static_cast<uint64_t>(found - begin) + segment.p_vaddr;
			if (anchor->source_address >= rva) {
				look(anchor->source_address - rva);
			}
			current = found + 1;
		}
	}
	if (bases.size() != 1) {
		if (executable) {
			*refused = !bases.empty() ? kTwoPlaces : zeros ? kZeros : kOtherCode;
		}
		return false;
	}
	*source_base = bases.front();
	return TranslateAndValidate(plan, program, *source_base);
}

// Whether a write goes to the zeros behind the title's code (codeRoom.h).
bool InCodeRoom(const LoadedCode& code, uint64_t target, size_t size) {
	const auto begin = reinterpret_cast<uint64_t>(code.text) + code.bytes;
	return code.text != nullptr && target < begin + code.spare && target + size > begin;
}
// Whether a write needs a place that one of Kyty's fixes has: on code that it changed, or in the room behind the code. Where Kyty has nothing there, the room becomes the patch's.
bool NeedsFixesPlace(const Write& write, Program* program) {
	const auto     code = CodeOf(program);
	const uint64_t rva = write.target_address - program->base_vaddr, end = rva + write.on.size();
	if (std::any_of(program->code_changes.begin(), program->code_changes.end(), [&](const BytePatch& c) { return rva < uint64_t {c.rva} + c.len && c.rva < end; })) return true;
	if (!InCodeRoom(code, write.target_address, write.on.size())) return false;
	return !(write.room_as_written ? program->code_room.TakeForPlayer(rva) : program->code_room.TakeForPlayer());
}
// Whether an earlier file's patch has written there, or may use it: who writes in the room behind the code has all of it, unless both say what they use (codeRoom.h).
bool NeedsOthersPlace(const Write& write, Program* program) {
	const bool in_room = InCodeRoom(CodeOf(program), write.target_address, write.on.size());
	return std::any_of(g_files.begin(), g_files.end(), [&](const auto& file) {
		return std::any_of(file->written.begin(), file->written.end(), [&](const Written& w) {
			if (in_room && w.in_room && w.program == program && !(write.room_as_written && w.room_as_written)) return true;
			return write.target_address < w.address + w.before.size() && w.address < write.target_address + write.on.size();
		});
	});
}
// Kyty's fixes come before patches (codeRoom.h), and what comes with Kyty before the player's: a patch that needs the place of one is left out whole, the others
// stay. It remains chosen, its row says why, and the player is told (TakeNotice).
void LeaveTakenPlaces(Plan* plan, Program* program) {
	std::vector<std::pair<size_t, bool>> out; // (a patch, whether a fix has its place)
	const auto                           is_out = [&](size_t i) { return std::any_of(out.begin(), out.end(), [i](const auto& o) { return o.first == i; }); };
	for (const auto& write: plan->writes) {
		if (write.cheat < plan->cheats.size() && !is_out(write.cheat) && NeedsOthersPlace(write, program)) out.emplace_back(write.cheat, false);
	}
	for (const auto& write: plan->writes) {
		if (write.cheat < plan->cheats.size() && !is_out(write.cheat) && NeedsFixesPlace(write, program)) out.emplace_back(write.cheat, true);
	}
	for (const auto& [i, fix]: out) {
		auto& cheat = plan->cheats[i];
		LeaveOut(&cheat, fix ? kFix : kOther);
		std::erase_if(plan->writes, [i = i](const Write& write) { return write.cheat == i; });
		std::erase(plan->mod_names, cheat.name);
		::printf("Game patch: '%s' left out: %s has the place that it needs\n", cheat.name.c_str(), fix ? "one of Kyty's own fixes" : "a patch of another file");
		std::scoped_lock lock(g_live_mutex);
		g_left_out += (g_left_out.empty() ? "" : ", ") + cheat.name;
	}
}

void ReleaseCaves(std::vector<uint64_t>* cave_pages) {
	for (auto page = cave_pages->rbegin(); page != cave_pages->rend(); ++page) {
		EXIT_IF(!Libs::LibKernel::Memory::FreeGuestMemory(*page, kPageSize));
	}
	cave_pages->clear();
}

bool AllocateCave(Plan* plan, const Program& program, std::string* error) {
	std::vector<uint64_t> pages;
	for (const auto& write: plan->writes) {
		if (IsInsideProgram(program, write.target_address, write.off.size())) {
			continue;
		}
		if (!IsZero(write.off)) {
			return Fail(error, "non-zero write is outside the matched module");
		}

		const auto write_end = write.target_address + write.off.size();
		for (auto page = write.target_address & ~(kPageSize - 1); page < write_end;
		     page += kPageSize) {
			const bool there = std::any_of(g_files.begin(), g_files.end(), [page](const auto& file) { // (an earlier file's cave)
				return std::find(file->cave_pages.begin(), file->cave_pages.end(), page) != file->cave_pages.end();
			});
			if (!there && std::find(pages.begin(), pages.end(), page) == pages.end()) {
				pages.push_back(page);
			}
		}
	}

	for (const auto page: pages) {
		const auto allocated = Libs::LibKernel::Memory::AllocateRuntimeMemory(
		    page, kPageSize, Common::VirtualMemory::Mode::ExecuteReadWrite, "game_cheat_code_cave",
		    true);
		if (allocated != page) {
			if (allocated != 0) {
				Libs::LibKernel::Memory::FreeGuestMemory(allocated, kPageSize);
			}
			ReleaseCaves(&plan->cave_pages);
			return Fail(error, "could not allocate code-cave page");
		}
		plan->cave_pages.push_back(page);
	}
	return true;
}


struct Moved {
	uint32_t moved = 0;
	uint32_t left  = 0;
};

// The addresses of the console's layout in the code of a write, moved to where the program is: a 64-bit immediate
// whole, and a 32-bit one that is compared, which is the low half of a pointer. One that is loaded, or compared as
// 64 bits, would need the upper half the program's address has here: left as written and counted. Bytes that do
// not decode as instructions to their end are data and stay.
void MoveConsoleAddresses(std::vector<uint8_t>* code, const Program& program, Moved* result) {
	static const ZydisDecoder decoder = [] {
		ZydisDecoder value {};
		EXIT_IF(!ZYAN_SUCCESS(ZydisDecoderInit(&value, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64)));
		return value;
	}();
	struct Fix {
		size_t   offset;
		size_t   size;
		uint64_t value;
	};
	std::vector<Fix> fixes;
	uint32_t         left = 0;
	const auto       in_console = [&](uint64_t value) { return value >= kConsoleBase && value - kConsoleBase < program.mapped_size; };
	for (size_t at = 0; at < code->size();) {
		ZydisDecodedInstruction instruction {};
		ZydisDecodedOperand     operands[ZYDIS_MAX_OPERAND_COUNT] {};
		if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&decoder, code->data() + at, code->size() - at, &instruction, operands))) {
			return;
		}
		for (const auto& imm: instruction.raw.imm) {
			if (imm.is_relative || (imm.size != 32 && imm.size != 64)) {
				continue;
			}
			const uint64_t value = imm.size == 64 ? imm.value.u : (imm.value.u & 0xffffffffull);
			if (!in_console(value)) {
				continue;
			}
			const uint64_t here = program.base_vaddr + (value - kConsoleBase);
			if (imm.size == 64) {
				fixes.push_back({at + imm.offset, 8, here});
			} else if (instruction.mnemonic == ZYDIS_MNEMONIC_CMP && instruction.operand_width == 32) {
				fixes.push_back({at + imm.offset, 4, here & 0xffffffffull});
			} else {
				left++;
			}
		}
		// An absolute address in a memory operand (no base, no index, not RIP-relative) has 32 bits only.
		if (instruction.raw.disp.size == 32 && instruction.raw.modrm.mod == 0 &&
		    ((instruction.raw.modrm.rm == 4 && instruction.raw.sib.base == 5 && instruction.raw.sib.index == 4)) &&
		    in_console(static_cast<uint64_t>(instruction.raw.disp.value) & 0xffffffffull)) {
			left++;
		}
		at += instruction.length;
	}
	for (const auto& fix: fixes) {
		std::memcpy(code->data() + fix.offset, &fix.value, fix.size);
	}
	result->moved += static_cast<uint32_t>(fixes.size());
	result->left += left;
}

bool ApplyWrites(Plan* plan, Program& program, std::vector<Written>* written, std::string* error) {
	const auto code = CodeOf(&program);
	if (!AllocateCave(plan, program, error)) {
		return false;
	}

	// The title's own executable is the one whose address on the console is known.
	// Not for a PS Patch System XML file: its patches reach the game's code relative to where they are written, and a
	// number in them that looks like a console address is a value (a hash compared with cmp, for one).
	if (!plan->xml && plan->relocate_console_immediates &&
	    Common::EqualNoCase(program.file_name.filename().string(), plan->process) && program.base_vaddr != kConsoleBase) {
		Moved moved;
		for (auto& write: plan->writes) {
			MoveConsoleAddresses(&write.on, program, &moved);
		}
		if (moved.moved != 0 || moved.left != 0) {
			::printf("Game cheat: %u addresses of the console's layout in the patches' code moved to the game's here, %u left as "
			         "written (they need the upper half of the address)\n",
			         moved.moved, moved.left);
		}
	}

	for (int external = 1; external >= 0; external--) {
		for (const auto& write: plan->writes) {
			if (static_cast<int>(
			        !IsInsideProgram(program, write.target_address, write.on.size())) != external) {
				continue;
			}
			const auto* there = reinterpret_cast<const uint8_t*>(write.target_address);
			written->push_back({&program, write.target_address, {there, there + write.on.size()}, InCodeRoom(code, write.target_address, write.on.size()), write.room_as_written});
			std::memcpy(reinterpret_cast<void*>(write.target_address), write.on.data(),
			            write.on.size());
			if (!Common::VirtualMemory::FlushInstructionCache(write.target_address,
			                                                  write.on.size())) {
				return Fail(error, "could not finalize cheat write");
			}
		}
	}
	return true;
}

// Called only after the loader has matched and translated the current module.
// Runtime toggling is restricted to exactly one changed instruction byte,
// with all other bytes checked and the module mapping verified.
void PublishCheats(PatchFile* file, const Plan& plan, Program* program, uint64_t source_base) {
    std::vector<LiveCheat> items;
    const auto code = CodeOf(program);
    for (const auto& entry : plan.cheats) {
        LiveCheat c;
        c.info.name = entry.name;
        c.info.enabled = entry.enabled;
        c.info.applied = entry.enabled && !entry.suppressed && program != nullptr;
        c.info.refused = entry.refused;
        c.info.note = entry.note;
        c.info.replaces = entry.replaces;
        c.hidden = entry.hidden;
        if (program && !plan.restart_only && entry.writes.size() == 1) {
            const auto& w = entry.writes.front();
            uint64_t target = 0;
            Translate(*program, source_base, w.source_address, &target);
            // (a byte in the room behind the code changes in play only where a patch had that room from the start: else it is Kyty's to use)
            if (IsInsideProgram(*program, target, w.off.size()) &&
                (program->code_room.Players() || !InCodeRoom(code, target, w.off.size()))) {
                size_t changed = w.off.size();
                for (size_t k = 0; k < w.off.size(); ++k) {
                    if (w.off[k] != w.on[k]) {
                        if (changed != w.off.size()) { changed = w.off.size(); break; }
                        changed = k;
                    }
                }
                if (changed < w.off.size() &&
                    std::memcmp(reinterpret_cast<const void*>(target),
                                entry.enabled ? w.on.data() : w.off.data(),
                                w.off.size()) == 0) {
                    c.info.live = true;
                    c.target = target + changed;
                    c.original = w.off[changed];
                    c.modified = w.on[changed];
                }
            }
        }
        items.push_back(std::move(c));
    }
    std::scoped_lock lock(g_live_mutex);
    file->cheats = std::move(items);
    g_live_status = kNoPatches;
}

// The patches that are on do not fit the title's executable. (They may be for a module that is loaded later: applied then, the reason goes.)
void SayRefused(PatchFile* file, const char* why) {
	::printf("Game cheat: %s\n", why);
	std::scoped_lock lock(g_live_mutex);
	for (auto& cheat: file->cheats) {
		if (cheat.info.enabled && cheat.info.refused.empty()) cheat.info.refused = why;
	}
}

} // namespace
std::string TakeUnread() {
	std::scoped_lock lock(g_live_mutex);
	return std::exchange(g_unread, {});
}
std::string TakeNotice() {
	std::scoped_lock lock(g_live_mutex);
	return std::exchange(g_left_out, {});
}
namespace {

// *error: the cause, for the log. *changed: the file no longer is the one that was read at start.
bool SaveSelection(const PatchFile& file, size_t index, bool enabled, std::string* error, bool* changed) {
    if (Common::EqualNoCase(file.path.extension().string(), ".xml")) {
        // The XML file stays as downloaded: the selection is the names in <file>.enabled.
        const auto path = SelectionPath(file.path);
        const auto temp = path.string() + ".kyty-live.tmp";
        auto names = ReadSelection(file.path); // (as it is now: the Decky plugin writes it too)
        std::erase(names, file.cheats[index].info.name);
        if (enabled) names.push_back(file.cheats[index].info.name);
        {
            std::ofstream output(temp, std::ios::binary | std::ios::trunc);
            if (!output) return Fail(error, "Cannot write the patch selection");
            output << "# patches of " << file.path.filename().string() << " that are on, one Name per line\n";
            for (const auto& name : names) output << name << '\n';
            if (!output.flush()) return Fail(error, "Failed to save the patch selection");
        }
        std::error_code ec;
        std::filesystem::rename(temp, path, ec);
        if (ec) {
            std::filesystem::remove(temp, ec);
            return Fail(error, "Failed to replace the patch selection");
        }
        return true;
    }
    std::ifstream input(file.path, std::ios::binary);
    if (!input) return Fail(error, "Could not open the JSON cheat file");
    auto json = Json::parse(input, nullptr, false);
    if (!json.is_object() || !json.contains("mods") || !json["mods"].is_array() ||
        index >= json["mods"].size()) {
        *changed = true;
        return Fail(error, "Cheat plan changed externally");
    }
    auto& entry = json["mods"][index];
    if (!entry.is_object() || !entry.contains("name") ||
        entry["name"].get<std::string>() != file.cheats[index].info.name) {
        *changed = true;
        return Fail(error, "Cheat order changed externally");
    }
    entry["enabled"] = enabled;
    const auto temp = file.path.string() + ".kyty-live.tmp";
    {
        std::ofstream output(temp, std::ios::binary | std::ios::trunc);
        if (!output) return Fail(error, "Cannot write the updated cheat plan");
        output << json.dump(2) << '\n';
        output.flush();
        if (!output) {
            std::error_code ec;
            std::filesystem::remove(temp, ec);
            return Fail(error, "Failed to save the updated cheat plan");
        }
    }
    std::error_code ec;
    std::filesystem::rename(temp, file.path, ec);
    if (ec) {
        std::filesystem::remove(temp, ec);
        return Fail(error, "Failed to replace the cheat plan");
    }
    return true;
}

} // namespace

std::vector<CheatInfo> ListCheats() {
    std::scoped_lock lock(g_live_mutex);
    std::vector<CheatInfo> result;
    for (const auto& file : g_files) {
        for (const auto& c : file->cheats) {
            if (!c.hidden) result.push_back(c.info);
        }
    }
    return result;
}

std::string CheatStatus() {
    std::scoped_lock lock(g_live_mutex);
    return g_live_status;
}

namespace {

// Whether a byte may be in an instruction with one of `size` bytes at `address`.
bool OneInstruction(uint64_t byte, uint64_t address, size_t size) {
	constexpr uint64_t kLongest = 15;
	return address < byte + kLongest && byte < address + size + kLongest;
}
// A patch of one file in an instruction that another file's has changed is not one to switch in play.
void KeepApart() {
	std::scoped_lock lock(g_live_mutex);
	for (const auto& file: g_files) {
		for (auto& cheat: file->cheats) {
			cheat.info.live = cheat.info.live && std::none_of(g_files.begin(), g_files.end(), [&](const auto& other) {
				return other != file && std::any_of(other->written.begin(), other->written.end(), [&](const Written& w) { return OneInstruction(cheat.target, w.address, w.before.size()); });
			});
		}
	}
}

} // namespace

CheatToggleResult ToggleCheat(size_t index) {
    std::scoped_lock lock(g_live_mutex);
    PatchFile* file = nullptr;
    size_t place = 0; // in the file's own list
    for (const auto& f : g_files) {
        for (size_t i = 0; i < f->cheats.size() && file == nullptr; i++) {
            if (!f->cheats[i].hidden && index-- == 0) file = f.get(), place = i;
        }
        if (file != nullptr) break;
    }
    if (file == nullptr) return {};
    auto& c = file->cheats[place];
    // (the menu shows the message on every row: the patch's name in front)
    const auto refused = [&c](const char* why) -> CheatToggleResult {
        ::printf("Game cheat: %s not changed: %s\n", c.info.name.c_str(), why);
        return {false, false, c.info.name + ": not changed. It does not fit the running game."};
    };
    const bool next = !c.info.enabled;
    bool changed_live = false;
    if (c.info.live) {
        // x86 instruction-byte replacement is atomic. Reject unexpected
        // bytes; never rewrite a live multi-byte jump or release its code cave.
        auto& byte = *reinterpret_cast<uint8_t*>(c.target);
        std::atomic_ref<uint8_t> atomic_byte(byte);
        uint8_t expected = c.info.applied ? c.modified : c.original;
        const uint8_t desired = next ? c.modified : c.original;
        if (!atomic_byte.compare_exchange_strong(expected, desired,
                    std::memory_order_seq_cst)) {
            return refused("the game's code at its address changed");
        }
        if (!Common::VirtualMemory::FlushInstructionCache(c.target, 1)) {
            uint8_t rollback = desired;
            (void)atomic_byte.compare_exchange_strong(rollback,
                 c.info.applied ? c.modified : c.original);
            return refused("instruction-cache refresh failed");
        }
        changed_live = true;
    }
    std::string error;
    bool file_changed = false;
    if (!SaveSelection(*file, place, next, &error, &file_changed)) {
        if (changed_live) {
            auto& byte = *reinterpret_cast<uint8_t*>(c.target);
            std::atomic_ref<uint8_t> atomic_byte(byte);
            uint8_t rollback = next ? c.modified : c.original;
            (void)atomic_byte.compare_exchange_strong(rollback,
                c.info.applied ? c.modified : c.original);
            (void)Common::VirtualMemory::FlushInstructionCache(c.target, 1);
        }
        ::printf("Game cheat: %s not saved: %s\n", c.info.name.c_str(), error.c_str());
        return {false, false, file_changed ? "The patch file was changed. Restart the game, then try again." : "Could not save."};
    }
    c.info.enabled = next;
    if (changed_live) {
        c.info.applied = next;
        for (const auto& other : g_files) { // (as KeepApart: this one has changed the instruction now)
            for (auto& near : other->cheats) near.info.live = near.info.live && (other.get() == file || !OneInstruction(near.target, c.target, 1));
        }
    }
    return {true, changed_live,
            c.info.name + (!changed_live ? ": saved." : next ? ": on now and at every start." : ": off now and at every start.")};
}

namespace {

// Whether the patch is for this version of the game; "mask" patches find their places themselves.
bool ForVersion(const CheatRecord& cheat, const std::string& version) {
	return cheat.app_ver.empty() || Common::EqualNoCase(cheat.app_ver, "mask") || cheat.app_ver == version;
}

bool ApplyPending(PatchFile* file, Program* program);

// A patch file as read, before anything of it is applied.
struct Loaded {
	Plan        plan;
	std::string error; // why it is not usable for this title
	bool        usable = false;
};

bool ApplyFile(const std::filesystem::path& plan_path, Loaded loaded, const std::vector<std::string>& hidden, Program* main_program, const std::vector<Program*>& programs) {
    PatchFile* file = nullptr;
    {
        std::scoped_lock lock(g_live_mutex);
        g_files.push_back(std::make_unique<PatchFile>());
        file = g_files.back().get();
        file->path = plan_path;
        g_live_status = "Reading the patches.";
    }
	Plan& plan = loaded.plan;
	if (!loaded.usable) {
        {
            std::scoped_lock lock(g_live_mutex);
            g_live_status = "The patches for this game could not be used.";
        }
		::printf("Game cheat error: %s: %s\n", plan_path.filename().string().c_str(), loaded.error.c_str());
		if (!Common::EqualNoCase(plan_path.extension().string(), ".xml")) return false;
		std::scoped_lock lock(g_live_mutex); // nothing of it is written: the title runs without the file, and the player is told
		g_unread += (g_unread.empty() ? "" : ", ") + plan_path.filename().string();
		return true;
	}
	if (plan.xml) {
		// A patch for another version than the game's is left out; "mask" patches find their places themselves.
		std::string version;
		(void)SystemContentParamSfoGetString("APP_VER", &version);
		// A file may hold the same patch once per game version (one <Metadata> per AppVer, the same Name): the copies for
		// other versions are dropped when this version has its own, so the list shows the patch once. A patch that
		// exists for other versions only stays listed and is left out below, as before.
		std::vector<std::string> mine;
		for (const auto& cheat: plan.cheats) {
			if (cheat.app_ver == version) mine.push_back(cheat.name);
		}
		std::erase_if(plan.cheats, [&](const CheatRecord& cheat) {
			return !ForVersion(cheat, version) &&
			       std::find(mine.begin(), mine.end(), cheat.name) != mine.end();
		});
		size_t enabled = 0;
		for (auto& cheat: plan.cheats) {
			if (std::find(hidden.begin(), hidden.end(), cheat.name) != hidden.end()) {
				if (cheat.enabled) ::printf("Game patch: '%s' of %s left out: the player's own file has it and decides\n", cheat.name.c_str(), plan_path.filename().string().c_str());
				cheat.hidden = true;
				LeaveOut(&cheat, {});
				continue;
			}
			// (what the player reads on its row: Kyty's is not there, also where this one is off or does not fit)
			cheat.replaces = std::any_of(g_files.begin(), g_files.end(), [&](const auto& other) {
				return std::any_of(other->cheats.begin(), other->cheats.end(), [&](const LiveCheat& c) { return c.hidden && c.info.name == cheat.name; });
			});
			if (!ForVersion(cheat, version)) {
				if (cheat.enabled) {
					::printf("Game patch: '%s' is for version %s, the game is %s: left out\n", cheat.name.c_str(),
					         cheat.app_ver.c_str(), version.c_str());
				}
				if (cheat.enabled) LeaveOut(&cheat, kOtherCode);
				cheat.writes.clear();
			} else if (const char* value = cheat.switch_name.empty() ? nullptr : std::getenv(cheat.switch_name.c_str());
			           cheat.enabled && value != nullptr && std::strcmp(value, "0") == 0) {
				::printf("Game patch: '%s' left out: %s=0\n", cheat.name.c_str(), cheat.switch_name.c_str());
				LeaveOut(&cheat, "Not applied: turned off by " + cheat.switch_name + "=0.");
			}
			enabled += cheat.enabled && !cheat.suppressed ? 1 : 0;
		}
		::printf("Game patch: %s, %zu patches, %zu on (%s)\n", plan_path.filename().string().c_str(), plan.cheats.size(),
		         enabled, SelectionPath(plan_path).string().c_str());
		if (enabled == 0) {
			for (const auto& cheat: plan.cheats) {
				if (!cheat.writes.empty()) ::printf("  available: %s\n", cheat.name.c_str());
			}
		}
	}
    if (plan.strict_rva) {
        if (!TranslateAndValidate(&plan,*main_program,plan.source_base)) {
            ::printf("Game cheat error: exact-RVA plan failed validation; no writes applied\n");
            return false;
        }
        if (plan.writes.empty()) {
            PublishCheats(file,plan,main_program,plan.source_base);
            return true;
        }
        file->pending=std::make_unique<Plan>(std::move(plan));
        return ApplyPending(file, main_program) && file->pending==nullptr;
    }
    PublishCheats(file, plan, nullptr, 0);
	if (plan.writes.empty() && !plan.xml) {
		return true;
	}

	file->pending = std::make_unique<Plan>(std::move(plan));
	for (auto* program: programs) {
		if (!ApplyPending(file, program)) {
			return false;
		}
		if (file->pending == nullptr) {
			return true;
		}
	}
	::printf("Game cheat: waiting for the matching module\n");
	return true;
}

bool ApplyPending(PatchFile* file, Program* program) {
	uint64_t    source_base = 0;
	const char* refused     = nullptr;
	if (file->pending == nullptr || program == nullptr || program->elf == nullptr) {
		return true;
	}
	if (!Matches(file->pending.get(), *program, &source_base, &refused)) {
		if (refused != nullptr) SayRefused(file, refused);
		return true;
	}
	::printf("Game cheat: matched %s with source base 0x%llx\n",
	         program->file_name.filename().string().c_str(),
	         static_cast<unsigned long long>(source_base));

	LeaveTakenPlaces(file->pending.get(), program);

	std::string error;
	if (!ApplyWrites(file->pending.get(), *program, &file->written, &error)) {
		ReleaseCaves(&file->pending->cave_pages);
		file->pending.reset();
		::printf("Game cheat error: %s\n", error.c_str());
		return false;
	}

    PublishCheats(file, *file->pending, program, source_base);
	for (const auto& name: file->pending->mod_names) {
		::printf("Successfully applied cheat: %s\n", name.c_str());
	}
	file->cave_pages = std::move(file->pending->cave_pages);
	file->pending.reset();
	return true;
}

} // namespace

bool Apply(const std::vector<std::filesystem::path>& files, Program* main_program, const std::vector<Program*>& programs) {
	std::string version;
	(void)SystemContentParamSfoGetString("APP_VER", &version);
	std::vector<Loaded> loaded(files.size());
	for (size_t i = 0; i < files.size(); i++) loaded[i].usable = LoadPlan(files[i], &loaded[i].plan, &loaded[i].error) && ValidateGame(loaded[i].plan, main_program, &loaded[i].error);
	for (size_t i = 0; i < files.size(); i++) {
		// A patch that a later PS Patch System file has too is that file's: the player's own copy of what comes with Kyty.
		std::vector<std::string> hidden;
		for (size_t later = i + 1; later < files.size(); later++) {
			if (!loaded[later].usable || !loaded[later].plan.xml) continue; // (its own turn says what is wrong)
			for (const auto& cheat: loaded[later].plan.cheats) {
				if (ForVersion(cheat, version)) hidden.push_back(cheat.name);
			}
		}
		if (!ApplyFile(files[i], std::move(loaded[i]), hidden, main_program, programs)) return false;
	}
	KeepApart();
	return true;
}

bool ApplyPending(Program* program) {
	const bool done = std::all_of(g_files.begin(), g_files.end(), [program](const auto& file) { return ApplyPending(file.get(), program); });
	KeepApart();
	return done;
}

void Clear() {
	std::scoped_lock lock(g_live_mutex);
	for (const auto& file: g_files) {
		if (file->pending != nullptr) ReleaseCaves(&file->pending->cave_pages);
		ReleaseCaves(&file->cave_pages);
	}
	g_files.clear();
	g_left_out.clear();
	g_unread.clear();
	g_live_status = kNoPatches;
}

} // namespace Loader::GamePatch
