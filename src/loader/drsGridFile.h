#pragma once

// Where loader/drsGrid.h finds the engine's fraction in an executable: title-profiles/<title id>-<version>.drs.json, one file each (the README there names the fields).
// It is apart from the title's upscaler profile, since the render size is held to its steps without an upscaler too, and a title may have none. A file with a field
// missing, of another type or out of range is not used at all, and `problem` names the field: Kyty writes to these addresses.

#include "loader/drsGrid.h"
#include "loader/pssrUnlockFile.h" // (EntryFields)

#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>

namespace Loader::DrsGrid {

struct PlaceFile {
	std::string          title_id, version;
	std::optional<Place> place; // nothing: the file cannot be used
	std::string          problem;
};

inline PlaceFile ReadPlace(const std::filesystem::path& file) {
	using Json = nlohmann::json;
	std::ifstream in(file, std::ios::binary);
	const Json    root = Json::parse(in, nullptr, false);
	PlaceFile     out;
	if (!root.is_object()) return out.problem = "it is not a JSON object", out;
	constexpr uint64_t    kCode = INT32_MAX, kObject = 0xffff, kJump = 5; // (a jump takes five bytes)
	PssrUnlock::EntryFields f;
	if (f.Text(root, "schema") != "kyty-drs-grid") f.Bad("schema");
	(void)f.Number(root, 1, 1, "schema_version");
	const Json& game = f.Of(root, "game");
	out.title_id     = f.Text(game, "title_id");
	out.version      = f.Text(game, "version");

	const Json& grid = f.Of(root, "drs_grid");
	const auto  reg  = [&](const char* key) {
		const auto number = f.Number(grid, 0, 15, key);
		if (!Place::Usable(number)) f.Bad(key);
		return static_cast<uint8_t>(number);
	};
	Place       p;
	const Json& function = f.Of(grid, "function");
	p.function           = {.rva = f.Number(function, 0, kCode, "at"), .bytes = f.Number(function, 1, 0x10000, "bytes"), .sha256 = {}};
	const auto sum       = f.Code(function, "sha256", p.function.sha256.size());
	if (sum.size() == p.function.sha256.size()) std::copy(sum.begin(), sum.end(), p.function.sha256.begin());
	else f.Bad("sha256");
	p.at.rva   = f.Number(grid, p.function.rva, uint64_t {p.function.rva} + p.function.bytes, "at");
	p.at.len   = f.Bytes(grid, "from", p.at.from);
	p.next.rva = p.at.rva + p.at.len;
	p.next.len = f.Bytes(grid, "next", p.next.from);
	if (p.at.len < kJump) f.Bad("from");
	p.panic   = reg("panic");
	p.object  = reg("object");
	p.current = f.Number(grid, 0, kObject, "current");
	if (const auto kind = f.Text(grid, "kind"); kind == "store_indexed") {
		p.kind    = Place::Kind::StoreIndexed;
		p.heap    = f.Number(grid, 0, kObject, "heap");
		p.budget  = reg("budget");
		p.picture = reg("picture");
	} else if (kind != "after_clamp") {
		f.Bad("kind");
	}
	if (f.problem.empty()) out.place = p;
	out.problem = f.problem;
	return out;
}

} // namespace Loader::DrsGrid
