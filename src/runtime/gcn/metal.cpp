#include "metal.h"

#include "flow.h"
#include "operations.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>

// Registers are plain variables of one thread, s0.. and v0.. (whole numbers; F() reads them as
// floats). Masks are bools: k0.. for the pair s0/s1 and so on, `on` for EXEC. A thread takes a
// branch on EXEC, VCC or SCC by its own bit: what the console does then for the threads of a wave
// together only spares it work.
namespace gcn {
namespace {

const char kPrelude[] = R"(#include <metal_stdlib>
using namespace metal;
#define F(x) as_type<float>(x)
#define U(x) as_type<uint>(x)
#define I(x) as_type<int>(x)
)";

// Only those that a program calls are in its text.
struct Helper {
    const char *name, *text;
};
const Helper kHelpers[] = {
    {"pack_down", "static inline uint pack_down(float2 x) { half2 h = half2(x); ushort2 b = as_type<ushort2>(h);\n"
                  "    return as_type<uint>(b - select(ushort2(0), ushort2(1), abs(float2(h)) > abs(x))); }\n"},
    {"cube_face", "static inline float cube_face(float3 d) { float3 a = abs(d);\n"
                  "    return a.z >= a.x && a.z >= a.y ? (d.z < 0.0f ? 5.0f : 4.0f) : a.y >= a.x ? (d.y < 0.0f ? 3.0f : 2.0f) : d.x < 0.0f ? 1.0f : 0.0f; }\n"},
    {"cube_s", "static inline float cube_s(float3 d) { float3 a = abs(d);\n"
               "    return a.z >= a.x && a.z >= a.y ? (d.z < 0.0f ? -d.x : d.x) : a.y >= a.x ? d.x : d.x < 0.0f ? d.z : -d.z; }\n"},
    {"cube_t", "static inline float cube_t(float3 d) { float3 a = abs(d);\n"
               "    return a.z >= a.x && a.z >= a.y ? -d.y : a.y >= a.x ? (d.y < 0.0f ? -d.z : d.z) : -d.y; }\n"},
    {"cube_axis", "static inline float cube_axis(float3 d) { float3 a = abs(d);\n"
                  "    return 2.0f * (a.z >= a.x && a.z >= a.y ? d.z : a.y >= a.x ? d.y : d.x); }\n"},
    // A program gives the side and the place on it. Only from a direction does Metal mix the sides where they meet, as the console does.
    {"cube_way", "static inline float3 cube_way(float2 at, float layer) { uint side = uint(layer) & 7u; float2 p = at * 2.0f - 3.0f;\n"
                 "    float3 x = float3(side & 1u ? -1.0f : 1.0f, -p.y, side & 1u ? p.x : -p.x), y = float3(p.x, side & 1u ? -1.0f : 1.0f, side & 1u ? -p.y : p.y);\n"
                 "    float3 z = float3(side & 1u ? -p.x : p.x, -p.y, side & 1u ? -1.0f : 1.0f);\n"
                 "    return side < 2u ? x : side < 4u ? y : z; }\n"},
    // The console counts eight layers for each cube of an array.
    {"cube_layer", "static inline uint cube_layer(float x) { uint i = uint(x); return i - (i >> 3) * 2u; }\n"},
    // The middle of three numbers; the smallest one if one of them is not a number, as on the console.
    {"middle", "static inline float middle(float a, float b, float c) { float least = fmin(a, b);\n"
               "    return isnan(a) || isnan(b) || isnan(c) ? fmin(least, c) : fmax(least, fmin(fmax(a, b), c)); }\n"},
    // Whether it is true for one of the group. All threads of the group have to come here.
    {"for_any", "static inline bool for_any(bool x, uint part, uint parts, threadgroup uint *of_parts) {\n"
                "    of_parts[part] = uint(simd_any(x));\n    threadgroup_barrier(mem_flags::mem_threadgroup);\n"
                "    uint any = 0u;\n    for (uint i = 0u; i < parts; i++) any |= of_parts[i];\n"
                "    threadgroup_barrier(mem_flags::mem_threadgroup);\n    return any != 0u; }\n"},
    {"small_float", "static inline float small_float(uint x, uint bits) { return float(as_type<half2>(x << (10u - bits)).x); }\n"},
};

std::string Number(uint32_t n) { return std::to_string(n) + "u"; }

std::string FloatText(uint32_t bits) {
    float value;
    memcpy(&value, &bits, 4);
    if (!std::isfinite(value) || (value != 0 && !std::isnormal(value)) || bits == 0x80000000u) return "as_type<float>(" + Number(bits) + ")";
    char text[40];
    snprintf(text, sizeof text, "%.9g", double(value));
    if (!strpbrk(text, ".e")) strcat(text, ".0");
    strcat(text, "f");
    return value < 0 ? "(" + std::string(text) + ")" : text;
}

const char *const kChannels[] = {"x", "y", "z", "w"};

struct Piece {
    std::string text;
    bool vector = false; // only where EXEC is set
    std::bitset<kScalars> scalars_read, scalars_written;
    std::bitset<256> vectors_read, vectors_written;
};

// How a buffer's elements lie in memory.
struct Layout {
    uint32_t count = 0;       // components
    uint32_t bits[4] = {};    // of each, from the lowest
    uint32_t bytes() const { return (bits[0] + bits[1] + bits[2] + bits[3]) / 8; }
};
Layout LayoutOf(uint32_t format) {
    switch (format) {
    case k8: return {1, {8}};
    case k16: return {1, {16}};
    case k8_8: return {2, {8, 8}};
    case k32: return {1, {32}};
    case k16_16: return {2, {16, 16}};
    case k10_11_11: return {3, {11, 11, 10}};
    case k11_11_10: return {3, {10, 11, 11}};
    case k10_10_10_2: return {4, {2, 10, 10, 10}};
    case k2_10_10_10: return {4, {10, 10, 10, 2}};
    case k8_8_8_8: return {4, {8, 8, 8, 8}};
    case k32_32: return {2, {32, 32}};
    case k16_16_16_16: return {4, {16, 16, 16, 16}};
    case k32_32_32: return {3, {32, 32, 32}};
    case k32_32_32_32: return {4, {32, 32, 32, 32}};
    default: return {};
    }
}

struct Writer {
    Program &p;
    const State &state;
    const std::vector<uint32_t> &shape;
    Metal out;
    std::vector<uint32_t> shape_at; // by resource

    Facts facts;                    // before the instruction that is being written
    Piece piece;
    const Instruction *now = nullptr;
    std::bitset<kScalars> scalars;  // variables that the text uses
    std::bitset<256> vectors;
    std::bitset<kScalars / 2> masks;
    std::set<int32_t> packed;       // V_CVT_PKRTZ_F16_F32 whose two numbers an export wants as they were
    std::map<uint8_t, bool> inputs; // attributes that pixels read: flat
    std::bitset<8> colors;
    std::vector<uint32_t> parameters; // that vertices give
    bool uses_position = false, uses_front = false, uses_barycentric = false, gives_position = false, waits = false;
    bool kills = false, exchanges = false, asks = false;
    std::vector<uint8_t> unsettled; // by block: what the group's shared memory waits for when it starts

    Writer(Program &program, const State &s, const std::vector<uint32_t> &sh) : p(program), state(s), shape(sh) {}

    std::string Fail(const std::string &what) {
        if (out.error.empty()) out.error = (now ? At(*now) + ": " : "") + what;
        return "0u";
    }
    Stage stage() const { return p.start.stage; }
    bool pixels() const { return stage() == Stage::kPixel; }
    bool On() const { return facts.mask[kExecLo / 2] == Mask::kYes || facts.mask[kExecLo / 2] == Mask::kAll; }

    // --- Operands -------------------------------------------------------------------------------------

    std::string Word(int32_t w) { // one that is known before the program runs
        uint32_t value;
        if (p.IsConstant(w, &value)) return Number(value);
        return p.number[size_t(w)] >= 0 ? "n[" + std::to_string(p.number[size_t(w)]) + "]" : Fail("a word that is not in the table");
    }
    std::string S(uint32_t r) {
        if (r >= kScalars) return Fail("a register that is none");
        const int32_t w = facts.word[r];
        if (w >= 0) return Word(w);
        if (w == kNotANumber) return Fail("a mask is read as a number");
        scalars[r] = true;
        piece.scalars_read[r] = true;
        return "s" + std::to_string(r);
    }
    std::string V(uint32_t r) {
        r &= 255;
        if (pixels() && facts.value[r] < 0 && Barycentric(r) >= 0) uses_barycentric = true;
        vectors[r] = true;
        piece.vectors_read[r] = true;
        return "v" + std::to_string(r);
    }
    // Which of the I and J pairs a register starts with (its number in SPI_PS_INPUT_ADDR), -1: another thing.
    int Barycentric(uint32_t r) const {
        uint32_t at = 0;
        for (int bit = 0; bit < 8; bit++) {
            if (!(p.start.pixel_inputs >> bit & 1)) continue;
            const uint32_t count = bit == 3 ? 3 : bit == 7 ? 1 : 2;
            if (r >= at && r < at + count) return bit == 7 ? -1 : bit;
            at += count;
        }
        return -1;
    }
    std::string Bits(const Operand &o) { // without what floats have
        switch (o.kind) {
        case Operand::kScalar: return o.index == kExecLo || o.index == kExecHi ? Fail("EXEC as a number") : S(o.index);
        case Operand::kVector: return V(o.index);
        case Operand::kConstant: return Number(o.value);
        case Operand::kScc: return "uint(scc)";
        default: return Fail("an operand of a kind that is not known here");
        }
    }
    std::string Uint(const Operand &o) {
        if (o.absolute || o.negative) return "U(" + Float(o) + ")";
        return Bits(o);
    }
    std::string Int(const Operand &o) {
        if (o.kind == Operand::kConstant) return o.value == 0x80000000u ? "I(" + Number(o.value) + ")" : "(" + std::to_string(int32_t(o.value)) + ")";
        return "I(" + Uint(o) + ")";
    }
    std::string Float(const Operand &o) {
        uint32_t constant;
        std::string text;
        if (o.kind == Operand::kConstant) text = FloatText(o.value);
        else if (o.kind == Operand::kScalar && p.IsConstant(o.index < kScalars ? facts.word[o.index] : -1, &constant)) text = FloatText(constant);
        else text = "F(" + Bits(o) + ")";
        if (o.absolute) text = "abs(" + text + ")";
        return o.negative ? "(-" + text + ")" : text;
    }
    std::string K(uint32_t r) { // the variable of a mask
        if (r == kExecLo) {
            piece.scalars_read[kExecLo] = true;
            return "on";
        }
        masks[r / 2] = true;
        piece.scalars_read[r] = piece.scalars_read[r + 1] = true;
        return "k" + std::to_string(r);
    }
    std::string MaskText(const Operand &o) {
        if (o.kind == Operand::kConstant && !o.literal && (o.value == 0 || o.value == ~0u)) return o.value ? "true" : "false";
        if (o.kind != Operand::kScalar || (o.index & 1)) return Fail("not a mask");
        switch (facts.mask[o.index / 2]) {
        case Mask::kNo: return "false";
        case Mask::kYes: case Mask::kAll: return "true";
        case Mask::kNone: return Fail("a number is read as a mask");
        default: return K(o.index);
        }
    }
    std::string Scc() {
        piece.scalars_read[kSccBit] = true;
        return "scc";
    }

    // --- Results --------------------------------------------------------------------------------------

    void SetV(uint32_t r, const std::string &value) {
        r &= 255;
        vectors[r] = true;
        piece.vector = true;
        piece.vectors_written[r] = true;
        piece.text += "v" + std::to_string(r) + " = " + value + ";\n";
    }
    void SetS(uint32_t r, const std::string &value) {
        if (r >= kScalars) return void(Fail("a register that is none"));
        if (r == kM0 + 1u) return;
        scalars[r] = true;
        piece.scalars_written[r] = true;
        piece.text += "s" + std::to_string(r) + " = " + value + ";\n";
    }
    void SetK(uint32_t r, const std::string &value) {
        if (r != kExecLo) masks[r / 2] = true;
        piece.scalars_written[r] = piece.scalars_written[r + 1] = true;
        const std::string name = r == kExecLo ? "on" : "k" + std::to_string(r);
        if (name != value) piece.text += name + " = " + value + ";\n";
    }
    void SetScc(uint32_t instruction, const std::string &value) {
        if (!p.scc_needed[instruction]) return;
        piece.scalars_written[kSccBit] = true;
        piece.text += "scc = " + value + ";\n";
    }
    void SetFloat(const Instruction &i, std::string value) {
        static const char *const kScale[] = {"", " * 2.0f", " * 4.0f", " * 0.5f"};
        if (i.scale) value = "(" + value + ")" + kScale[i.scale];
        if (i.clamp) value = "saturate(" + value + ")";
        SetV(i.to.index, "U(" + value + ")");
    }

    // --- Scalar operations ----------------------------------------------------------------------------

