#include "decode.h"

#include "operations.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace gcn {
namespace {

struct Named {
    Format format;
    uint16_t number;
    const char *name;
};

#define GCN_ROW(number, name) {kFormat, number, #name},
template <Format kFormat> struct Rows;
#define GCN_TABLE(which, LIST)                                                                                                                       \
    template <> struct Rows<Format::which> {                                                                                                         \
        static constexpr Format kFormat = Format::which;                                                                                             \
        static constexpr Named rows[] = {LIST(GCN_ROW)};                                                                                             \
    };
GCN_TABLE(kSop2, GCN_SOP2)
GCN_TABLE(kSopk, GCN_SOPK)
GCN_TABLE(kSop1, GCN_SOP1)
GCN_TABLE(kSopc, GCN_SOPC)
GCN_TABLE(kSopp, GCN_SOPP)
GCN_TABLE(kSmrd, GCN_SMRD)
GCN_TABLE(kVop2, GCN_VOP2)
GCN_TABLE(kVop1, GCN_VOP1)
GCN_TABLE(kVop3, GCN_VOP3)
GCN_TABLE(kVintrp, GCN_VINTRP)
GCN_TABLE(kDs, GCN_DS)
GCN_TABLE(kMubuf, GCN_MUBUF)
GCN_TABLE(kMtbuf, GCN_MTBUF)
GCN_TABLE(kMimg, GCN_MIMG)
#undef GCN_TABLE
#undef GCN_ROW

template <Format kFormat> const char *Find(uint16_t number) {
    for (const Named &row : Rows<kFormat>::rows)
        if (row.number == number) return row.name;
    return nullptr;
}

const char *FindName(const Instruction &i) {
    switch (i.format) {
    case Format::kSop2: return Find<Format::kSop2>(i.operation);
    case Format::kSopk: return Find<Format::kSopk>(i.operation);
    case Format::kSop1: return Find<Format::kSop1>(i.operation);
    case Format::kSopc: return Find<Format::kSopc>(i.operation);
    case Format::kSopp: return Find<Format::kSopp>(i.operation);
    case Format::kSmrd: return Find<Format::kSmrd>(i.operation);
    case Format::kVop2: return Find<Format::kVop2>(i.operation);
    case Format::kVop1: return Find<Format::kVop1>(i.operation);
    case Format::kVop3: return Find<Format::kVop3>(i.operation);
    case Format::kVintrp: return Find<Format::kVintrp>(i.operation);
    case Format::kDs: return Find<Format::kDs>(i.operation);
    case Format::kMubuf: return Find<Format::kMubuf>(i.operation);
    case Format::kMtbuf: return Find<Format::kMtbuf>(i.operation);
    case Format::kMimg: return Find<Format::kMimg>(i.operation);
    default: return nullptr;
    }
}

bool GoodComparison(uint32_t n) {
    const uint32_t kind = n & 0xE0, low = n & 0x0F;
    if (kind < 0x80) return true;
    if (kind == 0x80 || kind == 0xA0) return low <= 8;
    return low < 8;
}

// `code` has 9 bits; `literal` is the word after the instruction, and *uses_literal says if it is one.
bool Source(uint32_t code, uint32_t literal, Operand *o, bool *uses_literal) {
    *o = {};
    static constexpr float kFloats[] = {0.5f, -0.5f, 1.f, -1.f, 2.f, -2.f, 4.f, -4.f};
    const auto constant = [o](uint32_t value) { o->kind = Operand::kConstant, o->value = value; };
    if (code >= 256) o->kind = Operand::kVector, o->index = uint8_t(code - 256);
    else if (code < 104 || code == kVccLo || code == kVccHi || code == kM0 || code == kExecLo || code == kExecHi) o->kind = Operand::kScalar, o->index = uint8_t(code);
    else if (code >= 128 && code <= 192) constant(code - 128);
    else if (code >= 193 && code <= 208) constant(uint32_t(192 - int32_t(code)));
    else if (code >= 240 && code <= 247) {
        uint32_t bits;
        memcpy(&bits, &kFloats[code - 240], 4);
        constant(bits);
    } else if (code == 251) o->kind = Operand::kVccZero;
    else if (code == 252) o->kind = Operand::kExecZero;
    else if (code == 253) o->kind = Operand::kScc;
    else if (code == 254) o->kind = Operand::kLdsDirect;
    else if (code == 255) constant(literal), o->literal = true, *uses_literal = true;
    else return false;
    return true;
}

Operand Scalar(uint32_t index) {
    Operand o;
    o.kind = Operand::kScalar, o.index = uint8_t(index);
    return o;
}
Operand Vector(uint32_t index) {
    Operand o;
    o.kind = Operand::kVector, o.index = uint8_t(index);
    return o;
}

// Whether the short form writes a scalar register instead of a vector one.
bool ToScalar(const Instruction &i) {
    return (i.format == Format::kVop1 && i.operation == op::v_readfirstlane_b32) || (i.format == Format::kVop2 && i.operation == op::v_readlane_b32);
}
bool Carries(const Instruction &i) { return i.format == Format::kVop2 && i.operation >= op::v_add_i32 && i.operation <= op::v_subbrev_u32; }
bool TakesCarry(const Instruction &i) {
    return i.format == Format::kVop2 && (i.operation == op::v_cndmask_b32 || (i.operation >= op::v_addc_u32 && i.operation <= op::v_subbrev_u32));
}

bool DecodeLong(uint32_t w, uint32_t w1, Instruction *i) {
    const uint32_t number = w >> 17 & 0x1FF;
    i->words = 2, i->wide = true;
    if (number < 0x100) i->format = Format::kVopc, i->operation = uint16_t(number);
    else if (number < 0x140) i->format = Format::kVop2, i->operation = uint16_t(number - 0x100);
    else if (number >= 0x180) i->format = Format::kVop1, i->operation = uint16_t(number - 0x180);
    else i->format = Format::kVop3, i->operation = uint16_t(number);
    bool literal = false;
    for (int n = 0; n < 3; n++)
        if (!Source(w1 >> (n * 9) & 0x1FF, 0, &i->from[n], &literal)) return false;
    if (literal) return false;
    const bool scalar_form = Carries(*i) || (i->format == Format::kVop3 && (i->operation == op::v_div_scale_f32 || i->operation == op::v_div_scale_f64 ||
                                                                           i->operation == op::v_mad_u64_u32 || i->operation == op::v_mad_i64_i32));
    if (scalar_form) i->to_scalar = Scalar(w >> 8 & 127);
    else {
        for (int n = 0; n < 3; n++) i->from[n].absolute = w >> (8 + n) & 1;
        i->clamp = w >> 11 & 1;
    }
    for (int n = 0; n < 3; n++) i->from[n].negative = w1 >> (29 + n) & 1;
    i->scale = w1 >> 27 & 3;
    if (i->format == Format::kVopc) i->to_scalar = Scalar(w & 0xFF);
    else i->to = ToScalar(*i) ? Scalar(w & 0xFF) : Vector(w & 0xFF);
    // Unused ones are 0, which would read as s0.
    const bool two = i->format == Format::kVop3 && ((i->operation >= op::v_mul_lo_u32 && i->operation <= op::v_mul_hi_i32) ||
                                                    (i->operation >= op::v_lshl_b64 && i->operation <= op::v_ashr_i64)); // the third says nothing
    const int count = i->format == Format::kVop1 ? 1 : two ? 2 : i->format == Format::kVop3 ? 3 : TakesCarry(*i) ? 3 : 2;
    for (int n = count; n < 3; n++) i->from[n] = {};
    return true;
}

} // namespace

