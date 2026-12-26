// f4shadertest - runs several compiled variants (DXBC or DXIL) of one shader on identical inputs
// with Direct3D 12 and compares their outputs. No window, no swap chain. See README.md.
#define NOMINMAX
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <cmath>
#include <cfloat>
#include <string>
#include <vector>
#include <memory>
#include <algorithm>
#include <fstream>
#include <unordered_set>
#include <set>

using Microsoft::WRL::ComPtr;

// ---------------------------------------------------------------- errors
struct HrError { HRESULT hr; std::string what; };      // a D3D call failed (device may be removed)
struct CaseError { std::string what; };                // bad case / file problem, GPU state untouched or clean
struct DeviceLost { HRESULT reason; };
struct Timeout {};
struct SoOverflow { std::string what; };               // stage tess: more primitives than the stream-output buffer holds

static void Chk(HRESULT hr, const char* what) { if (FAILED(hr)) throw HrError{ hr, what }; }

static std::string Fmt(const char* f, ...) {
    char b[1024]; va_list a; va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a); return b;
}

// ---------------------------------------------------------------- crash reporting
// A fault (in this program or inside the driver, on any thread) writes the faulting module + offset, a
// module-relative stack and the running case / variant / phase to stderr and to <out>.crashlog.
// An unhandled one also writes a one-line summary to <out>.lastcrash and ends the process with the
// exception code; the supervisor (see Supervise) then restarts the run with --resume.
static char g_crashLogPath[1024], g_lastCrashPath[1024];
static char g_curCase[256] = "-", g_curVariant[128] = "-";
static const char* volatile g_phase = "startup";
static DWORD g_mainThread = 0;
static volatile LONG g_crashLock = 0;
static void* volatile g_lastReported = nullptr;
static char g_lastSummary[1024];
static int g_attempt = 1;

static void SetCur(const char* cs, const char* var) {
    if (cs) strncpy_s(g_curCase, cs, _TRUNCATE);
    strncpy_s(g_curVariant, var ? var : "-", _TRUNCATE);
}
static int DescribeAddr(char* b, size_t n, const void* addr) {
    HMODULE m = nullptr; char path[MAX_PATH] = "";
    if (addr && GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)addr, &m) && m) {
        GetModuleFileNameA(m, path, sizeof path);
        const char* base = strrchr(path, '\\'); base = base ? base + 1 : path;
        return _snprintf_s(b, n, _TRUNCATE, "%s+0x%llX", base, (unsigned long long)((uintptr_t)addr - (uintptr_t)m));
    }
    return _snprintf_s(b, n, _TRUNCATE, "<no module>+0x%llX", (unsigned long long)(uintptr_t)addr);
}
static void AppendFile(const char* path, const char* text, bool truncate) {
    if (!path[0]) return;
    HANDLE h = CreateFileA(path, truncate ? GENERIC_WRITE : FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
        truncate ? CREATE_ALWAYS : OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD w = 0; WriteFile(h, text, (DWORD)strlen(text), &w, nullptr); FlushFileBuffers(h); CloseHandle(h);
}
static void WriteCrashReport(EXCEPTION_POINTERS* ep, const char* kind) {
    static volatile DWORD owner = 0;
    if (owner == GetCurrentThreadId()) return;            // a fault inside this function (stack walk): do not recurse
    while (InterlockedCompareExchange(&g_crashLock, 1, 0) != 0) Sleep(1);
    owner = GetCurrentThreadId();
    static char buf[16384]; size_t n = 0;
    auto add = [&](const char* f, ...) {
        if (n >= sizeof buf - 1) return;
        va_list a; va_start(a, f); int k = _vsnprintf_s(buf + n, sizeof buf - n, _TRUNCATE, f, a); va_end(a);
        n = k < 0 ? sizeof buf - 1 : n + k;
    };
    const EXCEPTION_RECORD* er = ep->ExceptionRecord;
    char where[400]; DescribeAddr(where, sizeof where, er->ExceptionAddress);
    char acc[128] = "";
    if ((er->ExceptionCode == EXCEPTION_ACCESS_VIOLATION || er->ExceptionCode == EXCEPTION_IN_PAGE_ERROR) && er->NumberParameters >= 2)
        _snprintf_s(acc, sizeof acc, _TRUNCATE, " %s address 0x%llX", er->ExceptionInformation[0] == 0 ? "reading" : er->ExceptionInformation[0] == 1 ? "writing" : "executing",
            (unsigned long long)er->ExceptionInformation[1]);
    DWORD tid = GetCurrentThreadId();
    _snprintf_s(g_lastSummary, sizeof g_lastSummary, _TRUNCATE, "exception 0x%08lX in %s%s, %s thread, variant %s, phase %s",
        er->ExceptionCode, where, acc, tid == g_mainThread ? "main" : "other", g_curVariant, g_phase);
    add("=== f4shadertest %s exception 0x%08lX at %s%s\n    case %s  variant %s  phase %s  attempt %d  thread %lu (%s)  pid %lu\n", kind, er->ExceptionCode, where, acc,
        g_curCase, g_curVariant, g_phase, g_attempt, tid, tid == g_mainThread ? "main" : "not the main thread", GetCurrentProcessId());
    __try {
        CONTEXT ctx = *ep->ContextRecord;
        for (int i = 0; i < 40 && ctx.Rip; ++i) {
            char a[400]; DescribeAddr(a, sizeof a, (void*)ctx.Rip);
            add("    #%02d %s\n", i, a);
            DWORD64 base = 0; PRUNTIME_FUNCTION fn = RtlLookupFunctionEntry(ctx.Rip, &base, nullptr);
            if (!fn) {                                   // leaf function: the return address is at [rsp]
                if (!ctx.Rsp) break;
                ctx.Rip = *(DWORD64*)ctx.Rsp; ctx.Rsp += 8;
            } else {
                void* hd = nullptr; DWORD64 ef = 0;
                RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, ctx.Rip, fn, &ctx, &hd, &ef, nullptr);
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { add("    (stack walk faulted)\n"); }
    fputs(buf, stderr); fflush(stderr);
    AppendFile(g_crashLogPath, buf, false);
    g_lastReported = er->ExceptionAddress;
    owner = 0;
    InterlockedExchange(&g_crashLock, 0);
}
static LONG CALLBACK FirstChance(EXCEPTION_POINTERS* ep) {
    switch (ep->ExceptionRecord->ExceptionCode) {
    case EXCEPTION_ACCESS_VIOLATION: case EXCEPTION_IN_PAGE_ERROR: case EXCEPTION_ILLEGAL_INSTRUCTION: case EXCEPTION_PRIV_INSTRUCTION:
    case EXCEPTION_INT_DIVIDE_BY_ZERO: case EXCEPTION_ARRAY_BOUNDS_EXCEEDED: case 0xC0000374: case 0xC0000409:
        WriteCrashReport(ep, "first-chance"); break;
    default: break;
    }
    return EXCEPTION_CONTINUE_SEARCH;
}
static LONG WINAPI Unhandled(EXCEPTION_POINTERS* ep) {
    DWORD code = ep->ExceptionRecord->ExceptionCode;
    if (g_lastReported != ep->ExceptionRecord->ExceptionAddress) WriteCrashReport(ep, "unhandled");
    char line[1400]; _snprintf_s(line, sizeof line, _TRUNCATE, "%s\t%s\n", g_curCase, g_lastSummary);
    AppendFile(g_lastCrashPath, line, true);
    _snprintf_s(line, sizeof line, _TRUNCATE, "=== unhandled: process ends with code 0x%08lX (case %s)\n", code, g_curCase);
    fputs(line, stderr); fflush(stderr); AppendFile(g_crashLogPath, line, false);
    TerminateProcess(GetCurrentProcess(), code);
    return EXCEPTION_EXECUTE_HANDLER;
}
static void InstallCrashHandlers(const std::string& out) {
    strncpy_s(g_crashLogPath, (out + ".crashlog").c_str(), _TRUNCATE);
    strncpy_s(g_lastCrashPath, (out + ".lastcrash").c_str(), _TRUNCATE);
    g_mainThread = GetCurrentThreadId();
    AddVectoredExceptionHandler(1, FirstChance);
    SetUnhandledExceptionFilter(Unhandled);
}

// ---------------------------------------------------------------- case description
enum Stage { ST_PS, ST_VS, ST_CS, ST_TESS };
enum Ty { T_FLOAT, T_UNORM, T_UINT, T_SINT, T_DEPTH, T_FLOAT1, T_UINT1, T_SINT1 };
enum Kind { K_BUFFER, K_1D, K_1DARRAY, K_2D, K_2DARRAY, K_2DMS, K_3D, K_CUBE, K_CUBEARRAY, K_RAW, K_STRUCT };
enum Fill { F_HALF, F_F32, F_UNORM8, F_U32, F_S32 };
enum Cmp { C_F32, C_F32LOOSE, C_U32, C_I32, C_U8 };

struct IaElem { std::string sem; UINT idx; Ty type; };
struct SoEntry { std::string sem; UINT idx, start, ncomp; Ty type; };
struct Target { UINT slot; Ty type; };
struct CbDecl { UINT reg; std::vector<uint8_t> data; };
struct ResDecl { UINT reg = 0; Kind kind = K_2D; Ty type = T_FLOAT; UINT stride = 0, count = 0, seed = 0; };
struct SmpDecl { UINT reg; int kind; };   // 0 linear 1 point 2 cmp
struct Variant { std::string name, path, path2; };    // path2: domain shader (stage tess; path is the hull shader)

struct Case {
    std::string id; Stage stage = ST_PS; bool haveStage = false;
    std::vector<Variant> variants;
    std::vector<std::string> feeders, pixels;
    UINT controlPoints = 0, soVertsPerPrim = 0, soMax = 0; bool raster = false;     // stage tess
    std::vector<IaElem> ia; UINT nverts = 0; std::vector<uint8_t> vdata; bool haveVertices = false;
    std::vector<Target> targets; bool depth = false; UINT w = 16, h = 16; UINT instances = 1;
    std::vector<SoEntry> so;
    UINT dispatch[3] = { 1, 1, 1 }; bool haveDispatch = false;
    std::vector<CbDecl> cbs; std::vector<ResDecl> srvs, uavs; std::vector<SmpDecl> smps;
    std::string parseError;
};

struct FormatInfo { DXGI_FORMAT fmt; Fill fill; UINT bpe; Cmp cmp; };

static FormatInfo GetFormat(Ty t, bool uav) {
    switch (t) {
    case T_FLOAT:  return uav ? FormatInfo{ DXGI_FORMAT_R32G32B32A32_FLOAT, F_F32, 16, C_F32 }
                              : FormatInfo{ DXGI_FORMAT_R16G16B16A16_FLOAT, F_HALF, 8, C_F32 };
    case T_UNORM:  return { DXGI_FORMAT_R8G8B8A8_UNORM, F_UNORM8, 4, C_U8 };
    case T_UINT:   return { DXGI_FORMAT_R32G32B32A32_UINT, F_U32, 16, C_U32 };
    case T_SINT:   return { DXGI_FORMAT_R32G32B32A32_SINT, F_S32, 16, C_I32 };
    case T_UINT1:  return { DXGI_FORMAT_R32_UINT, F_U32, 4, C_U32 };
    case T_SINT1:  return { DXGI_FORMAT_R32_SINT, F_S32, 4, C_I32 };
    default:       return { DXGI_FORMAT_R32_FLOAT, F_F32, 4, C_F32 };   // depth, float1
    }
}
// raw and structured buffers: the type only selects the fill pattern and the comparison
static FormatInfo GetByteFormat(Ty t) {
    switch (t) {
    case T_UNORM: return { DXGI_FORMAT_UNKNOWN, F_UNORM8, 4, C_U8 };
    case T_UINT: case T_UINT1: return { DXGI_FORMAT_UNKNOWN, F_U32, 4, C_U32 };
    case T_SINT: case T_SINT1: return { DXGI_FORMAT_UNKNOWN, F_S32, 4, C_I32 };
    default: return { DXGI_FORMAT_UNKNOWN, F_F32, 4, C_F32LOOSE };
    }
}
static FormatInfo InfoFor(const ResDecl& d, bool uav) {
    return (d.kind == K_RAW || d.kind == K_STRUCT) ? GetByteFormat(d.type) : GetFormat(d.type, uav);
}

// ---------------------------------------------------------------- PRNG fill
static uint16_t HalfFromK1024(uint32_t k) {      // k/1024, exactly representable
    if (!k) return 0;
    int p = 9; while (!(k & (1u << p))) --p;
    return (uint16_t)(((p - 10 + 15) << 10) | ((k - (1u << p)) << (10 - p)));
}
static std::vector<uint8_t> Generate(uint32_t seed, Fill fill, size_t bytes) {
    std::vector<uint8_t> v(bytes, 0);
    uint32_t x = seed ? seed : 0x9E3779B9u;
    auto next = [&]() { x ^= x << 13; x ^= x >> 17; x ^= x << 5; return x; };
    size_t i = 0;
    switch (fill) {
    case F_HALF:   for (; i + 2 <= bytes; i += 2) { uint16_t h = HalfFromK1024(next() >> 22); memcpy(&v[i], &h, 2); } break;
    case F_F32:    for (; i + 4 <= bytes; i += 4) { float f = (float)(next() >> 8) * (1.0f / 16777216.0f); memcpy(&v[i], &f, 4); } break;
    case F_UNORM8: for (; i < bytes; ++i) v[i] = (uint8_t)(next() >> 24); break;
    case F_U32:    for (; i + 4 <= bytes; i += 4) { uint32_t u = next() >> 24; memcpy(&v[i], &u, 4); } break;
    case F_S32:    for (; i + 4 <= bytes; i += 4) { int32_t s = (int32_t)(next() >> 24) - 128; memcpy(&v[i], &s, 4); } break;
    }
    return v;
}

// ---------------------------------------------------------------- parsing
static std::vector<std::string> Split(const std::string& s) {
    std::vector<std::string> t; size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && isspace((unsigned char)s[i])) ++i;
        size_t j = i; while (j < s.size() && !isspace((unsigned char)s[j])) ++j;
        if (j > i) t.push_back(s.substr(i, j - i));
        i = j;
    }
    return t;
}
static std::string Trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && isspace((unsigned char)s[a])) ++a;
    while (b > a && isspace((unsigned char)s[b - 1])) --b;
    return s.substr(a, b - a);
}
// the rest of the line after n whitespace-separated tokens
static std::string RestAfter(const std::string& s, int n) {
    size_t i = 0;
    for (int k = 0; k < n; ++k) {
        while (i < s.size() && isspace((unsigned char)s[i])) ++i;
        while (i < s.size() && !isspace((unsigned char)s[i])) ++i;
    }
    return Trim(s.substr(i));
}
static bool ParseU(const std::string& s, UINT& v) {
    if (s.empty()) return false;
    char* e = nullptr; unsigned long long x = strtoull(s.c_str(), &e, 0);
    if (*e || x > 0xFFFFFFFFull) return false;
    v = (UINT)x; return true;
}
static bool ParseHex(const std::string& s, std::vector<uint8_t>& out) {
    if (s.size() & 1) return false;
    out.resize(s.size() / 2);
    auto nib = [](char c) -> int { if (c >= '0' && c <= '9') return c - '0'; c |= 0x20; if (c >= 'a' && c <= 'f') return c - 'a' + 10; return -1; };
    for (size_t i = 0; i < out.size(); ++i) {
        int a = nib(s[2 * i]), b = nib(s[2 * i + 1]);
        if (a < 0 || b < 0) return false;
        out[i] = (uint8_t)(a * 16 + b);
    }
    return true;
}
static bool ParseTy(const std::string& s, Ty& t, bool basicOnly) {
    static const char* n[] = { "float", "unorm", "uint", "sint", "depth", "float1", "uint1", "sint1" };
    for (int i = 0; i < 8; ++i) if (s == n[i]) {
        if (basicOnly && !(i == T_FLOAT || i == T_UINT || i == T_SINT)) return false;
        t = (Ty)i; return true;
    }
    return false;
}
static bool ParseKind(const std::string& s, Kind& k, bool uav) {
    static const char* n[] = { "buffer", "1d", "1darray", "2d", "2darray", "2dms", "3d", "cube", "cubearray", "raw", "struct" };
    for (int i = 0; i < 11; ++i) if (s == n[i]) {
        if (uav && (i == K_2DMS || i == K_CUBE || i == K_CUBEARRAY || i == K_1DARRAY)) return false;
        if (!uav && (i == K_RAW || i == K_STRUCT)) return false;
        k = (Kind)i; return true;
    }
    return false;
}

