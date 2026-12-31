#ifndef EMULATOR_SRC_LINK_STEAM_PIPEWIRELIBRARY_H_
#define EMULATOR_SRC_LINK_STEAM_PIPEWIRELIBRARY_H_

#include <pipewire/pipewire.h>

#include <string>

namespace Libs::LinkSteam {

// PipeWire's client library, loaded when it is needed: Kyty is not linked with it, and runs without it. Never unloaded.
struct PipeWire {
#define KYTY_PIPEWIRE(X)                                                                                               \
	X(init) X(context_new) X(context_connect) X(context_destroy) X(core_disconnect) X(properties_new)                  \
	X(proxy_destroy) X(stream_add_listener) X(stream_connect) X(stream_dequeue_buffer) X(stream_destroy)               \
	X(stream_disconnect) X(stream_get_node_id) X(stream_new) X(stream_queue_buffer) X(stream_set_active) X(stream_update_params)             \
	X(thread_loop_destroy) X(thread_loop_get_loop) X(thread_loop_lock) X(thread_loop_new) X(thread_loop_start)         \
	X(thread_loop_stop) X(thread_loop_unlock)
#define X(name) decltype(&::pw_##name) name = nullptr;
	KYTY_PIPEWIRE(X)
#undef X

	// Null: `why` in a word or two. The same one each time.
	static const PipeWire* Get(std::string& why);
};

} // namespace Libs::LinkSteam

#endif // EMULATOR_SRC_LINK_STEAM_PIPEWIRELIBRARY_H_
