#include "graphics/picture/control/planFile.h"

#include "graphics/picture/control/statusLine.h"

#include <cstdio>

namespace Picture::Control {

namespace {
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
const char* BackendName(Backend b) {
	static constexpr const char* kNames[] = {"", "live", "table", "step", "mode", "bounds", "tier"};
	return kNames[static_cast<int>(b)];
}
} // namespace

std::string PlanJson(const Plan& plan, const TitleCaps& caps, const ImageSettings& s, const DisplayState& disp, long long written,
                     const std::string* status) {
	std::string j = "{\"schema\": \"kyty-image-plan\", \"version\": 1, \"title\": " + Json(caps.title_id) +
	                ", \"written\": " + std::to_string(written) + ", \"hdr\": " + (disp.hdr ? "true" : "false") +
	                ", \"backend\": " + Json(BackendName(caps.backend)) + ", \"status\": " + Json(status != nullptr ? *status : StatusLine(plan, caps, s, disp)) +
	                ", \"memory\": {\"line\": " + Json(MemoryLine(plan, nullptr)) + ", \"kyty_mib\": " + std::to_string(plan.kyty_mib) +
	                ", \"upscaler_mib\": " + std::to_string(plan.upscaler_mib) + ", \"framegen_mib\": " + std::to_string(plan.framegen_mib) +
	                ", \"source_mib\": " + std::to_string(plan.source_mib) + ", \"partial\": " + (plan.mib_partial ? "true" : "false") +
	                ", \"budget_mib\": " + (plan.budget_mib >= 0 ? std::to_string(plan.budget_mib) : std::string("null")) + "}, \"rows\": [";
	for (int k = 0; k < kRowCount; k++) {
		const auto  rk = static_cast<RowKey>(k);
		const auto& r  = plan.rows[static_cast<size_t>(k)];
		j += std::string(k == 0 ? "" : ", ") + "{\"key\": " + Json(RowName(rk)) + ", \"visible\": " + (r.visible ? "true" : "false") +
		     ", \"when\": " + Json(WhenKey(r.when)) + ", \"selected\": " +
		     (r.selected >= 0 && r.selected < OptionCount(rk) ? Json(OptionValue(rk, r.selected)) : std::string("null")) +
		     ", \"reason\": " + Json(r.reason) + ", \"options\": [";
		for (size_t i = 0; i < r.options.size(); i++) {
			const auto& o = r.options[i];
			j += std::string(i == 0 ? "" : ", ") + "{\"value\": " + Json(OptionValue(rk, static_cast<int>(i))) + ", \"ok\": " +
			     (o.ok ? "true" : "false") + ", \"reason\": " + Json(o.reason) + ", \"hint\": " + Json(o.ok ? "" : ReasonText(o.reason)) +
			     ", \"note\": " + Json(o.note) + ", \"note_text\": " + Json(o.note.empty() ? "" : ReasonText(o.note)) +
			     ", \"mib\": " + (o.mib >= 0 ? std::to_string(o.mib) : std::string("null")) + ", \"when\": " + Json(WhenKey(o.when)) + "}";
		}
		j += "], \"values\": [";
		for (size_t i = 0; i < r.values.size() && i < 32; i++) {
			j += std::string(i == 0 ? "" : ", ") + "{\"value\": " + Json(r.values[i].value) + ", \"label\": " + Json(r.values[i].label) + "}";
		}
		j += "]}";
	}
	j += "], \"fallbacks\": [";
	for (size_t i = 0; i < plan.fallbacks.size() && i < kMaxFallbacks; i++) {
		const auto& f = plan.fallbacks[i];
		j += std::string(i == 0 ? "" : ", ") + "{\"row\": " + Json(f.row) + ", \"asked\": " + Json(f.asked) + ", \"running\": " +
		     Json(f.running) + ", \"why\": " + Json(f.why) + ", \"source\": " + Json(f.source) + ", \"waits\": " + (f.waits ? "true" : "false") + ", \"text\": " + Json(FallbackText(f)) + "}";
	}
	return j + "]}\n";
}

} // namespace Picture::Control