static bool ParseCases(const std::string& path, std::vector<Case>& cases, std::string& err) {
    std::ifstream f(path, std::ios::binary);
    if (!f) { err = "cannot open case file " + path; return false; }
    std::string line; int ln = 0; bool in = false; Case c;
    while (std::getline(f, line)) {
        ++ln;
        std::string s = Trim(line);
        if (s.empty() || s[0] == '#' || s.compare(0, 3, "---") == 0) continue;
        std::vector<std::string> t = Split(s);
        const std::string& k = t[0];
        if (k == "case") {
            if (in) { c.parseError = c.parseError.empty() ? Fmt("line %d: missing 'end'", ln) : c.parseError; cases.push_back(c); }
            c = Case(); in = true;
            if (t.size() != 2) { c.id = t.size() > 1 ? t[1] : Fmt("line%d", ln); c.parseError = Fmt("line %d: case needs one id", ln); }
            else c.id = t[1];
            continue;
        }
        if (!in) { fprintf(stderr, "warning: line %d outside a case ignored\n", ln); continue; }
        if (k == "end") { cases.push_back(c); in = false; continue; }
        if (!c.parseError.empty()) continue;
        auto bad = [&](const char* why) { c.parseError = Fmt("line %d: %s: %s", ln, k.c_str(), why); };
        size_t n = t.size();
        if (k == "stage") {
            if (n != 2) bad("syntax");
            else if (t[1] == "ps") c.stage = ST_PS; else if (t[1] == "vs") c.stage = ST_VS; else if (t[1] == "cs") c.stage = ST_CS;
            else if (t[1] == "tess") c.stage = ST_TESS;
            else bad("unknown stage");
            c.haveStage = true;
        } else if (k == "variant") {
            if (n < 3) bad("syntax");
            else {
                // stage tess: "<hull shader path> | <domain shader path>" (a file name cannot contain |)
                std::string rest = RestAfter(s, 2); size_t bar = rest.find('|');
                if (bar == std::string::npos) c.variants.push_back({ t[1], rest, "" });
                else {
                    Variant v{ t[1], Trim(rest.substr(0, bar)), Trim(rest.substr(bar + 1)) };
                    if (v.path.empty() || v.path2.empty()) bad("syntax (<hs path> | <ds path>)"); else c.variants.push_back(v);
                }
            }
        } else if (k == "feeder") {
            if (n < 2) bad("syntax"); else c.feeders.push_back(RestAfter(s, 1));
        } else if (k == "pixel") {
            if (n < 2) bad("syntax"); else c.pixels.push_back(RestAfter(s, 1));
        } else if (k == "controlpoints") {
            if (n != 2 || !ParseU(t[1], c.controlPoints) || c.controlPoints < 1 || c.controlPoints > 32) bad("syntax or out of range (1..32)");
        } else if (k == "topology") {
            if (n != 2) bad("syntax");
            else if (t[1] == "point") c.soVertsPerPrim = 1; else if (t[1] == "line") c.soVertsPerPrim = 2; else if (t[1] == "triangle") c.soVertsPerPrim = 3;
            else bad("point, line or triangle expected");
        } else if (k == "somax") {
            if (n != 2 || !ParseU(t[1], c.soMax) || !c.soMax) bad("syntax");
        } else if (k == "raster") {
            if (n != 3 || !ParseU(t[1], c.w) || !ParseU(t[2], c.h) || !c.w || !c.h || c.w > 2048 || c.h > 2048) bad("syntax or out of range (1..2048)");
            else c.raster = true;
        } else if (k == "ia") {
            IaElem e; if (n != 4 || !ParseU(t[2], e.idx) || !ParseTy(t[3], e.type, true)) bad("syntax"); else { e.sem = t[1]; c.ia.push_back(e); }
        } else if (k == "vertices") {
            if (n < 2 || n > 3 || !ParseU(t[1], c.nverts) || (n == 3 && !ParseHex(t[2], c.vdata))) bad("syntax");
            c.haveVertices = true;
        } else if (k == "target") {
            Target e; if (n != 3 || !ParseU(t[1], e.slot) || !ParseTy(t[2], e.type, true) || e.slot > 7) bad("syntax"); else c.targets.push_back(e);
        } else if (k == "depth") {
            UINT v; if (n != 2 || !ParseU(t[1], v) || v > 1) bad("syntax"); else c.depth = v != 0;
        } else if (k == "size") {
            if (n != 3 || !ParseU(t[1], c.w) || !ParseU(t[2], c.h) || !c.w || !c.h || c.w > 2048 || c.h > 2048) bad("syntax or out of range (1..2048)");
        } else if (k == "instances") {
            if (n != 2 || !ParseU(t[1], c.instances) || !c.instances) bad("syntax");
        } else if (k == "so") {
            SoEntry e; if (n != 6 || !ParseU(t[2], e.idx) || !ParseU(t[3], e.start) || !ParseU(t[4], e.ncomp) || !ParseTy(t[5], e.type, true) ||
                e.ncomp < 1 || e.start + e.ncomp > 4) bad("syntax"); else { e.sem = t[1]; c.so.push_back(e); }
        } else if (k == "dispatch") {
            if (n != 4 || !ParseU(t[1], c.dispatch[0]) || !ParseU(t[2], c.dispatch[1]) || !ParseU(t[3], c.dispatch[2])) bad("syntax");
            c.haveDispatch = true;
        } else if (k == "cb") {
            CbDecl e; if (n != 3 || !ParseU(t[1], e.reg) || !ParseHex(t[2], e.data) || e.data.empty() || e.data.size() > 65536) bad("syntax or size (1..65536 bytes)");
            else c.cbs.push_back(std::move(e));
        } else if (k == "tex") {
            ResDecl e; if (n != 5 || !ParseU(t[1], e.reg) || !ParseKind(t[2], e.kind, false) || !ParseTy(t[3], e.type, false) || !ParseU(t[4], e.seed)) bad("syntax");
            else c.srvs.push_back(e);
        } else if (k == "rawbuf") {
            ResDecl e; e.kind = K_RAW; e.type = T_FLOAT;
            if (n < 4 || n > 5 || !ParseU(t[1], e.reg) || !ParseU(t[2], e.count) || !ParseU(t[3], e.seed) || (n == 5 && !ParseTy(t[4], e.type, false)) ||
                !e.count || e.count > (1u << 24)) bad("syntax");
            else c.srvs.push_back(e);
        } else if (k == "structbuf") {
            ResDecl e; e.kind = K_STRUCT; e.type = T_FLOAT;
            if (n < 5 || n > 6 || !ParseU(t[1], e.reg) || !ParseU(t[2], e.stride) || !ParseU(t[3], e.count) || !ParseU(t[4], e.seed) ||
                (n == 6 && !ParseTy(t[5], e.type, false)) || !e.stride || (e.stride & 3) || e.stride > 2048 || !e.count || e.count > (1u << 20)) bad("syntax (stride must be a multiple of 4, <= 2048)");
            else c.srvs.push_back(e);
        } else if (k == "smp") {
            SmpDecl e{}; if (n != 3 || !ParseU(t[1], e.reg)) bad("syntax");
            else if (t[2] == "linear") e.kind = 0; else if (t[2] == "point") e.kind = 1; else if (t[2] == "cmp") e.kind = 2; else bad("unknown sampler");
            if (c.parseError.empty()) c.smps.push_back(e);
        } else if (k == "uav") {
            ResDecl e; if (n != 7 || !ParseU(t[1], e.reg) || !ParseKind(t[2], e.kind, true) || !ParseTy(t[3], e.type, false) ||
                !ParseU(t[4], e.stride) || !ParseU(t[5], e.count) || !ParseU(t[6], e.seed)) bad("syntax");
            else if ((e.kind == K_BUFFER || e.kind == K_RAW || e.kind == K_STRUCT) && (!e.count || e.count > (1u << 24))) bad("count out of range");
            else if (e.kind == K_STRUCT && (!e.stride || (e.stride & 3) || e.stride > 2048)) bad("stride must be a multiple of 4, <= 2048");
            else c.uavs.push_back(e);
        } else bad("unknown directive");
    }
    if (in) { if (c.parseError.empty()) c.parseError = "missing 'end' at end of file"; cases.push_back(c); }
    return true;
}

