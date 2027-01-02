#include "graphics/picture/framegen/xefg/winFunctions.h"

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace Picture::FrameGen::Xefg {
namespace {

#define KYTY_WIN __attribute__((ms_abi))

struct Buffer {
	void* const* methods;
	char *       read_first, *write_first;
	char **      read_first_at, **write_first_at;
	char *       read_next, *write_next;
	char **      read_next_at, **write_next_at;
	int32_t      read_left, write_left;
	int32_t *    read_left_at, *write_left_at;
	void*        locale;
};
static_assert(sizeof(Buffer) == 0x68);

struct Ios {
	void* const* methods;
	uint64_t     standard;
	int32_t      state, exceptions, flags;
	int64_t      precision, width;
	void *       names, *calls, *locale;
	Buffer*      buffer;
	void*        tied;
	char         fill;
};
static_assert(sizeof(Ios) == 0x60 && offsetof(Ios, buffer) == 0x48);

struct Stream {
	const int32_t* table;
	[[nodiscard]] Ios& Base() { return *reinterpret_cast<Ios*>(reinterpret_cast<uint8_t*>(this) + table[1]); }
};

constexpr int32_t kEnd = -1, kBad = 4;
constexpr int32_t kHex = 0x800, kScientific = 0x1000, kFixed = 0x2000, kDefaults = 0x201;

enum Virtual : uint8_t { kOverflow = 3, kUnderflow = 6, kUflow = 7, kXsgetn = 8, kXsputn = 9 };

KYTY_WIN uint64_t Nothing() {
	return 0;
}
KYTY_WIN void* Itself(void* o) {
	return o;
}

KYTY_WIN Buffer* MakeBuffer(Buffer* b) {
	b->read_first_at  = &b->read_first;
	b->write_first_at = &b->write_first;
	b->read_next_at   = &b->read_next;
	b->write_next_at  = &b->write_next;
	b->read_left_at   = &b->read_left;
	b->write_left_at  = &b->write_left;
	b->read_first = b->write_first = b->read_next = b->write_next = nullptr;
	b->read_left = b->write_left = 0;
	b->locale                    = nullptr;
	return b;
}
KYTY_WIN char* NextToWrite(Buffer* b) {
	--*b->write_left_at;
	return (*b->write_next_at)++;
}
KYTY_WIN int32_t PutLetter(Buffer* b, char c) {
	if (*b->write_next_at != nullptr && *b->write_left_at > 0) {
		*NextToWrite(b) = c;
		return static_cast<uint8_t>(c);
	}
	return reinterpret_cast<KYTY_WIN int32_t (*)(Buffer*, int32_t)>(b->methods[kOverflow])(b, static_cast<uint8_t>(c));
}
KYTY_WIN int64_t PutLetters(Buffer* b, const char* from, int64_t count) {
	int64_t done = 0;
	while (done < count) {
		const int64_t room = *b->write_next_at != nullptr ? std::min<int64_t>(*b->write_left_at, count - done) : 0;
		if (room > 0) {
			std::memcpy(*b->write_next_at, from + done, static_cast<size_t>(room));
			*b->write_next_at += room;
			*b->write_left_at -= static_cast<int32_t>(room);
			done += room;
		} else {
			if (PutLetter(b, from[done]) == kEnd) break;
			done++;
		}
	}
	return done;
}
KYTY_WIN int64_t PutThrough(Buffer* b, const char* from, int64_t count) {
	return reinterpret_cast<KYTY_WIN int64_t (*)(Buffer*, const char*, int64_t)>(b->methods[kXsputn])(b, from, count);
}
KYTY_WIN int32_t TakeLetter(Buffer* b) {
	if (*b->read_next_at == nullptr || *b->read_left_at <= 0) {
		if (reinterpret_cast<KYTY_WIN int32_t (*)(Buffer*)>(b->methods[kUnderflow])(b) == kEnd) return kEnd;
	}
	--*b->read_left_at;
	return static_cast<uint8_t>(*(*b->read_next_at)++);
}
KYTY_WIN int64_t TakeLetters(Buffer* b, char* to, int64_t count) {
	int64_t done = 0;
	for (; done < count; done++) {
		const int32_t c = reinterpret_cast<KYTY_WIN int32_t (*)(Buffer*)>(b->methods[kUflow])(b);
		if (c == kEnd) break;
		to[done] = static_cast<char>(c);
	}
	return done;
}

KYTY_WIN Ios* MakeIos(Ios* s) {
	return s;
}
void Begin(Ios& s, Buffer* buffer) {
	void* const* const methods = s.methods;
	std::memset(&s, 0, sizeof(s));
	s.methods   = methods;
	s.state     = buffer == nullptr ? kBad : 0;
	s.flags     = kDefaults;
	s.precision = 6;
	s.buffer    = buffer;
	s.fill      = ' ';
}
KYTY_WIN Stream* MakeStream(Stream* s, Buffer* buffer) {
	Begin(s->Base(), buffer);
	return s;
}
KYTY_WIN Stream* MakeOutput(Stream* s, Buffer* buffer, uint8_t) {
	return MakeStream(s, buffer);
}
KYTY_WIN void SetState(Ios* s, int32_t state, uint8_t) {
	s->state |= state;
}

Stream* Put(Stream* s, const char* text, size_t n) {
	Ios& base = s->Base();
	if (base.state != 0 || base.buffer == nullptr) return s;
	for (auto missing = base.width - static_cast<int64_t>(n); missing > 0; missing--) PutLetter(base.buffer, base.fill);
	base.width = 0;
	if (PutThrough(base.buffer, text, static_cast<int64_t>(n)) != static_cast<int64_t>(n)) base.state |= kBad;
	return s;
}
KYTY_WIN Stream* PutInteger(Stream* s, int32_t v) {
	char       text[16];
	const bool hex  = (s->Base().flags & kHex) != 0;
	const auto made = hex ? std::to_chars(text, text + sizeof(text), static_cast<uint32_t>(v), 16) : std::to_chars(text, text + sizeof(text), v);
	return Put(s, text, static_cast<size_t>(made.ptr - text));
}
KYTY_WIN Stream* PutFloat(Stream* s, float v) {
	const Ios&  base = s->Base();
	char        text[128];
	const int   places = static_cast<int>(std::clamp<int64_t>(base.precision, 0, 40)), form = base.flags & (kFixed | kScientific);
	const char* format = form == kFixed ? "%.*f" : form == kScientific ? "%.*e" : "%.*g";
	const int   n      = std::snprintf(text, sizeof(text), format, places, static_cast<double>(v));
	return Put(s, text, static_cast<size_t>(n));
}
KYTY_WIN Stream* PutBy(Stream* s, KYTY_WIN Ios* (*function)(Ios*)) {
	function(&s->Base());
	return s;
}

KYTY_WIN void ApplyPrecision(Ios* s, int64_t v) {
	s->precision = v;
}
struct Manipulator {
	const void* function;
	int64_t     value;
};
KYTY_WIN Manipulator* Precision(Manipulator* out, int64_t v) {
	*out = {reinterpret_cast<const void*>(&ApplyPrecision), v};
	return out;
}

struct Entry {
	std::string_view name;
	const void*      address;
};
#define KYTY_AS(function) reinterpret_cast<const void*>(&function)

const Entry kStreams[] = {
    {"??0?$basic_streambuf@DU?$char_traits@D@std@@@std@@IEAA@XZ", KYTY_AS(MakeBuffer)},
    {"??1?$basic_streambuf@DU?$char_traits@D@std@@@std@@UEAA@XZ", KYTY_AS(Nothing)},
    {"?sputc@?$basic_streambuf@DU?$char_traits@D@std@@@std@@QEAAHD@Z", KYTY_AS(PutLetter)},
    {"?sputn@?$basic_streambuf@DU?$char_traits@D@std@@@std@@QEAA_JPEBD_J@Z", KYTY_AS(PutThrough)},
    {"?_Pninc@?$basic_streambuf@DU?$char_traits@D@std@@@std@@IEAAPEADXZ", KYTY_AS(NextToWrite)},
    {"?_Lock@?$basic_streambuf@DU?$char_traits@D@std@@@std@@UEAAXXZ", KYTY_AS(Nothing)},
    {"?_Unlock@?$basic_streambuf@DU?$char_traits@D@std@@@std@@UEAAXXZ", KYTY_AS(Nothing)},
    {"?imbue@?$basic_streambuf@DU?$char_traits@D@std@@@std@@MEAAXAEBVlocale@2@@Z", KYTY_AS(Nothing)},
    {"?setbuf@?$basic_streambuf@DU?$char_traits@D@std@@@std@@MEAAPEAV12@PEAD_J@Z", KYTY_AS(Itself)},
    {"?showmanyc@?$basic_streambuf@DU?$char_traits@D@std@@@std@@MEAA_JXZ", KYTY_AS(Nothing)},
    {"?sync@?$basic_streambuf@DU?$char_traits@D@std@@@std@@MEAAHXZ", KYTY_AS(Nothing)},
    {"?uflow@?$basic_streambuf@DU?$char_traits@D@std@@@std@@MEAAHXZ", KYTY_AS(TakeLetter)},
    {"?xsgetn@?$basic_streambuf@DU?$char_traits@D@std@@@std@@MEAA_JPEAD_J@Z", KYTY_AS(TakeLetters)},
    {"?xsputn@?$basic_streambuf@DU?$char_traits@D@std@@@std@@MEAA_JPEBD_J@Z", KYTY_AS(PutLetters)},

    {"??0?$basic_ios@DU?$char_traits@D@std@@@std@@IEAA@XZ", KYTY_AS(MakeIos)},
    {"??1?$basic_ios@DU?$char_traits@D@std@@@std@@UEAA@XZ", KYTY_AS(Nothing)},
    {"?setstate@?$basic_ios@DU?$char_traits@D@std@@@std@@QEAAXH_N@Z", KYTY_AS(SetState)},
    {"??0?$basic_iostream@DU?$char_traits@D@std@@@std@@QEAA@PEAV?$basic_streambuf@DU?$char_traits@D@std@@@1@@Z", KYTY_AS(MakeStream)},
    {"??1?$basic_iostream@DU?$char_traits@D@std@@@std@@UEAA@XZ", KYTY_AS(Nothing)},
    {"??0?$basic_ostream@DU?$char_traits@D@std@@@std@@QEAA@PEAV?$basic_streambuf@DU?$char_traits@D@std@@@1@_N@Z", KYTY_AS(MakeOutput)},
    {"??1?$basic_ostream@DU?$char_traits@D@std@@@std@@UEAA@XZ", KYTY_AS(Nothing)},
    {"?_Osfx@?$basic_ostream@DU?$char_traits@D@std@@@std@@QEAAXXZ", KYTY_AS(Nothing)},
    {"?flush@?$basic_ostream@DU?$char_traits@D@std@@@std@@QEAAAEAV12@XZ", KYTY_AS(Itself)},
    {"??6?$basic_ostream@DU?$char_traits@D@std@@@std@@QEAAAEAV01@H@Z", KYTY_AS(PutInteger)},
    {"??6?$basic_ostream@DU?$char_traits@D@std@@@std@@QEAAAEAV01@M@Z", KYTY_AS(PutFloat)},
    {"??6?$basic_ostream@DU?$char_traits@D@std@@@std@@QEAAAEAV01@P6AAEAVios_base@1@AEAV21@@Z@Z", KYTY_AS(PutBy)},
    {"?setprecision@std@@YA?AU?$_Smanip@_J@1@_J@Z", KYTY_AS(Precision)},
    {"?uncaught_exception@std@@YA_NXZ", KYTY_AS(Nothing)},
};

#undef KYTY_AS

} // namespace

const void* FindWinStream(std::string_view name) {
	for (const auto& f: kStreams) {
		if (f.name == name) return f.address;
	}
	return nullptr;
}

} // namespace Picture::FrameGen::Xefg
