#include "link_steam/capture.h"

#include "link_steam/pipewireLibrary.h"

#include <spa/param/buffers.h>
#include <spa/param/video/format-utils.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>

namespace Libs::LinkSteam {

namespace {

constexpr int      ANSWERS_MS = 2000;    // PipeWire says at once what there is
constexpr uint64_t LOOKS_US   = 20000;   // whether it may go is a matter of time as well
constexpr uint64_t AGREES_US  = 1000000; // and as soon agrees with gamescope on other pictures, when it can

uint64_t NowUs() {
	return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}

std::string_view Word(const spa_dict* words, const char* key) {
	const char* word = words != nullptr ? spa_dict_lookup(words, key) : nullptr;
	return word != nullptr ? word : "";
}

bool ReadFormat(const spa_pod* format, spa_video_info_raw& raw) {
	uint32_t type = 0, sub = 0;
	return format != nullptr && spa_format_parse(format, &type, &sub) >= 0 && type == SPA_MEDIA_TYPE_video && sub == SPA_MEDIA_SUBTYPE_raw && spa_format_video_raw_parse(format, &raw) >= 0;
}

} // namespace

// PipeWire's calls come with its loop's lock held. m_mutex is taken after that lock, never before it.
struct Capture::Inside {
	struct Buffer {
		pw_buffer* buffer = nullptr;
		Picture    picture;
		bool       out = false; // Take has given it to somebody
	};

	const PipeWire* pw      = nullptr;
	pw_thread_loop* loop    = nullptr;
	pw_context*     context = nullptr;
	pw_core*        core    = nullptr;
	pw_registry*    registry = nullptr;
	pw_proxy*       node    = nullptr; // gamescope's
	pw_stream*      stream  = nullptr;
	spa_hook        core_hook {}, registry_hook {}, node_hook {}, stream_hook {};

	mutable std::mutex         mutex; // for all below
	std::condition_variable    news;
	State                      state = State::Off;
	bool                       hdr = false, wanted = false, flows = false, asked = false; // asked: this has begun a stream that may flow
	uint64_t                   paused_at = 0;
	bool                       node_runs = false; // gamescope's, as PipeWire says it: with its answer to a pause this is over
	uint64_t                   node_rested_at = 0;
	int                        pause_asked = -1; // the sync behind the last pause
	bool                       pause_known = false; // it was answered: PipeWire has heard of the pause, and what it says of gamescope's node is not older
	int                        leave_asked = -1; // the sync that decides whether this goes
	bool                       left = false;     // the stream has gone
	std::map<uint32_t, std::pair<uint32_t, uint32_t>> links; // all that there are, from node to node
	uint32_t                   own_id = SPA_ID_INVALID; // our stream's node
	uint64_t                   withdrawn_at = 0; // the format that was agreed on, and there is no other yet; 0: there is one, or was none
	int                        done = -1; // the last answer to a sync
	std::optional<uint64_t>    serial; // gamescope's node, the oldest there is: one that a game brings along is younger
	uint32_t                   id = SPA_ID_INVALID;
	uint32_t                   count = 0; // of buffers
	std::map<uint32_t, Buffer> buffers;
	std::optional<uint32_t>    newest;
	std::vector<uint32_t>      gone;
	spa_video_info_raw         format {};
	spa_rectangle              size {}; // of the screen

	bool Answered(int sequence) { // with the loop's lock not held
		std::unique_lock lock(mutex);
		return news.wait_for(lock, std::chrono::milliseconds(ANSWERS_MS), [&] { return done == sequence || state == State::Lost; }) && state != State::Lost;
	}
	void Is(State now) {
		{
			const std::lock_guard lock(mutex);
			if (state == State::Off || state == State::Lost) {
				return;
			}
			state = now;
		}
		news.notify_all();
	}

