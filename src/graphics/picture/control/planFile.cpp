#include "graphics/picture/control/planFile.h"

#include "graphics/picture/control/statusLine.h"

#include <algorithm>
#include <cstdio>

namespace Picture::Control {

namespace {
constexpr size_t kMaxValues = 32; // of a row

std::string Json(const std::string& s) {
	std::string o = "\"";
	for (const char ch: s) {
		const auto c = static_cast<unsigned char>(ch);
		if (ch == '"' || ch == '\\') {
			o += '\\';
			o += ch;
		} else if (c < 0x20) {
			char b[8];
			std::snprintf(b, sizeof(b), "\\u%04x", c);
			o += b;
		} else {
			o += ch;
		}
	}
	return o + "\"";
}
std::string Json(bool b) {
	return b ? "true" : "false";
}
std::string Json(const char* s) { // (without it a literal would be taken for a bool)
	return Json(std::string(s));
}
std::string MiB(int mib) { // < 0: not known
	return mib >= 0 ? std::to_string(mib) : "null";
}
// "[a, b]" of the first `n` items.
template <class Item>
std::string List(size_t n, const Item& item) {
	std::string o = "[";
	for (size_t i = 0; i < n; i++) o += (i == 0 ? "" : ", ") + item(i);
	return o + "]";
}

const char* BackendName(Backend b) {
	static constexpr const char* kNames[] = {"", "live", "table", "step", "mode", "bounds", "tier"};
	return kNames[static_cast<int>(b)];
}

std::string MemoryJson(const Plan& p) {
	return "{\"line\": " + Json(MemoryLine(p, nullptr)) + ", \"kyty_mib\": " + std::to_string(p.kyty_mib) +
	       ", \"upscaler_mib\": " + std::to_string(p.upscaler_mib) + ", \"framegen_mib\": " + std::to_string(p.framegen_mib) +
	       ", \"source_mib\": " + std::to_string(p.source_mib) + ", \"partial\": " + Json(p.mib_partial) + ", \"budget_mib\": " + MiB(p.budget_mib) + "}";
}
std::string OptionJson(const char* value, const OptionState& o) {
	return "{\"value\": " + Json(value) + ", \"ok\": " + Json(o.ok) + (o.hidden ? ", \"hidden\": true" : "") + ", \"reason\": " + Json(o.reason) +
	       ", \"hint\": " + Json(o.ok ? "" : ReasonText(o.reason)) + ", \"note\": " + Json(o.note) +
	       ", \"note_text\": " + Json(o.note.empty() ? "" : ReasonText(o.note)) + ", \"mib\": " + MiB(o.mib) + ", \"when\": " + Json(WhenKey(o.when)) + "}";
}
std::string RowJson(RowKey k, const RowPlan& r) {
	const bool chosen = r.selected >= 0 && r.selected < OptionCount(k);
	return "{\"key\": " + Json(RowName(k)) + ", \"visible\": " + Json(r.visible) + ", \"when\": " + Json(WhenKey(r.when)) + ", \"selected\": " +
	       (chosen ? Json(OptionValue(k, r.selected)) : "null") + ", \"reason\": " + Json(r.reason) + ", \"options\": " +
	       List(r.options.size(), [&](size_t i) { return OptionJson(OptionValue(k, static_cast<int>(i)), r.options[i]); }) + ", \"values\": " +
	       List(std::min(r.values.size(), kMaxValues), [&](size_t i) {
		       return "{\"value\": " + Json(r.values[i].value) + ", \"label\": " + Json(r.values[i].label) + "}";
	       }) + "}";
}
std::string FallbackJson(const Fallback& f) {
	return "{\"row\": " + Json(f.row) + ", \"asked\": " + Json(f.asked) + ", \"running\": " + Json(f.running) +
	       ", \"why\": " + Json(f.why) + ", \"source\": " + Json(f.source) + ", \"state\": " + Json(StateKey(f.state)) + ", \"value\": " + Json(f.value) +
	       ", \"code\": " + Json(Catalog::kFallbackReasons[static_cast<size_t>(f.code)].code) + ", \"waits\": " + Json(!FallbackLasting(f)) + ", \"text\": " + Json(FallbackText(f)) + "}";
}
} // namespace

std::string PlanJson(const Plan& plan, const TitleCaps& caps, const ImageSettings& s, const DisplayState& disp, long long written,
                     const std::string* status) {
	return "{\"schema\": \"kyty-image-plan\", \"version\": 1, \"title\": " + Json(caps.title_id) + ", \"written\": " + std::to_string(written) +
	       ", \"hdr\": " + Json(disp.hdr) + ", \"keeps_speed\": " + Json(disp.keeps_speed) + ", \"backend\": " + Json(BackendName(caps.backend)) + ", \"status\": " +
	       Json(status != nullptr ? *status : StatusLine(plan, caps, s, disp)) + ", \"memory\": " + MemoryJson(plan) + ", \"rows\": " +
	       List(plan.rows.size(), [&](size_t i) { return RowJson(static_cast<RowKey>(i), plan.rows[i]); }) + ", \"fallbacks\": " +
	       List(std::min(plan.fallbacks.size(), kMaxFallbacks), [&](size_t i) { return FallbackJson(plan.fallbacks[i]); }) + "}\n";
}

} // namespace Picture::Control