    void ScalarPairs(const Instruction &i, uint32_t n) {
        const bool two = i.format == Format::kSop2, saves = !two && i.operation >= op::s_and_saveexec_b64 && i.operation <= op::s_xnor_saveexec_b64;
        const Mask a = MaskOf(i.from[0], facts), b = two ? MaskOf(i.from[1], facts) : Mask::kAll;
        const bool as_masks = IsMask(a) && IsMask(b);
        const bool moves = !two && i.operation == op::s_mov_b64;
        // As numbers; a constant is both.
        bool as_numbers = !saves;
        for (int o = 0; o <= int(two); o++)
            for (uint32_t w = 0; w < 2; w++) as_numbers &= p.WordOf(i.from[o], facts, w) != kNotANumber;
        if (!as_masks && !as_numbers) return void(Fail("half a mask"));
        std::string scc;
        if (as_numbers) {
            const auto part = [&](const Operand &o, uint32_t w) {
                const int32_t word = p.WordOf(o, facts, w);
                return word >= 0 ? Word(word) : S(o.index + w);
            };
            const uint32_t to = i.to.index;
            if (to != kExecLo) {
                std::string text[2];
                for (uint32_t w = 0; w < 2; w++) {
                    if (moves) {
                        const int32_t word = p.WordOf(i.from[0], facts, w);
                        if (word >= 0 && !p.escapes[size_t(word)]) continue;
                    }
                    const std::string x = part(i.from[0], w), y = two ? part(i.from[1], w) : "";
                    if (two && i.operation == op::s_cselect_b64) text[w] = "scc ? " + x + " : " + y, Scc();
                    else if (two) text[w] = Logic(i.operation, x, y);
                    else if (i.operation == op::s_not_b64) text[w] = "~" + x;
                    else if (i.operation == op::s_cmov_b64) text[w] = "scc ? " + x + " : " + S(to + w), Scc();
                    else text[w] = x;
                }
                // Both are read before either is written.
                if (!text[0].empty() && !text[1].empty()) {
                    piece.text += "{ uint low = " + text[0] + ";\n";
                    SetS(to + 1, text[1]), SetS(to, "low");
                    piece.text += "}\n";
                } else {
                    for (uint32_t w = 0; w < 2; w++)
                        if (!text[w].empty()) SetS(to + w, text[w]);
                }
                if (!as_masks && !moves) scc = "(s" + std::to_string(to) + " | s" + std::to_string(to + 1) + ") != 0u";
            }
        }
        if (as_masks) {
            const std::string x = MaskText(i.from[0]);
            std::string value;
            if (saves) {
                const std::string exec = MaskText({.kind = Operand::kScalar, .index = kExecLo});
                value = Logic(i.operation - op::s_and_saveexec_b64 + 256, x, exec);
                if (IsMask(a) && i.to.index != kExecLo) {
                    // The old mask is needed for the new one if they share a register.
                    piece.text += "{ bool next = " + value + ";\n";
                    SetK(i.to.index, exec), SetK(kExecLo, "next");
                    piece.text += "}\n";
                }
                SetScc(n, "on");
                return;
            }
            if (two && i.operation == op::s_cselect_b64) value = "scc ? " + x + " : " + MaskText(i.from[1]), Scc();
            else if (two) value = Logic(i.operation, x, MaskText(i.from[1]), true);
            else if (i.operation == op::s_not_b64) value = "!" + x;
            else if (i.operation == op::s_cmov_b64) value = "scc ? " + x + " : " + K(i.to.index), Scc();
            else value = x; // S_WQM_B64 too: Metal runs the threads that only help by itself
            SetK(i.to.index, value);
            scc = i.to.index == kExecLo ? "on" : "k" + std::to_string(i.to.index);
        }
        if (!moves && !(two && i.operation == op::s_cselect_b64)) SetScc(n, scc);
    }
    // AND, OR, ... by the number they have in SOP2, or 256 + their number among those that save EXEC.
    std::string Logic(uint32_t operation, const std::string &a, const std::string &b, bool mask = false) {
        static const uint16_t kSaves[] = {op::s_and_b64, op::s_or_b64, op::s_xor_b64, op::s_andn2_b64, op::s_orn2_b64, op::s_nand_b64, op::s_nor_b64, op::s_xnor_b64};
        const bool bools = mask || operation >= 256;
        if (bools) { // often one of them is known
            const bool known = a == "true" || a == "false" || b == "true" || b == "false";
            const bool x = a == "true", y = b == "true";
            const uint32_t which = operation >= 256 ? kSaves[operation - 256] : operation | 1;
            if (known && which == op::s_and_b64) return a == "true" ? b : b == "true" ? a : "false";
            if (known && which == op::s_or_b64) return x || y ? "true" : a == "false" ? b : a;
            if (known && which == op::s_andn2_b64) return b == "false" ? a : b == "true" || a == "false" ? "false" : "!" + b;
        }
        const std::string no = bools ? "!" : "~", and_ = bools ? " && " : " & ", or_ = bools ? " || " : " | ", xor_ = bools ? " != " : " ^ ";
        switch (operation >= 256 ? kSaves[operation - 256] : operation | 1) {
        case op::s_and_b64: return a + and_ + b;
        case op::s_or_b64: return a + or_ + b;
        case op::s_xor_b64: return a + xor_ + b;
        case op::s_andn2_b64: return a + and_ + no + b;
        case op::s_orn2_b64: return a + or_ + no + b;
        case op::s_nand_b64: return no + "(" + a + and_ + b + ")";
        case op::s_nor_b64: return no + "(" + a + or_ + b + ")";
        case op::s_xnor_b64: return no + "(" + a + xor_ + b + ")";
        default: return Fail("an operation that is not known here");
        }
    }

    void Scalar2(const Instruction &i, uint32_t n) {
        const uint32_t to = i.to.index;
        const int32_t result = After(i, to);
        if (result >= 0) { // known before it runs
            if (p.escapes[size_t(result)]) SetS(to, Word(result));
            if (p.scc_needed[n]) Fail("the SCC of a constant");
            return;
        }
        const std::string a = Uint(i.from[0]), b = i.operation == op::s_lshl_b64 || i.operation == op::s_lshr_b64 ? Uint(i.from[1]) : Uint(i.from[1]);
        std::string value, scc;
        bool nonzero = false;
        switch (i.operation) {
        case op::s_add_u32: value = a + " + " + b, scc = "result < " + b; break;
        case op::s_sub_u32: value = a + " - " + b, scc = b + " > " + a; break;
        case op::s_add_i32: value = a + " + " + b, scc = "((" + a + " ^ result) & (" + b + " ^ result)) >> 31 != 0u"; break;
        case op::s_sub_i32: value = a + " - " + b, scc = "((" + a + " ^ " + b + ") & (" + a + " ^ result)) >> 31 != 0u"; break;
        case op::s_addc_u32: value = a + " + " + b + " + uint(" + Scc() + ")", scc = "scc ? result <= " + a + " : result < " + a; break;
        case op::s_subb_u32: value = a + " - " + b + " - uint(" + Scc() + ")", scc = "scc ? " + b + " >= " + a + " : " + b + " > " + a; break;
        case op::s_min_i32: value = "min(I(" + a + "), I(" + b + "))", scc = "I(" + a + ") < I(" + b + ")"; break;
        case op::s_min_u32: value = "min(" + a + ", " + b + ")", scc = a + " < " + b; break;
        case op::s_max_i32: value = "max(I(" + a + "), I(" + b + "))", scc = "I(" + a + ") > I(" + b + ")"; break;
        case op::s_max_u32: value = "max(" + a + ", " + b + ")", scc = a + " > " + b; break;
        case op::s_cselect_b32: value = Scc() + " ? " + a + " : " + b; break;
        case op::s_and_b32: case op::s_or_b32: case op::s_xor_b32: case op::s_andn2_b32: case op::s_orn2_b32: case op::s_nand_b32: case op::s_nor_b32:
        case op::s_xnor_b32: value = Logic(i.operation, a, b), nonzero = true; break;
        case op::s_lshl_b32: value = a + " << (" + b + " & 31u)", nonzero = true; break;
        case op::s_lshr_b32: value = a + " >> (" + b + " & 31u)", nonzero = true; break;
        case op::s_ashr_i32: value = "I(" + a + ") >> (" + b + " & 31u)", nonzero = true; break;
        case op::s_bfm_b32: value = "((1u << (" + a + " & 31u)) - 1u) << (" + b + " & 31u)"; break;
        case op::s_mul_i32: value = a + " * " + b; break;
        case op::s_bfe_u32: case op::s_bfe_i32: {
            const bool is_signed = i.operation == op::s_bfe_i32;
            value = Field(is_signed ? "I(" + a + ")" : a, "(" + b + " & 31u)", "((" + b + " >> 16u) & 127u)", i.from[1]), nonzero = true;
            break;
        }
        case op::s_absdiff_i32: value = "abs(I(" + a + ") - I(" + b + "))", nonzero = true; break;
        case op::s_lshl_b64: case op::s_lshr_b64: case op::s_bfm_b64: {
            const Operand high = {.kind = Operand::kScalar, .index = uint8_t(i.from[0].index + 1)};
            const std::string wide = i.from[0].kind == Operand::kScalar ? "((ulong(" + S(high.index) + ") << 32) | ulong(" + a + "))" : "ulong(" + a + ")";
            const std::string result64 = i.operation == op::s_bfm_b64 ? "((1ul << (" + a + " & 63u)) - 1ul) << (" + b + " & 63u)"
                                                                      : wide + (i.operation == op::s_lshl_b64 ? " << (" : " >> (") + b + " & 63u)";
            piece.text += "{ ulong wide = " + result64 + ";\n";
            SetS(to, "uint(wide)"), SetS(to + 1, "uint(wide >> 32)");
            SetScc(n, "wide != 0ul");
            piece.text += "}\n";
            return;
        }
        default: return void(Fail("an operation that is not known here"));
        }
        if (!p.scc_needed[n]) return SetS(to, value);
        piece.text += "{ uint result = uint(" + value + ");\n";
        if (nonzero) scc = "result != 0u";
        if (!scc.empty()) SetScc(n, scc);
        SetS(to, "result");
        piece.text += "}\n";
    }
    // What a scalar register holds behind this instruction, if that is known before the program runs.
    int32_t After(const Instruction &i, uint32_t r) {
        Facts f = facts;
        p.Step(i, &f);
        return f.word[r];
    }
    // Bits of a word; the count may be 0 or reach past the end.
    std::string Field(const std::string &value, const std::string &at, const std::string &count, const Operand &constant) {
        uint32_t c = 0;
        if (constant.kind == Operand::kConstant) {
            c = constant.value;
            const uint32_t first = c & 31, bits = std::min(c >> 16 & 127, 32 - first);
            return "extract_bits(" + value + ", " + Number(first) + ", " + Number(bits) + ")";
        }
        return "extract_bits(" + value + ", " + at + ", min(" + count + ", 32u - " + at + "))";
    }

    void Scalar1(const Instruction &i, uint32_t n) {
        const uint32_t to = i.to.index;
        if (i.operation == op::s_getpc_b64) {
            for (uint32_t w = 0; w < 2; w++)
                if (const int32_t word = After(i, to + w); word >= 0 && p.escapes[size_t(word)]) SetS(to + w, Word(word));
            return;
        }
        const int32_t result = After(i, to);
        if (result >= 0) {
            if (p.escapes[size_t(result)]) SetS(to, Word(result));
            if (p.scc_needed[n]) Fail("the SCC of a constant");
            return;
        }
        if (i.operation == op::s_bcnt1_i32_b64 && i.from[0].kind == Operand::kScalar && facts.word[i.from[0].index] == kNotANumber) return void(Fail("counts the threads of a mask"));
        const std::string a = Uint(i.from[0]);
        switch (i.operation) {
        case op::s_mov_b32: SetS(to, a); return;
        case op::s_cmov_b32: SetS(to, Scc() + " ? " + a + " : " + S(to)); return;
        case op::s_not_b32: SetS(to, "~" + a); break;
        case op::s_brev_b32: SetS(to, "reverse_bits(" + a + ")"); return;
        case op::s_bcnt1_i32_b32: SetS(to, "popcount(" + a + ")"); break;
        case op::s_bcnt0_i32_b32: SetS(to, "popcount(~" + a + ")"); break;
        case op::s_ff1_i32_b32: SetS(to, "(" + a + " ? ctz(" + a + ") : ~0u)"); return;
        case op::s_flbit_i32_b32: SetS(to, "(" + a + " ? clz(" + a + ") : ~0u)"); return;
        case op::s_sext_i32_i8: SetS(to, "uint(extract_bits(I(" + a + "), 0u, 8u))"); return;
        case op::s_sext_i32_i16: SetS(to, "uint(extract_bits(I(" + a + "), 0u, 16u))"); return;
        case op::s_bitset0_b32: SetS(to, S(to) + " & ~(1u << (" + a + " & 31u))"); return;
        case op::s_bitset1_b32: SetS(to, S(to) + " | (1u << (" + a + " & 31u))"); return;
        case op::s_abs_i32: SetS(to, "abs(I(" + a + "))"); break;
        default: return void(Fail("an operation that is not known here"));
        }
        SetScc(n, "s" + std::to_string(to) + " != 0u");
    }

    void ScalarK(const Instruction &i, uint32_t n) {
        const uint32_t to = i.to.index;
        const std::string number = Number(uint32_t(i.offset)), whole = "(" + std::to_string(i.offset) + ")";
        static const char *const kSigns[] = {" == ", " != ", " > ", " >= ", " < ", " <= "};
        if (i.operation == op::s_movk_i32) {
            if (const int32_t word = After(i, to); word >= 0 && p.escapes[size_t(word)]) SetS(to, Word(word));
        } else if (i.operation == op::s_cmovk_i32) {
            SetS(to, Scc() + " ? " + number + " : " + S(to));
        } else if (i.operation >= op::s_cmpk_eq_i32 && i.operation <= op::s_cmpk_le_i32) {
            SetScc(n, "I(" + S(to) + ")" + kSigns[i.operation - op::s_cmpk_eq_i32] + whole);
        } else if (i.operation >= op::s_cmpk_eq_u32 && i.operation <= op::s_cmpk_le_u32) {
            SetScc(n, S(to) + kSigns[i.operation - op::s_cmpk_eq_u32] + Number(uint32_t(i.offset) & 0xFFFF));
        } else if (i.operation == op::s_addk_i32) {
            if (p.scc_needed[n]) Fail("an overflow that someone asks for");
            SetS(to, S(to) + " + " + number);
        } else if (i.operation == op::s_mulk_i32) {
            SetS(to, S(to) + " * " + number);
        } else if (i.operation != op::s_setreg_b32 && i.operation != op::s_setreg_imm32_b32) {
            Fail("an operation that is not known here");
        }
    }

    void Compare(const Instruction &i, uint32_t n) {
        static const char *const kSigns[] = {" == ", " != ", " > ", " >= ", " < ", " <= "};
        if (!p.scc_needed[n]) return;
        if (i.operation <= op::s_cmp_le_i32) SetScc(n, Int(i.from[0]) + kSigns[i.operation] + Int(i.from[1]));
        else if (i.operation <= op::s_cmp_le_u32) SetScc(n, Uint(i.from[0]) + kSigns[i.operation - op::s_cmp_eq_u32] + Uint(i.from[1]));
        else if (i.operation == op::s_bitcmp0_b32 || i.operation == op::s_bitcmp1_b32)
            SetScc(n, "((" + Uint(i.from[0]) + " >> (" + Uint(i.from[1]) + " & 31u)) & 1u) == " + (i.operation == op::s_bitcmp1_b32 ? "1u" : "0u"));
        else Fail("an operation that is not known here");
    }

    // --- Resources ------------------------------------------------------------------------------------

    int Slot(int resource) { return out.slots[size_t(resource)]; }
    std::string Table(Extra::Kind kind, int resource) {
        const Extra wanted = {kind, int16_t(resource)};
        size_t at = p.numbers;
        for (const Extra &e : out.extras) {
            if (e == wanted) return "n[" + std::to_string(at) + "]";
            at += e.kind == Extra::kWindow ? 4 : 1;
        }
        out.extras.push_back(wanted);
        return "n[" + std::to_string(at) + "]";
    }

    void ScalarLoad(const Instruction &i, uint32_t n) {
        if (i.operation >= op::s_dcache_inv_vol) return void(i.operation == op::s_memtime ? Fail("the time") : "");
        const uint32_t count = 1u << (i.operation & 7), to = i.to.index;
        if (i.operation <= op::s_load_dwordx16) {
            for (uint32_t w = 0; w < count; w++) {
                const int32_t word = After(i, to + w);
                if (word >= 0) {
                    if (p.escapes[size_t(word)]) SetS(to + w, Word(word));
                } else if (p.blocks.empty() || true) {
                    Fail("reads through a pointer made while it runs");
                }
            }
            return;
        }
        const int resource = p.resource_of[n];
        const std::string name = "c" + std::to_string(Slot(resource));
        uint32_t at = uint32_t(i.offset);
        bool constant = i.offset_is_constant;
        if (!constant && p.IsConstant(p.WordOf(i.from[1], facts), &at)) at /= 4, constant = true;
        if (constant) {
            for (uint32_t w = 0; w < count; w++) SetS(to + w, name + (p.resources[size_t(resource)].indexed ? "[" : ".w[") + std::to_string(at + w) + "]");
            return;
        }
        piece.text += "{ uint at = " + Uint(i.from[1]) + " >> 2;\n";
        const std::string words = Table(Extra::kWords, resource);
        for (uint32_t w = 0; w < count; w++) {
            const std::string place = w ? "at + " + Number(w) : "at";
            SetS(to + w, place + " < " + words + " ? " + name + "[" + place + "] : 0u");
        }
        piece.text += "}\n";
    }

