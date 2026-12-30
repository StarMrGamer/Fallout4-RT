// Offline test of options\cards.inl with a real device: which denoiser this PC's card is offered. The DLL makes its device as in the game (a hidden
// window, nothing drawn), asks the maker's own library, and the options window's rows are compared with the answer. Without the game.
//   card_test.exe [ADAPTER [WORDS [EXPECTED [PICTURE]]]]
//     ADAPTER   part of an adapter's name (F4RHI_ADAPTER), "" for Windows' first      WORDS   as "options card" takes them ("amd": as if AMD had made it), "" for the card itself
//     EXPECTED  text the log line has to contain                                       PICTURE the Performance page is drawn into this .bmp
// The libraries are looked for beside this program: put AMD's, the stand-in (rt\test\build_ffx_mock.ps1) or none there.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <cstdio>
#include <share.h>
#include <string>
#include "../cards.h"

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); ++g_fail; } } while (0)

int main(int argc, char** argv)
{
    char path[MAX_PATH]; GetModuleFileNameA(nullptr, path, MAX_PATH); char* const file = strrchr(path, '\\') + 1; const size_t room = MAX_PATH - (file - path); strcpy_s(file, room, "f4rhi.log"); const std::string logPath = path; DeleteFileA(path); strcpy_s(file, room, "f4rhi.dll");
    const char* const env[][2] = { { "F4RHI_MODE", "native" }, { "F4RHI_DEFAULTS", "1" }, { "F4RHI_INI", "0" }, { "F4RHI_BACKGROUND", "1" }, { "F4RHI_HDR", "0" }, { "F4RHI_FG", "0" }, { "F4RHI_OPTIONS_INGAME", "1" }, { "F4RHI_OPTIONS_WINDOW", "2" } }; for (const auto& e : env) SetEnvironmentVariableA(e[0], e[1]);
    if (argc > 1 && argv[1][0]) SetEnvironmentVariableA("F4RHI_ADAPTER", argv[1]);
    WNDCLASSA wc = {}; wc.lpfnWndProc = DefWindowProcA; wc.hInstance = GetModuleHandleA(nullptr); wc.lpszClassName = "f4rhi_card_test"; RegisterClassA(&wc); HWND w = CreateWindowA(wc.lpszClassName, "f4rhi card test", WS_OVERLAPPEDWINDOW, 0, 0, 1280, 720, nullptr, nullptr, wc.hInstance, nullptr);
    HMODULE dll = LoadLibraryA(path); if (!dll) { printf("FAIL: %s did not load (error %lu)\n", path, GetLastError()); return 1; }
    using CreateFn = HRESULT (__stdcall*)(IDXGIAdapter*, D3D_DRIVER_TYPE, HMODULE, UINT, const D3D_FEATURE_LEVEL*, UINT, UINT, const DXGI_SWAP_CHAIN_DESC*, IDXGISwapChain**, ID3D11Device**, D3D_FEATURE_LEVEL*, ID3D11DeviceContext**);
    auto create = reinterpret_cast<CreateFn>(GetProcAddress(dll, "F4RHI_CreateDeviceAndSwapChain")); auto word = reinterpret_cast<int (__cdecl*)(const char*)>(GetProcAddress(dll, "F4RHI_OptionsWindowTest")); auto find = reinterpret_cast<int (__cdecl*)(const char*)>(GetProcAddress(dll, "F4RHI_OptionFind"));
    if (!create || !word || !find) { printf("FAIL: an export is missing\n"); return 1; }
    IDXGIFactory* factory = nullptr; IDXGIAdapter* adapter = nullptr; if (FAILED(CreateDXGIFactory(IID_PPV_ARGS(&factory))) || FAILED(factory->EnumAdapters(0, &adapter))) { printf("FAIL: no adapter\n"); return 1; }
    DXGI_SWAP_CHAIN_DESC d = {}; d.BufferCount = 2; d.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM; d.BufferDesc.Width = 1280; d.BufferDesc.Height = 720; d.BufferUsage = 0x430; d.OutputWindow = w; d.SampleDesc.Count = 1; d.Windowed = 1; d.Flags = 2;
    IDXGISwapChain* sc = nullptr; ID3D11Device* dev = nullptr; ID3D11DeviceContext* imm = nullptr; D3D_FEATURE_LEVEL level = {}; const HRESULT hr = create(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0, 7, &d, &sc, &dev, &level, &imm);
    if (FAILED(hr) || !dev) { printf("FAIL: no device (0x%08lx)\n", hr); return 1; }
    CHECK(word("open")); if (argc > 2 && argv[2][0]) CHECK(word((std::string("card ") + argv[2]).c_str()));
    // the log's last word on it
    std::string line; { char t[1024]; if (FILE* f = _fsopen(logPath.c_str(), "rb", _SH_DENYNO)) { while (fgets(t, sizeof t, f)) if (const char* p = strstr(t, "denoisers for this card")) line = p; fclose(f); } } while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) line.pop_back();
    printf("%s\n", line.empty() ? "(no line in the log)" : line.c_str()); CHECK(!line.empty()); if (argc > 3 && argv[3][0] && line.find(argv[3]) == std::string::npos) { printf("FAIL: expected \"%s\"\n", argv[3]); ++g_fail; }
    if (argc > 4) { CHECK(word("page 4")); CHECK(word((std::string("picture ") + argv[4]).c_str())); }
    printf("card test: %s\n", g_fail ? "FAILED" : "passed"); fflush(stdout); TerminateProcess(GetCurrentProcess(), g_fail ? 1 : 0); return 0;   // (at once: nothing here is worth an orderly end)
}
