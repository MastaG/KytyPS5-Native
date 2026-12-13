#ifndef KYTY_LOADER_ADDRESS_PROBE_H_
#define KYTY_LOADER_ADDRESS_PROBE_H_

// Diagnosis only, off unless set: reads (KYTY_PROBE) and timed writes (KYTY_POKE) of the title's memory, to find how a
// game sets its render resolution and to try a value before a feature is written for it. Nothing changes without them.
//
// KYTY_PROBE="<name>=<address>:<type>[x<count>];..."  read every KYTY_PROBE_MS (default 1000, at least 100) ms; a line
//   "probe: <seconds> <name> <values>" on stdout (the game's log) the first time and whenever the values change.
// KYTY_POKE="<seconds>@<address>:<type>=<value>[,<value>...];..."  written once, <seconds> after the executable loaded;
//   the values go to consecutive elements; logged with what was there before and what reads back.
// <address>: hex, relative to the executable's base, or "@<hex>" absolute; then any of "*" (read a 64-bit pointer
//   there and continue at it) and "+<hex>" / "-<hex>" (offset), left to right. Example: Astro Bot's tier override,
//   "0xf372cf8*+0x3093b0". <type>: u8 u16 u32 u64 i32 f32 f64.
// Memory goes through /proc/self/mem: an address that is not mapped reads as "unreadable" instead of faulting, and
// GPU-backed (DRM) guest memory is reachable there too. At most 32 entries, 64 elements each.

#include <cstdint>

namespace Loader {
struct Program;
namespace AddressProbe {

void Setup(const Program* program); // after the executable is loaded and patched; starts one thread if anything is set

} // namespace AddressProbe
} // namespace Loader

#endif /* KYTY_LOADER_ADDRESS_PROBE_H_ */