    struct Element {
        std::string words, bytes; // the place from the buffer's start, in either; words: "" if it may not start at one
        std::string good;         // whether it is in the buffer
    };
    // Writes what it needs to the text (`at`, ...), inside braces that the caller opened.
    Element Place(const Instruction &i, int resource, uint32_t size) {
        const uint32_t shape_word = shape[shape_at[size_t(resource)]];
        const uint32_t stride = shape_word & 0x3FFF;
        if (shape_word >> 31) Fail("a buffer in stripes");
        if (shape_word >> 30 & 1) Fail("a buffer with the thread's number");
        if (i.address64) Fail("an address of 64 bits");
        const std::string records = Table(Extra::kRecords, resource);
        const uint32_t fixed = uint32_t(i.offset);
        std::string offset;
        if (i.offset_enable) offset = V(i.address + uint32_t(i.index_enable));
        uint32_t constant = 0;
        uint32_t extra = fixed;
        if (p.IsConstant(p.WordOf(i.from[0], facts), &constant)) extra += constant;
        else offset += (offset.empty() ? "" : " + ") + Uint(i.from[0]);
        Element e;
        if (i.index_enable) piece.text += "uint index = " + V(i.address) + ";\n";
        const bool indexed = i.index_enable && stride;
        if (offset.empty() && indexed && stride % 4 == 0 && extra % 4 == 0 && extra + size <= stride) {
            // One element of an array: it is there or not.
            piece.text += "uint at = index * " + Number(stride / 4) + (extra ? " + " + Number(extra / 4) : "") + ";\n";
            e.words = "at", e.bytes = "(at << 2)";
            e.good = "index < " + records;
            return e;
        }
        std::string bytes = indexed ? "index * " + Number(stride) : "";
        if (!offset.empty()) bytes += (bytes.empty() ? "" : " + ") + offset;
        if (extra || bytes.empty()) bytes += (bytes.empty() ? "" : " + ") + Number(extra);
        piece.text += "uint at = " + bytes + ";\n";
        // Metal reads whole words only from where they start, and so does the console.
        e.bytes = "at";
        if (size >= 4) e.words = "(at >> 2)";
        const std::string all = stride ? records + " * " + Number(stride) : records;
        if (indexed && offset.empty() && extra + size <= stride) e.good = "index < " + records;
        else e.good = "at < " + all + " && " + all + " - at >= " + Number(size);
        return e;
    }

    std::string Buffer(int resource) { return "b" + std::to_string(Slot(resource)); }

    // The components in memory as four floats or whole numbers named `value`.
    NumberKind LoadFormatted(const std::string &buffer, const Element &e, uint32_t format, uint32_t number) {
        const Layout l = LayoutOf(format);
        if (!l.count) {
            Fail("a buffer format that is not known here: " + std::to_string(format));
            return NumberKind::kUint;
        }
        const uint32_t bytes = l.bytes(), words = (bytes + 3) / 4;
        const bool whole = l.bits[0] == 32;
        std::string load;
        if (bytes == 1) load = "uint(((device const uchar *)" + buffer + ")[" + e.bytes + "])";
        else if (bytes == 2) load = "uint(*(device const ushort *)((device const uchar *)" + buffer + " + " + e.bytes + "))";
        else if (words == 1) load = buffer + "[" + e.words + "]";
        else load = "uint" + std::to_string(words) + "(*(device const packed_uint" + std::to_string(words) + " *)(" + buffer + " + " + e.words + "))";
        const std::string kind = words > 1 ? "uint" + std::to_string(words) : "uint";
        piece.text += kind + " raw = " + e.good + " ? " + load + " : " + kind + "(0);\n";
        const NumberKind result = number == kUint ? NumberKind::kUint : number == kSint ? NumberKind::kSint : NumberKind::kFloat;

        // Components that come ready.
        const auto fill = [&](const std::string &x, uint32_t count, const char *type) {
            std::string all = std::string(type) + "4(" + x;
            for (uint32_t c = count; c < 4; c++) all += ", 0";
            return all + ")";
        };
        if (whole) {
            const std::string as = count_of("float", l.count), bits = result == NumberKind::kFloat && number == kFloat ? "as_type<" + as + ">(raw)" : "";
            if (!bits.empty()) piece.text += "float4 value = " + fill(bits, l.count, "float") + ";\n";
            else if (result != NumberKind::kFloat) piece.text += "uint4 value = " + fill("raw", l.count, "uint") + ";\n";
            else if (number == kUscaled) piece.text += "float4 value = " + fill(as + "(raw)", l.count, "float") + ";\n";
            else Fail("a buffer format that is not known here: 32 bits, number " + std::to_string(number));
            return result;
        }
        const bool halves = format == k16_16_16_16 || format == k16_16 || format == k16;
        if (number == kFloat && (halves || format == k10_11_11 || format == k11_11_10)) {
            if (format == k16_16_16_16) piece.text += "float4 value = float4(float2(as_type<half2>(raw.x)), float2(as_type<half2>(raw.y)));\n";
            else if (halves) piece.text += "float4 value = float4(float2(as_type<half2>(raw)), 0.0f, 0.0f);\n";
            else {
                std::string all;
                uint32_t from = 0;
                for (uint32_t c = 0; c < 3; from += l.bits[c++])
                    all += "small_float(extract_bits(raw, " + Number(from) + ", " + Number(l.bits[c]) + "), " + Number(l.bits[c] - 5) + "), ";
                piece.text += "float4 value = float4(" + all + "0.0f);\n";
            }
            return result;
        }
        if (number == kUnorm || number == kSnorm) {
            const std::string sign = number == kUnorm ? "unorm" : "snorm";
            if (format == k8_8_8_8 || format == k8_8 || format == k8) {
                piece.text += "float4 value = unpack_" + sign + "4x8_to_float(raw);\n";
                return result;
            }
            if (halves) {
                const std::string one = "unpack_" + sign + "2x16_to_float(raw";
                piece.text += "float4 value = float4(" + (format == k16_16_16_16 ? one + ".x), " + one + ".y))" : one + "), 0.0f, 0.0f)") + ";\n";
                return result;
            }
        }
        std::string all;
        uint32_t from = 0;
        const bool is_signed = number == kSnorm || number == kSscaled || number == kSint || number == kSnormNz;
        for (uint32_t c = 0; c < 4; c++) {
            std::string one = "0";
            if (c < l.count) {
                const std::string word = words > 1 ? "raw[" + std::to_string(from / 32) + "]" : "raw";
                one = "extract_bits(" + (is_signed ? "I(" + word + ")" : word) + ", " + Number(from % 32) + ", " + Number(l.bits[c]) + ")";
                const float most = float((1u << (l.bits[c] - uint32_t(is_signed))) - 1);
                char scale[48];
                snprintf(scale, sizeof scale, " / %.1ff", double(most));
                if (number == kUnorm) one = "float(" + one + ")" + scale;
                else if (number == kSnorm || number == kSnormNz) one = "max(float(" + one + ")" + scale + ", -1.0f)";
                else if (result == NumberKind::kFloat && number != kFloat) one = "float(" + one + ")";
                else if (number == kFloat) Fail("a buffer format that is not known here: " + std::to_string(format) + " as floats");
                else one = "uint(" + one + ")";
                from += l.bits[c];
            }
            all += (c ? ", " : "") + one;
        }
        piece.text += (result == NumberKind::kFloat ? "float4 value = float4(" : "uint4 value = uint4(") + all + ");\n";
        return result;
    }
    static std::string count_of(const std::string &type, uint32_t count) { return count > 1 ? type + std::to_string(count) : type; }

    static std::string Select(uint32_t select, NumberKind kind, const std::string &value) {
        if (select == kSelect0) return "0u";
        if (select == kSelect1) return kind == NumberKind::kFloat ? "1065353216u" : "1u";
        const std::string one = value + "." + kChannels[select & 3];
        return kind == NumberKind::kFloat ? "U(" + one + ")" : one;
    }

    void BufferAccess(const Instruction &i, uint32_t n) {
        const bool typed = i.format == Format::kMtbuf;
        if (!typed && i.operation >= op::buffer_wbinvl1_vol) return;
        if (i.tfe || i.lds) Fail("a buffer access of a kind that is not known here");
        if (WritesFactors(stage(), i)) return Factors(i, i.operation);
        const int resource = p.resource_of[n];
        const uint32_t *const s = shape.data() + shape_at[size_t(resource)];
        const std::string buffer = Buffer(resource);
        const uint32_t operation = typed && i.operation >= op::tbuffer_store_format_x ? i.operation - op::tbuffer_store_format_x + op::buffer_store_format_x : i.operation;
        const bool formatted = operation <= op::buffer_store_format_xyzw;
        const uint32_t format = typed ? i.data_format : formatted ? s[1] & 15 : 0, number = typed ? i.number_format : formatted ? s[1] >> 4 & 7 : 0;

        piece.vector = true;
        piece.text += "{\n";
        if (operation <= op::buffer_load_format_xyzw) {
            if (!format) { // nothing is bound
                for (uint32_t c = 0; c <= operation; c++) SetV(i.data + c, "0u");
            } else {
                const Element e = Place(i, resource, LayoutOf(format).bytes());
                const NumberKind kind = LoadFormatted(buffer, e, format, number);
                const uint32_t count = LayoutOf(format).count;
                for (uint32_t c = 0; c <= operation; c++) {
                    // An instruction with a format of its own takes nothing of the descriptor's, nor the order.
                    const uint32_t select = typed ? kSelectX + c : s[1] >> (8 + c * 3) & 7;
                    SetV(i.data + c, select >= 4 && (select & 3) >= count ? (select == kSelectW && kind == NumberKind::kFloat ? "1065353216u" : select == kSelectW ? "1u" : "0u")
                                                                         : Select(select, kind, "value"));
                }
            }
        } else if (formatted) {
            StoreFormatted(i, resource, operation - op::buffer_store_format_x + 1u, format, number);
        } else if (operation >= op::buffer_load_ubyte && operation <= op::buffer_load_sshort) {
            const bool byte = operation <= op::buffer_load_sbyte, is_signed = operation & 1;
            const Element e = Place(i, resource, byte ? 1 : 2);
            const std::string type = byte ? (is_signed ? "char" : "uchar") : is_signed ? "short" : "ushort";
            SetV(i.data, e.good + " ? uint(int(*(device const " + type + " *)((device const uchar *)" + buffer + " + " + e.bytes + "))) : 0u");
        } else if (operation >= op::buffer_load_dword && operation <= op::buffer_load_dwordx3) {
            const uint32_t count = VectorsWritten(i);
            const Element e = Place(i, resource, count * 4);
            const std::string type = count_of("uint", count);
            piece.text += type + " value = " + e.good + " ? " +
                          (count == 1 ? buffer + "[" + e.words + "]" : type + "(*(device const packed_" + type + " *)(" + buffer + " + " + e.words + "))") + " : " + type + "(0);\n";
            for (uint32_t c = 0; c < count; c++) SetV(i.data + c, count == 1 ? "value" : "value." + std::string(kChannels[c]));
        } else if (operation == op::buffer_store_byte || operation == op::buffer_store_short) {
            const bool byte = operation == op::buffer_store_byte;
            const Element e = Place(i, resource, byte ? 1 : 2);
            const std::string type = byte ? "uchar" : "ushort";
            piece.text += "if (" + e.good + ") *(device " + type + " *)((device uchar *)" + buffer + " + " + e.bytes + ") = " + type + "(" + V(i.data) + ");\n";
        } else if (operation >= op::buffer_store_dword && operation <= op::buffer_store_dwordx3) {
            const uint32_t count = operation == op::buffer_store_dword ? 1 : operation == op::buffer_store_dwordx2 ? 2 : operation == op::buffer_store_dwordx3 ? 3 : 4;
            std::string value;
            for (uint32_t c = 0; c < count; c++) value += (c ? ", " : "") + V(i.data + c);
            StoreWords(buffer, Place(i, resource, count * 4), value, count);
        } else if (operation >= op::buffer_atomic_swap && operation <= op::buffer_atomic_xor && operation != op::buffer_atomic_cmpswap && operation != op::buffer_atomic_rsub) {
            const Element e = Place(i, resource, 4);
            const std::string change = Atomic("(device atomic_uint *)(" + buffer + " + " + e.words + ")", "device", operation - op::buffer_atomic_swap, V(i.data));
            if (i.returns) SetV(i.data, e.good + " ? " + change + " : 0u");
            else piece.text += "if (" + e.good + ") " + change + ";\n";
        } else {
            Fail("an operation that is not known here");
        }
        piece.text += "}\n";
    }
    void StoreWords(const std::string &buffer, const Element &e, const std::string &value, uint32_t count) {
        const std::string type = "packed_uint" + std::to_string(count);
        piece.text += "if (" + e.good + ") " + (count == 1 ? buffer + "[" + e.words + "] = " + value : "*(device " + type + " *)(" + buffer + " + " + e.words + ") = " + type + "(" + value + ")") + ";\n";
    }
    void StoreFormatted(const Instruction &i, int resource, uint32_t given, uint32_t format, uint32_t number) {
        const Layout l = LayoutOf(format);
        if (!l.count) {
            if (format) Fail("a buffer format that is not known here: " + std::to_string(format));
            return;
        }
        const Element e = Place(i, resource, l.bytes());
        std::vector<std::string> c(4, "0u");
        for (uint32_t k = 0; k < given; k++) c[k] = V(i.data + k);
        std::vector<std::string> words;
        if (l.bits[0] == 32) {
            if (number != kFloat && number != kUint && number != kSint) Fail("a buffer format that is not known here: writes 32 bits, number " + std::to_string(number));
            words.assign(c.begin(), c.begin() + l.count);
        } else if (number == kFloat && format == k16) {
            words.push_back("as_type<uint>(half2(half(F(" + c[0] + ")), 0.0h))");
        } else if (number == kFloat && (format == k16_16 || format == k16_16_16_16)) {
            for (uint32_t k = 0; k < l.count; k += 2) words.push_back("as_type<uint>(half2(F(" + c[k] + "), F(" + c[k + 1] + ")))");
        } else if (number == kUnorm && format == k8_8_8_8) {
            words.push_back("pack_float_to_unorm4x8(float4(F(" + c[0] + "), F(" + c[1] + "), F(" + c[2] + "), F(" + c[3] + ")))");
        } else if (number == kUint || number == kSint || number == kUnorm) {
            uint32_t from = 0;
            for (uint32_t k = 0; k < l.count; from += l.bits[k++]) {
                if (from % 32 == 0) words.emplace_back();
                const std::string most = Number((1u << l.bits[k]) - 1);
                const std::string one = number == kUnorm ? "uint(rint(saturate(F(" + c[k] + ")) * float(" + most + ")))" : "min(" + c[k] + ", " + most + ")";
                words.back() += (from % 32 ? " | (" : "(") + one + " << " + Number(from % 32) + ")";
            }
            if (number == kSint) Fail("a buffer format that is not known here: writes signed numbers");
        } else {
            Fail("a buffer format that is not known here: writes " + std::to_string(format) + ", number " + std::to_string(number));
            return;
        }
        if (l.bytes() < 4) {
            const std::string type = l.bytes() == 1 ? "uchar" : "ushort";
            piece.text += "if (" + e.good + ") *(device " + type + " *)((device uchar *)" + Buffer(resource) + " + " + e.bytes + ") = " + type + "(" + words[0] + ");\n";
            return;
        }
        std::string value;
        for (const std::string &w : words) value += (value.empty() ? "" : ", ") + w;
        StoreWords(Buffer(resource), e, value, uint32_t(words.size()));
    }
    // By the order that buffer, picture and shared memory operations have from "swap" on.
    std::string Atomic(const std::string &place, const std::string &space, uint32_t which, const std::string &value) {
        static const struct {
            const char *name;
            bool is_signed;
        } kNames[] = {{"exchange", false}, {}, {"fetch_add", false}, {"fetch_sub", false}, {}, {"fetch_min", true}, {"fetch_min", false}, {"fetch_max", true},
                      {"fetch_max", false}, {"fetch_and", false}, {"fetch_or", false}, {"fetch_xor", false}};
        if (which >= std::size(kNames) || !kNames[which].name) return Fail("an atomic operation that is not known here");
        const auto &a = kNames[which];
        std::string at = place;
        if (a.is_signed) at = "(" + space + " atomic_int *)" + at;
        const std::string all = std::string("atomic_") + a.name + "_explicit(" + at + ", " + (a.is_signed ? "I(" + value + ")" : value) + ", memory_order_relaxed)";
        return a.is_signed ? "uint(" + all + ")" : all;
    }

