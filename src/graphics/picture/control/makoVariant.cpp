#include "graphics/picture/control/makoVariant.h"

#include <cstdlib>
#include <cstring>

namespace Picture::Control::MakoVariant {

namespace {
bool Set(const char* v) {
	return v != nullptr && v[0] != '\0';
}

struct Running {
	std::atomic<Kind>     kind {FromEnv()};
	std::atomic<uint32_t> epoch {0};
};
Running& Now() {
	static Running now;
	return now;
}
} // namespace

Kind From(const char* variant, const char* runtime, const char* motion, bool host_named) {
	if (Set(variant)) {
		return std::strcmp(variant, "program") == 0 ? Kind::Program : std::strcmp(variant, "game") == 0 ? Kind::Game : Kind::Flow;
	}
	if (Set(runtime) ? std::strcmp(runtime, "kyty") != 0 : host_named) return Kind::Program;
	return Set(motion) && std::strcmp(motion, "flow") != 0 ? Kind::Game : Kind::Flow;
}

const char* Value(Kind kind) {
	return kind == Kind::Program ? "program" : kind == Kind::Game ? "game" : "flow";
}

Kind FromEnv() {
	return From(std::getenv("KYTY_MAKO_FG_VARIANT"), std::getenv("KYTY_MAKO_FG_RUNTIME"), std::getenv("KYTY_MAKO_FG_MOTION"),
	            Set(std::getenv("KYTY_MAKO_FG_HOST")));
}

bool FlowNamed() {
	if (const char* v = std::getenv("KYTY_MAKO_FG_VARIANT"); Set(v)) return std::strcmp(v, "flow") == 0;
	const char* m = std::getenv("KYTY_MAKO_FG_MOTION");
	return Set(m) && std::strcmp(m, "flow") == 0 && FromEnv() == Kind::Flow;
}

Kind Current() {
	return Now().kind.load(std::memory_order_relaxed);
}
void SetCurrent(Kind kind) {
	if (Now().kind.exchange(kind, std::memory_order_relaxed) != kind) Now().epoch.fetch_add(1, std::memory_order_relaxed);
}
const std::atomic<uint32_t>& Epoch() {
	return Now().epoch;
}

} // namespace Picture::Control::MakoVariant
