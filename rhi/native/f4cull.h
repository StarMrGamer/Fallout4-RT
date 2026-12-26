/* f4cull.h: the interface of the feedback occlusion culling (docs/port/CHANGES.md 3.1; dev notes native_culling.md, stage C3, "C3 as built").
   Plain C, same rules as f4geo.h: the game source, built with Visual Studio 2012, repeats the declarations
   (src/f4staging/f4blk_142840000_f_f4_mbstalignedheaparrayallocator-bstarray.cpp, DrawWorld::MainAccum) and both
   sides check the size.

   What crosses the boundary: the engine's culler output, after BSCullingGroup::Process and before AccumulatePasses.
   The layer (rhi\cull\f4cull_core.cpp behind the exports of rhi\cull\f4cull_glue.inl) copies the bound of every
   geometry that passed the engine's frustum test, tests all of them on the GPU against the frame's depth, and on a
   later frame clears the "visible" byte of geometries it can prove hidden. F4RHI_CullEnd puts the cleared bytes
   back once the passes are accumulated, so that nothing after it (the sun's cascades and the other shadow lights
   use the same culler arrays) ever reads the main view's answer.

   The stage C1 / C4 records of the first proposal (a bound with every draw packet, F4RHI_GeoDrawBounded) are not
   built: the hook has the geometries, so command blobs and packets are untouched. */
#ifndef F4CULL_H
#define F4CULL_H

/* One BSCuller (layout from src/f4global/f4g_141ccbdd0.cpp:31-36):
     spheres  +0x60    blocks of 16 floats for 4 objects: x[4], y[4], z[4], radius[4]
     objects  +0x2060  NiAVObject* (a BSGeometry) per entry; null for the per-instance entries of a combined shape
     flags    +0x3060  5 bytes per entry; byte 0 the frustum result (1 visible), byte 1 "always render"
     count    +0x3a68
   A record with first = 1 and count = 0 opens the frame (once, before the frame's first culler): eye is the world
   camera's position (NiCamera world translation, 3 floats); the other pointers are not read. */
typedef struct F4CullBatch {
    unsigned view;               /* 0: the world camera (the only view built) */
    unsigned count;              /* <= 512 */
    const float* spheres;
    void* const* objects;
    unsigned char* flags;
    unsigned flagStride;         /* 5 */
    unsigned first;
    const float* eye;
} F4CullBatch;
typedef char F4CullBatchSizeCheck[sizeof(F4CullBatch) == 0x30 ? 1 : -1];

/* Exported by f4rhi.dll (found with GetProcAddress; absent = the caller does nothing):
       unsigned __cdecl F4RHI_CullBatch(const F4CullBatch* batch);   // returns how many "visible" bytes it cleared; for the opening
                                                                     // record: 1 when it takes this frame's cullers, 0 when the caller is to send none
       void     __cdecl F4RHI_CullEnd(void);                         // the bytes cleared since the last call are set again
       void     __cdecl F4RHI_CullMark(unsigned what);               // 1: the main view's opaque depth is complete (start of the deferred lights) */
#endif