    // --- Pictures -------------------------------------------------------------------------------------

    void Image(const Instruction &i, uint32_t n) {
        const int resource = p.resource_of[n];
        const Resource &r = p.resources[size_t(resource)];
        const uint32_t s = shape[shape_at[size_t(resource)]];
        const auto view = gcn::View(s & 3);
        const auto kind = NumberKind(s >> 2 & 3);
        const bool cube = s >> 4 & 1, line = s >> 5 & 1;
        const std::string t = "t" + std::to_string(Slot(resource));
        const uint32_t o = i.operation;
        if (i.tfe) Fail("a picture access of a kind that is not known here");
        piece.vector = true;
        uint32_t a = i.address;
        const auto next = [&] { return "F(" + V(a++) + ")"; };
        const auto whole = [&] { return V(a++); };
        // Results; the register's first gets the lowest channel of the mask.
        const auto give = [&](const std::string &value, NumberKind of, bool scalar) {
            uint32_t to = i.data;
            for (uint32_t c = 0; c < 4; c++)
                if (i.mask >> c & 1) {
                    if (r.storage) SetV(to++, Select(s >> (8 + c * 3) & 7, of, value));
                    else if (scalar) SetV(to++, c ? (c == 3 ? "1065353216u" : "0u") : "U(" + value + ")");
                    else SetV(to++, (of == NumberKind::kFloat ? "U(" : "uint(") + value + "." + kChannels[c] + ")");
                }
        };
        const std::string vec = kind == NumberKind::kFloat ? "float4" : kind == NumberKind::kUint ? "uint4" : "int4";

        if (o == op::image_get_resinfo) {
            const std::string level = V(i.address);
            piece.text += "{ uint level = " + level + ";\n";
            const std::string values[] = {t + ".get_width(level)", line ? "1u" : t + ".get_height(level)",
                                          view == gcn::View::k3D ? t + ".get_depth(level)" : view == gcn::View::k2DArray ? t + ".get_array_size()" : "1u", t + ".get_num_mip_levels()"};
            uint32_t to = i.data;
            for (uint32_t c = 0; c < 4; c++)
                if (i.mask >> c & 1) SetV(to++, values[c]);
            piece.text += "}\n";
            return;
        }
        if (o <= op::image_load_mip || o == op::image_store || o == op::image_store_mip) {
            const std::string x = whole(), y = line ? "0u" : whole();
            std::string at = "uint2(" + x + ", " + y + ")";
            if (view == gcn::View::k3D) at = "uint3(" + x + ", " + y + ", " + whole() + ")";
            else if (view == gcn::View::k2DArray) at += ", " + whole();
            else if (i.array) a++;
            const bool leveled = o == op::image_load_mip || o == op::image_store_mip;
            const std::string level = leveled ? whole() : "";
            if (r.storage) {
                if (leveled) {
                    uint32_t constant;
                    const Instruction *from = Definition(facts.value[(a - 1) & 255]);
                    if (!from || !Is(*from, Format::kVop1, op::v_mov_b32) || from->from[0].kind != Operand::kConstant || (constant = from->from[0].value)) Fail("writes a level that it chooses");
                }
                if (o >= op::image_store) {
                    std::string value = vec + "(";
                    // The descriptor's order holds here too: a channel goes where a read would find it.
                    std::string given[4], placed[4];
                    uint32_t from = i.data;
                    for (uint32_t c = 0; c < 4; c++)
                        if (i.mask >> c & 1) given[c] = V(from++);
                    for (uint32_t c = 4; c-- > 0;)
                        if (const uint32_t select = s >> (8 + c * 3) & 7; select >= kSelectX) placed[select - kSelectX] = given[c];
                    for (uint32_t c = 0; c < 4; c++) {
                        const std::string &one = placed[c];
                        value += (c ? ", " : "") + (one.empty() ? "0" : kind == NumberKind::kFloat ? "F(" + one + ")" : kind == NumberKind::kSint ? "I(" + one + ")" : one);
                    }
                    piece.text += t + ".write(" + value + "), " + at + ");\n";
                    if (r.read) piece.text += t + ".fence();\n"; // else later reads of this thread may not see it
                    return;
                }
                piece.text += "{ " + vec + " value = " + t + ".read(" + at + ");\n";
            } else {
                piece.text += "{ " + vec + " value = " + t + ".read(" + at + ", " + (leveled ? level : "0u") + ");\n";
            }
            give("value", kind == NumberKind::kSint ? NumberKind::kUint : kind, false);
            piece.text += "}\n";
            return;
        }
        if (o >= op::image_atomic_swap && o < op::image_sample) return void(Fail("changes a picture in one step"));
        if (o < op::image_sample) return void(Fail("an operation that is not known here"));

        const int sampler = p.sampler_of[n];
        const std::string q = "p" + std::to_string(Slot(sampler));
        const bool gathers = o >= op::image_gather4 && o < op::image_get_lod, lod = o == op::image_get_lod;
        if (o > op::image_get_lod) return void(Fail("an operation that is not known here"));
        const uint32_t form = o & 7;
        const bool compares = !lod && (o & 8), offsets = !lod && (o & 16);
        const bool gradients = !lod && !gathers && (form == 2 || form == 3), limits = !lod && (form == 1 || form == 3 || form == 6);
        const bool biased = !lod && (form == 5 || form == 6), leveled = !lod && form == 4, zero = !lod && form == 7;
        // They come in this order.
        const std::string offset = offsets ? Offset(a++, view) : "";
        const std::string bias = biased ? next() : "";
        const std::string reference = compares ? next() : "";
        std::string slopes[2];
        if (gradients)
            for (std::string &slope : slopes) {
                const std::string x = next(), y = line ? "0.0f" : next();
                slope = view == gcn::View::k3D ? "float3(" + x + ", " + y + ", " + next() + ")" : "float2(" + x + ", " + y + ")";
            }
        const std::string x = next(), y = line ? "0.5f" : next();
        std::string at = "float2(" + x + ", " + y + ")", layer;
        if (view == gcn::View::k3D) at = "float3(" + x + ", " + y + ", " + next() + ")";
        else if (view == gcn::View::k2DArray) layer = std::string(cube ? "cube_layer(" : "uint(") + "rint(max(" + next() + ", 0.0f)))";
        else if (view == gcn::View::kCubeArray) {
            const std::string side = "rint(max(" + next() + ", 0.0f))";
            at = "cube_way(" + at + ", " + side + ")", layer = "uint(" + side + ") >> 3u";
        } else if (i.array) a++;
        if (cube && view != gcn::View::kCubeArray) at += " - 1.0f"; // the sides of a cube are from 1 to 2
        const std::string last = leveled || limits ? next() : "";
        if (lod) {
            uint32_t to = i.data;
            if (i.mask & 1) SetV(to++, "U(" + t + ".calculate_clamped_lod(" + q + ", " + at + "))");
            if (i.mask & 2) SetV(to++, "U(" + t + ".calculate_unclamped_lod(" + q + ", " + at + "))");
            return;
        }
        std::string how;
        const bool bends = !compares && shape[shape_at[size_t(sampler)]];
        if (zero) how = "level(0.0f)";
        else if (leveled) how = "level(" + last + ")";
        else if (gradients) how = std::string(view == gcn::View::k3D ? "gradient3d(" : "gradient2d(") + slopes[0] + ", " + slopes[1] + ")";
        else if (biased || bends) {
            std::string sum = bias;
            if (bends) sum += (sum.empty() ? "" : " + ") + ("F(" + Table(Extra::kBias, sampler) + ")");
            how = "bias(" + sum + ")";
        }
        if (limits && !gathers) how += (how.empty() ? "" : ", ") + ("min_lod_clamp(" + last + ")");
        std::string arguments = q + ", " + at + (layer.empty() ? "" : ", " + layer);
        if (gathers) {
            const uint32_t channel = i.mask & 2 ? 1 : i.mask & 4 ? 2 : i.mask & 8 ? 3 : 0;
            const std::string shift = offset.empty() ? "int2(0)" : offset;
            piece.text += "{ " + vec + " value = " + t + (compares ? ".gather_compare(" + arguments + ", " + reference + ", " + shift
                                                                   : ".gather(" + arguments + ", " + shift + ", component::" + kChannels[channel]) + ");\n";
            for (uint32_t c = 0; c < 4; c++) SetV(i.data + c, (kind == NumberKind::kFloat ? "U(value." : "uint(value.") + std::string(kChannels[c]) + ")");
            piece.text += "}\n";
            return;
        }
        if (compares) arguments += ", " + reference;
        if (!how.empty()) arguments += ", " + how;
        if (!offset.empty()) arguments += ", " + offset;
        if (compares) {
            piece.text += "{ float value = " + t + ".sample_compare(" + arguments + ");\n";
            give("value", NumberKind::kFloat, true);
        } else {
            piece.text += "{ " + vec + " value = " + t + ".sample(" + arguments + ");\n";
            give("value", kind, false);
        }
        piece.text += "}\n";
    }
    const Instruction *Definition(int32_t value) const { return value >= 0 && value < kMeets ? &p.instructions[size_t(value / 16)] : nullptr; }
    // Three numbers of 6 bits in one register.
    std::string Offset(uint32_t r, gcn::View view) {
        const Instruction *from = Definition(facts.value[r & 255]);
        const uint32_t count = view == gcn::View::k3D ? 3 : 2;
        std::string all = "int" + std::to_string(count) + "(";
        const bool constant = from && Is(*from, Format::kVop1, op::v_mov_b32) && from->from[0].kind == Operand::kConstant;
        const std::string word = constant ? "" : V(r);
        for (uint32_t c = 0; c < count; c++) {
            all += c ? ", " : "";
            all += constant ? std::to_string(int32_t(from->from[0].value << (26 - c * 8)) >> 26) : "extract_bits(I(" + word + "), " + Number(c * 8) + ", 6u)";
        }
        return all + ")";
    }

    // --- Shared memory --------------------------------------------------------------------------------

    std::string Lane() { return "(index & 63u)"; }

    // Pixels use the memory of a wave as arrays: every 64th word is a thread's own.
    uint32_t MemoryWords() const { return pixels() ? std::max(state.private_bytes / 256, 1u) : std::max(state.shared_bytes / 4, 1u); }
    std::string SharedPlace(const std::string &at) { return pixels() ? "(" + at + " >> 8)" : "(" + at + " >> 2)"; }
    bool GroupMemoryIsBuffer() const { return stage() == Stage::kLocal || stage() == Stage::kHull || stage() == Stage::kDomain; }

