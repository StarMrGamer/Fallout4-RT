// A stand-in for NVIDIA's NRD library, for the test program only: it implements the functions of NRD.h (the SDK's
// header; this file needs the SDK's Include and Shaders folders, not a built library) with three trivial shaders
// (nrd_mock.hlsl), so that the wrapper in rhi\rt\rt_nrd.cpp can be run and checked end to end when NRD itself has not
// been built: pools with full-size and 16x-smaller textures, textures that swap roles from frame to frame, constants
// shared between dispatches, both samplers, user inputs and outputs, register spaces as NRD's DXIL shaders use them.
// It also checks the wrapper's conventions the way NRD would meet them (see nrd_mock.hlsl, temporal).
// It is NOT a denoiser worth using and says so in its version (major 4, minor 18, build 255).
// Linked instead of NRD.lib by rhi\rt\test\build.ps1 when the real library is not there.
#include "NRD.h"
#include <vector>
#include <cstring>
#include <cstdio>
#include "rt_nrd_config.h"
#include "nrd_mock_temporal0_cs.h"
#include "nrd_mock_temporal1_cs.h"
#include "nrd_mock_temporal2_cs.h"
#include "nrd_mock_blur0_cs.h"
#include "nrd_mock_blur1_cs.h"
#include "nrd_mock_blur2_cs.h"
#include "nrd_mock_tiles_cs.h"

namespace {
struct MockCb {
    float worldToView[16], viewToClip[16], worldToClipPrev[16];
    float mvScale[4]; float rectSize[2], rectSizeInv[2];
    float denoisingRange, maxFrames; uint32_t frame, reset;
    float lightDirView[4];
    float resScale[2], resScalePrev[2];   // the drawn rectangle over the textures' size, this frame and last: a UV of the rectangle times this is a UV of the texture
};
enum { kSrv = 8, kUav = 3, kTransient = 4, kPermanent = 6 };
struct Den { nrd::DenoiserDesc desc; int kind; uint32_t parity = 0; float maxFrames = 5; float light[3] = {}; };
const nrd::Sampler kSamplers[2] = { nrd::Sampler::NEAREST_CLAMP, nrd::Sampler::LINEAR_CLAMP };
const nrd::Denoiser kSupported[3] = { nrd::Denoiser::SIGMA_SHADOW, nrd::Denoiser::SIGMA_SHADOW_TRANSLUCENCY, nrd::Denoiser::RELAX_DIFFUSE };
const nrd::ResourceRangeDesc kRanges[2] = { { nrd::DescriptorType::TEXTURE, kSrv }, { nrd::DescriptorType::STORAGE_TEXTURE, kUav } };
void MulColumnMajor(const float* a, const float* b, float* o)   // o = a b, all stored column-major
{
    for (int c = 0; c < 4; ++c) for (int r = 0; r < 4; ++r) { float s = 0; for (int k = 0; k < 4; ++k) s += a[k * 4 + r] * b[c * 4 + k]; o[c * 4 + r] = s; }
}
}