bool Decode(const uint32_t *words, uint32_t available, uint32_t at, Instruction *out) {
    if (at >= available) return false;
    Instruction &i = *out = {};
    const uint32_t w = words[at], w1 = at + 1 < available ? words[at + 1] : 0;
    i.at = at;
    bool literal = false, good = true;
    const auto source = [&](int n, uint32_t code) { good &= Source(code, w1, &i.from[n], &literal); };

    if (!(w >> 31)) {
        const uint32_t number = w >> 25;
        if (number == 0x3F) {
            i.format = Format::kVop1, i.operation = w >> 9 & 0xFF;
            source(0, w & 0x1FF);
            i.to = ToScalar(i) ? Scalar(w >> 17 & 0xFF) : Vector(w >> 17 & 0xFF);
        } else if (number == 0x3E) {
            i.format = Format::kVopc, i.operation = w >> 17 & 0xFF;
            source(0, w & 0x1FF);
            i.from[1] = Vector(w >> 9 & 0xFF);
            i.to_scalar = Scalar(kVccLo);
        } else {
            i.format = Format::kVop2, i.operation = uint16_t(number);
            source(0, w & 0x1FF);
            // The lane is a scalar or a constant.
            if (number == op::v_readlane_b32 || number == op::v_writelane_b32) source(1, w >> 9 & 0xFF);
            else i.from[1] = Vector(w >> 9 & 0xFF);
            i.to = ToScalar(i) ? Scalar(w >> 17 & 0xFF) : Vector(w >> 17 & 0xFF);
            if (Carries(i)) i.to_scalar = Scalar(kVccLo);
            if (TakesCarry(i)) i.from[2] = Scalar(kVccLo);
            if (number == op::v_madmk_f32 || number == op::v_madak_f32) {
                Operand constant;
                constant.kind = Operand::kConstant, constant.value = w1, constant.literal = literal = true;
                // As MAD: from[0] * from[1] + from[2].
                if (number == op::v_madmk_f32) i.from[2] = i.from[1], i.from[1] = constant;
                else i.from[2] = constant;
            }
        }
    } else if (w >> 30 == 2) {
        const uint32_t top = w >> 23;
        if (top == 0x17F) {
            i.format = Format::kSopp, i.operation = w >> 16 & 0x7F, i.offset = int16_t(w & 0xFFFF);
        } else if (top == 0x17E) {
            i.format = Format::kSopc, i.operation = w >> 16 & 0x7F;
            source(0, w & 0xFF), source(1, w >> 8 & 0xFF);
        } else if (top == 0x17D) {
            i.format = Format::kSop1, i.operation = w >> 8 & 0xFF;
            source(0, w & 0xFF);
            i.to = Scalar(w >> 16 & 0x7F);
        } else if (w >> 28 == 0xB) {
            i.format = Format::kSopk, i.operation = w >> 23 & 0x1F, i.offset = int16_t(w & 0xFFFF);
            i.to = Scalar(w >> 16 & 0x7F);
            if (i.operation == op::s_setreg_imm32_b32) literal = true;
        } else {
            i.format = Format::kSop2, i.operation = w >> 23 & 0x7F;
            source(0, w & 0xFF), source(1, w >> 8 & 0xFF);
            i.to = Scalar(w >> 16 & 0x7F);
        }
    } else {
        switch (w >> 26) {
        case 0x30:
        case 0x31:
            i.format = Format::kSmrd, i.operation = w >> 22 & 0x1F;
            i.to = Scalar(w >> 15 & 0x7F), i.resource = uint8_t((w >> 9 & 0x3F) * 2);
            i.offset_is_constant = w >> 8 & 1;
            if (i.offset_is_constant) i.offset = w & 0xFF;
            else if ((w & 0xFF) == 0xFF) i.offset_is_constant = literal = true, i.offset = int32_t(w1); // in words too; only a register counts bytes
            else source(1, w & 0xFF);
            break;
        case 0x32:
            i.format = Format::kVintrp, i.operation = w >> 16 & 3;
            i.to = Vector(w >> 18 & 0xFF), i.from[0] = Vector(w & 0xFF);
            i.channel = w >> 8 & 3, i.attribute = w >> 10 & 0x3F;
            break;
        case 0x34:
            if (at + 1 >= available || !DecodeLong(w, w1, &i)) return false;
            break;
        case 0x36:
            i.format = Format::kDs, i.words = 2, i.operation = w >> 18 & 0xFF, i.shared = w >> 17 & 1;
            i.offset = w & 0xFF, i.offset2 = w >> 8 & 0xFF;
            i.address = uint8_t(w1), i.data = uint8_t(w1 >> 8), i.data2 = uint8_t(w1 >> 16), i.to = Vector(w1 >> 24);
            break;
        case 0x38:
            i.format = Format::kMubuf, i.words = 2, i.operation = w >> 18 & 0x7F;
            i.offset = w & 0xFFF, i.offset_enable = w >> 12 & 1, i.index_enable = w >> 13 & 1, i.returns = w >> 14 & 1;
            i.address64 = w >> 15 & 1, i.lds = w >> 16 & 1;
            i.address = uint8_t(w1), i.data = uint8_t(w1 >> 8), i.resource = uint8_t((w1 >> 16 & 31) * 4), i.tfe = w1 >> 23 & 1;
            source(0, w1 >> 24);
            break;
        case 0x3A:
            i.format = Format::kMtbuf, i.words = 2, i.operation = w >> 16 & 7;
            i.offset = w & 0xFFF, i.offset_enable = w >> 12 & 1, i.index_enable = w >> 13 & 1, i.returns = w >> 14 & 1, i.address64 = w >> 15 & 1;
            i.data_format = w >> 19 & 15, i.number_format = w >> 23 & 7;
            i.address = uint8_t(w1), i.data = uint8_t(w1 >> 8), i.resource = uint8_t((w1 >> 16 & 31) * 4), i.tfe = w1 >> 23 & 1;
            source(0, w1 >> 24);
            break;
        case 0x3C:
            i.format = Format::kMimg, i.words = 2, i.operation = w >> 18 & 0x7F;
            i.mask = w >> 8 & 15, i.unnormalized = w >> 12 & 1, i.returns = w >> 13 & 1, i.array = w >> 14 & 1, i.half_descriptor = w >> 15 & 1, i.tfe = w >> 16 & 1;
            i.address = uint8_t(w1), i.data = uint8_t(w1 >> 8), i.resource = uint8_t((w1 >> 16 & 31) * 4), i.sampler = uint8_t((w1 >> 21 & 31) * 4);
            break;
        case 0x3E:
            i.format = Format::kExp, i.words = 2;
            i.mask = w & 15, i.target = w >> 4 & 0x3F, i.compressed = w >> 10 & 1, i.done = w >> 11 & 1, i.valid_mask = w >> 12 & 1;
            i.data = uint8_t(w1); // the four are at w1's bytes
            i.address = uint8_t(w1 >> 8), i.resource = uint8_t(w1 >> 16), i.sampler = uint8_t(w1 >> 24);
            break;
        default: return false;
        }
    }
    if (literal) i.words = 2;
    if (!good || at + i.words > available) return false;
    if (i.format == Format::kVopc) return GoodComparison(i.operation);
    return i.format == Format::kExp || FindName(i);
}

