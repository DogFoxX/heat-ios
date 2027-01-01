#include "program.h"

#include "operations.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <utility>

namespace gcn {
namespace {

constexpr uint32_t kMostWords = 1 << 16; // of a program

bool Branches(const Instruction &i) { return i.format == Format::kSopp && i.operation >= op::s_cbranch_scc0 && i.operation <= op::s_cbranch_execnz; }
bool SavesExec(const Instruction &i) { return i.format == Format::kSop1 && i.operation >= op::s_and_saveexec_b64 && i.operation <= op::s_xnor_saveexec_b64; }

bool Pair(const Instruction &i) { // SOP1 and SOP2 that write 64 bits
    if (i.format == Format::kSop2)
        switch (i.operation) {
        case op::s_cselect_b64: case op::s_and_b64: case op::s_or_b64: case op::s_xor_b64: case op::s_andn2_b64: case op::s_orn2_b64:
        case op::s_nand_b64: case op::s_nor_b64: case op::s_xnor_b64: case op::s_lshl_b64: case op::s_lshr_b64: case op::s_ashr_i64:
        case op::s_bfm_b64: case op::s_bfe_u64: case op::s_bfe_i64: return true;
        default: return false;
        }
    if (i.format == Format::kSop1)
        switch (i.operation) {
        case op::s_mov_b64: case op::s_cmov_b64: case op::s_not_b64: case op::s_wqm_b64: case op::s_brev_b64: case op::s_getpc_b64:
        case op::s_quadmask_b64: case op::s_movrels_b64: case op::s_movreld_b64: return true;
        default: return SavesExec(i);
        }
    return false;
}

uint32_t LoadCount(const Instruction &i) { return i.operation >= op::s_load_dword && i.operation <= op::s_buffer_load_dwordx16 ? 1u << (i.operation & 7) : 0; }

int32_t Meet(int32_t a, int32_t b) {
    if (a == b || b == kNever) return a;
    if (a == kNever) return b;
    return a == kNotANumber || b == kNotANumber ? kNotANumber : kSome;
}
Mask Meet(Mask a, Mask b) {
    if (a == b || b == Mask::kNever) return a;
    if (a == Mask::kNever) return b;
    if (a == Mask::kNone || b == Mask::kNone) return Mask::kNone;
    const auto yes = [](Mask m) { return m == Mask::kYes || m == Mask::kAll; };
    return yes(a) && yes(b) ? Mask::kYes : Mask::kUnknown;
}
bool Meet(Facts *to, const Facts &with, uint32_t block) {
    const Facts before = *to;
    for (uint32_t r = 0; r < kScalars; r++) to->word[r] = Meet(to->word[r], with.word[r]);
    for (uint32_t r = 0; r < kScalars / 2; r++) to->mask[r] = Meet(to->mask[r], with.mask[r]);
    for (uint32_t r = 0; r < 256; r++)
        if (to->value[r] != with.value[r]) to->value[r] = kMeets + int32_t(block * 256 + r);
    return !(before == *to);
}

Mask Not(Mask m) {
    switch (m) {
    case Mask::kNo: return Mask::kYes;
    case Mask::kYes: case Mask::kAll: return Mask::kNo;
    default: return m;
    }
}
Mask And(Mask a, Mask b) {
    if (a == Mask::kNo || b == Mask::kNo) return Mask::kNo;
    if (a == Mask::kAll) return b;
    if (b == Mask::kAll) return a;
    return a == Mask::kYes && b == Mask::kYes ? Mask::kYes : Mask::kUnknown;
}
Mask Or(Mask a, Mask b) {
    if (a == Mask::kAll || b == Mask::kAll) return Mask::kAll;
    if (a == Mask::kYes || b == Mask::kYes) return Mask::kYes;
    if (a == Mask::kNo) return b;
    return b == Mask::kNo ? a : Mask::kUnknown;
}

void SetNumber(Facts *f, uint32_t r, int32_t word) {
    if (r >= kScalars) return;
    f->word[r] = word;
    f->mask[r / 2] = Mask::kNone;
}
void SetMask(Facts *f, uint32_t r, Mask mask) {
    if (r + 1 >= kScalars) return;
    f->mask[r / 2] = mask == Mask::kNever ? Mask::kUnknown : mask;
    f->word[r] = f->word[r + 1] = kNotANumber;
}

// Of the operation number that AND, OR and the like have for 64 bits, or that they have with SAVEEXEC.
Mask Combine(const Instruction &i, Mask a, Mask b) {
    if (i.format == Format::kSop2)
        switch (i.operation) {
        case op::s_and_b64: return And(a, b);
        case op::s_or_b64: return Or(a, b);
        case op::s_andn2_b64: return And(a, Not(b));
        case op::s_orn2_b64: return Or(a, Not(b));
        case op::s_nand_b64: return Not(And(a, b));
        case op::s_nor_b64: return Not(Or(a, b));
        default: return Mask::kUnknown;
        }
    switch (i.operation) {
    case op::s_and_saveexec_b64: return And(a, b);
    case op::s_or_saveexec_b64: return Or(a, b);
    case op::s_andn2_saveexec_b64: return And(a, Not(b));
    case op::s_orn2_saveexec_b64: return Or(a, Not(b));
    case op::s_nand_saveexec_b64: return Not(And(a, b));
    case op::s_nor_saveexec_b64: return Not(Or(a, b));
    default: return Mask::kUnknown;
    }
}

struct Reader {
    Program &p;

    void Fail(const std::string &what) {
        if (p.error.empty()) p.error = what;
    }

