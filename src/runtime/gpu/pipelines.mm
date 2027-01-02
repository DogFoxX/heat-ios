#include "pipelines.h"

#include "../core/log.h"
#include "metal_formats.h"

#include <cerrno>
#include <chrono>
#include <string>
#include <utility>

namespace gpu {
namespace {

double Seconds() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

const char *const kRectangleArguments = R"(
#include <metal_stdlib>
using namespace metal;
// in: 4 words for each draw: vertices, instances, the first of each. out: Metal's, then gcn::DrawNumbers.
kernel void main0(device const uint *in [[buffer(0)]], device uint *out [[buffer(1)]], uint i [[thread_position_in_grid]]) {
    device const uint *a = in + i * 4;
    device uint *o = out + i * 12;
    uint count = a[0] / 3 * 6, instances = a[1];
    // Programs wrote these. More than any screen has would only be a mistake that stops the chip.
    if (count > 1u << 18 || instances > 1u << 18 || ulong(count) * instances > 1u << 18) count = instances = 0;
    o[0] = count, o[1] = instances, o[2] = 0, o[3] = a[3];
    o[4] = 0, o[5] = a[2], o[6] = 0, o[7] = 3, o[8] = 1, o[9] = 0;
}
)";

const char *const kCopyWords = R"(
#include <metal_stdlib>
using namespace metal;
kernel void main0(device const uint *from [[buffer(0)]], device uint *to [[buffer(1)]], uint i [[thread_position_in_grid]]) {
    to[i] = from[i];
}
)";

// One thread for each 4 bytes of a row. TestTileTables() has the same in C++.
const char *const kUntile = R"(
#include <metal_stdlib>
using namespace metal;
struct Place { uint width, across, pieces, bytes, row_words; };
kernel void main0(device const uint *memory [[buffer(0)]], device uint *out [[buffer(1)]], device const uint *piece [[buffer(2)]],
                  constant Place &p [[buffer(3)]], constant ushort *order [[buffer(4)]], uint2 at [[thread_position_in_grid]]) {
    uint value = 0, each = p.bytes < 4 ? 4 / p.bytes : 1, words = max(p.bytes / 4, 1u);
    for (uint i = 0; i < each; i++) {
        uint x = at.x * each / words + i;
        if (x >= p.width) break;
        uint o = order[at.y % 8 * 8 + x % 8];
        uint base = piece[(at.y / 8 * p.across + x / 8) * p.pieces + o / 256];
        if (base == ~0u) continue;
        uint from = base + o % 256, word = memory[from / 4 + at.x % words];
        if (p.bytes >= 4) value = word;
        else value |= (word >> (from % 4 * 8) & (p.bytes == 1 ? 0xFFu : 0xFFFFu)) << (i * p.bytes * 8);
    }
    out[at.y * p.row_words + at.x] = value;
}
)";

const char *const kBrightness = R"(
#include <metal_stdlib>
using namespace metal;
kernel void main0(texture2d_array<float> picture [[texture(0)]], device uint *out [[buffer(0)]], uint2 at [[thread_position_in_grid]]) {
    float2 part = float2(picture.get_width(), picture.get_height()) / float2(32.0f, 18.0f);
    float sum = 0.0f, bad = 0.0f;
    for (uint y = 0; y < 4; y++)
        for (uint x = 0; x < 4; x++) {
            float3 c = picture.read(uint2((float2(at) + (float2(x, y) + 0.5f) / 4.0f) * part), 0).rgb;
            if (any((as_type<uint3>(c) & 0x7F800000u) == 0x7F800000u)) bad += 1.0f;
            else sum += clamp(dot(c, float3(0.2126f, 0.7152f, 0.0722f)), 0.0f, 60000.0f);
        }
    out[at.y * 32 + at.x] = as_type<uint>(half2(half(sum / 16.0f), half(bad / 16.0f)));
}
)";