namespace nrd {
struct Instance {
    std::vector<Den> dens; std::vector<PipelineDesc> pipelines; std::vector<TextureDesc> permanent, transient;
    InstanceDesc desc = {}; CommonSettings common = {}; bool first = true;
    std::vector<DispatchDesc> active; std::vector<ResourceDesc> resources; std::vector<MockCb> constants;
};

NRD_API const LibraryDesc* NRD_CALL GetLibraryDesc()
{
    static const LibraryDesc d = { { 0, 0, 0, 0 }, kSupported, 3, NRD_VERSION_MAJOR, NRD_VERSION_MINOR, 255, (NormalEncoding)RTNRD_NORMAL_ENCODING, (RoughnessEncoding)RTNRD_ROUGHNESS_ENCODING };
    return &d;
}
NRD_API Result NRD_CALL CreateInstance(const InstanceCreationDesc& c, Instance*& instance)
{
    instance = nullptr; Instance* in = new Instance;
    static const struct { const unsigned char* code; size_t size; const char* name; } sh[7] = {
        { kMockTemporal0Cs, sizeof kMockTemporal0Cs, "nrd_mock.hlsl|temporal|KIND=0" }, { kMockTemporal1Cs, sizeof kMockTemporal1Cs, "nrd_mock.hlsl|temporal|KIND=1" }, { kMockTemporal2Cs, sizeof kMockTemporal2Cs, "nrd_mock.hlsl|temporal|KIND=2" },
        { kMockBlur0Cs, sizeof kMockBlur0Cs, "nrd_mock.hlsl|blur|KIND=0" }, { kMockBlur1Cs, sizeof kMockBlur1Cs, "nrd_mock.hlsl|blur|KIND=1" }, { kMockBlur2Cs, sizeof kMockBlur2Cs, "nrd_mock.hlsl|blur|KIND=2" },
        { kMockTilesCs, sizeof kMockTilesCs, "nrd_mock.hlsl|tiles" } };
    for (const auto& s : sh) { PipelineDesc p = {}; p.computeShaderDXIL.bytecode = s.code; p.computeShaderDXIL.size = s.size; p.resourceRanges = kRanges; p.resourceRangesNum = 2; p.hasConstantData = true;
        snprintf(p.shaderIdentifier, sizeof p.shaderIdentifier, "%s", s.name); in->pipelines.push_back(p); }
    for (uint32_t i = 0; i < c.denoisersNum; ++i) {
        Den d; d.desc = c.denoisers[i]; d.kind = -1;
        for (int k = 0; k < 3; ++k) if (kSupported[k] == d.desc.denoiser) d.kind = k;
        if (d.kind < 0) { delete in; return Result::UNSUPPORTED; }
        for (uint32_t j = 0; j < i; ++j) if (c.denoisers[j].identifier == d.desc.identifier) { delete in; return Result::NON_UNIQUE_IDENTIFIER; }
        d.maxFrames = d.kind == 2 ? 30.0f : 5.0f; in->dens.push_back(d);
        const TextureDesc t[kTransient] = { { Format::RGBA16_SFLOAT, 1 }, { Format::RGBA8_UNORM, 16 }, { Format::R8_UNORM, 1 }, { Format::R8_UNORM, 1 } };
        const TextureDesc p[kPermanent] = { { Format::R32_SFLOAT, 1 }, { Format::R32_SFLOAT, 1 }, { Format::R8_UNORM, 1 }, { Format::R8_UNORM, 1 }, { Format::RGBA16_SFLOAT, 1 }, { Format::RGBA16_SFLOAT, 1 } };
        in->transient.insert(in->transient.end(), t, t + kTransient); in->permanent.insert(in->permanent.end(), p, p + kPermanent);
    }
    InstanceDesc& d = in->desc;
    d.constantBufferAndSamplersSpaceIndex = 1; d.resourcesSpaceIndex = 0; d.constantBufferRegisterIndex = 0; d.samplersBaseRegisterIndex = 0; d.resourcesBaseRegisterIndex = 0;
    d.constantBufferMaxDataSize = sizeof(MockCb); d.samplers = kSamplers; d.samplersNum = 2; d.shaderEntryPoint = "main";
    d.pipelines = in->pipelines.data(); d.pipelinesNum = (uint32_t)in->pipelines.size();
    d.permanentPool = in->permanent.data(); d.permanentPoolSize = (uint32_t)in->permanent.size(); d.transientPool = in->transient.data(); d.transientPoolSize = (uint32_t)in->transient.size();
    d.descriptorPoolDesc.perSetTexturesMaxNum = kSrv; d.descriptorPoolDesc.perSetStorageTexturesMaxNum = kUav; d.descriptorPoolDesc.setsMaxNum = 3 * c.denoisersNum;
    d.descriptorPoolDesc.totalTexturesNum = kSrv * 3 * c.denoisersNum; d.descriptorPoolDesc.totalStorageTexturesNum = kUav * 3 * c.denoisersNum;
    instance = in; return Result::SUCCESS;
}
NRD_API void NRD_CALL DestroyInstance(Instance& instance) { delete &instance; }
NRD_API const InstanceDesc* NRD_CALL GetInstanceDesc(const Instance& instance) { return &instance.desc; }
NRD_API Result NRD_CALL SetCommonSettings(Instance& in, const CommonSettings& c)
{
    in.common = c; if (in.first) in.common.accumulationMode = AccumulationMode::CLEAR_AND_RESTART; in.first = false;
    return c.resourceSize[0] && c.resourceSize[1] && c.rectSize[0] && c.rectSize[1] && c.denoisingRange > 0 ? Result::SUCCESS : Result::INVALID_ARGUMENT;
}
NRD_API Result NRD_CALL SetDenoiserSettings(Instance& in, Identifier id, const void* settings)
{
    for (Den& d : in.dens) if (d.desc.identifier == id) {
        if (d.kind == 2) d.maxFrames = (float)((const RelaxSettings*)settings)->diffuseMaxAccumulatedFrameNum;
        else { const SigmaSettings* s = (const SigmaSettings*)settings; d.maxFrames = 6.0f * s->maxStabilizedFrameNum;   /* (the stand-in has only its accumulation to clean a shadow with) */ memcpy(d.light, s->lightDirection, sizeof d.light); }
        return Result::SUCCESS;
    }
    return Result::INVALID_ARGUMENT;
}
NRD_API Result NRD_CALL GetComputeDispatches(Instance& in, const Identifier* ids, uint32_t idsNum, const DispatchDesc*& out, uint32_t& outNum)
{
    in.active.clear(); in.resources.clear(); in.constants.clear(); out = nullptr; outNum = 0;
    if (!ids || !idsNum) return idsNum ? Result::INVALID_ARGUMENT : Result::SUCCESS;
    in.resources.reserve(in.dens.size() * 3 * (kSrv + kUav)); in.constants.reserve(in.dens.size()); in.active.reserve(in.dens.size() * 3);
    const CommonSettings& c = in.common; const uint16_t w = c.rectSize[0], h = c.rectSize[1];
    for (size_t n = 0; n < in.dens.size(); ++n) {
        Den& d = in.dens[n]; bool wanted = false; for (uint32_t i = 0; i < idsNum; ++i) wanted |= ids[i] == d.desc.identifier;
        if (!wanted) continue;
        MockCb cb = {}; memcpy(cb.worldToView, c.worldToViewMatrix, 64); memcpy(cb.viewToClip, c.viewToClipMatrix, 64);
        MulColumnMajor(c.viewToClipMatrixPrev, c.worldToViewMatrixPrev, cb.worldToClipPrev);
        cb.mvScale[0] = c.motionVectorScale[0]; cb.mvScale[1] = c.motionVectorScale[1]; cb.mvScale[2] = c.motionVectorScale[2]; cb.mvScale[3] = c.isMotionVectorInWorldSpace ? 1.0f : 0.0f;
        cb.rectSize[0] = w; cb.rectSize[1] = h; cb.rectSizeInv[0] = 1.0f / w; cb.rectSizeInv[1] = 1.0f / h;
        for (int k = 0; k < 2; ++k) { cb.resScale[k] = (float)c.rectSize[k] / c.resourceSize[k]; cb.resScalePrev[k] = c.rectSizePrev[k] && c.resourceSizePrev[k] ? (float)c.rectSizePrev[k] / c.resourceSizePrev[k] : cb.resScale[k]; }
        cb.denoisingRange = c.denoisingRange; cb.maxFrames = d.maxFrames; cb.frame = c.frameIndex; cb.reset = c.accumulationMode != AccumulationMode::CONTINUE;
        for (int r = 0; r < 3; ++r) cb.lightDirView[r] = c.worldToViewMatrix[r] * d.light[0] + c.worldToViewMatrix[4 + r] * d.light[1] + c.worldToViewMatrix[8 + r] * d.light[2];
        in.constants.push_back(cb); const uint8_t* data = (const uint8_t*)&in.constants.back();
        const uint16_t T = (uint16_t)(n * kTransient), P = (uint16_t)(n * kPermanent), p = (uint16_t)(d.parity & 1), q = p ^ 1; d.parity++;
        const ResourceDesc dummy = { DescriptorType::TEXTURE, ResourceType::IN_VIEWZ, 0 };
        auto tex = [](ResourceType t, uint16_t i = 0) { return ResourceDesc{ DescriptorType::TEXTURE, t, i }; };
        auto sto = [](ResourceType t, uint16_t i = 0) { return ResourceDesc{ DescriptorType::STORAGE_TEXTURE, t, i }; };
        const bool relax = d.kind == 2; const ResourceType outType = relax ? ResourceType::OUT_DIFF_RADIANCE_HITDIST : ResourceType::OUT_SHADOW_TRANSLUCENCY;
        auto push = [&](const char* name, int pipeline, const ResourceDesc* r, uint16_t gw, uint16_t gh, bool same) {
            DispatchDesc x = {}; x.name = name; x.identifier = d.desc.identifier; x.resources = in.resources.data() + in.resources.size(); x.resourcesNum = kSrv + kUav;
            in.resources.insert(in.resources.end(), r, r + kSrv + kUav);
            x.constantBufferData = data; x.constantBufferDataSize = sizeof(MockCb); x.constantBufferDataMatchesPreviousDispatch = same; x.pipelineIndex = (uint16_t)pipeline;
            x.gridWidth = (uint16_t)((gw + 7) / 8); x.gridHeight = (uint16_t)((gh + 7) / 8); in.active.push_back(x); };
        {   // temporal
            const ResourceDesc r[kSrv + kUav] = { tex(ResourceType::IN_VIEWZ), tex(ResourceType::IN_MV), tex(ResourceType::IN_NORMAL_ROUGHNESS),
                relax ? tex(ResourceType::IN_DIFF_RADIANCE_HITDIST) : tex(ResourceType::IN_PENUMBRA), d.kind == 1 ? tex(ResourceType::IN_TRANSLUCENCY) : dummy,
                tex(ResourceType::PERMANENT_POOL, P + 4 + p), tex(ResourceType::PERMANENT_POOL, P + p), tex(ResourceType::PERMANENT_POOL, P + 2 + p),
                sto(ResourceType::TRANSIENT_POOL, T + 0), sto(ResourceType::PERMANENT_POOL, P + q), sto(ResourceType::PERMANENT_POOL, P + 2 + q) };
            push("Mock - temporal", d.kind, r, w, h, false);
        }
        {   // tiles
            const ResourceDesc r[kSrv + kUav] = { dummy, dummy, dummy, tex(ResourceType::TRANSIENT_POOL, T + 0), dummy, dummy, dummy, dummy,
                sto(ResourceType::TRANSIENT_POOL, T + 1), sto(ResourceType::TRANSIENT_POOL, T + 2), sto(ResourceType::TRANSIENT_POOL, T + 3) };
            push("Mock - tiles", 6, r, (uint16_t)((w + 15) / 16), (uint16_t)((h + 15) / 16), true);
        }
        {   // blur
            const ResourceDesc r[kSrv + kUav] = { tex(ResourceType::IN_VIEWZ), dummy, tex(ResourceType::IN_NORMAL_ROUGHNESS), tex(ResourceType::TRANSIENT_POOL, T + 0), tex(ResourceType::TRANSIENT_POOL, T + 1),
                dummy, dummy, tex(ResourceType::PERMANENT_POOL, P + 2 + q),
                sto(outType), sto(ResourceType::PERMANENT_POOL, P + 4 + q), sto(ResourceType::TRANSIENT_POOL, T + 3) };
            push("Mock - blur", 3 + d.kind, r, w, h, true);
        }
    }
    // (the vectors were reserved, so the pointers taken above still hold)
    out = in.active.data(); outNum = (uint32_t)in.active.size();
    return outNum ? Result::SUCCESS : Result::INVALID_ARGUMENT;
}
NRD_API const char* GetResourceTypeString(ResourceType t)
{
    static char text[32]; snprintf(text, sizeof text, "type %u", (unsigned)t); return text;
}
NRD_API const char* GetDenoiserString(Denoiser d)
{
    return d == Denoiser::SIGMA_SHADOW ? "SIGMA_SHADOW (mock)" : d == Denoiser::SIGMA_SHADOW_TRANSLUCENCY ? "SIGMA_SHADOW_TRANSLUCENCY (mock)" : d == Denoiser::RELAX_DIFFUSE ? "RELAX_DIFFUSE (mock)" : "?";
}
}
