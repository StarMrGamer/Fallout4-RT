// Which triangles of a mesh are thin sheets (leaves, cloth) and which are the skin of a body (a trunk, a branch)?
// For rtp::INST_THIN_TRI (rt_common.hlsli, RT_INST_THIN_TRI; docs\port\rt_transmission.md section 3.2): the game's
// trees draw trunk and leaves from one texture atlas with one alpha-tested material, so the material cannot tell them
// apart, and a trunk that let light through would glow on its shaded side.
//
// The mesh is split into pieces that hang together (corners at the same position are one vertex). Over a piece the
// triangles' normals times their areas are added up: for a closed body, or a tube, or anything else that wraps round
// on itself, they cancel; for a card they add up to its whole area; a dome of leaves open underneath keeps half.
// A piece whose sum is at least `flat` times its area is thin. 0 makes every triangle thin.
// Needs triangles wound alike within a piece (the game draws these two-sided, so nothing else depends on it): a card
// modelled as two triangles back to back at the same corners cancels and is taken as a body.
#pragma once
#include <vector>
#include <algorithm>
#include <cmath>
#include <cstring>

namespace rtp {

// corner(i, float out[3]): the position of corner i (triangle i / 3, corner i % 3). thin: one byte a triangle.
template <class Corner> void ThinTriangles(unsigned tris, Corner corner, float flat, std::vector<unsigned char>& thin)
{
    struct Key { unsigned a, b, c, at; };
    const size_t n = (size_t)tris * 3; std::vector<Key> keys(n); std::vector<float> p(n * 3);
    for (size_t i = 0; i < n; ++i) { float* v = &p[i * 3]; corner((unsigned)i, v); for (int k = 0; k < 3; ++k) v[k] += 0.0f;   // (minus zero is zero)
        memcpy(&keys[i].a, v, 12); keys[i].at = (unsigned)i; }
    std::sort(keys.begin(), keys.end(), [](const Key& x, const Key& y) { return x.a != y.a ? x.a < y.a : x.b != y.b ? x.b < y.b : x.c < y.c; });
    std::vector<unsigned> id(n); unsigned count = 0;
    for (size_t i = 0; i < n; ++i) { if (i && (keys[i].a != keys[i - 1].a || keys[i].b != keys[i - 1].b || keys[i].c != keys[i - 1].c)) ++count; id[keys[i].at] = count; }
    if (n) ++count;
    std::vector<unsigned> parent(count); for (unsigned i = 0; i < count; ++i) parent[i] = i;
    auto find = [&](unsigned x) { while (parent[x] != x) { parent[x] = parent[parent[x]]; x = parent[x]; } return x; };
    for (unsigned t = 0; t < tris; ++t) for (int k = 1; k < 3; ++k) { const unsigned a = find(id[(size_t)t * 3]), b = find(id[(size_t)t * 3 + k]); if (a != b) parent[b] = a; }
    std::vector<double> sum((size_t)count * 4, 0.0);   // per piece: the normals times twice the areas, and twice the area
    auto cross = [&](unsigned t, double* c) { const float* a = &p[(size_t)t * 9]; const double u[3] = { (double)a[3] - a[0], (double)a[4] - a[1], (double)a[5] - a[2] }, v[3] = { (double)a[6] - a[0], (double)a[7] - a[1], (double)a[8] - a[2] };
        c[0] = u[1] * v[2] - u[2] * v[1]; c[1] = u[2] * v[0] - u[0] * v[2]; c[2] = u[0] * v[1] - u[1] * v[0]; };
    for (unsigned t = 0; t < tris; ++t) { double c[3]; cross(t, c); double* s = &sum[(size_t)find(id[(size_t)t * 3]) * 4]; s[0] += c[0]; s[1] += c[1]; s[2] += c[2]; s[3] += std::sqrt(c[0] * c[0] + c[1] * c[1] + c[2] * c[2]); }
    thin.resize(tris);
    for (unsigned t = 0; t < tris; ++t) { const double* s = &sum[(size_t)find(id[(size_t)t * 3]) * 4];
        thin[t] = !(s[3] > 0) || std::sqrt(s[0] * s[0] + s[1] * s[1] + s[2] * s[2]) >= (double)flat * s[3] ? 1 : 0; }
}

}
