// AMD's FSR Ray Regeneration as the denoiser of the traced reflections (rt_reflect.h, Reflections::external), off by default
// (F4RHI_RTREFLECT_DENOISE=rayregen). AMD supports it on RX 9000 cards; the loader is asked whether it runs on this one. Where it
// does not, or when it fails, Denoise returns false and the reflections' own filter runs.
// Built in with the FidelityFX SDK's denoiser header (F4RHI_RAYREGEN); without it Init fails with a message.
#pragma once
#include "rt_reflect.h"

namespace rtp {

class RayRegen {
public:
    RayRegen(); ~RayRegen();
    RayRegen(const RayRegen&) = delete; RayRegen& operator=(const RayRegen&) = delete;
    bool Init(ID3D12Device5* device, void (*log)(const char* line));   // false: see Error()
    bool Ready() const; const char* Error() const;
    // AMD's "stability bias" (read when the traced size changes). Its default, 1, is three times as far from refl_test's references on smooth
    // surfaces; at 0 the picture is as sharp as with the pass's own filter or sharper, and still flickers half as much.
    float stability = 0;
    // From Reflections::external, with the frame Run was given. reset: nothing of last frame is to be trusted. The caller makes sure
    // the GPU is done with older frames before the traced size changes (Fits says whether it does).
    bool Fits(UINT width, UINT height) const;
    bool Denoise(ID3D12GraphicsCommandList4* list, Reflections& pass, const ReflectFrame& frame, const ReflectSignal& signal, bool reset);
private:
    struct Impl; Impl* p_;
};

}
