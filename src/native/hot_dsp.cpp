// Native replacements of two hot FMOD reverb routines (hot_dsp.h): NATIVE_OVERRIDES in tools/recomp/game.py.
#include "win.h"
#define HD_PTR(a) native::Ptr<float>(a)
#include "hot_dsp.h"

using namespace native;

// thiscall, stdcall args (in, out, count); the mix constants live in the exe's .rdata.
extern "C" void Native_011176b0(Ctx* c) {
    const uint32_t in = Arg(c, 0), out = Arg(c, 1), n = Arg(c, 2);
    HdFdn(Ptr<uint32_t>(c->ecx), Ptr<float>(in), Ptr<float>(out), n, HdLd(Ptr<float>(0x197d8b0)),
          RF32(0x1699070), RF32(0x169f850));
    c->edx = in + 4 * n;
    Return(c, out + 4 * n, 3);
}

// thiscall, stdcall args (in, out0, out1, count)
extern "C" void Native_01116f60(Ctx* c) {
    HdTaps(Ptr<uint8_t>(c->ecx), Ptr<float>(Arg(c, 0)), Ptr<float>(Arg(c, 1)), Ptr<float>(Arg(c, 2)), Arg(c, 3));
    Return(c, c->eax, 4);
}

// cdecl (n, data)
extern "C" void Native_010fa3c0(Ctx* c) {
    HdFft((int32_t)Arg(c, 0), Ptr<float>(Arg(c, 1)));
    Return(c, c->eax);
}

// usercall: eax = coefficients, edi = state; stack args (object, count). Leaves the original's final eax/ecx/edx.
extern "C" void Native_011035c0(Ctx* c) {
    const uint32_t count = Arg(c, 1);
    HdChain(Ptr<float>(c->eax), Ptr<float>(c->edi), Ptr<uint8_t>(Arg(c, 0)), count);
    if (count) { c->eax = 16 * (count - 1); c->edx = 4 * count; }
    c->ecx = count;
    Return(c, c->eax);
}

// thiscall, stdcall args (buf, count, filter index): the biquad of a FMOD filter unit, scalar and 4-wide. eax as the
// original leaves it: y1 of the state after a scalar loop, else the state's address.
extern "C" void Native_010c2360(Ctx* c) {
    const uint32_t st = R32(c->ecx + 0xa0) + 16 * Arg(c, 2);
    HdBiquad(Ptr<float>(c->ecx + 0x80), Ptr<float>(st), Ptr<float>(Arg(c, 0)), Arg(c, 1));
    Return(c, R32(st + 8), 3);
}
extern "C" void Native_010c28e0(Ctx* c) {
    const uint32_t st = R32(c->ecx + 0xa0) + 16 * Arg(c, 2), buf = Arg(c, 0), n = Arg(c, 1);
    HdBiquadBlock(Ptr<float>(c->ecx), Ptr<float>(st), Ptr<float>(buf), buf, n);
    const uint32_t head = (buf & 15) ? std::min((16 - (buf & 15)) >> 2, n) : 0;
    Return(c, ((n - head) & 3) ? R32(st + 8) : st, 3);
}