    bool Blocks() {
        const std::vector<Instruction> &list = p.instructions;
        std::vector<int32_t> starts(list.back().next() + 1, -1); // by word: 0 a block starts, then its number
        std::vector<int32_t> place(starts.size(), -1);
        for (uint32_t n = 0; n < list.size(); n++) place[list[n].at] = int32_t(n);
        starts[0] = 0;
        for (const Instruction &i : list) {
            if (i.format == Format::kSop1 && (i.operation == op::s_setpc_b64 || i.operation == op::s_swappc_b64)) return Fail(At(i) + ": calls other code"), false;
            const bool jumps = Is(i, Format::kSopp, op::s_branch) || Branches(i);
            if (jumps) {
                const int64_t to = int64_t(i.next()) + i.offset;
                if (to < 0 || to >= int64_t(place.size()) || place[size_t(to)] < 0) return Fail(At(i) + ": jumps out of the program"), false;
                starts[size_t(to)] = 0;
            }
            if (jumps || Is(i, Format::kSopp, op::s_endpgm)) starts[i.next()] = 0;
        }
        for (uint32_t n = 0; n < list.size(); n++) {
            if (starts[list[n].at] < 0) continue;
            if (!p.blocks.empty()) p.blocks.back().last = n;
            starts[list[n].at] = int32_t(p.blocks.size());
            p.blocks.emplace_back().first = n;
        }
        p.blocks.back().last = uint32_t(list.size());
        for (uint32_t b = 0; b < p.blocks.size(); b++) {
            Block &block = p.blocks[b];
            const Instruction &i = list[block.last - 1];
            block.next = b + 1 < p.blocks.size() ? int32_t(b + 1) : -1;
            if (Is(i, Format::kSopp, op::s_endpgm)) block.end = Block::kReturns, block.next = -1;
            else if (Is(i, Format::kSopp, op::s_branch)) block.end = Block::kJumps, block.next = -1;
            else if (Branches(i)) block.end = Block::kBranches;
            if (block.end == Block::kJumps || block.end == Block::kBranches) block.target = starts[size_t(int64_t(i.next()) + i.offset)];
            if (block.end == Block::kBranches && block.target == block.next) block.end = Block::kFalls, block.target = -1;
        }
        return true;
    }

    // A program that needs more scalars than there are keeps some in vector registers, each in the
    // place of a certain thread, whatever thread that is. The places are used again for other values
    // later. Here each such value has a scalar of its own, from kSaved on.
    struct Saved {
        uint32_t n = 0;       // the instruction
        int32_t place = 0;    // vector register * 64 + thread
        bool writes = false;
        uint8_t scalar = 0;   // where from or to; kScalars: from a constant
        int32_t value = -1;   // one of its writes stands for all that the same reads see
        int32_t with = -1;    // the other half of a pair: they go together at the later one
    };

    void SavedScalars() {
        const auto lane = [](const Instruction &i) { return i.from[1].kind == Operand::kConstant ? int32_t(i.from[1].value & 63) : -1; };
        std::vector<Saved> all;
        std::vector<int32_t> places;
        for (uint32_t n = 0; n < p.instructions.size(); n++) {
            const Instruction &i = p.instructions[n];
            if (!Is(i, Format::kVop2, op::v_writelane_b32)) continue;
            if (lane(i) < 0) return Fail(At(i) + ": writes a register of a thread that it finds while it runs");
            places.push_back(i.to.index * 64 + lane(i));
        }
        if (places.empty()) return;
        for (uint32_t n = 0; n < p.instructions.size(); n++) {
            const Instruction &i = p.instructions[n];
            const bool writes = Is(i, Format::kVop2, op::v_writelane_b32);
            if (!writes && !(Is(i, Format::kVop2, op::v_readlane_b32) && lane(i) >= 0)) continue;
            const int32_t place = (writes ? i.to.index : i.from[0].index) * 64 + lane(i);
            if (std::find(places.begin(), places.end(), place) == places.end()) continue; // what a thread calculated
            const Operand &scalar = writes ? i.from[0] : i.to;
            all.push_back({n, place, writes, scalar.kind == Operand::kScalar ? scalar.index : uint8_t(kScalars)});
        }
        Values(&all);
        Pairs(&all);

        // A pair of values that is one everywhere gets a pair of scalars.
        std::vector<int32_t> low(all.size(), -1), high(all.size(), -1); // by value: its other half; -2: several
        const auto meet = [](int32_t *known, int32_t value) { *known = *known == -1 || *known == value ? value : -2; };
        for (const Saved &s : all) {
            if (s.with < 0 || s.scalar & 1) continue;
            const int32_t other = all[size_t(s.with)].value;
            if (s.value < 0 || other < 0 || s.value == other) continue;
            meet(&high[size_t(s.value)], other), meet(&low[size_t(other)], s.value);
        }
        std::vector<int32_t> scalar(all.size(), -1);
        uint32_t next = kSaved;
        const auto paired = [&](int32_t value) { // is the low half of one
            const int32_t other = value < 0 ? -1 : high[size_t(value)];
            return other >= 0 && low[size_t(other)] == value && low[size_t(value)] == -1 && high[size_t(other)] == -1;
        };
        for (size_t v = 0; v < all.size(); v++)
            if (paired(int32_t(v))) scalar[v] = int32_t(next), scalar[size_t(high[v])] = int32_t(next + 1), next += 2;
        for (const Saved &s : all)
            if (s.value >= 0 && scalar[size_t(s.value)] < 0) scalar[size_t(s.value)] = int32_t(next++);
        if (next > kScalars) return Fail("saves more scalars than there is room for");

        for (size_t k = 0; k < all.size(); k++) {
            const Saved &s = all[k];
            const Instruction old = p.instructions[s.n];
            Instruction move;
            move.at = old.at, move.words = old.words;
            move.format = Format::kSopp, move.operation = op::s_nop;
            const bool together = s.with >= 0 && s.value >= 0 && all[size_t(s.with)].value >= 0 &&
                                  (s.scalar & 1 ? paired(all[size_t(s.with)].value) && high[size_t(all[size_t(s.with)].value)] == s.value
                                                : paired(s.value) && high[size_t(s.value)] == all[size_t(s.with)].value);
            if (!together || size_t(s.with) < k) {
                Operand place;
                if (s.value >= 0) place.kind = Operand::kScalar, place.index = uint8_t(scalar[size_t(s.value)] & (together ? ~1 : ~0));
                else place.kind = Operand::kConstant; // never written
                Operand other = s.writes ? old.from[0] : old.to;
                if (together) other.index &= ~1;
                move.format = Format::kSop1, move.operation = together ? op::s_mov_b64 : op::s_mov_b32;
                move.to = s.writes ? place : other;
                move.from[0] = s.writes ? other : place;
            }
            p.instructions[s.n] = move;
        }
    }

