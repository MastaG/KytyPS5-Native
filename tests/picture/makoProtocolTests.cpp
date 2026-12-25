// What Kyty and MAKO FG's program say to each other (graphics/picture/framegen/mako/protocol.h, channel.h). The program is not here: its side
// of the socket is played by the test, its answers are built in its layout.
#include "graphics/picture/framegen/mako/channel.h"
#include "graphics/picture/framegen/mako/protocol.h"
#include "picture/check.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <sys/socket.h>
#include <unistd.h>

using namespace Picture::FrameGen::Mako;

namespace {

template <class T>
T At(const Protocol::Request& r, size_t offset) { // a field where the program reads it
	T v;
	std::memcpy(&v, reinterpret_cast<const char*>(&r) + offset, sizeof(v));
	return v;
}

constexpr uint8_t kDevice[16] {1, 2, 3}, kOtherDevice[16] {1, 2, 4}, kDriver[16] {9}, kOtherDriver[16] {8};

void AddGpu(Protocol::Reply* reply, int32_t index, const uint8_t (&device)[16], const uint8_t (&driver)[16]) {
	Protocol::Gpu gpu {};
	gpu.index = index;
	std::memcpy(gpu.device_uuid, device, 16);
	std::memcpy(gpu.driver_uuid, driver, 16);
	std::memcpy(reply->text + reply->first++ * sizeof(gpu), &gpu, sizeof(gpu));
}

} // namespace

PICTURE_TEST(MakoRequests) {
	CHECK(At<uint32_t>(Protocol::Ask(Protocol::Op::Hello), 0) == 1 && At<uint32_t>(Protocol::Ask(Protocol::Op::Devices), 0) == 2);
	const auto open = Protocol::Open(5, Protocol::Encoding::Hdr10Pq, 3840, 2160, 3, 0);
	CHECK(At<uint32_t>(open, 0) == 4 && At<uint32_t>(open, 4) == 1); // one output
	CHECK(At<int32_t>(open, 16) == 5 && At<int32_t>(open, 20) == 3 && At<int32_t>(open, 24) == 3); // GPU, encoding, period
	CHECK(At<uint32_t>(open, 28) == 1 && At<uint32_t>(open, 32) == 3840 && At<uint32_t>(open, 36) == 2160);
	CHECK(At<float>(open, 40) == Protocol::FlowScale(0, 2160));
	const auto first = Protocol::Schedule(true, 0.0F);
	CHECK(At<uint32_t>(first, 0) == 5 && At<uint32_t>(first, 4) == 0); // no frame before the first
	const auto next = Protocol::Schedule(false, 0.025F);
	CHECK(At<uint32_t>(next, 4) == 1 && At<float>(next, 44) == 0.5F && At<float>(next, 172) == 0.025F); // times[0], interval
}

PICTURE_TEST(MakoFlowScale) {
	CHECK(Protocol::FlowScale(0, 1080) == 0.8F && Protocol::FlowScale(0, 1200) == 0.8F && Protocol::FlowScale(0, 1440) == 0.8F);
	CHECK(Protocol::FlowScale(0, 2160) > 0.533F && Protocol::FlowScale(0, 2160) < 0.534F); // 1152 lines of 2160
	CHECK(Protocol::FlowScale(0, 8640) == 0.25F);                                          // not below a quarter
	CHECK(Protocol::FlowScale(50, 2160) == 0.5F);                                          // as asked, whatever the size
}

PICTURE_TEST(MakoHello) {
	Protocol::Reply r;
	r.first  = 3;
	r.second = 176;
	CHECK(Protocol::HelloMismatch(r).empty());
	r.first = 4;
	CHECK(Protocol::HelloMismatch(r) == "mako-fg-host speaks protocol 4 with 176-byte requests, Kyty 3 with 176");
	r.first  = 3;
	r.second = 180;
	CHECK(!Protocol::HelloMismatch(r).empty()); // the same version with another layout
	std::memset(r.text, 'x', sizeof(r.text));   // no end in what it sent
	CHECK(Protocol::TextOf(r).size() == sizeof(r.text) - 1);
}

PICTURE_TEST(MakoGpu) {
	Protocol::Reply r;
	AddGpu(&r, 0, kOtherDevice, kDriver);
	CHECK(Protocol::ChooseGpu(r, kDevice, kDriver).index == -1 && Protocol::ChooseGpu(r, kDevice, kDriver).why == "mako-fg-host does not list Kyty's GPU");
	AddGpu(&r, 7, kDevice, kDriver);
	CHECK(Protocol::ChooseGpu(r, kDevice, kDriver).index == 7 && Protocol::ChooseGpu(r, kDevice, kDriver).why.empty());
	const auto other = Protocol::ChooseGpu(r, kDevice, kOtherDriver); // our GPU on another driver build: its images cannot be shared
	CHECK(other.index == -1 && other.why.find("VK_DRIVER_FILES") != std::string::npos);
	r.first = 1; // it lists one: what lies behind it is not an entry
	CHECK(Protocol::ChooseGpu(r, kDevice, kDriver).index == -1);
	Protocol::Reply many; // it says more than its answer can hold
	many.first = 1000;
	CHECK(Protocol::ChooseGpu(many, kDevice, kDriver).index == -1);
}

