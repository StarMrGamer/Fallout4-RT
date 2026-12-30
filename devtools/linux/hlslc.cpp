// A stand-in for fxc.exe over d3dcompiler_47.dll: compiles many shaders in one start.
// hlslc.exe list.txt; each line, tab separated: source, entry, profile, output, defines (NAME=VALUE;NAME=VALUE).
#include <windows.h>
#include <d3dcompiler.h>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>
int main(int argc, char** argv)
{
    if (argc < 2) return 2;
    std::ifstream in(argv[1]); std::string line; int bad = 0, n = 0;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::vector<std::string> f; std::stringstream ss(line); std::string x; while (std::getline(ss, x, '\t')) f.push_back(x);
        if (f.size() < 4) continue;
        std::vector<std::string> kv; if (f.size() > 4) { std::stringstream d(f[4]); while (std::getline(d, x, ';')) if (!x.empty()) { size_t e = x.find('='); kv.push_back(x.substr(0, e)); kv.push_back(e == std::string::npos ? "1" : x.substr(e + 1)); } }
        std::vector<D3D_SHADER_MACRO> m; for (size_t i = 0; i < kv.size(); i += 2) m.push_back({ kv[i].c_str(), kv[i + 1].c_str() }); m.push_back({ nullptr, nullptr });
        ID3DBlob *code = nullptr, *err = nullptr; std::wstring src(f[0].begin(), f[0].end());
        HRESULT hr = D3DCompileFromFile(src.c_str(), m.data(), D3D_COMPILE_STANDARD_FILE_INCLUDE, f[1].c_str(), f[2].c_str(), D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err); ++n;
        if (FAILED(hr)) { ++bad; printf("FAILED %s 0x%08lx %s\n", f[3].c_str(), hr, err ? (const char*)err->GetBufferPointer() : ""); }
        else std::ofstream(f[3], std::ios::binary).write((const char*)code->GetBufferPointer(), (std::streamsize)code->GetBufferSize());
        if (code) code->Release(); if (err) err->Release();
    }
    printf("%d compiled, %d failed\n", n - bad, bad); return bad ? 1 : 0;
}