    // Which writes and reads of saved scalars are about the same value.
    void Values(std::vector<Saved> *saved) {
        std::vector<Saved> &all = *saved;
        const size_t count = p.blocks.size();
        const auto step = [&](size_t k, std::vector<bool> *reach) {
            for (size_t other = 0; other < all.size(); other++)
                if (all[other].place == all[k].place) (*reach)[other] = other == k;
        };
        std::vector<std::vector<size_t>> of(count);
        for (size_t k = 0, b = 0; k < all.size(); k++) {
            while (all[k].n >= p.blocks[b].last) b++;
            of[b].push_back(k);
        }
        std::vector<std::vector<bool>> start(count, std::vector<bool>(all.size(), false)); // the writes that can be the last ones
        std::vector<int32_t> same(all.size());
        for (size_t k = 0; k < all.size(); k++) same[k] = int32_t(k);
        const auto root = [&](int32_t k) {
            while (same[size_t(k)] != k) k = same[size_t(k)];
            return k;
        };
        for (bool changed = true, last = false; changed || !last;) {
            last = !changed; // once more with all that is known, to join them
            changed = false;
            for (size_t b = 0; b < count; b++) {
                std::vector<bool> reach = start[b];
                for (const size_t k : of[b]) {
                    if (all[k].writes) step(k, &reach);
                    else if (last)
                        for (size_t w = 0; w < all.size(); w++)
                            if (reach[w] && all[w].place == all[k].place) {
                                if (all[k].value < 0) all[k].value = int32_t(w);
                                else same[size_t(root(int32_t(w)))] = root(all[k].value);
                            }
                }
                for (const int32_t to : {p.blocks[b].next, p.blocks[b].target}) {
                    if (to < 0) continue;
                    for (size_t w = 0; w < all.size(); w++)
                        if (reach[w] && !start[size_t(to)][w]) start[size_t(to)][w] = true, changed = true;
                }
            }
        }
        for (size_t k = 0; k < all.size(); k++) all[k].value = all[k].writes ? root(int32_t(k)) : all[k].value < 0 ? -1 : root(all[k].value);
    }

    // The two halves of a pair of scalars that are saved or fetched one after the other: of a mask,
    // half of it says nothing here.
    void Pairs(std::vector<Saved> *saved) {
        std::vector<Saved> &all = *saved;
        const auto reads = [](const Instruction &i, uint32_t pair) { // or might
            for (const Operand &o : i.from)
                if (o.kind == Operand::kScalar && (o.index | 1u) >= pair && o.index < pair + 2) return true;
            const auto within = [&](uint32_t first) { return pair + 1 >= first && pair < first + 8; };
            const bool memory = i.format == Format::kMubuf || i.format == Format::kMtbuf || i.format == Format::kMimg || i.format == Format::kSmrd;
            return memory && (within(i.resource) || (i.format == Format::kMimg && within(i.sampler)));
        };
        size_t b = 0;
        for (size_t k = 0; k < all.size(); k++) {
            while (all[k].n >= p.blocks[b].last) b++;
            if (all[k].with >= 0 || all[k].scalar >= kScalars) continue;
            const uint32_t pair = all[k].scalar & ~1u;
            size_t m = k + 1;
            for (uint32_t n = all[k].n + 1; n < p.blocks[b].last; n++) {
                const Instruction &i = p.instructions[n];
                if (m < all.size() && all[m].n == n) {
                    const Saved &other = all[m];
                    if (other.writes == all[k].writes && other.scalar == (all[k].scalar ^ 1) && other.place != all[k].place) {
                        all[k].with = int32_t(m), all[m].with = int32_t(k);
                        break;
                    }
                    if (other.place == all[k].place) break;
                    m++;
                }
                const auto written = ScalarsWritten(i);
                if (written[pair] || written[pair + 1] || (!all[k].writes && reads(i, pair))) break;
            }
        }
    }

    // The threads of one wave run in step, so the game's compiler leaves out barriers between what
    // they write to shared memory and what they read. Here barriers are needed, and all threads have
    // to come to each. So where a branch decides about such places, none may go a way of its own.
    void GoTogether() {
        const size_t count = p.blocks.size();
        std::vector<bool> meets(count, false); // the blocks where threads see each other's work
        for (size_t b = 0; b < count; b++)
            for (uint32_t n = p.blocks[b].first; n < p.blocks[b].last; n++) {
                const Instruction &i = p.instructions[n];
                if ((i.format == Format::kDs && !i.shared) || Is(i, Format::kVop2, op::v_readlane_b32)) meets[b] = true;
            }
        // Which blocks are on every way from a block to the end.
        std::vector<std::vector<bool>> always(count, std::vector<bool>(count, true));
        for (bool changed = true; changed;) {
            changed = false;
            for (size_t b = count; b--;) {
                std::vector<bool> now(count, false);
                bool first = true;
                for (const int32_t to : {p.blocks[b].next, p.blocks[b].target}) {
                    if (to < 0) continue;
                    if (first) now = always[size_t(to)];
                    else
                        for (size_t n = 0; n < count; n++) now[n] = now[n] && always[size_t(to)][n];
                    first = false;
                }
                now[b] = true;
                if (now != always[b]) always[b] = std::move(now), changed = true;
            }
        }
        for (size_t b = 0; b < count; b++) {
            Block &block = p.blocks[b];
            if (block.end != Block::kBranches) continue;
            const Instruction &i = p.instructions[block.last - 1];
            // What is between the branch and the place where its ways meet again.
            std::vector<bool> between(count, false);
            std::vector<uint32_t> next = {uint32_t(block.next), uint32_t(block.target)};
            bool matters = false;
            while (!next.empty()) {
                const uint32_t at = next.back();
                next.pop_back();
                if (between[at] || (at != b && always[b][at])) continue;
                between[at] = true, matters |= meets[at];
                for (const int32_t to : {p.blocks[at].next, p.blocks[at].target})
                    if (to >= 0) next.push_back(uint32_t(to));
            }
            if (!matters) continue;
            if (i.operation == op::s_cbranch_execz && !between[b] && !between[size_t(block.target)]) {
                block.end = Block::kFalls, block.target = -1; // it only saves time
                continue;
            }
            block.together = true;
            if (i.operation != op::s_cbranch_scc0 && i.operation != op::s_cbranch_scc1) continue;
            // Numbers in scalars are the same for all threads.
            for (uint32_t n = block.last - 1; n-- > block.first;) {
                const Instruction &from = p.instructions[n];
                if (!ScalarsWritten(from)[kSccBit]) continue;
                block.together = from.format != Format::kSopc && from.format != Format::kSopk && OnPairs(from);
                break;
            }
        }
    }

