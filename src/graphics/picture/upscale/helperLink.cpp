#include "graphics/picture/upscale/helperLink.h"

#if defined(__linux__)
#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstring>

#include <poll.h>
#include <sys/socket.h>

namespace Picture::Upscale {
namespace {
constexpr int kTakesFence = 2; // in the status of a note

// One message that can carry files of this process, or receive some.
struct Message {
	Message(void* data, size_t bytes, int files): io {data, bytes} {
		header.msg_iov        = &io;
		header.msg_iovlen     = 1;
		header.msg_control    = control;
		header.msg_controllen = CMSG_SPACE(sizeof(int) * static_cast<size_t>(files));
	}
	Message(const Message&)            = delete;
	Message& operator=(const Message&) = delete;

	iovec  io;
	msghdr header {};
	alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int) * Wire::kRegions)] {};
};
// The six files that came with a message; false: it had none, or not six.
bool TakeFiles(msghdr& m, std::array<OwnedFd, Wire::kRegions>* out) {
	int      fd[Wire::kRegions];
	cmsghdr* c = CMSG_FIRSTHDR(&m);
	if (c == nullptr || c->cmsg_type != SCM_RIGHTS || c->cmsg_len != CMSG_LEN(sizeof(fd))) return false;
	std::memcpy(fd, CMSG_DATA(c), sizeof(fd));
	for (size_t i = 0; i < out->size(); i++) (*out)[i] = OwnedFd(fd[i]);
	return true;
}
} // namespace

const char* Name(LayoutEnd end) {
	switch (end) {
		case LayoutEnd::Ok: return "ok";
		case LayoutEnd::Send: return "layout_send";
		case LayoutEnd::Timeout: return "layout_timeout";
		case LayoutEnd::Receive: return "layout_recv";
		case LayoutEnd::Closed: return "closed";
		case LayoutEnd::Refused: return "layout_status";
		case LayoutEnd::BadReply: return "layout_reply";
	}
	return "?";
}
const char* Name(FrameEnd end) {
	switch (end) {
		case FrameEnd::Ok: return "ok";
		case FrameEnd::Send: return "send";
		case FrameEnd::Timeout: return "timeout";
		case FrameEnd::Receive: return "recv_error";
		case FrameEnd::Closed: return "closed";
		case FrameEnd::BadReply: return "bad_reply";
		case FrameEnd::OtherFrame: return "other_frame";
		case FrameEnd::Refused: return "status";
		case FrameEnd::Behind: return "behind";
	}
	return "?";
}

Wire::WireFrame Encode(uint64_t id, const FrameNumbers& n, Kind kind, uint32_t magic) {
	Wire::WireFrame f {};
	f.magic           = magic;
	f.reset           = n.reset;
	f.id              = id;
	f.rw              = n.render.w;
	f.rh              = n.render.h;
	f.ow              = n.output.w;
	f.oh              = n.output.h;
	f.jitter[0]       = n.jitter[0];
	f.jitter[1]       = n.jitter[1];
	f.mv_scale[0]     = n.motion_scale[0];
	f.mv_scale[1]     = n.motion_scale[1];
	f.pre_exposure    = n.pre_exposure;
	f.frame_ms        = n.frame_ms;
	f.backend         = Of(kind).backend;
	f.camera_near     = n.near_plane;
	f.camera_far      = n.far_plane;
	f.fov_y           = n.fov_y;
	f.meters_per_unit = n.metres_per_unit;
	f.sharpen         = n.sharpen;
	f.sharpness       = n.sharpness;
	return f;
}

bool HelperLink::Send(const void* message, size_t bytes) {
	ssize_t sent;
	do {
		sent = send(socket_.Get(), message, bytes, MSG_NOSIGNAL);
	} while (sent < 0 && errno == EINTR);
	return sent == static_cast<ssize_t>(bytes);
}

void HelperLink::BeginWait() {
	asked_ = MonoSec();
	stands_.Begin(MonoUs());
}

// In short pieces: how late this thread comes back from each says whether it stood still itself. One look is taken in any case: what is there already counts.
bool HelperLink::Await(double until) {
	pollfd message {socket_.Get(), POLLIN, 0};
	for (double left_ms = (until - MonoSec()) * 1e3;;) {
		const int      wait_ms = static_cast<int>(std::ceil(std::clamp(left_ms, 0.0, static_cast<double>(kLookMs))));
		const uint64_t planned = MonoUs() + static_cast<uint64_t>(wait_ms) * 1000u;
		const int      came    = poll(&message, 1, wait_ms);
		if (came > 0 || (came < 0 && errno != EINTR)) return true; // (what is wrong with the socket the next call on it says)
		if (came == 0) {
			stands_.Look(MonoUs(), planned);
			left_ms -= wait_ms;
		}
		left_ms = std::min(left_ms, (until - MonoSec()) * 1e3); // (a signal does not start it again)
		if (left_ms <= 0) return false;
	}
}

