// Reading JSON without exceptions, which Kyty is built without: a value that is missing or of another type is a false, or the default.
#pragma once
#include <cstdint>
#include <string>

#include <nlohmann/json.hpp>

#include "graphics/picture/gpu/guestRead.h"

namespace Picture::Facts {

using Json = nlohmann::json;

inline const Json* JGet(const Json* o, const char* key) { // null: `o` is no object, or has no such member
	if (o == nullptr || !o->is_object()) return nullptr;
	const auto it = o->find(key);
	return it == o->end() ? nullptr : &*it;
}
inline bool JU64(const Json* v, uint64_t* out) {
	if (v == nullptr || !v->is_number_integer() || (v->is_number_integer() && !v->is_number_unsigned() && v->get<int64_t>() < 0)) return false;
	*out = v->get<uint64_t>();
	return true;
}
inline bool JI64(const Json* v, int64_t* out) {
	if (v == nullptr || !v->is_number_integer()) return false;
	*out = v->get<int64_t>();
	return true;
}
inline std::string JStr(const Json* v) {
	return v != nullptr && v->is_string() ? v->get<std::string>() : std::string();
}
inline float JFloat(const Json* v, float def) {
	return v != nullptr && v->is_number() ? v->get<float>() : def;
}
inline bool JPair(const Json* v, uint64_t* a, uint64_t* b) {
	return v != nullptr && v->is_array() && v->size() == 2 && JU64(&(*v)[0], a) && JU64(&(*v)[1], b);
}
// [register, offset, ...]; the register alone: the value is in the user data itself.
inline bool JPath(const Json* v, Gpu::Path* out) {
	if (v == nullptr || !v->is_array() || v->size() < 1 || v->size() > 6) return false;
	uint64_t x = 0;
	if (!JU64(&(*v)[0], &x) || x > 30) return false;
	out->ud = static_cast<uint32_t>(x);
	out->offs.clear();
	out->inline_ud = v->size() == 1;
	for (size_t i = 1; i < v->size(); i++) {
		if (!JU64(&(*v)[i], &x) || x > 0x100000) return false;
		out->offs.push_back(static_cast<uint32_t>(x));
	}
	return true;
}

} // namespace Picture::Facts
