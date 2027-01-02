#include "shader_stage.h"

#include "../gcn/operations.h"

#include <algorithm>
#include <cstring>

namespace gpu {
namespace {

// Sony's compiler starts each program with S_MOV_B32 VCC_HI, n: 8 * (n + 1) bytes on is "OrbShdr"
// and what tells it from all others.
constexpr uint32_t kMarkFollows = 0xBEEB03FF;
constexpr uint64_t kMoves = 0x7244FE0D79C22FA9; // HashOf() the program that Moves() knows
// And those that Tile() knows. Both write texel (c[x] + i, c[y] + j) for i < c[width], j < c[height].
struct TileProgram {
    uint64_t hash;
    uint32_t x, y, width, height; // words of its constants
    bool packs;
};
constexpr TileProgram kTiles[] = {
    {0xAE126A0852DE4394, 0, 1, 8, 9, false}, // copies a picture into another
    {0x25BE2AC25B7BD18F, 5, 6, 3, 4, true}, // compresses one into another
};

uint64_t HashOf(const std::vector<uint32_t> &code) {
    uint64_t hash = 0xCBF29CE484222325;
    for (const uint32_t word : code) hash = (hash ^ word) * 0x100000001B3;
    return hash;
}

constexpr size_t kMostMet = 32; // per version

bool OnlyFills(const gcn::Program &p) {
    uint32_t written = 0, read = 0;
    for (const gcn::Resource &r : p.resources) {
        if (r.kind != gcn::Resource::kBuffer && r.kind != gcn::Resource::kConstants) return false;
        (r.written ? written : read)++;
    }
    if (p.start.stage != gcn::Stage::kCompute || written != 1 || read > 1) return false;
    // Another program of this kind makes a pattern of the place.
    return std::none_of(p.instructions.begin(), p.instructions.end(), [](const gcn::Instruction &i) {
        return (i.format == gcn::Format::kVop2 && i.operation == gcn::op::v_xor_b32) || (i.format == gcn::Format::kSop2 && i.operation == gcn::op::s_xor_b32);
    });
}

} // namespace

bool ShaderLibrary::Unchanged(const Code &code, uint64_t address) const {
    if (code.mark_at) {
        uint32_t mark[7];
        return read_(context_, address + code.mark_at, mark, sizeof mark) && !memcmp(mark, code.mark, sizeof mark);
    }
    std::vector<uint32_t> now(code.program->code.size());
    return read_(context_, address, now.data(), now.size() * 4) && now == code.program->code;
}

void ShaderLibrary::Prepare(Code *code, uint64_t address) {
    const std::vector<gcn::Word> &words = code->program->words;
    code->words.assign(words.size(), 0);
    for (size_t n = 0; n < words.size(); n++)
        switch (words[n].kind) {
        case gcn::Word::kUser: code->user.push_back({uint16_t(n), uint16_t(words[n].value & 15)}); break;
        case gcn::Word::kConstant: code->words[n] = words[n].value; break;
        case gcn::Word::kCodeLow: code->words[n] = uint32_t(address + words[n].value); break;
        case gcn::Word::kCodeHigh: code->words[n] = uint32_t(address >> 32); break;
        case gcn::Word::kMemory: break;
        }
}

void ShaderLibrary::Evaluate(const Code &code, const uint32_t user[16], std::vector<uint32_t> *words) const {
    words->resize(code.words.size());
    uint32_t *const v = words->data();
    memcpy(v, code.words.data(), code.words.size() * sizeof *v);
    for (const auto &[word, scalar] : code.user) v[word] = user[scalar];
    for (const gcn::Program::Fetch &f : code.program->fetches) {
        const uint64_t from = (v[f.low] | uint64_t(v[f.high] & 0xFFFF) << 32) + uint64_t(f.offset) * 4;
        if (from >= 4096) read_(context_, from, v + f.first, f.count * 4);
    }
}

// Leaves `found` without a program if the game has set none.
void ShaderLibrary::Add(const Registers &registers, gcn::Stage stage, ShaderStage *found) {
    found->program = nullptr;
    gcn::Start start;
    gcn::State state;
    const uint64_t address = gcn::ReadStage(registers.value, stage, &start, &state, found->user);
    if (!address) return;

    // The same code can serve as two kinds of stage. Programs start at multiples of 256 bytes.
    auto &codes = programs_[address | uint64_t(stage)];
    auto at = std::find_if(codes.begin(), codes.end(), [&](const auto &c) { return c->program->start == start && Unchanged(*c, address); });
    if (at == codes.end()) {
        auto code = std::make_unique<Code>();
        code->program = gcn::ReadProgram(read_, context_, address, start);
        const std::vector<uint32_t> &words = code->program->code;
        if (words.size() > 1 && words[0] == kMarkFollows) {
            code->mark_at = (uint64_t(words[1]) + 1) * 8;
            if (!read_(context_, address + code->mark_at, code->mark, sizeof code->mark) || memcmp(code->mark, "OrbShdr", 7)) code->mark_at = 0;
        }
        code->hash = HashOf(words);
        code->fills = code->program->error.empty() && OnlyFills(*code->program);
        Prepare(code.get(), address);
        codes.push_back(std::move(code));
        at = codes.end() - 1;
    }
    if (at != codes.begin()) std::iter_swap(codes.begin(), at);
    Code &code = *codes.front();
    gcn::Program &program = *code.program;

    Evaluate(code, found->user, &found->words);
    marks_.clear();
    if (program.error.empty()) Marks(program, found->words, &marks_);
    for (auto &version : code.versions)
        if (std::find(version->met.begin(), version->met.end(), marks_) != version->met.end() && version->state == state) {
            found->program = version.get();
            if (&version != &code.versions.front()) std::swap(version, code.versions.front());
            return;
        }
    std::vector<uint32_t> shape;
    if (program.error.empty()) shape = gcn::ShapeOf(program, found->words);
    for (const auto &version : code.versions)
        if (version->shape == shape && version->state == state) {
            found->program = version.get();
            if (version->met.size() >= kMostMet) version->met.clear();
            version->met.push_back(marks_);
            return;
        }
    auto version = std::make_unique<ShaderProgram>();
    version->program = &program;
    version->stage = stage;
    version->address = address;
    version->state = state;
    version->metal = gcn::WriteMetal(program, state, shape);
    version->error = version->metal.error;
    version->shape = std::move(shape);
    version->met.push_back(marks_);
    versions_++;
    found->program = version.get();
    new_.push_back(version.get());
    code.versions.push_back(std::move(version));
}

void ShaderLibrary::Marks(const gcn::Program &program, const std::vector<uint32_t> &words, std::vector<uint32_t> *marks) {
    marks->clear();
    for (const gcn::Resource &r : program.resources) {
        const auto word = [&](int n) { return r.words[n] >= 0 ? words[size_t(r.words[n])] : 0; };
        const uint32_t second = word(1);
        switch (r.kind) {
        case gcn::Resource::kConstants: break;
        case gcn::Resource::kBuffer: // stride, swizzled, whether it is bound; format, order, thread added
            marks->push_back((second & 0xBFFF0000) | uint32_t((word(0) || second & 0xFFF) && word(2)));
            marks->push_back(word(3) & 0x0087FFFF);
            break;
        case gcn::Resource::kImage: // kind of numbers, whether it is bound; type, order
            marks->push_back((second & 0x3C000000) | uint32_t(word(0) || second & 0x3F));
            marks->push_back(word(3) & 0xF0000FFF);
            break;
        case gcn::Resource::kSampler: marks->push_back(word(2) & 0x3FFF); break; // bias
        }
    }
}

void ShaderLibrary::ForDraw(const Registers &registers, std::vector<ShaderStage> *stages) {
    const uint32_t enabled = registers.value[kShaderStages];
    const bool hull = enabled >> 2 & 1, geometry = enabled >> 5 & 1;
    size_t count = 0;
    const auto add = [&](gcn::Stage stage) {
        if (stages->size() <= count) stages->emplace_back();
        Add(registers, stage, &(*stages)[count]);
        if ((*stages)[count].program) count++;
    };
    if (!geometry) { // Heat has no programs that make shapes
        if (hull) add(gcn::Stage::kLocal), add(gcn::Stage::kHull);
        add(hull ? gcn::Stage::kDomain : gcn::Stage::kVertex);
        if (count != (hull ? 3 : 1)) count = 0;
        else add(gcn::Stage::kPixel);
    }
    stages->resize(count);
}

void ShaderLibrary::ForDispatch(const Registers &registers, std::vector<ShaderStage> *stages) {
    stages->resize(1);
    Add(registers, gcn::Stage::kCompute, &stages->front());
    if (!stages->front().program) stages->clear();
}

void ShaderLibrary::Words(const ShaderStage &stage, size_t resource, uint32_t words[8]) {
    const gcn::Resource &r = stage.program->resources()[resource];
    for (int n = 0; n < 8; n++) words[n] = r.words[n] >= 0 ? stage.words[size_t(r.words[n])] : 0;
}

bool ShaderLibrary::Buffer(const ShaderStage &stage, size_t resource, gcn::BufferDescriptor *buffer) {
    const auto kind = stage.program->resources()[resource].kind;
    if (kind != gcn::Resource::kBuffer && kind != gcn::Resource::kConstants) return false;
    uint32_t words[8];
    Words(stage, resource, words);
    *buffer = gcn::DecodeBuffer(words);
    return buffer->bound() && buffer->size_bytes();
}

bool ShaderLibrary::Image(const ShaderStage &stage, size_t resource, gcn::ImageDescriptor *image) {
    if (stage.program->resources()[resource].kind != gcn::Resource::kImage) return false;
    uint32_t words[8];
    Words(stage, resource, words);
    *image = gcn::DecodeImage(words);
    return image->valid && image->base_address;
}

bool ShaderLibrary::Moves(const ShaderStage &stage, uint64_t groups, MemoryMove *move, uint64_t *numbers) const {
    const ShaderProgram &p = *stage.program;
    // 64 threads a group, each copies word source[c[2] + i] to target[c[1] + i] if i < c[0].
    // `replay` counts what it finds in a recording.
    if (!groups || p.resources().size() != 3 || programs_.at(p.address | uint64_t(p.stage)).front()->hash != kMoves) return false;
    gcn::BufferDescriptor constants, source, target;
    bool good = true;
    for (size_t n = 0; n < 3; n++) {
        const gcn::Resource &r = p.resources()[n];
        good &= Buffer(stage, n, r.kind == gcn::Resource::kConstants ? &constants : r.written ? &target : &source);
    }
    uint32_t c[3];
    if (!good || !read_(context_, constants.base_address, c, sizeof c)) return false;
    const uint64_t from = source.size_bytes() / 4, to = target.size_bytes() / 4;
    const uint64_t words = std::min({groups * 64, uint64_t(c[0]), to > c[1] ? to - c[1] : 0});
    *numbers = constants.base_address;
    *move = {source.base_address + uint64_t(c[2]) * 4, target.base_address + uint64_t(c[1]) * 4, words * 4};
    return words && c[2] + words <= from; // past the end it reads zeros
}

bool ShaderLibrary::Tile(const ShaderStage &stage, const uint32_t groups[3], TileWrite *write) const {
    const ShaderProgram &p = *stage.program;
    const std::vector<gcn::Resource> &all = p.resources();
    if (all.size() < 3 || all.size() > 4 || p.state.threads[0] != 8 || p.state.threads[1] != 8) return false;
    const uint64_t hash = programs_.at(p.address | uint64_t(p.stage)).front()->hash;
    const auto known = std::find_if(std::begin(kTiles), std::end(kTiles), [&](const TileProgram &t) { return t.hash == hash; });
    if (known == std::end(kTiles)) return false;
    for (size_t n = 0; n < all.size(); n++) {
        gcn::BufferDescriptor constants;
        uint32_t c[12];
        if (all[n].kind != gcn::Resource::kConstants) continue;
        if (!Buffer(stage, n, &constants) || constants.size_bytes() < sizeof c || !read_(context_, constants.base_address, c, sizeof c)) return false;
        write->area = {c[known->x], c[known->y], std::min(c[known->width], groups[0] * 8), std::min(c[known->height], groups[1] * 8)};
        write->packs = known->packs;
        write->resource = n;
        write->at[0] = known->x, write->at[1] = known->y;
        return true;
    }
    return false;
}

bool ShaderLibrary::Fills(const ShaderStage &stage, gcn::BufferDescriptor *target, uint64_t *source) {
    const ShaderProgram &p = *stage.program;
    if (p.stage != gcn::Stage::kCompute || !OnlyFills(*p.program)) return false;
    *source = 0;
    bool good = false;
    for (size_t n = 0; n < p.resources().size(); n++) {
        gcn::BufferDescriptor d;
        const bool bound = Buffer(stage, n, &d);
        if (p.resources()[n].written) *target = d, good = bound;
        else if (!bound || d.size_bytes() > 16) return false;
        else *source = d.base_address;
    }
    return good;
}

void ShaderLibrary::Resources(const ShaderStage &stage, std::vector<BoundBuffer> *buffers, std::vector<BoundImage> *images) {
    const std::vector<gcn::Resource> &all = stage.program->resources();
    for (size_t n = 0; n < all.size(); n++) {
        gcn::BufferDescriptor buffer;
        BoundImage image;
        if (Buffer(stage, n, &buffer)) {
            buffers->push_back({buffer.base_address, buffer.size_bytes(), all[n].written});
        } else if (Image(stage, n, &image.description)) {
            image.address = image.description.base_address;
            image.written = all[n].storage;
            if (Describe(image.description, &image.surface)) images->push_back(image);
        }
    }
}

void ShaderLibrary::Each(const std::function<void(ShaderProgram &)> &each) const {
    for (const auto &[key, codes] : programs_)
        for (const auto &code : codes)
            for (const auto &version : code->versions) each(*version);
}

bool Describe(const gcn::ImageDescriptor &d, Surface *s) {
    if (!d.valid) return false;
    *s = {};
    s->tile_mode = d.tiling_index;
    s->element_bytes = ElementBytes(d.data_format, &s->blocks);
    s->samples = std::max(1u, d.num_samples);
    s->width = d.width;
    s->height = d.height;
    s->pitch = d.pitch;
    s->volume = d.type == gcn::kImage3D;
    // Of arrays the descriptor's depth is the number of layers.
    s->depth = s->volume ? std::max(1u, d.depth) : 1;
    s->levels = std::max(1u, d.num_levels);
    s->layers = s->volume ? 1 : std::max(1u, d.num_layers);
    s->power_of_two = d.pow2pad;
    return s->element_bytes != 0;
}

} // namespace gpu
