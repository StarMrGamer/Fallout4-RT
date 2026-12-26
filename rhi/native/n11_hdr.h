// HDR output: what the layer's swap chain tells its host (rhi\hdr\hdr_out.inl; docs\port\hdr_output.md).
//
// N11_SetHdr(want, encode), before N11_Create:
//   want    0: nothing changes. 1: HDR10 (R10G10B10A2, ST.2084 / BT.2020) when the display the window is on reports
//           HDR as active. 2: scRGB (R16G16B16A16 float, linear, BT.709 primaries) under the same condition.
//           +4: the display's report is ignored (tests: the desktop compositor converts for an SDR display).
//           +8: the display is treated as SDR whatever it reports (tests of the way back).
//   encode  called at the start of every Present on the presenting thread while HDR is on: draws the picture in `back`
//           (the texture the caller renders into, R16G16B16A16 float) into `encoded` (the swap chain's own format),
//           through the layer's immediate context, and leaves that context's state as it found it.
// The display's settings are only read (IDXGIOutput6::GetDesc1); nothing of Windows' configuration is changed.
// With HDR on, the caller's "back buffer" is a float texture whatever format the caller asked for; GetDesc of the swap
// chain still answers with the caller's format.
#pragma once
struct N11HdrInfo {
    int mode;            // 0 SDR, 1 HDR10, 2 scRGB: what the swap chain is now
    int wanted;          // as given to N11_SetHdr
    int outputFound;     // 1 when the display the window is on was found and its description read
    int colorSpace;      // DXGI_COLOR_SPACE_TYPE the display reports (12: HDR10 active, 0: SDR)
    int bitsPerColor;
    float minNits, maxNits, maxFullFrameNits;   // as reported
    unsigned format;     // DXGI_FORMAT of the real swap chain
    int forced;          // 1 when the report was overridden by +4
    wchar_t device[32];  // the output's device name
};