	// The core
	static void OnDone(void* data, uint32_t, int sequence) {
		auto& in     = *static_cast<Inside*>(data);
		bool  leaves = false;
		{
			const std::lock_guard lock(in.mutex);
			in.done = sequence;
			in.pause_known |= sequence == in.pause_asked;
			if (sequence == in.leave_asked) {
				in.leave_asked = -1;
				leaves         = in.MayGo();
			}
		}
		if (leaves) {
			in.Leave();
		}
		in.news.notify_all();
	}
	static void OnError(void* data, uint32_t id, int, int error, const char* text) {
		if (id != PW_ID_CORE) {
			return;
		}
		std::fprintf(stderr, "KytyLink: PipeWire: %s (%d)\n", text != nullptr ? text : "", error);
		// PipeWire's library says it in these words when it has given the connection up, whatever the error was, and it has closed it by then (on_remote_data, module-protocol-native.c). PipeWire takes this
		// node and its links away with it: there is nothing left that going could do to gamescope, and nobody who would ever answer. All else is said by PipeWire itself, which goes on, and gamescope as well:
		// then this begins anew, and goes by the usual way before, or not at all.
		const bool closed = error == -EPIPE || (text != nullptr && std::strcmp(text, "connection error") == 0);
		static_cast<Inside*>(data)->Is(closed ? State::Lost : State::Changed);
	}

	// What there is
	static void OnGlobal(void* data, uint32_t id, uint32_t, const char* type, uint32_t, const spa_dict* words) {
		auto& in = *static_cast<Inside*>(data);
		if (std::strcmp(type, PW_TYPE_INTERFACE_Link) == 0) {
			const auto node = [words](const char* key) {
				const auto text = Word(words, key);
				uint32_t   id   = SPA_ID_INVALID;
				(void)std::from_chars(text.data(), text.data() + text.size(), id);
				return id;
			};
			const std::lock_guard lock(in.mutex);
			in.links[id] = {node(PW_KEY_LINK_OUTPUT_NODE), node(PW_KEY_LINK_INPUT_NODE)};
			return;
		}
		if (std::strcmp(type, PW_TYPE_INTERFACE_Node) != 0 || Word(words, PW_KEY_NODE_NAME) != "gamescope" || Word(words, PW_KEY_MEDIA_CLASS) != "Video/Source") {
			return;
		}
		const auto            text  = Word(words, PW_KEY_OBJECT_SERIAL);
		uint64_t              found = 0;
		const std::lock_guard lock(in.mutex);
		if (std::from_chars(text.data(), text.data() + text.size(), found).ec == std::errc {} && in.stream == nullptr && (!in.serial || found < *in.serial)) {
			in.serial = found;
			in.id     = id;
		}
	}
	static void OnGlobalGone(void* data, uint32_t id) {
		auto& in   = *static_cast<Inside*>(data);
		bool  ours = false;
		{
			const std::lock_guard lock(in.mutex);
			ours = id == in.id;
			in.links.erase(id);
		}
		if (ours) {
			in.Is(State::Lost);
		}
	}
	static void OnNodeInfo(void* data, const pw_node_info* info) {
		auto& in = *static_cast<Inside*>(data);
		if ((info->change_mask & PW_NODE_CHANGE_MASK_STATE) == 0) {
			return;
		}
		{
			const std::lock_guard lock(in.mutex);
			// Also when it was never said to run: a pause that comes before the start is through is all that is said of the two, and only once gamescope has answered it.
			if (const bool runs = info->state == PW_NODE_STATE_RUNNING; !runs && (std::exchange(in.node_runs, runs) || info->state == PW_NODE_STATE_IDLE)) {
				in.node_rested_at = NowUs();
			} else {
				in.node_runs = runs;
			}
		}
		in.news.notify_all();
	}
	static void OnNodeParam(void* data, int, uint32_t id, uint32_t, uint32_t, const spa_pod* param) {
		spa_video_info_raw raw {};
		if (id == SPA_PARAM_EnumFormat && ReadFormat(param, raw)) {
			auto&                 in = *static_cast<Inside*>(data);
			const std::lock_guard lock(in.mutex);
			in.hdr  = in.hdr || (raw.format == SPA_VIDEO_FORMAT_xBGR_210LE && raw.transfer_function == SPA_VIDEO_TRANSFER_SMPTE2084);
			in.size = raw.size.width != 0 ? raw.size : in.size;
		}
	}

