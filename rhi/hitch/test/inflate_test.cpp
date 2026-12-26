// inflate_test: rhi\hitch\fast_inflate.h against the user's own texture archives (read only) and against damaged data.
//   inflate_test <Data folder> [seconds]     every chunk of a sample of every archive; prints totals and speeds
// Input and output end at a page that may not be touched, so a read or write past either is a crash, not a pass.
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <vector>
#include <string>
#include <thread>
#include <atomic>
#include <mutex>
#include "../fast_inflate.h"
#pragma pack(push, 1)
struct Tex { char pad[13]; unsigned char chunks; unsigned short hdr, h, w; unsigned char mips, fmt; unsigned short tile; };
struct Chunk { unsigned long long at; unsigned packed, size; unsigned short a, b; unsigned end; };
#pragma pack(pop)
static_assert(sizeof(Tex) == 24 && sizeof(Chunk) == 24, "records");
struct Fence { unsigned char* base = nullptr; size_t room = 0;   // memory whose end is the end of a page that is followed by a fenced one
    unsigned char* End(size_t n) { if (n > room) { if (base) VirtualFree(base, 0, MEM_RELEASE); room = (n + 0x10ffff) & ~(size_t)0xffff; base = (unsigned char*)VirtualAlloc(nullptr, room + 4096, MEM_RESERVE, PAGE_NOACCESS); if (!base || !VirtualAlloc(base, room, MEM_COMMIT, PAGE_READWRITE)) { printf("no memory\n"); exit(2); } } return base + room - n; } };
int main(int argc, char** argv)
{
    const std::string dir = argc > 1 ? argv[1] : "."; const double seconds = argc > 2 ? atof(argv[2]) : 40; std::vector<std::string> files;
    WIN32_FIND_DATAA fd; HANDLE h = FindFirstFileA((dir + "\\*Textures*.ba2").c_str(), &fd); if (h == INVALID_HANDLE_VALUE) { printf("no archives\n"); return 2; } do files.push_back(dir + "\\" + fd.cFileName); while (FindNextFileA(h, &fd)); FindClose(h);
    std::atomic<unsigned> next{ 0 }; std::atomic<unsigned long long> good{ 0 }, bad{ 0 }, bytes{ 0 }, packed{ 0 }, ns{ 0 }, hurt{ 0 }, hurtTaken{ 0 }, plain{ 0 }; const ULONGLONG t0 = GetTickCount64(); LARGE_INTEGER hz; QueryPerformanceFrequency(&hz); std::mutex say;
    auto work = [&](unsigned seed) {
        Fence in, out, in2, out2; std::vector<char> name; srand(seed);
        for (unsigned i; (i = next++) < files.size();) {
            FILE* f = nullptr; if (fopen_s(&f, files[i].c_str(), "rb") || !f) continue; struct { char m[4]; unsigned v; char t[4]; unsigned n; unsigned long long names; } head; if (fread(&head, 24, 1, f) != 1 || memcmp(head.t, "DX10", 4)) { fclose(f); continue; }
            std::vector<std::vector<Chunk>> all(head.n); for (auto& c : all) { Tex t; fread(&t, 24, 1, f); c.resize(t.chunks); if (t.chunks) fread(c.data(), 24, t.chunks, f); }
            const ULONGLONG start = GetTickCount64(); const double share = seconds * 1000 * 6 / files.size(); size_t step = all.size() / 97 + 1; if (step % 2 == 0) ++step; unsigned long long here = 0;
            if (all.empty()) { fclose(f); continue; } for (size_t k = seed % 7 % all.size(), n = 0; n < all.size() && GetTickCount64() - start < share; k = (k + step) % all.size(), ++n) for (const Chunk& c : all[k]) {
                if (!c.packed) { ++plain; continue; } unsigned char* p = in.End(c.packed); _fseeki64(f, (long long)c.at, SEEK_SET); if (fread(p, 1, c.packed, f) != c.packed) { ++bad; continue; } unsigned char* o = out.End(c.size);
                LARGE_INTEGER a, b; QueryPerformanceCounter(&a); const bool ok = finflate::Unpack(p, c.packed, o, c.size); QueryPerformanceCounter(&b); ns += (unsigned long long)((b.QuadPart - a.QuadPart) * 1e9 / hz.QuadPart);
                if (ok) ++good; else { ++bad; std::lock_guard<std::mutex> l(say); printf("NOT UNPACKED: %s, texture %zu, %u -> %u bytes\n", files[i].c_str(), k, c.packed, c.size); } bytes += c.size; packed += c.packed; ++here;
                if (c.packed < 200000 && rand() % 4 == 0) for (int d = 0; d < 6; ++d) {   // damaged: bytes changed, cut short, the wrong size asked for
                    const unsigned keep = d == 4 ? c.packed * (rand() % 100) / 100 : c.packed; const unsigned want = d == 5 ? c.size - 1 - rand() % 64 % c.size : c.size; unsigned char* q = in2.End(keep); memcpy(q, p, keep);
                    if (d < 4) for (int e = 0; e < 1 + d * 3; ++e) q[((unsigned)rand() * 32768u + rand()) % keep] ^= 1 + rand() % 255; ++hurt; unsigned char* r = out2.End(want); if (finflate::Unpack(q, keep, r, want) && memcmp(r, o, want)) ++hurtTaken; }
            }
            fclose(f);
        }
    };
    std::vector<std::thread> t; for (unsigned i = 0; i < 6; ++i) t.emplace_back(work, i + 1); for (auto& x : t) x.join();
    const double mb = bytes / 1048576.0; printf("RESULT inflate: %zu archives, %llu chunks unpacked with the right checksum, %llu NOT, %llu stored plain; %.0f MB packed -> %.0f MB, %.0f MB/s a thread; damaged: %llu tried, %llu wrong results taken for right; %.1f s -> %s\n",
        files.size(), good.load(), bad.load(), plain.load(), packed / 1048576.0, mb, mb / (ns / 1e9), hurt.load(), hurtTaken.load(), (GetTickCount64() - t0) / 1000.0, bad == 0 && hurtTaken == 0 && good > 1000 ? "PASS" : "FAILED");
    return bad || hurtTaken || good <= 1000 ? 1 : 0;
}
