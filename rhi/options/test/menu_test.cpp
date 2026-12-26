// Offline test of the options panel (rhi\options\options_menu.inl) without the game and WITHOUT showing a window:
// the value stepping is checked, and the panel is drawn into a memory bitmap saved as menu_test.bmp beside this
// program (argv[1]: the height of the game's window to draw for, default 2160). The window, its thread and the key
// reading are not exercised here.
#include <windows.h>
#include <stdarg.h>
#include <atomic>
#include <string>
#include "../options.h"

static HWND g_gameWindow;
static void Log(const char* fmt, ...) { va_list a; va_start(a, fmt); vprintf(fmt, a); va_end(a); printf("\n"); }
static bool EnvIs(const char*, const char*) { return false; }
static SHORT KeyDownState(int) { return 0; }
static int F4RHI_OptionSet(int index, const char* value) { return f4opt::Set(index, value); }
#include "../options_menu.inl"

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); ++g_fail; } } while (0)
static bool Stepped(const char* name, const char* now, int dir, const char* want)
{
    F4RhiOptionInfo in = {}; in.size = sizeof in; char to[f4opt::VALUE] = ""; if (!f4opt::Info(f4opt::IndexOf(name), &in)) return false;
    const bool moved = optmenu::Step(in, now, dir, to, sizeof to); return want ? moved && !strcmp(to, want) : !moved;
}

int main(int argc, char** argv)
{
    if (argc > 99) { OptionsMenuStart(); optmenu::Place(); }   // (referenced, never run here)
    CHECK(Stepped("F4RHI_SHADOWS", "0", 1, "1")); CHECK(Stepped("F4RHI_SHADOWS", "1", 1, nullptr)); CHECK(Stepped("F4RHI_SHADOWS", "1", -1, "0")); CHECK(Stepped("F4RHI_SHADOWS", "0", -1, nullptr));
    CHECK(Stepped("F4RHI_DLSS", "0", 1, "quality")); CHECK(Stepped("F4RHI_DLSS", "quality", 1, "balanced")); CHECK(Stepped("F4RHI_DLSS", "dlaa", 1, nullptr)); CHECK(Stepped("F4RHI_DLSS", "0", -1, nullptr));
    CHECK(Stepped("F4RHI_DLSS", "1", 1, "0"));   // a value from the environment that is not in the list: the first choice
    CHECK(Stepped("F4RHI_GODRAYS_SCALE", "20", 1, "21")); CHECK(Stepped("F4RHI_GODRAYS_SCALE", "100", 1, nullptr)); CHECK(Stepped("F4RHI_GODRAYS_SCALE", "0", -1, nullptr));
    CHECK(Stepped("F4RHI_LIGHTFILL_SCALE", "0.5", -1, "0.45")); CHECK(Stepped("F4RHI_REFLEXFPS", "", 1, "1")); CHECK(Stepped("F4RHI_HDR_PAPERWHITE", "995", 1, "1000"));
    // every stepped value must be one the store accepts
    for (int i = 0; i < f4opt::Count(); ++i) { F4RhiOptionInfo in = {}; in.size = sizeof in; f4opt::Info(i, &in); char v[f4opt::VALUE], to[f4opt::VALUE], clean[f4opt::VALUE]; f4opt::Get(i, v, sizeof v);
        for (int dir = -1; dir <= 1; dir += 2) if (optmenu::Step(in, v, dir, to, sizeof to)) CHECK(f4opt::Valid(f4opt::T().o[i], to, clean)); }

    // a picture: a few options changed as a session would, row 11 chosen
    f4opt::Apply() = [](int, const char*, const char*) { return true; };
    F4RHI_OptionSet(f4opt::IndexOf("F4RHI_DLSS"), "balanced"); F4RHI_OptionSet(f4opt::IndexOf("F4RHI_GODRAYS_SCALE"), "20"); F4RHI_OptionSet(f4opt::IndexOf("F4RHI_PIPBOYSCALE"), "1");
    optmenu::m.row = f4opt::IndexOf("F4RHI_GODRAYS_SCALE"); strcpy_s(optmenu::m.status, "F4RHI_GODRAYS_SCALE = 20: applied");
    const int height = argc > 1 ? atoi(argv[1]) : 2160, px = height / 72 < 14 ? 14 : height / 72; int w, h; optmenu::FontFor(px); optmenu::SizeFor(px, &w, &h);
    CHECK(h <= height);   // the panel fits the window it is drawn for
    BITMAPINFO bi = {}; bi.bmiHeader.biSize = sizeof bi.bmiHeader; bi.bmiHeader.biWidth = w; bi.bmiHeader.biHeight = h; bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 24; bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr; HDC dc = CreateCompatibleDC(nullptr); HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0); CHECK(dc && bmp && bits); if (!bits) return 1;
    HGDIOBJ old = SelectObject(dc, bmp); RECT rc = { 0, 0, w, h }; optmenu::Draw(dc, rc); GdiFlush(); SelectObject(dc, old);
    char path[MAX_PATH]; GetModuleFileNameA(nullptr, path, MAX_PATH); *(strrchr(path, '\\') + 1) = 0; strcat_s(path, "menu_test.bmp");
    const DWORD stride = ((DWORD)w * 3 + 3) & ~3u, size = stride * (DWORD)h; BITMAPFILEHEADER fh = {}; fh.bfType = 0x4d42; fh.bfOffBits = sizeof fh + sizeof bi.bmiHeader; fh.bfSize = fh.bfOffBits + size;
    FILE* f = nullptr; fopen_s(&f, path, "wb"); CHECK(f != nullptr); if (f) { fwrite(&fh, sizeof fh, 1, f); fwrite(&bi.bmiHeader, sizeof bi.bmiHeader, 1, f); fwrite(bits, size, 1, f); fclose(f); }
    printf("options menu test: %s; panel %d x %d for a window %d high, font %d px: %s\n", g_fail ? "FAILED" : "passed", w, h, height, px, path);
    return g_fail ? 1 : 0;
}
