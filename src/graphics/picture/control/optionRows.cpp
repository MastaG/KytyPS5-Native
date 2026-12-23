#include "graphics/picture/control/optionRows.h"

#include "graphics/picture/control/imageOptionsCatalog.h"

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
	std::string label = option;
	for (int i = 0; i < OptionCount(k); i++) {
		if (option == CatRow(k).options[i].key || option == CatRow(k).options[i].value) label = OptionLabel(k, i);
	}
	return label;
}
} // namespace

std::string ReasonText(const std::string& code) {
	const auto        colon = code.find(':');
	const std::string kind = code.substr(0, colon), rest = code.substr(colon + 1); // (without a colon both are the whole code)
	if (kind == "memory" || kind == "memory_waits") return Fill(CatalogText(kind), "{mib}", rest.starts_with('+') ? rest.substr(1) : rest);
	if (kind != "needs" && kind != "not_with") return CatalogText(code);
	const auto        eq  = rest.find('=');
	const std::string row = rest.substr(0, eq), option = eq == std::string::npos ? "" : rest.substr(eq + 1);
	for (int i = 0; i < kRowCount; i++) {
		const auto k = static_cast<RowKey>(i);
		if (row == RowName(k)) return Fill(Fill(CatalogText(kind), "{row}", RowLabel(k)), "{value}", LabelOf(k, option));
	}
	return code;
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