    // Each block before those it leads to, loops aside.
    bool Order() {
        std::vector<uint8_t> state(p.blocks.size(), 0);
        std::vector<std::pair<uint32_t, int>> stack = {{0, 0}};
        state[0] = 1;
        while (!stack.empty()) {
            auto &[b, step] = stack.back();
            const Block &block = p.blocks[b];
            if (step == 2) {
                state[b] = 2;
                p.order.push_back(b);
                stack.pop_back();
                continue;
            }
            const int32_t to = step++ ? block.next : block.target; // so that what follows comes first in the end
            if (to >= 0 && !state[size_t(to)]) state[size_t(to)] = 1, stack.emplace_back(uint32_t(to), 0);
        }
        std::reverse(p.order.begin(), p.order.end());
        for (uint32_t n = 0; n < p.order.size(); n++) p.blocks[p.order[n]].order = n, p.blocks[p.order[n]].reached = true;
        for (const uint32_t b : p.order)
            for (const int32_t to : {p.blocks[b].next, p.blocks[b].target})
                if (to >= 0) p.blocks[size_t(to)].from.push_back(b);

        p.blocks[0].dominator = 0;
        for (bool changed = true; changed;) {
            changed = false;
            for (const uint32_t b : p.order) {
                if (!b) continue;
                int32_t found = -1;
                for (const uint32_t from : p.blocks[b].from) {
                    if (p.blocks[from].dominator < 0) continue;
                    if (found < 0) {
                        found = int32_t(from);
                        continue;
                    }
                    int32_t other = int32_t(from);
                    while (found != other) {
                        while (p.blocks[size_t(found)].order > p.blocks[size_t(other)].order) found = p.blocks[size_t(found)].dominator;
                        while (p.blocks[size_t(other)].order > p.blocks[size_t(found)].order) other = p.blocks[size_t(other)].dominator;
                    }
                }
                if (p.blocks[b].dominator != found) p.blocks[b].dominator = found, changed = true;
            }
        }
        for (const uint32_t b : p.order)
            for (const uint32_t from : p.blocks[b].from) {
                if (p.blocks[from].order < p.blocks[b].order) continue;
                p.blocks[b].loop = true;
                uint32_t up = from;
                while (up && up != b) up = uint32_t(p.blocks[up].dominator);
                if (up != b) return Fail("a loop with two ways in"), false;
            }
        return true;
    }

    Facts Beginning() {
        Facts f;
        f.word.fill(kNever);
        f.mask.fill(Mask::kNever);
        for (int32_t r = 0; r < 256; r++) f.value[size_t(r)] = -1 - r;
        for (uint32_t r = 0; r < p.start.user_scalars && r < 16; r++) SetNumber(&f, r, p.Known({Word::kUser, -1, -1, r}));
        for (uint32_t r = p.start.user_scalars; r < std::min(p.start.user_scalars + 8u, 104u); r++) SetNumber(&f, r, kSome);
        SetMask(&f, kExecLo, Mask::kAll);
        return f;
    }

    void Flow() {
        const Facts beginning = Beginning();
        std::vector<bool> known(p.blocks.size(), false), waiting(p.blocks.size(), false);
        p.blocks[0].start = beginning, known[0] = waiting[0] = true;
        for (bool again = true; again;) {
            again = false;
            for (const uint32_t b : p.order) {
                if (!waiting[b]) continue;
                waiting[b] = false;
                Facts f = p.blocks[b].start;
                for (uint32_t n = p.blocks[b].first; n < p.blocks[b].last; n++) p.Step(p.instructions[n], &f);
                for (const bool jump : {false, true}) {
                    const int32_t to = jump ? p.blocks[b].target : p.blocks[b].next;
                    if (to < 0) continue;
                    const Facts out = Leaving(b, f, jump);
                    Block &next = p.blocks[size_t(to)];
                    bool changed = !known[size_t(to)];
                    if (changed) next.start = out, known[size_t(to)] = true;
                    else changed = Meet(&next.start, out, uint32_t(to));
                    if (changed) waiting[size_t(to)] = again = true;
                }
            }
        }
    }
    // What a branch on EXEC or VCC says about this thread on either way.
    Facts Leaving(uint32_t b, const Facts &f, bool jump) {
        Facts out = f;
        const Instruction &i = p.instructions[p.blocks[b].last - 1];
        if (p.blocks[b].end != Block::kBranches || i.operation < op::s_cbranch_vccz) return out;
        const uint32_t r = i.operation >= op::s_cbranch_execz ? kExecLo : kVccLo;
        const bool zero = (i.operation == op::s_cbranch_vccz || i.operation == op::s_cbranch_execz) == jump;
        Mask &mask = out.mask[r / 2];
        if (!IsMask(mask)) return out;
        if (!zero && p.blocks[b].together) return out; // some thread's bit is set, not always this one's
        if (zero) mask = Mask::kNo;
        else if (mask != Mask::kAll) mask = Mask::kYes;
        return out;
    }

    int16_t Use(const Resource &r) {
        for (size_t n = 0; n < p.resources.size(); n++) {
            Resource &known = p.resources[n];
            if (known.kind != r.kind || known.compares != r.compares || !std::equal(r.words, r.words + 8, known.words) ||
                (r.kind == Resource::kImage && known.storage != r.storage))
                continue;
            known.read |= r.read, known.written |= r.written, known.atomic |= r.atomic, known.array |= r.array, known.formatted |= r.formatted;
            known.levels |= r.levels, known.flat |= r.flat, known.indexed |= r.indexed, known.reach = std::max(known.reach, r.reach);
            return int16_t(n);
        }
        p.resources.push_back(r);
        return int16_t(p.resources.size() - 1);
    }
    bool Descriptor(const Instruction &i, const Facts &f, uint32_t at, uint32_t count, Resource *r) {
        for (uint32_t n = 0; n < count; n++) {
            r->words[n] = f.word[std::min(at + n, kScalars - 1u)];
            if (r->words[n] < 0) return Fail(At(i) + ": its descriptor is chosen while the program runs"), false;
        }
        return true;
    }

