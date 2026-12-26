// What a shadow trace hands rtnrd::Denoiser::Shadow (rt_nrd.h; docs\port\rt_nrd.md): one RGBA16F texel a pixel,
//   rgb = the light that gets through (1 with nothing in the way, 0 behind an opaque surface, the tint behind glass)
//   a   = the penumbra's radius at the pixel, in scene units, from ONE ray's nearest occluder: the functions below.
// The arithmetic is that of SIGMA's front end (NRD.hlsli v4.18, SIGMA_FrontEnd_PackPenumbra); it is written out here
// so that the tracing shaders build without the NRD SDK. If the SDK's packing changes, change these with it.
// Rules NRD sets for the distance (NRD.hlsli, "distanceToOccluder"):
//   the surface faces away from the light (N.L <= 0): 0            -> the function returns 0
//   a hit:                                            its distance (the NEAREST occluder: no ACCEPT_FIRST_HIT)
//   no hit:                                           >= 65504     -> the function returns 65504
// Needs kRtNoOccluder (rt_common.hlsli).
#ifndef RT_NRD_PACK_HLSLI
#define RT_NRD_PACK_HLSLI
// A light at infinity (the sun): tanRadius = tangent of its angular radius.
float RtNrdPenumbraSun(float distToOccluder, float tanRadius)
{
    return distToOccluder >= kRtNoOccluder ? kRtNoOccluder : min(0.5 * distToOccluder * tanRadius, 32768.0);
}
// A local light: lightSize = its width as seen from the surface (the diameter of a sphere light), distToLight from the surface.
float RtNrdPenumbraLocal(float distToOccluder, float distToLight, float lightSize)
{
    return distToOccluder >= kRtNoOccluder ? kRtNoOccluder : min(0.5 * lightSize * distToOccluder / max(distToLight - distToOccluder, 1e-6), 32768.0);
}
#endif