PICTURE_TEST(MakoProgramEnvironment) {
	const auto env = Protocol::ProgramEnvironment({"HOME=/h", "LD_PRELOAD=/x.so", "ENABLE_MAKO=1", "DISABLE_MAKO=0", "KYTY_LD_PRELOAD=y"});
	const auto has = [&](const char* v) { return std::count(env.begin(), env.end(), v) == 1; };
	CHECK(has("DISABLE_MAKO=1") && has("HOME=/h") && has("KYTY_LD_PRELOAD=y"));
	CHECK(!has("LD_PRELOAD=/x.so") && !has("ENABLE_MAKO=1") && !has("DISABLE_MAKO=0") && env.size() == 5);
}

PICTURE_TEST(MakoTurns) {
	Protocol::Turns t;
	CHECK(t.Prime() && t.Input() == 0 && t.Signal() == 1);
	CHECK(!t.Taken()); // the first frame has none before it: no output, one value used
	CHECK(!t.Prime() && t.Input() == 1 && t.Signal() == 2);
	CHECK(t.Taken() == 3u); // the program signals the value after ours
	CHECK(t.Input() == 0 && t.Signal() == 4 && t.Taken() == 5u);
	t.Break(); // a pause: the images and the timeline go on, the history does not
	CHECK(t.Prime() && t.Input() == 1 && t.Signal() == 6 && !t.Taken());
	CHECK(t.Input() == 0 && t.Signal() == 7 && t.Taken() == 8u);
	t.Restart();
	CHECK(t.Prime() && t.Input() == 0 && t.Signal() == 1);
}

PICTURE_TEST(MakoChannel) {
	Channel channel;
	int     program = -1;
	CHECK(channel.Open(&program) && channel.IsOpen());
	Protocol::Reply answer, got;
	Protocol::Request seen;
	const auto       ask = [&](int wait_ms) {
		CHECK(channel.Send(Protocol::Ask(Protocol::Op::Hello)));
		return channel.Receive(&got, wait_ms);
	};

	answer.first = 3;
	CHECK(send(program, &answer, sizeof(answer), 0) == sizeof(answer));
	CHECK(channel.Send(Protocol::Schedule(false, 0.5F)) && channel.Receive(&got, 0) == Channel::Answer::There && got.first == 3);
	CHECK(recv(program, &seen, sizeof(seen), 0) == sizeof(seen) && seen.op == Protocol::Op::Schedule && seen.interval == 0.5F);

	answer.failed = 1;
	std::strcpy(answer.text, "no memory"); // refused: its own words
	CHECK(send(program, &answer, sizeof(answer), 0) == sizeof(answer));
	CHECK(ask(0) == Channel::Answer::There && got.failed == 1 && Protocol::TextOf(got) == "no memory");

	CHECK(send(program, &answer, 8, 0) == 8); // shorter than an answer's header
	CHECK(ask(5000) == Channel::Answer::Gone);

	const auto since = std::chrono::steady_clock::now(); // none: it is waited for as long as was said, and can still come
	CHECK(ask(0) == Channel::Answer::NotYet && ask(30) == Channel::Answer::NotYet);
	const auto waited = std::chrono::steady_clock::now() - since;
	CHECK(waited >= std::chrono::milliseconds(29) && waited < std::chrono::seconds(2));
	CHECK(send(program, &answer, sizeof(answer), 0) == sizeof(answer) && channel.Receive(&got, 5000) == Channel::Answer::There);

	int files[2] {-1, -1};
	CHECK(pipe(files) == 0);
	while (recv(program, &seen, sizeof(seen), MSG_DONTWAIT) > 0) {}
	CHECK(channel.SendWithFiles(Protocol::Open(0, Protocol::Encoding::Sdr8, 16, 9, 2, 0), files));
	alignas(cmsghdr) char space[CMSG_SPACE(sizeof(int) * Channel::kMaxFiles)] {};
	iovec                 part {&seen, sizeof(seen)};
	msghdr                message {};
	message.msg_iov        = &part;
	message.msg_iovlen     = 1;
	message.msg_control    = space;
	message.msg_controllen = sizeof(space);
	CHECK(recvmsg(program, &message, 0) == sizeof(seen) && seen.width == 16);
	const auto* item = CMSG_FIRSTHDR(&message);
	CHECK(item != nullptr && item->cmsg_len == CMSG_LEN(sizeof(files)));
	int theirs[2];
	std::memcpy(theirs, CMSG_DATA(item), sizeof(theirs));
	char c = 'k';
	CHECK(write(theirs[1], &c, 1) == 1 && (c = 0, read(files[0], &c, 1) == 1) && c == 'k'); // the same pipe, in the order given
	for (int fd: {files[0], files[1], theirs[0], theirs[1]}) close(fd);

	channel.StopSending();
	CHECK(recv(program, &seen, sizeof(seen), 0) == 0 && !channel.TheirsIsClosed()); // it can tell, and has not closed its end yet
	CHECK(send(program, &answer, sizeof(answer), 0) == sizeof(answer) && !channel.TheirsIsClosed()); // (nor by a late answer)
	close(program);
	CHECK(channel.TheirsIsClosed() && channel.Receive(&got, 5000) == Channel::Answer::Gone);

	CHECK(channel.Open(&program));
	close(program);
	CHECK(!channel.Send(Protocol::Ask(Protocol::Op::Hello)) && channel.Receive(&got, 5000) == Channel::Answer::Gone); // it has ended
}
