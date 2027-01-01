// What the QSSR library gets for its imports where Kyty's usual functions are missing or would act on the title.
//
// The library was made to run as a part of its game. Beside another one it may not touch what is the title's: its direct memory, the version of the
// graphics library, the log. So these imports have an answer of their own, and an answer that the library is not to need (a mapping, say) is a refusal that is
// noted: whoever called the library asks for the notes afterwards. The functions themselves take no title, no log and no file.
#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "loader/privateModule.h"

namespace Picture::Upscale::Qssr {

struct Protection { // that the library has asked for, and got
	uint64_t offset = 0, size = 0; // in the module
	int      rights = 0;           // as sceKernelMprotect takes them
};
struct ImportNotes {
	std::vector<Protection>  protections;
	std::vector<std::string> trouble; // what was refused, or called although nobody expected that
};

// From here on the answers are for this module. False: they are for another one, which has not been let go. One module at a time: a function that the
// library calls is not told who calls it.
[[nodiscard]] bool AnswerFor(const Loader::PrivateModule& module);
void               AnswerNobody();
// What was noted since the last time. Any thread.
[[nodiscard]] ImportNotes TakeNotes();

// `bytes` of Kyty's own memory for the library's next mapping, which has to be of exactly that size. Any other mapping is refused and noted.
void LendBlock(uint64_t address, uint64_t bytes);
// Nothing is lent any more. False: the library has not taken the block, or not given it back.
[[nodiscard]] bool TakeBlockBack();

// The address of the own answer to a function; 0: there is none, Kyty's usual function is right.
[[nodiscard]] uint64_t OwnAnswer(std::string_view code);
// For a function that nobody has. A tested build is known not to call it, another was seen not to in Kyty's check: it returns 0 and notes the call, after which the module
// makes no more pictures.
[[nodiscard]] uint64_t StandIn();

} // namespace Picture::Upscale::Qssr