	// The stream
	static void OnState(void* data, pw_stream_state, pw_stream_state now, const char*) {
		auto& in = *static_cast<Inside*>(data);
		if (now == PW_STREAM_STATE_ERROR) {
			in.Is(State::Changed); // (that gamescope has gone is said by the registry, and Lost stays)
		}
		{
			const std::lock_guard lock(in.mutex);
			if (const uint32_t own = in.pw->stream_get_node_id(in.stream); own != SPA_ID_INVALID) {
				in.own_id = own;
			}
			if (const bool flows = now == PW_STREAM_STATE_STREAMING; std::exchange(in.flows, flows) && !flows) {
				in.paused_at = NowUs();
			}
		}
		in.news.notify_all();
	}
	static void OnParam(void* data, uint32_t id, const spa_pod* param) {
		auto& in = *static_cast<Inside*>(data);
		if (id != SPA_PARAM_Format) {
			return;
		}
		{
			const std::lock_guard lock(in.mutex);
			in.withdrawn_at = param != nullptr ? 0 : in.withdrawn_at != 0 ? in.withdrawn_at : NowUs(); // (said once more by each try that comes to nothing: the first one counts)
			if (param == nullptr) {
				return;
			}
			(void)spa_format_video_raw_parse(param, &in.format);
		}
		std::array<uint8_t, 512> room {};
		spa_pod_builder          b = SPA_POD_BUILDER_INIT(room.data(), static_cast<uint32_t>(room.size()));
		const auto*              buffers =
		    static_cast<const spa_pod*>(spa_pod_builder_add_object(&b, SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers, SPA_PARAM_BUFFERS_buffers, SPA_POD_CHOICE_RANGE_Int(4, 3, 8),
		                                                           SPA_PARAM_BUFFERS_dataType, SPA_POD_CHOICE_FLAGS_Int(1 << SPA_DATA_DmaBuf)));
		(void)in.pw->stream_update_params(in.stream, &buffers, 1);
	}
	static void OnBuffer(void* data, pw_buffer* buffer) {
		auto&                 in = *static_cast<Inside*>(data);
		const auto&           d  = buffer->buffer->datas[0];
		const std::lock_guard lock(in.mutex);
		const uint32_t        number = ++in.count;
		in.buffers[number] = {.buffer = buffer, .picture = {.buffer = number, .fd = static_cast<int>(d.fd), .bytes = d.maxsize}};
		buffer->user_data  = reinterpret_cast<void*>(static_cast<uintptr_t>(number));
	}
	static void OnBufferGone(void* data, pw_buffer* buffer) {
		auto&      in     = *static_cast<Inside*>(data);
		const auto number = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(buffer->user_data));
		{
			const std::lock_guard lock(in.mutex);
			in.buffers.erase(number);
			in.gone.push_back(number);
			if (in.newest == number) {
				in.newest.reset();
			}
		}
		in.news.notify_all();
	}
	static void OnProcess(void* data) {
		auto&      in  = *static_cast<Inside*>(data);
		const auto now = NowUs();
		while (pw_buffer* buffer = in.pw->stream_dequeue_buffer(in.stream)) {
			const auto&      d      = buffer->buffer->datas[0];
			const auto       number = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(buffer->user_data));
			const std::lock_guard lock(in.mutex);
			const auto       at   = in.buffers.find(number);
			const bool       good = at != in.buffers.end() && in.wanted && d.type == SPA_DATA_DmaBuf && d.chunk->stride > 0 && (d.chunk->flags & SPA_CHUNK_FLAG_CORRUPTED) == 0;
			if (!good) {
				(void)in.pw->stream_queue_buffer(in.stream, buffer);
				continue;
			}
			if (in.newest) {
				(void)in.pw->stream_queue_buffer(in.stream, in.buffers[*in.newest].buffer);
			}
			auto& p   = at->second.picture;
			p.width   = in.format.size.width;
			p.height  = in.format.size.height;
			p.stride  = static_cast<uint32_t>(d.chunk->stride);
			p.offset  = d.chunk->offset;
			p.hdr     = in.format.format == SPA_VIDEO_FORMAT_xBGR_210LE;
			p.at_us   = now;
			in.newest = number;
		}
		in.news.notify_all();
	}

	int Sync() { return pw_core_sync(core, PW_ID_CORE, 0); }
	bool Find(std::string& why);
	bool Connect();
	// With the mutex. Somebody else takes gamescope's pictures, too.
	[[nodiscard]] bool HasCompany() const {
		return own_id != SPA_ID_INVALID && std::ranges::any_of(links, [this](const auto& link) { return link.second.first == id && link.second.second != own_id; });
	}
	// With the mutex. It can go, and gamescope loses nothing that it is at.
	[[nodiscard]] bool MayGo() const {
		if (state == State::Lost || !asked) {
			return true;
		}
		if (wanted || flows || !pause_known) {
			return false;
		}
		if (HasCompany()) {
			return NowUs() >= paused_at + RESTS_US;
		}
		// A start that gamescope has not heard of yet is not waited for, and cannot be: PipeWire says nothing after one that comes to nothing (no link is ready yet, or the node runs already), so that whoever waited for
		// its word could wait for ever. It need not be: gamescope drives its own graph, and such a node is told to start in the same moment as PipeWire says that it runs (node_update_state, impl-node.c), which
		// is heard before the answer to the pause. Without that word gamescope has not been told to draw, and may lose its buffers.
		return !node_runs && NowUs() >= std::max(paused_at, node_rested_at) + (buffers.empty() ? RESTS_US : CLOSES_US);
	}
	// A question that did not get out (no memory for it) is asked again: without an answer this could never go.
	void AskAgain() {
		pw->thread_loop_lock(loop);
		{
			const std::lock_guard lock(mutex);
			if (asked && !wanted && !pause_known && pause_asked < 0) {
				pause_asked = Sync();
			}
		}
		pw->thread_loop_unlock(loop);
	}
	bool Rest(uint64_t wait_us) {
		for (const uint64_t began = NowUs(); true;) {
			AskAgain();
			std::unique_lock lock(mutex);
			if (MayGo()) {
				return true;
			}
			if (NowUs() - began >= wait_us) {
				return false;
			}
			(void)news.wait_for(lock, std::chrono::microseconds(LOOKS_US));
		}
	}
	// With the loop's lock.
	void Leave() {
		if (stream != nullptr && !std::exchange(left, true)) {
			(void)pw->stream_disconnect(stream);
		}
	}
	// One step on the way out. True: it has gone, or there is nobody to go from.
	//
	// Who else takes gamescope's pictures is known here only as PipeWire has said it last, and he may have gone since: then this one is the last, and its going takes the buffers. So PipeWire is asked once more, and
	// what is decided by its answer is done in the same moment, with the loop's lock held all the time.
	// **What is left**: he can still go between that answer and PipeWire's hearing that this one goes. That is as long as the answer and the order are on their way: mostly less than a millisecond, but there is no
	// bound to it on a machine where this thread or PipeWire has to wait for its turn. PipeWire has no order "go if somebody else stays".
	bool Goes() {
		AskAgain();
		pw->thread_loop_lock(loop);
		bool gone = false, asks = false;
		{
			const std::lock_guard lock(mutex);
			gone = left || state == State::Lost || !asked;
			asks = !gone && leave_asked == -1 && MayGo();
		}
		if (asks) {
			const int             sequence = Sync();
			const std::lock_guard lock(mutex);
			leave_asked = std::max(sequence, -1); // (it did not get out: the next step asks again)
		}
		pw->thread_loop_unlock(loop);
		return gone;
	}
	void Want(bool pictures);
	bool Go(uint64_t wait_us) {
		for (const uint64_t began = NowUs(); !Goes();) {
			if (NowUs() - began >= wait_us) {
				return false;
			}
			std::unique_lock lock(mutex);
			(void)news.wait_for(lock, std::chrono::microseconds(LOOKS_US));
		}
		return true;
	}
	void Close();
};

