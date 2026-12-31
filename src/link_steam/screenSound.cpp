#include "link_steam/screenSound.h"

#include "link_steam/pipewireLibrary.h"

#include <spa/param/audio/format-utils.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <string>
#include <utility>

namespace Libs::LinkSteam {

struct ScreenSound::Inside {
	const PipeWire*                               pw      = nullptr;
	pw_thread_loop*                               loop    = nullptr;
	pw_context*                                   context = nullptr;
	pw_core*                                      core    = nullptr;
	pw_stream*                                    stream  = nullptr;
	spa_hook                                      hook {};
	std::function<void(std::span<const uint8_t>)> send;

	static void OnProcess(void* data) {
		auto&            in     = *static_cast<Inside*>(data);
		pw_buffer* const buffer = in.pw->stream_dequeue_buffer(in.stream);
		if (buffer == nullptr) {
			return;
		}
		const auto& d = buffer->buffer->datas[0];
		if (d.data != nullptr) {
			const uint32_t from = std::min(d.chunk->offset, d.maxsize);
			in.send({static_cast<const uint8_t*>(d.data) + from, std::min(d.chunk->size, d.maxsize - from)});
		}
		(void)in.pw->stream_queue_buffer(in.stream, buffer);
	}
	bool Open();
	void Close();
};

bool ScreenSound::Inside::Open() {
	static const pw_stream_events events = [] {
		pw_stream_events e {};
		e.version = PW_VERSION_STREAM_EVENTS;
		e.process = OnProcess;
		return e;
	}();
	loop    = pw->thread_loop_new("KytyLinkSound", nullptr);
	context = loop != nullptr ? pw->context_new(pw->thread_loop_get_loop(loop), nullptr, 0) : nullptr;
	core    = context != nullptr ? pw->context_connect(context, nullptr, 0) : nullptr;
	stream  = core != nullptr ? pw->stream_new(core, "KytyLink sound", pw->properties_new(PW_KEY_NODE_NAME, "KytyLink sound", PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY, "Capture", PW_KEY_MEDIA_ROLE, "Screen",
	                                                                                 PW_KEY_STREAM_CAPTURE_SINK, "true", nullptr))
	                          : nullptr;
	if (stream == nullptr) {
		return false;
	}
	pw->stream_add_listener(stream, &hook, &events, this);
	std::array<uint8_t, 1024> room {};
	spa_pod_builder           b      = SPA_POD_BUILDER_INIT(room.data(), static_cast<uint32_t>(room.size()));
	const spa_audio_info_raw  stereo = {.format = SPA_AUDIO_FORMAT_S16_LE, .flags = 0, .rate = 48000, .channels = 2, .position = {SPA_AUDIO_CHANNEL_FL, SPA_AUDIO_CHANNEL_FR}};
	const spa_pod*            format = spa_format_audio_raw_build(&b, SPA_PARAM_EnumFormat, &stereo);
	return pw->stream_connect(stream, PW_DIRECTION_INPUT, PW_ID_ANY, static_cast<pw_stream_flags>(PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS), &format, 1) >= 0 && pw->thread_loop_start(loop) == 0;
}

void ScreenSound::Inside::Close() {
	if (loop != nullptr) {
		pw->thread_loop_stop(loop);
	}
	if (stream != nullptr) {
		pw->stream_destroy(stream);
	}
	if (core != nullptr) {
		(void)pw->core_disconnect(core);
	}
	if (context != nullptr) {
		pw->context_destroy(context);
	}
	if (loop != nullptr) {
		pw->thread_loop_destroy(loop);
	}
}

ScreenSound::ScreenSound() = default;

ScreenSound::~ScreenSound() {
	End();
}

bool ScreenSound::Begin(std::function<void(std::span<const uint8_t>)> send) {
	const std::lock_guard lock(m_mutex);
	Drop();
	if (m_over) {
		return false;
	}
	std::string why;
	auto        in = std::make_unique<Inside>();
	in->pw         = PipeWire::Get(why);
	in->send       = [this, send = std::move(send)](std::span<const uint8_t> samples) {
		if (!m_over) {
			send(samples);
		}
	};
	if (in->pw == nullptr) {
		return false;
	}
	if (!in->Open()) {
		in->Close();
		return false;
	}
	m_inside = std::move(in);
	return true;
}

void ScreenSound::End() {
	const std::lock_guard lock(m_mutex);
	Drop();
}

void ScreenSound::EndForGood() {
	m_over = true;
	if (const std::unique_lock lock(m_mutex, std::chrono::milliseconds(200)); lock.owns_lock()) {
		Drop();
	}
}

void ScreenSound::Drop() {
	if (m_inside != nullptr) {
		m_inside->Close();
		m_inside.reset();
	}
}

} // namespace Libs::LinkSteam