    void Resources() {
        const size_t count = p.instructions.size();
        p.resource_of.assign(count, -1), p.sampler_of.assign(count, -1);
        std::vector<Resource> stored; // pictures that the program writes
        for (const bool first : {true, false})
            for (const uint32_t b : p.order) {
                Facts f = p.blocks[b].start;
                for (uint32_t n = p.blocks[b].first; n < p.blocks[b].last; p.Step(p.instructions[n++], &f)) {
                    const Instruction &i = p.instructions[n];
                    if (i.format == Format::kMimg) {
                        Resource r = {.kind = Resource::kImage};
                        r.half = i.half_descriptor;
                        if (!Descriptor(i, f, i.resource, r.half ? 4 : 8, &r)) continue;
                        const bool writes = i.operation >= op::image_store && i.operation <= op::image_store_mip_pck;
                        const bool changes = i.operation >= op::image_atomic_swap && i.operation <= op::image_atomic_fmax;
                        if (first) {
                            if (writes || changes) stored.push_back(r);
                            continue;
                        }
                        const bool samples = i.operation >= op::image_sample;
                        r.storage = !samples && std::any_of(stored.begin(), stored.end(), [&](const Resource &s) { return std::equal(s.words, s.words + 8, r.words); });
                        r.written = writes || changes, r.atomic = changes, r.read = !writes;
                        r.array = i.array;
                        r.levels = i.operation == op::image_load_mip || i.operation == op::image_store_mip;
                        const bool own = i.operation >= op::image_sample && i.operation != op::image_get_lod;
                        r.compares = own && (i.operation & 8) && i.operation < op::image_get_lod;
                        r.flat = i.operation != op::image_sample_l && i.operation != op::image_sample_lz;
                        p.resource_of[n] = Use(r);
                        if (!samples) continue;
                        Resource s = {.kind = Resource::kSampler};
                        s.compares = r.compares, s.read = true;
                        if (Descriptor(i, f, i.sampler, 4, &s)) p.sampler_of[n] = Use(s);
                    } else if (first) {
                        continue;
                    } else if (i.format == Format::kSmrd && i.operation >= op::s_buffer_load_dword && i.operation <= op::s_buffer_load_dwordx16) {
                        Resource r = {.kind = Resource::kConstants};
                        if (!Descriptor(i, f, i.resource, 4, &r)) continue;
                        uint32_t at = 0;
                        r.read = true;
                        if (i.offset_is_constant) r.reach = uint32_t(i.offset) + LoadCount(i);
                        else if (p.IsConstant(p.WordOf(i.from[1], f), &at)) r.reach = at / 4 + LoadCount(i);
                        else r.indexed = true;
                        p.resource_of[n] = Use(r);
                    } else if (i.format == Format::kMubuf || i.format == Format::kMtbuf) {
                        if (i.operation >= op::buffer_wbinvl1_vol || WritesFactors(p.start.stage, i)) continue;
                        Resource r = {.kind = Resource::kBuffer};
                        if (!Descriptor(i, f, i.resource, 4, &r)) continue;
                        const bool typed = i.format == Format::kMtbuf;
                        const bool writes = typed ? i.operation >= op::tbuffer_store_format_x
                                                  : (i.operation >= op::buffer_store_format_x && i.operation <= op::buffer_store_format_xyzw) ||
                                                        (i.operation >= op::buffer_store_byte && i.operation <= op::buffer_store_dwordx3);
                        r.atomic = !typed && i.operation >= op::buffer_atomic_swap;
                        r.written = writes || r.atomic, r.read = !writes;
                        r.formatted = !typed && i.operation <= op::buffer_store_format_xyzw;
                        p.resource_of[n] = Use(r);
                    }
                }
            }
    }

    // Which scalars are read later, and with that which known words registers must hold.
    void Lives() {
        std::vector<std::bitset<kScalars>> reads(p.blocks.size()), writes(p.blocks.size());
        std::vector<bool> used(p.words.size() + 4096, false);
        std::vector<Facts> ends(p.blocks.size());
        std::vector<std::bitset<kScalars>> read_by(p.instructions.size());
        for (const uint32_t b : p.order) {
            Facts f = p.blocks[b].start;
            for (uint32_t n = p.blocks[b].first; n < p.blocks[b].last; n++) {
                const Instruction &i = p.instructions[n];
                auto read = NumbersRead(i, f);
                const auto written = ScalarsWritten(i);
                const Facts before = f;
                p.Step(i, &f);
                // What gives only words that are known is not calculated at all.
                bool known = i.format == Format::kSop1 || i.format == Format::kSop2 || i.format == Format::kSopk || i.format == Format::kSmrd;
                bool any = false;
                for (uint32_t r = 0; r < kScalars && known; r++)
                    if (written[r] && r != kSccBit) any = true, known = f.word[r] >= 0;
                if (known && any) read.reset();
                read_by[n] = read;
                reads[b] |= read & ~writes[b];
                writes[b] |= written;
                for (uint32_t r = 0; r < kScalars; r++)
                    if (read[r] && before.word[r] >= 0) used[size_t(before.word[r])] = true;
            }
            ends[b] = f;
        }
        for (bool changed = true; changed;) {
            changed = false;
            for (auto at = p.order.rbegin(); at != p.order.rend(); ++at) {
                Block &block = p.blocks[*at];
                std::bitset<kScalars> after;
                for (const int32_t to : {block.next, block.target})
                    if (to >= 0) after |= p.blocks[size_t(to)].live;
                const auto live = reads[*at] | (after & ~writes[*at]);
                if (live != block.live) block.live = live, changed = true;
            }
        }
        p.escapes.assign(p.words.size(), false);
        for (const uint32_t b : p.order)
            for (const int32_t to : {p.blocks[b].next, p.blocks[b].target}) {
                if (to < 0) continue;
                const Block &next = p.blocks[size_t(to)];
                for (uint32_t r = 0; r < kScalars; r++)
                    if (const int32_t w = ends[b].word[r]; next.live[r] && w >= 0 && next.start.word[r] != w) p.escapes[size_t(w)] = used[size_t(w)] = true;
            }
        p.number.assign(p.words.size(), -1);
        for (size_t w = 0; w < p.words.size(); w++)
            if (used[w] && p.words[w].kind != Word::kConstant) p.number[w] = int16_t(p.numbers++);

        p.scc_needed.assign(p.instructions.size(), false);
        for (const uint32_t b : p.order) {
            bool needed = false;
            for (const int32_t to : {p.blocks[b].next, p.blocks[b].target})
                if (to >= 0) needed |= p.blocks[size_t(to)].live[kSccBit];
            for (uint32_t n = p.blocks[b].last; n-- > p.blocks[b].first;) {
                const Instruction &i = p.instructions[n];
                if (ScalarsWritten(i)[kSccBit]) p.scc_needed[n] = std::exchange(needed, false);
                if (read_by[n][kSccBit]) needed = true;
            }
        }
    }

