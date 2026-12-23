// The rules of the picture path's source (docs: src/graphics/picture/README.md), checked on the files themselves:
//   1. an include of graphics/picture/ points to the file's own or a lower layer;
//   2. nothing below control/ reads an environment variable;
//   3. no title id: what a title needs is data (the option catalog, generated from data, may name them);
//   4. a file has at most 800 lines, a function at most 120.
// What broke them when they were written is in tests/picture-rules-known.txt, one "<rule> <file> <count>" a line. A count may only go down: more
// than listed fails, less is said so that the commit that got there writes it into the list.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

namespace {
namespace fs = std::filesystem;

constexpr const char* kLayers[] = {"base", "gpu", "memory", "ledger", "upscale", "framegen", "adapters", "titles", "control"};
constexpr int         kLevel[]  = {0, 1, 1, 2, 3, 3, 4, 5, 6};
constexpr int         kFileLines = 800, kFunctionLines = 120;
// Written from beta/image-options.json by a script: its title ids are that file's data.
constexpr const char* kGeneratedCatalog = "graphics/picture/control/imageOptionsCatalog.h";

using Found = std::map<std::string, int>; // "<rule> <file>" -> how often (or how many lines)

int LayerOf(const std::string& path) { // of "graphics/picture/<layer>/..."; -1: none
	const std::string base = "graphics/picture/";
	const size_t      at   = path.find(base);
	if (at == std::string::npos) return -1;
	const std::string rest = path.substr(at + base.size());
	for (size_t i = 0; i < std::size(kLayers); i++) {
		if (rest.starts_with(std::string(kLayers[i]) + "/")) return kLevel[i];
	}
	return -1;
}

std::vector<std::string> Lines(const fs::path& p) {
	std::ifstream            in(p);
	std::vector<std::string> out;
	for (std::string l; std::getline(in, l);) out.push_back(l);
	return out;
}
// Without line comments and strings: what the compiler acts on.
std::string Code(const std::string& line) {
	std::string out;
	for (size_t i = 0; i < line.size(); i++) {
		if (line[i] == '"') {
			for (i++; i < line.size() && line[i] != '"'; i++) i += line[i] == '\\' ? 1 : 0;
			out += "\"\"";
		} else if (line.compare(i, 2, "//") == 0) {
			break;
		} else {
			out += line[i];
		}
	}
	return out;
}

void Scan(const fs::path& file, const std::string& name, bool ours, Found& found) {
	const auto lines = Lines(file);
	const int  layer = LayerOf(name);
	static const std::regex kInclude("^\\s*#include\\s+\"(graphics/picture/[^\"]+)\""), kTitle("PPSA[0-9]{5}|ppsa[0-9]{5}|Ppsa[0-9]{5}");
	if (static_cast<int>(lines.size()) > kFileLines) found["lines " + name] = static_cast<int>(lines.size());
	int start = -1; // a function's first line: at column 0, or a member's body is not looked at apart
	for (int i = 0; i < static_cast<int>(lines.size()); i++) {
		const std::string& l = lines[static_cast<size_t>(i)];
		const std::string  c = Code(l);
		std::smatch        m;
		if (ours && std::regex_search(l, m, kInclude) && LayerOf(m[1]) > layer) found["include " + name]++;
		if (layer < 6 && c.find("getenv(") != std::string::npos) found["getenv " + name]++;
		if (name != kGeneratedCatalog && std::regex_search(l.substr(0, l.find("//")), kTitle)) found["title " + name]++; // (strings count, comments do not)
		if (!c.empty() && c[0] != ' ' && c[0] != '\t' && c[0] != '}' && c[0] != '#' && c.back() == '{' && c.find('(') != std::string::npos &&
		    !c.starts_with("namespace")) {
			start = i;
		} else if (start >= 0 && c.starts_with("}")) {
			if (i - start + 1 > kFunctionLines) found["function " + name] = std::max(found["function " + name], i - start + 1);
			start = -1;
		}
	}
}

Found Known(const fs::path& p) {
	Found out;
	for (const auto& l: Lines(p)) {
		if (l.empty() || l[0] == '#') continue;
		std::istringstream in(l);
		std::string        rule, file;
		int                n = 0;
		if (in >> rule >> file >> n) out[rule + " " + file] = n;
	}
	return out;
}
} // namespace

int main(int argc, char** argv) {
	const fs::path src(KYTY_RULES_SOURCE_DIR), known_path(KYTY_RULES_KNOWN);
	Found          found;
	const auto     scan_dir = [&](const char* dir, bool ours) {
		if (!fs::exists(src / dir)) return;
		for (const auto& e: fs::recursive_directory_iterator(src / dir)) {
			const auto ext = e.path().extension();
			if (ext == ".cpp" || ext == ".h" || ext == ".cl") Scan(e.path(), fs::relative(e.path(), src).generic_string(), ours, found);
		}
	};
	scan_dir("graphics/picture", true);
	// What has yet to move there.
	scan_dir("graphics/native_gpu/upscaler", false);
	for (const char* f: {"graphics/native_gpu/nativeUpscaler.cpp", "graphics/native_gpu/nativeFsr3.cpp",
	                     "graphics/presentation/window/frameGen.cpp", "graphics/presentation/window/makoFrameGen.cpp",
	                     "graphics/presentation/window/makoRuntime.cpp"}) {
		if (fs::exists(src / f)) Scan(src / f, f, false, found);
	}
	if (argc > 1 && std::string(argv[1]) == "--list") { // (the list as it would be now)
		for (const auto& [k, n]: found) std::printf("%s %d\n", k.c_str(), n);
		return 0;
	}
	const Found known = Known(known_path);
	int         bad   = 0;
	for (const auto& [k, n]: found) {
		const auto it = known.find(k);
		if (it == known.end()) {
			std::fprintf(stderr, "PictureRulesTests: new: %s %d\n", k.c_str(), n);
			bad++;
		} else if (n > it->second) {
			std::fprintf(stderr, "PictureRulesTests: grew: %s %d (listed %d)\n", k.c_str(), n, it->second);
			bad++;
		} else if (n < it->second) {
			std::fprintf(stderr, "PictureRulesTests: better: %s %d (listed %d): write it into %s\n", k.c_str(), n, it->second, known_path.c_str());
		}
	}
	for (const auto& [k, n]: known) {
		if (found.count(k) == 0) {
			std::fprintf(stderr, "PictureRulesTests: done: %s (listed %d): take it off %s\n", k.c_str(), n, known_path.c_str());
			bad++;
		}
	}
	std::printf("PictureRulesTests: %s\n", bad == 0 ? "ok" : "failed (picture_rules_tests --list prints the present list)");
	return bad == 0 ? 0 : 1;
}
