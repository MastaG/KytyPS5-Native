// Raw dumps of what MAKO FG reads and makes, for measuring the picture (diagnostic, off by default). DumpSettings says when.
//
// Each dump is a set of files: frame A, frame B and the generated frame (4 bytes a pixel, the frame's format), the flow tensor (8 planes of
// fp32), with a .txt of sizes, format and time. One host-visible buffer while a dump is due, freed after the last.
//
// Held out: each dump measures the generated frame against a real one. Of three real frames N, N+1, N+2, N+1 is copied to the dump and kept
// out of the history; MAKO FG then generates the frame between N and N+2 at t = 0.5 with the flow from N+2's guides at twice their motion
// scale (the motion over N..N+2 taken as twice N+1..N+2's: constant motion assumed). Written: a (N), b (N+2), gen (the estimate of N+1) and
// ref (the real N+1); no flow. N+1 gets no generated frame and the estimate is shown in its place: a visible step per sample, for
// measuring only.
#pragma once
#include "graphics/host_gpu/graphicContext.h"
#include "graphics/picture/framegen/mako/gpuBuffer.h"
#include "graphics/picture/framegen/mako/settings.h"

#include <cstdint>

namespace Libs::Graphics {
class CommandScheduler;
} // namespace Libs::Graphics

namespace Picture::FrameGen::Mako {

class Dump {
public:
	Dump(Libs::Graphics::GraphicContext& graphics, Libs::Graphics::CommandScheduler& scheduler, DumpSettings settings, bool hud, bool both_queues);

	// What the next real frame is to a held-out sample: nothing, N+1 (kept out of the history) or N+2.
	enum class Sample : uint8_t { None, Kept, After };
	Sample NextFrame(bool can_start); // can_start: there is a frame before it to generate from
	void   Drop() { m_sample = Sample::None; } // the sample under way cannot be used

	struct Shape {
		vk::Extent2D extent;
		uint32_t     flow_w = 0, flow_h = 0;
		vk::Format   format = vk::Format::eUndefined;
	};
	// N+1 into the dump. False: there is no buffer, and the frame is an ordinary one.
	bool RecordKept(vk::CommandBuffer command, vk::Image frame, const Shape& shape);

	// Behind the passes that made a frame: a dump, if one is due.
	struct Pictures {
		vk::Image  a, b, generated; // in GENERAL
		vk::Buffer flow;
	};
	void Record(vk::CommandBuffer command, const Pictures& pictures, const Shape& shape, float t); // t: the generated frame's time between a and b
	void Submitted(uint64_t tick);
	void Write(bool wait); // a recorded dump, once its submission is done; `wait`: waits for that
	void Destroy();        // the GPU is done with it; what is recorded is written first

private:
	enum Part { kA, kB, kGenerated, kFlow, kReference, kParts };

	bool Due();
	bool Reserve(const Shape& shape);
	bool Holds(int part) const;
	void WriteFiles();

	Libs::Graphics::GraphicContext&   m_graphics;
	Libs::Graphics::CommandScheduler& m_scheduler;
	const DumpSettings                m_settings;
	const bool                        m_hud; // for the .txt
	const bool                        m_both_queues; // (GpuBuffer's)
	const double                      m_start;
	bool                              m_on;
	size_t                            m_next = 0;             // of m_settings.at
	int                               m_left = 0; // of this run of dumps
	Sample                            m_sample   = Sample::None;
	bool                              m_recorded = false; // and not written yet
	uint64_t                          m_tick     = 0;     // its submission; 0: not submitted yet
	Shape                             m_shape;            // of what the buffer holds
	float                             m_t = 0;            // likewise
	GpuBuffer                         m_buffer;
	vk::DeviceSize                    m_offset[kParts] {}, m_bytes[kParts] {};
};

} // namespace Picture::FrameGen::Mako