static void Validate(const Case& c) {
    if (!c.parseError.empty()) throw CaseError{ c.parseError };
    if (!c.haveStage) throw CaseError{ "no stage" };
    if (c.variants.size() < 2) throw CaseError{ "fewer than 2 variants" };
    std::set<std::string> names;
    for (auto& v : c.variants) if (!names.insert(v.name).second) throw CaseError{ "duplicate variant name " + v.name };
    auto dup = [](std::vector<UINT> r) { std::sort(r.begin(), r.end()); return std::adjacent_find(r.begin(), r.end()) != r.end(); };
    std::vector<UINT> r;
    for (auto& x : c.cbs) r.push_back(x.reg); if (dup(r)) throw CaseError{ "duplicate cb register" }; r.clear();
    for (auto& x : c.srvs) r.push_back(x.reg); if (dup(r)) throw CaseError{ "duplicate t register" }; r.clear();
    for (auto& x : c.uavs) r.push_back(x.reg); if (dup(r)) throw CaseError{ "duplicate u register" }; r.clear();
    for (auto& x : c.smps) r.push_back(x.reg); if (dup(r)) throw CaseError{ "duplicate s register" }; r.clear();
    for (auto& x : c.targets) r.push_back(x.slot); if (dup(r)) throw CaseError{ "duplicate target slot" };
    if (c.cbs.size() > 24) throw CaseError{ "too many constant buffers (max 24)" };
    if (c.stage == ST_CS) {
        if (!c.haveDispatch) throw CaseError{ "compute case without dispatch" };
        return;
    }
    if (!c.haveVertices || !c.nverts) throw CaseError{ "no vertices" };
    if (c.ia.size() > 32) throw CaseError{ "too many ia elements" };
    if (c.vdata.size() != (size_t)c.nverts * 16 * c.ia.size())
        throw CaseError{ Fmt("vertices: %zu bytes given, %zu expected (count*16*ia)", c.vdata.size(), (size_t)c.nverts * 16 * c.ia.size()) };
    for (auto& v : c.variants) if ((c.stage == ST_TESS) != !v.path2.empty())
        throw CaseError{ c.stage == ST_TESS ? "tess variant " + v.name + " needs <hs path> | <ds path>" : "variant " + v.name + ": two paths are for stage tess only" };
    if (c.stage == ST_PS) {
        if (c.feeders.empty()) throw CaseError{ "pixel case without feeder" };
    } else if (c.stage == ST_TESS) {
        if (c.feeders.empty()) throw CaseError{ "tess case without feeder" };
        if (!c.controlPoints) throw CaseError{ "tess case without controlpoints" };
        if (c.nverts % c.controlPoints) throw CaseError{ "vertices: count is not a multiple of controlpoints" };
        if (!c.soVertsPerPrim) throw CaseError{ "tess case without topology" };
        if (c.so.empty()) throw CaseError{ "tess case without so entries" };
        if (c.so.size() > 64) throw CaseError{ "too many so entries" };
        if (c.raster && c.pixels.empty()) throw CaseError{ "raster without pixel shader (pixel <path>)" };
        if (!c.targets.empty() || c.depth) throw CaseError{ "target / depth are not used by stage tess (see raster)" };
        if ((uint64_t)(c.nverts / c.controlPoints) * c.instances > 4096) throw CaseError{ "too many patches (max 4096 including instances)" };
    } else {
        if (c.so.empty()) throw CaseError{ "vertex case without so entries" };
        if (c.so.size() > 64) throw CaseError{ "too many so entries" };
        if ((uint64_t)c.nverts * c.instances > (1u << 22)) throw CaseError{ "too many vertices" };
    }
}

static bool ReadFile(const std::string& path, std::vector<uint8_t>& out) {
    FILE* f = nullptr; if (fopen_s(&f, path.c_str(), "rb") || !f) return false;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    out.resize(n > 0 ? n : 0);
    bool ok = n > 0 && fread(out.data(), 1, n, f) == (size_t)n;
    fclose(f); return ok;
}

// 1 = container with a DXIL part, 0 = DXBC container without one, -1 = not a container
static int ContainerKind(const std::vector<uint8_t>& b) {
    if (b.size() < 32 || memcmp(b.data(), "DXBC", 4)) return -1;
    uint32_t parts; memcpy(&parts, &b[28], 4);
    if (parts > 64 || 32 + (size_t)parts * 4 > b.size()) return -1;
    for (uint32_t i = 0; i < parts; ++i) {
        uint32_t off; memcpy(&off, &b[32 + i * 4], 4);
        if ((size_t)off + 8 > b.size()) return -1;
        if (!memcmp(&b[off], "DXIL", 4)) return 1;
    }
    return 0;
}

// ---------------------------------------------------------------- GPU
struct Gpu {
    std::string adapterSub; bool debug = false, gbv = false; DWORD timeoutMs = 20000;
    ComPtr<IDXGIFactory4> factory; ComPtr<IDXGIAdapter1> adapter; ComPtr<ID3D12Device> dev;
    ComPtr<ID3D12CommandQueue> queue; ComPtr<ID3D12CommandAllocator> alloc; ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Fence> fence; HANDLE ev = nullptr; UINT64 fv = 0; std::string desc;

    void Destroy() {
        list.Reset(); alloc.Reset(); fence.Reset(); queue.Reset(); dev.Reset(); adapter.Reset(); factory.Reset();
        if (ev) { CloseHandle(ev); ev = nullptr; }
    }
    bool Create(std::string& err) {
        Destroy();
        if (debug) {
            ComPtr<ID3D12Debug> dbg;
            if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&dbg)))) {
                dbg->EnableDebugLayer();
                ComPtr<ID3D12Debug1> d1; if (gbv && SUCCEEDED(dbg.As(&d1))) d1->SetEnableGPUBasedValidation(TRUE);
            }
            else fprintf(stderr, "note: D3D12 debug layer not available\n");
        }
        HRESULT hr = CreateDXGIFactory1(IID_PPV_ARGS(&factory));
        if (FAILED(hr)) { err = Fmt("CreateDXGIFactory1 0x%08X", (unsigned)hr); return false; }
        std::string want = adapterSub; for (auto& ch : want) ch = (char)toupper((unsigned char)ch);
        std::string seen;
        if (want == "WARP") {
            hr = factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter));
            if (FAILED(hr)) { err = Fmt("EnumWarpAdapter 0x%08X", (unsigned)hr); return false; }
        } else {
            for (UINT i = 0;; ++i) {
                ComPtr<IDXGIAdapter1> a;
                if (factory->EnumAdapters1(i, &a) == DXGI_ERROR_NOT_FOUND) break;
                DXGI_ADAPTER_DESC1 d; a->GetDesc1(&d);
                char name[256]; WideCharToMultiByte(CP_UTF8, 0, d.Description, -1, name, sizeof name, nullptr, nullptr);
                seen += std::string(" [") + name + "]";
                std::string up = name; for (auto& ch : up) ch = (char)toupper((unsigned char)ch);
                if (up.find(want) != std::string::npos) { adapter = a; break; }
            }
            if (!adapter) { err = "no adapter matching '" + adapterSub + "'; adapters:" + seen; return false; }
        }
        DXGI_ADAPTER_DESC1 d; adapter->GetDesc1(&d);
        char name[256]; WideCharToMultiByte(CP_UTF8, 0, d.Description, -1, name, sizeof name, nullptr, nullptr);
        desc = name;
        hr = D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&dev));
        if (FAILED(hr)) { err = Fmt("D3D12CreateDevice 0x%08X", (unsigned)hr); return false; }
        D3D12_COMMAND_QUEUE_DESC q{}; q.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        if (FAILED(hr = dev->CreateCommandQueue(&q, IID_PPV_ARGS(&queue))) ||
            FAILED(hr = dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc))) ||
            FAILED(hr = dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc.Get(), nullptr, IID_PPV_ARGS(&list))) ||
            FAILED(hr = dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)))) {
            err = Fmt("device object creation 0x%08X", (unsigned)hr); return false;
        }
        fv = 0; ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        return true;
    }
    // close, execute, wait (bounded), reopen the command list
    void Submit() {
        Chk(list->Close(), "CommandList::Close");
        ID3D12CommandList* l[] = { list.Get() };
        queue->ExecuteCommandLists(1, l);
        ++fv;
        Chk(queue->Signal(fence.Get(), fv), "Queue::Signal");
        Chk(fence->SetEventOnCompletion(fv, ev), "SetEventOnCompletion");
        DWORD t0 = GetTickCount();
        for (;;) {
            if (WaitForSingleObject(ev, 250) == WAIT_OBJECT_0) break;
            HRESULT r = dev->GetDeviceRemovedReason();
            if (r != S_OK) throw DeviceLost{ r };
            if (GetTickCount() - t0 > timeoutMs) throw Timeout{};
        }
        HRESULT r = dev->GetDeviceRemovedReason();
        if (r != S_OK) throw DeviceLost{ r };
        if (fence->GetCompletedValue() < fv) throw DeviceLost{ DXGI_ERROR_DEVICE_REMOVED };
        Chk(alloc->Reset(), "Allocator::Reset");
        Chk(list->Reset(alloc.Get(), nullptr), "CommandList::Reset");
    }
};

struct Res { ComPtr<ID3D12Resource> r; D3D12_RESOURCE_STATES st = D3D12_RESOURCE_STATE_COMMON; };

static void Trans(Gpu& g, Res& r, D3D12_RESOURCE_STATES to) {
    if (r.st == to) return;
    D3D12_RESOURCE_BARRIER b{}; b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = r.r.Get(); b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = r.st; b.Transition.StateAfter = to;
    g.list->ResourceBarrier(1, &b);
    r.st = to;
}

static D3D12_RESOURCE_DESC BufferDesc(UINT64 bytes, D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE) {
    D3D12_RESOURCE_DESC d{}; d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; d.Width = bytes ? bytes : 4; d.Height = 1; d.DepthOrArraySize = 1;
    d.MipLevels = 1; d.SampleDesc.Count = 1; d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR; d.Flags = flags;
    return d;
}
static ComPtr<ID3D12Resource> MakeHeapBuffer(Gpu& g, UINT64 bytes, D3D12_HEAP_TYPE type) {
    D3D12_HEAP_PROPERTIES hp{}; hp.Type = type;
    D3D12_RESOURCE_DESC d = BufferDesc(bytes);
    ComPtr<ID3D12Resource> r;
    Chk(g.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d,
        type == D3D12_HEAP_TYPE_UPLOAD ? D3D12_RESOURCE_STATE_GENERIC_READ : D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&r)),
        "CreateCommittedResource(buffer)");
    return r;
}

// a default-heap resource (buffer or texture) with tightly packed CPU-side upload and readback
struct Tex {
    Res res; D3D12_RESOURCE_DESC desc{}; bool isBuf = false; UINT nsub = 0;
    std::vector<D3D12_PLACED_SUBRESOURCE_FOOTPRINT> fp; std::vector<UINT> rows; std::vector<UINT64> rowBytes;
    UINT64 total = 0, tight = 0;
    ComPtr<ID3D12Resource> upload, readback;
};

