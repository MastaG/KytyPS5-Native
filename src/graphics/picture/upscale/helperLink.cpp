#include "graphics/picture/upscale/helperLink.h"

#if defined(__linux__)
#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstring>

#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>

namespace Picture::Upscale {
namespace {
constexpr int kTakesFence = 2; // in the status of a note

bool RanOut(int err) {
	return err == EAGAIN || err == EWOULDBLOCK;
}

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
	}
	return "?";
}

Wire::Backend BackendOf(Network network) {
	return network == Network::Dlss ? Wire::kBackendHlxDlss : network == Network::Fsr31 ? Wire::kBackendFsr3 : Wire::kBackendHlxFsr4;
}
Wire::WireFrame Encode(uint64_t id, const FrameNumbers& n, Network network, uint32_t magic) {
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
	f.backend         = BackendOf(network);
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

void HelperLink::LimitReceive(double until) {
	const double  left  = std::max(0.001, until - MonoSec());
	const double  whole = std::floor(left);
	const timeval limit {static_cast<time_t>(whole), static_cast<suseconds_t>((left - whole) * 1e6)};
	setsockopt(socket_.Get(), SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof(limit));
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

	Wire::WireLayoutReply reply {};
	Message               m(&reply, sizeof(reply), Wire::kRegions);
	ssize_t               got = -1;
	do { // (what is left of the limit each time: a signal does not start it again)
		LimitReceive(until);
		got = recvmsg(socket_.Get(), &m.header, MSG_CMSG_CLOEXEC);
	} while (got < 0 && errno == EINTR && MonoSec() < until);
	if (got < 0) return ends(RanOut(errno) || errno == EINTR ? LayoutEnd::Timeout : LayoutEnd::Receive, errno);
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
	const Wire::WireFrame f = Encode(id, numbers, network_, Wire::kPrepMagic);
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
	const Wire::WireFrame f = Encode(id, numbers, network_, Wire::kFrameMagic);
	return Send(&f, sizeof(f));
}

FrameAnswer HelperLink::Ask(uint64_t id, const FrameNumbers& numbers, int limit_ms, const std::function<void(uint64_t)>& on_note) {
	const double asked = MonoSec();
	FrameAnswer  a;
	a.limit_ms = limit_ms;
	if (!Submit(id, numbers)) {
		a.end = FrameEnd::Send;
		a.err = errno;
	} else {
		Receive(id, asked + a.limit_ms / 1e3, on_note, &a);
	}
	a.waited_ms = (MonoSec() - asked) * 1e3;
	return a;
}

FrameAnswer HelperLink::Trial(const FrameNumbers& numbers, int limit_ms) {
	tried_render_ = numbers.render;
	tried_output_ = numbers.output;
	return Ask(kTrialId, numbers, limit_ms, [](uint64_t) {});
}

FrameAnswer HelperLink::Render(uint64_t id, const FrameNumbers& numbers, const std::function<void(uint64_t)>& on_note) {
	const bool  builds = network_ == Network::Dlss && !served_ && (numbers.render != tried_render_ || numbers.output != tried_output_);
	FrameAnswer a      = Ask(id, numbers, builds ? kTrialMs : kFrameMs, on_note);
	a.first       = !served_;
	served_       = served_ || a.end == FrameEnd::Ok;
	return a;
}

void HelperLink::Receive(uint64_t id, double until, const std::function<void(uint64_t)>& on_note, FrameAnswer* answer) {
	Wire::WireDone d {};
	const auto     read = [&] {
		for (;;) { // (the limit is the frame's: a note, a late answer or a signal does not start it again)
			LimitReceive(until);
			const ssize_t got = recv(socket_.Get(), &d, sizeof(d), 0);
			if (got < 0 && errno == EINTR) continue;
			if (got < 0) {
				answer->err = errno;
				return RanOut(errno) ? FrameEnd::Timeout : FrameEnd::Receive;
			}
			if (got == 0) return FrameEnd::Closed;
			if (got == static_cast<ssize_t>(sizeof(Wire::WireSubmitted)) && d.magic == Wire::kSubmittedMagic) {
				noted_  = true;
				fences_ = fences_ || (d.status & kTakesFence) != 0;
				on_note(d.id);
				continue;
			}
			if (got != static_cast<ssize_t>(sizeof(d)) || d.magic != Wire::kDoneMagic) return FrameEnd::BadReply;
			if (d.id < id) continue; // the late answer to a frame that was given up
			return d.id > id ? FrameEnd::OtherFrame : d.status != 0 ? FrameEnd::Refused : FrameEnd::Ok;
		}
	};
	answer->end          = read();
	answer->status       = d.status;
	answer->reply_id     = d.id;
	answer->gpu_ms_total = d.gpu_ms_total;
	answer->gpu_ms       = d.gpu_ms_hlx;
}

} // namespace Picture::Upscale

#endif