bool Capture::Inside::Find(std::string& why) {
	static constexpr pw_core_events core_events {.version = PW_VERSION_CORE_EVENTS, .done = OnDone, .error = OnError};
	static constexpr pw_registry_events registry_events {.version = PW_VERSION_REGISTRY_EVENTS, .global = OnGlobal, .global_remove = OnGlobalGone};
	static constexpr pw_node_events     node_events {.version = PW_VERSION_NODE_EVENTS, .info = OnNodeInfo, .param = OnNodeParam};
	loop    = pw->thread_loop_new("KytyLinkSteam", nullptr);
	context = loop != nullptr ? pw->context_new(pw->thread_loop_get_loop(loop), nullptr, 0) : nullptr;
	core    = context != nullptr ? pw->context_connect(context, nullptr, 0) : nullptr;
	if (core == nullptr) {
		why = "No PipeWire";
		return false;
	}
	pw_core_add_listener(core, &core_hook, &core_events, this);
	registry = pw_core_get_registry(core, PW_VERSION_REGISTRY, 0);
	pw_registry_add_listener(registry, &registry_hook, &registry_events, this);
	const int listed = Sync();
	if (pw->thread_loop_start(loop) != 0 || !Answered(listed)) {
		why = "No PipeWire";
		return false;
	}
	pw->thread_loop_lock(loop);
	int formats = -1;
	if (serial) {
		node = static_cast<pw_proxy*>(pw_registry_bind(registry, id, PW_TYPE_INTERFACE_Node, PW_VERSION_NODE, 0));
		if (node != nullptr) {
			pw_node_add_listener(reinterpret_cast<pw_node*>(node), &node_hook, &node_events, this);
			(void)pw_node_enum_params(reinterpret_cast<pw_node*>(node), 0, SPA_PARAM_EnumFormat, 0, UINT32_MAX, nullptr);
			formats = Sync();
		}
	}
	pw->thread_loop_unlock(loop);
	const bool said = formats != -1 && Answered(formats);
	why = "No screen";
	const std::lock_guard lock(mutex);
	return said && size.width != 0 && size.height != 0;
}

