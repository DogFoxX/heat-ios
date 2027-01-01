// A shader program of the game, read once: its instructions, how they branch, what is known before
// it runs about the registers at each place, and which buffers and pictures it uses.
#pragma once
#include "decode.h"

#include <array>
#include <bitset>
#include <memory>
#include <string>
#include <vector>

namespace gcn {

using ReadMemory = bool (*)(void *context, uint64_t address, void *out, uint64_t bytes);

// kLocal and kHull are the two in front of the tessellator, kDomain the vertex program behind it.
enum class Stage : uint8_t { kPixel, kVertex, kLocal, kHull, kDomain, kCompute };

// What the registers hold when the program starts. From the chip's registers, see state.h.
struct Start {
    Stage stage = Stage::kVertex;
    uint8_t user_scalars = 0;       // s0 on: what the game sets
    uint8_t group_scalars = 0;      // compute: bits 0-2: then the group's x, y, z; bit 3: size
    uint32_t pixel_inputs = 0;      // pixels: SPI_PS_INPUT_ADDR
    bool in_step = false;           // compute: the group is one wave, whose threads run in step
    bool operator==(const Start &) const = default;
};

// A 32-bit word that is known before the program runs.
struct Word {
    enum Kind : uint8_t { kUser, kMemory, kConstant, kCodeLow, kCodeHigh } kind = kConstant;
    int32_t low = -1, high = -1; // kMemory: the words with the address
    uint32_t value = 0;          // kUser: which; kMemory: words from the address; kCode*: bytes from the program's start
    bool operator==(const Word &) const = default;
};

// Of a register or a pair of them, at one place of the program.
enum : int32_t { kNever = -1, kSome = -2, kNotANumber = -3 }; // instead of a word: not set, unknown, holds part of a mask
// A pair as a mask with a bit per thread: what this thread's bit is. kAll: that of all threads that
// started, kYes: at least this one's.
enum class Mask : uint8_t { kNever, kNone, kUnknown, kYes, kAll, kNo }; // kNone: is not a mask

// Vector registers by who wrote them: an instruction (its place * 16 + which of its results), a
// place where ways meet, or the program's start (-1 - register).
struct Facts {
    std::array<int32_t, kScalars> word;
    std::array<Mask, kScalars / 2> mask;
    std::array<int32_t, 256> value;
    bool operator==(const Facts &) const = default;
};
constexpr int32_t kMeets = 1 << 28; // + block * 256 + register

struct Block {
    uint32_t first = 0, last = 0;       // instructions, `last` is one past
    enum End : uint8_t { kFalls, kJumps, kBranches, kReturns } end = kFalls;
    int32_t next = -1, target = -1;     // blocks: the one after, and where a jump goes
    std::vector<uint32_t> from;
    Facts start;
    std::bitset<kScalars> live;         // scalars whose numbers it or later ones read
    int32_t dominator = -1;             // the last block that all ways to it pass
    uint32_t order = 0;                 // in a walk that has each block before those it leads to
    bool loop = false;                  // a later one jumps back to it
    bool reached = false;
    bool together = false;              // kBranches: all threads of the group go the same way
};

struct Resource {
    enum Kind : uint8_t { kConstants, kBuffer, kImage, kSampler } kind;
    int32_t words[8] = {-1, -1, -1, -1, -1, -1, -1, -1}; // of the descriptor
    bool storage = false;              // an image that the program writes
    bool half = false;                 // an image with a descriptor of 4 words
    bool read = false, written = false, atomic = false;
    bool compares = false;             // image and sampler: with a depth
    bool array = false;                // image: the instructions name a layer
    bool formatted = false;            // buffer: by the descriptor's format
    bool levels = false;               // image: an access names a level
    bool flat = false;                 // image: an access is not a plain sample at a given level
    bool indexed = false;              // constants: at places known only when it runs
    uint32_t reach = 0;                // constants: words that are read at known places
};

constexpr uint8_t kSccBit = 125; // stands for SCC among the scalars

struct Program {
    Start start;
    std::vector<uint32_t> code;
    std::vector<Instruction> instructions;
    std::vector<Block> blocks;
    std::vector<uint32_t> order;       // reached blocks, each before those it leads to
    std::vector<Word> words;
    std::vector<bool> escapes;         // words that a register must really hold, where ways meet
    std::vector<int16_t> number;       // of the words that the program calculates with: its place in the table of them; -1
    uint32_t numbers = 0;
    std::vector<Resource> resources;
    std::vector<int16_t> resource_of, sampler_of; // by instruction; -1: none
    std::vector<bool> scc_needed;      // by instruction: someone reads the SCC that it writes
    std::string error;                 // what cannot be translated; empty: nothing
    bool has_barriers = false, shares = false; // S_BARRIER; memory shared by a group
    bool in_step = false;              // the order of what threads do to shared memory follows from their running in step
    bool pictures_in_step = false;     // the same for pictures; only of programs without branches
    bool appends = false;              // counts in the chip's own memory

    // What an instruction does to the facts.
    void Step(const Instruction &instruction, Facts *facts);
    // The word that a scalar operand (or the register `after` it) reads.
    int32_t WordOf(const Operand &operand, const Facts &facts, uint32_t after = 0);
    bool IsConstant(int32_t word, uint32_t *value) const;

    int32_t Known(const Word &word); // its number in `words`
    struct Fetch { // of words from memory, for Evaluate()
        int32_t low, high;
        uint32_t offset, first, count;
    };
    std::vector<Fetch> fetches;
};

// Never null. `address` in the game's memory; the end is where the program ends.
std::unique_ptr<Program> ReadProgram(ReadMemory read, void *context, uint64_t address, const Start &start);

// The words that are known, for one draw. `user`: 16 scalars. False: some memory is not there (its words are 0).
bool Evaluate(const Program &program, const uint32_t *user, uint64_t address, ReadMemory read, void *context, std::vector<uint32_t> *values);

// The scalars that an instruction reads as numbers, not as masks, pointers or descriptors.
std::bitset<kScalars> NumbersRead(const Instruction &instruction, const Facts &facts);
std::bitset<kScalars> ScalarsWritten(const Instruction &instruction);
uint32_t VectorsWritten(const Instruction &instruction); // how many registers from its first on
// Operations on 64 bits that may be masks: AND, OR, ...
bool OnPairs(const Instruction &instruction);
// The hull program's last act: how finely each edge is split, for the tessellator.
bool WritesFactors(Stage stage, const Instruction &instruction);
Mask MaskOf(const Operand &operand, const Facts &facts);
bool IsMask(Mask mask); // also one that was never set
std::string At(const Instruction &instruction); // "s_mov_b32 at 1c", for messages

inline bool Is(const Instruction &i, Format format, uint16_t operation) { return i.format == format && i.operation == operation; }

} // namespace gcn
