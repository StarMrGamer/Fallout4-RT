// Which rows of the options window belong to one maker's cards, whether this PC's card sees them, and which choices of a row are not offered. Pure (test\options_test.cpp goes
// through every case); the makers' libraries are asked in cards.inl.
#pragma once
#include <cstring>

namespace f4cards {
enum : unsigned { kNvidia = 0x10de, kAmd = 0x1002, kIntel = 0x8086 };   // the makers' numbers as DXGI gives them
// kNo: the maker's library refuses this card. kMissing: only a file, the driver or this build stands in the way.
enum Answer { kUnknown, kYes, kNo, kMissing };
struct Row { const char* option; unsigned maker; };
inline const Row kRows[] = {
    { "F4RHI_DLSS_RR", kNvidia }, { "F4RHI_DLSS_RR_HUE", kNvidia },   // Ray Reconstruction and what works only under it
    { "F4RHI_RAYREGEN", kAmd },                                                                            // Ray Regeneration
};
// card: 0 when it is not known (no device yet, the tests without one): everything is shown. rr, rg: the answers for Ray Reconstruction and Ray Regeneration.
inline bool Shown(const char* option, unsigned card, Answer rr, Answer rg)
{
    if (card) for (const Row& r : kRows) if (!strcmp(r.option, option)) return card == r.maker && (r.maker == kNvidia ? rr : rg) != kNo;
    return true;
}
// A row with fewer choices on one maker's cards (maker 0: on every card). gone: the value that is not offered there; instead: what a file or start script that names it gets.
struct Fewer { const char* option; unsigned maker; const char* gone; const char* instead; const char* values; const char* names; const char* text; };
inline const Fewer kFewer[] = {
    // All glossy surfaces ("On" up to 1.3): one ray for four pixels, on surfaces the game means to be matt as well: noisy, and never tuned in the game. Metal counts instead
    { "F4RHI_RTREFLECT", 0, "1", "metal", "0|lite|metal", "Off|Lite|Metal", "Ray-traced reflections. Metal: metal alone, whole parts of it (needs Metal surfaces). Lite: shiny cube-mapped surfaces only, short rays." },
};
}
