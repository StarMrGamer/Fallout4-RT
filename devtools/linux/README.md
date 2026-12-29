# Building on Linux

The PowerShell scripts stay the source of truth: these read the shader and file lists from them.

You need `clang-cl`, `lld-link`, `dxc`, Python 3, Wine, and the Windows SDK and C++ libraries as an
[xwin](https://github.com/Jake-Shadle/xwin) folder (`xwin --accept-license splat --output DIR`, then `XWIN_DIR=DIR`; the
default is cargo-xwin's cache). `umu-run` is needed to run the tests.

| Command | Result |
|---|---|
| `devtools/linux/make_ggx_table.py` | the GGX lighting table; optional, before the DLL. Needs `winetricks d3dcompiler_47` |
| `devtools/linux/build_dll.py` | `rhi/out/f4rhi.dll`, `f4rhi_test.exe`, `native_test.exe` |
| `devtools/linux/build_custom.sh GAME.exe` | `f4_decomp_exe-main/.local/Fallout4_custom.exe`, from your own plain-code 1.10.163 executable |
| `devtools/linux/build_rt_tests.py` | the ray tracing tests, in `rhi/out/rt` |
| `RT_ADAPTER=Radeon devtools/linux/run_rt_test.sh rt_test` | runs one through Proton (also `lights_test`, `refl_test`, `native_test`) |

- `DLSS_SDK`: NVIDIA's DLSS SDK. `FFX_SDK`: AMD's FidelityFX SDK, for FSR; without it the DLL is built without FSR.
- `F4RT_TOOLCHAIN`: folder that holds `vs2012/`, made by `tools/get_vs2012.py`. The executable also needs `f4_decomp_exe-main` beside this tree, as in the main README.
- `JOBS`: how many compilers run at once.
- NRD, NvAPI and XeSS are left out of the Linux build.