static void TexCreate(Gpu& g, Tex& t, const D3D12_RESOURCE_DESC& d) {
    t.desc = d; t.isBuf = d.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER;
    D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    Chk(g.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&t.res.r)),
        "CreateCommittedResource");
    t.res.st = D3D12_RESOURCE_STATE_COMMON;
    if (t.isBuf) { t.nsub = 1; t.total = t.tight = d.Width; return; }
    t.nsub = d.MipLevels * (d.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D ? 1u : d.DepthOrArraySize);
    t.fp.resize(t.nsub); t.rows.resize(t.nsub); t.rowBytes.resize(t.nsub);
    g.dev->GetCopyableFootprints(&d, 0, t.nsub, 0, t.fp.data(), t.rows.data(), t.rowBytes.data(), &t.total);
    t.tight = 0;
    for (UINT i = 0; i < t.nsub; ++i) t.tight += (UINT64)t.rows[i] * t.rowBytes[i] * t.fp[i].Footprint.Depth;
}
static void TexSetData(Gpu& g, Tex& t, const uint8_t* src) {
    if (!t.upload) t.upload = MakeHeapBuffer(g, t.total, D3D12_HEAP_TYPE_UPLOAD);
    uint8_t* p = nullptr; D3D12_RANGE none{ 0, 0 };
    Chk(t.upload->Map(0, &none, (void**)&p), "Map(upload)");
    if (t.isBuf) memcpy(p, src, (size_t)t.total);
    else for (UINT i = 0; i < t.nsub; ++i) {
        const auto& f = t.fp[i];
        for (UINT z = 0; z < f.Footprint.Depth; ++z) for (UINT y = 0; y < t.rows[i]; ++y) {
            memcpy(p + f.Offset + ((UINT64)z * t.rows[i] + y) * f.Footprint.RowPitch, src, (size_t)t.rowBytes[i]);
            src += t.rowBytes[i];
        }
    }
    t.upload->Unmap(0, nullptr);
}
static void TexRecordUpload(Gpu& g, Tex& t) {
    Trans(g, t.res, D3D12_RESOURCE_STATE_COPY_DEST);
    if (t.isBuf) { g.list->CopyBufferRegion(t.res.r.Get(), 0, t.upload.Get(), 0, t.total); return; }
    for (UINT i = 0; i < t.nsub; ++i) {
        D3D12_TEXTURE_COPY_LOCATION dst{}; dst.pResource = t.res.r.Get(); dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX; dst.SubresourceIndex = i;
        D3D12_TEXTURE_COPY_LOCATION src{}; src.pResource = t.upload.Get(); src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT; src.PlacedFootprint = t.fp[i];
        g.list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    }
}
static void TexRecordReadback(Gpu& g, Tex& t) {
    if (!t.readback) t.readback = MakeHeapBuffer(g, t.total, D3D12_HEAP_TYPE_READBACK);
    Trans(g, t.res, D3D12_RESOURCE_STATE_COPY_SOURCE);
    if (t.isBuf) { g.list->CopyBufferRegion(t.readback.Get(), 0, t.res.r.Get(), 0, t.total); return; }
    for (UINT i = 0; i < t.nsub; ++i) {
        D3D12_TEXTURE_COPY_LOCATION src{}; src.pResource = t.res.r.Get(); src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX; src.SubresourceIndex = i;
        D3D12_TEXTURE_COPY_LOCATION dst{}; dst.pResource = t.readback.Get(); dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT; dst.PlacedFootprint = t.fp[i];
        g.list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    }
}
static std::vector<uint8_t> TexFetch(Tex& t) {
    std::vector<uint8_t> out((size_t)t.tight);
    uint8_t* p = nullptr; D3D12_RANGE rd{ 0, (SIZE_T)t.total };
    Chk(t.readback->Map(0, &rd, (void**)&p), "Map(readback)");
    if (t.isBuf) memcpy(out.data(), p, out.size());
    else {
        uint8_t* dst = out.data();
        for (UINT i = 0; i < t.nsub; ++i) {
            const auto& f = t.fp[i];
            for (UINT z = 0; z < f.Footprint.Depth; ++z) for (UINT y = 0; y < t.rows[i]; ++y) {
                memcpy(dst, p + f.Offset + ((UINT64)z * t.rows[i] + y) * f.Footprint.RowPitch, (size_t)t.rowBytes[i]);
                dst += t.rowBytes[i];
            }
        }
    }
    D3D12_RANGE none{ 0, 0 }; t.readback->Unmap(0, &none);
    return out;
}

// ---------------------------------------------------------------- per-case runtime
static D3D12_RESOURCE_DESC DescFor(const ResDecl& d, bool uav, const FormatInfo& fi) {
    D3D12_RESOURCE_FLAGS fl = uav ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE;
    if (d.kind == K_BUFFER) return BufferDesc((UINT64)(uav ? d.count : 64) * fi.bpe, fl);
    if (d.kind == K_RAW) return BufferDesc(((UINT64)d.count + 3) & ~3ull, fl);
    if (d.kind == K_STRUCT) return BufferDesc((UINT64)d.stride * d.count, fl);
    D3D12_RESOURCE_DESC r{}; r.SampleDesc.Count = 1; r.Format = fi.fmt; r.Flags = fl; r.Height = 1; r.DepthOrArraySize = 1; r.MipLevels = 1;
    r.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    switch (d.kind) {
    case K_1D: case K_1DARRAY: r.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE1D; r.Width = 16; r.MipLevels = 5; if (d.kind == K_1DARRAY) r.DepthOrArraySize = 4; break;
    case K_2D: case K_2DARRAY: r.Width = r.Height = 16; r.MipLevels = 5; if (d.kind == K_2DARRAY) r.DepthOrArraySize = 4; break;
    case K_2DMS: r.Width = r.Height = 16; break;
    case K_3D: r.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE3D; r.Width = r.Height = 8; r.DepthOrArraySize = 8; r.MipLevels = 4; break;
    case K_CUBE: case K_CUBEARRAY: r.Width = r.Height = 8; r.MipLevels = 4; r.DepthOrArraySize = d.kind == K_CUBE ? 6 : 12; break;
    default: break;
    }
    if (uav) r.MipLevels = 1;
    return r;
}
static D3D12_SHADER_RESOURCE_VIEW_DESC SrvFor(const ResDecl& d, const FormatInfo& fi, const D3D12_RESOURCE_DESC& rd) {
    D3D12_SHADER_RESOURCE_VIEW_DESC v{}; v.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING; v.Format = fi.fmt;
    switch (d.kind) {
    case K_BUFFER: v.ViewDimension = D3D12_SRV_DIMENSION_BUFFER; v.Buffer.NumElements = 64; break;
    case K_RAW: v.ViewDimension = D3D12_SRV_DIMENSION_BUFFER; v.Format = DXGI_FORMAT_R32_TYPELESS; v.Buffer.NumElements = (UINT)(rd.Width / 4); v.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW; break;
    case K_STRUCT: v.ViewDimension = D3D12_SRV_DIMENSION_BUFFER; v.Buffer.NumElements = d.count; v.Buffer.StructureByteStride = d.stride; break;
    case K_1D: v.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE1D; v.Texture1D.MipLevels = (UINT)-1; break;
    case K_1DARRAY: v.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE1DARRAY; v.Texture1DArray.MipLevels = (UINT)-1; v.Texture1DArray.ArraySize = 4; break;
    case K_2D: v.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D; v.Texture2D.MipLevels = (UINT)-1; break;
    case K_2DARRAY: v.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY; v.Texture2DArray.MipLevels = (UINT)-1; v.Texture2DArray.ArraySize = 4; break;
    case K_2DMS: v.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DMS; break;
    case K_3D: v.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D; v.Texture3D.MipLevels = (UINT)-1; break;
    case K_CUBE: v.ViewDimension = D3D12_SRV_DIMENSION_TEXTURECUBE; v.TextureCube.MipLevels = (UINT)-1; break;
    case K_CUBEARRAY: v.ViewDimension = D3D12_SRV_DIMENSION_TEXTURECUBEARRAY; v.TextureCubeArray.MipLevels = (UINT)-1; v.TextureCubeArray.NumCubes = 2; break;
    }
    return v;
}
static D3D12_UNORDERED_ACCESS_VIEW_DESC UavFor(const ResDecl& d, const FormatInfo& fi, const D3D12_RESOURCE_DESC& rd) {
    D3D12_UNORDERED_ACCESS_VIEW_DESC v{}; v.Format = fi.fmt;
    switch (d.kind) {
    case K_BUFFER: v.ViewDimension = D3D12_UAV_DIMENSION_BUFFER; v.Buffer.NumElements = d.count; break;
    case K_RAW: v.ViewDimension = D3D12_UAV_DIMENSION_BUFFER; v.Format = DXGI_FORMAT_R32_TYPELESS; v.Buffer.NumElements = (UINT)(rd.Width / 4); v.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW; break;
    case K_STRUCT: v.ViewDimension = D3D12_UAV_DIMENSION_BUFFER; v.Buffer.NumElements = d.count; v.Buffer.StructureByteStride = d.stride; break;
    case K_1D: v.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE1D; break;
    case K_2D: v.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D; break;
    case K_2DARRAY: v.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2DARRAY; v.Texture2DArray.ArraySize = 4; break;
    case K_3D: v.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE3D; v.Texture3D.WSize = (UINT)-1; break;
    default: break;
    }
    return v;
}

// init is shared with the Outputs, which outlive the Runtime (they are measured and compared after it is gone)
struct Bound { ResDecl d; FormatInfo fi{}; Tex tex; std::shared_ptr<std::vector<uint8_t>> init; };

struct Runtime {
    ComPtr<ID3D12RootSignature> rootsig; ComPtr<ID3D12DescriptorHeap> heap, rtvHeap, dsvHeap;
    bool hasTable = false;
    std::vector<std::unique_ptr<Bound>> srvs, uavs;      // sorted by register
    std::vector<ComPtr<ID3D12Resource>> cbs;
    ComPtr<ID3D12Resource> vb;
    std::vector<std::unique_ptr<Tex>> rts; std::vector<Target> rtDecl; UINT numRt = 0;
    std::unique_ptr<Tex> depth, soBuf, soCnt; UINT soStride = 0;
    UINT64 soMaxPrims = 0; ComPtr<ID3D12QueryHeap> soQueryHeap; ComPtr<ID3D12Resource> soQueryBuf;     // stage tess
    std::vector<Res*> tracked;
    std::vector<D3D12_INPUT_ELEMENT_DESC> layout;
    std::vector<D3D12_SO_DECLARATION_ENTRY> soDecl;
};

static DXGI_FORMAT Fmt4(Ty t) {
    return t == T_UINT ? DXGI_FORMAT_R32G32B32A32_UINT : t == T_SINT ? DXGI_FORMAT_R32G32B32A32_SINT : DXGI_FORMAT_R32G32B32A32_FLOAT;
}

