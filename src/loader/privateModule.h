#ifndef EMULATOR_SRC_LOADER_PRIVATEMODULE_H_
#define EMULATOR_SRC_LOADER_PRIVATEMODULE_H_

#include "loader/symbolDatabase.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace Loader {

// A module that Kyty loads for itself, beside a title or without one. RuntimeLinker is the title's loader: it reads a file by its name, ends Kyty when it
// does not like it, and lets every program find every other one's functions. This one takes bytes that are in memory already, gives a reason for each
// failure, and is private both ways: the module is in no list of the title's programs, so nothing of the title's is ever bound to it, and its own imports are
// answered by the caller alone.
//
// It wants the memory of Kyty's guest (Libs::LibKernel::Memory) and nothing else: no title, no RuntimeLinker. A module with thread data, or of the form
// before the PS5's, is refused. The guest's memory budget is not charged: the title is to see the same numbers as without the module.
// What still ends Kyty is a fault of the guest's memory itself: a range that its own lists have lost, or a host that takes memory and does not give it again.
class PrivateModule {
public:
	struct Import {
		std::string code; // of the function's or object's name, as in SymbolDatabase
		SymbolType  type = SymbolType::Unknown;
	};
	// The address for an import; 0: nobody has it, and the module is not loaded.
	using Answer = std::function<uint64_t(const Import&)>;
	struct Loaded {
		std::unique_ptr<PrivateModule> module; // null: `error` says why
		std::string                    error;
		bool                           passing = false; // it was this process's memory, not the file: another time it may load
	};
	// Reads and checks all of it before any memory is taken. None of its code has run afterwards. `name`: of the memory, for a list of the mappings.
	static Loaded Load(std::span<const uint8_t> file, const char* name, const Answer& answer);
	// Gives the memory back. Nothing may run in the module or read it any more, the GPU included.
	~PrivateModule();
	PrivateModule(const PrivateModule&)            = delete;
	PrivateModule& operator=(const PrivateModule&) = delete;

	// Runs its start function, as sceKernelLoadStartModule does without arguments, and hands on what that answers: 0 is good. The caller sees to the stack and
	// to the guest's floating point settings.
	[[nodiscard]] int Start() const;

	[[nodiscard]] uint64_t Function(std::string_view code) const; // that it exports; 0: none
	[[nodiscard]] uint64_t Base() const { return m_base; }
	[[nodiscard]] uint64_t Size() const { return m_size; }
	struct Range {
		uint64_t from, to;
	};
	// All of it that is not code, whole pages: what the GPU may read of it, for its shaders and their tables lie there.
	[[nodiscard]] const std::vector<Range>& Data() const { return m_data; }
	// Whether all pages that these bytes lie in are the module's own data that it may write.
	[[nodiscard]] bool OwnsWritable(uint64_t address, uint64_t size) const;

private:
	PrivateModule() = default;

	uint64_t                                  m_base = 0, m_size = 0, m_start = 0;
	std::vector<Range>                        m_data, m_writable;
	std::unordered_map<std::string, uint64_t> m_functions;
};

} // namespace Loader

#endif /* EMULATOR_SRC_LOADER_PRIVATEMODULE_H_ */