LayoutAnswer HelperLink::Layout(const ImageLayout& layout, uint32_t create_flags, const Pipelining& asks, int limit_ms) {
	Wire::WireLayout l {};
	l.magic = Wire::kLayoutMagic;
	l.count = Wire::kRegions;
	l.total = layout.bytes;
	l.flags = create_flags;
	if (asks.prerecord || asks.early_release || asks.early_start) l.pad |= Wire::kLayoutWantSubmitted;
	if (asks.early_start) l.pad |= Wire::kLayoutEarlyStart;
	for (size_t i = 0; i < Wire::kRegions; i++) { // (the roles stand in wire order)
		const Gpu::LinearPlane& p = layout.plane[i];
		l.r[i]                    = {p.offset, p.w, p.h, p.pitch, p.format, p.bpp, 0};
	}
	LayoutAnswer a;
	const auto   ends = [&a](LayoutEnd end, int err) {
		a.end = end;
		a.err = err;
		return std::move(a);
	};
	const double until = MonoSec() + limit_ms / 1e3;
	if (!Send(&l, sizeof(l))) return ends(LayoutEnd::Send, errno);
	if (!Await(until)) return ends(LayoutEnd::Timeout, EAGAIN);
	Wire::WireLayoutReply reply {};
	Message               m(&reply, sizeof(reply), Wire::kRegions);
	ssize_t               got = -1;
	do {
		got = recvmsg(socket_.Get(), &m.header, MSG_CMSG_CLOEXEC);
	} while (got < 0 && errno == EINTR);
	if (got < 0) return ends(LayoutEnd::Receive, errno);
	if (got == 0) return ends(LayoutEnd::Closed, 0);
	a.status         = reply.status;
	const bool files = TakeFiles(m.header, &a.images.file);
	if (got < static_cast<ssize_t>(Wire::kLayoutReplyV1) || reply.magic != Wire::kLayoutMagic) return ends(LayoutEnd::BadReply, 0);
	if (reply.status != 0) return ends(LayoutEnd::Refused, 0);
	const bool whole = got == static_cast<ssize_t>(sizeof(reply));
	if (!files || (!whole && got != static_cast<ssize_t>(Wire::kLayoutReplyV1))) return ends(LayoutEnd::BadReply, 0);
	std::copy(std::begin(reply.size), std::end(reply.size), a.images.bytes.begin());
	if (whole && reply.runs_magic == Wire::kRunsMagic) {
		a.runs     = reply.runs;
		a.runs_why = std::string(reply.why, strnlen(reply.why, sizeof(reply.why)));
	}
	return a;
}

bool HelperLink::Prepare(uint64_t id, const FrameNumbers& numbers) {
	const Wire::WireFrame f = Encode(id, numbers, kind_, Wire::kPrepMagic);
	if (prepared_ != 0 || !Send(&f, sizeof(f))) return false;
	prepared_ = id;
	started_  = false;
	return true;
}

bool HelperLink::SendGo(uint64_t id, bool cancel) {
	const Wire::WireGo go {Wire::kGoMagic, cancel ? 1u : 0u, id};
	return Send(&go, sizeof(go));
}

void HelperLink::DropPrepared() {
	if (prepared_ != 0) SendGo(prepared_, true);
	prepared_ = 0;
	started_  = false;
}

bool HelperLink::StartOnFence(uint64_t id, int fence) {
	if (!Prepared(id) || started_) return false;
	Wire::WireGo go {Wire::kGoFenceMagic, 0u, id};
	Message      m(&go, sizeof(go), 1);
	cmsghdr*     c = CMSG_FIRSTHDR(&m.header);
	c->cmsg_level  = SOL_SOCKET;
	c->cmsg_type   = SCM_RIGHTS;
	c->cmsg_len    = CMSG_LEN(sizeof(int));
	std::memcpy(CMSG_DATA(c), &fence, sizeof(int));
	ssize_t sent;
	do {
		sent = sendmsg(socket_.Get(), &m.header, MSG_NOSIGNAL);
	} while (sent < 0 && errno == EINTR);
	started_ = sent == static_cast<ssize_t>(sizeof(go));
	return started_;
}

bool HelperLink::TakeNote(uint64_t id, int limit_ms) {
	pollfd ready {socket_.Get(), POLLIN, 0};
	if (poll(&ready, 1, limit_ms) != 1) return false;
	Wire::WireSubmitted note {};
	const ssize_t       got = recv(socket_.Get(), &note, sizeof(note), MSG_PEEK | MSG_DONTWAIT);
	if (got != static_cast<ssize_t>(sizeof(note)) || note.magic != Wire::kSubmittedMagic || note.id != id) return false;
	(void)recv(socket_.Get(), &note, sizeof(note), MSG_DONTWAIT);
	return true;
}