// The game's last program for a world that has the frame's size, without its filter: see world_tables.h.
// tools/test_runtime.py compares the two.
const char *const kFrame = R"(
#include <metal_stdlib>
using namespace metal;
struct Frame { float light, menus, cover; uint across, has_menus, places; };
kernel void main0(texture2d<float> world [[texture(0)]], texture2d<float> curve [[texture(1)]], texture2d<float> menus [[texture(2)]],
                  texture2d<float, access::write> frame [[texture(3)]], sampler smooth [[sampler(0)]], constant Frame &f [[buffer(0)]],
                  constant uint *places [[buffer(1)]], uint2 at [[thread_position_in_grid]]) {
    if (at.x >= frame.get_width() || at.y >= frame.get_height()) return;
    float3 c = f.light * world.read(at).rgb;
    c = float3(curve.sample(smooth, float2(c.r, 0.5f), level(0.0f)).r, curve.sample(smooth, float2(c.g, 0.5f), level(0.0f)).r,
               curve.sample(smooth, float2(c.b, 0.5f), level(0.0f)).r);
    uint place = f.across * (at.y >> 2) + (at.x >> 7);
    if (f.has_menus && place < f.places && (places[place] >> (at.x >> 2 & 31u) & 1u)) {
        float4 m = menus.read(at);
        c = c * (1.0f - f.cover * m.a) + f.menus * m.rgb;
    }
    float3 s = saturate(c);
    s = select(1.055f * exp2(0.416666657f * log2(s)) - 0.055f, 12.92f * s, c <= 0.0031308f);
    frame.write(float4(s.b, s.g, s.r, 1.0f), at); // as the game writes it
}
)";

const char *const kShow = R"(
#include <metal_stdlib>
using namespace metal;
struct Corner { float4 position [[position]]; float2 at; };
vertex Corner corner(uint i [[vertex_id]]) {
    float2 at(i == 1 ? 2 : 0, i == 2 ? 2 : 0);
    return {float4(at.x * 2 - 1, 1 - at.y * 2, 0, 1), at};
}
fragment float4 pixel(Corner in [[stage_in]], texture2d<float> from [[texture(0)]], constant uint &swapped [[buffer(0)]]) {
    constexpr sampler smooth(filter::linear, address::clamp_to_edge);
    float4 c = from.sample(smooth, in.at);
    return float4(swapped ? c.bgr : c.rgb, 1);
}
)";

// Each number once, on as many threads as Metal's compiler, a process of its own, takes at a time.
void OnThreads(size_t count, void (^work)(size_t) __attribute__((noescape))) {
    __block std::atomic<size_t> next{0};
    const size_t threads = std::min(count, std::max<size_t>(2, size_t(NSProcessInfo.processInfo.activeProcessorCount) - 1));
    dispatch_apply(threads, dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^(size_t) {
        for (size_t i; (i = next++) < count;) {
            @autoreleasepool {
                work(i);
            }
        }
    });
}

MTLRenderPipelineDescriptor *DescriptorOf(const PipelineKey &key) {
    MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
    d.vertexFunction = (__bridge id<MTLFunction>)key.vertex;
    d.fragmentFunction = (__bridge id<MTLFunction>)key.pixel;
    d.label = [NSString stringWithFormat:@"%@, %@", d.vertexFunction.label, d.fragmentFunction.label];
    for (uint32_t i = 0; i < 8; i++) {
        if (!key.color[i]) continue;
        MTLRenderPipelineColorAttachmentDescriptor *target = d.colorAttachments[i];
        target.pixelFormat = MTLPixelFormat(key.color[i]);
        target.writeMask = (key.mask[i] & 1 ? MTLColorWriteMaskRed : 0) | (key.mask[i] & 2 ? MTLColorWriteMaskGreen : 0) |
                           (key.mask[i] & 4 ? MTLColorWriteMaskBlue : 0) | (key.mask[i] & 8 ? MTLColorWriteMaskAlpha : 0);
        if (key.blend[i]) SetBlend(target, key.blend[i], key.alpha_written >> i & 1);
    }
    d.depthAttachmentPixelFormat = MTLPixelFormat(key.depth);
    d.stencilAttachmentPixelFormat = MTLPixelFormat(key.stencil);
    if (key.patches) {
        d.maxTessellationFactor = 64;
        d.tessellationFactorFormat = MTLTessellationFactorFormatHalf;
        d.tessellationControlPointIndexType = MTLTessellationControlPointIndexTypeNone;
        d.tessellationFactorStepFunction = MTLTessellationFactorStepFunctionPerPatch;
        // Metal and the PS4 count the corners of a patch the other way round.
        d.tessellationOutputWindingOrder = key.clockwise ? MTLWindingCounterClockwise : MTLWindingClockwise;
        d.tessellationPartitionMode = MTLTessellationPartitionMode(key.division);
        static_assert(MTLTessellationPartitionModePow2 == 0 && MTLTessellationPartitionModeInteger == 1 &&
                      MTLTessellationPartitionModeFractionalOdd == 2 && MTLTessellationPartitionModeFractionalEven == 3);
    }
    return d;
}

} // namespace