    void Shared(const Instruction &i) {
        const uint32_t o = i.operation;
        if (i.shared) {
            if (o != op::ds_append && o != op::ds_consume) return void(Fail("an operation of the chip's own memory that is not known here"));
            if (out.shared < 0) out.shared = 0; // gets its place at the end
            const std::string at = "((" + S(kM0) + " >> 16) + " + Number(uint32_t(i.offset) + i.offset2 * 256u) + ") >> 2";
            SetV(i.to.index, std::string("atomic_") + (o == op::ds_append ? "fetch_add" : "fetch_sub") + "_explicit(counters + (" + at + "), 1u, memory_order_relaxed)");
            return;
        }
        if (o == op::ds_swizzle_b32) return Swizzle(i);
        const std::string space = GroupMemoryIsBuffer() ? "device" : "threadgroup";
        const std::string size = GroupMemoryIsBuffer() ? "" : Number(MemoryWords());
        const uint32_t wide = uint32_t(i.offset) + i.offset2 * 256u;
        const auto place = [&](uint32_t bytes) { return bytes ? "at + " + Number(bytes) : std::string("at"); };
        const auto read = [&](uint32_t to, uint32_t bytes) {
            const std::string at = SharedPlace(bytes ? "(" + place(bytes) + ")" : "at");
            SetV(to, size.empty() ? "memory[" + at + "]" : at + " < " + size + " ? memory[" + at + "] : 0u");
        };
        const auto write = [&](uint32_t from, uint32_t bytes) {
            const std::string at = SharedPlace(bytes ? "(" + place(bytes) + ")" : "at");
            piece.text += (size.empty() ? "" : "if (" + at + " < " + size + ") ") + "memory[" + at + "] = " + V(from) + ";\n";
        };
        piece.vector = true;
        piece.text += "{ uint at = " + V(i.address) + ";\n";
        switch (o) {
        case op::ds_read_b32: read(i.to.index, wide); break;
        case op::ds_read_b64: read(i.to.index, wide), read(i.to.index + 1u, wide + 4); break;
        case op::ds_read2_b32: case op::ds_read2st64_b32: {
            const uint32_t unit = o == op::ds_read2_b32 ? 4 : 256;
            read(i.to.index, uint32_t(i.offset) * unit), read(i.to.index + 1u, i.offset2 * unit);
            break;
        }
        case op::ds_read2_b64: case op::ds_read2st64_b64: {
            const uint32_t unit = o == op::ds_read2_b64 ? 8 : 512;
            for (uint32_t w = 0; w < 4; w++) read(i.to.index + w, (w < 2 ? uint32_t(i.offset) : i.offset2) * unit + (w & 1) * 4);
            break;
        }
        case op::ds_write_b32: write(i.data, wide); break;
        case op::ds_write_b64: write(i.data, wide), write(i.data + 1u, wide + 4); break;
        case op::ds_write2_b32: case op::ds_write2st64_b32: {
            const uint32_t unit = o == op::ds_write2_b32 ? 4 : 256;
            write(i.data, uint32_t(i.offset) * unit), write(i.data2, i.offset2 * unit);
            break;
        }
        case op::ds_write2_b64: case op::ds_write2st64_b64: {
            const uint32_t unit = o == op::ds_write2_b64 ? 8 : 512;
            for (uint32_t w = 0; w < 4; w++) write((w < 2 ? i.data : i.data2) + (w & 1), (w < 2 ? uint32_t(i.offset) : i.offset2) * unit + (w & 1) * 4);
            break;
        }
        default: {
            // DS numbers of what a picture or buffer would name in the order of Atomic().
            static const std::pair<uint16_t, uint8_t> kSame[] = {{op::ds_add_u32, 2}, {op::ds_sub_u32, 3}, {op::ds_min_i32, 5}, {op::ds_max_i32, 7}, {op::ds_min_u32, 6}, {op::ds_max_u32, 8},
                                                                 {op::ds_and_b32, 9}, {op::ds_or_b32, 10}, {op::ds_xor_b32, 11}};
            const bool returns = o >= op::ds_add_rtn_u32;
            uint32_t which = o == op::ds_wrxchg_rtn_b32 ? 0 : 99;
            for (const auto &[number, same] : kSame)
                if (number == (returns ? o - 32 : o)) which = same;
            if (pixels()) return void(Fail("counts in memory of its own"));
            const std::string at = SharedPlace(wide ? "(" + place(wide) + ")" : "at");
            const std::string change = Atomic("(" + space + " atomic_uint *)(memory + " + at + ")", space, which, V(i.data));
            const std::string guard = size.empty() ? "true" : at + " < " + size;
            if (returns) SetV(i.to.index, guard + " ? " + change + " : 0u");
            else piece.text += "if (" + guard + ") " + change + ";\n";
        }
        }
        piece.text += "}\n";
    }
    // Threads that read each other's registers.
    void Swizzle(const Instruction &i) {
        const uint32_t pattern = uint32_t(i.offset) | i.offset2 * 256u;
        const bool quads = pattern >> 15;
        const std::string value = V(i.address); // the operand is where addresses are
        if (pixels()) {
            const uint32_t and_ = pattern & 31, or_ = pattern >> 5 & 31, xor_ = pattern >> 10 & 31;
            const uint32_t first = pattern & 3;
            if (quads && (pattern & 0xFF) == first * 0x55) SetV(i.to.index, "quad_broadcast(" + value + ", " + std::to_string(first) + ")");
            else if (quads && ((pattern & 0xFF) == 0xB1 || (pattern & 0xFF) == 0x4E || (pattern & 0xFF) == 0x1B))
                SetV(i.to.index, "quad_shuffle_xor(" + value + ", " + ((pattern & 0xFF) == 0xB1 ? "1" : (pattern & 0xFF) == 0x4E ? "2" : "3") + ")");
            else if (!quads && and_ == 31 && !or_ && xor_ < 4) SetV(i.to.index, "quad_shuffle_xor(" + value + ", " + std::to_string(xor_) + ")");
            else Fail("a pattern of threads that is not known here");
            return;
        }
        std::string lane;
        if (quads) lane = "(index & ~3u) | ((" + Number(pattern & 0xFF) + " >> ((index & 3u) * 2u)) & 3u)";
        else lane = "(index & ~31u) | ((((index & 31u) & " + Number(pattern & 31) + ") | " + Number(pattern >> 5 & 31) + ") ^ " + Number(pattern >> 10 & 31) + ")";
        Exchange(value, lane);
        SetV(i.to.index, "got");
        piece.text += "}\n";
    }
    // Opens braces in which `got` is what another thread has in `value`.
    void Exchange(const std::string &value, const std::string &lane) {
        if (stage() != Stage::kCompute || facts.mask[kExecLo / 2] != Mask::kAll) Fail("threads read each other where not all of them run");
        exchanges = true;
        piece.text += "{ exchange[index] = " + value + ";\nthreadgroup_barrier(mem_flags::mem_threadgroup);\nuint got = exchange[min(" + lane + ", " +
                      Number(Threads() - 1) + ")];\nthreadgroup_barrier(mem_flags::mem_threadgroup);\n";
    }
    uint32_t Threads() const { return state.threads[0] * state.threads[1] * state.threads[2]; }

    // Between what threads that run in step write to shared memory and what others read of it. True:
    // a barrier has to come before this. `open` is what was done since the last one: 1 writes, 2 reads,
    // 4 nothing but changes in one step, 8 writes to a picture that the program reads too.
    static bool OnlyReads(uint32_t operation) { // their numbers do not follow each other: writes of 64 bits come after reads of 32
        return (operation >= op::ds_read_b32 && operation <= op::ds_read_u16) || (operation >= op::ds_read_b64 && operation <= op::ds_read2st64_b64) || operation == op::ds_nop;
    }
    bool Settles(const Instruction &i, uint8_t *open) const {
        if (i.format == Format::kMimg && p.pictures_in_step) {
            const Resource &picture = p.resources[size_t(p.resource_of[size_t(&i - p.instructions.data())])];
            if (!picture.storage || !picture.read || i.operation == op::image_get_resinfo) return false;
            const bool writes = i.operation >= op::image_store, settles = !writes && *open & 8;
            *open = uint8_t((*open & ~8) | (writes ? 8 : 0));
            return settles;
        }
        if (!p.in_step) return false;
        uint8_t does = 0;
        if (i.format == Format::kDs && !i.shared && i.operation != op::ds_swizzle_b32) {
            const bool reads = VectorsWritten(i), changes = !OnlyReads(i.operation);
            does = uint8_t((changes ? 1 : 0) | (reads ? 2 : 0));
        }
        bool settles = false;
        if (does) {
            // Those may come in any order among themselves.
            const bool step = does == 3 || (does == 1 && i.operation <= op::ds_xor_b32);
            settles = (*open & 1 || (does & 1 && *open & 2)) && !(step && *open & 4);
            if (step) does |= 4;
        }
        if (settles) *open &= 8;
        if (does) *open = Both(*open, does);
        return settles;
    }
    static uint8_t Both(uint8_t a, uint8_t b) { return uint8_t(((a | b) & 11) | ((!(a & 3) || a & 4) && (!(b & 3) || b & 4) ? (a | b) & 4 : 0)); }
    void FindUnsettled() {
        unsettled.assign(p.blocks.size(), 0);
        for (bool changed = true; changed;) {
            changed = false;
            for (const uint32_t b : p.order) {
                uint8_t open = unsettled[b];
                for (uint32_t n = p.blocks[b].first; n < p.blocks[b].last; n++) Settles(p.instructions[n], &open);
                if (p.blocks[b].together) open &= 8; // for_any() has barriers
                for (const int32_t to : {p.blocks[b].next, p.blocks[b].target})
                    if (to >= 0 && Both(unsettled[size_t(to)], open) != unsettled[size_t(to)]) unsettled[size_t(to)] = Both(unsettled[size_t(to)], open), changed = true;
            }
        }
    }

    // --- Vector operations ----------------------------------------------------------------------------

    void VectorCompare(const Instruction &i) {
        const uint32_t kind = i.operation & 0xE0, how = i.operation & 15;
        static const char *const kWhole[] = {"", " < ", " == ", " <= ", " > ", " != ", " >= ", ""};
        std::string value;
        if (kind == op::kCompareF32 || kind == op::kSignalF32) {
            const std::string a = Float(i.from[0]), b = Float(i.from[1]);
            switch (how) {
            case 0: value = "false"; break;
            case 5: value = a + " < " + b + " || " + a + " > " + b; break; // unlike !=, not if one is no number
            case 7: value = "!isnan(" + a + ") && !isnan(" + b + ")"; break;
            case 8: value = "isnan(" + a + ") || isnan(" + b + ")"; break;
            case 9: value = "!(" + a + " >= " + b + ")"; break;
            case 10: value = "!(" + a + " < " + b + " || " + a + " > " + b + ")"; break;
            case 11: value = "!(" + a + " > " + b + ")"; break;
            case 12: value = "!(" + a + " <= " + b + ")"; break;
            case 13: value = a + " != " + b; break;
            case 14: value = "!(" + a + " < " + b + ")"; break;
            case 15: value = "true"; break;
            default: value = a + kWhole[how] + b;
            }
        } else if ((kind == op::kCompareI32 || kind == op::kCompareU32) && how < 8) {
            const bool is_signed = kind == op::kCompareI32;
            value = how == 0 ? "false" : how == 7 ? "true" : is_signed ? Int(i.from[0]) + kWhole[how] + Int(i.from[1]) : Uint(i.from[0]) + kWhole[how] + Uint(i.from[1]);
        } else {
            Fail("a comparison that is not known here");
        }
        if (!On()) value = MaskText({.kind = Operand::kScalar, .index = kExecLo}) + " && (" + value + ")";
        SetK(i.to_scalar.index, value);
        if (i.operation & 0x10) {
            SetK(kExecLo, "k" + std::to_string(i.to_scalar.index)); // it is only set where EXEC was
            if (i.to_scalar.index == kExecLo) Fail("a comparison into EXEC alone");
        }
    }

    void Carry(const Instruction &i, const std::string &value, const std::string &carry) {
        // Before the result, which may go where an operand is.
        const std::string on = On() ? "" : MaskText({.kind = Operand::kScalar, .index = kExecLo}) + " && ";
        const uint32_t to = i.to_scalar.index;
        piece.text += "{ uint result = " + value + ";\n";
        const std::string guard = On() ? "" : "if (on) ";
        SetK(to, on.empty() ? carry : on + "(" + carry + ")");
        piece.text += guard;
        SetV(i.to.index, "result");
        piece.vector = false; // the mask is written for all threads
        piece.text += "}\n";
    }

    std::string Lanes(const Operand &mask, bool high, const std::string &sum) {
        if (mask.kind == Operand::kScalar && mask.index == (high ? kExecHi : kExecLo)) {
            // How many threads before this one run: what an append of the whole wave leaves to do.
            // Here each thread appends for itself.
            return p.appends ? sum : Fail("counts the threads that run");
        }
        if (mask.kind != Operand::kConstant || mask.value != ~0u) return Fail("counts the threads of a mask");
        if (stage() != Stage::kCompute) return sum; // see MemoryWords()
        return sum + (high ? " + (" + Lane() + " > 32u ? " + Lane() + " - 32u : 0u)" : " + min(" + Lane() + ", 32u)");
    }