// Puts the frame into the server's hands; what it answers comes the same way for all three. False: errno says why not.
bool HelperLink::Submit(uint64_t id, const FrameNumbers& numbers) {
	const bool held = Prepared(id), started = held && started_;
	if (!held) DropPrepared();
	prepared_ = 0;
	started_  = false;
	if (started) return true;
	if (held) return SendGo(id, false);
	const Wire::WireFrame f = Encode(id, numbers, kind_, Wire::kFrameMagic);
	return Send(&f, sizeof(f));
}

FrameAnswer HelperLink::Ask(uint64_t id, const FrameNumbers& numbers, int limit_ms, const std::function<void(uint64_t)>& on_note) {
	BeginWait();
	FrameAnswer a;
	if (Submit(id, numbers)) {
		Receive(id, limit_ms, on_note, &a);
		return a;
	}
	a.end      = FrameEnd::Send;
	a.err      = errno;
	a.limit_ms = limit_ms;
	return a;
}

FrameAnswer HelperLink::Trial(const FrameNumbers& numbers, int limit_ms) {
	return Ask(kTrialId, numbers, limit_ms, [](uint64_t) {});
}
FrameAnswer HelperLink::AwaitTrial(int limit_ms) {
	FrameAnswer a;
	Receive(kTrialId, limit_ms, [](uint64_t) {}, &a);
	return a;
}

FrameAnswer HelperLink::Render(uint64_t id, const FrameNumbers& numbers, const std::function<void(uint64_t)>& on_note) {
	FrameAnswer a;
	if (late_ != 0) {
		BeginWait();
		Receive(late_, kThereMs, on_note, &a);
		if (a.end != FrameEnd::Ok) {
			DropPrepared();
			if (a.end == FrameEnd::Timeout) a.end = FrameEnd::Behind;
			return a;
		}
	}
	a       = Ask(id, numbers, kFrameMs, on_note);
	a.first = !served_;
	served_ = served_ || a.end == FrameEnd::Ok;
	if (a.end == FrameEnd::Timeout) late_ = id;
	return a;
}

void HelperLink::Receive(uint64_t id, int limit_ms, const std::function<void(uint64_t)>& on_note, FrameAnswer* answer) {
	const double   until = MonoSec() + limit_ms / 1e3;
	Wire::WireDone d {};
	const auto     read = [&] {
		// The limit is the frame's: a note, a late answer or a signal does not start it again, and a server that sends them without pause does not hold the frame
		// beyond it.
		do {
			if (!Await(until)) break;
			const ssize_t got = recv(socket_.Get(), &d, sizeof(d), MSG_DONTWAIT);
			if (got < 0 && (errno == EINTR || errno == EAGAIN)) continue;
			if (got < 0) {
				answer->err = errno;
				return FrameEnd::Receive;
			}
			if (got == 0) return FrameEnd::Closed;
			if (got == static_cast<ssize_t>(sizeof(Wire::WireSubmitted)) && d.magic == Wire::kSubmittedMagic) {
				noted_  = true;
				fences_ = fences_ || (d.status & kTakesFence) != 0;
				on_note(d.id);
				continue;
			}
			if (got != static_cast<ssize_t>(sizeof(d)) || d.magic != Wire::kDoneMagic) return FrameEnd::BadReply;
			const bool of_late = late_ != 0 && d.id == late_;
			if (of_late) late_ = 0;
			if (of_late && d.status != 0) return FrameEnd::Refused; // (of whichever is waited for: a server that has failed at one ends)
			if (d.id < id || (of_late && d.id != id)) continue;     // the late answer to a frame that was given up
			late_ = 0; // (they come in order)
			return d.id > id ? FrameEnd::OtherFrame : d.status != 0 ? FrameEnd::Refused : FrameEnd::Ok;
		} while (MonoSec() < until);
		answer->err = EAGAIN; // (as from a socket on which nothing has come)
		return FrameEnd::Timeout;
	};
	answer->end          = read();
	answer->status       = d.status;
	answer->reply_id     = d.id;
	answer->gpu_ms_total = d.gpu_ms_total;
	answer->gpu_ms       = d.gpu_ms_hlx;
	answer->limit_ms     = limit_ms;
	answer->waited_ms    = (MonoSec() - asked_) * 1e3;
	if (answer->end != FrameEnd::Ok) answer->stood_still = stands_.Since(MonoUs());
}

} // namespace Picture::Upscale

#endif