static void BuildRuntime(Gpu& g, const Case& c, Runtime& rt) {
    // ---- resources
    for (int pass = 0; pass < 2; ++pass) {
        const auto& decls = pass ? c.uavs : c.srvs; auto& dst = pass ? rt.uavs : rt.srvs;
        for (auto& d : decls) {
            auto b = std::make_unique<Bound>(); b->d = d; b->fi = InfoFor(d, pass != 0);
            TexCreate(g, b->tex, DescFor(d, pass != 0, b->fi));
            b->init = std::make_shared<std::vector<uint8_t>>(Generate(d.seed, b->fi.fill, (size_t)b->tex.tight));
            TexSetData(g, b->tex, b->init->data());
            dst.push_back(std::move(b));
        }
        std::sort(dst.begin(), dst.end(), [](const std::unique_ptr<Bound>& a, const std::unique_ptr<Bound>& b) { return a->d.reg < b->d.reg; });
        for (auto& b : dst) rt.tracked.push_back(&b->tex.res);
    }
    // ---- descriptor heap: SRVs then UAVs, each sorted by register
    UINT nDesc = (UINT)(rt.srvs.size() + rt.uavs.size());
    std::vector<D3D12_DESCRIPTOR_RANGE> ranges;
    if (nDesc) {
        D3D12_DESCRIPTOR_HEAP_DESC hd{}; hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV; hd.NumDescriptors = nDesc; hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        Chk(g.dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&rt.heap)), "CreateDescriptorHeap");
        UINT inc = g.dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        D3D12_CPU_DESCRIPTOR_HANDLE h = rt.heap->GetCPUDescriptorHandleForHeapStart();
        UINT slot = 0;
        for (int pass = 0; pass < 2; ++pass) {
            auto& v = pass ? rt.uavs : rt.srvs;
            for (size_t i = 0; i < v.size(); ++i, ++slot) {
                D3D12_CPU_DESCRIPTOR_HANDLE hh{ h.ptr + (SIZE_T)slot * inc };
                if (pass) { auto ud = UavFor(v[i]->d, v[i]->fi, v[i]->tex.desc); g.dev->CreateUnorderedAccessView(v[i]->tex.res.r.Get(), nullptr, &ud, hh); }
                else { auto sd = SrvFor(v[i]->d, v[i]->fi, v[i]->tex.desc); g.dev->CreateShaderResourceView(v[i]->tex.res.r.Get(), &sd, hh); }
                // contiguous registers share one range so that shader resource arrays bind
                if (i && v[i]->d.reg == v[i - 1]->d.reg + 1) ranges.back().NumDescriptors++;
                else {
                    D3D12_DESCRIPTOR_RANGE r{}; r.RangeType = pass ? D3D12_DESCRIPTOR_RANGE_TYPE_UAV : D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
                    r.NumDescriptors = 1; r.BaseShaderRegister = v[i]->d.reg; r.RegisterSpace = 0; r.OffsetInDescriptorsFromTableStart = slot;
                    ranges.push_back(r);
                }
            }
        }
    }
    // ---- root signature: [table], root CBVs, static samplers
    std::vector<D3D12_ROOT_PARAMETER> params;
    if (!ranges.empty()) {
        D3D12_ROOT_PARAMETER p{}; p.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; p.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        p.DescriptorTable.NumDescriptorRanges = (UINT)ranges.size(); p.DescriptorTable.pDescriptorRanges = ranges.data();
        params.push_back(p); rt.hasTable = true;
    }
    for (auto& cb : c.cbs) {
        D3D12_ROOT_PARAMETER p{}; p.ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; p.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        p.Descriptor.ShaderRegister = cb.reg; p.Descriptor.RegisterSpace = 0;
        params.push_back(p);
        // 64 KiB (the largest possible cbuffer), zero padded: reads past the given data are defined
        ComPtr<ID3D12Resource> r = MakeHeapBuffer(g, 65536, D3D12_HEAP_TYPE_UPLOAD);
        uint8_t* m = nullptr; D3D12_RANGE none{ 0, 0 };
        Chk(r->Map(0, &none, (void**)&m), "Map(cb)");
        memset(m, 0, 65536); memcpy(m, cb.data.data(), cb.data.size());
        r->Unmap(0, nullptr);
        rt.cbs.push_back(r);
    }
    std::vector<D3D12_STATIC_SAMPLER_DESC> smps;
    for (auto& s : c.smps) {
        D3D12_STATIC_SAMPLER_DESC d{}; d.ShaderRegister = s.reg; d.RegisterSpace = 0; d.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        d.MaxLOD = D3D12_FLOAT32_MAX; d.MaxAnisotropy = 1; d.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
        d.BorderColor = D3D12_STATIC_BORDER_COLOR_TRANSPARENT_BLACK;
        D3D12_TEXTURE_ADDRESS_MODE am = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
        if (s.kind == 0) d.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        else if (s.kind == 1) d.Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
        else { d.Filter = D3D12_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT; d.ComparisonFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL; am = D3D12_TEXTURE_ADDRESS_MODE_CLAMP; }
        d.AddressU = d.AddressV = d.AddressW = am;
        smps.push_back(d);
    }
    D3D12_ROOT_SIGNATURE_DESC rsd{};
    rsd.NumParameters = (UINT)params.size(); rsd.pParameters = params.empty() ? nullptr : params.data();
    rsd.NumStaticSamplers = (UINT)smps.size(); rsd.pStaticSamplers = smps.empty() ? nullptr : smps.data();
    if (c.stage != ST_CS) rsd.Flags |= D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
    if (c.stage == ST_VS || c.stage == ST_TESS) rsd.Flags |= D3D12_ROOT_SIGNATURE_FLAG_ALLOW_STREAM_OUTPUT;
    ComPtr<ID3DBlob> blob, eb;
    HRESULT hr = D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, &eb);
    if (FAILED(hr)) throw HrError{ hr, std::string("SerializeRootSignature: ") + (eb ? (const char*)eb->GetBufferPointer() : "") };
    Chk(g.dev->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&rt.rootsig)), "CreateRootSignature");

    // ---- geometry and outputs
    if (c.stage != ST_CS) {
        for (size_t i = 0; i < c.ia.size(); ++i) {
            D3D12_INPUT_ELEMENT_DESC e{}; e.SemanticName = c.ia[i].sem.c_str(); e.SemanticIndex = c.ia[i].idx; e.Format = Fmt4(c.ia[i].type);
            e.InputSlot = 0; e.AlignedByteOffset = (UINT)(16 * i); e.InputSlotClass = D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA;
            rt.layout.push_back(e);
        }
        if (!c.vdata.empty()) {
            rt.vb = MakeHeapBuffer(g, c.vdata.size(), D3D12_HEAP_TYPE_UPLOAD);
            uint8_t* m = nullptr; D3D12_RANGE none{ 0, 0 };
            Chk(rt.vb->Map(0, &none, (void**)&m), "Map(vb)");
            memcpy(m, c.vdata.data(), c.vdata.size());
            rt.vb->Unmap(0, nullptr);
        }
    }
    if (c.stage == ST_PS || (c.stage == ST_TESS && c.raster)) {
        std::vector<Target> targets = c.targets;
        if (c.stage == ST_TESS) targets.push_back(Target{ 0, T_FLOAT });
        for (auto& t : targets) rt.numRt = std::max(rt.numRt, t.slot + 1);
        if (rt.numRt) {
            D3D12_DESCRIPTOR_HEAP_DESC hd{}; hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV; hd.NumDescriptors = rt.numRt;
            Chk(g.dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&rt.rtvHeap)), "CreateDescriptorHeap(rtv)");
            UINT inc = g.dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
            D3D12_CPU_DESCRIPTOR_HANDLE h0 = rt.rtvHeap->GetCPUDescriptorHandleForHeapStart();
            for (UINT s = 0; s < rt.numRt; ++s) {           // null views for the slots not listed
                D3D12_RENDER_TARGET_VIEW_DESC nd{}; nd.Format = DXGI_FORMAT_R8G8B8A8_UNORM; nd.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
                g.dev->CreateRenderTargetView(nullptr, &nd, D3D12_CPU_DESCRIPTOR_HANDLE{ h0.ptr + (SIZE_T)s * inc });
            }
            rt.rtDecl = targets;
            std::sort(rt.rtDecl.begin(), rt.rtDecl.end(), [](const Target& a, const Target& b) { return a.slot < b.slot; });
            for (auto& t : rt.rtDecl) {
                D3D12_RESOURCE_DESC d{}; d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; d.Width = c.w; d.Height = c.h; d.DepthOrArraySize = 1; d.MipLevels = 1;
                d.Format = Fmt4(t.type); d.SampleDesc.Count = 1; d.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
                auto x = std::make_unique<Tex>(); TexCreate(g, *x, d);
                g.dev->CreateRenderTargetView(x->res.r.Get(), nullptr, D3D12_CPU_DESCRIPTOR_HANDLE{ h0.ptr + (SIZE_T)t.slot * inc });
                rt.rts.push_back(std::move(x));
            }
            for (auto& x : rt.rts) rt.tracked.push_back(&x->res);
        }
        if (c.depth) {
            D3D12_DESCRIPTOR_HEAP_DESC hd{}; hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV; hd.NumDescriptors = 1;
            Chk(g.dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&rt.dsvHeap)), "CreateDescriptorHeap(dsv)");
            D3D12_RESOURCE_DESC d{}; d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; d.Width = c.w; d.Height = c.h; d.DepthOrArraySize = 1; d.MipLevels = 1;
            d.Format = DXGI_FORMAT_D32_FLOAT; d.SampleDesc.Count = 1; d.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
            rt.depth = std::make_unique<Tex>(); TexCreate(g, *rt.depth, d);
            g.dev->CreateDepthStencilView(rt.depth->res.r.Get(), nullptr, rt.dsvHeap->GetCPUDescriptorHandleForHeapStart());
            rt.tracked.push_back(&rt.depth->res);
        }
    }
    if (c.stage == ST_VS || c.stage == ST_TESS) {
        for (auto& e : c.so) {
            D3D12_SO_DECLARATION_ENTRY d{}; d.Stream = 0; d.SemanticName = e.sem.c_str(); d.SemanticIndex = e.idx;
            d.StartComponent = (BYTE)e.start; d.ComponentCount = (BYTE)e.ncomp; d.OutputSlot = 0;
            rt.soDecl.push_back(d); rt.soStride += e.ncomp * 4;
        }
        UINT64 bytes = (UINT64)rt.soStride * c.nverts * c.instances;
        if (c.stage == ST_TESS) {
            // worst case per patch at tessellation factor 64: 2*65^2 triangles, 65^2 points or line segments
            UINT64 patches = (UINT64)(c.nverts / c.controlPoints) * c.instances;
            rt.soMaxPrims = c.soMax ? c.soMax : patches * (c.soVertsPerPrim == 3 ? 8450u : 4225u);
            bytes = rt.soMaxPrims * c.soVertsPerPrim * rt.soStride;
            if (bytes > (1ull << 30)) throw CaseError{ Fmt("stream-output buffer would be %llu bytes; use fewer patches or somax", (unsigned long long)bytes) };
            D3D12_QUERY_HEAP_DESC qd{}; qd.Type = D3D12_QUERY_HEAP_TYPE_SO_STATISTICS; qd.Count = 1;
            Chk(g.dev->CreateQueryHeap(&qd, IID_PPV_ARGS(&rt.soQueryHeap)), "CreateQueryHeap");
            rt.soQueryBuf = MakeHeapBuffer(g, sizeof(D3D12_QUERY_DATA_SO_STATISTICS), D3D12_HEAP_TYPE_READBACK);
        }
        rt.soBuf = std::make_unique<Tex>(); TexCreate(g, *rt.soBuf, BufferDesc(bytes, D3D12_RESOURCE_FLAG_NONE));
        rt.soCnt = std::make_unique<Tex>(); TexCreate(g, *rt.soCnt, BufferDesc(16, D3D12_RESOURCE_FLAG_NONE));
        std::vector<uint8_t> zero((size_t)bytes, 0xCD);
        TexSetData(g, *rt.soBuf, zero.data());
        uint8_t z16[16] = {}; TexSetData(g, *rt.soCnt, z16);
        rt.tracked.push_back(&rt.soBuf->res); rt.tracked.push_back(&rt.soCnt->res);
    }
    // ---- upload the read-only resources once
    for (auto& b : rt.srvs) TexRecordUpload(g, b->tex);
    for (Res* r : rt.tracked) Trans(g, *r, D3D12_RESOURCE_STATE_COMMON);
    if (!rt.srvs.empty()) g.Submit();
}

// driver code runs inside pipeline creation; do not let an access violation there end the run
static HRESULT SafeCreateGraphics(ID3D12Device* d, const D3D12_GRAPHICS_PIPELINE_STATE_DESC* desc, ID3D12PipelineState** out) {
    __try { return d->CreateGraphicsPipelineState(desc, __uuidof(ID3D12PipelineState), (void**)out); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return (HRESULT)(0xE0000000u | (GetExceptionCode() & 0x0FFFFFFFu)); }
}
static HRESULT SafeCreateCompute(ID3D12Device* d, const D3D12_COMPUTE_PIPELINE_STATE_DESC* desc, ID3D12PipelineState** out) {
    __try { return d->CreateComputePipelineState(desc, __uuidof(ID3D12PipelineState), (void**)out); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return (HRESULT)(0xE0000000u | (GetExceptionCode() & 0x0FFFFFFFu)); }
}

static HRESULT CreatePso(Gpu& g, const Case& c, Runtime& rt, const std::vector<uint8_t>& code, const std::vector<uint8_t>& code2,
    const std::vector<uint8_t>& feeder, const std::vector<uint8_t>& pixel, ComPtr<ID3D12PipelineState>& pso) {
    if (c.stage == ST_CS) {
        D3D12_COMPUTE_PIPELINE_STATE_DESC d{}; d.pRootSignature = rt.rootsig.Get(); d.CS = { code.data(), code.size() };
        return SafeCreateCompute(g.dev.Get(), &d, pso.GetAddressOf());
    }
    D3D12_GRAPHICS_PIPELINE_STATE_DESC d{}; d.pRootSignature = rt.rootsig.Get();
    for (int i = 0; i < 8; ++i) d.BlendState.RenderTarget[i].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    d.BlendState.IndependentBlendEnable = TRUE;
    d.SampleMask = 0xFFFFFFFFu;
    d.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID; d.RasterizerState.CullMode = D3D12_CULL_MODE_NONE; d.RasterizerState.DepthClipEnable = TRUE;
    d.InputLayout = { rt.layout.empty() ? nullptr : rt.layout.data(), (UINT)rt.layout.size() };
    d.SampleDesc.Count = 1;
    UINT strides[1] = { rt.soStride };
    if (c.stage == ST_PS) {
        d.VS = { feeder.data(), feeder.size() }; d.PS = { code.data(), code.size() };
        d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        d.NumRenderTargets = rt.numRt;
        for (auto& t : rt.rtDecl) d.RTVFormats[t.slot] = Fmt4(t.type);
        if (c.depth) {
            d.DSVFormat = DXGI_FORMAT_D32_FLOAT; d.DepthStencilState.DepthEnable = TRUE;
            d.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL; d.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
        }
    } else if (c.stage == ST_TESS) {
        d.VS = { feeder.data(), feeder.size() }; d.HS = { code.data(), code.size() }; d.DS = { code2.data(), code2.size() };
        d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_PATCH;
        d.StreamOutput.pSODeclaration = rt.soDecl.data(); d.StreamOutput.NumEntries = (UINT)rt.soDecl.size();
        d.StreamOutput.pBufferStrides = strides; d.StreamOutput.NumStrides = 1;
        d.StreamOutput.RasterizedStream = c.raster ? 0 : D3D12_SO_NO_RASTERIZED_STREAM;
        if (c.raster) {
            d.PS = { pixel.data(), pixel.size() };
            d.NumRenderTargets = rt.numRt;
            for (auto& t : rt.rtDecl) d.RTVFormats[t.slot] = Fmt4(t.type);
        }
    } else {
        d.VS = { code.data(), code.size() };
        d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT;
        d.StreamOutput.pSODeclaration = rt.soDecl.data(); d.StreamOutput.NumEntries = (UINT)rt.soDecl.size();
        d.StreamOutput.pBufferStrides = strides; d.StreamOutput.NumStrides = 1;
        d.StreamOutput.RasterizedStream = D3D12_SO_NO_RASTERIZED_STREAM;
    }
    return SafeCreateGraphics(g.dev.Get(), &d, pso.GetAddressOf());
}

