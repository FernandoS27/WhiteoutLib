// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "curves.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <limits>
#include <span>
#include <utility>

#include "granny_file.h"
#include "granny_layout.h"

// Every expression below keeps D2R.exe's operation order, in single precision
// unless noted: that is what makes the port bit-exact. Nothing may fuse a
// multiply and an add (CMake builds this file with -ffp-contract=off).

namespace whiteout::models::d2r::detail {
namespace {

namespace L = layout;

constexpr std::string_view kFormatNames[kCurveFormatCount] = {
    "DaKeyframes32f", "DaK32fC32f",   "DaIdentity",   "DaConstant32f", "D3Constant32f",
    "D4Constant32f",  "DaK16uC16u",   "DaK8uC8u",     "D4nK16uC15u",   "D4nK8uC7u",
    "D3K16uC16u",     "D3K8uC8u",     "D9I1K16uC16u", "D9I3K16uC16u",  "D9I1K8uC8u",
    "D9I3K8uC8u",     "D3I1K32fC32f", "D3I1K16uC16u", "D3I1K8uC8u"};

/// D2R.exe's stack buffers for a knot window: 8 knots, 56 control floats.
constexpr i32 kWindowKnots = 8;
constexpr i32 kWindowFloats = 56;

f32 fromBits(u32 bits) {
    f32 v;
    std::memcpy(&v, &bits, sizeof v);
    return v;
}

u32 toBits(f32 v) {
    u32 bits;
    std::memcpy(&bits, &v, sizeof bits);
    return bits;
}

/// cvttss2si: NaN and values out of range give INT_MIN.
i32 truncateToInt(f32 v) {
    return v >= -2147483648.0f && v < 2147483648.0f ? static_cast<i32>(v)
                                                    : std::numeric_limits<i32>::min();
}

/// The CRT's sqrt of a negative double returns the default NaN.
f64 sqrtOrNaN(f64 v) {
    return v < 0.0 ? -std::numeric_limits<f64>::quiet_NaN() : std::sqrt(v);
}

// dword_1416A65C0: a quaternion component's scale and offset, picked by a nibble.
constexpr u32 kQuaternionScaleOffset[16][2] = {
    {0x3fb504f3, 0xbf3504f3}, {0x3f3504f3, 0xbeb504f3}, {0x3eb504f3, 0xbf07c3b6},
    {0x3eb504f3, 0xbe3504f3}, {0x3eb504f3, 0x3e3504f3}, {0x3e3504f3, 0xbe3504f3},
    {0x3e3504f3, 0xbdb504f3}, {0x3e3504f3, 0x00000000}, {0xbfb504f3, 0x3f3504f3},
    {0xbf3504f3, 0x3eb504f3}, {0xbeb504f3, 0x3f07c3b6}, {0xbeb504f3, 0x3e3504f3},
    {0xbeb504f3, 0xbe3504f3}, {0xbe3504f3, 0x3e3504f3}, {0xbe3504f3, 0x3db504f3},
    {0xbe3504f3, 0x80000000},
};
constexpr u32 kOneOver32767 = 0x38000100;
constexpr u32 kOneOver127 = 0x3c010204;
constexpr u32 kLastKnotNudge = 0x3727c5ac; // 1e-5f

bool fail(std::string* error, std::string why) {
    if (error) {
        *error = std::move(why);
    }
    return false;
}

bool isIdentity(const Curve& c) {
    return c.format == CurveFormat::DaIdentity ||
           (c.format == CurveFormat::DaK32fC32f && c.storedKnots == 0 && c.storedControls == 0);
}

/// An array member: Granny's i32 count, then a reference.
struct Stored {
    i32 count = 0;
    std::span<const u8> bytes;

