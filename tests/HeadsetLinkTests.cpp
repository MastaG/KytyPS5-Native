// The emulator's end of the link to a headset app (graphics/presentation/headsetLinkHost.cpp), as it is, over real connections on 127.0.0.1: what an app says
// right, wrong, cut off or too slowly. PyroWave and the GPU are made up: they count what there is of them.
#include <dlfcn.h>
static void* FakeOpen(const char* name, int flags);
static void* FakeSym(void* library, const char* name);
#define dlopen FakeOpen
#define dlsym FakeSym
#include "graphics/presentation/headsetLinkHost.cpp"
#undef dlopen
#undef dlsym

#include <cstdio>
#include <cstdlib>
#include <future>
#include <limits>
#include <thread>

VULKAN_HPP_DEFAULT_DISPATCH_LOADER_DYNAMIC_STORAGE

namespace {

#define CHECK(x)                                                                                                       \
	do {                                                                                                               \
		if (!(x)) {                                                                                                    \
			std::printf("HeadsetLinkTests.cpp:%d: failed: %s\n", __LINE__, #x);                                        \
			std::fflush(stdout);                                                                                       \
			std::_Exit(1);                                                                                             \
		}                                                                                                              \
	} while (false)

using namespace Libs::Vr::Link;
using Clock = std::chrono::steady_clock;

double Seconds(Clock::time_point since) {
	return std::chrono::duration<double>(Clock::now() - since).count();
}

// ---- PyroWave and the GPU ----
bool g_library = true, g_gpu_fits = true;
int  g_devices = 0, g_encoders = 0, g_shared = 0, g_images = 0, g_memories = 0, g_made = 0; // that exist; devices made so far

pyrowave_result FakeDevice(pyrowave_device* device) {
	if (!g_gpu_fits) {
		return PYROWAVE_ERROR_NO_VULKAN;
	}
	g_devices++;
	g_made++;
	*device = reinterpret_cast<pyrowave_device>(uintptr_t {16});
	return PYROWAVE_SUCCESS;
}
pyrowave_result FakeQueue(pyrowave_device, VkQueueFlagBits) { return PYROWAVE_SUCCESS; }
void            FakeDeviceGone(pyrowave_device) {
	CHECK(g_encoders == 0 && g_shared == 0); // (the real one wants that)
	g_devices--;
}
pyrowave_result FakeImage(const pyrowave_image_create_info*, pyrowave_image* image) {
	CHECK(g_devices == 1);
	g_shared++;
	*image = reinterpret_cast<pyrowave_image>(uintptr_t {16});
	return PYROWAVE_SUCCESS;
}
pyrowave_result FakeView(pyrowave_image, VkImageAspectFlagBits, VkImageUsageFlagBits, pyrowave_image_view*) { return PYROWAVE_SUCCESS; }
void            FakeImageGone(pyrowave_image) { g_shared--; }
pyrowave_result FakeEncoder(const pyrowave_encoder_create_info*, pyrowave_encoder* encoder) {
	CHECK(g_devices == 1);
	g_encoders++;
	*encoder = reinterpret_cast<pyrowave_encoder>(uintptr_t {16});
	return PYROWAVE_SUCCESS;
}
uint32_t        g_bytes = 0;
pyrowave_result FakeEncode(pyrowave_encoder, const pyrowave_gpu_sync_operation*, const pyrowave_gpu_sync_operation*, const pyrowave_scaled_encode_info*,
                           const pyrowave_rate_control* rate) {
	std::memcpy(&g_bytes, rate, sizeof(g_bytes));
	return PYROWAVE_SUCCESS;
}
pyrowave_result FakePackets(pyrowave_encoder, size_t, size_t* packets) {
	*packets = 1;
	return PYROWAVE_SUCCESS;
}
pyrowave_result FakePacketize(pyrowave_encoder, pyrowave_packet* packets, size_t, size_t*, void* to, size_t size) {
	CHECK(g_bytes <= size);
	std::memset(to, 0x5a, g_bytes);
	packets[0] = {0, g_bytes};
	return PYROWAVE_SUCCESS;
}
void FakeEncoderGone(pyrowave_encoder) { g_encoders--; }

void FakeGpu() {
	auto& d         = VULKAN_HPP_DEFAULT_DISPATCHER;
	d.vkCreateImage = [](VkDevice, const VkImageCreateInfo*, const VkAllocationCallbacks*, VkImage* image) {
		g_images++;
		*image = reinterpret_cast<VkImage>(uintptr_t {16});
		return VK_SUCCESS;
	};
	d.vkDestroyImage                      = [](VkDevice, VkImage image, const VkAllocationCallbacks*) { g_images -= image != VK_NULL_HANDLE ? 1 : 0; };
	d.vkGetImageMemoryRequirements        = [](VkDevice, VkImage, VkMemoryRequirements* need) { *need = {4096, 4096, 1}; };
	d.vkGetPhysicalDeviceMemoryProperties = [](VkPhysicalDevice, VkPhysicalDeviceMemoryProperties* p) {
		*p                 = {};
		p->memoryTypeCount = 1;
		p->memoryTypes[0]  = {VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0};
	};
	d.vkAllocateMemory = [](VkDevice, const VkMemoryAllocateInfo*, const VkAllocationCallbacks*, VkDeviceMemory* memory) {
		g_memories++;
		*memory = reinterpret_cast<VkDeviceMemory>(uintptr_t {16});
		return VK_SUCCESS;
	};
	d.vkFreeMemory       = [](VkDevice, VkDeviceMemory memory, const VkAllocationCallbacks*) { g_memories -= memory != VK_NULL_HANDLE ? 1 : 0; };
	d.vkBindImageMemory  = [](VkDevice, VkImage, VkDeviceMemory, VkDeviceSize) { return VK_SUCCESS; };
	d.vkGetMemoryFdKHR   = [](VkDevice, const VkMemoryGetFdInfoKHR*, int* fd) {
        *fd = -1;
        return VK_SUCCESS;
	};
}

// ---- The app ----
int Listener(uint16_t& port) { // on a port nobody has
	const int   fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
	sockaddr_in at {};
	socklen_t   size   = sizeof(at);
	at.sin_family      = AF_INET;
	at.sin_port        = htons(port);
	at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	CHECK(fd >= 0 && bind(fd, reinterpret_cast<const sockaddr*>(&at), sizeof(at)) == 0 && getsockname(fd, reinterpret_cast<sockaddr*>(&at), &size) == 0 && listen(fd, 1) == 0);
	port = ntohs(at.sin_port);
	return fd;
}
uint16_t g_port = 0;

class App {
public:
	App() {
		m_fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
		sockaddr_in at {};
		at.sin_family      = AF_INET;
		at.sin_port        = htons(g_port);
		at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		const timeval patience {5, 0};
		setsockopt(m_fd, SOL_SOCKET, SO_RCVTIMEO, &patience, sizeof(patience));
		CHECK(m_fd >= 0 && connect(m_fd, reinterpret_cast<const sockaddr*>(&at), sizeof(at)) == 0);
	}
	~App() { Go(); }
	App(const App&)            = delete;
	App& operator=(const App&) = delete;
	void Go() {
		if (m_fd >= 0) {
			close(m_fd);
			m_fd = -1;
		}
	}
	bool Say(const void* what, size_t size) const { return send(m_fd, what, size, MSG_NOSIGNAL) == static_cast<ssize_t>(size); }
	bool Say(Kind kind, const void* what, uint32_t size) const {
		Header header;
		header.kind = kind;
		header.size = size;
		return Say(&header, sizeof(header)) && Say(what, size);
	}
	bool Hears(void* what, size_t size) const { return ReadAll(m_fd, what, size); }
	bool Refused() const { // it hears the emulator's version, then nothing more
		Header  theirs;
		uint8_t more = 0;
		return Hears(&theirs, sizeof(theirs)) && theirs.magic == MAGIC && theirs.version == VERSION && recv(m_fd, &more, 1, 0) <= 0;
	}

private:
	int m_fd = -1;
};

Hello Greeting(const char* name = "Test") {
	Hello h;
	h.eye_width = h.eye_height = 2000;
	h.picture_bytes            = 1u << 20u;
	h.bits_per_pixel           = 1.5f;
	std::strncpy(h.name, name, sizeof(h.name));
	return h;
}

struct Opening {
	Header header;
	Hello  hello;
};
static_assert(sizeof(Opening) == sizeof(Header) + sizeof(Hello));

struct Greeted {
	bool   ok      = false;
	double seconds = 0;
	Hello  hello;
};
std::future<Greeted> Waiting(Host& host, const std::atomic_bool& run) {
	return std::async(std::launch::async, [&] {
		Greeted    g;
		const auto since = Clock::now();
		g.ok             = host.Accept(g.hello, run);
		g.seconds        = Seconds(since);
		return g;
	});
}

struct Bench {
	Libs::Graphics::GraphicContext graphics;
	std::unique_ptr<Host>          host;
	Libs::Graphics::VulkanImage    images[Host::SLOTS];
	std::atomic_bool               run {true};
	Libs::Graphics::VulkanImage* const slots[Host::SLOTS] = {&images[0], &images[1], &images[2]};

	Bench() {
		std::string why;
		g_port       = 0;
		const int fd = Listener(g_port);
		CHECK(Host::Open(graphics, g_port, why) == nullptr && why.find("port ") != std::string::npos); // (somebody has it)
		close(fd);
		host = Host::Open(graphics, g_port, why);
		CHECK(host != nullptr);
	}
	// An app that is accepted.
	std::unique_ptr<App> Connect(const char* name = "Test") {
		auto       wait  = Waiting(*host, run);
		auto       app   = std::make_unique<App>();
		const auto hello = Greeting(name);
		CHECK(app->Say(Kind::Hello, &hello, sizeof(hello)));
		const auto got = wait.get();
		CHECK(got.ok && std::strncmp(got.hello.name, name, sizeof(got.hello.name) - 1) == 0);
		return app;
	}
};

void Greetings() {
	{
		std::string                    why;
		Libs::Graphics::GraphicContext graphics;
		g_library = false;
		CHECK(Host::Open(graphics, 5290, why) == nullptr && why == "libpyrowave-shared.so.1 is missing");
		g_library = true;
	}
	Bench b;
	// Wrong ones are turned away and told our version; the next one that is right is taken.
	Header header;
	header.size     = sizeof(Hello);
	const auto with = [&](auto change) {
		Opening m {header, Greeting()};
		change(m.header, m.hello);
		return m;
	};
	const float nan  = std::numeric_limits<float>::quiet_NaN();
	auto        wait = Waiting(*b.host, b.run);
	for (const auto& wrong: {
	         with([](Header& h, Hello&) { h.magic = 0x20544547u; }),
	         with([](Header& h, Hello&) { h.version++; }),
	         with([](Header& h, Hello&) { h.kind = Kind::State; }),
	         with([](Header& h, Hello&) { h.size = 0xffffffffu; }),
	         with([](Header&, Hello& h) { h.bits_per_pixel = 0.0f; }),
	         with([](Header&, Hello& h) { h.bits_per_pixel = 1000.0f; }),
	         with([&](Header&, Hello& h) { h.bits_per_pixel = nan; }),
	         with([](Header&, Hello& h) { h.picture_bytes = 100; }),
	         with([](Header&, Hello& h) { h.picture_bytes = 0xffffffffu; }),
	     }) {
		App app;
		CHECK(app.Say(&wrong, sizeof(wrong)) && app.Refused());
	}
	{ // cut off, in the header and behind it
		const auto right = with([](Header&, Hello&) {});
		for (const size_t bytes: {size_t {0}, size_t {5}, sizeof(Header), sizeof(Header) + 40}) {
			App app;
			CHECK(app.Say(&right, bytes));
		}
	}
	CHECK(wait.wait_for(std::chrono::milliseconds(200)) == std::future_status::timeout);
	App         app;
	const auto  hello = Greeting(std::string(80, 'x').c_str()); // (without an end)
	CHECK(app.Say(Kind::Hello, &hello, sizeof(hello)));
	const auto got = wait.get();
	CHECK(got.ok && std::strlen(got.hello.name) == 63 && got.hello.eye_width == 2000 && got.hello.picture_bytes == 1u << 20u);
	app.Go();
	// A byte now and then: it is turned away after 2 s, and the next app is taken.
	const auto right = with([](Header&, Hello&) {});
	const auto drip  = [&right](const App& to, const std::atomic_bool& go) {
		for (size_t i = 0; i < sizeof(right) && go && to.Say(reinterpret_cast<const uint8_t*>(&right) + i, 1); i++) {
			std::this_thread::sleep_for(std::chrono::milliseconds(100));
		}
	};
	wait = Waiting(*b.host, b.run);
	{
		App              slow;
		std::atomic_bool go {true};
		const auto       since = Clock::now();
		std::thread      drops([&] { drip(slow, go); });
		CHECK(slow.Refused() && Seconds(since) > 1.5 && Seconds(since) < 3.0);
		go = false;
		drops.join();
	}
	App next;
	CHECK(next.Say(&right, sizeof(right)) && wait.get().ok);
	// The emulator ends while it waits for an app, and while one drips.
	wait  = Waiting(*b.host, b.run);
	b.run = false;
	CHECK(!wait.get().ok);
	b.run = true;
	wait  = Waiting(*b.host, b.run);
	App              slow;
	std::atomic_bool go {true};
	std::thread      drops([&] { drip(slow, go); });
	std::this_thread::sleep_for(std::chrono::milliseconds(300));
	const auto since = Clock::now();
	b.run            = false;
	CHECK(!wait.get().ok && Seconds(since) < 0.5);
	go = false;
	drops.join();
}

State g_state; // the last one that came
int   g_states = 0;

// What comes of `sent`; null: it is dropped.
const State* Through(Bench& b, App& app, const State& sent) {
	(void)b;
	const int before = g_states;
	State     mark; // (a right one behind it shows that it has been read)
	mark.sequence = 777;
	State first   = {};
	CHECK(app.Say(Kind::State, &sent, sizeof(sent)));
	for (const auto since = Clock::now(); g_states == before && Seconds(since) < 0.2;) {
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	const bool came = g_states != before;
	first           = g_state;
	CHECK(app.Say(Kind::State, &mark, sizeof(mark)));
	const int all = before + (came ? 2 : 1);
	for (const auto since = Clock::now(); g_states != all && Seconds(since) < 2;) {
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	CHECK(g_states == all && g_state.sequence == 777);
	static State out;
	out = first;
	return came ? &out : nullptr;
}

void States() {
	Bench       b;
	auto        app = b.Connect();
	std::thread listener([&] {
		b.host->Listen([](const State& s) {
			g_state = s;
			g_states++;
		});
	});
	const auto pose = [](float x, float y, float z, float w) { return Pose {1, {x, y, z, w}, {0.1f, 1.6f, -0.2f}}; };
	State      s;
	s.sequence               = 5;
	s.head                   = pose(0.0f, 0.6f, 0.0f, 0.8f);
	s.origin_in_stage        = pose(0.0f, 0.0f, 0.0f, 1.0f);
	s.gaze_valid             = 1;
	s.optics                 = {1.4f, 0.9f, 1.1f, 1.2f, 0.032f};
	s.worn                   = 1;
	s.hands[0]               = {1, HAND_X, HAND_X | HAND_MENU, pose(0.0f, 0.0f, 1.0f, 0.0f), 0.25f, 1.0f, -1.0f, 0.5f};
	s.hands[1].connected     = 1;
	const auto same          = [](const auto& a, const auto& b) { return std::memcmp(&a, &b, sizeof(a)) == 0; };
	const auto near          = [](float a, float b) { return std::abs(a - b) < 1e-6f; };
	const auto* got          = Through(b, *app, s);
	CHECK(got != nullptr && same(*got, s)); // a right one as it is
	// Quaternions that are none, with "valid": no pose. One that is nearly right is put right.
	for (const auto& wrong: {pose(0, 0, 0, 0), pose(0, 0, 500, 0), pose(0.5f, 0, 0, 0.5f), pose(1, 0, 0, 1)}) {
		auto t               = s;
		t.head               = wrong;
		t.hands[0].pose      = wrong;
		t.origin_in_stage    = wrong;
		got                  = Through(b, *app, t);
		CHECK(got != nullptr && same(got->head, Pose {}) && same(got->hands[0].pose, Pose {}) && same(got->origin_in_stage, Pose {}));
		CHECK(got->hands[0].connected == 1 && got->hands[0].trigger == 0.25f && got->worn == 1);
	}
	{
		auto t = s;
		t.head = pose(0.0f, 0.612f, 0.0f, 0.816f);
		got    = Through(b, *app, t);
		CHECK(got != nullptr && got->head.valid == 1 && near(got->head.orientation[1], 0.6f) && near(got->head.orientation[3], 0.8f) && got->head.position[1] == 1.6f);
	}
	{ // triggers and sticks
		auto t     = s;
		t.hands[0] = {1, 0, 0, s.hands[0].pose, 7.0f, -2.0f, -3.0f, 900.0f};
		got        = Through(b, *app, t);
		CHECK(got != nullptr && got->hands[0].trigger == 1.0f && got->hands[0].squeeze == 0.0f && got->hands[0].stick_x == -1.0f && got->hands[0].stick_y == 1.0f);
	}
	{ // a controller that is not there presses nothing
		auto t                  = s;
		t.hands[0].connected    = 0;
		got                     = Through(b, *app, t);
		CHECK(got != nullptr && same(got->hands[0], Hand {}) && got->hands[1].connected == 1);
	}
	{ // a direction that is none
		auto t    = s;
		t.gaze[2] = 0.0f;
		got       = Through(b, *app, t);
		CHECK(got != nullptr && got->gaze_valid == 0 && got->gaze[2] == -1.0f && got->head.valid == 1);
	}
	// No numbers, or far too large: the state is dropped, the connection stays.
	for (const float wrong: {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(), 1e6f}) {
		auto t             = s;
		t.head.position[0] = wrong;
		CHECK(Through(b, *app, t) == nullptr);
		t                  = s;
		t.hands[1].stick_y = wrong;
		CHECK(Through(b, *app, t) == nullptr);
		t            = s;
		t.optics.top = wrong;
		CHECK(Through(b, *app, t) == nullptr);
	}
	// The number of a picture it has: any.
	CHECK(!b.host->WaitReceived(3));
	Received received {3};
	CHECK(app->Say(Kind::Received, &received, sizeof(received)) && b.host->WaitReceived(3) && !b.host->WaitReceived(4));
	app->Go();
	listener.join();
}

// What ends a connection: a message that is none, one of a wrong size, one cut off. The next app is taken each time.
void Endings() {
	Bench       b;
	const State state;
	const auto  ends = [&](auto last) {
		auto app = b.Connect();
		int  got = 0;
		auto all = std::async(std::launch::async, [&] { b.host->Listen([&](const State&) { got++; }); });
		CHECK(app->Say(Kind::State, &state, sizeof(state)));
		last(*app);
		CHECK(all.wait_for(std::chrono::seconds(4)) == std::future_status::ready);
		all.get();
		CHECK(got == 1);
		const Vibrate shake;
		CHECK(!b.host->SendVibrate(shake) || !b.host->SendVibrate(shake)); // (hung up)
	};
	ends([](App& app) { app.Go(); });
	ends([&](App& app) { (void)app.Say(Kind::State, &state, sizeof(state) - 4); });
	ends([&](App& app) { (void)app.Say(Kind::Hello, &state, sizeof(Hello)); });
	ends([&](App& app) { (void)app.Say(static_cast<Kind>(99), &state, 8); });
	ends([](App& app) {
		Header huge;
		huge.kind = Kind::State;
		huge.size = 0xffffffffu;
		(void)app.Say(&huge, sizeof(huge));
	});
	ends([&](App& app) { // half a state, and no more
		Header header;
		header.kind = Kind::State;
		header.size = sizeof(state);
		(void)app.Say(&header, sizeof(header));
		(void)app.Say(&state, 100);
	});
}

// Pictures, sound and the menu, whole; and an app that goes in the middle of one.
void Pictures() {
	Bench b;
	auto  app = b.Connect();
	CHECK(b.host->MakeImages(4800, 2040, b.slots));
	std::vector<uint16_t> tables(2 * (2400 + 2040), 7);
	Picture               picture;
	picture.number  = 9;
	picture.columns = 2400;
	picture.rows    = 2040;
	auto sent       = std::async(std::launch::async, [&] { return b.host->Send(1, picture, tables, 1u << 20u) && b.host->SendSound(48000, std::vector<int16_t>(960, 3)); });
	Header                header;
	Picture               got;
	std::vector<uint8_t>  rest;
	CHECK(app->Hears(&header, sizeof(header)) && header.kind == Kind::Picture && header.size == sizeof(Picture) + tables.size() * 2 + (1u << 20u));
	rest.resize(header.size - sizeof(got));
	CHECK(app->Hears(&got, sizeof(got)) && app->Hears(rest.data(), rest.size()) && got.number == 9 && got.width == 4800 && got.height == 2040 && got.columns == 2400);
	CHECK(rest[0] == 7 && rest.back() == 0x5a);
	Sound sound;
	rest.resize(960 * 2);
	CHECK(app->Hears(&header, sizeof(header)) && header.kind == Kind::Sound && header.size == sizeof(sound) + rest.size() && app->Hears(&sound, sizeof(sound)) &&
	      app->Hears(rest.data(), rest.size()) && sound.rate == 48000 && sound.frames == 480);
	CHECK(sent.get());
	Overlay overlay;
	CHECK(!b.host->SendOverlay(overlay, std::vector<uint8_t>(MAX_MESSAGE))); // (larger than a message may be: not sent)
	// It takes no more and goes: the sender is not held for long, and nothing follows half a message.
	auto       half  = std::async(std::launch::async, [&] { return b.host->Send(0, picture, tables, 30u << 20u); });
	const auto since = Clock::now();
	std::this_thread::sleep_for(std::chrono::milliseconds(100));
	CHECK(half.wait_for(std::chrono::milliseconds(0)) == std::future_status::timeout);
	app->Go();
	CHECK(!half.get() && Seconds(since) < 1.5 && !b.host->SendSound(48000, std::vector<int16_t>(2, 0)));
	b.host->Close(b.slots);
}

// PyroWave's device, its coder and the images are there from an app's first picture until it has gone, and again for the next one.
void CodecOnlyForAnApp() {
	Bench      b;
	const auto there = [](int device, int encoder, int images) { return g_devices == device && g_encoders == encoder && g_shared == images && g_images == images && g_memories == images; };
	CHECK(there(0, 0, 0));
	const int made = g_made;
	for (int app = 1; app <= 3; app++) {
		const auto connection = b.Connect();
		CHECK(there(0, 0, 0) && b.host->MakeImages(256, 256, b.slots) && there(1, 1, 3));
		CHECK(b.host->MakeImages(256, 256, b.slots) && b.host->MakeImages(4800, 2040, b.slots) && there(1, 1, 3) && g_made == made + app); // (larger: the same device)
		b.host->Hang();
		b.host->Close(b.slots);
		CHECK(there(0, 0, 0) && b.images[0].image == vk::Image {});
		b.host->Close(b.slots); // (the emulator's end, after the app's)
		CHECK(there(0, 0, 0));
	}
	// A GPU it cannot use: said when a picture is to be coded, and nothing is left behind.
	g_gpu_fits = false;
	CHECK(!b.host->MakeImages(256, 256, b.slots) && there(0, 0, 0));
	g_gpu_fits = true;
	CHECK(b.host->MakeImages(256, 256, b.slots) && there(1, 1, 3));
	b.host->Close(b.slots);
}

// A second app while the first is there waits for its turn, and gets it.
void OneAfterTheOther() {
	Bench       b;
	auto        first = b.Connect("First");
	App         second;
	const auto  hello = Greeting("Second");
	CHECK(second.Say(Kind::Hello, &hello, sizeof(hello)));
	first->Go();
	b.host->Listen([](const State&) {});
	b.host->Hang();
	const auto got = Waiting(*b.host, b.run).get();
	CHECK(got.ok && std::strcmp(got.hello.name, "Second") == 0 && got.seconds < 1.0);
	const Vibrate shake {0.5f, 0.25f};
	CHECK(b.host->SendVibrate(shake));
	Header  header;
	Vibrate felt;
	CHECK(second.Hears(&header, sizeof(header)) && header.kind == Kind::Vibrate && second.Hears(&felt, sizeof(felt)) && felt.right == 0.25f);
}

} // namespace

static void* FakeOpen(const char*, int) {
	return g_library ? &g_library : nullptr;
}
static void* FakeSym(void*, const char* name) {
	const auto is = [name](const char* what) { return std::strcmp(name, what) == 0; };
	const auto as = [](auto* function) { return reinterpret_cast<void*>(function); };
	return is("pyrowave_create_default_device")         ? as(FakeDevice)
	       : is("pyrowave_device_set_queue_type")       ? as(FakeQueue)
	       : is("pyrowave_device_destroy")              ? as(FakeDeviceGone)
	       : is("pyrowave_image_create")                ? as(FakeImage)
	       : is("pyrowave_image_get_image_view")        ? as(FakeView)
	       : is("pyrowave_image_destroy")               ? as(FakeImageGone)
	       : is("pyrowave_encoder_create")              ? as(FakeEncoder)
	       : is("pyrowave_encoder_encode_gpu_scaled")   ? as(FakeEncode)
	       : is("pyrowave_encoder_compute_num_packets") ? as(FakePackets)
	       : is("pyrowave_encoder_packetize")           ? as(FakePacketize)
	       : is("pyrowave_encoder_destroy")             ? as(FakeEncoderGone)
	                                                    : nullptr;
}

int main() {
	FakeGpu();
	Greetings();
	States();
	Endings();
	Pictures();
	CodecOnlyForAnApp();
	OneAfterTheOther();
	std::puts("headset link tests passed");
	return 0;
}