size_t PipelineCache::Hash::operator()(const PipelineKey &key) const {
    uint64_t hash = 0xCBF29CE484222325;
    const auto *words = reinterpret_cast<const uint32_t *>(&key);
    for (size_t i = 0; i < sizeof key / 4; i++) hash = (hash ^ words[i]) * 0x100000001B3;
    return size_t(hash ^ hash >> 32);
}

// --- What is compiled already ----------------------------------------------------------------------

PipelineCache &PipelineCache::Shared() {
    static auto *cache = new PipelineCache; // never destroyed: the game's threads outlive main()
    return *cache;
}

void PipelineCache::Count(bool found, double seconds) {
    found ? use_.found++ : use_.built++;
    use_.longest = std::max(use_.longest, seconds);
}

PipelineCache::Use PipelineCache::TakeUse() {
    const std::lock_guard guard(lock_);
    return std::exchange(use_, {});
}

uint64_t PipelineCache::HashOf(const void *function) {
    const auto found = hashes_.find(function);
    return found == hashes_.end() ? 0 : found->second;
}

id<MTLFunction> PipelineCache::Function(id<MTLDevice> device, const std::string &msl, NSString *name, NSError **error) {
    const uint64_t hash = ListHash(msl.data(), msl.size());
    {
        const std::lock_guard guard(lock_);
        const auto found = functions_.find(hash);
        if (found != functions_.end()) return found->second;
    }
    MTLCompileOptions *options = [MTLCompileOptions new];
    options.mathMode = MTLMathModeSafe;
    options.preserveInvariance = YES;
    id<MTLLibrary> library = [device newLibraryWithSource:@(msl.c_str()) options:options error:error];
    id<MTLFunction> function = [library newFunctionWithName:@"main0"];
    if (!function) return nil;
    function.label = name;
    writer_.Program(hash, msl);
    const std::lock_guard guard(lock_);
    const auto [entry, added] = functions_.try_emplace(hash, function);
    if (added) hashes_[(__bridge const void *)function] = hash;
    return entry->second; // of two threads with the same program, one wins
}

id<MTLComputePipelineState> PipelineCache::Dispatch(id<MTLDevice> device, id<MTLFunction> function, uint32_t threads, NSError **error) {
    const std::pair key((__bridge const void *)function, threads);
    uint64_t hash;
    {
        const std::lock_guard guard(lock_);
        const auto found = dispatches_.find(key);
        if (found != dispatches_.end()) {
            Count(true, 0);
            return found->second;
        }
        hash = HashOf(key.first);
    }
    const double start = Seconds();
    MTLComputePipelineDescriptor *d = [MTLComputePipelineDescriptor new];
    d.computeFunction = function;
    d.label = function.label;
    if (threads && threads <= 1024) d.maxTotalThreadsPerThreadgroup = threads;
    id<MTLComputePipelineState> state = [device newComputePipelineStateWithDescriptor:d
                                                                              options:MTLPipelineOptionNone
                                                                           reflection:nil
                                                                                error:error];
    if (!state) return nil;
    if (hash) writer_.Dispatch({hash, threads});
    const std::lock_guard guard(lock_);
    Count(false, Seconds() - start);
    dispatches_[key] = state;
    return state;
}

