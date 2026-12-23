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

const char* EnvRowValue(unsigned env_set, RowKey k, const char* value) {
	if ((env_set & (1u << static_cast<unsigned>(k))) == 0 || value == nullptr || *value == '\0') return nullptr;
	return value;
}

unsigned EnvSetRows(const char* keys) {
	unsigned          bits = 0;
	const std::string list = std::string(",") + (keys != nullptr ? keys : "") + ",";
	for (int k = 0; k < kRowCount; k++) {
		const char* m = CatRow(static_cast<RowKey>(k)).menu_key;
		if (m != nullptr && *m != '\0' && list.find(std::string(",") + m + ",") != std::string::npos) bits |= 1u << static_cast<unsigned>(k);
	}
	return bits;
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
int OptionIndex(RowKey k, const std::string& value) {
	for (int i = 0; i < OptionCount(k); i++) {
		if (value == CatRow(k).options[i].value) return i;
	}
	return -1;
}

std::string ReasonText(const std::string& code) {
	const auto text = [](const char* c) -> std::string {
		for (const auto& r: C::kReasons) {
			if (std::strcmp(r.key, c) == 0) return r.text;
		}
		return c;
	};
	const auto replace = [](std::string s, const char* what, const std::string& with) {
		if (const auto at = s.find(what); at != std::string::npos) s.replace(at, std::strlen(what), with);
		return s;
	};
	const auto colon = code.find(':');
	const std::string kind = colon == std::string::npos ? code : code.substr(0, colon);
	if (kind == "memory") { // memory:+<MiB>
		return replace(text("memory"), "{mib}", code.substr(colon + 1 + (code.size() > colon + 1 && code[colon + 1] == '+' ? 1 : 0)));
	}
	if (kind == "needs" || kind == "not_with") { // <row>=<value>: the row's label and the option's
		const std::string rest = code.substr(colon + 1);
		const auto        eq   = rest.find('=');
		const std::string row = rest.substr(0, eq), value = eq == std::string::npos ? "" : rest.substr(eq + 1);
		for (int k = 0; k < kRowCount; k++) {
			const auto rk = static_cast<RowKey>(k);
			if (row != RowName(rk)) continue;
			std::string label = value;
			for (int i = 0; i < OptionCount(rk); i++) {
				if (value == CatRow(rk).options[i].key || value == CatRow(rk).options[i].value) label = OptionLabel(rk, i);
			}
			return replace(replace(text(kind.c_str()), "{row}", RowLabel(rk)), "{value}", label);
		}
		return code;
	}
	return text(code.c_str());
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