bool DecodeProgram(const uint32_t *words, uint32_t available, std::vector<Instruction> *out, uint32_t *bad) {
    out->clear();
    uint32_t furthest = 0;
    for (uint32_t at = 0;;) {
        Instruction i;
        if (!Decode(words, available, at, &i)) return *bad = at, false;
        out->push_back(i);
        at = i.next();
        if (i.format == Format::kSopp) {
            const bool jumps = i.operation == op::s_branch || (i.operation >= op::s_cbranch_scc0 && i.operation <= op::s_cbranch_execnz);
            if (jumps) furthest = std::max(furthest, uint32_t(int32_t(at) + i.offset));
            if (i.operation == op::s_endpgm && at > furthest) return true;
        }
        if (i.format == Format::kSop1 && i.operation == op::s_setpc_b64 && at > furthest) return true;
    }
}

std::string Name(const Instruction &i) {
    if (i.format == Format::kExp) return "exp";
    if (i.format == Format::kVopc) {
        static const char *const kFloat[] = {"f", "lt", "eq", "le", "gt", "lg", "ge", "o", "u", "nge", "nlg", "ngt", "nle", "neq", "nlt", "tru"};
        static const char *const kWhole[] = {"f", "lt", "eq", "le", "gt", "ne", "ge", "t"};
        static const char *const kKind[] = {"f32", "f64", "f32", "f64", "i32", "i64", "u32", "u64"};
        const uint32_t kind = i.operation >> 5;
        const bool whole = kind >= 4;
        const std::string first = std::string(kind == 2 || kind == 3 ? "v_cmps" : "v_cmp") + (i.operation & 0x10 ? "x_" : "_");
        if (whole && (i.operation & 8)) return first + "class_" + (kind == 4 ? "f32" : "f64");
        return first + (whole ? kWhole[i.operation & 7] : kFloat[i.operation & 15]) + "_" + kKind[kind];
    }
    if (const char *name = FindName(i)) return name;
    char text[32];
    snprintf(text, sizeof text, "unknown_%u_%x", unsigned(i.format), i.operation);
    return text;
}

