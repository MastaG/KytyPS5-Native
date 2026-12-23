#include "graphics/picture/control/turns.h"

#include "graphics/picture/base/base.h"

namespace Picture::Control {

bool Turns::Ours(double now) {
	if (seconds_ <= 0) return true;
	if (start_ < 0) start_ = now;
	const auto turn = static_cast<int64_t>((now - start_) / seconds_);
	const bool ours = turn % 2 == 0;
	if (turn != turn_) {
		turn_ = turn;
		LogJson("{\"event\":\"window\",\"t\":%.6f,\"index\":%lld,\"active\":%s}", now, static_cast<long long>(turn), ours ? "true" : "false");
	}
	return ours;
}

} // namespace Picture::Control