    void Vector(const Instruction &i) {
        const Operand &a = i.from[0], &b = i.from[1], &c = i.from[2];
        const auto f = [&](const Operand &o) { return Float(o); };
        const auto u = [&](const Operand &o) { return Uint(o); };
        const auto s = [&](const Operand &o) { return Int(o); };
        const auto set = [&](const std::string &value) { SetV(i.to.index, value); };
        const auto real = [&](const std::string &value) { SetFloat(i, value); };
        const auto low24 = [&](const Operand &o) { return o.kind == Operand::kConstant ? Number(o.value & 0xFFFFFF) : "(" + u(o) + " & 16777215u)"; };
        const auto high24 = [&](const Operand &o) { return "extract_bits(" + s(o) + ", 0u, 24u)"; };
        const auto shift = [&](const Operand &o) { return o.kind == Operand::kConstant ? Number(o.value & 31) : "(" + u(o) + " & 31u)"; };
        const auto call = [&](const char *name, const std::string &x, const std::string &y) { return std::string(name) + "(" + x + ", " + y + ")"; };

        if (i.format == Format::kVop1) {
            switch (i.operation) {
            case op::v_nop: case op::v_clrexcp: return;
            case op::v_mov_b32: return i.clamp || i.scale ? real(f(a)) : set(u(a));
            case op::v_readfirstlane_b32: return SetS(i.to.index, u(a));
            case op::v_cvt_f32_i32: return real("float(" + s(a) + ")");
            case op::v_cvt_f32_u32: return real("float(" + u(a) + ")");
            case op::v_cvt_u32_f32: return set("uint(" + f(a) + ")");
            case op::v_cvt_i32_f32: return set("uint(int(" + f(a) + "))");
            case op::v_cvt_f16_f32: return set("as_type<uint>(half2(half(" + f(a) + "), 0.0h))");
            case op::v_cvt_f32_f16: return real("float(as_type<half2>(" + Bits(a) + ").x)");
            case op::v_cvt_rpi_i32_f32: return set("uint(int(floor(" + f(a) + " + 0.5f)))");
            case op::v_cvt_flr_i32_f32: return set("uint(int(floor(" + f(a) + ")))");
            case op::v_cvt_off_f32_i4: return real("float(extract_bits(" + s(a) + ", 0u, 4u)) * 0.0625f");
            case op::v_cvt_f32_ubyte0: case op::v_cvt_f32_ubyte1: case op::v_cvt_f32_ubyte2: case op::v_cvt_f32_ubyte3:
                return real("float(extract_bits(" + u(a) + ", " + Number(8u * (i.operation - op::v_cvt_f32_ubyte0)) + ", 8u))");
            case op::v_fract_f32: return real("fract(" + f(a) + ")");
            case op::v_trunc_f32: return real("trunc(" + f(a) + ")");
            case op::v_ceil_f32: return real("ceil(" + f(a) + ")");
            case op::v_rndne_f32: return real("rint(" + f(a) + ")");
            case op::v_floor_f32: return real("floor(" + f(a) + ")");
            case op::v_exp_f32: case op::v_exp_legacy_f32: return real("exp2(" + f(a) + ")");
            case op::v_log_f32: case op::v_log_legacy_f32: return real("log2(" + f(a) + ")");
            case op::v_log_clamp_f32: return real("max(log2(" + f(a) + "), -3.40282347e+38f)");
            // The console's are not exact either; an exact division takes nine times as long.
            case op::v_rcp_f32: case op::v_rcp_iflag_f32: return real("fast::divide(1.0f, " + f(a) + ")");
            case op::v_rcp_clamp_f32: return real("clamp(fast::divide(1.0f, " + f(a) + "), -3.40282347e+38f, 3.40282347e+38f)");
            case op::v_rcp_legacy_f32: return real("(" + f(a) + " == 0.0f ? 0.0f : fast::divide(1.0f, " + f(a) + "))");
            case op::v_rsq_f32: return real("rsqrt(" + f(a) + ")");
            case op::v_rsq_clamp_f32: return real("min(rsqrt(" + f(a) + "), 3.40282347e+38f)");
            case op::v_rsq_legacy_f32: return real("(" + f(a) + " == 0.0f ? 0.0f : rsqrt(" + f(a) + "))");
            case op::v_sqrt_f32: return real("sqrt(" + f(a) + ")");
            case op::v_sin_f32: return real("sin(" + f(a) + " * 6.28318548f)");
            case op::v_cos_f32: return real("cos(" + f(a) + " * 6.28318548f)");
            case op::v_not_b32: return set("~" + u(a));
            case op::v_bfrev_b32: return set("reverse_bits(" + u(a) + ")");
            case op::v_ffbh_u32: return set("(" + u(a) + " ? clz(" + u(a) + ") : ~0u)");
            case op::v_ffbl_b32: return set("(" + u(a) + " ? ctz(" + u(a) + ") : ~0u)");
            case op::v_frexp_exp_i32_f32: return set("uint(" + f(a) + " == 0.0f ? 0 : ilogb(" + f(a) + ") + 1)");
            case op::v_movrels_b32: {
                // One of the registers from this one on, by M0. The programs' arrays are small.
                const std::string at = S(kM0);
                std::string value = "0u";
                for (uint32_t k = std::min(16u, 256u - a.index); k-- > 0;) value = at + " == " + Number(k) + " ? " + V(a.index + k) + " : " + value;
                return set(value);
            }
            default: return void(Fail("an operation that is not known here"));
            }
        }
        if (i.format == Format::kVop2) {
            switch (i.operation) {
            case op::v_cndmask_b32: {
                const std::string k = MaskText(c);
                if (a.negative || a.absolute || b.negative || b.absolute || i.clamp || i.scale) return real(k + " ? " + f(b) + " : " + f(a));
                return set(k + " ? " + u(b) + " : " + u(a));
            }
            case op::v_readlane_b32: {
                if (stage() != Stage::kCompute) return void(Fail("reads a register of a certain thread"));
                Exchange(u(a), "(index & ~63u) + (" + u(b) + " & 63u)");
                SetS(i.to.index, "got");
                piece.text += "}\n";
                return;
            }
            case op::v_add_f32: return real(f(a) + " + " + f(b));
            case op::v_sub_f32: return real(f(a) + " - " + f(b));
            case op::v_subrev_f32: return real(f(b) + " - " + f(a));
            case op::v_mul_f32: return real(f(a) + " * " + f(b));
            case op::v_mul_legacy_f32: return real("(" + f(a) + " == 0.0f || " + f(b) + " == 0.0f ? 0.0f : " + f(a) + " * " + f(b) + ")");
            case op::v_mac_f32: return real("fma(" + f(a) + ", " + f(b) + ", F(" + V(i.to.index) + "))");
            case op::v_mac_legacy_f32: return real("(" + f(a) + " == 0.0f || " + f(b) + " == 0.0f ? 0.0f : " + f(a) + " * " + f(b) + ") + F(" + V(i.to.index) + ")");
            case op::v_madmk_f32: case op::v_madak_f32: return real("fma(" + f(a) + ", " + f(b) + ", " + f(c) + ")");
            case op::v_mul_i32_i24: return set("uint(" + high24(a) + " * " + high24(b) + ")");
            case op::v_mul_u32_u24: return set(low24(a) + " * " + low24(b));
            case op::v_mul_hi_i32_i24: return set("uint(mulhi(" + high24(a) + ", " + high24(b) + "))");
            case op::v_mul_hi_u32_u24: return set("mulhi(" + low24(a) + ", " + low24(b) + ")");
            case op::v_min_f32: case op::v_min_legacy_f32: return real(call("fmin", f(a), f(b)));
            case op::v_max_f32: case op::v_max_legacy_f32: return real(call("fmax", f(a), f(b)));
            case op::v_min_i32: return set("uint(" + call("min", s(a), s(b)) + ")");
            case op::v_max_i32: return set("uint(" + call("max", s(a), s(b)) + ")");
            case op::v_min_u32: return set(call("min", u(a), u(b)));
            case op::v_max_u32: return set(call("max", u(a), u(b)));
            case op::v_lshr_b32: return set(u(a) + " >> " + shift(b));
            case op::v_lshrrev_b32: return set(u(b) + " >> " + shift(a));
            case op::v_ashr_i32: return set("uint(" + s(a) + " >> " + shift(b) + ")");
            case op::v_ashrrev_i32: return set("uint(" + s(b) + " >> " + shift(a) + ")");
            case op::v_lshl_b32: return set(u(a) + " << " + shift(b));
            case op::v_lshlrev_b32: return set(u(b) + " << " + shift(a));
            case op::v_and_b32: return set(u(a) + " & " + u(b));
            case op::v_or_b32: return set(u(a) + " | " + u(b));
            case op::v_xor_b32: return set(u(a) + " ^ " + u(b));
            case op::v_bfm_b32: return set("((1u << " + shift(a) + ") - 1u) << " + shift(b));
            case op::v_bcnt_u32_b32: return set("popcount(" + u(a) + ") + " + u(b));
            case op::v_mbcnt_lo_u32_b32: return set(Lanes(a, false, u(b)));
            case op::v_mbcnt_hi_u32_b32: return set(Lanes(a, true, u(b)));
            case op::v_add_i32: return Carry(i, u(a) + " + " + u(b), "result < " + u(a));
            case op::v_sub_i32: return Carry(i, u(a) + " - " + u(b), u(b) + " > " + u(a));
            case op::v_subrev_i32: return Carry(i, u(b) + " - " + u(a), u(a) + " > " + u(b));
            case op::v_addc_u32: {
                const std::string k = MaskText(c);
                return Carry(i, u(a) + " + " + u(b) + " + uint(" + k + ")", k + " ? result <= " + u(a) + " : result < " + u(a));
            }
            case op::v_subb_u32: {
                const std::string k = MaskText(c);
                return Carry(i, u(a) + " - " + u(b) + " - uint(" + k + ")", k + " ? " + u(b) + " >= " + u(a) + " : " + u(b) + " > " + u(a));
            }
            case op::v_ldexp_f32: return real("ldexp(" + f(a) + ", " + s(b) + ")");
            case op::v_cvt_pknorm_i16_f32: return set("pack_float_to_snorm2x16(float2(" + f(a) + ", " + f(b) + "))");
            case op::v_cvt_pknorm_u16_f32: return set("pack_float_to_unorm2x16(float2(" + f(a) + ", " + f(b) + "))");
            case op::v_cvt_pkrtz_f16_f32: {
                const int32_t place = int32_t(&i - p.instructions.data());
                const std::string pair = "float2(" + f(a) + ", " + f(b) + ")";
                if (!packed.count(place)) return set("pack_down(" + pair + ")");
                piece.text += "h" + std::to_string(place) + " = " + pair + ";\n";
                return set("pack_down(h" + std::to_string(place) + ")");
            }
            case op::v_cvt_pk_u16_u32: return set("min(" + u(a) + ", 65535u) | (min(" + u(b) + ", 65535u) << 16)");
            case op::v_cvt_pk_i16_i32: return set("(uint(clamp(" + s(a) + ", -32768, 32767)) & 65535u) | (uint(clamp(" + s(b) + ", -32768, 32767)) << 16)");
            default: return void(Fail("an operation that is not known here"));
            }
        }
        const auto clamp3 = [&](const std::string &x, const std::string &y, const std::string &z) { return "max(min(" + x + ", " + y + "), min(max(" + x + ", " + y + "), " + z + "))"; };
        const auto cube = [&](const char *name) { return real(std::string(name) + "(float3(" + f(a) + ", " + f(b) + ", " + f(c) + "))"); };
        switch (i.operation) {
        case op::v_mad_f32: case op::v_fma_f32: return real("fma(" + f(a) + ", " + f(b) + ", " + f(c) + ")");
        case op::v_mad_legacy_f32: return real("(" + f(a) + " == 0.0f || " + f(b) + " == 0.0f ? 0.0f : " + f(a) + " * " + f(b) + ") + " + f(c));
        case op::v_mad_i32_i24: return set("uint(" + high24(a) + " * " + high24(b) + ") + " + u(c));
        case op::v_mad_u32_u24: return set(low24(a) + " * " + low24(b) + " + " + u(c));
        case op::v_cubeid_f32: return cube("cube_face");
        case op::v_cubesc_f32: return cube("cube_s");
        case op::v_cubetc_f32: return cube("cube_t");
        case op::v_cubema_f32: return cube("cube_axis");
        case op::v_bfe_u32: case op::v_bfe_i32: {
            const std::string value = i.operation == op::v_bfe_i32 ? s(a) : u(a), at = shift(b), count = shift(c);
            std::string bits = "extract_bits(" + value + ", " + at + ", min(" + count + ", 32u - " + at + "))";
            if (b.kind == Operand::kConstant && c.kind == Operand::kConstant)
                bits = "extract_bits(" + value + ", " + at + ", " + Number(std::min(c.value & 31, 32 - (b.value & 31))) + ")";
            return set(i.operation == op::v_bfe_i32 ? "uint(" + bits + ")" : bits);
        }
        case op::v_bfi_b32: return set("(" + u(a) + " & " + u(b) + ") | (~" + u(a) + " & " + u(c) + ")");
        case op::v_alignbit_b32: return set("uint(((ulong(" + u(a) + ") << 32) | ulong(" + u(b) + ")) >> " + shift(c) + ")");
        case op::v_min3_f32: return real("fmin(fmin(" + f(a) + ", " + f(b) + "), " + f(c) + ")");
        case op::v_max3_f32: return real("fmax(fmax(" + f(a) + ", " + f(b) + "), " + f(c) + ")");
        case op::v_min3_i32: return set("uint(min(min(" + s(a) + ", " + s(b) + "), " + s(c) + "))");
        case op::v_max3_i32: return set("uint(max(max(" + s(a) + ", " + s(b) + "), " + s(c) + "))");
        case op::v_min3_u32: return set("min(min(" + u(a) + ", " + u(b) + "), " + u(c) + ")");
        case op::v_max3_u32: return set("max(max(" + u(a) + ", " + u(b) + "), " + u(c) + ")");
        case op::v_med3_f32: return real(Middle(i));
        case op::v_med3_i32: return set("uint(" + clamp3(s(a), s(b), s(c)) + ")");
        case op::v_med3_u32: return set(clamp3(u(a), u(b), u(c)));
        case op::v_sad_u32: {
            if (b.kind == Operand::kConstant && !b.value) return set(u(a) + " + " + u(c));
            return set("absdiff(" + u(a) + ", " + u(b) + ") + " + u(c));
        }
        case op::v_mul_lo_u32: case op::v_mul_lo_i32: return set(u(a) + " * " + u(b));
        case op::v_mul_hi_u32: return set("mulhi(" + u(a) + ", " + u(b) + ")");
        case op::v_mul_hi_i32: return set("uint(mulhi(" + s(a) + ", " + s(b) + "))");
        case op::v_mad_u64_u32: {
            std::string more = "ulong(" + u(c) + ")";
            if (c.kind == Operand::kVector) more = "((ulong(" + V(c.index + 1u) + ") << 32) | " + more + ")";
            else if (c.kind != Operand::kConstant) return void(Fail("an operand of 64 bits"));
            piece.text += "{ ulong wide = ulong(" + u(a) + ") * ulong(" + u(b) + ");\nulong sum = wide + " + more + ";\n";
            const std::string on = On() ? "" : "if (on) ";
            SetK(i.to_scalar.index, (On() ? "" : MaskText({.kind = Operand::kScalar, .index = kExecLo}) + " && ") + std::string("sum < wide"));
            piece.text += on, SetV(i.to.index, "uint(sum)");
            piece.text += on, SetV(i.to.index + 1u, "uint(sum >> 32)");
            piece.vector = false;
            piece.text += "}\n";
            return;
        }
        case op::v_lshl_b64: case op::v_lshr_b64: {
            if (a.kind != Operand::kVector) return void(Fail("an operand of 64 bits"));
            piece.text += "{ ulong wide = ((ulong(" + V(a.index + 1u) + ") << 32) | ulong(" + V(a.index) + "))" + (i.operation == op::v_lshl_b64 ? " << (" : " >> (") + u(b) + " & 63u);\n";
            SetV(i.to.index, "uint(wide)"), SetV(i.to.index + 1u, "uint(wide >> 32)");
            piece.text += "}\n";
            return;
        }
        default: return void(Fail("an operation that is not known here"));
        }
    }
    // The middle of three: with two constants, a clamp.
    std::string Middle(const Instruction &i) {
        std::vector<float> constants;
        std::string value;
        for (const Operand &o : i.from) {
            uint32_t bits;
            if (p.IsConstant(p.WordOf(o, facts), &bits)) {
                float x;
                memcpy(&x, &bits, 4);
                constants.push_back(o.negative ? -(o.absolute ? std::abs(x) : x) : o.absolute ? std::abs(x) : x);
            } else {
                value = Float(o);
            }
        }
        if (constants.size() == 2 && !value.empty()) {
            uint32_t low, high;
            const float least = std::min(constants[0], constants[1]), most = std::max(constants[0], constants[1]);
            memcpy(&low, &least, 4), memcpy(&high, &most, 4);
            if (least == 0 && most == 1) return "saturate(" + value + ")";
            return "clamp(" + value + ", " + FloatText(low) + ", " + FloatText(high) + ")";
        }
        const std::string a = Float(i.from[0]), b = Float(i.from[1]), c = Float(i.from[2]);
        return "middle(" + a + ", " + b + ", " + c + ")";
    }

    // --- Attributes and exports -----------------------------------------------------------------------

    void Interpolate(const Instruction &i) {
        if (!pixels()) return void(Fail("reads attributes"));
        const State::Input &in = state.inputs[std::min<uint32_t>(i.attribute, 31)];
        if (i.operation == op::v_interp_p1_f32) {
            if (facts.value[i.from[0].index] != -1 - int32_t(i.from[0].index)) Fail("interpolates with numbers of its own");
            return; // V_INTERP_P2 does all of it
        }
        if (in.constant) {
            const bool one = i.channel == 3 ? in.constant == 2 || in.constant == 4 : in.constant >= 3;
            return SetV(i.to.index, one ? "1065353216u" : "0u");
        }
        bool flat = in.flat;
        if (i.operation == op::v_interp_mov_f32) {
            if (i.from[0].index != 2 && !in.flat) return void(Fail("reads the difference of two corners"));
            if (i.from[0].index != 2) return SetV(i.to.index, "0u"); // between equal corners
            flat = true;
        } else if (const int32_t v = facts.value[i.from[0].index]; v != -1 - int32_t(i.from[0].index)) {
            return void(Fail("interpolates with numbers of its own"));
        } else if (Barycentric(i.from[0].index) >= 4) {
            linear[in.from] = true;
        }
        const auto [known, added] = inputs.try_emplace(in.from, flat);
        if (!added && known->second != flat) Fail("reads an attribute both flat and not");
        SetV(i.to.index, "U(in.a" + std::to_string(in.from) + "." + kChannels[i.channel] + ")");
    }
    std::bitset<32> linear;

