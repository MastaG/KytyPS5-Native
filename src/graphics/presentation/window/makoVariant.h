#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_WINDOW_MAKOVARIANT_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_WINDOW_MAKOVARIANT_H_

#include <cstdint>
#include <cstdlib>
#include <cstring>

// Which MAKO FG runs (the "MAKO FG variant" row; MAKO FG by Eugenio Segala):
//   flow     Kyty's runtime (makoRuntime.cpp) on FSR 3 optical flow measured between the frames (the default)
//   game     Kyty's runtime on the title's motion vectors
//   program  MAKO FG's own program, mako-fg-host (makoFrameGen.cpp)
// KYTY_MAKO_FG_VARIANT=flow | game | program. Without it the two older switches still decide, so env files and test
// scripts keep working: KYTY_MAKO_FG_RUNTIME=kyty | host (unset: host when KYTY_MAKO_FG_HOST is set, else kyty) and,
// with Kyty's runtime, KYTY_MAKO_FG_MOTION=flow | game (unset: flow). Header only: the loader reads it too.
namespace Libs::Graphics::MakoVariant {

enum class Kind : uint8_t { Flow, Game, Program };

inline bool Set(const char* v) {
	return v != nullptr && v[0] != '\0';
}

inline Kind From(const char* variant, const char* runtime, const char* motion, bool host_named) {
	if (Set(variant)) {
		return std::strcmp(variant, "program") == 0 ? Kind::Program : std::strcmp(variant, "game") == 0 ? Kind::Game : Kind::Flow;
	}
	if (Set(runtime) ? std::strcmp(runtime, "kyty") != 0 : host_named) return Kind::Program;
	return Set(motion) && std::strcmp(motion, "flow") != 0 ? Kind::Game : Kind::Flow;
}

inline Kind FromEnv() {
	return From(std::getenv("KYTY_MAKO_FG_VARIANT"), std::getenv("KYTY_MAKO_FG_RUNTIME"), std::getenv("KYTY_MAKO_FG_MOTION"),
	            Set(std::getenv("KYTY_MAKO_FG_HOST")));
}

// Optical flow was asked for by name (not merely the default): a build without it then says so.
inline bool FlowNamed() {
	const char* v = std::getenv("KYTY_MAKO_FG_VARIANT");
	if (Set(v)) return std::strcmp(v, "flow") == 0;
	const char* m = std::getenv("KYTY_MAKO_FG_MOTION");
	return Set(m) && std::strcmp(m, "flow") == 0 && FromEnv() == Kind::Flow;
}

inline const char* Value(Kind k) {
	return k == Kind::Program ? "program" : k == Kind::Game ? "game" : "flow";
}

} // namespace Libs::Graphics::MakoVariant

#endif /* EMULATOR_SRC_GRAPHICS_PRESENTATION_WINDOW_MAKOVARIANT_H_ */
