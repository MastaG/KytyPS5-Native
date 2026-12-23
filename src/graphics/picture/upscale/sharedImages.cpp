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
	if (defer_) Reap(kImportWaitSec);
	Textures out {};
	for (size_t i = 0; i < out.size(); i++) {
		const Gpu::LinearPlane& p     = layout.plane[i];
		const auto              image = ops_.import(files.file[i].Get(), kBase + i * Gpu::kImportRoom, files.bytes[i], p.format, p.w, p.h);
		if (!image) {
			Discard();
			return std::nullopt;
		}
		handles_.push_back(image->handle);
		out[i] = image->texture;
	}
	output_ = keep_output ? std::move(files.file[Wire::kOutput]) : OwnedFd();
	return out; // (the other files are closed: the mapping holds the memory)
}

void SharedImages::Discard() {
	output_.Reset();
	if (!handles_.empty()) ops_.free(handles_);
	handles_.clear();
}

void SharedImages::Drop() {
	if (!defer_ || handles_.empty()) {
		Discard();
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

// Frees what is left once the GPU is done with it, or it has waited too long. `wait_sec`: waits that long for the GPU, then frees it anyway.
void SharedImages::Reap(double wait_sec) {
	if (!defer_) return;
	const double began = MonoSec();
	for (;;) {
		{
			std::lock_guard lock(left_mutex_);
			if (!left_) return;
			const double now    = MonoSec();
			const bool   passed = Passed(left_->last), forced = now - left_->since > kLongestSec || (wait_sec > 0 && now - began >= wait_sec);
			if (passed || forced) {
				ops_.free(left_->handles);
				LogJson("{\"event\":\"hlx_deferred_free\",\"ms\":%.0f,\"evicted\":%d,%s}", (now - left_->since) * 1e3, passed ? 0 : 1, MarksJson(left_->last).c_str());
				left_.reset();
			}
			if (!left_ || wait_sec <= 0) return;
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(5));
	}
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
