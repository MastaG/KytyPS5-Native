#include "loader/addressProbe.h"

#include "loader/runtimeLinker.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

namespace Loader::AddressProbe {

namespace {

constexpr size_t kMaxEntries  = 32;
constexpr size_t kMaxElements = 64;

enum class Type : uint8_t { U8, U16, U32, U64, I32, F32, F64 };

struct Step {
	char     op    = '+'; // '+' offset, '*' dereference
	uint64_t value = 0;
};

struct Address {
	bool              absolute = false;
	uint64_t          start    = 0;
	std::vector<Step> steps;
};

struct Entry {
	std::string          name;
	Address              address;
	Type                 type  = Type::U32;
	size_t               count = 1;
	std::vector<uint8_t> last;
	bool                 seen  = false;
	// KYTY_POKE
	double               at = 0.0;
	std::vector<double>  values;
	bool                 done = false;
};

size_t Size(Type t) {
	switch (t) {
		case Type::U8: return 1;
		case Type::U16: return 2;
		case Type::U32:
		case Type::I32:
		case Type::F32: return 4;
		default: return 8;
	}
}

bool ParseType(const std::string& s, Type* t, size_t* count) {
	const size_t x    = s.find('x');
	const auto   name = s.substr(0, x);
	static const std::pair<const char*, Type> kTypes[] = {{"u8", Type::U8},   {"u16", Type::U16}, {"u32", Type::U32}, {"u64", Type::U64},
	                                                     {"i32", Type::I32}, {"f32", Type::F32}, {"f64", Type::F64}};
	bool found = false;
	for (const auto& [n, v]: kTypes) {
		if (name == n) {
			*t    = v;
			found = true;
		}
	}
	*count = 1;
	if (x != std::string::npos) {
		*count = std::strtoul(s.c_str() + x + 1, nullptr, 10);
	}
	return found && *count >= 1 && *count <= kMaxElements;
}

bool ParseAddress(const std::string& s, Address* a) {
	size_t i = 0;
	if (!s.empty() && s[0] == '@') {
		a->absolute = true;
		i           = 1;
	}
	char* end = nullptr;
	a->start  = std::strtoull(s.c_str() + i, &end, 16);
	if (end == s.c_str() + i) return false;
	for (const char* p = end; *p != '\0';) {
		if (*p == '*') {
			a->steps.push_back({'*', 0});
			p++;
		} else if (*p == '+' || *p == '-') {
			const char     sign = *p;
			const uint64_t v    = std::strtoull(p + 1, &end, 16);
			if (end == p + 1) return false;
			a->steps.push_back({'+', sign == '-' ? ~v + 1 : v});
			p = end;
		} else {
			return false;
		}
	}
	return true;
}

int g_mem = -1;

bool ReadMem(uint64_t va, void* dst, size_t n) {
	return g_mem >= 0 && pread(g_mem, dst, n, static_cast<off_t>(va)) == static_cast<ssize_t>(n);
}

bool WriteMem(uint64_t va, const void* src, size_t n) {
	static const int fd = open("/proc/self/mem", O_RDWR | O_CLOEXEC);
	return fd >= 0 && pwrite(fd, src, n, static_cast<off_t>(va)) == static_cast<ssize_t>(n);
}

bool Resolve(const Address& a, uint64_t base, uint64_t* out) {
	uint64_t va = a.absolute ? a.start : base + a.start;
	for (const auto& s: a.steps) {
		if (s.op == '*') {
			if (!ReadMem(va, &va, 8)) return false;
		} else {
			va += s.value;
		}
	}
	*out = va;
	return true;
}

std::string Format(Type t, const uint8_t* p, size_t count) {
	std::string out;
	char        buf[48];
	for (size_t k = 0; k < count; k++, p += Size(t)) {
		switch (t) {
			case Type::U8: std::snprintf(buf, sizeof(buf), "%u", *p); break;
			case Type::U16: { uint16_t v; std::memcpy(&v, p, 2); std::snprintf(buf, sizeof(buf), "%u", v); break; }
			case Type::U32: { uint32_t v; std::memcpy(&v, p, 4); std::snprintf(buf, sizeof(buf), "%u", v); break; }
			case Type::I32: { int32_t v; std::memcpy(&v, p, 4); std::snprintf(buf, sizeof(buf), "%d", v); break; }
			case Type::U64: { uint64_t v; std::memcpy(&v, p, 8); std::snprintf(buf, sizeof(buf), "0x%llx", static_cast<unsigned long long>(v)); break; }
			case Type::F32: { float v; std::memcpy(&v, p, 4); std::snprintf(buf, sizeof(buf), "%.6g", v); break; }
			case Type::F64: { double v; std::memcpy(&v, p, 8); std::snprintf(buf, sizeof(buf), "%.9g", v); break; }
		}
		out += (k == 0 ? "" : " ");
		out += buf;
	}
	return out;
}

void Encode(Type t, double v, uint8_t* p) {
	switch (t) {
		case Type::U8: *p = static_cast<uint8_t>(v); break;
		case Type::U16: { const auto x = static_cast<uint16_t>(v); std::memcpy(p, &x, 2); break; }
		case Type::U32: { const auto x = static_cast<uint32_t>(v); std::memcpy(p, &x, 4); break; }
		case Type::I32: { const auto x = static_cast<int32_t>(v); std::memcpy(p, &x, 4); break; }
		case Type::U64: { const auto x = static_cast<uint64_t>(v); std::memcpy(p, &x, 8); break; }
		case Type::F32: { const auto x = static_cast<float>(v); std::memcpy(p, &x, 4); break; }
		case Type::F64: std::memcpy(p, &v, 8); break;
	}
}

std::vector<std::string> Split(const char* v, char sep) {
	std::vector<std::string> out;
	std::string              cur;
	for (const char* p = v; *p != '\0'; p++) {
		if (*p == sep) {
			if (!cur.empty()) out.push_back(cur);
			cur.clear();
		} else if (*p != ' ') {
			cur += *p;
		}
	}
	if (!cur.empty()) out.push_back(cur);
	return out;
}

void Log(const char* fmt, const std::string& a, const std::string& b = std::string(), const std::string& c = std::string()) {
	std::printf(fmt, a.c_str(), b.c_str(), c.c_str());
	std::fflush(stdout);
}

} // namespace

void Setup(const Program* program) {
	const char* probe = std::getenv("KYTY_PROBE");
	const char* poke  = std::getenv("KYTY_POKE");
	if ((probe == nullptr || *probe == '\0') && (poke == nullptr || *poke == '\0')) return;
	if (program == nullptr) return;
	std::vector<Entry> reads, writes;
	for (const auto& item: Split(probe != nullptr ? probe : "", ';')) {
		const size_t eq = item.find('='), colon = item.rfind(':');
		Entry        e;
		if (eq == std::string::npos || colon == std::string::npos || colon < eq ||
		    !ParseAddress(item.substr(eq + 1, colon - eq - 1), &e.address) || !ParseType(item.substr(colon + 1), &e.type, &e.count) ||
		    reads.size() >= kMaxEntries) {
			Log("probe: KYTY_PROBE entry \"%s\" not understood, skipped\n", item);
			continue;
		}
		e.name = item.substr(0, eq);
		reads.push_back(std::move(e));
	}
	for (const auto& item: Split(poke != nullptr ? poke : "", ';')) {
		const size_t at = item.find('@'), colon = item.rfind(':'), eq = item.rfind('=');
		Entry        e;
		if (at == std::string::npos || colon == std::string::npos || eq == std::string::npos || !(at < colon && colon < eq) ||
		    !ParseAddress(item.substr(at + 1, colon - at - 1), &e.address) || !ParseType(item.substr(colon + 1, eq - colon - 1), &e.type, &e.count) ||
		    writes.size() >= kMaxEntries) {
			Log("probe: KYTY_POKE entry \"%s\" not understood, skipped\n", item);
			continue;
		}
		e.at = std::strtod(item.c_str(), nullptr);
		for (const auto& v: Split(item.c_str() + eq + 1, ',')) {
			if (e.values.size() < kMaxElements) e.values.push_back(std::strtod(v.c_str(), nullptr));
		}
		if (e.values.empty()) {
			Log("probe: KYTY_POKE entry \"%s\" has no value, skipped\n", item);
			continue;
		}
		e.name = item.substr(at + 1, colon - at - 1);
		writes.push_back(std::move(e));
	}
	if (reads.empty() && writes.empty()) return;
	g_mem = open("/proc/self/mem", O_RDONLY | O_CLOEXEC);
	const char* ms_env = std::getenv("KYTY_PROBE_MS");
	const int   ms     = std::max(100, ms_env != nullptr ? std::atoi(ms_env) : 1000);
	const uint64_t base = program->base_vaddr;
	std::printf("probe: %zu read(s) every %d ms, %zu write(s); executable base 0x%llx\n", reads.size(), ms, writes.size(),
	            static_cast<unsigned long long>(base));
	std::fflush(stdout);
	std::thread([reads = std::move(reads), writes = std::move(writes), base, ms]() mutable {
		const auto start = std::chrono::steady_clock::now();
		std::vector<uint8_t> buf(kMaxElements * 8);
		for (;;) {
			const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
			char         ts[24];
			std::snprintf(ts, sizeof(ts), "%.1f", t);
			for (auto& w: writes) {
				if (w.done || t < w.at) continue;
				w.done      = true;
				uint64_t va = 0;
				const size_t n = Size(w.type) * w.values.size();
				if (!Resolve(w.address, base, &va)) {
					Log("probe: %s write %s: address not readable, nothing written\n", ts, w.name);
					continue;
				}
				std::vector<uint8_t> before(n), data(n), after(n);
				const bool had = ReadMem(va, before.data(), n);
				for (size_t k = 0; k < w.values.size(); k++) Encode(w.type, w.values[k], data.data() + k * Size(w.type));
				const bool ok   = WriteMem(va, data.data(), n);
				const bool back = ReadMem(va, after.data(), n);
				Log("probe: %s write %s: %s\n", ts, w.name,
				    std::string(ok ? "written" : "write failed") + ", was " + (had ? Format(w.type, before.data(), w.values.size()) : "unreadable") +
				        ", reads " + (back ? Format(w.type, after.data(), w.values.size()) : "unreadable"));
			}
			for (auto& r: reads) {
				uint64_t     va = 0;
				const size_t n  = Size(r.type) * r.count;
				const bool   ok = Resolve(r.address, base, &va) && ReadMem(va, buf.data(), n);
				std::vector<uint8_t> now = ok ? std::vector<uint8_t>(buf.begin(), buf.begin() + static_cast<long>(n)) : std::vector<uint8_t>();
				if (r.seen && now == r.last) continue;
				r.seen = true;
				r.last = now;
				Log("probe: %s %s %s\n", ts, r.name, ok ? Format(r.type, now.data(), r.count) : std::string("unreadable"));
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(ms));
		}
	}).detach();
}

} // namespace Loader::AddressProbe
