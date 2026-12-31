#include "graphics/picture/control/optionRows.h"

#include "graphics/picture/control/fallbackReasons.h"
#include "graphics/picture/control/imageOptionsCatalog.h"
#include "graphics/picture/control/optionValues.h"

#include <cstring>
#include <iterator>

namespace Picture::Control {

namespace C = Catalog;

static_assert(std::size(C::kRows) == static_cast<size_t>(kRowCount), "RowKey and the catalog's rows");

namespace {
const C::Row& CatRow(RowKey k) {
	return C::kRows[static_cast<size_t>(k)];
}
} // namespace

unsigned EnvSetRows(const char* keys) {
	unsigned          bits = 0;
	const std::string list = std::string(",") + (keys != nullptr ? keys : "") + ",";
	for (int k = 0; k < kRowCount; k++) {
		const char* m = CatRow(static_cast<RowKey>(k)).menu_key;
		if (m != nullptr && *m != '\0' && list.find(std::string(",") + m + ",") != std::string::npos) bits |= 1u << static_cast<unsigned>(k);
	}
	return bits;
}
const char* EnvRowValue(unsigned env_set, RowKey k, const char* value) {
	if ((env_set & (1u << static_cast<unsigned>(k))) == 0 || value == nullptr || *value == '\0') return nullptr;
	return value;
}

const char* RowName(RowKey k) {
	return k < RowKey::Count ? CatRow(k).key : "";
}
const char* RowLabel(RowKey k) {
	return k < RowKey::Count ? CatRow(k).label : "";
}
const char* RowGroup(RowKey k) {
	return k < RowKey::Count ? CatRow(k).group : "";
}
const char* RowDescription(RowKey k) {
	return k < RowKey::Count ? CatRow(k).description : "";
}
int OptionCount(RowKey k) {
	return k < RowKey::Count ? CatRow(k).option_count : 0;
}
const char* OptionValue(RowKey k, int i) {
	return i >= 0 && i < OptionCount(k) ? CatRow(k).options[i].value : "";
}
const char* OptionLabel(RowKey k, int i) {
	return i >= 0 && i < OptionCount(k) ? CatRow(k).options[i].label : "";
}
const char* OptionDescription(RowKey k, int i) {
	return i >= 0 && i < OptionCount(k) ? CatRow(k).options[i].description : "";
}
const char* OptionKeepsSpeed(RowKey k, int i) {
	return i >= 0 && i < OptionCount(k) ? CatRow(k).options[i].keeps_speed : "";
}
const char* OptionMissing(RowKey k, int i) {
	return i >= 0 && i < OptionCount(k) ? CatRow(k).options[i].missing : "";
}
int OptionIndex(RowKey k, const std::string& value) {
	for (int i = 0; i < OptionCount(k); i++) {
		if (value == CatRow(k).options[i].value) return i;
	}
	return -1;
}

// ---- the words for a reason ----
namespace {
std::string CatalogText(const std::string& key) { // the key itself when it is not a reason
	for (const auto& r: C::kReasons) {
		if (key == r.key) return r.text;
	}
	return key;
}
std::string Fill(std::string text, const char* what, const std::string& with) {
	if (const auto at = text.find(what); at != std::string::npos) text.replace(at, std::strlen(what), with);
	return text;
}
std::string LabelOf(RowKey k, const std::string& option) { // by the design's option key or the menu-file value
	for (int i = 0; i < OptionCount(k); i++) {
		if (option == CatRow(k).options[i].key || option == CatRow(k).options[i].value) return OptionLabel(k, i);
	}
	if (k == RowKey::Upscaler && UpscalerOfKey(option) != UpscalerKind::Game) return UpscalerName(UpscalerOfKey(option)); // (one that is in no row)
	return option;
}
RowKey RowOf(const std::string& name) { // Count: none
	int i = 0;
	while (i < kRowCount && name != RowName(static_cast<RowKey>(i))) i++;
	return static_cast<RowKey>(i);
}
// "output=1440,render=1080": "Upscale to 1440p and Render resolution 1080p", as the rows are called.
std::string WayText(const std::string& way) {
	const auto        comma = way.find(','), eq = way.find('=');
	const std::string first = RowLabel(RowOf(way.substr(0, eq))) + (" " + way.substr(eq + 1, comma == std::string::npos ? comma : comma - eq - 1)) + "p";
	return comma == std::string::npos ? first : first + " and " + WayText(way.substr(comma + 1));
}
} // namespace

std::string ReasonText(const std::string& code) {
	const auto        colon = code.find(':');
	const std::string kind = code.substr(0, colon), rest = code.substr(colon + 1); // (without a colon both are the whole code)
	if (kind == "memory_waits" || kind == "memory_size") return Fill(CatalogText(kind), "{mib}", rest.starts_with('+') ? rest.substr(1) : rest);
	if (kind == "because") {
		const auto at = rest.find(':');
		for (const auto& r: C::kFallbackReasons) {
			if (rest.substr(0, at) == r.code) return Fill(r.text, "{x}", at == std::string::npos ? "" : rest.substr(at + 1));
		}
		return code;
	}
	if (kind == "unlocked_limit") return Fill(CatalogText(kind), "{fps}", rest);
	if (kind == "memory_fits") return Fill(CatalogText(kind), "{way}", WayText(rest));
	if (kind != "needs" && kind != "not_with" && kind != "memory_instead") return CatalogText(code);
	const auto        eq  = rest.find('=');
	const std::string option = eq == std::string::npos ? "" : rest.substr(eq + 1);
	const RowKey      row    = RowOf(rest.substr(0, eq));
	return row == RowKey::Count ? code : Fill(Fill(CatalogText(kind), "{row}", RowLabel(row)), "{value}", LabelOf(row, option));
}

bool OfAnotherChoice(const std::string& code) {
	return code.starts_with("needs:") || code.starts_with("not_with:") || code == "not_with_mako_program" || code == "below_render" || code == "because:too_small" || code == "because:too_large";
}

const char* WhenKey(When w) {
	return w == When::Live ? "live" : w == When::Apply ? "apply" : "next_start";
}
const char* WhenText(When w) {
	for (const auto& t: C::kWhen) {
		if (std::strcmp(t.key, WhenKey(w)) == 0) return t.text;
	}
	return "";
}

} // namespace Picture::Control
