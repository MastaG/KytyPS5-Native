#ifndef EMULATOR_SRC_GRAPHICS_NATIVE_GPU_NATIVESCANFEATURES_H_
#define EMULATOR_SRC_GRAPHICS_NATIVE_GPU_NATIVESCANFEATURES_H_

// KYTY_NATIVE_GPU_SCAN_SHADOW's feature count (nativeScanShadow.h): the translator's upscaler and frame-generation
// hooks (nativePm4.cpp) mark here which of them put work into, or took work out of, the buffer being translated on
// this thread. The scan shadow reads and clears the marks when it scans the next buffer on the thread, so it can count
// the buffers that would need a cut of their own on superkeka's direct path (or stay on the translator). A mark is one
// OR into a thread-local word: nothing that runs changes, with the switch on or off.

#include <atomic>
#include <cstdint>

namespace Libs::Graphics::NativeGpu {

enum ScanFeature : uint32_t {
	kScanFeatTaa       = 1u << 0u, // an upscaler boundary at the title's TAA (TakeBoundary, TakeRasterBoundary)
	kScanFeatTaaSkip   = 1u << 1u, // a title FSR3 dispatch dropped (SkipFsr3Dispatch)
	kScanFeatComposite = 1u << 2u, // the composite route (TakeComposite)
	kScanFeatPssr      = 1u << 3u, // the PSSR route (PssrPacket)
	kScanFeatFgHudless = 1u << 4u, // frame generation's HUD-less draw, replay or display copy
	kScanFeatFgHdr     = 1u << 5u, // frame generation's HDR UI snapshot, blend replay or HDR replay
	kScanFeatFgDisplay = 1u << 6u, // frame generation: a draw into a display buffer (FgNoteDisplayWrite)
	kScanFeatTone      = 1u << 7u, // the pass with the tone table, given another curve (TakeToneTable)
	kScanFeatCount     = 8u,
};

inline thread_local uint32_t t_scan_feature_hits = 0;
// The guest address of the packet the translator is at (set only while a scan shadow is on, 0 else), and its ring.
inline thread_local uint64_t t_scan_feature_va   = 0;
inline thread_local bool     t_scan_feature_ring = false;

// The compute SH registers (dword offsets from 0x2c00) the upscaler boundary's dispatches write and the translator sets
// back to the title's values after them: NativeUpscaler::kTouchedSh (nativePm4.cpp checks the two lists are equal).
inline constexpr uint32_t kScanFeatSh[] = {0x204u, 0x205u, 0x206u, 0x207u, 0x208u, 0x209u, 0x20Cu, 0x20Du, 0x212u,
                                           0x213u, 0x228u, 0x240u, 0x241u, 0x242u, 0x243u, 0x244u, 0x245u};
inline constexpr uint32_t kScanFeatShCount = sizeof(kScanFeatSh) / sizeof(kScanFeatSh[0]);

// Where a PSSR route boundary went in (the R_PSSR NOP's guest address) and the title's values of kScanFeatSh the
// translator restored after it (bit i of `known`: it had a value for kScanFeatSh[i]).
struct ScanFeatureSite {
	uint64_t va      = 0;
	uint32_t feature = kScanFeatPssr; // the kScanFeat bit (PSSR: with its SH values; others: the site only)
	uint32_t known   = 0;
	uint32_t sh[kScanFeatShCount] {};
};
// Set by the scan shadow while it runs (KYTY_NATIVE_GPU_SCAN_SHADOW=1); unset: the translator's call does nothing. The
// site goes straight to the shadow, which matches it by address against the cuts of its recent scans on either ring
// (not by thread: a buffer may be translated on another thread than the one that scanned it last).
using ScanSiteSink = void (*)(const ScanFeatureSite& site, bool compute_ring);
inline std::atomic<ScanSiteSink> g_scan_site_sink {nullptr};

template <typename Find>
inline void ScanShadowFeatureSite(uint64_t va, bool compute_ring, Find find) {
	const ScanSiteSink sink = g_scan_site_sink.load(std::memory_order_acquire);
	if (sink == nullptr) {
		return;
	}
	ScanFeatureSite s;
	s.va = va;
	for (uint32_t i = 0; i < kScanFeatShCount; i++) {
		if (const uint32_t* v = find(kScanFeatSh[i]); v != nullptr) {
			s.sh[i] = *v;
			s.known |= 1u << i;
		}
	}
	sink(s, compute_ring);
}

// A hook acted at the packet the translator is at: marked for the buffer's feature count, and (but the PSSR route,
// which sends its site with its values) its site to the scan shadow, which checks the scan cut there.
inline void ScanShadowFeature(uint32_t bit) {
	t_scan_feature_hits |= bit;
	if (bit != kScanFeatPssr && t_scan_feature_va != 0) {
		if (const ScanSiteSink sink = g_scan_site_sink.load(std::memory_order_acquire); sink != nullptr) {
			ScanFeatureSite s;
			s.va      = t_scan_feature_va;
			s.feature = bit;
			sink(s, t_scan_feature_ring);
		}
	}
}

} // namespace Libs::Graphics::NativeGpu

#endif /* EMULATOR_SRC_GRAPHICS_NATIVE_GPU_NATIVESCANFEATURES_H_ */