id<MTLRenderPipelineState> PipelineCache::Draw(id<MTLDevice> device, const PipelineKey &key, NSError **error) {
    PipelineList::Draw listed;
    {
        const std::lock_guard guard(lock_);
        const auto found = draws_.find(key);
        if (found != draws_.end()) {
            Count(true, 0);
            return found->second;
        }
        listed.vertex = HashOf(key.vertex);
        listed.pixel = key.pixel ? HashOf(key.pixel) : 0;
    }
    const double start = Seconds();
    id<MTLRenderPipelineState> state = [device newRenderPipelineStateWithDescriptor:DescriptorOf(key) error:error];
    if (!state) return nil;
    if (listed.vertex && (listed.pixel || !key.pixel)) {
        const auto *bytes = reinterpret_cast<const char *>(&key);
        constexpr size_t kState = offsetof(PipelineKey, color);
        listed.state.assign(bytes + kState, sizeof key - kState);
        writer_.Draw(listed);
    }
    const std::lock_guard guard(lock_);
    Count(false, Seconds() - start);
    draws_[key] = state;
    return state;
}

void PipelineCache::Build(id<MTLDevice> device, const std::string &own, const std::string &shipped,
                          const std::function<void(uint32_t, uint32_t)> &step) {
    const double start = Seconds();
    PipelineList list;
    list.Read(own, HEAT_TRANSLATOR);
    const size_t met = list.size();
    if (!shipped.empty() && !list.Read(shipped, HEAT_TRANSLATOR)) HeatLog("cache", "the app's own list is for another translator");
    if (!writer_.Open(own, HEAT_TRANSLATOR, list)) HeatLog("cache", "%s can't be written: %s", own.c_str(), strerror(errno));

    std::vector<const PipelineList::Draw *> draws;
    for (const auto &[hash, draw] : list.draws) draws.push_back(&draw);
    std::vector<const PipelineList::Dispatch *> dispatches;
    for (const auto &[hash, dispatch] : list.dispatches) dispatches.push_back(&dispatch);
    // Each program is compiled by the first pipeline that needs it, so that what the player sees counted
    // are pipelines all the time. Others that need it too wait for that.
    struct Program {
        const std::string *text;
        std::once_flag once;
        id<MTLFunction> function;
    };
    std::unordered_map<uint64_t, Program> programs;
    for (const auto &[hash, text] : list.programs) programs[hash].text = &text;
    const auto all = uint32_t(dispatches.size() + draws.size());
    __block std::atomic<uint32_t> done{0}, failed{0};
    const auto *draw_list = &draws;
    const auto *dispatch_list = &dispatches;
    const auto *each = &step;
    const auto function = [&programs, device, this](uint64_t hash) -> id<MTLFunction> {
        const auto found = programs.find(hash);
        if (found == programs.end()) return nil;
        Program &p = found->second;
        std::call_once(p.once, [&] { p.function = Function(device, *p.text, @"listed", nil); });
        return p.function;
    };
    const auto *find = &function;
    if (all) step(0, all);
    // Those of programs that compute first: there are few, and none waits for another.
    OnThreads(all, ^(size_t i) {
        if (cancelled_) return;
        if (i < dispatch_list->size()) {
            const PipelineList::Dispatch &d = *(*dispatch_list)[i];
            id<MTLFunction> program = (*find)(d.program);
            failed += !program || !Dispatch(device, program, d.threads, nil);
        } else {
            const PipelineList::Draw &d = *(*draw_list)[i - dispatch_list->size()];
            PipelineKey key;
            constexpr size_t kState = offsetof(PipelineKey, color);
            id<MTLFunction> vertex = (*find)(d.vertex), pixel = d.pixel ? (*find)(d.pixel) : nil;
            const bool good = vertex && (pixel || !d.pixel) && d.state.size() == sizeof key - kState;
            if (good) {
                memcpy(reinterpret_cast<char *>(&key) + kState, d.state.data(), d.state.size());
                key.vertex = (__bridge const void *)vertex, key.pixel = (__bridge const void *)pixel;
            }
            failed += !good || !Draw(device, key, nil);
        }
        (*each)(++done, all);
    });
    HeatLog("cache", "%zu programs, %zu pipelines for draws and %zu for dispatches in %.1f s, %u failed; "
            "%zu pipelines met on this phone, %zu more from the app", programs.size(), draws.size(), dispatches.size(), Seconds() - start,
            failed.load(), met, list.size() - met);
    TakeUse();
}

