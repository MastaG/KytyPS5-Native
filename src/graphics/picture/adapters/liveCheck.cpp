#include "graphics/picture/adapters/liveCheck.h"

#include <cstdio>
#include <ctime>
#include <fstream>
#include <iterator>
#include <nlohmann/json.hpp>
#include <unistd.h>
#include <utility>

namespace Picture::Adapters {

std::string Unfit(const CapturedFrame& frame, const CheckRules& rules) {
	for (const unsigned i: {kColor, kDepth, kMotion, kReactive, kComposition, kOutput}) {
		if (rules.taa && (i == kReactive || i == kComposition)) continue;
		const auto& image = frame.res[i];
		if (!image.present) return std::string(kNames[i]) + " not supplied";
		if (!(rules.motion_rebuilt && i == kMotion ? Gpu::Plain2DShape(image.t) : Gpu::Plain2D(image.t))) {
			char why[160];
			std::snprintf(why, sizeof(why), "%s is not a plain 2D image in a handled format (format %u)", kNames[i], static_cast<unsigned>(image.t.Format()));
			return why;
		}
	}
	const auto &colour = frame.res[kColor].t, &out = frame.res[kOutput].t;
	const Size  render = frame.n.render, output = frame.n.output;
	const Size  colour_size {colour.Width5() + 1u, colour.Height5() + 1u}, output_size {out.Width5() + 1u, out.Height5() + 1u};
	if (rules.taa && colour.Base40() == out.Base40()) return "output is its colour input (a pass in place, not a temporal resolve)";
	if (render.w == 0 || render.h == 0 || render.w > colour_size.w || render.h > colour_size.h) return "render size outside the colour input";
	if (output != output_size) return "output size differs from the output image";
	if (output.w < render.w || output.h < render.h || output.w > 8192 || output.h > 8192) return "implausible output size";
	return {};
}

std::string CheckResultPath(const std::string& profile) {
	if (profile.empty()) return {};
	const bool named = profile.size() > 5 && profile.ends_with(".json");
	return (named ? profile.substr(0, profile.size() - 5) : profile) + ".runtime.json";
}

namespace {
using Json = nlohmann::json;

std::string Now() {
	char             text[32];
	const time_t     now = time(nullptr);
	struct tm        utc {};
	gmtime_r(&now, &utc);
	std::strftime(text, sizeof(text), "%Y-%m-%dT%H:%M:%SZ", &utc);
	return text;
}
Json ToJson(const CheckedTitle& title, const CheckResult& result) {
	Json j;
	j["schema"]                    = "kyty-upscaler-runtime";
	j["schema_version"]            = 1;
	j["sha256"]                    = title.sha256;
	j["title"]                     = title.title;
	j["adapter"]                   = "ffx_agc_fsr3upscaler_v1";
	j["runtime_bindings_verified"] = result.passed;
	j["verified_invocations"]      = result.good;
	j["rejected_invocations"]      = result.refused;
	j["binding_mismatches"]        = result.mismatched;
	j["reason"]                    = result.passed ? "" : result.reason;
	for (unsigned i = 0; i < kSourceCount; i++) j["formats"][kNames[i]] = result.formats[i];
	j["render_size"] = {result.render.w, result.render.h};
	j["output_size"] = {result.output.w, result.output.h};
	j["at"]          = Now();
	return j;
}
// (No exceptions here: every value of a file is asked for its kind before it is taken.)
void KeepFormerPass(const std::string& path, Json* j) {
	std::ifstream in(path);
	if (!in) return;
	const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
	const Json        former = Json::parse(text, nullptr, false);
	if (!former.is_object()) return;
	const auto passed = former.find("runtime_bindings_verified"), at = former.find("at");
	if (passed == former.end() || !passed->is_boolean() || !passed->get<bool>()) return;
	(*j)["runtime_bindings_verified"] = true;
	(*j)["last_failure"]              = (*j)["reason"];
	(*j)["reason"]                    = "";
	(*j)["at"]                        = at != former.end() && at->is_string() ? at->get<std::string>() : "";
}
} // namespace

void WriteCheckResult(const std::string& path, const CheckedTitle& title, const CheckResult& result) {
	if (path.empty()) return;
	Json j = ToJson(title, result);
	if (!result.passed) KeepFormerPass(path, &j);
	const std::string text = j.dump(1, ' ', false, Json::error_handler_t::replace) + "\n";
	const std::string part = path + ".tmp" + std::to_string(getpid());
	FILE*             f    = std::fopen(part.c_str(), "w");
	if (f == nullptr) return;
	std::fwrite(text.data(), 1, text.size(), f);
	std::fclose(f);
	std::rename(part.c_str(), path.c_str());
}

void LiveCheck::Frame(const CapturedFrame& frame, const CheckRules& rules) {
	if (std::string why = Unfit(frame, rules); !why.empty()) {
		Failed(Failure::Refused, std::move(why));
		return;
	}
	{
		std::lock_guard lock(mutex_);
		for (unsigned i = 0; i < kSourceCount; i++) formats_[i] = static_cast<uint32_t>(frame.res[i].t.Format());
		render_ = frame.n.render;
		output_ = frame.n.output;
	}
	if (good_.fetch_add(1) + 1 != kPasses) return;
	passed_.store(true, std::memory_order_release);
	LogJson("{\"event\":\"runtime_check\",\"verified\":1,\"invocations\":%d,\"rejected\":%d,\"mismatches\":%d}", good_.load(), refused_.load(),
	        mismatched_.load());
	events_.passed();
}

void LiveCheck::Failed(Failure kind, std::string why) {
	const bool mismatch = kind == Failure::Mismatch;
	(mismatch ? mismatched_ : refused_).fetch_add(1);
	if (logged_.fetch_add(1) < 8) LogJson("{\"event\":\"runtime_check\",\"%s\":\"%s\"}", mismatch ? "mismatch" : "rejected", why.c_str());
	std::string reason;
	{
		std::lock_guard lock(mutex_);
		reason_ = std::move(why);
		reason  = reason_;
	}
	if (Passed() || refused_.load() + mismatched_.load() < kGivesUp || gave_up_.exchange(true)) return;
	LogJson("{\"event\":\"runtime_check\",\"verified\":0,\"verified_invocations\":%d,\"reason\":\"%s\"}", good_.load(), reason.c_str());
	events_.gave_up();
}

// The reason of the first one stands for the whole row: the values change with every frame.
void LiveCheck::JitterRefused(float x, float y, float most) {
	std::string why;
	{
		std::lock_guard lock(mutex_);
		if (jitter_refused_.fetch_add(1, std::memory_order_relaxed) == 0) {
			char text[128];
			std::snprintf(text, sizeof(text), "the jitter read is %.4g, %.4g pixels, more than %.0f", static_cast<double>(x), static_cast<double>(y),
			              static_cast<double>(most));
			jitter_reason_ = text;
		}
		why = jitter_reason_;
	}
	Failed(Failure::Refused, std::move(why));
}

CheckResult LiveCheck::Result() const {
	std::lock_guard lock(mutex_);
	return {passed_.load(), reason_, formats_, render_, output_, good_.load(), refused_.load(), mismatched_.load()};
}

} // namespace Picture::Adapters