static std::string Text(const Operand &o) {
    char text[32] = "";
    float f;
    switch (o.kind) {
    case Operand::kNone: return "";
    case Operand::kScalar:
        if (o.index == kVccLo) snprintf(text, sizeof text, "vcc");
        else if (o.index == kVccHi) snprintf(text, sizeof text, "vcc_hi");
        else if (o.index == kExecLo) snprintf(text, sizeof text, "exec");
        else if (o.index == kExecHi) snprintf(text, sizeof text, "exec_hi");
        else if (o.index == kM0) snprintf(text, sizeof text, "m0");
        else snprintf(text, sizeof text, "s%u", o.index);
        break;
    case Operand::kVector: snprintf(text, sizeof text, "v%u", o.index); break;
    case Operand::kConstant:
        memcpy(&f, &o.value, 4);
        if (int32_t(o.value) >= -16 && int32_t(o.value) <= 1024) snprintf(text, sizeof text, "%d", int32_t(o.value));
        else snprintf(text, sizeof text, "0x%x(%g)", o.value, double(f));
        break;
    case Operand::kVccZero: return "vccz";
    case Operand::kExecZero: return "execz";
    case Operand::kScc: return "scc";
    case Operand::kLdsDirect: return "lds_direct";
    }
    std::string all = text;
    if (o.absolute) all = "|" + all + "|";
    return o.negative ? "-" + all : all;
}

