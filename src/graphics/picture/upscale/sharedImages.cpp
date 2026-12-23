#include "graphics/picture/upscale/sharedImages.h"

#if defined(__linux__)
#include <chrono>
#include <thread>

#include "graphics/picture/base/base.h"

namespace Picture::Upscale {
namespace {
// Frame ids as the GPU writes them have 32 bits, and wrap.
bool Later(uint32_t a, uint32_t b) {
	return static_cast<int32_t>(a - b) > 0;
}
} // namespace

std::optional<SharedImages::Textures> SharedImages::Import(ImageFiles&& files, const ImageLayout& layout, bool keep_output) {
	if (kept_ == kMostKept) {
		LogJson("{\"event\":\"error\",\"what\":\"upscaler images\",\"why\":\"too many are kept for the GPU\",\"kept\":%u}", kept_);
		return std::nullopt;
	}
	if (defer_) Reap(kImportWaitSec);
	const uint64_t first = kBase + uint64_t {kept_} * Wire::kRegions * Gpu::kImportRoom;
	Textures       out {};
	for (size_t i = 0; i < out.size(); i++) {
		const Gpu::LinearPlane& p     = layout.plane[i];
		const auto              image = ops_.import(files.file[i].Get(), first + i * Gpu::kImportRoom, files.bytes[i], p.format, p.w, p.h);
		if (!image) {
			FreeNow();
			return std::nullopt;
		}
		handles_.push_back(image->handle);
		out[i] = image->texture;
	}
	output_ = keep_output ? std::move(files.file[Wire::kOutput]) : OwnedFd();
	return out; // (the other files are closed: the mapping holds the memory)
}

void SharedImages::FreeNow() {
	output_.Reset();
	if (!handles_.empty()) ops_.free(handles_);
	handles_.clear();
}

void SharedImages::Drop() {
	if (!defer_ || handles_.empty()) {
		FreeNow();
		return;
	}
	Left set {.handles = std::move(handles_), .since = MonoSec()};
	handles_.clear();
	output_.Reset();
	for (size_t i = 0; i < last_.size(); i++) set.last[i] = last_[i].load();
	if (Passed(set.last)) {
		ops_.free(set.handles);
		LogJson("{\"event\":\"hlx_deferred_free\",\"ms\":0,\"evicted\":0,%s}", MarksJson(set.last).c_str());
		return;
	}
	LogJson("{\"event\":\"hlx_deferred\",\"handles\":%zu,%s}", set.handles.size(), MarksJson(set.last).c_str());
	std::lock_guard lock(left_mutex_);
	left_ = std::move(set);
}

void SharedImages::Keep() {
	output_.Reset();
	if (handles_.empty()) return;
	handles_.clear();
	LogJson("{\"event\":\"hlx_images_kept\",\"kept\":%u}", ++kept_);
}

// Frees what is left once the GPU is done with it, or it has waited too long. `wait_sec`: waits that long for the GPU, then frees it anyway.
void SharedImages::Reap(double wait_sec) {
	if (!defer_) return;
	const double began = MonoSec();
	while (!FreeLeft(wait_sec > 0 && MonoSec() - began >= wait_sec) && wait_sec > 0) std::this_thread::sleep_for(std::chrono::milliseconds(5));
}

// Frees what is left when nobody reads it, or it has waited too long, or anyway. True: nothing is left, and the addresses are free.
bool SharedImages::FreeLeft(bool even_if_read) {
	Left   set;
	double waited = 0;
	bool   passed = false;
	{
		std::lock_guard lock(left_mutex_);
		if (!left_) return true;
		if (left_->handles.empty()) return false; // the other thread is at it
		waited = MonoSec() - left_->since;
		passed = Passed(left_->last);
		if (!passed && !even_if_read && waited <= kLongestSec) return false;
		set.last = left_->last;
		set.handles.swap(left_->handles);
	}
	ops_.free(set.handles);
	LogJson("{\"event\":\"hlx_deferred_free\",\"ms\":%.0f,\"evicted\":%d,%s}", waited * 1e3, passed ? 0 : 1, MarksJson(set.last).c_str());
	std::lock_guard lock(left_mutex_);
	left_.reset();
	return true;
}

uint64_t SharedImages::Mark(Reader reader, uint64_t id) {
	if (!defer_ || id == 0 || !page_.Ready()) return 0;
	const auto     i    = static_cast<uint32_t>(reader);
	const auto     now  = static_cast<uint32_t>(id);
	uint32_t       last = last_[i].load();
	while (Later(now, last) && !last_[i].compare_exchange_weak(last, now)) {}
	return page_.TableVa(Gpu::SetId::RefDone, i);
}

uint32_t SharedImages::Done(size_t reader) const {
	return page_.Ready() ? *page_.Table(Gpu::SetId::RefDone, static_cast<uint32_t>(reader)) : 0u;
}

bool SharedImages::Passed(const Marks& last) const {
	if (!page_.Ready()) return true;
	for (size_t i = 0; i < last.size(); i++) {
		if (last[i] != 0 && Later(last[i], Done(i))) return false;
	}
	return true;
}

std::string SharedImages::MarksJson(const Marks& last) const { // wanted, and reached
	std::string ref, done;
	for (size_t i = 0; i < last.size(); i++) {
		ref += (i != 0 ? "," : "") + std::to_string(last[i]);
		done += (i != 0 ? "," : "") + std::to_string(Done(i));
	}
	return "\"ref\":[" + ref + "],\"done\":[" + done + "]";
}

} // namespace Picture::Upscale

#endif