Pipelines::Pipelines(id<MTLDevice> device) : device_(device) {}

id<MTLFunction> Pipelines::Compile(const std::string &text, const char *name, uint64_t address) {
    NSError *error = nil;
    NSString *label = [NSString stringWithFormat:@"%s 0x%llx", name, address];
    id<MTLFunction> function = PipelineCache::Shared().Function(device_, text, label, &error);
    if (!function) {
        if (failed_++ < 12) {
            // The first line that says what is wrong.
            NSString *said = error.localizedDescription ?: @"no such function";
            const NSRange at = [said rangeOfString:@"error:"];
            if (at.location != NSNotFound) said = [said substringFromIndex:at.location];
            HeatLog("render", "%s program 0x%llx does not compile: %.300s", name, address, said.UTF8String);
        }
        return nil;
    }
    compiled_++;
    return function;
}

Functions &Pipelines::Get(ShaderProgram &program) {
    if (!program.functions) {
        const std::lock_guard guard(lock_);
        functions_.push_back(std::make_unique<Functions>());
        program.functions = functions_.back().get();
    }
    Functions &f = *static_cast<Functions *>(program.functions);
    if (!f.tried && program.error.empty()) {
        f.tried = true;
        const double start = Seconds();
        constexpr const char *kNames[] = {"pixel", "vertex", "patch vertex", "patch control", "patch evaluation", "compute"}; // gcn::Stage
        f.main = Compile(program.metal.text, kNames[size_t(program.stage)], program.address);
        program.metal.text = {}; // the list of pipelines keeps it
        const std::lock_guard guard(lock_);
        library_seconds_ += Seconds() - start;
    }
    return f;
}

void Pipelines::Prepare(const std::vector<ShaderProgram *> &programs, const std::function<void()> &step) {
    const std::vector<ShaderProgram *> *list = &programs;
    const std::function<void()> *each = &step;
    OnThreads(programs.size(), ^(size_t i) {
        ShaderProgram &program = *(*list)[i];
        Get(program);
        if (program.stage == gcn::Stage::kCompute || program.stage == gcn::Stage::kLocal || program.stage == gcn::Stage::kHull) Dispatch(program);
        (*each)();
    });
}

id<MTLComputePipelineState> Pipelines::MakeDispatch(id<MTLFunction> function, uint64_t address, uint32_t threads) {
    if (!function) return nil;
    const double start = Seconds();
    NSError *error = nil;
    id<MTLComputePipelineState> state = PipelineCache::Shared().Dispatch(device_, function, threads, &error);
    if (!state && failed_++ < 12)
        HeatLog("render", "program 0x%llx gives no pipeline: %.300s", address, error.localizedDescription.UTF8String);
    const std::lock_guard guard(lock_);
    pipeline_seconds_ += Seconds() - start;
    return state;
}

id<MTLComputePipelineState> Pipelines::Dispatch(ShaderProgram &program) {
    Functions &f = Get(program);
    if (!f.tried_dispatch) {
        f.tried_dispatch = true;
        const uint32_t *size = program.state.threads;
        const uint32_t threads = size[0] * size[1] * size[2]; // 0: of patches, any number will do
        f.dispatch = MakeDispatch(f.main, program.address, threads);
        if (f.dispatch && f.dispatch.maxTotalThreadsPerThreadgroup < threads) {
            HeatLog("render", "program 0x%llx needs %u threads in a group, only %lu fit", program.address, threads,
                    (unsigned long)f.dispatch.maxTotalThreadsPerThreadgroup);
            f.dispatch = nil;
        }
    }
    return f.dispatch;
}