    static uint32_t ExportRegister(const Instruction &i, uint32_t c) { return c == 0 ? i.data : c == 1 ? i.address : c == 2 ? i.resource : i.sampler; }
    void Export(const Instruction &i) {
        const auto component = [&](uint32_t c) { return "F(" + V(ExportRegister(i, c)) + ")"; };
        // Two halves in each of the first two registers. As floats, or before they were packed.
        const auto half = [&](uint32_t c) {
            const uint32_t r = ExportRegister(i, c / 2);
            const int32_t from = facts.value[r];
            const char *const channel = kChannels[c & 1];
            if (from >= 0 && from < kMeets && packed.count(from / 16)) {
                V(r); // so that nothing changes the order
                return "h" + std::to_string(from / 16) + "." + channel;
            }
            return "float(as_type<half2>(" + V(r) + ")." + channel + ")";
        };
        if (i.target >= 32) {
            const uint32_t at = i.target - 32;
            if (std::find(parameters.begin(), parameters.end(), at) == parameters.end()) parameters.push_back(at);
            piece.vector = true;
            for (uint32_t c = 0; c < 4; c++)
                if (i.mask >> c & 1) piece.text += "out.a" + std::to_string(at) + "." + kChannels[c] + " = " + (i.compressed ? half(c) : component(c)) + ";\n";
            return;
        }
        if (i.target >= 12) {
            if (i.target != 12) return void(Fail("a position export that is not known here"));
            gives_position = true;
            piece.vector = true;
            piece.text += "out.position = float4(" + component(0) + ", " + component(1) + ", " + component(2) + ", " + component(3) + ");\n";
            return;
        }
        if (!pixels()) return void(Fail("a pixel export"));
        if (i.valid_mask || i.done) {
            // Threads whose bit is not set here give no pixel.
            const Mask on = facts.mask[kExecLo / 2];
            piece.text += on == Mask::kAll || on == Mask::kYes ? "live = true;\n" : "live = live || " + MaskText({.kind = Operand::kScalar, .index = kExecLo}) + ";\n";
        }
        if (i.target == 9 || !i.mask) return;
        const std::string guard = On() ? "" : "if (" + MaskText({.kind = Operand::kScalar, .index = kExecLo}) + ") ";
        if (i.target == 8) {
            if (i.mask & 1 && state.depth) writes_depth = true, piece.text += guard + "out.depth = " + component(0) + ";\n";
            if (i.mask & 14) Fail("exports stencil or coverage");
            return;
        }
        const State::Color &color = state.colors[i.target];
        if (i.target > 7 || color.kind == NumberKind::kNone) return;
        colors[i.target] = true;
        std::string value[4];
        for (uint32_t c = 0; c < 4; c++) {
            const bool given = i.compressed ? i.mask >> c & 1 : i.mask >> c & 1;
            if (!given) continue;
            const std::string r = i.compressed ? "" : V(ExportRegister(i, c));
            if (color.kind == NumberKind::kFloat) {
                if (!i.compressed) value[c] = "F(" + r + ")";
                else if (color.packing == 5 || color.packing == 6)
                    value[c] = std::string("unpack_") + (color.packing == 5 ? "unorm" : "snorm") + "2x16_to_float(" + V(ExportRegister(i, c / 2)) + ")." + kChannels[c & 1];
                else value[c] = half(c);
                // To 8 bits Metal rounds halves up, the console down.
                if (color.rounds) value[c] += " - 7.84313716e-06f";
            } else if (i.compressed) {
                const std::string both = V(ExportRegister(i, c / 2));
                value[c] = color.kind == NumberKind::kSint ? "extract_bits(I(" + both + "), " + Number((c & 1) * 16) + ", 16u)" : "extract_bits(" + both + ", " + Number((c & 1) * 16) + ", 16u)";
            } else {
                value[c] = color.kind == NumberKind::kSint ? "I(" + r + ")" : r;
            }
        }
        static const uint8_t kSwaps[4][4] = {{0, 1, 2, 3}, {2, 1, 0, 3}, {3, 2, 1, 0}, {1, 2, 3, 0}};
        for (uint32_t c = 0; c < 4; c++) {
            std::string from = value[kSwaps[color.swap & 3][c]];
            // Packing leaves what is too bright at the largest half. Metal would make infinity of it,
            // and a blur spreads that over the picture.
            if (i.compressed && color.small && !from.empty()) {
                const std::string most = color.small == 1 ? "65504.0f" : c == 2 ? "64512.0f" : "65024.0f";
                from = "(" + from + " > " + most + " ? " + most + " : " + from + ")";
            }
            if (!from.empty()) piece.text += guard + "out.c" + std::to_string(i.target) + "." + kChannels[c] + " = " + from + ";\n";
        }
    }
    bool writes_depth = false;

    // The console has a ring in memory for them.
    void Factors(const Instruction &i, uint32_t operation) {
        const uint32_t count = operation == op::buffer_store_dword ? 1 : operation == op::buffer_store_dwordx2 ? 2 : operation == op::buffer_store_dwordx3 ? 3 : 4;
        piece.vector = true;
        for (uint32_t c = 0; c < count; c++) piece.text += "factor[" + std::to_string(uint32_t(i.offset) / 4 + c) + "] = " + "F(" + V(i.data + c) + ");\n";
    }

    // --- The program ----------------------------------------------------------------------------------

    void One(const Instruction &i, uint32_t n) {
        now = &i;
        piece = {};
        switch (i.format) {
        case Format::kSop2: OnPairs(i) ? ScalarPairs(i, n) : Scalar2(i, n); break;
        case Format::kSop1: OnPairs(i) ? ScalarPairs(i, n) : Scalar1(i, n); break;
        case Format::kSopk: ScalarK(i, n); break;
        case Format::kSopc: Compare(i, n); break;
        case Format::kSopp:
            if (i.operation == op::s_barrier) {
                waits = true;
                piece.text = "threadgroup_barrier(mem_flags::mem_threadgroup | mem_flags::mem_device | mem_flags::mem_texture);\n";
                piece.scalars_read.set(), piece.scalars_written.set(); // nothing goes past it
            } else if (i.operation > op::s_endpgm && i.operation != op::s_waitcnt && i.operation > op::s_cbranch_execnz && i.operation < op::s_icache_inv &&
                       i.operation != op::s_sleep && i.operation != op::s_setprio) {
                Fail("an operation that is not known here");
            }
            break;
        case Format::kSmrd: ScalarLoad(i, n); break;
        case Format::kVopc: VectorCompare(i); break;
        case Format::kVop1: case Format::kVop2: case Format::kVop3: Vector(i); break;
        case Format::kVintrp: Interpolate(i); break;
        case Format::kDs: Shared(i); break;
        case Format::kMubuf: case Format::kMtbuf: BufferAccess(i, n); break;
        case Format::kMimg: Image(i, n); break;
        case Format::kExp: Export(i); break;
        default: Fail("an instruction that is not known here");
        }
        now = nullptr;
    }

    std::string BlockText(uint32_t b) {
        facts = p.blocks[b].start;
        uint8_t open = unsettled[b];
        std::string text;
        Piece group; // vector operations that wait to be put behind one `if (on)`
        const auto close = [&] {
            if (!group.text.empty()) text += "if (on) {\n" + group.text + "}\n";
            group = {};
        };
        if (!b)
            for (uint32_t r = 0; r < p.start.user_scalars; r++)
                if (const int32_t w = facts.word[r]; w >= 0 && p.escapes[size_t(w)]) scalars[r] = true, text += "s" + std::to_string(r) + " = " + Word(w) + ";\n";
        for (uint32_t n = p.blocks[b].first; n < p.blocks[b].last; n++) {
            const Instruction &i = p.instructions[n];
            if (Settles(i, &open)) {
                close();
                text += i.format == Format::kMimg ? "threadgroup_barrier(mem_flags::mem_texture);\n" : "threadgroup_barrier(mem_flags::mem_threadgroup);\n";
                waits = true;
            }
            One(i, n);
            const Mask on = facts.mask[kExecLo / 2];
            if (!piece.text.empty() && !(piece.vector && on == Mask::kNo)) {
                if (piece.vector && on == Mask::kUnknown) {
                    piece.scalars_read[kExecLo] = true;
                    group.text += piece.text;
                    group.scalars_read |= piece.scalars_read, group.scalars_written |= piece.scalars_written;
                    group.vectors_read |= piece.vectors_read, group.vectors_written |= piece.vectors_written;
                } else {
                    // It may go before the group if neither needs the other.
                    const bool free = (piece.scalars_written & (group.scalars_read | group.scalars_written)).none() && (piece.scalars_read & group.scalars_written).none() &&
                                      (piece.vectors_written & (group.vectors_read | group.vectors_written)).none() && (piece.vectors_read & group.vectors_written).none();
                    if (!free) close();
                    text += piece.text;
                }
            }
            p.Step(i, &facts);
        }
        close();
        return text;
    }
    std::string Condition(uint32_t b) {
        facts = p.blocks[b].start;
        for (uint32_t n = p.blocks[b].first; n < p.blocks[b].last; n++) p.Step(p.instructions[n], &facts);
        const Instruction &i = p.instructions[p.blocks[b].last - 1];
        now = &i;
        std::string value;
        bool wanted = true;
        switch (i.operation) {
        case op::s_cbranch_scc0: wanted = false; [[fallthrough]];
        case op::s_cbranch_scc1: value = "scc"; break;
        case op::s_cbranch_vccz: wanted = false; [[fallthrough]];
        case op::s_cbranch_vccnz: {
            const Operand vcc = {.kind = Operand::kScalar, .index = kVccLo};
            if (IsMask(facts.mask[kVccLo / 2])) value = MaskText(vcc);
            else value = "(" + S(kVccLo) + " | " + S(kVccHi) + ") != 0u";
            break;
        }
        case op::s_cbranch_execz: wanted = false; [[fallthrough]];
        default: value = MaskText({.kind = Operand::kScalar, .index = kExecLo});
        }
        now = nullptr;
        if (value == "true" || value == "false") return (value == "true") == wanted ? "true" : "";
        if (p.blocks[b].together) value = "for_any(" + value + ", part, parts, of_parts)", asks = waits = true;
        return wanted ? value : value.find(' ') == std::string::npos || p.blocks[b].together ? "!" + value : "!(" + value + ")";
    }

    void FindPacked() {
        if (!pixels() && stage() != Stage::kVertex) return;
        for (const uint32_t b : p.order) {
            Facts f = p.blocks[b].start;
            for (uint32_t n = p.blocks[b].first; n < p.blocks[b].last; p.Step(p.instructions[n++], &f)) {
                const Instruction &i = p.instructions[n];
                if (i.format != Format::kExp || !i.compressed) continue;
                for (uint32_t c = 0; c < 2; c++) {
                    const Instruction *from = Definition(f.value[ExportRegister(i, c)]);
                    if (from && Is(*from, Format::kVop2, op::v_cvt_pkrtz_f16_f32)) packed.insert(int32_t(from - p.instructions.data()));
                }
            }
        }
    }

    std::string TextureType(size_t resource) const {
        const Resource &r = p.resources[resource];
        const uint32_t s = shape[shape_at[resource]];
        const auto view = gcn::View(s & 3);
        const auto kind = NumberKind(s >> 2 & 3);
        if (r.compares) return view == gcn::View::k2DArray ? "depth2d_array<float>" : "depth2d<float>";
        const std::string type = view == gcn::View::k3D ? "texture3d<" : view == gcn::View::k2DArray ? "texture2d_array<" : view == gcn::View::kCubeArray ? "texturecube_array<" : "texture2d<";
        return type + (kind == NumberKind::kUint ? "uint" : kind == NumberKind::kSint ? "int" : "float") + (r.storage ? r.read ? ", access::read_write>" : ", access::write>" : ">");
    }

    void Places() {
        size_t at = 0;
        for (const Resource &r : p.resources) {
            shape_at.push_back(uint32_t(at));
            at += r.kind == Resource::kConstants ? 0 : r.kind == Resource::kBuffer && r.formatted ? 2 : 1;
        }
        int buffers = 1, textures = 0, samplers = 0; // buffer 0 is the table
        for (const Resource &r : p.resources)
            out.slots.push_back(int8_t(r.kind == Resource::kImage ? textures++ : r.kind == Resource::kSampler ? samplers++ : buffers++));
        out.buffers = uint8_t(buffers);
        if (samplers > 16) Fail("more than 16 samplers");
        if (textures > 128) Fail("too many pictures");
    }

    // Arguments of the function and of what it calls.
    struct Arguments {
        std::string with_places, plain, names;
        void Add(const std::string &type, const std::string &name, const std::string &place) {
            const char *between = names.empty() ? "" : ", ";
            with_places += between + type + name + " [[" + place + "]]";
            plain += between + type + name;
            names += between + name;
        }
    };

    std::string PixelStart() {
        std::string text;
        uint32_t at = 0;
        const auto set = [&](const std::string &value) {
            if (vectors[at]) text += "v" + std::to_string(at) + " = " + value + ";\n";
            at++;
        };
        for (uint32_t bit = 0; bit < 16; bit++) {
            if (!(p.start.pixel_inputs >> bit & 1)) continue;
            if (bit < 7) {
                if (uses_barycentric && bit != 3) set("U(corners.y)"), set("U(corners.z)");
                else at += bit == 3 ? 3 : 2;
                continue;
            }
            if (bit == 7) at++;
            else if (bit < 12) {
                if (vectors[at]) uses_position = true;
                set(bit == 11 ? "U(fast::divide(1.0f, position.w))" : std::string("U(position.") + kChannels[bit - 8] + ")");
            } else if (bit == 12) {
                if (vectors[at]) uses_front = true;
                set("(front ? ~0u : 0u)");
            } else if (bit == 13) set("0u"); // sample and layer
            else if (bit == 14) set("1u");   // coverage
            else {
                if (vectors[at]) uses_position = true;
                set("(uint(position.x) & 65535u) | (uint(position.y) << 16)");
            }
        }
        return text;
    }

