// Another thread that wants an object while the log, or whoever else is told something, still has the thread that works with it.
#pragma once
#include "graphics/picture/base/base.h"

#include <chrono>
#include <functional>
#include <future>
#include <vector>

namespace PictureTests {

class Meanwhile { // one at a time
public:
	explicit Meanwhile(std::function<void()> use): use_(std::move(use)) {
		The() = this;
		Picture::LogSetSink([](const char*) { The()->Use(); });
	}
	~Meanwhile() {
		Picture::LogSetSink(nullptr);
		The() = nullptr;
	}
	void Use() {
		used_++;
		uses_.push_back(std::async(std::launch::async, use_));
		if (uses_.back().wait_for(std::chrono::seconds(2)) != std::future_status::ready) waited_++;
	}
	[[nodiscard]] bool AtOnce(int times) const { return used_ == times && waited_ == 0; }
	static Meanwhile*& The() {
		static Meanwhile* one = nullptr;
		return one;
	}

private:
	std::function<void()>          use_;
	std::vector<std::future<void>> uses_; // (each is waited for when this goes)
	int                            used_ = 0, waited_ = 0;
};

} // namespace PictureTests