    u32 at(i64 i, u32 width) const {
        if (width == 1) {
            return bytes[static_cast<std::size_t>(i)];
        }
        u16 v;
        std::memcpy(&v, bytes.data() + i * 2, 2);
        return v;
    }
    f32 real(i64 i) const {
        f32 v;
        std::memcpy(&v, bytes.data() + i * 4, 4);
        return v;
    }
};

bool readStored(const GrannyFile& file, u64 slot, u32 width, Stored& out) {
    if (!file.within(slot, 12)) {
        return false;
    }
    out.count = file.get<i32>(slot);
    if (out.count < 0) {
        return false;
    }
    if (out.count == 0) {
        return true;
    }
    const u64 data = file.ref(slot + 4);
    const u64 size = static_cast<u64>(out.count) * width;
    if (!file.within(data, size)) {
        return false;
    }
    out.bytes = file.bytes(data, size);
    return true;
}

bool readReals(const GrannyFile& file, u64 at, u32 n, f32* out) {
    if (!file.within(at, u64{n} * 4)) {
        return false;
    }
    std::memcpy(out, file.bytes(at, u64{n} * 4).data(), n * 4u);
    return true;
}

/// The knot decode the 8- and 16-bit formats share: stored / (trunc << 16).
void unpackKnots(Curve& c, const Stored& kc, u32 width, f32 inverseScale) {
    c.knotWidth = static_cast<u8>(width);
    c.storedKnotValues.resize(static_cast<std::size_t>(c.knotCount));
    c.knots.resize(static_cast<std::size_t>(c.knotCount));
    for (i32 i = 0; i < c.knotCount; ++i) {
        const u32 q = kc.at(i, width);
        c.storedKnotValues[i] = static_cast<u16>(q);
        c.knots[i] = static_cast<f32>(q) * inverseScale;
    }
}

f32 truncatedScale(u16 trunc) {
    return fromBits(u32{trunc} << 16);
}

/// D4nK16uC15u / D4nK8uC7u controls: three stored components, the fourth rebuilt.
void unpackQuaternions(Curve& c, const Stored& kc, u16 entries, bool wide) {
    const f32 unit = fromBits(wide ? kOneOver32767 : kOneOver127);
    f32 scales[4], offsets[4];
    const u32 nibbles[4] = {entries & 0xFu, (entries >> 4) & 0xFu, (entries >> 8) & 0xFu,
                            u32{entries} >> 12};
    for (u32 k = 0; k < 4; ++k) {
        scales[k] = fromBits(kQuaternionScaleOffset[nibbles[k]][0]) * unit;
        offsets[k] = fromBits(kQuaternionScaleOffset[nibbles[k]][1]);
    }
    const u32 width = wide ? 2 : 1;
    const u32 top = wide ? 0x8000u : 0x80u;
    const u32 low = top - 1;
    c.controls.resize(static_cast<std::size_t>(c.knotCount) * 4);
    for (i32 i = 0; i < c.knotCount; ++i) {
        const i64 base = c.knotCount + 3 * i64{i};
        const u32 a = kc.at(base, width), b = kc.at(base + 1, width), cc = kc.at(base + 2, width);
        // The two top bits of b and c name the dropped component; a's is its sign.
        const u32 dropped = ((b & top) ? 2u : 0u) | ((cc & top) ? 1u : 0u);
        f32* q = &c.controls[static_cast<std::size_t>(i) * 4];
        const u32 i0 = (dropped + 1) & 3, i1 = (i0 + 1) & 3, i2 = (i1 + 1) & 3;
        const f32 v0 = static_cast<f32>(a & low) * scales[i0] + offsets[i0];
        const f32 v1 = static_cast<f32>(b & low) * scales[i1] + offsets[i1];
        const f32 v2 = static_cast<f32>(cc & low) * scales[i2] + offsets[i2];
        q[i0] = v0;
        q[i1] = v1;
        q[i2] = v2;
        const f32 sum = ((v0 * v0 + 0.0f) + v1 * v1) + v2 * v2;
        f32 w = static_cast<f32>(sqrtOrNaN(static_cast<f64>(1.0f - sum)));
        if (a & top) {
            w = -w;
        }
        q[dropped] = w;
    }
}

/// True normalisation (sub_140E178D0): a float sum of squares, its root in double.
void normalize(f32* v, i32 n) {
    f32 sum = 0.0f;
    for (i32 j = 0; j < n; ++j) {
        sum = sum + v[j] * v[j];
    }
    const f32 inverse = 1.0f / static_cast<f32>(sqrtOrNaN(static_cast<f64>(sum)));
    for (i32 j = 0; j < n; ++j) {
        v[j] = inverse * v[j];
    }
}

/// The specialised dimension-3 samplers' first-order renormalisation.
void normalizeApproximately(f32* v) {
    const f32 sum = ((v[1] * v[1] + v[0] * v[0]) + v[2] * v[2]);
    const f32 scale = (3.0f - sum) * 0.5f;
    v[0] = v[0] * scale;
    v[1] = v[1] * scale;
    v[2] = v[2] * scale;
}

/// sub_140E01D20: flips each quaternion into the hemisphere of the one before.
void keepHemisphere(i32 count, f32* q) {
    f32 px = 0.0f, py = 0.0f, pz = 0.0f, pw = 0.0f;
    for (i32 i = 0; i < count; ++i, q += 4) {
        f32 x = q[0], y = q[1], z = q[2], w = q[3];
        if (((y * py + x * px) + z * pz) + w * pw < 0.0f) {
            x = -x;
            y = -y;
            z = -z;
            w = -w;
        }
        q[0] = px = x;
        q[1] = py = y;
        q[2] = pz = z;
        q[3] = pw = w;
    }
}

/// sub_140E1DAC0, for the curve itself as its own neighbour (a looping control):
/// fills `ti`/`pi` with the 2*degree knots (1 for degree 0) around `knot`, past
/// either end clamped or wrapped by `duration`. Returns true when the window did
/// not fit inside the curve, which is when quaternions get their hemisphere fixed.
bool knotWindow(i32 dim, const Curve& curve, bool wrapBefore, bool wrapAfter, f32 duration,
                i32 knot, f32* ti, f32* pi, const f32*& tiOut, const f32*& piOut) {
    const i32 degree = curve.degree;
    i32 count = curve.knotCount;
    if (count > 0 && wrapAfter) {
        --count; // the last knot repeats the first
    }
    const i32 window = degree ? 2 * degree : 1;
    const i32 start = knot - degree;
    const bool under = start < 0;
    const i32 end = start + window;
    if (!under && end <= count) {
        if (curve.format == CurveFormat::DaK32fC32f) {
            // Read in place; D2R strides the controls by the caller's dimension.
            tiOut = curve.knots.data() + knot;
            piOut = curve.controls.data() + static_cast<std::ptrdiff_t>(knot) * dim;
            return false;
        }
        tiOut = ti + degree;
        piOut = pi + dim * degree;
        extractKnotValues(curve, start, window, ti, pi, nullptr);
        return false;
    }
    tiOut = ti + degree;
    piOut = pi + dim * degree;
    const i32 readFrom = under ? 0 : start;
    const i32 writeAt = under ? -start : 0;
    const i32 got = end <= count ? (under ? end : window) : count - readFrom;
    if (got > 0) {
        extractKnotValues(curve, readFrom, got, ti + writeAt, pi + dim * writeAt, nullptr);
    }
    // D2R indexes this from the buffer's start, not from writeAt, so with a
    // short looping curve it may test a slot the wrap has not filled yet.
    if (end > count && got >= 2 && ti[got - 1] == ti[got - 2]) {
        ti[got - 1] = ti[got - 1] + fromBits(kLastKnotNudge);
    }
    if (under) {
        if (!wrapBefore) {
            for (i32 i = 0; i < writeAt; ++i) {
                ti[i] = ti[writeAt];
                std::memcpy(pi + i * dim, pi + writeAt * dim, sizeof(f32) * dim);
            }
        } else {
            i32 n = curve.knotCount;
            if (n > 1) {
                --n;
            }
            i32 from = n - 1;
            f32 shift = -duration;
            for (i32 i = writeAt - 1; i >= 0; --i) {
                const i32 here = from;
                extractKnotValues(curve, here, 1, ti + i, pi + i * dim, nullptr);
                ti[i] = shift + ti[i];
                if (here - 1 < 0) {
                    shift = shift - duration;
                }
                from = (here - 1 >= 0 ? here : n) - 1;
            }
        }
    }
    if (end > count) {
        const i32 after = writeAt + got;
        const i32 last = after - 1;
        if (!wrapAfter) {
            for (i32 i = after; i < window; ++i) {
                ti[i] = last >= 0 ? ti[last] : 0.0f;
                if (last >= 0) {
                    std::memcpy(pi + i * dim, pi + last * dim, sizeof(f32) * dim);
                }
            }
        } else {
            i32 n = curve.knotCount;
            if (n > 1) {
                --n;
            }
            f32 shift = duration;
            i32 from = 0;
            for (i32 i = after; i < window; ++i) {
                extractKnotValues(curve, from, 1, ti + i, pi + i * dim, nullptr);
                ti[i] = shift + ti[i];
                if (from + 1 >= n) {
                    shift = shift + duration;
                }
                from = from + 1 < n ? from + 1 : 0;
            }
        }
    }
    return true;
}

/// sub_140E1A090 and the samplers it dispatches to. `k` and `p` point at the
/// found knot; the specialised and generic samplers share these expressions.
void sampleBSpline(i32 degree, i32 dim, bool normalized, const f32* k, const f32* p, f32 t,
                   f32* out) {
    switch (degree) {
    case 0:
        for (i32 j = 0; j < dim; ++j) {
            out[j] = p[j];
        }
        // The table's degree-0 entries for dimensions 1-4 and 9 only copy.
        if (normalized && dim != 1 && dim != 2 && dim != 3 && dim != 4 && dim != 9) {
            normalize(out, dim);
        }
        return;
    case 1: {
        const f32 a = (t - k[-1]) / (k[0] - k[-1]);
        const f32 b = 1.0f - a;
        for (i32 j = 0; j < dim; ++j) {
            out[j] = b * p[j - dim] + a * p[j];
        }
        break;
    }
    case 2: {
        const f32 a = (t - k[-2]) / (k[0] - k[-2]);
        const f32 b = (t - k[-1]) / (k[0] - k[-1]);
        const f32 c = ((t - k[-1]) / (k[1] - k[-1])) * b;
        const f32 s = (a + b) - (a * b);
        const f32 w0 = 1.0f - s, w1 = s - c;
        for (i32 j = 0; j < dim; ++j) {
            out[j] = (w0 * p[j - 2 * dim] + w1 * p[j - dim]) + c * p[j];
        }
        break;
    }
    case 3: {
        const f32 a = (t - k[-2]) / (k[0] - k[-2]);
        const f32 b = (t - k[-3]) / (k[0] - k[-3]);
        const f32 c = (t - k[-1]) / (k[0] - k[-1]);
        const f32 d = (t - k[-2]) / (k[1] - k[-2]);
        const f32 e = (t - k[-1]) / (k[1] - k[-1]);
        const f32 f = (t - k[-1]) / (k[2] - k[-1]);
        const f32 ec = e * c;
        const f32 notEc = (1.0f - e) * c;
        const f32 notAc = (1.0f - a) * (1.0f - c);
        const f32 aNotC = (1.0f - c) * a;
        const f32 w0 = (1.0f - b) * notAc;
        const f32 w1 = ((aNotC * (1.0f - d)) + (notAc * b)) + (notEc * (1.0f - d));
        const f32 w2 = ((notEc * d) + (aNotC * d)) + ((1.0f - f) * ec);
        const f32 w3 = ec * f;
        for (i32 j = 0; j < dim; ++j) {
            out[j] = ((w0 * p[j - 3 * dim] + w1 * p[j - 2 * dim]) + w2 * p[j - dim]) + w3 * p[j];
        }
        break;
    }
    default:
        return; // D2R samples nothing past degree 3; decodeCurve refuses those
    }
    if (normalized) {
        if (dim == 3) {
            normalizeApproximately(out);
        } else {
            normalize(out, dim);
        }
    }
}

} // namespace

std::string_view curveFormatName(u32 format) {
    return format < kCurveFormatCount ? kFormatNames[format] : std::string_view("unknown");
}

bool decodeCurve(const GrannyFile& file, u64 slot, Curve& c, std::string* error) {
    c = Curve{};
    const u64 obj = file.ref(slot + 8);
    if (!file.within(obj, 4)) {
        return fail(error, "a curve has no data");
    }
    const u8 format = file.get<u8>(obj);
    if (format >= kCurveFormatCount) {
        return fail(error, "curve format " + std::to_string(format) + " is not one D2R defines");
    }
    c.format = static_cast<CurveFormat>(format);
    c.degree = file.get<u8>(obj + 1);
    const std::string name(kFormatNames[format]);
    if (c.degree > 3) {
        return fail(error, name + " curve of degree " + std::to_string(c.degree) +
                               ": D2R samples up to degree 3");
    }
    auto damaged = [&] { return fail(error, name + " curve data runs out of the file"); };

    Stored kc;
    f32 scales[3] = {}, offsets[3] = {};
    switch (c.format) {
    case CurveFormat::DaKeyframes32f: {
        c.dimension = file.get<i16>(obj + 2);
        if (!readStored(file, obj + 4, 4, kc) || c.dimension <= 0) {
            return damaged();
        }
        c.knotCount = kc.count / c.dimension;
        c.controls.resize(static_cast<std::size_t>(kc.count));
        for (i32 i = 0; i < kc.count; ++i) {
            c.controls[i] = kc.real(i);
        }
        return true;
    }
    case CurveFormat::DaK32fC32f: {
        Stored knots, controls;
        if (!readStored(file, obj + 4, 4, knots) || !readStored(file, obj + 16, 4, controls)) {
            return damaged();
        }
        c.storedKnots = knots.count;
        c.storedControls = controls.count;
        c.knotCount = knots.count;
        if (knots.count == 0) {
            if (controls.count != 0) {
                return fail(error, name + " curve has controls but no knots");
            }
            return true; // identity
        }
        c.dimension = controls.count / knots.count;
        c.knots.resize(static_cast<std::size_t>(knots.count));
        for (i32 i = 0; i < knots.count; ++i) {
            c.knots[i] = knots.real(i);
        }
        c.controls.resize(static_cast<std::size_t>(c.knotCount) * c.dimension);
        for (std::size_t i = 0; i < c.controls.size(); ++i) {
            c.controls[i] = controls.real(static_cast<i64>(i));
        }
        break;
    }
    case CurveFormat::DaIdentity:
        c.dimension = file.get<i16>(obj + 2);
        return true;
    case CurveFormat::DaConstant32f: {
        if (!readStored(file, obj + 4, 4, kc)) {
            return damaged();
        }
        c.dimension = kc.count;
        c.knotCount = 1;
        c.knots = {0.0f};
        c.controls.resize(static_cast<std::size_t>(kc.count));
        for (i32 i = 0; i < kc.count; ++i) {
            c.controls[i] = kc.real(i);
        }
        return true;
    }
    case CurveFormat::D3Constant32f:
    case CurveFormat::D4Constant32f: {
        c.dimension = c.format == CurveFormat::D3Constant32f ? 3 : 4;
        c.knotCount = 1;
        c.knots = {0.0f};
        c.controls.resize(static_cast<std::size_t>(c.dimension));
        if (!readReals(file, obj + 4, static_cast<u32>(c.dimension), c.controls.data())) {
            return damaged();
        }
        return true;
    }
    case CurveFormat::DaK16uC16u:
    case CurveFormat::DaK8uC8u: {
        const u32 width = c.format == CurveFormat::DaK16uC16u ? 2 : 1;
        Stored scaleOffsets;
        if (!file.within(obj, 28) || !readStored(file, obj + 4, 4, scaleOffsets) ||
            !readStored(file, obj + 16, width, kc)) {
            return damaged();
        }
        const u16 trunc = file.get<u16>(obj + 2);
        c.dimension = scaleOffsets.count / 2;
        c.knotCount = kc.count / (c.dimension + 1);
        c.timeScale = truncatedScale(trunc);
        unpackKnots(c, kc, width, 1.0f / truncatedScale(trunc));
        c.controls.resize(static_cast<std::size_t>(c.knotCount) * c.dimension);
        for (i32 i = 0; i < c.knotCount; ++i) {
            for (i32 j = 0; j < c.dimension; ++j) {
                const u32 q = kc.at(c.knotCount + i64{i} * c.dimension + j, width);
                c.controls[static_cast<std::size_t>(i) * c.dimension + j] =
                    static_cast<f32>(q) * scaleOffsets.real(j) + scaleOffsets.real(c.dimension + j);
            }
        }
        break;
    }
    case CurveFormat::D4nK16uC15u:
    case CurveFormat::D4nK8uC7u: {
        const bool wide = c.format == CurveFormat::D4nK16uC15u;
        const u32 width = wide ? 2 : 1;
        if (!file.within(obj, 20) || !readStored(file, obj + 8, width, kc)) {
            return damaged();
        }
        const u16 entries = file.get<u16>(obj + 2);
        const f32 oneOverKnotScale = file.get<f32>(obj + 4);
        c.dimension = 4;
        c.knotCount = kc.count >> 2;
        c.timeScale = oneOverKnotScale;
        unpackKnots(c, kc, width, 1.0f / oneOverKnotScale);
        unpackQuaternions(c, kc, entries, wide);
        break;
    }
    case CurveFormat::D3K16uC16u:
    case CurveFormat::D3K8uC8u:
    case CurveFormat::D9I3K16uC16u:
    case CurveFormat::D9I3K8uC8u:
    case CurveFormat::D3I1K32fC32f:
    case CurveFormat::D3I1K16uC16u:
    case CurveFormat::D3I1K8uC8u: {
        const bool real = c.format == CurveFormat::D3I1K32fC32f;
        const bool wide = c.format == CurveFormat::D3K16uC16u ||
                          c.format == CurveFormat::D9I3K16uC16u ||
                          c.format == CurveFormat::D3I1K16uC16u;
        const u32 width = real ? 4 : wide ? 2 : 1;
        if (!file.within(obj, 40) || !readReals(file, obj + 4, 3, scales) ||
            !readReals(file, obj + 16, 3, offsets) || !readStored(file, obj + 28, width, kc)) {
            return damaged();
        }
        const u16 trunc = file.get<u16>(obj + 2);
        const bool d9 =
            c.format == CurveFormat::D9I3K16uC16u || c.format == CurveFormat::D9I3K8uC8u;
        const bool oneComponent = c.format == CurveFormat::D3I1K32fC32f ||
                                  c.format == CurveFormat::D3I1K16uC16u ||
                                  c.format == CurveFormat::D3I1K8uC8u;
        c.dimension = d9 ? 9 : 3;
        c.knotCount = oneComponent ? kc.count / 2 : d9 ? kc.count / 4 : kc.count >> 2;
        if (real) {
            c.knots.resize(static_cast<std::size_t>(c.knotCount));
            for (i32 i = 0; i < c.knotCount; ++i) {
                c.knots[i] = kc.real(i);
            }
        } else {
            c.timeScale = truncatedScale(trunc);
            unpackKnots(c, kc, width, 1.0f / truncatedScale(trunc));
        }
        c.controls.assign(static_cast<std::size_t>(c.knotCount) * c.dimension, 0.0f);
        for (i32 i = 0; i < c.knotCount; ++i) {
            f32* out = &c.controls[static_cast<std::size_t>(i) * c.dimension];
            if (oneComponent) {
                const i64 at = c.knotCount + i64{i};
                const f32 v = real ? kc.real(at) : static_cast<f32>(kc.at(at, width));
                for (u32 j = 0; j < 3; ++j) {
                    out[j] = scales[j] * v + offsets[j];
                }
            } else {
                for (u32 j = 0; j < 3; ++j) {
                    const u32 q = kc.at(c.knotCount + 3 * i64{i} + j, width);
                    out[d9 ? 4 * j : j] = static_cast<f32>(q) * scales[j] + offsets[j];
                }
            }
        }
        break;
    }
    case CurveFormat::D9I1K16uC16u:
    case CurveFormat::D9I1K8uC8u: {
        const u32 width = c.format == CurveFormat::D9I1K16uC16u ? 2 : 1;
        if (!file.within(obj, 24) || !readStored(file, obj + 12, width, kc)) {
            return damaged();
        }
        const u16 trunc = file.get<u16>(obj + 2);
        const f32 scale = file.get<f32>(obj + 4), offset = file.get<f32>(obj + 8);
        c.dimension = 9;
        c.knotCount = kc.count / 2;
        c.timeScale = truncatedScale(trunc);
        unpackKnots(c, kc, width, 1.0f / truncatedScale(trunc));
        c.controls.assign(static_cast<std::size_t>(c.knotCount) * 9, 0.0f);
        for (i32 i = 0; i < c.knotCount; ++i) {
            const f32 v = static_cast<f32>(kc.at(c.knotCount + i64{i}, width)) * scale + offset;
            f32* out = &c.controls[static_cast<std::size_t>(i) * 9];
            out[0] = out[4] = out[8] = v;
        }
        break;
    }
    }
    const i32 window = c.degree ? 2 * c.degree : 1;
    if (c.dimension <= 0 || window * c.dimension > kWindowFloats) {
        return fail(error, name + " curve of dimension " + std::to_string(c.dimension) +
                               " does not fit D2R's sampling buffers");
    }
    return true;
}

i32 findKnot(const Curve& c, f32 t) {
    switch (c.format) {
    case CurveFormat::DaKeyframes32f:
    case CurveFormat::DaIdentity:
    case CurveFormat::DaConstant32f:
    case CurveFormat::D3Constant32f:
    case CurveFormat::D4Constant32f:
        return 0;
    default:
        break;
    }
    const i64 count = c.knotCount;
    i64 lo = 0, n = count;
    if (c.format == CurveFormat::DaK32fC32f || c.format == CurveFormat::D3I1K32fC32f) {
        // |t| against the knots' bit patterns, as unsigned integers.
        const u32 key = toBits(t) & 0x7FFFFFFFu;
        while (n > 0) {
            const i64 half = n >> 1;
            if (key < toBits(c.knots[static_cast<std::size_t>(lo + half)])) {
                n = half;
            } else {
                lo += half + 1;
                n -= half + 1;
            }
        }
    } else {
        const f32 scaled = c.timeScale * t;
        u32 q = static_cast<u32>(truncateToInt(scaled));
        if (scaled < 0.0f) {
            q -= 1;
        }
        const u16 key = c.knotWidth == 2 ? static_cast<u16>(q) : static_cast<u16>(q & 0xFFu);
        while (n > 0) {
            const i64 half = n >> 1;
            if (key < c.storedKnotValues[static_cast<std::size_t>(lo + half)]) {
                n = half;
            } else {
                lo += half + 1;
                n -= half + 1;
            }
        }
    }
    return static_cast<i32>(lo == count ? count - 1 : lo);
}

void extractKnotValues(const Curve& c, i32 first, i32 count, f32* knots, f32* controls,
                       const f32* identity) {
    const i32 dim = c.dimension;
    switch (c.format) {
    case CurveFormat::DaKeyframes32f: // writes no knots
        for (i32 k = 0; controls && k < count; ++k) {
            const i64 i = i64{first} + k;
            for (i32 j = 0; j < dim; ++j) {
                controls[k * dim + j] = i >= 0 && i < c.knotCount
                                            ? c.controls[static_cast<std::size_t>(i * dim + j)]
                                            : 0.0f;
            }
        }
        return;
    case CurveFormat::DaIdentity:
        if (count == 1 && knots) {
            knots[0] = 0.0f;
        }
        for (i32 j = 0; controls && j < dim; ++j) {
            controls[j] = identity ? identity[j] : 0.0f;
        }
        return;
    case CurveFormat::DaConstant32f:
    case CurveFormat::D3Constant32f:
    case CurveFormat::D4Constant32f:
        if (knots) {
            knots[0] = 0.0f;
        }
        if (controls && !c.controls.empty()) {
            std::memcpy(controls, c.controls.data(), c.controls.size() * sizeof(f32));
        }
        return;
    default:
        break;
    }
    for (i32 k = 0; k < count; ++k) {
        const i64 i = i64{first} + k;
        const bool inside = i >= 0 && i < c.knotCount;
        if (knots) {
            knots[k] = inside ? c.knots[static_cast<std::size_t>(i)] : 0.0f;
        }
        for (i32 j = 0; controls && j < dim; ++j) {
            controls[k * dim + j] =
                inside ? c.controls[static_cast<std::size_t>(i * dim + j)] : 0.0f;
        }
    }
}

SampleParams sampleParams(f32 duration, f32 timeStep, f32 seconds, bool looping) {
    SampleParams p;
    p.duration = duration;
    // sub_140DFED50: clamp to [0, duration]; a NaN clock samples the start.
    p.time = seconds > 0.0f ? (duration < seconds ? duration : seconds) : 0.0f;
    p.frameIndex = p.time == duration ? truncateToInt(duration / timeStep + 0.5f)
                                      : truncateToInt(p.time / timeStep);
    p.underflowLoop = looping;
    p.overflowLoop = looping;
    return p;
}

void evaluateCurve(const SampleParams& p, i32 dim, const Curve& c, f32* result, const f32* identity,
                   bool normalized) {
    const bool k32 = c.format == CurveFormat::DaK32fC32f;
    if (isIdentity(c)) {
        for (i32 j = 0; j < dim; ++j) {
            result[j] = identity ? identity[j] : 0.0f;
        }
        return;
    }
    f32 knot = 0.0f;
    if (c.format == CurveFormat::DaConstant32f || c.format == CurveFormat::D3Constant32f ||
        c.format == CurveFormat::D4Constant32f || (k32 && c.storedKnots == 1)) {
        extractKnotValues(c, 0, 1, &knot, result, identity);
        return;
    }
    if (c.format == CurveFormat::DaKeyframes32f ||
        (k32 && c.storedKnots == 0 && c.storedControls > 0)) {
        extractKnotValues(c, p.frameIndex, 1, &knot, result, identity);
        return;
    }
    // D2R's buffers are uninitialised stack. The window reads one slot before
    // writing it (the repeated-last-knot test); there it holds an earlier call's
    // floats, which in practice differ from the knot. NaN never compares equal.
    std::array<f32, kWindowKnots> ti;
    std::array<f32, kWindowFloats> pi;
    ti.fill(std::numeric_limits<f32>::quiet_NaN());
    pi.fill(std::numeric_limits<f32>::quiet_NaN());
    const f32* tiAt = ti.data();
    const f32* piAt = pi.data();
    const i32 at = findKnot(c, p.time);
    if (knotWindow(dim, c, p.underflowLoop, p.overflowLoop, p.duration, at, ti.data(), pi.data(),
                   tiAt, piAt) &&
        normalized && dim == 4) {
        keepHemisphere(c.degree + 1, pi.data());
    }
    sampleBSpline(c.degree, dim, normalized, tiAt, piAt, p.time, result);
}

ChannelMode channelMode(const Curve& c) {
    if (isIdentity(c)) {
        return ChannelMode::Identity;
    }
    const bool k32 = c.format == CurveFormat::DaK32fC32f;
    if (c.format == CurveFormat::DaConstant32f || c.format == CurveFormat::D3Constant32f ||
        c.format == CurveFormat::D4Constant32f || (k32 && c.storedKnots == 1)) {
        return ChannelMode::Constant;
    }
    if (c.format == CurveFormat::DaKeyframes32f ||
        (k32 && c.storedKnots == 0 && c.storedControls > 0)) {
        return ChannelMode::Keyframed;
    }
    return ChannelMode::General;
}

bool decodeTrack(const GrannyFile& file, u64 track, TrackCurves& out, std::string* error) {
    struct Channel {
        u64 offset;
        Curve* curve;
        ChannelMode* mode;
        i32 dimension;
        const char* name;
    };
    const Channel channels[] = {
        {L::transform_track::Position, &out.position, &out.positionMode, 3, "position"},
        {L::transform_track::Orientation, &out.orientation, &out.orientationMode, 4, "orientation"},
        {L::transform_track::ScaleShear, &out.scaleShear, &out.scaleShearMode, 9, "scale/shear"},
    };
    for (const Channel& ch : channels) {
        std::string why;
        if (!decodeCurve(file, track + ch.offset, *ch.curve, &why)) {
            return fail(error, std::string(ch.name) + ": " + why);
        }
        *ch.mode = channelMode(*ch.curve);
        if (*ch.mode != ChannelMode::Identity && ch.curve->dimension != ch.dimension) {
            return fail(error, std::string(ch.name) + " curve has dimension " +
                                   std::to_string(ch.curve->dimension));
        }
    }

    // sub_140E1C2D0: what a constant channel holds (and what binding keeps for LOD).
    BoneTransform& k = out.constant;
    k = BoneTransform{};
    f32 knot = 0.0f;
    if (out.positionMode != ChannelMode::Identity) {
        k.flags |= BoneTransform::HasPosition;
        extractKnotValues(out.position, 0, 1, &knot, k.position.data.data(), nullptr);
    }
    if (out.orientationMode != ChannelMode::Identity) {
        k.flags |= BoneTransform::HasOrientation;
        extractKnotValues(out.orientation, 0, 1, &knot, k.orientation.data.data(), nullptr);
        normalize(k.orientation.data.data(), 4);
    }
    if (out.scaleShearMode != ChannelMode::Identity) {
        k.flags |= BoneTransform::HasScaleShear;
        extractKnotValues(out.scaleShear, 0, 1, &knot, k.scaleShear.data(), nullptr);
    }
    return true;
}

void sampleTrack(const SampleParams& p, const TrackCurves& track, BoneTransform& out) {
    static constexpr f32 kZero[3] = {0.0f, 0.0f, 0.0f};
    static constexpr f32 kIdentityOrientation[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    static constexpr f32 kIdentityScaleShear[9] = {1.0f, 0.0f, 0.0f, 0.0f, 1.0f,
                                                   0.0f, 0.0f, 0.0f, 1.0f};
    out = BoneTransform{};
    f32 knot = 0.0f;
    // A keyframed channel blends frame frameIndex toward the next by the time's fraction of a
    // frame.
    auto frameBlend = [&](const Curve& c, i32 dim, i32 nextFrame, f32* result,
                          const f32* identity) {
        const f32 step = p.duration / static_cast<f32>(c.knotCount - 1);
        f32 a[4], b[4];
        extractKnotValues(c, p.frameIndex, 1, &knot, a, identity);
        extractKnotValues(c, nextFrame, 1, &knot, b, identity);
        const f32 alpha = (p.time - static_cast<f32>(truncateToInt(p.time / step)) * step) / step;
        for (i32 j = 0; j < dim; ++j) {
            result[j] = (b[j] - a[j]) * alpha + a[j];
        }
    };

    f32* position = out.position.data.data();
    switch (track.positionMode) {
    case ChannelMode::Identity:
        break;
    case ChannelMode::Constant:
        out.flags |= BoneTransform::HasPosition;
        out.position = track.constant.position;
        break;
    case ChannelMode::Keyframed:
        out.flags |= BoneTransform::HasPosition;
        frameBlend(track.position, 3,
                   p.frameIndex + 1 == track.position.knotCount ? 0 : p.frameIndex + 1, position,
                   kZero);
        break;
    case ChannelMode::General:
        out.flags |= BoneTransform::HasPosition;
        evaluateCurve(p, 3, track.position, position, kZero, false);
        break;
    }

    f32* orientation = out.orientation.data.data();
    switch (track.orientationMode) {
    case ChannelMode::Identity:
        break;
    case ChannelMode::Constant:
        out.flags |= BoneTransform::HasOrientation;
        out.orientation = track.constant.orientation;
        break;
    case ChannelMode::Keyframed:
        out.flags |= BoneTransform::HasOrientation;
        // D2R tests frameIndex - 1 here where the position tests frameIndex + 1.
        frameBlend(track.orientation, 4,
                   p.frameIndex - 1 == track.orientation.knotCount ? 0 : p.frameIndex + 1,
                   orientation, kIdentityOrientation);
        normalize(orientation, 4);
        break;
    case ChannelMode::General:
        out.flags |= BoneTransform::HasOrientation;
        evaluateCurve(p, 4, track.orientation, orientation, kIdentityOrientation, true);
        break;
    }

    switch (track.scaleShearMode) {
    case ChannelMode::Identity:
        break;
    case ChannelMode::Constant:
        out.flags |= BoneTransform::HasScaleShear;
        out.scaleShear = track.constant.scaleShear;
        break;
    case ChannelMode::Keyframed:
        out.flags |= BoneTransform::HasScaleShear;
        extractKnotValues(track.scaleShear, p.frameIndex, 1, &knot, out.scaleShear.data(),
                          kIdentityScaleShear);
        break;
    case ChannelMode::General:
        out.flags |= BoneTransform::HasScaleShear;
        evaluateCurve(p, 9, track.scaleShear, out.scaleShear.data(), kIdentityScaleShear, false);
        break;
    }
}

} // namespace whiteout::models::d2r::detail
