/* f4geo.h: draw packets, the engine's own way into the native Direct3D 12 layer for world geometry
   (docs/port/CHANGES.md 3.1; dev notes native_geometry.md). Plain C. The game source (built with Visual Studio 2012) repeats these declarations
   next to the function that uses them; both sides check the sizes.

   A run is the stretch between F4RHI_GeoBegin and F4RHI_GeoEnd on one device context. Technique-level state (shaders,
   targets, viewport, topology, constant buffers b0, b1, b12, b13, technique-level textures) is set with Direct3D 11 calls
   before the run, as ever. Inside the run each F4RHI_GeoDraw stands for the Direct3D 11 calls one object would have
   cost, and after F4RHI_GeoEnd the context's Direct3D 11 state is what those calls would have left. Between Begin and
   End the caller makes no Direct3D 11 call that binds anything (maps, copies and waits for uploads are fine).

   Every pointer is the game's own ID3D11* pointer; in native mode those are the layer's objects. */
#ifndef F4GEO_H
#define F4GEO_H

enum {
    F4GEO_SET_LAYOUT = 1,   /* IASetInputLayout(inputLayout) */
    F4GEO_SET_BLEND  = 2,   /* OMSetBlendState(blend, run blend factor, 0xffffffff) */
    F4GEO_SET_RASTER = 4,   /* RSSetState(raster) */
    F4GEO_SET_DEPTH  = 8,   /* OMSetDepthStencilState(depthStencil, stencilRef) */
    F4GEO_SET_IB     = 16,  /* IASetIndexBuffer(ib, ibFormat, ibOffset) */
    F4GEO_SET_PS_B2  = 32   /* PSSetConstantBuffers(2, 1, &psGeom) */
};

typedef struct F4GeoRun {
    unsigned version;            /* 1 */
    unsigned indexed;            /* non-zero: the draws are indexed */
    void* context;               /* the calling thread's ID3D11DeviceContext* */
    const float* blendFactor;    /* four floats, used with F4GEO_SET_BLEND; null: 1, 1, 1, 1 */
} F4GeoRun;

typedef struct F4GeoTex { void* srv; void* sampler; unsigned slot; unsigned reserved; } F4GeoTex;   /* pixel stage: PSSetShaderResources + PSSetSamplers */
typedef struct F4GeoRes { void* srv; unsigned stage; unsigned slot; } F4GeoRes;                     /* stage 0 vertex, 1 pixel: xSSetShaderResources */

typedef struct F4GeoDraw {
    unsigned set;                /* F4GEO_SET_*: which of the states below this packet sets */
    unsigned stencilRef;
    void* inputLayout; void* blend; void* raster; void* depthStencil;
    void* ib; unsigned ibOffset; unsigned ibFormat;      /* DXGI_FORMAT: 57 R16_UINT, 42 R32_UINT, 0 none */
    /* vertex buffers: vb0 null = no IASetVertexBuffers call; vb1 non-null = two streams (0 and 1) */
    void* vb0; unsigned vbOffset0, vbStride0;
    void* vb1; unsigned vbOffset1, vbStride1;
    /* constants, as bytes; the layer keeps its own copy. They stand for Map(WRITE_DISCARD) + memcpy + Unmap of the
       buffer bound at that register (vertex b2, pixel b2, vertex b10); bonesPrev names its buffer, which is also bound
       (VSSetConstantBuffers(9, 1, &bonesPrevBuffer); null: the one bound). */
    const void* vsGeom; unsigned vsGeomBytes;            /* -> vertex b2 */
    unsigned psGeomBytes; const void* psGeomData;        /* -> pixel b2 */
    void* psGeom;                                        /* with F4GEO_SET_PS_B2: the buffer bound at pixel b2 */
    const void* bonesCur; const void* bonesPrev; void* bonesPrevBuffer; unsigned boneBytes;   /* -> vertex b10, vertex b9; boneBytes each */
    /* resources */
    unsigned texCount, resCount;
    /* draws: DrawIndexed(indexCount[i], startIndex[i], 0), or Draw(indexCount[i], startIndex ? startIndex[i] : 0), for
       each non-zero count. drawCount 0: the packet only sets state. */
    unsigned drawCount;
    const unsigned* indexCount; const unsigned* startIndex;
    F4GeoRes res[8];
    F4GeoTex tex[16];
} F4GeoDraw;

/* Exported by f4rhi.dll (found by the game with GetProcAddress):
       int  __cdecl F4RHI_GeoBegin(const F4GeoRun* run);
       void __cdecl F4RHI_GeoDraw(const F4GeoDraw* draw);
       void __cdecl F4RHI_GeoEnd(void);
   Begin returns 0 when packets are not available (not native mode, F4RHI_GEO=0, a state the packet path does not
   cover): the caller then issues its Direct3D 11 calls instead, and calls neither Draw nor End. */
#endif
