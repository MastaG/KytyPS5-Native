// The server's end of the connection to Kyty (upscale/wire.h). Kyty's end is upscale/helperLink.
#pragma once
#include <cstddef>
#include <optional>
#include <utility>

#include "graphics/picture/base/ownedFd.h"
#include "graphics/picture/upscale/helperLink.h"
#include "graphics/picture/upscale/wire.h"

namespace Picture::Upscale::Fsr31 {

class Connection {
public:
	explicit Connection(OwnedFd socket): socket_(std::move(socket)) {}

	// Both wait for Kyty. Nothing: it has closed its end, or sent something else, which the log says. That ends the connection.
	std::optional<Wire::WireLayout> TakeLayout();
	std::optional<Wire::WireFrame>  TakeFrame();

	// kStatusOk: all six images are there, and their files go along. Else the layout is refused. False: it did not reach Kyty.
	bool AnswerLayout(Wire::Status status, const ImageFiles& images);
	bool Answer(const Wire::WireDone& done);

	[[nodiscard]] bool Closed() const; // Kyty has closed its end. Does not wait, and takes no message

private:
	ptrdiff_t Receive(void* message, size_t bytes);

	OwnedFd socket_;
};

} // namespace Picture::Upscale::Fsr31
