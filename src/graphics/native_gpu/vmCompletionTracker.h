#pragma once
#include <atomic>
#include <cstdint>
namespace Libs::Graphics::NativeGpu {
// Tracks only acknowledged timeline points. No host fence is synthesized.
class VmCompletionTracker {
    std::atomic<uint64_t> completed{0}, delayed{0};
    static uint64_t Advance(std::atomic<uint64_t>& x,uint64_t p) {
        auto old=x.load(std::memory_order_acquire);
        while(old<p && !x.compare_exchange_weak(old,p,std::memory_order_acq_rel)) {}
        return old;
    }
public:
    bool Delay(uint64_t p) {
        Advance(delayed,p);
        // Completion can race the timeout notification. In that case the
        // caller must still invalidate translations after the completion.
        return p && Completed()>=p;
    }
    bool Complete(uint64_t p) {
        const auto old=Advance(completed,p);
        return p>old && delayed.load(std::memory_order_acquire)>old;
    }
    uint64_t Completed() const { return completed.load(std::memory_order_acquire); }
    uint64_t Delayed() const { return delayed.load(std::memory_order_acquire); }
    bool HasDelayed() const { return Delayed()>Completed(); }
};
class VmFlushGeneration {
    uint64_t acknowledged=0;
public:
    bool Needs(uint64_t generation) const { return generation!=acknowledged; }
    void Acknowledge(uint64_t generation,bool success) {
        if(success && generation>acknowledged) acknowledged=generation;
    }
    uint64_t Acknowledged() const {return acknowledged;}
};
}