    void Finish(std::string body) {
        Arguments a;
        std::string types, start, end;
        const std::string number_type = "constant uint *";
        const bool instances = stage() == Stage::kVertex || stage() == Stage::kDomain;

        // Values that registers start with.
        const auto begins = [&](uint32_t r, const std::string &value) {
            if (vectors[r]) start += "v" + std::to_string(r) + " = " + value + ";\n";
        };
        if (pixels()) start += PixelStart();
        if (stage() == Stage::kVertex || stage() == Stage::kLocal)
            begins(0, "vertex_number"), begins(1, stage() == Stage::kLocal ? "in_group" : "instance"), begins(2, "instance"), begins(3, "instance");
        if (stage() == Stage::kDomain) begins(0, "U(where.x)"), begins(1, "U(where.y)"), begins(2, "patch_number % draw.patches"), begins(3, "patch_number");
        if (stage() == Stage::kHull) begins(0, "patch_number"), begins(1, "patch_number % draw.patches");
        if (stage() == Stage::kCompute) {
            begins(0, "local.x"), begins(1, "local.y"), begins(2, "local.z");
            uint32_t s = p.start.user_scalars;
            for (uint32_t c = 0; c < 3; c++)
                if (p.start.group_scalars >> c & 1) {
                    if (scalars[s]) start += "s" + std::to_string(s) + " = group." + kChannels[c] + ";\n";
                    s++;
                }
        }

        // Where things are bound.
        if (p.numbers || !out.extras.empty()) out.numbers = 0, a.Add(number_type, "n", "buffer(0)");
        for (size_t n = 0; n < p.resources.size(); n++) {
            const Resource &r = p.resources[n];
            const std::string slot = std::to_string(out.slots[n]);
            switch (r.kind) {
            case Resource::kConstants:
                if (r.indexed) {
                    a.Add(number_type, "c" + slot, "buffer(" + slot + ")");
                } else {
                    types += "struct C" + slot + " { uint w[" + std::to_string(r.reach) + "]; };\n";
                    a.Add("constant C" + slot + " &", "c" + slot, "buffer(" + slot + ")");
                }
                break;
            case Resource::kBuffer: a.Add(r.written ? "device uint *" : "device const uint *", "b" + slot, "buffer(" + slot + ")"); break;
            case Resource::kImage: a.Add(TextureType(n) + " ", "t" + slot, "texture(" + slot + ")"); break;
            case Resource::kSampler: a.Add("sampler ", "p" + slot, "sampler(" + slot + ")"); break;
            }
        }
        const auto buffer = [&](int8_t *slot, const std::string &type, const std::string &name) {
            *slot = int8_t(out.buffers++);
            a.Add(type, name, "buffer(" + std::to_string(*slot) + ")");
        };
        if (out.shared == 0) buffer(&out.shared, "device atomic_uint *", "counters");
        const bool patches = GroupMemoryIsBuffer();
        if (patches) buffer(&out.group_memory, stage() == Stage::kDomain ? "device const uint *" : "device uint *", "all_memory");
        if (patches || (stage() == Stage::kVertex && state.rectangles)) {
            types += "struct DrawNumbers { uint index_bytes, first_vertex, first_instance, corners, patches, group_words; };\n";
            buffer(&out.draw_numbers, "constant DrawNumbers &", "draw");
        }
        if (stage() == Stage::kLocal || (stage() == Stage::kVertex && state.rectangles)) buffer(&out.indices, "device const ushort *", "indices");
        if (stage() == Stage::kHull) buffer(&out.factors, "device MTLTriangleTessellationFactorsHalf *", "factors");
        if (out.buffers > 31) Fail("more than 31 buffers");

        // Variables.
        std::string variables;
        const auto declare = [&](const char *type, const std::vector<std::string> &names, const char *value) {
            for (size_t n = 0; n < names.size(); n++) variables += (n % 16 ? ", " : (n ? std::string(";\n") : std::string()) + type + " ") + names[n] + " = " + value;
            if (!names.empty()) variables += ";\n";
        };
        std::vector<std::string> names;
        for (uint32_t r = 0; r < 256; r++)
            if (vectors[r]) names.push_back("v" + std::to_string(r));
        declare("uint", names, "0u");
        names.clear();
        for (uint32_t r = 0; r < kScalars; r++)
            if (scalars[r]) names.push_back("s" + std::to_string(r));
        declare("uint", names, "0u");
        names = {"scc"};
        for (uint32_t r = 0; r < kScalars / 2; r++)
            if (masks[r]) names.push_back("k" + std::to_string(r * 2));
        declare("bool", names, "false");
        variables += "bool on = true;\n";
        for (const int32_t h : packed) variables += "float2 h" + std::to_string(h) + " = 0.0f;\n";
        if (p.shares && pixels()) variables += "uint memory[" + std::to_string(MemoryWords()) + "] = {};\n";
        if (p.shares && patches)
            variables += std::string(stage() == Stage::kDomain ? "device const uint *" : "device uint *") + "memory = all_memory + patch_number / draw.patches * draw.group_words;\n";
        if (p.shares && stage() == Stage::kCompute) variables += "threadgroup uint memory[" + std::to_string(MemoryWords()) + "];\n";
        if (exchanges) variables += "threadgroup uint exchange[" + std::to_string(Threads()) + "];\n";
        if (asks) variables += "threadgroup uint of_parts[16];\n";

        std::string text = kPrelude;
        for (const Helper &h : kHelpers)
            if (body.find(std::string(h.name) + "(") != std::string::npos) text += h.text;

        if (pixels()) {
            // Threads that only stand in for a neighbour still go to the end.
            if (kills) end += "if (!live) discard_fragment();\n", out.discards = true;
            variables += "bool live = false;\n";
            std::string in, given;
            for (const auto &[at, flat] : inputs)
                in += "    float4 a" + std::to_string(at) + " [[user(locn" + std::to_string(at) + ")" + (flat ? ", flat" : linear[at] ? ", center_no_perspective" : "") + "]];\n";
            for (uint32_t c = 0; c < 8; c++)
                if (colors[c]) {
                    const NumberKind kind = state.colors[c].kind;
                    const std::string place = state.two_sources && c < 2 ? "color(0), index(" + std::to_string(c) + ")" : "color(" + std::to_string(c) + ")";
                    given += std::string("    ") + (kind == NumberKind::kUint ? "uint4" : kind == NumberKind::kSint ? "int4" : "float4") + " c" + std::to_string(c) + " [[" + place + "]];\n";
                }
            out.outputs = uint8_t(colors.to_ulong());
            if (writes_depth) given += "    float depth [[depth(any)]];\n";
            std::string more;
            if (!in.empty()) types += "struct main0_in\n{\n" + in + "};\n", more += "main0_in in [[stage_in]]";
            const auto also = [&](bool uses, const char *what) {
                if (uses) more += (more.empty() ? "" : ", ") + std::string(what);
            };
            also(uses_position, "float4 position [[position]]");
            also(uses_front, "bool front [[front_facing]]");
            also(uses_barycentric, "float3 corners [[barycentric_coord, center_perspective]]");
            if (!a.with_places.empty() && !more.empty()) more += ", ";
            if (!given.empty()) types += "struct main0_out\n{\n" + given + "};\n", variables += "main0_out out = {};\n", end += "return out;\n";
            text += types + (state.early_tests ? "[[early_fragment_tests]] " : "") + "fragment " + (given.empty() ? "void" : "main0_out") + " main0(" + more + a.with_places + ")\n{\n";
            text += variables + start + body + end + "}\n";
        } else if (instances) {
            std::sort(parameters.begin(), parameters.end());
            std::string given = "    float4 position [[position, invariant]];\n";
            for (const uint32_t at : parameters) given += "    float4 a" + std::to_string(at) + " [[user(locn" + std::to_string(at) + ")]];\n";
            if (state.points) given += "    float size [[point_size]];\n";
            types += "struct main0_out\n{\n" + given + "};\n";
            variables += "main0_out out = {};\n";
            if (state.points) end += "out.size = 1.0f;\n";
            if (state.pixel_positions) end += "out.position.xy = (out.position.xy * float2(" + window(0) + ", " + window(1) + ") + float2(" + window(2) + ", " + window(3) + ")) / 8192.0f - 1.0f;\n";
            if (!gives_position) Fail("gives no position");
            end += "return out;\n";
            const std::string between = a.names.empty() ? "" : ", ";
            const std::string all = variables + start + body + end + "}\n";
            if (stage() == Stage::kDomain) {
                text += types + "[[patch(triangle, 3)]] vertex main0_out main0(float3 where [[position_in_patch]], uint patch_number [[patch_id]], uint instance [[instance_id]]" + between + a.with_places + ")\n{\n" + all;
            } else if (state.rectangles) {
                text += types + "static main0_out corner(uint vertex_number, uint instance" + between + a.plain + ")\n{\n" + all;
                text += "vertex main0_out main0(uint number [[vertex_id]], uint instance [[instance_id]]" + between + a.with_places + ")\n{\n"
                        "main0_out c[3];\n"
                        "for (uint i = 0u; i < 3u; i++) {\n"
                        "    uint at = number / 6u * 3u + i;\n"
                        "    uint which = draw.index_bytes == 0u ? at : draw.index_bytes == 2u ? uint(indices[at]) : ((device const uint *)indices)[at];\n"
                        "    c[i] = corner(which + draw.first_vertex, instance" + between + a.names + ");\n"
                        "}\n"
                        "uint which = number % 6u;\n"
                        "if (which < 3u) return c[which];\n"
                        // The one at the right angle shares x with one of the others and y with the other.
                        "uint k = 0u;\n"
                        "for (uint i = 0u; i < 3u; i++) {\n"
                        "    float2 a = c[(i + 1u) % 3u].position.xy, b = c[(i + 2u) % 3u].position.xy, m = c[i].position.xy;\n"
                        "    if ((m.x == a.x && m.y == b.y) || (m.x == b.x && m.y == a.y)) { k = i; break; }\n"
                        "}\n"
                        "main0_out i = c[(k + 1u) % 3u], j = c[(k + 2u) % 3u], out = j;\n"
                        "if (which == 3u) return j;\n"
                        "if (which == 4u) return i;\n"
                        "out.position.xy = i.position.xy + j.position.xy - c[k].position.xy;\n";
                for (const uint32_t at : parameters) {
                    const std::string name = "a" + std::to_string(at);
                    text += "out." + name + " = i." + name + " + j." + name + " - c[k]." + name + ";\n";
                }
                text += "return out;\n}\n";
            } else {
                text += types + "vertex main0_out main0(uint vertex_number [[vertex_id]], uint instance [[instance_id]]" + between + a.with_places + ")\n{\n" + all;
            }
        } else {
            const std::string between = a.names.empty() ? "" : ", ";
            std::string first;
            if (stage() == Stage::kCompute) {
                text += types + "kernel void main0(uint3 group [[threadgroup_position_in_grid]], uint3 local [[thread_position_in_threadgroup]], uint index [[thread_index_in_threadgroup]]";
                if (asks) text += ", uint part [[simdgroup_index_in_threadgroup]], uint parts [[simdgroups_per_threadgroup]]";
            } else {
                text += types + "kernel void main0(uint number [[thread_position_in_grid]]";
                if (stage() == Stage::kLocal)
                    first = "uint patch_number = number / draw.corners, in_group = number % (draw.corners * draw.patches), instance = draw.first_instance;\n"
                            "uint vertex_number = draw.first_vertex + (draw.index_bytes == 0u ? number : draw.index_bytes == 2u ? uint(indices[number]) : ((device const uint *)indices)[number]);\n";
                else
                    first = "uint patch_number = number;\nfloat factor[4] = {};\n",
                    end += "factors[number].edgeTessellationFactor[0] = half(factor[0]);\nfactors[number].edgeTessellationFactor[1] = half(factor[1]);\n"
                           "factors[number].edgeTessellationFactor[2] = half(factor[2]);\nfactors[number].insideTessellationFactor = half(factor[3]);\n";
            }
            text += between + a.with_places + ")\n{\n" + first + variables + start + body + end + "}\n";
        }
        out.text = std::move(text);
    }
    std::string window(uint32_t c) {
        const std::string first = Table(Extra::kWindow, -1);
        return "F(n[" + std::to_string(uint32_t(atoi(first.c_str() + 2)) + c) + "])";
    }

    Metal Run() {
        if (!p.error.empty()) {
            out.error = p.error;
            return std::move(out);
        }
        Places();
        if (pixels()) {
            FindPacked();
            // A program whose last mask may have gaps leaves pixels out.
            for (const uint32_t b : p.order) {
                Facts f = p.blocks[b].start;
                bool exports = false;
                for (uint32_t n = p.blocks[b].first; n < p.blocks[b].last; p.Step(p.instructions[n++], &f)) {
                    const Instruction &i = p.instructions[n];
                    if (i.format != Format::kExp || !(i.valid_mask || i.done)) continue;
                    exports = true;
                    kills |= f.mask[kExecLo / 2] != Mask::kAll;
                }
                (void)exports;
            }
        }
        if (stage() == Stage::kVertex && state.pixel_positions) window(0); // before the table is declared
        FindUnsettled();
        const std::string body = Structure(p, [this](uint32_t b) { return BlockText(b); }, [this](uint32_t b) { return Condition(b); }, p.has_barriers || exchangesSomewhere());
        Finish(body);
        return std::move(out);
    }
    bool exchangesSomewhere() const {
        if (stage() != Stage::kCompute) return false;
        if (p.in_step) return true;
        return std::any_of(p.instructions.begin(), p.instructions.end(), [](const Instruction &i) { return Is(i, Format::kDs, op::ds_swizzle_b32) || Is(i, Format::kVop2, op::v_readlane_b32); });
    }
};

} // namespace

NumberKind KindOf(const ImageDescriptor &d) { return d.num_format == kUint ? NumberKind::kUint : d.num_format == kSint ? NumberKind::kSint : NumberKind::kFloat; }
View ViewOf(const ImageDescriptor &d, const Resource &r) {
    if (d.type == kImage3D) return View::k3D;
    if (d.type == kImageCube) { // the side is given even without the mark for arrays
        const bool whole = d.width == d.height && d.last_array > d.base_array && (d.last_array - d.base_array + 1) % 6 == 0;
        return whole && !r.flat && !r.storage && !r.compares ? View::kCubeArray : View::k2DArray;
    }
    return r.array && (d.type == kImage2DArray || d.type == kImage2DSamplesArray) ? View::k2DArray : View::k2D;
}

std::vector<uint32_t> ShapeOf(const Program &p, const std::vector<uint32_t> &words) {
    std::vector<uint32_t> shape;
    for (const Resource &r : p.resources) {
        uint32_t w[8] = {};
        for (int n = 0; n < 8; n++)
            if (r.words[n] >= 0) w[n] = words[size_t(r.words[n])];
        switch (r.kind) {
        case Resource::kConstants: break;
        case Resource::kBuffer: {
            const BufferDescriptor d = DecodeBuffer(w);
            shape.push_back(d.bound() ? d.stride | uint32_t(d.adds_thread) << 30 | uint32_t(d.swizzled) << 31 : 0);
            if (r.formatted) shape.push_back(d.bound() ? d.data_format | uint32_t(d.number_format) << 4 | uint32_t(d.select[0] | d.select[1] << 3 | d.select[2] << 6 | d.select[3] << 9) << 8 : 0);
            break;
        }
        case Resource::kImage: {
            const ImageDescriptor d = DecodeImage(w);
            const bool bound = d.valid && d.base_address;
            const View view = bound ? ViewOf(d, r) : r.array ? View::k2DArray : View::k2D;
            uint32_t s = uint32_t(view) | uint32_t(bound ? KindOf(d) : NumberKind::kFloat) << 2;
            if (bound) s |= uint32_t(d.type == kImageCube) << 4 | uint32_t(d.type == kImage1D || d.type == kImage1DArray) << 5;
            if (r.storage) s |= bound ? uint32_t(d.dst_sel[0] | d.dst_sel[1] << 3 | d.dst_sel[2] << 6 | d.dst_sel[3] << 9) << 8 : 0;
            shape.push_back(s);
            break;
        }
        case Resource::kSampler: shape.push_back(!r.compares && DecodeSampler(w).lod_bias != 0); break;
        }
    }
    return shape;
}

Metal WriteMetal(Program &program, const State &state, const std::vector<uint32_t> &shape) { return Writer(program, state, shape).Run(); }

void FillNumbers(const Program &p, const Metal &m, const std::vector<uint32_t> &words, const std::vector<uint32_t> &available, const float window[4],
                 std::vector<uint32_t> *table) {
    table->assign(p.numbers, 0);
    for (size_t w = 0; w < p.number.size(); w++)
        if (p.number[w] >= 0) (*table)[size_t(p.number[w])] = words[w];
    for (const Extra &e : m.extras) {
        uint32_t d[4] = {};
        if (e.resource >= 0)
            for (int n = 0; n < 4; n++) d[n] = words[size_t(p.resources[size_t(e.resource)].words[n])];
        switch (e.kind) {
        case Extra::kRecords: {
            const BufferDescriptor b = DecodeBuffer(d);
            const uint32_t there = available[size_t(e.resource)];
            table->push_back(std::min(b.num_records, b.stride ? there / b.stride : there));
            break;
        }
        case Extra::kWords: table->push_back(uint32_t(std::min<uint64_t>(DecodeBuffer(d).size_bytes(), available[size_t(e.resource)]) / 4)); break;
        case Extra::kBias: {
            const float bias = DecodeSampler(d).lod_bias;
            uint32_t bits;
            memcpy(&bits, &bias, 4);
            table->push_back(bits);
            break;
        }
        case Extra::kWindow: {
            uint32_t bits[4];
            memcpy(bits, window, 16);
            table->insert(table->end(), bits, bits + 4);
            break;
        }
        }
    }
}

} // namespace gcn
