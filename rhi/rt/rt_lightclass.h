// Which of the game's local lights come from something one can see (docs\port\rt_lights.md section 8; check R11).
// The original game lights rooms with lamps AND with "fill" lights the level designers placed with no fixture, to fake
// the light a room's surfaces bounce. Once every light casts a traced shadow, a fill throws shadows from nowhere.
// This header is the part of the classification that needs nothing of the game: the facts the take stage read for a
// light (rhi\f4rhi.cpp: LightFactsRead) go in, a class and the number of the rule that gave it come out. It is used by
// rhi\f4rhi.cpp and by rhi\rt\test\lights_test.cpp (which is why it is here and has no includes of the game's).
#pragma once
#include <cstdint>
#include <cstdlib>
#include <cstring>

namespace rtp {

enum LightClass : unsigned char { LC_UNKNOWN = 0, LC_FIXTURE = 1, LC_EFFECT = 2, LC_FILL = 3 };
inline const char* LightClassName(int c) { static const char* const n[4] = { "unknown", "fixture", "effect", "fill" }; return n[c & 3]; }
// rtp::Light::flags, bits 8 and 9: the class, for the debug view (LightsIn::view 4) alone
enum : unsigned { LIGHT_CLASS_SHIFT = 8, LIGHT_CLASS_MASK = 3u << LIGHT_CLASS_SHIFT };

// TESObjectLIGH::flags (+0x154) as the game's code tests them (TESObjectLIGH::GenDynamic 0x140320a60 and its callers)
enum : uint32_t { LIGH_DYNAMIC = 0x1, LIGH_CARRIED = 0x2, LIGH_NEGATIVE = 0x4, LIGH_FLICKER = 0x8, LIGH_OFF = 0x20, LIGH_PULSE = 0x180,
                  LIGH_SHADOW_SPOT = 0x400, LIGH_SHADOW_HEMI = 0x800, LIGH_SHADOW_OMNI = 0x1000, LIGH_PORTAL_STRICT = 0x2000, LIGH_NONSHADOW_SPOT = 0x4000,
                  LIGH_NO_SPECULAR = 0x8000, LIGH_ATTEN_ONLY = 0x10000, LIGH_AMBIENT_ONLY = 0x100000 };
enum : unsigned char { FORM_LIGH = 0x22, FORM_REFR = 0x40, FORM_ACHR = 0x41 };

// What could be read of one light. Everything is "as far as it could be read": the *Known fields say what was.
struct LightFacts {
    // the BSLight itself
    bool temporary = false;         // BSLight +0x17e (the muzzle flash sets it)
    bool playerLight = false;       // it is the player's Pip-Boy light / headlamp (PlayerCharacter +0xc38)
    bool ambientOnly = false, attenuationOnly = false, specular = true, dynamic = false, portalStrict = false;   // +0x171, +0x179, +0x178, +0x172, +0x173
    bool shadowInGame = false;      // the game drew it with a shadow map
    bool lensFlare = false, gobo = false;   // +0x188, +0x158 set
    unsigned shape = 0;             // +0x180: 2 sphere, 3 hemisphere, 5 box, 6 cone
    float radius = 0, intensity = 0;   // NiLight radius; luma of pow(diffuse, 2.2) x fade x dimmer
    // the scene graph above its NiLight
    bool parentKnown = false;       // false: the NiLight hangs nowhere (attached through a queue, or the first-person Pip-Boy light)
    bool ownerKnown = false;        // a reference was found on a fade node above it (as TESObjectREFR::FindReferenceFor3D 0x140408580 walks)
    uint32_t refFormId = 0, baseFormId = 0; unsigned char refFormType = 0, baseFormType = 0;
    unsigned ownerGeometry = 0;     // drawn shapes under the owner's root (0: a bare light)
    bool ownerEmissive = false;     // one of them gives off light itself
    // the base form when it is a light (TESObjectLIGH)
    bool lighKnown = false; uint32_t lighFlags = 0; bool lighModel = false, lighSound = false, lighGodRays = false, lighLensFlare = false, lighGobo = false;
    // the ray tracing scene
    bool emissiveKnown = false;     // the scene's shapes carry what they give off this frame
    float emissiveDistance = 1e30f; // from the light to the nearest shape that gives off light, less that shape's radius (1e30: none)
};
// The signs that a light form is a real source (rule LR_SIGNS), one bit each, so that a census can say which decided.
enum : unsigned { LSIGN_FLICKER = 1, LSIGN_PULSE = 2, LSIGN_FLARE = 4, LSIGN_TEXTURE = 8, LSIGN_GODRAYS = 16, LSIGN_SOUND = 32 };
inline unsigned LightSigns(const LightFacts& f)
{
    unsigned s = (f.lensFlare ? LSIGN_FLARE : 0u) | (f.gobo ? LSIGN_TEXTURE : 0u);
    if (f.lighKnown) s |= ((f.lighFlags & LIGH_FLICKER) ? LSIGN_FLICKER : 0u) | ((f.lighFlags & LIGH_PULSE) ? LSIGN_PULSE : 0u) | (f.lighLensFlare ? LSIGN_FLARE : 0u) | (f.lighGobo ? LSIGN_TEXTURE : 0u) |
                          (f.lighGodRays ? LSIGN_GODRAYS : 0u) | (f.lighSound ? LSIGN_SOUND : 0u);
    return s;
}
// "flicker pulse flare" ... into buf (empty: none)
inline const char* LightSignNames(unsigned signs, char* buf, size_t size)
{
    static const char* const n[6] = { "flicker", "pulse", "flare", "projected-texture", "god-rays", "sound" }; size_t at = 0; if (!size) return ""; buf[0] = 0;
    for (int i = 0; i < 6; ++i) { if (!(signs & (1u << i))) continue;
        if (at && at + 1 < size) buf[at++] = ' ';
        for (const char* c = n[i]; *c && at + 1 < size; ++c) buf[at++] = *c;
        buf[at] = 0; }
    return buf;
}
// The thresholds (rhi\f4rhi.cpp reads each from F4RHI_LIGHTCLASS_<NAME>)
struct LightClassRules {
    float emissiveReach = 0.25f;    // EMISSIVE: a glowing shape within this share of the light's radius makes it a fixture ...
    float emissiveMin = 48, emissiveMax = 256;   // EMISSIVE_MIN, EMISSIVE_MAX: ... but never less than this many units, nor more
    bool  signs = true;             // SIGNS: a light form that flickers or pulses, or has a lens flare, a projected texture, god rays or a sound, is a real source
    bool  shadowIsSource = true;    // SHADOW: a light the designers gave a shadow map is a real source
    bool  modelIsSource = true;     // MODEL: a light form with a model whose shapes are drawn is a fixture
    bool  foreignIsSource = true;   // OWNER: a light inside an object that is not a light form (a lamp's own nif, an addon node) is a fixture
    float fillMinRadius = 0;        // FILL_RADIUS: a bare light of a smaller radius than this is left "unknown" rather than called a fill (0: any)
    float fillMaxIntensity = 0;     // FILL_INTENSITY: so is one brighter than this (0: any)
};
enum LightRule { LR_NONE = 0, LR_OVERRIDE_REF, LR_OVERRIDE_BASE, LR_TEMPORARY, LR_PLAYER, LR_ACTOR_OR_EFFECT_REF, LR_NO_PARENT, LR_NO_OWNER, LR_FOREIGN_OWNER,
                 LR_OWN_EMISSIVE, LR_MODEL, LR_SIGNS, LR_SHADOW, LR_EMISSIVE_NEAR, LR_NO_EMISSIVE_DATA, LR_TOO_SMALL_OR_BRIGHT, LR_BARE, LR_COUNT };
inline const char* LightRuleName(int r)
{
    static const char* const n[LR_COUNT] = { "-", "listed by its reference's id", "listed by its base form's id", "a temporary light (muzzle flash)", "the player's own light",
        "on an actor, projectile, explosion or hazard", "its light hangs nowhere yet", "no reference above it", "inside an object that is not a light form",
        "its own model glows", "a light form with a drawn model", "flickers, pulses, or has a flare / projected texture / god rays / sound", "the game gave it a shadow map",
        "a glowing shape is near", "nothing known of glowing shapes", "a bare light, but small or bright", "a bare light with nothing glowing near" };
    return r >= 0 && r < LR_COUNT ? n[r] : "?";
}
// The per-form list: ids -> class, the reference's id looked up before the base form's.
struct LightOverride { uint32_t id; LightClass cls; };
inline bool FindLightOverride(const LightOverride* table, size_t count, uint32_t id, LightClass* out)
{
    if (!id) return false;
    for (size_t i = 0; i < count; ++i) if (table[i].id == id) { *out = table[i].cls; return true; }
    return false;
}
// One line of the list's file: "<form id, hexadecimal> <fixture|effect|fill|unknown>", anything after '#' ignored.
inline bool ParseLightOverride(const char* line, LightOverride* out)
{
    char buf[128]; size_t n = 0; for (; line[n] && line[n] != '#' && line[n] != '\r' && line[n] != '\n' && n + 1 < sizeof buf; ++n) buf[n] = line[n]; buf[n] = 0;
    char* end = nullptr; const unsigned long id = strtoul(buf, &end, 16); if (end == buf || !id) return false;
    while (*end == ' ' || *end == '\t' || *end == ',' || *end == '=') ++end;
    char* stop = end; while (*stop && *stop != ' ' && *stop != '\t') ++stop; *stop = 0;
    for (int c = 0; c < 4; ++c) if (!_stricmp(end, LightClassName(c))) { out->id = (uint32_t)id; out->cls = (LightClass)c; return true; }
    return false;
}

// The class of a light, and through `rule` why. Order matters: what is certain first.
//  effect   it will be gone in a moment or moves with someone: never touched by the fill modes
//  fixture  it belongs to something one can see giving off light
//  fill     a bare placed light with nothing that glows near it
//  unknown  could not be told (treated as a fixture by everything that acts on the class)
inline LightClass ClassifyLight(const LightFacts& f, const LightClassRules& r, const LightOverride* table = nullptr, size_t tableCount = 0, int* rule = nullptr)
{
    int dummy; int& why = rule ? *rule : dummy; LightClass c;
    if (FindLightOverride(table, tableCount, f.refFormId, &c)) { why = LR_OVERRIDE_REF; return c; }
    if (FindLightOverride(table, tableCount, f.baseFormId, &c)) { why = LR_OVERRIDE_BASE; return c; }
    if (f.temporary) { why = LR_TEMPORARY; return LC_EFFECT; }
    if (f.playerLight) { why = LR_PLAYER; return LC_EFFECT; }
    if (f.ownerKnown && f.refFormType != FORM_REFR) { why = LR_ACTOR_OR_EFFECT_REF; return LC_EFFECT; }   // (a plain placed reference is type 0x40; actors, projectiles, explosions and hazards are their own types)
    if (!f.parentKnown) { why = LR_NO_PARENT; return LC_UNKNOWN; }
    if (!f.ownerKnown) { why = LR_NO_OWNER; return LC_UNKNOWN; }
    if (f.baseFormType != FORM_LIGH) { why = LR_FOREIGN_OWNER; return r.foreignIsSource ? LC_FIXTURE : LC_UNKNOWN; }
    if (f.ownerEmissive) { why = LR_OWN_EMISSIVE; return LC_FIXTURE; }
    if (r.modelIsSource && f.lighKnown && f.lighModel && f.ownerGeometry) { why = LR_MODEL; return LC_FIXTURE; }
    if (r.signs && LightSigns(f)) { why = LR_SIGNS; return LC_FIXTURE; }
    if (r.shadowIsSource && (f.shadowInGame || (f.lighKnown && (f.lighFlags & (LIGH_SHADOW_SPOT | LIGH_SHADOW_HEMI | LIGH_SHADOW_OMNI))))) { why = LR_SHADOW; return LC_FIXTURE; }
    if (!f.emissiveKnown) { why = LR_NO_EMISSIVE_DATA; return LC_UNKNOWN; }
    float reach = r.emissiveReach * f.radius; if (reach < r.emissiveMin) reach = r.emissiveMin; if (reach > r.emissiveMax) reach = r.emissiveMax;
    if (f.emissiveDistance <= reach) { why = LR_EMISSIVE_NEAR; return LC_FIXTURE; }
    if ((r.fillMinRadius > 0 && f.radius < r.fillMinRadius) || (r.fillMaxIntensity > 0 && f.intensity > r.fillMaxIntensity)) { why = LR_TOO_SMALL_OR_BRIGHT; return LC_UNKNOWN; }
    why = LR_BARE; return LC_FILL;
}
// The distance within which a glowing shape makes a light of this radius a fixture (for the census's printout)
inline float LightEmissiveReach(float radius, const LightClassRules& r) { float v = r.emissiveReach * radius; return v < r.emissiveMin ? r.emissiveMin : v > r.emissiveMax ? r.emissiveMax : v; }

// What F4RHI_LIGHTFILL does with the fills among `count` lights (cls[i]: the class of lights[i]; Light is rtp::Light):
//   0 nothing; 1 lit but not shadowed (LIGHT_NOSHADOW, bit 3); 2 their colour times `scale`; 3 taken out of the list;
//   4 shadowed softly: their rays stop LightFillNear() short of the light (flags bits 10-15, in units of 4; a stop a
//     shade already gave the light is kept if longer), their colour times `scale` (1 unless asked for); the pass
//     gives lights of class fill the source radius Constants::lsFillSize while that is above 0.
// Every light also gets its class in its flags (for the debug view). keys, when given, is kept in step with the list
// (mode 3 closes the gaps). Returns the new count.
// How far from a fill its rays stop in mode 4: `fixed` when 0 or more, else a quarter of the radius, 32 to 192 units.
// (What can be stored: 0 to 252 in steps of 4, rounded up.)
inline float LightFillNear(float radius, float fixed)
{
    float d = fixed >= 0 ? fixed : 0.25f * radius; if (fixed < 0) d = d < 32 ? 32 : d > 192 ? 192 : d;
    return d > 252 ? 252 : d;
}
template <class Light, class Key>
inline unsigned ApplyLightFill(Light* lights, Key* keys, const unsigned char* cls, unsigned count, int mode, float scale, float fillNear = -1)
{
    unsigned n = 0;
    for (unsigned i = 0; i < count; ++i) {
        Light l = lights[i]; const bool fill = cls[i] == LC_FILL;
        l.flags = (l.flags & ~(unsigned)LIGHT_CLASS_MASK) | ((unsigned)(cls[i] & 3) << LIGHT_CLASS_SHIFT);
        if (fill && mode == 3) continue;
        if (fill && mode == 1) l.flags |= 8u;
        if (fill && (mode == 2 || mode == 4)) for (int k = 0; k < 3; ++k) l.color[k] *= scale;
        if (fill && mode == 4) { unsigned stop = (unsigned)((LightFillNear(l.radius, fillNear) + 3.999f) / 4), had = (l.flags >> 10) & 63u; if (stop > 63) stop = 63; if (stop < had) stop = had;
            l.flags = (l.flags & ~(63u << 10)) | (stop << 10); }
        lights[n] = l; if (keys) keys[n] = keys[i]; ++n;
    }
    return n;
}

}
