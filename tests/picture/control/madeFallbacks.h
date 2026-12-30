// Fallbacks as Kyty's parts report them, for the tests of what the player reads.
#pragma once
#include "graphics/picture/control/fallbacks.h"

#include <string>
#include <utility>

namespace PictureTests {
using Picture::Control::Because;
using Picture::Control::Cause;
using Picture::Control::Fallback;
using Picture::Control::FallbackState;
using Picture::Control::Runs;

inline Fallback Off(const std::string& row, std::string asked, Runs runs, Cause why = {}) { // it lasts
	return Picture::Control::AsFallback(row, {.asked = std::move(asked), .runs = std::move(runs), .why = std::move(why)});
}
inline Fallback Paused(const std::string& row, std::string asked, Runs runs, Cause why) {
	return Picture::Control::AsFallback(row, {.asked = std::move(asked), .runs = std::move(runs), .why = std::move(why), .state = FallbackState::Paused});
}
inline Fallback Starting(const std::string& row, std::string asked, Runs runs) {
	return Picture::Control::AsFallback(row, {.asked = std::move(asked), .runs = std::move(runs), .state = FallbackState::Starting});
}
inline const Runs kGame {"game", "Game"}, kPlainly {"plain", "Plain scaling (softer)"}, kNothing {"off", "Off"};

} // namespace PictureTests
