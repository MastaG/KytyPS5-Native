// One object of a profile's file, and which of its fields somebody asked for. A field that is asked for and does not hold what is meant to be
// there counts as absent, and is noted with those nobody asked for: whoever wrote the file learns what of it has no effect.
#pragma once
#include <cstdint>
#include <initializer_list>
#include <set>
#include <string>
#include <vector>

#include "graphics/picture/facts/codeHash.h"
#include "graphics/picture/facts/json.h"

namespace Picture::Titles {

class Fields {
public:
	// `value`: null when there is none. `without_effect` gets the names, as "taa.jitter.units"; it outlives this object.
	Fields(const Facts::Json* value, std::string name, std::vector<std::string>* without_effect)
	    : object_(value != nullptr && value->is_object() ? value : nullptr), name_(std::move(name)), without_effect_(without_effect) {}
	~Fields() {
		if (object_ == nullptr) return;
		for (const auto& [key, value]: object_->items()) {
			if (asked_.count(key) == 0 && !IsRemark(key)) Note(key.c_str());
		}
	}
	Fields(const Fields&)            = delete;
	Fields& operator=(const Fields&) = delete;

	// Text for people: notes, evidence, what a number means.
	static bool IsRemark(const std::string& key) {
		return key.find("note") != std::string::npos || key.find("evidence") != std::string::npos || key == "meaning";
	}

	[[nodiscard]] bool Present() const { return object_ != nullptr; }
	// Null: absent, or null in the file.
	const Facts::Json* Get(const char* key) {
		asked_.insert(key);
		const auto* value = Facts::JGet(object_, key);
		return value == nullptr || value->is_null() ? nullptr : value;
	}
	Fields In(const char* key) {
		const auto* value = Get(key);
		if (value != nullptr && !value->is_object()) Note(key);
		return Fields(value, name_ + key + ".", without_effect_);
	}
	// Fields that the scripts read, not Kyty.
	void ForScripts(std::initializer_list<const char*> keys) {
		for (const char* key: keys) (void)Get(key);
	}

	// ---- One value: false, and `to` as it was, when it is not there ----
	template <class T>
	bool Number(const char* key, uint64_t least, uint64_t most, T* to, uint64_t multiple_of = 1) {
		const auto* value = Get(key);
		uint64_t    n     = 0;
		if (!Good(key, value, Facts::JU64(value, &n) && n >= least && n <= most && n % multiple_of == 0)) return false;
		*to = static_cast<T>(n);
		return true;
	}
	bool Offset(const char* key, int64_t* to) { // with a sign
		const auto* value = Get(key);
		return Good(key, value, Facts::JI64(value, to));
	}
	bool Pair(const char* key, uint64_t* first, uint64_t* second) {
		const auto* value = Get(key);
		return Good(key, value, Facts::JPair(value, first, second));
	}
	bool Pair(const char* key, float (&to)[2]) {
		const auto* value = Get(key);
		if (!Good(key, value, value != nullptr && value->is_array() && value->size() == 2 && (*value)[0].is_number() && (*value)[1].is_number())) return false;
		to[0] = (*value)[0].get<float>();
		to[1] = (*value)[1].get<float>();
		return true;
	}
	bool Real(const char* key, float* to) {
		const auto* value = Get(key);
		if (!Good(key, value, value != nullptr && value->is_number())) return false;
		*to = value->get<float>();
		return true;
	}
	bool Flag(const char* key, bool* to) {
		const auto* value = Get(key);
		if (!Good(key, value, value != nullptr && value->is_boolean())) return false;
		*to = value->get<bool>();
		return true;
	}
	std::string Text(const char* key) {
		const auto* value = Get(key);
		return Good(key, value, value != nullptr && value->is_string()) ? value->get<std::string>() : std::string();
	}
	// Which of `words` it is; -1: none.
	int Word(const char* key, std::initializer_list<const char*> words) {
		const auto*       value = Get(key);
		const std::string text  = Facts::JStr(value);
		int               i     = 0;
		for (const char* word: words) {
			if (text == word) return i;
			i++;
		}
		(void)Good(key, value, false);
		return -1;
	}
	bool Hash(const char* key, uint64_t* to) {
		const auto* value = Get(key);
		return Good(key, value, Facts::ParseCodeHash(Facts::JStr(value).c_str(), to));
	}
	bool Path(const char* key, Gpu::Path* to) {
		const auto* value = Get(key);
		return Good(key, value, Facts::JPath(value, to));
	}

	// ---- A list: what of it is as it should be, kMost of it at most (some are gone through at every shader the game makes) ----
	static constexpr size_t kMost = 64;
	std::vector<uint64_t> Hashes(const char* key) {
		return List<uint64_t>(key, [](const Facts::Json& e, uint64_t* to) { return Facts::ParseCodeHash(Facts::JStr(&e).c_str(), to); });
	}
	std::vector<Gpu::Path> Paths(const char* key) {
		return List<Gpu::Path>(key, [](const Facts::Json& e, Gpu::Path* to) { return Facts::JPath(&e, to); });
	}
	template <class T>
	std::vector<T> Numbers(const char* key, uint64_t least, uint64_t most) {
		return List<T>(key, [least, most](const Facts::Json& e, T* to) {
			uint64_t n = 0;
			if (!Facts::JU64(&e, &n) || n < least || n > most) return false;
			*to = static_cast<T>(n);
			return true;
		});
	}
	// `read` gets each object of a list as Fields of its own.
	template <class F>
	void Each(const char* key, F read) {
		const auto* list = Get(key);
		if (!Good(key, list, list != nullptr && list->is_array())) return;
		for (const auto& e: First(key, *list)) {
			Fields one(e, name_ + key + ".", without_effect_);
			read(one);
		}
	}
	// It is there and right, but nothing can be done with it.
	void Note(const char* key) { without_effect_->push_back(name_ + key); }

private:
	bool Good(const char* key, const Facts::Json* value, bool good) {
		if (value != nullptr && !good) Note(key);
		return good;
	}
	std::vector<const Facts::Json*> First(const char* key, const Facts::Json& list) {
		std::vector<const Facts::Json*> first;
		for (const auto& e: list) {
			if (first.size() < kMost) first.push_back(&e);
		}
		if (first.size() < list.size()) Note(key);
		return first;
	}
	template <class T, class F>
	std::vector<T> List(const char* key, F read) {
		std::vector<T> out;
		const auto*    list = Get(key);
		if (!Good(key, list, list != nullptr && list->is_array())) return out;
		for (const auto* e: First(key, *list)) {
			T one {};
			if (Good(key, e, read(*e, &one))) out.push_back(std::move(one));
		}
		return out;
	}

	const Facts::Json* const        object_;
	const std::string               name_; // "" or "taa.": what stands before its fields' names
	std::vector<std::string>* const without_effect_;
	std::set<std::string>           asked_;
};

} // namespace Picture::Titles