    // Only what someone needs is read from memory.
    void Fetches() {
        std::vector<bool> needed(p.words.size(), false);
        for (size_t w = 0; w < p.words.size(); w++) needed[w] = p.number[w] >= 0;
        for (const Resource &r : p.resources)
            for (const int32_t w : r.words)
                if (w >= 0) needed[size_t(w)] = true;
        for (size_t w = p.words.size(); w-- > 0;) // a word comes after those it needs
            if (needed[w] && p.words[w].kind == Word::kMemory) needed[size_t(p.words[w].low)] = needed[size_t(p.words[w].high)] = true;
        for (uint32_t w = 0; w < p.words.size(); w++) {
            const Word &word = p.words[w];
            if (!needed[w] || word.kind != Word::kMemory) continue;
            if (!p.fetches.empty()) {
                Program::Fetch &last = p.fetches.back();
                if (last.first + last.count == w && last.low == word.low && last.high == word.high && last.offset + last.count == word.value) {
                    last.count++;
                    continue;
                }
            }
            p.fetches.push_back({word.low, word.high, word.value, w, 1});
        }
    }
};

} // namespace

bool WritesFactors(Stage stage, const Instruction &i) {
    return stage == Stage::kHull && i.format == Format::kMubuf && i.operation >= op::buffer_store_dword && i.operation <= op::buffer_store_dwordx3;
}

std::string At(const Instruction &i) {
    char text[80];
    snprintf(text, sizeof text, "%s at %x", Name(i).c_str(), i.at);
    return text;
}

bool OnPairs(const Instruction &i) {
    if (i.format == Format::kSop2)
        return i.operation == op::s_cselect_b64 || (i.operation >= op::s_and_b32 && i.operation <= op::s_xnor_b64 && (i.operation & 1));
    if (i.format == Format::kSop1)
        return i.operation == op::s_mov_b64 || i.operation == op::s_cmov_b64 || i.operation == op::s_not_b64 || i.operation == op::s_wqm_b64 || SavesExec(i);
    return false;
}
bool IsMask(Mask m) { return m != Mask::kNone; }

Mask MaskOf(const Operand &o, const Facts &f) {
    if (o.kind == Operand::kConstant) return o.literal ? Mask::kNone : o.value == 0 ? Mask::kNo : o.value == ~0u ? Mask::kAll : Mask::kNone;
    if (o.kind != Operand::kScalar || (o.index & 1)) return Mask::kNone;
    return f.mask[o.index / 2];
}

std::bitset<kScalars> ScalarsWritten(const Instruction &i) {
    std::bitset<kScalars> set;
    const auto add = [&](const Operand &o, uint32_t count) {
        if (o.kind == Operand::kScalar)
            for (uint32_t n = 0; n < count && o.index + n < kScalars; n++) set[o.index + n] = true;
    };
    switch (i.format) {
    case Format::kSop2:
        add(i.to, Pair(i) ? 2 : 1);
        if (i.operation != op::s_cselect_b32 && i.operation != op::s_cselect_b64 && i.operation != op::s_bfm_b32 && i.operation != op::s_bfm_b64 &&
            i.operation != op::s_mul_i32)
            set[kSccBit] = true;
        break;
    case Format::kSop1:
        add(i.to, Pair(i) ? 2 : 1);
        if (SavesExec(i)) set[kExecLo] = set[kExecHi] = true;
        switch (i.operation) {
        case op::s_mov_b32: case op::s_mov_b64: case op::s_cmov_b32: case op::s_cmov_b64: case op::s_brev_b32: case op::s_brev_b64:
        case op::s_ff1_i32_b32: case op::s_ff1_i32_b64: case op::s_ff0_i32_b32: case op::s_ff0_i32_b64: case op::s_flbit_i32_b32:
        case op::s_flbit_i32_b64: case op::s_flbit_i32: case op::s_flbit_i32_i64: case op::s_sext_i32_i8: case op::s_sext_i32_i16:
        case op::s_getpc_b64: case op::s_bitset0_b32: case op::s_bitset1_b32: case op::s_bitset0_b64: case op::s_bitset1_b64:
        case op::s_movrels_b32: case op::s_movrels_b64: case op::s_movreld_b32: case op::s_movreld_b64: break;
        default: set[kSccBit] = true;
        }
        break;
    case Format::kSopk:
        if (i.operation >= op::s_cmpk_eq_i32 && i.operation <= op::s_cmpk_le_u32) set[kSccBit] = true;
        else if (i.operation <= op::s_mulk_i32) add(i.to, 1), set[kSccBit] = i.operation == op::s_addk_i32;
        break;
    case Format::kSopc: set[kSccBit] = true; break;
    case Format::kSmrd: add(i.to, LoadCount(i)); break;
    case Format::kVopc:
        add(i.to_scalar, 2);
        if (i.operation & 0x10) set[kExecLo] = set[kExecHi] = true;
        break;
    case Format::kVop1: case Format::kVop2: case Format::kVop3:
        add(i.to, 1), add(i.to_scalar, 2);
        break;
    default: break;
    }
    return set;
}

std::bitset<kScalars> NumbersRead(const Instruction &i, const Facts &f) {
    std::bitset<kScalars> set;
    const auto add = [&](const Operand &o, uint32_t count = 1) {
        if (o.kind == Operand::kScc) set[kSccBit] = true;
        if (o.kind == Operand::kScalar)
            for (uint32_t n = 0; n < count && o.index + n < kScalars; n++) set[o.index + n] = true;
    };
    const auto pair = [&](const Operand &o) { // not if it is a mask
        if (o.kind == Operand::kScalar && f.word[o.index] != kNotANumber) add(o, 2);
    };
    switch (i.format) {
    case Format::kSop2:
        if (OnPairs(i)) pair(i.from[0]), pair(i.from[1]);
        else if (Pair(i) && i.operation != op::s_bfm_b64) add(i.from[0], 2), add(i.from[1]);
        else add(i.from[0]), add(i.from[1]);
        if (i.operation == op::s_cselect_b32 || i.operation == op::s_cselect_b64 || i.operation == op::s_addc_u32 || i.operation == op::s_subb_u32) set[kSccBit] = true;
        break;
    case Format::kSop1:
        if (OnPairs(i)) pair(i.from[0]);
        else if (i.operation == op::s_bcnt1_i32_b64 || i.operation == op::s_ff1_i32_b64 || i.operation == op::s_flbit_i32_b64 || i.operation == op::s_brev_b64) pair(i.from[0]);
        else if (i.operation != op::s_getpc_b64) add(i.from[0]);
        if (i.operation == op::s_cmov_b32 || i.operation == op::s_cmov_b64) set[kSccBit] = true, add(i.to, Pair(i) ? 2 : 1);
        if (i.operation == op::s_bitset0_b32 || i.operation == op::s_bitset1_b32) add(i.to);
        break;
    case Format::kSopk:
        if (i.operation != op::s_movk_i32) add(i.to);
        if (i.operation == op::s_cmovk_i32) set[kSccBit] = true;
        break;
    case Format::kSopc: add(i.from[0]), add(i.from[1]); break;
    case Format::kSopp:
        if (i.operation == op::s_cbranch_scc0 || i.operation == op::s_cbranch_scc1) set[kSccBit] = true;
        break;
    case Format::kSmrd:
        if (!i.offset_is_constant) add(i.from[1]);
        break;
    case Format::kVop1: case Format::kVop2: case Format::kVop3: case Format::kVopc: {
        const bool lanes = i.format == Format::kVop2 && (i.operation == op::v_mbcnt_lo_u32_b32 || i.operation == op::v_mbcnt_hi_u32_b32);
        const bool carry = i.format == Format::kVop2 && (i.operation == op::v_cndmask_b32 || (i.operation >= op::v_addc_u32 && i.operation <= op::v_subbrev_u32));
        for (int n = 0; n < 3; n++)
            if (!(lanes && n == 0) && !(carry && n == 2)) add(i.from[n]);
        if (i.format == Format::kVop1 && i.operation >= op::v_movreld_b32 && i.operation <= op::v_movrelsd_b32) set[kM0] = true;
        break;
    }
    case Format::kMubuf: case Format::kMtbuf: add(i.from[0]); break;
    case Format::kDs: set[kM0] = i.shared; break;
    default: break;
    }
    return set;
}

uint32_t VectorsWritten(const Instruction &i) {
    switch (i.format) {
    case Format::kVop1: case Format::kVop2: case Format::kVintrp: return i.to.kind == Operand::kVector;
    case Format::kVop3: return i.operation == op::v_mad_u64_u32 || i.operation == op::v_mad_i64_i32 ? 2 : 1;
    case Format::kMtbuf: return i.operation < op::tbuffer_store_format_x ? i.operation + 1u : 0;
    case Format::kMubuf:
        if (i.operation <= op::buffer_load_format_xyzw) return i.operation + 1u;
        if (i.operation >= op::buffer_load_ubyte && i.operation <= op::buffer_load_dword) return 1;
        if (i.operation == op::buffer_load_dwordx2) return 2;
        if (i.operation == op::buffer_load_dwordx3) return 3;
        if (i.operation == op::buffer_load_dwordx4) return 4;
        return i.operation >= op::buffer_atomic_swap && i.operation < op::buffer_wbinvl1_vol && i.returns;
    case Format::kMimg: {
        if (i.operation >= op::image_store && i.operation <= op::image_store_mip_pck) return 0;
        if (i.operation >= op::image_atomic_swap && i.operation <= op::image_atomic_fmax) return i.returns;
        if (i.operation >= op::image_gather4 && i.operation < op::image_get_lod) return 4;
        return uint32_t(std::bitset<4>(i.mask).count());
    }
    case Format::kDs:
        switch (i.operation) {
        case op::ds_read2_b32: case op::ds_read2st64_b32: case op::ds_read_b64: return 2;
        case op::ds_read2_b64: case op::ds_read2st64_b64: return 4;
        default: return i.operation >= op::ds_add_rtn_u32 && i.operation <= op::ds_append;
        }
    default: return 0;
    }
}

int32_t Program::Known(const Word &word) {
    for (size_t n = words.size(); n-- > 0;)
        if (words[n] == word) return int32_t(n);
    words.push_back(word);
    return int32_t(words.size() - 1);
}

bool Program::IsConstant(int32_t word, uint32_t *value) const {
    if (word < 0 || words[size_t(word)].kind != Word::kConstant) return false;
    *value = words[size_t(word)].value;
    return true;
}

int32_t Program::WordOf(const Operand &o, const Facts &f, uint32_t after) {
    if (o.kind == Operand::kConstant) return Known({Word::kConstant, -1, -1, !after ? o.value : !o.literal && int32_t(o.value) >= -16 && int32_t(o.value) < 0 ? ~0u : 0u});
    if (o.kind == Operand::kScalar && o.index + after < kScalars) return f.word[o.index + after];
    return kSome;
}

void Program::Step(const Instruction &i, Facts *f) {
    const auto constant = [this](uint32_t value) { return Known({Word::kConstant, -1, -1, value}); };
    uint32_t a = 0, b = 0;
    switch (i.format) {
    case Format::kSop1:
    case Format::kSop2:
        if (OnPairs(i)) {
            const Mask from = MaskOf(i.from[0], *f), other = i.format == Format::kSop2 ? MaskOf(i.from[1], *f) : Mask::kAll;
            const Mask exec = f->mask[kExecLo / 2];
            if (SavesExec(i)) {
                SetMask(f, i.to.index, exec);
                SetMask(f, kExecLo, IsMask(from) ? Combine(i, from, exec) : Mask::kUnknown);
                return;
            }
            const auto sources = [&](uint32_t n) { return std::pair(WordOf(i.from[0], *f, n), i.format == Format::kSop2 ? WordOf(i.from[1], *f, n) : 0); };
            const auto low = sources(0), high = sources(1);
            const bool numbers = low.first != kNotANumber && low.second != kNotANumber && high.first != kNotANumber && high.second != kNotANumber;
            Mask result = Mask::kNone;
            if (IsMask(from) && IsMask(other)) {
                if (i.format == Format::kSop2) result = i.operation == op::s_cselect_b64 ? Meet(from, other) : Combine(i, from, other);
                else if (i.operation == op::s_not_b64) result = Not(from);
                else if (i.operation == op::s_cmov_b64) result = Mask::kUnknown;
                else result = from;
                if (result == Mask::kNever) result = Mask::kUnknown;
            }
            const uint32_t to = i.to.index;
            if (to >= kScalars) return;
            const bool moves = i.format == Format::kSop1 && i.operation == op::s_mov_b64;
            SetMask(f, to, result);
            if (numbers) f->word[to] = moves ? low.first : kSome, f->word[to + 1] = moves ? high.first : kSome;
            f->mask[to / 2] = result;
            return;
        }
        if (i.format == Format::kSop1 && i.operation == op::s_getpc_b64) {
            SetNumber(f, i.to.index, Known({Word::kCodeLow, -1, -1, i.next() * 4}));
            SetNumber(f, i.to.index + 1u, Known({Word::kCodeHigh}));
            return;
        }
        if (i.format == Format::kSop1 && i.operation == op::s_mov_b32) return SetNumber(f, i.to.index, WordOf(i.from[0], *f));
        if (i.format == Format::kSop1 && i.operation == op::s_brev_b32 && IsConstant(WordOf(i.from[0], *f), &a)) {
            for (uint32_t n = 0; n < 32; n++) b |= (a >> n & 1) << (31 - n);
            return SetNumber(f, i.to.index, constant(b));
        }
        if (i.format == Format::kSop2) {
            const int32_t first = WordOf(i.from[0], *f), second = WordOf(i.from[1], *f);
            const bool one = IsConstant(first, &a), two = IsConstant(second, &b);
            // An address in the program itself; it does not cross 4 GiB.
            const int32_t code = one ? second : two ? first : -1;
            if (code >= 0 && i.operation == op::s_add_u32 && words[size_t(code)].kind == Word::kCodeLow)
                return SetNumber(f, i.to.index, Known({Word::kCodeLow, -1, -1, words[size_t(code)].value + (one ? a : b)}));
            if (code >= 0 && i.operation == op::s_addc_u32 && words[size_t(code)].kind == Word::kCodeHigh && !(one ? a : b)) return SetNumber(f, i.to.index, code);
            if (one && two)
                switch (i.operation) {
                case op::s_bfm_b32: return SetNumber(f, i.to.index, constant(((1u << (a & 31)) - 1) << (b & 31)));
                case op::s_add_i32: case op::s_add_u32: return SetNumber(f, i.to.index, constant(a + b));
                case op::s_mul_i32: return SetNumber(f, i.to.index, constant(a * b));
                case op::s_lshl_b32: return SetNumber(f, i.to.index, constant(a << (b & 31)));
                default: break;
                }
        }
        SetNumber(f, i.to.index, kSome);
        if (Pair(i)) SetNumber(f, i.to.index + 1u, kSome);
        return;
    case Format::kSopk:
        if (i.operation == op::s_movk_i32) SetNumber(f, i.to.index, constant(uint32_t(i.offset)));
        else if (i.operation == op::s_cmovk_i32 || i.operation == op::s_addk_i32 || i.operation == op::s_mulk_i32) SetNumber(f, i.to.index, kSome);
        return;
    case Format::kSmrd: {
        const uint32_t count = LoadCount(i);
        const int32_t low = f->word[i.resource], high = f->word[i.resource + 1u];
        const bool known = i.operation <= op::s_load_dwordx16 && low >= 0 && high >= 0 && i.offset_is_constant;
        for (uint32_t n = 0; n < count; n++) SetNumber(f, i.to.index + n, known ? Known({Word::kMemory, low, high, uint32_t(i.offset) + n}) : kSome);
        return;
    }
    case Format::kVopc:
        SetMask(f, i.to_scalar.index, Mask::kUnknown);
        if (i.operation & 0x10) SetMask(f, kExecLo, Mask::kUnknown);
        return;
    case Format::kVop1:
    case Format::kVop2:
    case Format::kVop3:
        if (i.to_scalar.kind == Operand::kScalar) SetMask(f, i.to_scalar.index, Mask::kUnknown);
        if (i.to.kind == Operand::kScalar) return SetNumber(f, i.to.index, kSome);
        break;
    default: break;
    }
    const uint32_t count = VectorsWritten(i), first = i.format == Format::kMubuf || i.format == Format::kMtbuf || i.format == Format::kMimg ? i.data : i.to.index;
    const int32_t place = int32_t(&i - instructions.data());
    for (uint32_t n = 0; n < count; n++) f->value[(first + n) & 255] = place * 16 + int32_t(n);
}

std::unique_ptr<Program> ReadProgram(ReadMemory read, void *context, uint64_t address, const Start &start) {
    auto program = std::make_unique<Program>();
    Program &p = *program;
    p.start = start;
    Reader reader{p};
    uint32_t bad = 0;
    for (bool good = false; !good;) {
        const size_t had = p.code.size();
        p.code.resize(had + 1024);
        size_t got = 0;
        // As far as there is memory; its pages are larger than these pieces.
        while (got < 1024 && read(context, address + (had + got) * 4, p.code.data() + had + got, 256)) got += 64;
        p.code.resize(had + got);
        good = DecodeProgram(p.code.data(), uint32_t(p.code.size()), &p.instructions, &bad);
        if (!good && (bad + 2 < p.code.size() || got < 1024 || p.code.size() >= kMostWords)) {
            char text[80];
            snprintf(text, sizeof text, "unknown instruction at %x: %08x", bad, bad < p.code.size() ? p.code[bad] : 0);
            p.error = text;
            return program;
        }
    }
    for (const Instruction &i : p.instructions) {
        p.has_barriers |= Is(i, Format::kSopp, op::s_barrier);
        if (i.format == Format::kDs && i.operation != op::ds_swizzle_b32) (i.shared ? p.appends : p.shares) = true;
    }
    p.in_step = start.in_step && p.shares && !p.has_barriers;
    if (!reader.Blocks()) return program;
    p.pictures_in_step = start.in_step && !p.has_barriers && p.blocks.size() == 1;
    reader.SavedScalars();
    if (!p.error.empty()) return program;
    if (p.in_step) reader.GoTogether();
    if (!reader.Order()) return program;
    reader.Flow();
    reader.Resources();
    reader.Lives();
    reader.Fetches();
    return program;
}

bool Evaluate(const Program &p, const uint32_t *user, uint64_t address, ReadMemory read, void *context, std::vector<uint32_t> *values) {
    values->assign(p.words.size(), 0);
    uint32_t *v = values->data();
    for (size_t n = 0; n < p.words.size(); n++) {
        const Word &w = p.words[n];
        switch (w.kind) {
        case Word::kUser: v[n] = user[w.value & 15]; break;
        case Word::kConstant: v[n] = w.value; break;
        case Word::kCodeLow: v[n] = uint32_t(address + w.value); break;
        case Word::kCodeHigh: v[n] = uint32_t(address >> 32); break;
        case Word::kMemory: break;
        }
    }
    bool all = true;
    for (const Program::Fetch &f : p.fetches) {
        const uint64_t from = (v[f.low] | uint64_t(v[f.high] & 0xFFFF) << 32) + uint64_t(f.offset) * 4;
        all &= from >= 4096 && read(context, from, v + f.first, f.count * 4);
    }
    return all;
}

} // namespace gcn