// With the loop's lock. Paused: nothing flows before Want.
bool Capture::Inside::Connect() {
	static const pw_stream_events events = [] {
		pw_stream_events e {};
		e.version       = PW_VERSION_STREAM_EVENTS;
		e.state_changed = OnState;
		e.param_changed = OnParam;
		e.add_buffer    = OnBuffer;
		e.remove_buffer = OnBufferGone;
		e.process       = OnProcess;
		return e;
	}();
	const auto target = std::to_string(*serial);
	// (this node and no other: without it a session program would give us the next best camera)
	pw_stream* made = pw->stream_new(core, "KytyLink", pw->properties_new(PW_KEY_NODE_NAME, "KytyLink", PW_KEY_MEDIA_TYPE, "Video", PW_KEY_MEDIA_CATEGORY, "Capture", PW_KEY_MEDIA_ROLE, "Screen", PW_KEY_TARGET_OBJECT, target.c_str(),
	                                                                     PW_KEY_NODE_DONT_RECONNECT, "true", "node.dont-fallback", "true", "node.dont-move", "true", nullptr));
	if (made == nullptr) {
		return false;
	}
	{
		const std::lock_guard lock(mutex);
		stream = made;
	}
	pw->stream_add_listener(stream, &stream_hook, &events, this);
	std::array<uint8_t, 1024> room {};
	spa_pod_builder           b = SPA_POD_BUILDER_INIT(room.data(), static_cast<uint32_t>(room.size()));
	spa_pod_frame             frame {};
	const spa_rectangle       usual {1920, 1080}, least {1, 1}, most {16384, 16384};
	const spa_fraction        still {0, 1}, fast {1000, 1};
	spa_pod_builder_push_object(&b, &frame, SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat);
	spa_pod_builder_add(&b, SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_video), SPA_FORMAT_mediaSubtype, SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw), SPA_FORMAT_VIDEO_format,
	                    SPA_POD_Id(hdr ? SPA_VIDEO_FORMAT_xBGR_210LE : SPA_VIDEO_FORMAT_BGRx), SPA_FORMAT_VIDEO_size, SPA_POD_CHOICE_RANGE_Rectangle(&usual, &least, &most),
	                    SPA_FORMAT_VIDEO_framerate, SPA_POD_CHOICE_RANGE_Fraction(&still, &still, &fast), 0);
	spa_pod_builder_prop(&b, SPA_FORMAT_VIDEO_modifier, SPA_POD_PROP_FLAG_MANDATORY);
	spa_pod_builder_long(&b, 0); // linear
	const auto* format = static_cast<const spa_pod*>(spa_pod_builder_pop(&b, &frame));
	return pw->stream_connect(stream, PW_DIRECTION_INPUT, PW_ID_ANY, static_cast<pw_stream_flags>(PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_INACTIVE), &format, 1) >= 0;
}

