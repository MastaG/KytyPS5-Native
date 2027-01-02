#include "loader/stackWalk.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>

#if defined(__linux__)
#include <dlfcn.h>
#include <link.h>
#endif

namespace Loader::StackWalk {
namespace {

constexpr uint64_t STACK_RANGE   = 8u * 1024u * 1024u; // how far apart two frames of one stack may be
constexpr int      SEARCH_WORDS  = 1024;               // how far the stack is searched where nothing else leads on
constexpr int      SAVED_ROWS    = 4;                  // DW_CFA_remember_state within each other
constexpr int      MAX_OPERATIONS = 4096;              // of one function's table entry: a broken one ends

// Bytes of an unwind table, a window at a time.
class Bytes {
public:
	Bytes(ReadMemory read, uint64_t from, uint64_t end): m_read(read), m_at(from), m_end(end) {}

	[[nodiscard]] uint64_t At() const { return m_at; }
	[[nodiscard]] uint64_t End() const { return m_end; }
	[[nodiscard]] bool     Good() const { return m_good; }
	[[nodiscard]] bool     More() const { return m_good && m_at < m_end; }
	void                   EndAt(uint64_t end) { m_end = std::min(m_end, end); }
	void                   Skip(uint64_t size) {
        if (size > m_end - m_at) {
            m_good = false;
        } else {
            m_at += size;
        }
	}

	template <class T>
	T Get() {
		T value {};
		if (!m_good || m_end - m_at < sizeof(T) || !Window(sizeof(T))) {
			m_good = false;
			return value;
		}
		std::memcpy(&value, m_window + (m_at - m_from), sizeof(T));
		m_at += sizeof(T);
		return value;
	}

	uint64_t Unsigned() {
		uint64_t value = 0;
		for (unsigned shift = 0; m_good; shift += 7) {
			const auto byte = Get<uint8_t>();
			if (shift < 64) {
				value |= static_cast<uint64_t>(byte & 0x7fu) << shift;
			}
			if ((byte & 0x80u) == 0) {
				break;
			}
		}
		return value;
	}

	int64_t Signed() {
		uint64_t value = 0;
		unsigned shift = 0;
		uint8_t  byte  = 0;
		do {
			byte = Get<uint8_t>();
			if (shift < 64) {
				value |= static_cast<uint64_t>(byte & 0x7fu) << shift;
			}
			shift += 7;
		} while (m_good && (byte & 0x80u) != 0);
		if (shift < 64 && (byte & 0x40u) != 0) {
			value |= ~uint64_t {0} << shift;
		}
		return static_cast<int64_t>(value);
	}

	// A pointer in one of the encodings of .eh_frame. `data` is what data-relative ones count from.
	uint64_t Pointer(uint8_t encoding, uint64_t data) {
		if (encoding == 0xffu) { // DW_EH_PE_omit
			return 0;
		}
		const uint64_t here  = m_at;
		uint64_t       value = 0;
		switch (encoding & 0x0fu) {
			case 0x00: value = Get<uint64_t>(); break;
			case 0x01: value = Unsigned(); break;
			case 0x02: value = Get<uint16_t>(); break;
			case 0x03: value = Get<uint32_t>(); break;
			case 0x04: value = Get<uint64_t>(); break;
			case 0x09: value = static_cast<uint64_t>(Signed()); break;
			case 0x0a: value = static_cast<uint64_t>(int64_t {Get<int16_t>()}); break;
			case 0x0b: value = static_cast<uint64_t>(int64_t {Get<int32_t>()}); break;
			case 0x0c: value = Get<uint64_t>(); break;
			default: m_good = false; return 0;
		}
		if (value == 0) {
			return 0;
		}
		switch (encoding & 0x70u) {
			case 0x00: break;
			case 0x10: value += here; break;
			case 0x30: value += data; break;
			default: m_good = false; return 0;
		}
		if ((encoding & 0x80u) != 0) {
			uint64_t target = 0;
			if (!m_read(value, &target, sizeof(target))) {
				m_good = false;
				return 0;
			}
			value = target;
		}
		return value;
	}

private:
	bool Window(size_t size) {
		if (m_at >= m_from && m_at + size <= m_from + m_size) {
			return true;
		}
		m_from = m_at;
		m_size = std::min<uint64_t>(sizeof(m_window), m_end - m_at);
		// (the window may reach past the last page that can be read)
		while (m_size >= size && !m_read(m_from, m_window, m_size)) {
			m_size /= 2;
		}
		return m_size >= size;
	}