struct Output {
    std::string name; Cmp cmp = C_U32; std::vector<uint8_t> data;
    bool hasClear = false; uint32_t clearBits = 0;
    std::shared_ptr<const std::vector<uint8_t>> init;   // initial contents (uav): "unchanged" counts as clear
};

static void ExecVariant(Gpu& g, const Case& c, Runtime& rt, ID3D12PipelineState* pso, std::vector<Output>& outs) {
    ID3D12GraphicsCommandList* L = g.list.Get();
    // identical starting contents for every variant
    for (auto& b : rt.uavs) TexRecordUpload(g, b->tex);
    if (rt.soBuf) { TexRecordUpload(g, *rt.soBuf); TexRecordUpload(g, *rt.soCnt); }
    for (auto& b : rt.srvs) Trans(g, b->tex.res, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    for (auto& b : rt.uavs) Trans(g, b->tex.res, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    if (rt.heap) { ID3D12DescriptorHeap* hs[] = { rt.heap.Get() }; L->SetDescriptorHeaps(1, hs); }
    L->SetPipelineState(pso);
    UINT p = 0;
    if (c.stage == ST_CS) {
        L->SetComputeRootSignature(rt.rootsig.Get());
        if (rt.hasTable) L->SetComputeRootDescriptorTable(p++, rt.heap->GetGPUDescriptorHandleForHeapStart());
        for (auto& cb : rt.cbs) L->SetComputeRootConstantBufferView(p++, cb->GetGPUVirtualAddress());
        L->Dispatch(c.dispatch[0], c.dispatch[1], c.dispatch[2]);
    } else {
        L->SetGraphicsRootSignature(rt.rootsig.Get());
        if (rt.hasTable) L->SetGraphicsRootDescriptorTable(p++, rt.heap->GetGPUDescriptorHandleForHeapStart());
        for (auto& cb : rt.cbs) L->SetGraphicsRootConstantBufferView(p++, cb->GetGPUVirtualAddress());
        if (rt.vb) {
            D3D12_VERTEX_BUFFER_VIEW v{ rt.vb->GetGPUVirtualAddress(), (UINT)c.vdata.size(), (UINT)(16 * c.ia.size()) };
            L->IASetVertexBuffers(0, 1, &v);
        }
        D3D12_VIEWPORT vp{ 0, 0, (float)c.w, (float)c.h, 0, 1 }; D3D12_RECT sc{ 0, 0, (LONG)c.w, (LONG)c.h };
        L->RSSetViewports(1, &vp); L->RSSetScissorRects(1, &sc);
        if (c.stage == ST_PS || (c.stage == ST_TESS && c.raster)) {
            for (auto& x : rt.rts) Trans(g, x->res, D3D12_RESOURCE_STATE_RENDER_TARGET);
            if (rt.depth) Trans(g, rt.depth->res, D3D12_RESOURCE_STATE_DEPTH_WRITE);
            D3D12_CPU_DESCRIPTOR_HANDLE rh{}, dh{};
            UINT inc = g.dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
            if (rt.rtvHeap) rh = rt.rtvHeap->GetCPUDescriptorHandleForHeapStart();
            if (rt.dsvHeap) dh = rt.dsvHeap->GetCPUDescriptorHandleForHeapStart();
            L->OMSetRenderTargets(rt.numRt, rt.numRt ? &rh : nullptr, TRUE, rt.dsvHeap ? &dh : nullptr);
            const float clr[4] = { 12345.0f, 12345.0f, 12345.0f, 12345.0f };
            for (auto& t : rt.rtDecl) L->ClearRenderTargetView(D3D12_CPU_DESCRIPTOR_HANDLE{ rh.ptr + (SIZE_T)t.slot * inc }, clr, 0, nullptr);
            if (rt.dsvHeap) L->ClearDepthStencilView(dh, D3D12_CLEAR_FLAG_DEPTH, 0.5f, 0, 0, nullptr);
        }
        L->IASetPrimitiveTopology(c.stage == ST_PS ? D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST : c.stage == ST_VS ? D3D_PRIMITIVE_TOPOLOGY_POINTLIST :
            (D3D_PRIMITIVE_TOPOLOGY)(D3D_PRIMITIVE_TOPOLOGY_1_CONTROL_POINT_PATCHLIST + c.controlPoints - 1));
        if (rt.soBuf) {
            Trans(g, rt.soBuf->res, D3D12_RESOURCE_STATE_STREAM_OUT); Trans(g, rt.soCnt->res, D3D12_RESOURCE_STATE_STREAM_OUT);
            D3D12_STREAM_OUTPUT_BUFFER_VIEW sv{ rt.soBuf->res.r->GetGPUVirtualAddress(), rt.soBuf->total, rt.soCnt->res.r->GetGPUVirtualAddress() };
            L->SOSetTargets(0, 1, &sv);
        }
        if (rt.soQueryHeap) L->BeginQuery(rt.soQueryHeap.Get(), D3D12_QUERY_TYPE_SO_STATISTICS_STREAM0, 0);
        L->DrawInstanced(c.nverts, c.instances, 0, 0);
        if (rt.soQueryHeap) {
            L->EndQuery(rt.soQueryHeap.Get(), D3D12_QUERY_TYPE_SO_STATISTICS_STREAM0, 0);
            L->ResolveQueryData(rt.soQueryHeap.Get(), D3D12_QUERY_TYPE_SO_STATISTICS_STREAM0, 0, 1, rt.soQueryBuf.Get(), 0);
        }
        if (rt.soBuf) L->SOSetTargets(0, 1, nullptr);
    }
    for (auto& x : rt.rts) TexRecordReadback(g, *x);
    if (rt.depth) TexRecordReadback(g, *rt.depth);
    if (rt.soBuf) TexRecordReadback(g, *rt.soBuf);
    if (rt.soQueryHeap) TexRecordReadback(g, *rt.soCnt);
    for (auto& b : rt.uavs) TexRecordReadback(g, b->tex);
    for (Res* r : rt.tracked) Trans(g, *r, D3D12_RESOURCE_STATE_COMMON);
    g_phase = "exec-submit";
    g.Submit();
    g_phase = "readback";

    for (size_t i = 0; i < rt.rts.size(); ++i) {
        Output o; o.name = Fmt("rt%u", rt.rtDecl[i].slot);
        Ty t = rt.rtDecl[i].type; o.cmp = t == T_UINT ? C_U32 : t == T_SINT ? C_I32 : C_F32;
        o.hasClear = true; float f = 12345.0f; uint32_t u = 12345;
        if (o.cmp == C_F32) memcpy(&o.clearBits, &f, 4); else o.clearBits = u;
        o.data = TexFetch(*rt.rts[i]); outs.push_back(std::move(o));
    }
    if (rt.depth) {
        Output o; o.name = "depth"; o.cmp = C_F32; o.hasClear = true; float f = 0.5f; memcpy(&o.clearBits, &f, 4);
        o.data = TexFetch(*rt.depth); outs.push_back(std::move(o));
    }
    if (rt.soBuf) {
        // the filled-size counter is not checked: the NVIDIA driver leaves it at 0 although the data is written
        std::vector<uint8_t> buf = TexFetch(*rt.soBuf);

        size_t nv = (size_t)c.nverts * c.instances, off = 0;
        if (rt.soQueryHeap) {
            // tessellation: the number of vertices is an output of its own (SO statistics query)
            D3D12_QUERY_DATA_SO_STATISTICS qs{}; void* qp = nullptr; D3D12_RANGE qr{ 0, sizeof qs };
            Chk(rt.soQueryBuf->Map(0, &qr, &qp), "Map(query)"); memcpy(&qs, qp, sizeof qs);
            D3D12_RANGE none{ 0, 0 }; rt.soQueryBuf->Unmap(0, &none);
            std::vector<uint8_t> cnt = TexFetch(*rt.soCnt); UINT64 filled = 0; memcpy(&filled, cnt.data(), 8);
            if (GetEnvironmentVariableA("F4SHADERTEST_SOINFO", nullptr, 0)) fprintf(stderr, "so: %s/%s written %llu needed %llu filled-size %llu stride %u\n", c.id.c_str(), g_curVariant,
                (unsigned long long)qs.NumPrimitivesWritten, (unsigned long long)qs.PrimitivesStorageNeeded, (unsigned long long)filled, rt.soStride);
            if (qs.PrimitivesStorageNeeded > qs.NumPrimitivesWritten || qs.NumPrimitivesWritten > rt.soMaxPrims)
                throw SoOverflow{ Fmt("%llu primitives generated, the stream-output buffer holds %llu", (unsigned long long)qs.PrimitivesStorageNeeded, (unsigned long long)rt.soMaxPrims) };
            nv = (size_t)qs.NumPrimitivesWritten * c.soVertsPerPrim;
            Output o; o.name = "so_vertices"; o.cmp = C_U32; o.data.resize(4); uint32_t n32 = (uint32_t)nv; memcpy(o.data.data(), &n32, 4);
            outs.push_back(std::move(o));
        }
        for (size_t e = 0; e < c.so.size(); ++e) {
            const SoEntry& s = c.so[e];
            Output o; o.name = Fmt("so%zu_%s%u", e, s.sem.c_str(), s.idx);
            o.cmp = s.type == T_UINT ? C_U32 : s.type == T_SINT ? C_I32 : C_F32;
            o.hasClear = true; o.clearBits = 0xCDCDCDCDu;      // prefill of the stream-output buffer
            o.data.resize(nv * s.ncomp * 4);
            for (size_t v = 0; v < nv; ++v) memcpy(&o.data[v * s.ncomp * 4], &buf[v * rt.soStride + off], s.ncomp * 4);
            off += s.ncomp * 4;
            outs.push_back(std::move(o));
        }
    }
    for (auto& b : rt.uavs) {
        Output o; o.name = Fmt("uav%u", b->d.reg); o.cmp = b->fi.cmp; o.init = b->init;
        o.data = TexFetch(b->tex); outs.push_back(std::move(o));
    }
}

// ---------------------------------------------------------------- comparison
struct Stats { uint64_t n = 0, mism = 0; double maxAbs = 0, maxRel = 0; };
struct Quality { uint64_t nonfinite = 0, clear = 0; uint32_t distinct = 0; };
static double g_abs = 1e-4, g_rel = 1e-3;

static bool FloatEq(float a, float b, double& ad, double& rd) {
    ad = rd = 0;
    if (std::isnan(a) && std::isnan(b)) return true;
    if (std::isinf(a) && std::isinf(b) && (a > 0) == (b > 0)) return true;
    if (!std::isfinite(a) || !std::isfinite(b)) { ad = rd = INFINITY; return false; }
    double x = a, y = b; ad = fabs(x - y); double m = std::max(fabs(x), fabs(y));
    rd = m > 0 ? ad / m : 0;
    return ad <= g_abs + g_rel * m;
}
static Stats Compare(const Output& ref, const Output& v) {
    Stats s; size_t es = ref.cmp == C_U8 ? 1 : 4;
    s.n = ref.data.size() / es;
    if (ref.data.size() != v.data.size()) { s.mism = s.n; s.maxAbs = s.maxRel = INFINITY; return s; }
    for (size_t i = 0; i < s.n; ++i) {
        double ad = 0, rd = 0; bool eq;
        if (ref.cmp == C_U8) {
            int a = ref.data[i], b = v.data[i]; eq = a == b; ad = abs(a - b); rd = eq ? 0 : ad / std::max(a, b);
        } else {
            uint32_t a, b; memcpy(&a, &ref.data[i * 4], 4); memcpy(&b, &v.data[i * 4], 4);
            if (ref.cmp == C_F32 || ref.cmp == C_F32LOOSE) {
                float fa, fb; memcpy(&fa, &a, 4); memcpy(&fb, &b, 4);
                if (a == b) eq = true;
                else if (ref.cmp == C_F32) eq = FloatEq(fa, fb, ad, rd);
                else {
                    // raw data: only words that both look like real floats get the tolerance
                    auto plain = [](uint32_t w) { uint32_t e = (w >> 23) & 0xFF; return (e != 0 && e != 0xFF) || (w << 1) == 0; };
                    if (plain(a) && plain(b)) eq = FloatEq(fa, fb, ad, rd);
                    else if (std::isnan(fa) && std::isnan(fb)) eq = true;
                    else { eq = false; ad = rd = INFINITY; }
                }
            } else {
                eq = a == b;
                double x = ref.cmp == C_I32 ? (double)(int32_t)a : (double)a, y = ref.cmp == C_I32 ? (double)(int32_t)b : (double)b;
                ad = fabs(x - y); double m = std::max(fabs(x), fabs(y)); rd = m > 0 ? ad / m : 0;
            }
        }
        if (!eq) ++s.mism;
        if (ad > s.maxAbs) s.maxAbs = ad;
        if (rd > s.maxRel) s.maxRel = rd;
    }
    return s;
}
static Quality Measure(const Output& o) {
    Quality q; std::unordered_set<uint32_t> seen;
    if (o.cmp == C_U8) {
        for (size_t i = 0; i < o.data.size(); ++i) {
            if (o.init && i < o.init->size() && (*o.init)[i] == o.data[i]) ++q.clear;
            if (seen.size() < 1000) seen.insert(o.data[i]);
        }
    } else {
        size_t n = o.data.size() / 4;
        for (size_t i = 0; i < n; ++i) {
            uint32_t a; memcpy(&a, &o.data[i * 4], 4);
            if (o.cmp == C_F32 || o.cmp == C_F32LOOSE) { float f; memcpy(&f, &a, 4); if (o.cmp == C_F32 ? !std::isfinite(f) : false) ++q.nonfinite; }
            if (o.hasClear && a == o.clearBits) ++q.clear;
            if (o.init && (i + 1) * 4 <= o.init->size() && !memcmp(&(*o.init)[i * 4], &a, 4)) ++q.clear;
            if (seen.size() < 1000) seen.insert(a);
        }
    }
    q.distinct = (uint32_t)seen.size();
    return q;
}

// ---------------------------------------------------------------- results
static std::string Clean(std::string s) { for (auto& ch : s) if (ch == '\t' || ch == '\n' || ch == '\r') ch = ' '; return s; }
static std::string Num(double d) { if (std::isinf(d)) return "inf"; if (std::isnan(d)) return "nan"; return Fmt("%.9g", d); }
static void Row(std::string& out, const std::string& cs, const std::string& var, const std::string& output, const char* status,
    uint64_t n, uint64_t mism, double ma, double mr, const Quality& q, const std::string& detail) {
    out += Fmt("%s\t%s\t%s\t%s\t%llu\t%llu\t%s\t%s\t%llu\t%llu\t%u\t", cs.c_str(), var.c_str(), output.c_str(), status,
        (unsigned long long)n, (unsigned long long)mism, Num(ma).c_str(), Num(mr).c_str(),
        (unsigned long long)q.nonfinite, (unsigned long long)q.clear, q.distinct);
    out += Clean(detail); out += "\n";
}
static std::string SafeName(std::string s) {
    for (auto& ch : s) if (!(isalnum((unsigned char)ch) || ch == '.' || ch == '_' || ch == '-')) ch = '_';
    return s;
}

struct VarResult { std::string status, detail; std::vector<Output> outs; };   // status empty = ran
struct Options {
    std::string cases, out, adapter = "NVIDIA", dump, only, testRemove, testCrash;
    bool debug = false, gbv = false, resume = false, child = false, noSupervisor = false, testCrashTwice = false; double timeoutSec = 20;
    int restarted = -1;      // >= 0: started by the supervisor after that many crashes
};
enum CaseOutcome { CO_OK, CO_MISMATCH, CO_PSO, CO_ERROR, CO_LOST, CO_COUNT };

// returns the outcome; sets recreate when the device must be rebuilt, hung when a wait timed out without device removal
static CaseOutcome RunCase(Gpu& g, const Case& c, const Options& opt, std::string& rows, bool& recreate, bool& hung) {
    std::vector<VarResult> res(c.variants.size());
    size_t cur = 0;
    auto failFrom = [&](size_t from, const char* st, const std::string& detail) {
        for (size_t i = from; i < res.size(); ++i) if (res[i].status.empty()) { res[i].outs.clear(); res[i].status = st; res[i].detail = detail; }
    };
    auto onHr = [&](const HrError& e) {
        HRESULT r = g.dev ? g.dev->GetDeviceRemovedReason() : DXGI_ERROR_DEVICE_REMOVED;
        if (r != S_OK) failFrom(cur, "device_lost", Fmt("%s hr=0x%08X reason=0x%08X", e.what.c_str(), (unsigned)e.hr, (unsigned)r));
        else failFrom(cur, "error", Fmt("%s hr=0x%08X", e.what.c_str(), (unsigned)e.hr));
        recreate = true;
    };
    SetCur(c.id.c_str(), nullptr); g_phase = "build";
    try {
        Validate(c);
        // Direct3D 12 rejects a pipeline that mixes DXBC and DXIL shaders: one feeder per container kind
        std::vector<std::vector<uint8_t>> feeders, pixels;
        if (c.stage == ST_PS || c.stage == ST_TESS) for (auto& p : c.feeders) {
            feeders.emplace_back();
            if (!ReadFile(p, feeders.back())) throw CaseError{ "cannot read feeder " + p };
        }
        if (c.stage == ST_TESS && c.raster) for (auto& p : c.pixels) {
            pixels.emplace_back();
            if (!ReadFile(p, pixels.back())) throw CaseError{ "cannot read pixel shader " + p };
        }
        Runtime rt;
        if (!opt.testRemove.empty() && opt.testRemove == c.id) {          // test hook: simulate device removal
            ComPtr<ID3D12Device5> d5; if (SUCCEEDED(g.dev.As(&d5))) d5->RemoveDevice();
        }
        BuildRuntime(g, c, rt);
        if (!opt.testCrash.empty() && opt.testCrash == c.id && (g_attempt == 1 || opt.testCrashTwice)) *(volatile int*)8 = 1;   // test hook
        for (cur = 0; cur < c.variants.size(); ++cur) {
            VarResult& r = res[cur];
            SetCur(nullptr, c.variants[cur].name.c_str()); g_phase = "pso";
            std::vector<uint8_t> code;
            if (!ReadFile(c.variants[cur].path, code)) { r.status = "error"; r.detail = "cannot read " + c.variants[cur].path; continue; }
            static const std::vector<uint8_t> noFeeder;
            const std::vector<uint8_t>* feeder = &noFeeder, *pixel = &noFeeder;
            std::vector<uint8_t> code2;
            if (c.stage == ST_TESS && !ReadFile(c.variants[cur].path2, code2)) { r.status = "error"; r.detail = "cannot read " + c.variants[cur].path2; continue; }
            if (c.stage == ST_PS || c.stage == ST_TESS) {
                int kind = ContainerKind(code); feeder = nullptr;
                if (c.stage == ST_TESS && ContainerKind(code2) != kind) { r.status = "error"; r.detail = "hull and domain shader are different container kinds (DXBC / DXIL)"; continue; }
                for (auto& fd : feeders) if (kind < 0 || ContainerKind(fd) == kind) { feeder = &fd; break; }
                if (!feeder) { r.status = "error"; r.detail = kind ? "no DXIL feeder for a DXIL variant" : "no DXBC feeder for a DXBC variant"; continue; }
                if (c.stage == ST_TESS && c.raster) {
                    pixel = nullptr;
                    for (auto& px : pixels) if (kind < 0 || ContainerKind(px) == kind) { pixel = &px; break; }
                    if (!pixel) { r.status = "error"; r.detail = kind ? "no DXIL pixel shader for a DXIL variant" : "no DXBC pixel shader for a DXBC variant"; continue; }
                }
            }
            ComPtr<ID3D12PipelineState> pso;
            HRESULT hr = CreatePso(g, c, rt, code, code2, *feeder, *pixel, pso);
            if (FAILED(hr) || !pso) {
                HRESULT rr = g.dev->GetDeviceRemovedReason();
                if (rr != S_OK) throw DeviceLost{ rr };
                r.status = "pso_failed"; r.detail = Fmt("hr=0x%08X", (unsigned)hr); continue;
            }
            g_phase = "exec-record";
            try { ExecVariant(g, c, rt, pso.Get(), r.outs); }
            catch (const CaseError& e) { r.outs.clear(); r.status = "error"; r.detail = e.what; }
            catch (const SoOverflow& e) { r.outs.clear(); r.status = "so_overflow"; r.detail = e.what; }
            if (r.status.empty() && r.outs.empty()) { r.status = "error"; r.detail = "case has no outputs"; }
            g_phase = "pso-release";
        }
        g_phase = "teardown";
    }
    catch (const CaseError& e) { failFrom(cur, "error", e.what); }
    catch (const DeviceLost& e) { failFrom(cur, "device_lost", Fmt("reason=0x%08X", (unsigned)e.reason)); recreate = true; }
    catch (const Timeout&) { failFrom(cur, "device_lost", Fmt("timeout after %.0f s, device not removed", opt.timeoutSec)); hung = true; }
    catch (const HrError& e) { onHr(e); }
    catch (const std::bad_alloc&) { failFrom(cur, "error", "out of memory"); recreate = true; }

    // ---- rows
    g_phase = "compare";
    CaseOutcome worst = CO_OK;
    auto bump = [&](CaseOutcome o) { if (o > worst) worst = o; };
    static const VarResult none{ "error", "", {} };
    const VarResult& ref = res.empty() ? none : res[0];
    std::vector<Quality> rq;
    if (ref.status.empty()) for (auto& o : ref.outs) rq.push_back(Measure(o));
    for (size_t i = 0; i < res.size(); ++i) {
        const VarResult& r = res[i]; const std::string& vn = c.variants.empty() ? std::string("-") : c.variants[i].name;
        Quality zero;
        if (!r.status.empty()) {
            Row(rows, c.id, vn, "-", r.status.c_str(), 0, 0, 0, 0, zero, r.detail);
            Row(rows, c.id, vn, "*", "summary", 0, 0, 0, 0, zero, r.status + (r.detail.empty() ? "" : "; " + r.detail));
            bump(r.status == "pso_failed" ? CO_PSO : r.status == "device_lost" ? CO_LOST : CO_ERROR);
            continue;
        }
        if (!opt.dump.empty()) for (auto& o : r.outs) {
            std::string p = opt.dump + "\\" + SafeName(c.id) + "_" + SafeName(vn) + "_" + SafeName(o.name) + ".bin";
            FILE* f = nullptr; if (!fopen_s(&f, p.c_str(), "wb") && f) { fwrite(o.data.data(), 1, o.data.size(), f); fclose(f); }
        }
        if (!ref.status.empty() || ref.outs.size() != r.outs.size()) {
            uint64_t tot = 0;
            for (auto& o : r.outs) { uint64_t n = o.data.size() / (o.cmp == C_U8 ? 1 : 4); tot += n; Row(rows, c.id, vn, o.name, "error", n, 0, 0, 0, zero, "no reference output"); }
            Row(rows, c.id, vn, "*", "summary", tot, 0, 0, 0, zero, "error; no reference output");
            bump(CO_ERROR); continue;
        }
        Stats tot; Quality tq; bool mm = false;
        for (size_t k = 0; k < r.outs.size(); ++k) {
            Stats s = Compare(ref.outs[k], r.outs[k]);
            Row(rows, c.id, vn, r.outs[k].name, s.mism ? "mismatch" : "ok", s.n, s.mism, s.maxAbs, s.maxRel, rq[k], "");
            tot.n += s.n; tot.mism += s.mism; tot.maxAbs = std::max(tot.maxAbs, s.maxAbs); tot.maxRel = std::max(tot.maxRel, s.maxRel);
            tq.nonfinite += rq[k].nonfinite; tq.clear += rq[k].clear; tq.distinct = std::max(tq.distinct, rq[k].distinct);
            mm = mm || s.mism;
        }
        Row(rows, c.id, vn, "*", "summary", tot.n, tot.mism, tot.maxAbs, tot.maxRel, tq, mm ? "mismatch" : "ok");
        if (mm) bump(CO_MISMATCH);
    }
    if (res.empty()) {     // a case without variants still gets a row
        Quality zero; std::string why = c.parseError.empty() ? "fewer than 2 variants" : c.parseError;
        Row(rows, c.id, "-", "-", "error", 0, 0, 0, 0, zero, why);
        Row(rows, c.id, "-", "*", "summary", 0, 0, 0, 0, zero, "error; " + why);
        worst = CO_ERROR;
    }
    return worst;
}

// ---------------------------------------------------------------- supervisor
// The real work runs in a child process (the same exe with --child). When the child dies of an unhandled
// exception the supervisor starts it again with --resume, which retries the case that was running once.
static bool ReadMarker(const std::string& path, std::string& id, int& attempt, std::string& counts) {
    std::ifstream m(path); if (!m) return false;
    std::string a; id.clear(); counts.clear(); attempt = 1;
    if (!std::getline(m, id)) return false;
    id = Trim(id);
    if (std::getline(m, a)) { int v = atoi(a.c_str()); if (v > 0) attempt = v; }
    std::getline(m, counts);
    return !id.empty();
}
static int Supervise(const Options& opt) {
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    if (job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION li{}; li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof li);
    }
    std::string base = GetCommandLineA(), marker = opt.out + ".current", lastId; int lastAttempt = 0;
    for (int crashes = 0;; ) {
        std::string cmd = base + " --child";
        if (crashes) cmd += Fmt(" --resume --restarted %d", crashes);
        std::vector<char> buf(cmd.begin(), cmd.end()); buf.push_back(0);
        STARTUPINFOA si{}; si.cb = sizeof si; PROCESS_INFORMATION pi{};
        if (!CreateProcessA(nullptr, buf.data(), nullptr, nullptr, TRUE, CREATE_SUSPENDED, nullptr, nullptr, &si, &pi)) {
            fprintf(stderr, "supervisor: CreateProcess failed (%lu)\n", GetLastError()); return 2;
        }
        if (job) AssignProcessToJobObject(job, pi.hProcess);
        ResumeThread(pi.hThread);
        WaitForSingleObject(pi.hProcess, INFINITE);
        DWORD code = 0; GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
        if (code == 0 || code == 2 || code == 3 || code == 4) return (int)code;
        ++crashes;
        std::string id, counts; int attempt = 1;
        if (!ReadMarker(marker, id, attempt, counts)) {
            fprintf(stderr, "supervisor: the run ended with code 0x%08lX outside of any case; not restarting\n", code); return (int)code;
        }
        if (id == lastId && attempt == lastAttempt) {
            fprintf(stderr, "supervisor: the run ended with code 0x%08lX twice without progress at case %s; giving up\n", code, id.c_str()); return (int)code;
        }
        lastId = id; lastAttempt = attempt;
        fprintf(stderr, "supervisor: the run ended with code 0x%08lX during case %s (attempt %d); restarting with --resume\n", code, id.c_str(), attempt);
        fflush(stderr);
    }
}

// ---------------------------------------------------------------- main
static const char* kHeader = "case\tvariant\toutput\tstatus\telements\tmismatches\tmax_abs\tmax_rel\tref_nonfinite\tref_clear\tref_distinct\tdetail\n";

static int Usage() {
    fprintf(stderr,
        "f4shadertest --cases <file> --out <results.tsv> [--adapter NVIDIA] [--abs 1e-4] [--rel 1e-3]\n"
        "             [--dump <dir>] [--only <caseid>] [--debug] [--gbv] [--resume] [--timeout <seconds>] [--no-supervisor]\n");
    return 2;
}

// appends "; note" to the detail of every summary row
static void AnnotateSummaries(std::string& rows, const std::string& note) {
    std::string out; size_t i = 0;
    while (i < rows.size()) {
        size_t e = rows.find('\n', i); if (e == std::string::npos) e = rows.size();
        std::string line = rows.substr(i, e - i);
        if (line.find("\t*\tsummary\t") != std::string::npos) line += "; " + Clean(note);
        out += line; out += "\n"; i = e + 1;
    }
    rows.swap(out);
}

static void SafeDestroy(Gpu& g) {
    __try { g.Destroy(); } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

int main(int argc, char** argv) {
    Options opt;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto val = [&]() -> const char* { if (i + 1 >= argc) { fprintf(stderr, "missing value for %s\n", a.c_str()); exit(2); } return argv[++i]; };
        if (a == "--cases") opt.cases = val();
        else if (a == "--out") opt.out = val();
        else if (a == "--adapter") opt.adapter = val();
        else if (a == "--abs") g_abs = atof(val());
        else if (a == "--rel") g_rel = atof(val());
        else if (a == "--dump") opt.dump = val();
        else if (a == "--only") opt.only = val();
        else if (a == "--debug") opt.debug = true;
        else if (a == "--gbv") opt.debug = opt.gbv = true;
        else if (a == "--resume") opt.resume = true;
        else if (a == "--timeout") opt.timeoutSec = atof(val());
        else if (a == "--no-supervisor") opt.noSupervisor = true;
        else if (a == "--child") opt.child = true;
        else if (a == "--restarted") opt.restarted = atoi(val());
        else if (a == "--test-remove") opt.testRemove = val();
        else if (a == "--test-crash") opt.testCrash = val();
        else if (a == "--test-crash-twice") { opt.testCrash = val(); opt.testCrashTwice = true; }
        else { fprintf(stderr, "unknown argument %s\n", a.c_str()); return Usage(); }
    }
    if (opt.cases.empty() || opt.out.empty()) return Usage();
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    if (!opt.child && !opt.noSupervisor) return Supervise(opt);
    InstallCrashHandlers(opt.out);

    std::vector<Case> cases; std::string err;
    if (!ParseCases(opt.cases, cases, err)) { fprintf(stderr, "%s\n", err.c_str()); return 2; }
    if (!opt.dump.empty()) CreateDirectoryA(opt.dump.c_str(), nullptr);

    // resume: cases that already have a summary row are skipped; the case that was running when the
    // previous process died is retried once, and recorded as an error when it was already a retry
    std::set<std::string> done; std::string marker = opt.out + ".current", crashed, carried, crashInfo; int crashedAttempt = 1;
    size_t counts[CO_COUNT] = {}, ran = 0, skipped = 0, recreated = 0, crashes = 0, retriedOk = 0;
    if (opt.resume) {
        std::ifstream f(opt.out);
        std::string line;
        while (std::getline(f, line)) {
            size_t a = line.find('\t'); if (a == std::string::npos) continue;
            size_t b = line.find('\t', a + 1), c2 = b == std::string::npos ? b : line.find('\t', b + 1), d = c2 == std::string::npos ? c2 : line.find('\t', c2 + 1);
            if (d == std::string::npos) continue;
            if (line.substr(c2 + 1, d - c2 - 1) == "summary") done.insert(line.substr(0, a));
        }
        if (ReadMarker(marker, crashed, crashedAttempt, carried)) {
            crashes = 1;
            std::ifstream lc(g_lastCrashPath); std::string l;
            if (std::getline(lc, l)) { size_t t = l.find('\t'); if (t != std::string::npos && l.substr(0, t) == crashed) crashInfo = Trim(l.substr(t + 1)); }
            if (crashInfo.empty()) crashInfo = "no crash record";
        }
        if (opt.restarted >= 0) {            // supervised restart: carry the counters of the earlier processes
            crashes = (size_t)opt.restarted;
            unsigned long long v[CO_COUNT + 3] = {};
            if (sscanf_s(carried.c_str(), "%llu %llu %llu %llu %llu %llu %llu %llu", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7]) == 8) {
                for (int i = 0; i < CO_COUNT; ++i) counts[i] = (size_t)v[i];
                ran = (size_t)v[5]; recreated = (size_t)v[6]; retriedOk = (size_t)v[7];
            }
        }
    }
    DeleteFileA(g_lastCrashPath);
    if (!opt.resume) DeleteFileA(marker.c_str());
    FILE* out = nullptr;
    bool fresh = !opt.resume || done.empty();
    if (fopen_s(&out, opt.out.c_str(), fresh ? "wb" : "ab") || !out) { fprintf(stderr, "cannot open %s\n", opt.out.c_str()); return 2; }
    if (fresh) { fputs(kHeader, out); fflush(out); }

    Gpu g; g.adapterSub = opt.adapter; g.debug = opt.debug; g.gbv = opt.gbv; g.timeoutMs = (DWORD)(opt.timeoutSec * 1000);
    if (!g.Create(err)) { fprintf(stderr, "%s\n", err.c_str()); return 2; }
    printf("adapter: %s\ncases: %zu  abs=%g rel=%g\n", g.desc.c_str(), cases.size(), g_abs, g_rel); fflush(stdout);

    static const char* names[CO_COUNT] = { "ok", "mismatch", "pso_failed", "error", "device_lost" };
    DWORD t0 = GetTickCount();
    for (size_t ci = 0; ci < cases.size(); ++ci) {
        const Case& c = cases[ci];
        if (!opt.only.empty() && c.id != opt.only) continue;
        if (done.count(c.id)) { ++skipped; continue; }
        std::string rows, note;
        g_attempt = 1;
        if (opt.resume && !crashed.empty() && c.id == crashed) {
            crashed.clear();
            if (crashedAttempt >= 2) {
                Quality zero; std::string why = "process died during this case in a previous run and again in the retry: " + crashInfo;
                for (auto& v : c.variants) {
                    Row(rows, c.id, v.name, "-", "error", 0, 0, 0, 0, zero, why);
                    Row(rows, c.id, v.name, "*", "summary", 0, 0, 0, 0, zero, "error; " + why);
                }
                fputs(rows.c_str(), out); fflush(out); ++counts[CO_ERROR]; ++ran;
                DeleteFileA(marker.c_str());
                continue;
            }
            g_attempt = 2; note = "retried after crash: " + crashInfo;
        }
        {
            FILE* m = nullptr;
            if (!fopen_s(&m, marker.c_str(), "wb") && m) {
                fprintf(m, "%s\n%d\n%zu %zu %zu %zu %zu %zu %zu %zu\n", c.id.c_str(), g_attempt, counts[0], counts[1], counts[2], counts[3], counts[4], ran, recreated, retriedOk);
                fclose(m);
            }
        }
        bool recreate = false, hung = false;
        CaseOutcome o = RunCase(g, c, opt, rows, recreate, hung);
        g_phase = "between-cases";
        if (!note.empty()) { AnnotateSummaries(rows, note); ++retriedOk; }
        fputs(rows.c_str(), out); fflush(out);
        ++counts[o]; ++ran;
        if (hung) {
            // GPU work that never finishes and no device removal: nothing can be released safely
            DeleteFileA(marker.c_str()); fclose(out);
            fprintf(stderr, "case %s: wait timed out without device removal; exiting with code 3 (rerun with --resume)\n", c.id.c_str());
            fflush(stderr); fflush(stdout);
            TerminateProcess(GetCurrentProcess(), 3);
        }
        if (recreate) {
            ++recreated;
            bool ok = false;
            for (int attempt = 0; attempt < 10 && !ok; ++attempt) {
                g.Destroy(); Sleep(attempt ? 1000 : 100);
                ok = g.Create(err);
            }
            if (!ok) { fprintf(stderr, "cannot recreate the device after case %s: %s (rerun with --resume)\n", c.id.c_str(), err.c_str()); DeleteFileA(marker.c_str()); fclose(out); return 4; }
        }
        if (ran % 50 == 0) {
            printf("%zu/%zu  ok %zu  mismatch %zu  pso_failed %zu  error %zu  device_lost %zu  (%.1f s)\n", ci + 1, cases.size(),
                counts[CO_OK], counts[CO_MISMATCH], counts[CO_PSO], counts[CO_ERROR], counts[CO_LOST], (GetTickCount() - t0) / 1000.0);
            fflush(stdout);
        }
    }
    DeleteFileA(marker.c_str());
    fclose(out);
    printf("done: %zu cases run, %zu skipped", ran, skipped);
    for (int i = 0; i < CO_COUNT; ++i) printf(", %s %zu", names[i], counts[i]);
    printf(", device recreated %zu times, %.1f s, crashes %zu (retried ok or with a result: %zu)\n", recreated, (GetTickCount() - t0) / 1000.0, crashes, retriedOk);
    fflush(stdout);
    g_phase = "shutdown"; SetCur("-", nullptr);
    SafeDestroy(g);
    return 0;
}