// Once it may go.
void Capture::Inside::Close() {
	if (stream != nullptr) {
		pw->thread_loop_lock(loop);
		Leave();
		pw->stream_destroy(stream);
		pw->thread_loop_unlock(loop);
	}
	if (loop != nullptr) {
		pw->thread_loop_stop(loop);
	}
	if (node != nullptr) {
		spa_hook_remove(&node_hook);
		pw->proxy_destroy(node);
	}
	if (registry != nullptr) {
		spa_hook_remove(&registry_hook);
		pw->proxy_destroy(reinterpret_cast<pw_proxy*>(registry));
	}
	if (core != nullptr) {
		spa_hook_remove(&core_hook);
		(void)pw->core_disconnect(core);
	}
	if (context != nullptr) {
		pw->context_destroy(context);
	}
	if (loop != nullptr) {
		pw->thread_loop_destroy(loop);
	}
}

Capture::Capture() = default;

Capture::~Capture() {
	End();
}

bool Capture::Ask(Screen& screen, std::string& why) {
	Inside in;
	in.pw = PipeWire::Get(why);
	if (in.pw == nullptr) {
		return false;
	}
	in.state        = State::There;
	const bool good = in.Find(why);
	in.Close();
	screen = {.width = in.size.width, .height = in.size.height, .hdr = in.hdr};
	return good;
}

bool Capture::Begin(std::string& why) {
	End();
	auto in = std::make_shared<Inside>();
	in->pw  = PipeWire::Get(why);
	if (in->pw == nullptr) {
		return false;
	}
	in->state = State::There;
	bool good = in->Find(why);
	if (good) {
		in->pw->thread_loop_lock(in->loop);
		good = in->Connect();
		in->pw->thread_loop_unlock(in->loop);
	}
	if (!good) {
		in->Close();
		return false;
	}
	const std::lock_guard lock(m_mutex);
	m_inside = std::move(in);
	return true;
}

void Capture::End() {
	if (m_inside == nullptr) {
		return;
	}
	Want(false);
	if (!m_inside->Go(2 * CLOSES_US)) {
		std::fprintf(stderr, "KytyLink: gamescope does not come to rest: the capture is kept until it does\n");
		(void)m_inside->Go(UINT64_MAX);
	}
	const std::lock_guard lock(m_mutex);
	m_inside->Close();
	m_inside.reset();
}

void Capture::Leave() {
	std::shared_ptr<Inside> in;
	{
		const std::lock_guard lock(m_mutex);
		m_leaves = true;
		in       = m_inside;
		if (in != nullptr) {
			in->Want(false);
		}
	}
	while (in != nullptr) {
		{
			const std::lock_guard lock(m_mutex);
			if (m_inside != in || in->Goes()) { // (another one: the other thread gets on, and has gone from this one)
				return;
			}
		}
		std::this_thread::sleep_for(std::chrono::microseconds(LOOKS_US));
	}
}