	ReadMemory m_read;
	uint64_t   m_at;
	uint64_t   m_end;
	uint64_t   m_from         = 0;
	uint64_t   m_size         = 0;
	bool       m_good         = true;
	uint8_t    m_window[128] = {};
};

enum class Rule : uint8_t { Same, Unknown, AtOffset, IsOffset, InRegister, ByFormula }; // (ByFormula: not worked out here)

struct Row {
	uint8_t cfa_register        = RSP;
	bool    cfa_known           = false;
	int64_t cfa_offset          = 0;
	Rule    rule[REGISTERS]     = {};
	int64_t operand[REGISTERS]  = {};
};

struct Entry { // one function's entry with what its common part says
	uint64_t start               = 0;
	uint64_t size                = 0;
	uint64_t code_align          = 1;
	int64_t  data_align          = 1;
	uint8_t  return_register     = RETURN_ADDRESS;
	uint8_t  pointer_encoding    = 0;
	bool     has_augmentation    = false;
	uint64_t common_program      = 0;
	uint64_t common_program_end  = 0;
	uint64_t program             = 0;
	uint64_t program_end         = 0;
};

// The bytes of the record at `at`, behind its length; false for the end mark.
bool OpenRecord(ReadMemory read, uint64_t at, uint64_t* from, uint64_t* end) {
	Bytes    head(read, at, at + 12);
	uint64_t size = head.Get<uint32_t>();
	if (size == 0xffffffffu) {
		size = head.Get<uint64_t>();
	}
	if (!head.Good() || size == 0 || size > 0x1000000u) {
		return false;
	}
	*from = head.At();
	*end  = head.At() + size;
	return true;
}

bool ReadCommon(ReadMemory read, uint64_t at, Entry* entry) {
	uint64_t from = 0;
	uint64_t end  = 0;
	if (!OpenRecord(read, at, &from, &end)) {
		return false;
	}
	Bytes bytes(read, from, end);
	if (bytes.Get<uint32_t>() != 0) { // (only a common part has 0 here)
		return false;
	}
	const auto version = bytes.Get<uint8_t>();
	if (version != 1 && version != 3) {
		return false;
	}
	char text[8] = {};
	for (size_t i = 0;; i++) {
		const auto c = bytes.Get<char>();
		if (c == 0) {
			break;
		}
		if (i + 1 >= sizeof(text)) {
			return false;
		}
		text[i] = c;
	}
	entry->code_align      = bytes.Unsigned();
	entry->data_align      = bytes.Signed();
	entry->return_register = version == 1 ? bytes.Get<uint8_t>() : static_cast<uint8_t>(bytes.Unsigned());
	if (text[0] == 'z') {
		entry->has_augmentation = true;
		const auto     size     = bytes.Unsigned();
		const uint64_t program  = bytes.At() + size;
		for (const char* c = text + 1; *c != 0; c++) {
			if (*c == 'R') {
				entry->pointer_encoding = bytes.Get<uint8_t>();
			} else if (*c == 'P') {
				const auto encoding = bytes.Get<uint8_t>();
				(void)bytes.Pointer(encoding & 0x7fu, 0);
			} else if (*c == 'L') {
				(void)bytes.Get<uint8_t>();
			} else if (*c != 'S' && *c != 'B') {
				break; // (unknown: the size leads past it)
			}
		}
		if (!bytes.Good() || program > end) {
			return false;
		}
		entry->common_program = program;
	} else if (text[0] == 0) {
		entry->common_program = bytes.At();
	} else {
		return false;
	}
	entry->common_program_end = end;
	return bytes.Good() && entry->return_register == RETURN_ADDRESS;
}

// The entry of the function that holds `pc`, by the sorted index.
bool FindEntry(ReadMemory read, const Module& module, uint64_t pc, Entry* entry) {
	if (module.unwind_index == 0) {
		return false;
	}
	const uint64_t index = module.unwind_index;
	const uint64_t limit = module.start + module.size;
	Bytes          head(read, index, limit);
	const auto     version        = head.Get<uint8_t>();
	const auto     frame_encoding = head.Get<uint8_t>();
	const auto     count_encoding = head.Get<uint8_t>();
	const auto     table_encoding = head.Get<uint8_t>();
	(void)head.Pointer(frame_encoding, index);
	const auto count = head.Pointer(count_encoding, index);
	// (every linker writes this one: pairs of 32-bit offsets from the index itself)
	if (!head.Good() || version != 1 || table_encoding != 0x3bu || count == 0 || head.At() >= limit ||
	    count > (limit - head.At()) / 8) {
		return false;
	}
	const uint64_t table = head.At();
	uint64_t       low   = 0;
	uint64_t       high  = count;
	while (low < high) { // the last function that starts at or before pc
		const uint64_t middle = low + (high - low) / 2;
		int32_t        offset = 0;
		if (!read(table + middle * 8, &offset, sizeof(offset))) {
			return false;
		}
		if (index + static_cast<uint64_t>(int64_t {offset}) <= pc) {
			low = middle + 1;
		} else {
			high = middle;
		}
	}
	int32_t offset = 0;
	if (low == 0 || !read(table + (low - 1) * 8 + 4, &offset, sizeof(offset))) {
		return false;
	}
	const uint64_t at   = index + static_cast<uint64_t>(int64_t {offset});
	uint64_t       from = 0;
	uint64_t       end  = 0;
	if (at < module.start || at >= limit || !OpenRecord(read, at, &from, &end)) {
		return false;
	}
	Bytes      bytes(read, from, end);
	const auto back = bytes.Get<uint32_t>();
	if (!bytes.Good() || back == 0 || back > from - module.start || !ReadCommon(read, from - back, entry)) {
		return false;
	}
	entry->start = bytes.Pointer(entry->pointer_encoding, index);
	entry->size  = bytes.Pointer(entry->pointer_encoding & 0x0fu, 0);
	if (entry->has_augmentation) {
		bytes.Skip(bytes.Unsigned());
	}
	entry->program     = bytes.At();
	entry->program_end = end;
	return bytes.Good() && pc >= entry->start && pc - entry->start < entry->size;
}

// Runs one program of a table up to `pc`. False for what is not understood: no row is better than a wrong one.
bool RunProgram(ReadMemory read, const Entry& entry, uint64_t from, uint64_t end, uint64_t pc, const Row* initial, Row* row) {
	Bytes    bytes(read, from, end);
	uint64_t at = entry.start;
	Row      saved[SAVED_ROWS];
	int      depth = 0;
	auto     set   = [row](uint64_t r, Rule rule, int64_t operand) {
        if (r < REGISTERS) { // (the vector registers are of no use here)
            row->rule[r]    = rule;
            row->operand[r] = operand;
        }
	};
	auto restore = [row, initial](uint64_t r) {
		if (r < REGISTERS) {
			row->rule[r]    = initial != nullptr ? initial->rule[r] : Rule::Same;
			row->operand[r] = initial != nullptr ? initial->operand[r] : 0;
		}
	};
	// (unsigned: a damaged table must not overflow)
	auto offset = [&entry](uint64_t n) { return static_cast<int64_t>(n * static_cast<uint64_t>(entry.data_align)); };
	auto scaled = [&entry](int64_t n) { return static_cast<int64_t>(static_cast<uint64_t>(n) * static_cast<uint64_t>(entry.data_align)); };
	for (int n = 0; bytes.More(); n++) {
		if (n >= MAX_OPERATIONS) {
			return false;
		}
		const auto operation = bytes.Get<uint8_t>();
		const auto low       = static_cast<uint8_t>(operation & 0x3fu);
		uint64_t   advance   = 0;
		switch (operation & 0xc0u) {
			case 0x40: advance = low; break;
			case 0x80: set(low, Rule::AtOffset, offset(bytes.Unsigned())); continue;
			case 0xc0: restore(low); continue;
			default:
				switch (operation) {
					case 0x00: continue;
					case 0x01: { // set_loc
						const auto next = bytes.Pointer(entry.pointer_encoding, 0);
						if (next > pc) {
							return bytes.Good();
						}
						at = next;
						continue;
					}
					case 0x02: advance = bytes.Get<uint8_t>(); break;
					case 0x03: advance = bytes.Get<uint16_t>(); break;
					case 0x04: advance = bytes.Get<uint32_t>(); break;
					case 0x05: {
						const auto r = bytes.Unsigned();
						set(r, Rule::AtOffset, offset(bytes.Unsigned()));
						continue;
					}
					case 0x06: restore(bytes.Unsigned()); continue;
					case 0x07: set(bytes.Unsigned(), Rule::Unknown, 0); continue;
					case 0x08: set(bytes.Unsigned(), Rule::Same, 0); continue;
					case 0x09: {
						const auto r = bytes.Unsigned();
						set(r, Rule::InRegister, static_cast<int64_t>(bytes.Unsigned()));
						continue;
					}
					case 0x0a:
						if (depth >= SAVED_ROWS) {
							return false;
						}
						saved[depth++] = *row;
						continue;
					case 0x0b:
						if (depth == 0) {
							return false;
						}
						*row = saved[--depth];
						continue;
					case 0x0c:
					case 0x12: {
						const auto r      = bytes.Unsigned();
						row->cfa_offset   = operation == 0x0c ? static_cast<int64_t>(bytes.Unsigned()) : scaled(bytes.Signed());
						row->cfa_known    = r < REGISTERS;
						row->cfa_register = static_cast<uint8_t>(r);
						continue;
					}
					case 0x0d: {
						const auto r      = bytes.Unsigned();
						row->cfa_known    = row->cfa_known && r < REGISTERS;
						row->cfa_register = static_cast<uint8_t>(r);
						continue;
					}
					case 0x0e: row->cfa_offset = static_cast<int64_t>(bytes.Unsigned()); continue;
					case 0x13: row->cfa_offset = scaled(bytes.Signed()); continue;
					case 0x0f: // the caller's stack pointer by a formula: a later operation may set it plainly
						row->cfa_known = false;
						bytes.Skip(bytes.Unsigned());
						continue;
					case 0x10:
					case 0x16: {
						const auto r = bytes.Unsigned();
						set(r, Rule::ByFormula, 0);
						bytes.Skip(bytes.Unsigned());
						continue;
					}
					case 0x11: {
						const auto r = bytes.Unsigned();
						set(r, Rule::AtOffset, scaled(bytes.Signed()));
						continue;
					}
					case 0x14: {
						const auto r = bytes.Unsigned();
						set(r, Rule::IsOffset, offset(bytes.Unsigned()));
						continue;
					}
					case 0x15: {
						const auto r = bytes.Unsigned();
						set(r, Rule::IsOffset, scaled(bytes.Signed()));
						continue;
					}
					case 0x2e: (void)bytes.Unsigned(); continue;
					default: return false;
				}
		}
		at += advance * entry.code_align;
		if (at > pc) {
			break;
		}
	}
	return bytes.Good();
}

enum class Step : uint8_t { Done, Nowhere, End };

Step ByTable(const Registers& now, uint64_t pc, const Module& module, ReadMemory read, Registers* caller) {
	Entry entry;
	if (!FindEntry(read, module, pc, &entry)) {
		return Step::Nowhere;
	}
	Row initial;
	if (!RunProgram(read, entry, entry.common_program, entry.common_program_end, UINT64_MAX, nullptr, &initial)) {
		return Step::Nowhere;
	}
	Row row = initial;
	if (!RunProgram(read, entry, entry.program, entry.program_end, pc, &initial, &row) || !row.cfa_known ||
	    !now.Knows(static_cast<Register>(row.cfa_register))) {
		return Step::Nowhere;
	}
	if (row.rule[RETURN_ADDRESS] == Rule::Unknown) {
		return Step::End; // (so the outermost function of a thread says it has no caller)
	}
	const uint64_t cfa = now.value[row.cfa_register] + static_cast<uint64_t>(row.cfa_offset);
	*caller            = {};
	for (int i = 0; i < REGISTERS; i++) {
		const auto r = static_cast<Register>(i);
		switch (row.rule[i]) {
			case Rule::Same:
				// What a callee has to keep. The others are whatever it left in them.
				if (now.Knows(r) && (r == RBX || r == RBP || (r >= R12 && r <= R15))) {
					caller->Set(r, now.value[i]);
				}
				break;
			case Rule::AtOffset: {
				uint64_t value = 0;
				if (read(cfa + static_cast<uint64_t>(row.operand[i]), &value, sizeof(value))) {
					caller->Set(r, value);
				}
				break;
			}
			case Rule::IsOffset: caller->Set(r, cfa + static_cast<uint64_t>(row.operand[i])); break;
			case Rule::InRegister:
				if (row.operand[i] >= 0 && row.operand[i] < REGISTERS && now.Knows(static_cast<Register>(row.operand[i]))) {
					caller->Set(r, now.value[row.operand[i]]);
				}
				break;
			case Rule::Unknown:
			case Rule::ByFormula: break;
		}
	}
	if (row.rule[RSP] == Rule::Same) {
		caller->Set(RSP, cfa);
	}
	return row.rule[RETURN_ADDRESS] != Rule::Same && caller->Knows(RETURN_ADDRESS) ? Step::Done : Step::Nowhere;
}

// Whether the instruction before `address` is a call: what a return address on a stack has before it.
bool BehindCall(uint64_t address, ReadMemory read) {
	uint8_t code[7] = {};
	if (address < sizeof(code) || !read(address - sizeof(code), code, sizeof(code))) {
		return false;
	}
	const uint8_t* end = code + sizeof(code);
	if (end[-5] == 0xe8) {
		return true;
	}
	for (int size = 2; size <= 7; size++) { // call through a register or memory: ff /2
		if (end[-size] != 0xff || ((end[1 - size] >> 3) & 7) != 2) {
			continue;
		}
		const int mode   = end[1 - size] >> 6;
		const int base   = end[1 - size] & 7;
		int       length = 2;
		if (mode != 3) {
			length += base == 4 ? 1 : 0;
			length += mode == 1 ? 1 : mode == 2 || base == 5 ? 4 : 0;
			if (mode == 0 && base == 4 && size >= 3 && (end[2 - size] & 7) == 5) {
				length += 4;
			}
		}
		if (length == size) {
			return true;
		}
	}
	return false;
}

bool IsReturnAddress(uint64_t address, FindModule find, ReadMemory read) {
	Module module;
	return find(address, &module) && BehindCall(address, read);
}

bool ByFramePointer(const Registers& now, FindModule find, ReadMemory read, Registers* caller) {
	uint64_t frame[2] = {}; // the caller's frame pointer, the return address
	if (!now.Knows(RBP) || now.value[RBP] < now.value[RSP] || now.value[RBP] - now.value[RSP] > STACK_RANGE ||
	    !read(now.value[RBP], frame, sizeof(frame)) || !IsReturnAddress(frame[1], find, read)) {
		return false;
	}
	*caller = {};
	caller->Set(RBP, frame[0]);
	caller->Set(RSP, now.value[RBP] + sizeof(frame));
	caller->Set(RETURN_ADDRESS, frame[1]);
	return true;
}

bool BySearch(const Registers& now, FindModule find, ReadMemory read, Registers* caller) {
	for (int i = 0; i < SEARCH_WORDS; i++) {
		const uint64_t at    = now.value[RSP] + static_cast<uint64_t>(i) * 8;
		uint64_t       value = 0;
		if (!read(at, &value, sizeof(value))) {
			return false;
		}
		if (IsReturnAddress(value, find, read)) {
			*caller = {};
			if (now.Knows(RBP) && now.value[RBP] > at) { // (still the caller's, if the function in between did not use it)
				caller->Set(RBP, now.value[RBP]);
			}
			caller->Set(RSP, at + 8);
			caller->Set(RETURN_ADDRESS, value);
			return true;
		}
	}
	return false;
}

} // namespace

int Walk(const Registers& at_fault, FindModule find, ReadMemory read, Frame* frames, int capacity) {
	if (frames == nullptr || capacity <= 0) {
		return 0;
	}
	frames[0] = {at_fault.value[RETURN_ADDRESS], Found::Fault, true, at_fault};
	int depth = 1;
	while (depth < capacity) {
		const Frame& now = frames[depth - 1];
		if (!now.registers.Knows(RSP)) {
			break;
		}
		// A return address is the instruction behind the call, which may belong to the next function already.
		const uint64_t pc = now.found == Found::Fault ? now.pc : now.pc - 1;
		const uint64_t sp = now.registers.value[RSP];
		Module         module;
		Module         next;
		Registers      caller;
		auto           leads_on = [&] {
            const uint64_t up = caller.value[RSP];
            return caller.Knows(RSP) && up > sp && up - sp <= STACK_RANGE && find(caller.value[RETURN_ADDRESS], &next);
		};
		const Step step  = find(pc, &module) ? ByTable(now.registers, pc, module, read, &caller) : Step::Nowhere;
		Found      found = Found::Table;
		if (step == Step::End || (step == Step::Done && caller.value[RETURN_ADDRESS] == 0)) {
			break;
		}
		if (step != Step::Done || !leads_on()) {
			uint8_t byte = 0;
			if (now.found == Found::Fault && module.size == 0 && !read(now.pc, &byte, sizeof(byte))) {
				// A call to where nothing is: no instruction ran there, so the return address is still on top.
				uint64_t value = 0;
				if (read(sp, &value, sizeof(value)) && IsReturnAddress(value, find, read)) {
					caller = {};
					for (const Register r: {RBX, RBP, R12, R13, R14, R15}) {
						if (now.registers.Knows(r)) {
							caller.Set(r, now.registers.value[r]);
						}
					}
					caller.Set(RSP, sp + 8);
					caller.Set(RETURN_ADDRESS, value);
					frames[depth++] = {value, Found::Table, true, caller};
					continue;
				}
			}
			found = Found::FramePointer;
			if (!ByFramePointer(now.registers, find, read, &caller) || !leads_on()) {
				found = Found::Guess;
				if (!BySearch(now.registers, find, read, &caller) || !leads_on()) {
					break;
				}
			}
		}
		frames[depth] = {caller.value[RETURN_ADDRESS], found, now.certain && found == Found::Table, caller};
		depth++;
	}
	return depth;
}

namespace Modules {
namespace {
// `start` is 0 while a place is free or being written, so a reader sees a whole entry or none. A place that is emptied and filled
// again while it is read shows in the second look at `start`, save for a module at the same address, which is then the right one.
struct Place {
	std::atomic<bool>     taken {false};
	std::atomic<uint64_t> start {0};
	std::atomic<uint64_t> size {0};
	std::atomic<uint64_t> unwind_index {0};
	char                  name[sizeof(Module::name)] = "";
};
Place g_places[MAX];
} // namespace

void Add(uint64_t start, uint64_t size, uint64_t unwind_index, const char* name) {
	if (start == 0 || size == 0) {
		return;
	}
	for (auto& place: g_places) {
		if (!place.taken.exchange(true)) {
			std::snprintf(place.name, sizeof(place.name), "%s", name != nullptr ? name : "");
			place.size.store(size);
			place.unwind_index.store(unwind_index);
			place.start.store(start);
			return;
		}
	}
}

void Remove(uint64_t start) {
	for (auto& place: g_places) {
		if (start != 0 && place.start.load() == start) {
			place.start.store(0);
			place.taken.store(false);
			return;
		}
	}
}

bool Find(uint64_t address, Module* module) {
	for (const auto& place: g_places) {
		const uint64_t start = place.start.load();
		const uint64_t size  = place.size.load();
		if (start == 0 || address < start || address - start >= size) {
			continue;
		}
		module->start        = start;
		module->size         = size;
		module->unwind_index = place.unwind_index.load();
		std::memcpy(module->name, place.name, sizeof(module->name));
		module->name[sizeof(module->name) - 1] = 0;
		if (place.start.load() == start) {
			return true;
		}
	}
	return false;
}
} // namespace Modules

bool FindHostModule(uint64_t address, Module* module) {
#if defined(__GLIBC__) && __GLIBC_PREREQ(2, 35)
	dl_find_object found {};
	if (_dl_find_object(reinterpret_cast<void*>(address), &found) != 0) {
		return false;
	}
	module->start        = reinterpret_cast<uint64_t>(found.dlfo_map_start);
	module->size         = reinterpret_cast<uint64_t>(found.dlfo_map_end) - module->start;
	module->unwind_index = reinterpret_cast<uint64_t>(found.dlfo_eh_frame);
	const char* path     = found.dlfo_link_map != nullptr ? found.dlfo_link_map->l_name : nullptr;
	const char* slash    = path != nullptr ? std::strrchr(path, '/') : nullptr;
	// (the program itself has no name there)
	std::snprintf(module->name, sizeof(module->name), "%s", slash != nullptr ? slash + 1 : path != nullptr && *path != 0 ? path : "kyty");
	return true;
#else
	(void)address;
	(void)module;
	return false;
#endif
}

} // namespace Loader::StackWalk
