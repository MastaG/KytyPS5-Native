// What Kyty and mako-fg-host say to each other: the messages, the numbers on the shared timeline, and the choices behind them. No socket,
// no Vulkan. Protocol 3: the layout below is the program's, checked at Hello by its version and request size. Written from MAKO's
// integration guide (engine/docs/mako-fg/LINUX.md) and the message format it points to. No MAKO source is copied here.
#pragma once
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace Picture::FrameGen::Mako::Protocol {

constexpr uint32_t kVersion = 3;
constexpr int      kHostFd  = 3; // the program finds its control socket here
constexpr size_t   kMaxTimes = 32;

enum class Op : uint32_t { Hello = 1, Devices = 2, Supports = 3, Open = 4, Schedule = 5 };
enum class Encoding : int32_t {
	Sdr8    = 0, // VK_FORMAT_R8G8B8A8_UNORM, display-encoded SDR
	Hdr10Pq = 3, // VK_FORMAT_A2B10G10R10_UNORM_PACK32, BT.2100 PQ
};

// Host-endian, one layout for 32- and 64-bit clients.
struct alignas(8) Request {
	Op       op {};
	uint32_t count   = 0;
	uint64_t timeout = 0;
	int32_t  device = 0, encoding = 0, period = 0;
	uint32_t half = 0, width = 0, height = 0; // (Schedule: width is the Motion Boost level, 0 here)
	float    flow = 0.0F, times[kMaxTimes] {}, interval = 0.0F;
};
static_assert(sizeof(Request) == 176);

struct Reply {
	int32_t  failed = 0;
	uint32_t first = 0, second = 0;
	char     text[4084] {};
};
constexpr size_t kReplyHeader = offsetof(Reply, text); // the shortest answer

std::string TextOf(const Reply& reply); // (ends at the buffer's end, whatever the program sent)

// One GPU in the answer to Devices, from the start of its text on.
struct Gpu {
	int32_t  index;
	uint32_t vendor, id;
	char     pci[32], name[256];
	uint8_t  driver_uuid[16], device_uuid[16];
};
static_assert(sizeof(Gpu) == 332);

Request Ask(Op op); // Hello, Devices: no arguments
// One context: 2x, for pictures of one size and encoding.
Request Open(int32_t gpu, Encoding encoding, uint32_t width, uint32_t height, int motion_period, int flow_percent);
// The frame halfway between the last two inputs, `interval` seconds apart; `prime`: none, the last input starts a history.
Request Schedule(bool prime, float interval);

// Empty: the program speaks this protocol; else what it speaks instead.
std::string HelloMismatch(const Reply& hello);

// The program's number of the GPU Kyty renders on (device UUID), on the same driver build (driver UUID); or why there is none.
struct GpuChoice {
	int32_t     index = -1;
	std::string why;
};
GpuChoice ChooseGpu(const Reply& devices, const uint8_t (&device_uuid)[16], const uint8_t (&driver_uuid)[16]);

// The motion analysis' size against the frame's: `percent` of it, else MAKO's default (80 %, scaled down above 1440 lines, at least 25 %).
float FlowScale(int percent, uint32_t height);

// The program's environment: Kyty's, without preloads or a frame-generation layer of its own.
std::vector<std::string> ProgramEnvironment(const std::vector<std::string>& ours);

// The turns of one context. Kyty writes real frames to inputs A and B in turn and signals the timeline's value `Signal()` for each; the
// program waits for it on the GPU and signals the next value when the generated frame is in the output. An input that only starts a
// history takes one value, one with a generated frame two.
class Turns {
public:
	void     Restart() { *this = {}; }        // a new context, a new timeline
	void     Break() { m_prime = true; }      // the next input starts a new history
	bool     Prime() const { return m_prime; }
	uint32_t Input() const { return m_inputs & 1u; } // the shared input the next real frame goes to
	uint64_t Signal() const { return m_value; }      // what its submission signals
	// The program has taken the request for that input. The value it signals for the generated frame; none after a prime.
	std::optional<uint64_t> Taken();

private:
	uint64_t m_value  = 1;
	uint32_t m_inputs = 0;
	bool     m_prime  = true;
};

} // namespace Picture::FrameGen::Mako::Protocol