bool Capture::Rest(uint64_t wait_us) {
	Want(false);
	return m_inside == nullptr || m_inside->Rest(wait_us);
}

void Capture::Want(bool pictures) {
	const std::lock_guard lock(m_mutex);
	if (m_inside != nullptr && !(pictures && m_leaves)) {
		m_inside->Want(pictures);
	}
}

void Capture::Inside::Want(bool pictures) {
	auto& in = *this;
	in.pw->thread_loop_lock(in.loop);
	std::optional<uint32_t> unseen;
	bool                    another = false;
	{
		const std::lock_guard lock(in.mutex);
		another = std::exchange(in.wanted, pictures) != pictures;
		if (another && in.withdrawn_at != 0) {
			in.withdrawn_at = NowUs(); // a node that slept agrees anew
		}
		in.asked |= pictures;
		if (another && !pictures) {
			in.paused_at = NowUs(); // (and once more when it is so: nothing may have flowed yet)
		}
		if (!pictures) {
			unseen = std::exchange(in.newest, std::nullopt); // it is old by the time that pictures are wanted again
		}
	}
	if (unseen) {
		(void)in.pw->stream_queue_buffer(in.stream, in.buffers[*unseen].buffer);
	}
	if (another) {
		(void)in.pw->stream_set_active(in.stream, pictures);
		const int             asked = in.Sync();
		const std::lock_guard lock(in.mutex);
		in.pause_asked = asked;
		in.pause_known = false;
	}
	in.pw->thread_loop_unlock(in.loop);
}

bool Capture::Take(Picture& picture, int wait_ms) {
	if (m_inside == nullptr) {
		return false;
	}
	auto&            in = *m_inside;
	std::unique_lock lock(in.mutex);
	if (!in.news.wait_for(lock, std::chrono::milliseconds(wait_ms), [&in] { return in.newest.has_value() || in.state != State::There; }) || !in.newest) {
		return false;
	}
	auto& buffer = in.buffers[*std::exchange(in.newest, std::nullopt)];
	buffer.out   = true;
	picture      = buffer.picture;
	return true;
}

void Capture::GiveBack(uint32_t number) {
	if (m_inside == nullptr) {
		return;
	}
	auto& in = *m_inside;
	in.pw->thread_loop_lock(in.loop);
	pw_buffer* buffer = nullptr;
	{
		const std::lock_guard lock(in.mutex);
		if (const auto at = in.buffers.find(number); at != in.buffers.end() && std::exchange(at->second.out, false)) {
			buffer = at->second.buffer;
		}
	}
	if (buffer != nullptr) {
		(void)in.pw->stream_queue_buffer(in.stream, buffer);
	}
	in.pw->thread_loop_unlock(in.loop);
}

std::vector<uint32_t> Capture::Gone() {
	if (m_inside == nullptr) {
		return {};
	}
	const std::lock_guard lock(m_inside->mutex);
	return std::exchange(m_inside->gone, {});
}

Capture::State Capture::Now() const {
	if (m_inside == nullptr) {
		return State::Off;
	}
	const auto&           in = *m_inside;
	const std::lock_guard lock(in.mutex);
	// (gamescope offers others, and nobody calls that an error: pictures only stay away)
	const bool parted = in.state == State::There && in.wanted && in.withdrawn_at != 0 && NowUs() > in.withdrawn_at + AGREES_US;
	return parted ? State::Changed : in.state;
}

bool Capture::IsHdr() const {
	if (m_inside == nullptr) {
		return false;
	}
	const std::lock_guard lock(m_inside->mutex);
	return m_inside->hdr;
}

uint32_t Capture::Width() const {
	if (m_inside == nullptr) {
		return 0;
	}
	const std::lock_guard lock(m_inside->mutex);
	return m_inside->size.width;
}

uint32_t Capture::Height() const {
	if (m_inside == nullptr) {
		return 0;
	}
	const std::lock_guard lock(m_inside->mutex);
	return m_inside->size.height;
}

} // namespace Libs::LinkSteam
