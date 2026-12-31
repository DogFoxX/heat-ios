// The instructions of the PS4's graphics chip (AMD GCN, "Sea Islands"): from their words to fields.
// Numbers and layouts are those of AMD's public "Sea Islands Series Instruction Set Architecture".
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace gcn {

enum class Format : uint8_t {
    kSop2, kSopk, kSop1, kSopc, kSopp, kSmrd, kVop2, kVop1, kVopc, kVop3, kVintrp, kDs, kMubuf, kMtbuf, kMimg, kExp, kUnknown
};

// Scalar registers by their number in an instruction; what is not one of the 104 has its own.
// kSaved on: not of the chip, see SavedScalars() in program.cpp.
enum : uint8_t { kVccLo = 106, kVccHi = 107, kM0 = 124, kExecLo = 126, kExecHi = 127, kSaved = 128, kScalars = 240 };

struct Operand {
    enum Kind : uint8_t { kNone, kScalar, kVector, kConstant, kVccZero, kExecZero, kScc, kLdsDirect } kind = kNone;
    bool negative = false, absolute = false;
    bool literal = false;    // a constant with a word of its own
    uint8_t index = 0;       // of the register
    uint32_t value = 0;      // of the constant
};

struct Instruction {
    uint32_t at = 0;         // the first of its words, counted from the program's start
    uint8_t words = 1;
    Format format = Format::kUnknown;
    // Of VOP3, the operation has the number of its short form (kVop1, kVop2, kVopc) and then `format`
    // says that form, or it is one that only the long form has.
    uint16_t operation = 0;
    bool wide = false;       // came as VOP3
    Operand to, to_scalar;   // to_scalar: the mask that a comparison or a carry gives
    Operand from[3];

    // Vector operations.
    bool clamp = false;
    uint8_t scale = 0;       // 1: times 2, 2: times 4, 3: half
    // SOPK, SOPP, SMRD (in words), buffers and DS.
    int32_t offset = 0;
    uint8_t offset2 = 0;     // DS: the second of its two
    bool offset_is_constant = false; // SMRD: `offset`, else from[1]
    // Buffers and pictures: `address` is a VGPR, `resource` and `sampler` SGPRs, `data` a VGPR.
    uint8_t address = 0, data = 0, data2 = 0, resource = 0, sampler = 0;
    bool index_enable = false, offset_enable = false, address64 = false, returns = false, tfe = false, lds = false;
    uint8_t data_format = 0, number_format = 0; // MTBUF
    uint8_t mask = 0;        // pictures: components, exports: channels
    bool unnormalized = false, array = false, half_descriptor = false;
    // Exports.
    uint8_t target = 0;
    bool compressed = false, done = false, valid_mask = false;
    // Interpolation.
    uint8_t attribute = 0, channel = 0;
    bool shared = false;     // DS: the chip's own memory (GDS)

    uint32_t next() const { return at + words; }
};

// False: no such instruction.
bool Decode(const uint32_t *words, uint32_t available, uint32_t at, Instruction *out);
// The whole program: up to the last S_ENDPGM or S_SETPC that no branch goes past. False: it does not
// end within `available` words, or has unknown instructions (*bad is where).
bool DecodeProgram(const uint32_t *words, uint32_t available, std::vector<Instruction> *out, uint32_t *bad);

// "s_add_u32"; "vop3_1a3" for one without a name here.
std::string Name(const Instruction &instruction);
std::string Text(const Instruction &instruction); // name and operands, for logs and tests

} // namespace gcn