std::string Text(const Instruction &i) {
    char text[200];
    const std::string name = Name(i);
    switch (i.format) {
    case Format::kSopp:
        if ((i.operation >= op::s_branch && i.operation <= op::s_cbranch_execnz)) snprintf(text, sizeof text, "%s -> %x", name.c_str(), i.next() + uint32_t(i.offset));
        else snprintf(text, sizeof text, "%s %d", name.c_str(), i.offset);
        return text;
    case Format::kSmrd: snprintf(text, sizeof text, "%s %s, s[%u], ", name.c_str(), Text(i.to).c_str(), i.resource); return text + (i.offset_is_constant ? std::to_string(i.offset) : Text(i.from[1]));
    case Format::kSopk: snprintf(text, sizeof text, "%s %s, %d", name.c_str(), Text(i.to).c_str(), i.offset); return text;
    case Format::kVintrp: snprintf(text, sizeof text, "%s v%u, v%u, attr%u.%u", name.c_str(), i.to.index, i.from[0].index, i.attribute, i.channel); return text;
    case Format::kDs: snprintf(text, sizeof text, "%s%s v%u, addr v%u, data v%u v%u, offset %d %u", name.c_str(), i.shared ? " gds" : "", i.to.index, i.address, i.data, i.data2, i.offset, i.offset2); return text;
    case Format::kMubuf:
    case Format::kMtbuf:
        snprintf(text, sizeof text, "%s v%u, addr v%u, s[%u], soffset %s, offset %d%s%s%s format %u/%u", name.c_str(), i.data, i.address, i.resource, Text(i.from[0]).c_str(), i.offset,
                 i.index_enable ? " idxen" : "", i.offset_enable ? " offen" : "", i.returns ? " glc" : "", i.data_format, i.number_format);
        return text;
    case Format::kMimg:
        snprintf(text, sizeof text, "%s v%u, addr v%u, t s[%u], s s[%u], dmask %x%s%s%s", name.c_str(), i.data, i.address, i.resource, i.sampler, i.mask, i.unnormalized ? " unrm" : "",
                 i.array ? " da" : "", i.returns ? " glc" : "");
        return text;
    case Format::kExp:
        snprintf(text, sizeof text, "exp target %u, mask %x, v%u v%u v%u v%u%s%s%s", i.target, i.mask, i.data, i.address, i.resource, i.sampler, i.compressed ? " compr" : "", i.done ? " done" : "",
                 i.valid_mask ? " vm" : "");
        return text;
    default: break;
    }
    std::string all = name + (i.wide ? "_e64 " : " ");
    const char *between = "";
    for (const Operand *o : {&i.to, &i.to_scalar, &i.from[0], &i.from[1], &i.from[2]}) {
        if (o->kind == Operand::kNone) continue;
        all += between + Text(*o);
        between = ", ";
    }
    static const char *const kScale[] = {"", " mul:2", " mul:4", " div:2"};
    return all + kScale[i.scale] + (i.clamp ? " clamp" : "");
}

} // namespace gcn