id<MTLRenderPipelineState> Pipelines::Draw(const PipelineKey &key) {
    const auto known = draws_.find(key);
    if (known != draws_.end()) return known->second;
    const double start = Seconds();
    NSError *error = nil;
    id<MTLRenderPipelineState> state = PipelineCache::Shared().Draw(device_, key, &error);
    if (!state && failed_++ < 12)
        HeatLog("render", "no pipeline of %s, %s: %.400s", ((__bridge id<MTLFunction>)key.vertex).label.UTF8String,
                key.pixel ? ((__bridge id<MTLFunction>)key.pixel).label.UTF8String : "nothing", error.localizedDescription.UTF8String);
    draws_[key] = state;
    pipeline_seconds_ += Seconds() - start;
    return state;
}

size_t Pipelines::Prepare(std::vector<ComingDraw> &draws) {
    std::vector<PipelineKey> keys;
    for (ComingDraw &draw : draws) {
        PipelineKey &key = draw.key;
        key.vertex = (__bridge const void *)Get(*draw.vertex).main;
        if (draw.pixel) key.pixel = (__bridge const void *)Get(*draw.pixel).main;
        if (key.vertex && (key.pixel || !draw.pixel) && !draws_.contains(key)) keys.push_back(key);
    }
    if (keys.empty()) return 0;
    const double start = Seconds();
    const std::vector<PipelineKey> *list = &keys;
    std::vector<id<MTLRenderPipelineState>> made(keys.size());
    auto *states = &made;
    id<MTLDevice> device = device_;
    OnThreads(keys.size(), ^(size_t i) { (*states)[i] = PipelineCache::Shared().Draw(device, (*list)[i], nil); });
    for (size_t i = 0; i < keys.size(); i++)
        if (made[i]) draws_[keys[i]] = made[i]; // the others are tried again, and logged, when they are drawn
    pipeline_seconds_ += Seconds() - start;
    return keys.size();
}

id<MTLComputePipelineState> Pipelines::RectangleArguments() {
    if (!rectangle_arguments_) rectangle_arguments_ = MakeDispatch(Compile(kRectangleArguments, "own", 1), 1);
    return rectangle_arguments_;
}

id<MTLComputePipelineState> Pipelines::CopyWords() {
    if (!copy_words_) copy_words_ = MakeDispatch(Compile(kCopyWords, "own", 4), 4);
    return copy_words_;
}

id<MTLComputePipelineState> Pipelines::Untile() {
    if (!untile_ && !std::exchange(untile_tried_, true)) untile_ = MakeDispatch(Compile(kUntile, "own", 3), 3);
    return untile_;
}

id<MTLComputePipelineState> Pipelines::Brightness() {
    if (!brightness_) brightness_ = MakeDispatch(Compile(kBrightness, "own", 5), 5);
    return brightness_;
}

id<MTLComputePipelineState> Pipelines::Frame() {
    if (!frame_ && !std::exchange(frame_tried_, true)) frame_ = MakeDispatch(Compile(kFrame, "own", 6), 6);
    return frame_;
}

id<MTLRenderPipelineState> Pipelines::Show(MTLPixelFormat format) {
    __strong id<MTLRenderPipelineState> &state = show_[uint32_t(format)];
    if (state) return state;
    NSError *error = nil;
    id<MTLLibrary> library = [device_ newLibraryWithSource:@(kShow) options:nil error:&error];
    MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
    d.label = @"for the display";
    d.vertexFunction = [library newFunctionWithName:@"corner"];
    d.fragmentFunction = [library newFunctionWithName:@"pixel"];
    d.colorAttachments[0].pixelFormat = format;
    if (d.vertexFunction && d.fragmentFunction) state = [device_ newRenderPipelineStateWithDescriptor:d error:&error];
    if (!state && failed_++ < 12) HeatLog("render", "no pipeline for the display: %s", error.localizedDescription.UTF8String);
    return state;
}

void Pipelines::LogUse() const {
    HeatLog("render", "programs: %u in %.1f s of all threads, %zu pipelines for draws, %.1f s waited for pipelines, %u failures",
            compiled_.load(), library_seconds_, draws_.size(), pipeline_seconds_, failed_.load());
}

} // namespace gpu
