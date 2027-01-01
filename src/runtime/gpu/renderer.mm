#include "renderer.h"

#include "graphics_settings.h"

#include "../core/log.h"
#include "metal_formats.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

namespace gpu {
namespace {

constexpr uint64_t kSharedDataBytes = 64 << 10;
constexpr uint32_t kArgumentsAtOnce = 64, kArgumentsBytes = 48; // of indirect draws of rectangles
constexpr uint32_t kEncodersPerPair = 32, kMostResolved = 32 << 10, kSlowest = 30;
constexpr double kTimeEach = 10; // seconds

double Seconds() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

float Float(uint32_t bits) {
    float value;
    memcpy(&value, &bits, sizeof value);
    return value;
}

MTLTextureType TypeOf(gcn::View view) {
    return view == gcn::View::k3D           ? MTLTextureType3D
           : view == gcn::View::k2DArray   ? MTLTextureType2DArray
           : view == gcn::View::kCubeArray ? MTLTextureTypeCubeArray
                                           : MTLTextureType2D;
}

bool WritesStencil(const DepthTest &test) {
    return test.stencil && ((test.front.write_mask && (test.front.fail | test.front.pass | test.front.depth_fail)) ||
                            (test.back.write_mask && (test.back.fail | test.back.pass | test.back.depth_fail)));
}

} // namespace

Renderer::Renderer(id<MTLDevice> device, GuestMemory memory, ReadGuest read, Host &host)
    : device_(device), memory_(memory), commands_(device), guest_(device, memory),
      textures_(device, commands_, guest_, pipelines_, memory), shaders_(read, nullptr), pipelines_(device),
      submissions_(memory, *this), host_(host), upscaler_(device) {
    empty_ = [device newBufferWithLength:1 << 20 options:MTLResourceStorageModeShared];
    shared_data_ = [device newBufferWithLength:kSharedDataBytes options:MTLResourceStorageModeShared];
    empty_.label = @"empty";
    shared_data_.label = @"shared data";
    submissions_.set_now([this] { return commands_.pair(); });
    commands_.set_repair([this](const std::vector<Commands::Change> &changes) { Repair(changes); });
}

Renderer::~Renderer() { commands_.Wait(); }

void Renderer::Run(Queue &queue, uint64_t address, uint32_t words) {
    @autoreleasepool {
        submissions_.Settle(commands_.settled());
        if (!submissions_.Submit(queue, address, words)) LeaveOut("commands outside the game's memory");
        FinishMove();
    }
}

void Renderer::Then(Queue &queue, std::function<void()> work) {
    @autoreleasepool {
        submissions_.Settle(commands_.settled());
        submissions_.Then(queue, [this, work = std::move(work)] {
            FinishMove();
            work();
        });
        FinishMove();
    }
}

bool Renderer::Continue(bool force) {
    @autoreleasepool {
        submissions_.Settle(commands_.settled());
        counts_.unmet += submissions_.Continue(force);
        FinishMove();
    }
    return submissions_.stopped();
}

void Renderer::Forget(Queue &queue) { submissions_.Forget(queue); }

void Renderer::MemoryChanged(uint64_t address, uint64_t bytes) {
    submissions_.MemoryChanged(address, bytes);
    textures_.MemoryChanged(address, bytes, false);
}

void Renderer::MemoryMapped(uint64_t address, uint64_t bytes) {
    guest_.Drop(address, bytes);
    submissions_.MemoryChanged(address, bytes);
    textures_.MemoryMapped(address, bytes);
}

void Renderer::Repair(const std::vector<Commands::Change> &changes) {
    uint64_t bytes = 0;
    for (const Commands::Change &c : changes) {
        auto *to = static_cast<uint8_t *>(memory_.At(c.target, c.bytes));
        const void *from = c.source ? memory_.At(c.source, c.bytes) : nullptr;
        if (!to || (c.source && !from)) continue;
        if (from) memmove(to, from, c.bytes);
        else for (uint64_t i = 0; i < c.bytes; i++) to[i] = uint8_t(c.value >> 8 * (i & 3));
        bytes += c.bytes;
    }
    if (!changes.empty() && repaired_++ < 12)
        HeatLog("render", "lost work done again by the processor: %zu copies of the game's memory, %llu KiB", changes.size(), bytes >> 10);
}

void Renderer::KeepOrder() {
    if (!guest_.TakeReplaced()) return;
    commands_.Order();
}

void Renderer::Present(uint64_t address) {
    frame_++;
    send_ = false;
    WatchFlicker(address);
    textures_.GiveBack();
    if (!commands_.empty()) commands_.Commit();
    if (const uint64_t pair = commands_.TakeLost()) textures_.Lost(pair);
    textures_.Presented();
    commands_.Trim();
    TimeFrame();
    if (resolved_.size() > kMostResolved) resolved_.clear();
    anisotropy_ = wanted_anisotropy;
}

// Which picture of a frame goes black for a moment, for the log.
void Renderer::WatchFlicker(uint64_t shown) {
    constexpr size_t kMostPictures = 48, kEach = Flicker::kCells * 4;
    const uint64_t since = std::exchange(watched_number_, textures_.number());
    if (!HeatLogIsDebug()) return;
    if (!watched_) watched_ = std::make_shared<Watched>();
    const auto read = std::find_if(std::begin(watched_->reads), std::end(watched_->reads), [](const auto &r) { return !r.busy; });
    id<MTLComputePipelineState> pipeline = pipelines_.Brightness();
    if (read == std::end(watched_->reads) || !pipeline) return;
    if (!read->buffer) read->buffer = [device_ newBufferWithLength:kMostPictures * kEach options:MTLResourceStorageModeShared];
    if (!read->buffer) return;
    std::vector<Flicker::Look> looks;
    const Picture *const display = textures_.Drawn(shown);
    id<MTLComputeCommandEncoder> compute = nil;
    for (const Picture *p : textures_.DrawnSince(since)) {
        if (looks.size() == kMostPictures) break;
        if (p->depth || p->surface.width < 240 || p->texture.textureType != MTLTextureType2D || !(p->texture.usage & MTLTextureUsageShaderRead)) continue;
        switch (p->texture.pixelFormat) {
            case MTLPixelFormatRGBA16Float: case MTLPixelFormatRG11B10Float: case MTLPixelFormatRGBA8Unorm: case MTLPixelFormatRGBA8Unorm_sRGB:
            case MTLPixelFormatBGRA8Unorm: case MTLPixelFormatBGRA8Unorm_sRGB: case MTLPixelFormatRGB10A2Unorm: case MTLPixelFormatBGR10A2Unorm:
            case MTLPixelFormatR16Float: case MTLPixelFormatRG16Float: case MTLPixelFormatR32Float: case MTLPixelFormatRGBA16Unorm: break;
            default: continue;
        }
        if (!compute) {
            commands_.End(); // what an open one has set is not ours to change
            compute = commands_.Compute();
            commands_.Name(@"a look for flicker");
            [compute setComputePipelineState:pipeline];
        }
        [compute setTexture:p->texture atIndex:0];
        [compute setBuffer:read->buffer offset:looks.size() * kEach atIndex:0];
        [compute dispatchThreads:MTLSizeMake(Flicker::kAcross, Flicker::kDown, 1) threadsPerThreadgroup:MTLSizeMake(Flicker::kAcross, Flicker::kDown, 1)];
        char name[64];
        snprintf(name, sizeof name, "%ux%u 0x%llx format %u", p->surface.width, p->surface.height, p->address, uint32_t(p->texture.pixelFormat));
        // The pictures for the display take turns.
        looks.push_back({p == display ? 1 : p->address * 31 + p->surface.width * 7 + uint64_t(p->texture.pixelFormat), name});
    }
    if (!compute) return;
    commands_.End();
    read->busy = true;
    commands_.Then([watched = watched_, read, looks = std::move(looks), frame = frame_]() mutable {
        const auto *values = static_cast<const uint32_t *>(read->buffer.contents);
        for (Flicker::Look &look : looks)
            for (size_t c = 0; c < Flicker::kCells; c++, values++) look.bright[c] = Flicker::Small(*values & 0xFFFF), look.bad[c] = Flicker::Small(*values >> 16);
        read->busy = false;
        for (const std::string &line : watched->flicker.Frame(frame, looks, 1)) HeatLog("flicker", "%s", line.c_str());
    });
}

// Now and then what the graphics chip spends one frame on, for the log.
void Renderer::TimeFrame() {
    if (commands_.timed()) { // that was it
        commands_.set_timed(false);
        timed_pair_ = commands_.pair() - 1;
    } else if (timed_pair_ && commands_.done() >= timed_pair_) {
        timed_pair_ = 0;
        const std::vector<Commands::Timed> times = commands_.TakeTimes();
        double all = 0;
        for (const Commands::Timed &t : times) all += t.seconds;
        std::string text;
        for (size_t i = 0; i < times.size() && i < kSlowest; i++) {
            char part[160];
            snprintf(part, sizeof part, "%s%.2f ms %s (%u)", i % 6 ? ", " : i ? "\n    " : "\n    ", times[i].seconds * 1000, times[i].name.c_str(), times[i].count);
            text += part;
        }
        HeatLogDebug("render", "a frame by its parts, %.1f ms in all; the slowest:%s", all * 1000, text.c_str());
    } else if (!timed_pair_ && HeatLogIsDebug() && Seconds() - timed_at_ > kTimeEach) {
        timed_at_ = Seconds();
        commands_.set_timed(true);
    }
}

bool Renderer::Show(uint64_t address, uint32_t format, id<MTLTexture> to) {
    @autoreleasepool {
        Picture *p = textures_.Drawn(address);
        if (!p || p->depth || p->volume()) {
            MTLRenderPassDescriptor *black = [MTLRenderPassDescriptor new];
            black.colorAttachments[0].texture = to;
            black.colorAttachments[0].loadAction = MTLLoadActionClear;
            black.colorAttachments[0].storeAction = MTLStoreActionStore;
            black.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 1);
            commands_.Render(black, @"nothing for the display");
            commands_.End();
            return false;
        }
        textures_.FinishClears(*p);
        const MTLPixelFormat plain = PlainFormat(p->format);
        id<MTLRenderPipelineState> pipeline = pipelines_.Show(to.pixelFormat);
        id<MTLTexture> from = [p->texture newTextureViewWithPixelFormat:plain
                                                            textureType:MTLTextureType2D
                                                                 levels:NSMakeRange(0, 1)
                                                                 slices:NSMakeRange(0, 1)];
        if (!pipeline || !from) return LeaveOut("the picture for the display");
        bool blue_first = plain == MTLPixelFormatBGRA8Unorm || plain == MTLPixelFormatBGR10A2Unorm;
        bool wanted = blue_first;
        if (format == 0x80000000) wanted = true;       // A8R8G8B8
        else if (format == 0x80002200) wanted = false; // A8B8G8R8
        const uint32_t swapped = wanted != blue_first;
        MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor new];
        pass.colorAttachments[0].texture = to;
        pass.colorAttachments[0].loadAction = MTLLoadActionDontCare;
        pass.colorAttachments[0].storeAction = MTLStoreActionStore;
        id<MTLRenderCommandEncoder> render = commands_.Render(pass, @"for the display");
        [render setRenderPipelineState:pipeline];
        [render setFragmentTexture:from atIndex:0];
        [render setFragmentBytes:&swapped length:sizeof swapped atIndex:0];
        [render drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        commands_.End();
        textures_.Use(*p);
        return true;
    }
}

Renderer::Counts Renderer::TakeCounts() {
    Counts counts = std::move(counts_);
    counts_ = {};
    return counts;
}

bool Renderer::LeaveOut(const char *reason) {
    counts_.left_out[reason]++;
    return false;
}

// --- Encoders -------------------------------------------------------------------------------------

void Renderer::Select(id encoder, uint64_t number, Open which) {
    bound_ = &bounds_[which];
    encoder_ = encoder;
    if (bound_->encoder == number) return;
    *bound_ = {};
    bound_->encoder = number;
}

void Renderer::KeepApart(id<MTLComputeCommandEncoder> compute) {
    counts_.jobs++;
    if (!order_.Waits(commands_.encoder())) return;
    counts_.barriers++;
    [compute memoryBarrierWithScope:MTLBarrierScopeBuffers | MTLBarrierScopeTextures];
}

void Renderer::SetBuffer(Where where, uint32_t slot, id<MTLBuffer> buffer, uint64_t offset) {
    if (slot >= 31) return;
    if (!buffer) buffer = empty_, offset = 0; // out of memory
    __unsafe_unretained id<MTLBuffer> &known = bound_->buffer[where][slot];
    uint64_t &known_offset = bound_->offset[where][slot];
    if (known == buffer && known_offset == offset) return;
    const bool moved = known == buffer;
    known = buffer;
    known_offset = offset;
    switch (where) {
        case kVertex:
            if (moved) [(id<MTLRenderCommandEncoder>)encoder_ setVertexBufferOffset:offset atIndex:slot];
            else [(id<MTLRenderCommandEncoder>)encoder_ setVertexBuffer:buffer offset:offset atIndex:slot];
            break;
        case kPixel:
            if (moved) [(id<MTLRenderCommandEncoder>)encoder_ setFragmentBufferOffset:offset atIndex:slot];
            else [(id<MTLRenderCommandEncoder>)encoder_ setFragmentBuffer:buffer offset:offset atIndex:slot];
            break;
        case kCompute:
            if (moved) [(id<MTLComputeCommandEncoder>)encoder_ setBufferOffset:offset atIndex:slot];
            else [(id<MTLComputeCommandEncoder>)encoder_ setBuffer:buffer offset:offset atIndex:slot];
            break;
    }
}

void Renderer::SetBytes(Where where, uint32_t slot, const void *bytes, size_t length) {
    if (length > 4096) {
        const Slice slice = commands_.Take(length, 256);
        if (!slice.bytes) return;
        memcpy(slice.bytes, bytes, length);
        SetBuffer(where, slot, slice.buffer, slice.offset);
        return;
    }
    if (slot >= 31) return;
    bound_->buffer[where][slot] = nil;
    switch (where) {
        case kVertex: [(id<MTLRenderCommandEncoder>)encoder_ setVertexBytes:bytes length:length atIndex:slot]; break;
        case kPixel: [(id<MTLRenderCommandEncoder>)encoder_ setFragmentBytes:bytes length:length atIndex:slot]; break;
        case kCompute: [(id<MTLComputeCommandEncoder>)encoder_ setBytes:bytes length:length atIndex:slot]; break;
    }
}

void Renderer::SetTexture(Where where, uint32_t slot, id<MTLTexture> texture) {
    if (slot >= 128 || bound_->texture[where][slot] == texture) return;
    bound_->texture[where][slot] = texture;
    switch (where) {
        case kVertex: [(id<MTLRenderCommandEncoder>)encoder_ setVertexTexture:texture atIndex:slot]; break;
        case kPixel: [(id<MTLRenderCommandEncoder>)encoder_ setFragmentTexture:texture atIndex:slot]; break;
        case kCompute: [(id<MTLComputeCommandEncoder>)encoder_ setTexture:texture atIndex:slot]; break;
    }
}

void Renderer::SetSampler(Where where, uint32_t slot, id<MTLSamplerState> sampler) {
    if (slot >= 16 || bound_->sampler[where][slot] == sampler) return;
    bound_->sampler[where][slot] = sampler;
    switch (where) {
        case kVertex: [(id<MTLRenderCommandEncoder>)encoder_ setVertexSamplerState:sampler atIndex:slot]; break;
        case kPixel: [(id<MTLRenderCommandEncoder>)encoder_ setFragmentSamplerState:sampler atIndex:slot]; break;
        case kCompute: [(id<MTLComputeCommandEncoder>)encoder_ setSamplerState:sampler atIndex:slot]; break;
    }
}

bool Renderer::SetPipeline(const PipelineKey &key) {
    id<MTLRenderPipelineState> pipeline = pipelines_.Draw(key);
    if (!pipeline) return LeaveOut("no pipeline");
    if (bound_->pipeline != pipeline) [(id<MTLRenderCommandEncoder>)encoder_ setRenderPipelineState:pipeline];
    bound_->pipeline = pipeline;
    return true;
}

id<MTLSamplerState> Renderer::Sampler(const uint32_t descriptor[4], bool compares) {
    __strong id<MTLSamplerState> &state = samplers_[{descriptor[0], descriptor[1], descriptor[2], descriptor[3], compares | anisotropy_ << 1}];
    if (!state) state = MakeSampler(device_, descriptor, compares, anisotropy_);
    return state;
}

id<MTLDepthStencilState> Renderer::DepthState(const DepthTest &test) {
    std::array<uint32_t, 16> key = {test.write, test.function, test.stencil};
    size_t at = 3;
    if (test.stencil)
        for (const StencilFace &face : {test.front, test.back})
            for (uint32_t value : {face.function, face.fail, face.pass, face.depth_fail, face.read_mask, face.write_mask})
                key[at++] = value;
    __strong id<MTLDepthStencilState> &state = depth_tests_[key];
    if (!state) state = MakeDepthTest(device_, test);
    return state;
}

void Renderer::SetState(const Registers &registers, const Raster &r, const DepthTest &test) {
    auto render = (id<MTLRenderCommandEncoder>)encoder_;
    const Raster &old = bound_->raster;
    const bool all = !bound_->state;
    if (all || r.x != old.x || r.y != old.y || r.width != old.width || r.height != old.height || r.nearest != old.nearest ||
        r.farthest != old.farthest)
        [render setViewport:MTLViewport{r.x, r.y, r.width, r.height, r.nearest, r.farthest}];
    if (all || r.left != old.left || r.top != old.top || r.right != old.right || r.bottom != old.bottom)
        [render setScissorRect:MTLScissorRect{r.left, r.top, r.right - r.left, r.bottom - r.top}];
    if (all || r.cull_front != old.cull_front || r.cull_back != old.cull_back)
        [render setCullMode:r.cull_front ? MTLCullModeFront : r.cull_back ? MTLCullModeBack : MTLCullModeNone];
    if (all || r.clockwise != old.clockwise)
        [render setFrontFacingWinding:r.clockwise ? MTLWindingClockwise : MTLWindingCounterClockwise];
    if (all || r.wireframe != old.wireframe)
        [render setTriangleFillMode:r.wireframe ? MTLTriangleFillModeLines : MTLTriangleFillModeFill];
    if (all || r.depth_clip != old.depth_clip)
        [render setDepthClipMode:r.depth_clip ? MTLDepthClipModeClip : MTLDepthClipModeClamp];
    if (all || r.bias != old.bias || r.bias_slope != old.bias_slope || r.bias_clamp != old.bias_clamp)
        [render setDepthBias:r.bias slopeScale:r.bias_slope clamp:r.bias_clamp];
    bound_->raster = r;
    if (pass_.depth) {
        id<MTLDepthStencilState> state = DepthState(test);
        if (bound_->depth_test != state) [render setDepthStencilState:state];
        bound_->depth_test = state;
        if (test.stencil && (all || bound_->stencil[0] != test.front.reference || bound_->stencil[1] != test.back.reference)) {
            bound_->stencil[0] = test.front.reference, bound_->stencil[1] = test.back.reference;
            [render setStencilFrontReferenceValue:test.front.reference backReferenceValue:test.back.reference];
        }
        const float bounds[2] = {test.bounds ? test.nearest : 0, test.bounds ? test.farthest : 1};
        if (memcmp(bound_->bounds, bounds, sizeof bounds)) {
            memcpy(bound_->bounds, bounds, sizeof bounds);
            if (@available(iOS 26.0, *)) [render setDepthTestMinBound:bounds[0] maxBound:bounds[1]];
        }
    }
    const uint32_t *blend = registers.value + kBlendColor;
    if (all || memcmp(bound_->blend, blend, sizeof bound_->blend)) {
        memcpy(bound_->blend, blend, sizeof bound_->blend);
        [render setBlendColorRed:Float(blend[0]) green:Float(blend[1]) blue:Float(blend[2]) alpha:Float(blend[3])];
    }
    bound_->state = true;
}

// --- Resources ------------------------------------------------------------------------------------

void Renderer::ResolveTexture(const ShaderStage &stage, uint32_t index, std::vector<Texture> *out) {
    const gcn::Resource &r = stage.program->resources()[index];
    std::array<uint32_t, 10> key;
    ShaderLibrary::Words(stage, index, key.data());
    const gcn::ImageDescriptor description = gcn::DecodeImage(key.data());
    const bool good = description.valid && description.base_address;
    Texture t;
    t.resource = index;
    t.slot = uint32_t(stage.program->slot(index));
    t.type = TypeOf(good ? gcn::ViewOf(description, r) : r.array ? gcn::View::k2DArray : gcn::View::k2D);
    t.written = r.storage;
    t.description = description;
    if (r.storage) t.only = int(description.base_level);
    const char *known_why = "";
    if (good && r.storage && tile_.to) { // the only one that such a program writes to
        t.texture = textures_.Tile(description, t.type, tile_.width, tile_.height);
        t.written = false; // PutTile() says so of the right one
        out->push_back(t);
        return;
    }
    if (good) {
        key[8] = uint32_t(t.type) | r.storage << 8 | r.compares << 9;
        key[9] = uint32_t(t.only);
        Resolved &known = resolved_[key];
        if (known.picture && known.version == known.picture->version &&
            textures_.Update(*known.picture) && known.version == known.picture->version) {
            t.picture = known.picture;
            t.texture = known.texture;
        } else if ((t.picture = textures_.Read(description, r.storage))) {
            t.texture = textures_.View(*t.picture, description, t.type, t.only);
            known = {t.picture, t.texture, t.picture->version, description, textures_.why()};
        }
        known_why = known.why;
        if (t.picture && r.compares && !t.picture->depth) {
            t.texture = textures_.AsDepth(*t.picture, description, t.type);
            if (!t.texture) LeaveOut("depth from a picture that is none");
        }
    }
    if (t.texture && r.storage) {
        t.level = std::min(uint32_t(t.only), t.picture->surface.levels - 1);
        t.layer = t.picture->volume() ? 0 : description.base_array;
        t.layers = t.picture->volume() || t.type == MTLTextureType2D
                       ? 1 : std::max(description.last_array, description.base_array) - description.base_array + 1;
    }
    if (!t.texture) {
        if (good) LeaveOut(t.picture ? known_why : textures_.why());
        t.picture = nullptr;
        const gcn::NumberKind kind = good ? gcn::KindOf(description) : gcn::NumberKind::kFloat;
        t.texture = textures_.Empty(t.type, kind != gcn::NumberKind::kFloat, r.compares, r.storage);
    }
    out->push_back(t);
}

void Renderer::ResolveTextures() {
    const double start = Seconds();
    const uint64_t pair = commands_.pair();
    // Finding one picture can replace the texture of another that was found before.
    for (uint32_t attempt = 0; attempt < 4; attempt++) {
        const uint64_t remade = textures_.remade();
        for (size_t s = 0; s < stages_.size() && s < std::size(bindings_); s++) {
            bindings_[s].clear();
            const std::vector<gcn::Resource> &all = stages_[s].program->resources();
            for (uint32_t i = 0; i < all.size(); i++)
                if (all[i].kind == gcn::Resource::kImage) ResolveTexture(stages_[s], i, &bindings_[s]);
        }
        if (textures_.remade() == remade) break;
    }
    if (commands_.pair() != pair) KeepFound(); // filling one sent it off
    counts_.texture_seconds += Seconds() - start;
}

void Renderer::Bind(const ShaderStage &stage, const std::vector<Texture> &textures, Where where, const Registers &registers) {
    const ShaderProgram &program = *stage.program;
    const std::vector<gcn::Resource> &all = program.resources();
    available_.assign(all.size(), 0);
    for (size_t i = 0; i < all.size(); i++) {
        const gcn::Resource &r = all[i];
        const auto slot = uint32_t(program.slot(i));
        if (r.kind == gcn::Resource::kImage) continue;
        if (r.kind == gcn::Resource::kSampler) {
            uint32_t words[8];
            ShaderLibrary::Words(stage, i, words);
            SetSampler(where, slot, Sampler(words, r.compares));
            continue;
        }
        gcn::BufferDescriptor d;
        GuestBuffers::Place place;
        if (ShaderLibrary::Buffer(stage, i, &d)) {
            if (d.base_address & 3) LeaveOut("buffer that does not start at a word");
            place = guest_.At(d.base_address & ~3ull, d.size_bytes());
            if (!place.buffer) LeaveOut("buffer outside the game's memory");
        }
        if (!place.buffer) {
            SetBuffer(where, slot, empty_, 0);
            continue;
        }
        const uint64_t bytes = std::min({d.size_bytes(), place.available, uint64_t(UINT32_MAX)});
        available_[i] = uint32_t(bytes);
        Uses(d.base_address & ~3ull, bytes);
        if (ordered_) order_.Memory(d.base_address & ~3ull, bytes, r.written);
        if (r.kind == gcn::Resource::kConstants && !r.indexed && r.reach * 4ull > bytes) {
            // The program does not ask how many there are: what is past the end is 0.
            const Slice slice = commands_.Take(r.reach * 4ull);
            const void *words = memory_.At(d.base_address & ~3ull, bytes);
            if (slice.bytes) memset(slice.bytes, 0, r.reach * 4ull);
            if (slice.bytes && words) memcpy(slice.bytes, words, bytes);
            SetBuffer(where, slot, slice.buffer, slice.offset);
            continue;
        }
        SetBuffer(where, slot, place.buffer, place.offset);
        if (r.written) {
            textures_.MemoryChanged(d.base_address, bytes, true);
            if (where != kCompute) tiles_.Written(d.base_address, bytes); // else OnDispatch did
            writes_++;
        }
    }
    for (const Texture &t : textures) SetTexture(where, t.slot, t.texture);
    const gcn::Metal &metal = program.metal;
    if (metal.shared >= 0) SetBuffer(where, uint32_t(metal.shared), shared_data_, 0);
    if (ordered_) {
        for (const Texture &t : textures) {
            if (t.picture) order_.Picture(t.picture, t.written);
            else if (t.written) order_.Unknown();
            else order_.Picture((__bridge const void *)t.texture, false);
        }
        if (metal.shared >= 0) order_.SharedData();
    }
    if (metal.numbers >= 0) {
        const uint32_t *r = registers.value, control = r[kViewportControl];
        const auto value = [&](uint32_t bit, float otherwise) { return control >> bit & 1 ? Float(r[kViewport + bit]) : otherwise; };
        const float window[4] = {value(0, 1), value(2, 1), value(1, 0), value(3, 0)};
        gcn::FillNumbers(*program.program, metal, stage.words, available_, window, &table_);
        SetBytes(where, uint32_t(metal.numbers), table_.data(), table_.size() * 4);
    }
}

// --- Cleared tiles --------------------------------------------------------------------------------

// The game clears a target by filling the memory that says so for each of its tiles.
bool Renderer::NoteTileFill(const ShaderStage &stage) {
    gcn::BufferDescriptor to;
    uint64_t source = 0;
    if (!ShaderLibrary::Fills(stage, &to, &source)) return false;
    uint32_t value = 0;
    if (source) {
        const void *words = memory_.At(source, 4);
        if (!words) return false;
        memcpy(&value, words, 4);
    }
    tiles_.Fill(to.base_address, to.size_bytes(), value == 0);
    return true;
}

void Renderer::ClearTiles(const Targets &targets, const Attachments &to) {
    for (uint32_t i = 0; i < 8; i++) {
        const ColorTarget &t = targets.color[i];
        if (!to.color[i] || !t.tiles || !tiles_.TakeClear(t.tiles, t.slice)) continue;
        Picture::Clear clear;
        clear.layer = t.slice;
        clear.color = true;
        DecodeClearColor(t.format, t.number, t.clear_words, clear.rgba);
        textures_.AddClear(*to.color[i], clear);
    }
    const DepthTarget &d = targets.depth;
    if (to.depth && d.tiles && tiles_.TakeClear(d.tiles, d.slice)) {
        Picture::Clear clear;
        clear.layer = d.slice;
        clear.depth = clear.stencil = true;
        clear.depth_value = d.clear_depth;
        clear.stencil_value = d.clear_stencil;
        textures_.AddClear(*to.depth, clear);
    }
}

// --- Passes ---------------------------------------------------------------------------------------

// Programs can't read what the pass that they run in draws to.
void Renderer::AvoidFeedback(const Attachments &wanted) {
    for (size_t s = 0; s < stages_.size() && s < std::size(bindings_); s++)
        for (Texture &t : bindings_[s]) {
            if (!t.picture) continue;
            const bool open = pass_number_ && commands_.encoder() == pass_number_;
            bool target = t.picture == wanted.depth, attached = t.picture == pass_.depth;
            for (uint32_t i = 0; i < 8; i++) target |= t.picture == wanted.color[i], attached |= t.picture == pass_.color[i];
            if (target && !t.written) {
                t.texture = textures_.View(*t.picture, t.description, t.type, t.only, true);
                counts_.copies++;
            } else if (open && (attached || t.picture->written_in == pass_number_)) {
                commands_.End();
            }
        }
}

bool Renderer::IsOpen(const Attachments &wanted, uint32_t *most_width, uint32_t *most_height) const {
    uint32_t &width = *most_width, &height = *most_height;
    width = height = 16384;
    const auto limit = [&](const Picture *p) {
        if (p) width = std::min(width, p->surface.width), height = std::min(height, p->surface.height);
    };
    limit(wanted.depth);
    for (const Picture *p : wanted.color) limit(p);
    bool same = pass_number_ && commands_.encoder() == pass_number_ && pass_width_ >= width && pass_height_ >= height;
    for (uint32_t i = 0; i < 8 && same; i++)
        if (const Picture *p = wanted.color[i])
            same = pass_.color[i] == p && pass_.color_slice[i] == wanted.color_slice[i] &&
                   pass_.color_format[i] == wanted.color_format[i] && pass_textures_[i] == p->texture && !p->has_clear(wanted.color_slice[i]);
    if (const Picture *p = wanted.depth; p && same)
        same = pass_.depth == p && pass_.depth_slice == wanted.depth_slice && pass_textures_[8] == p->texture && !p->has_clear(wanted.depth_slice);
    return same;
}

uint64_t Renderer::KeyOf(const Attachments &a) {
    uint64_t key = a.depth ? a.depth->address * 31 + a.depth_slice : 0;
    for (uint32_t i = 0; i < 8; i++)
        if (a.color[i]) key = key * 0x100000001B3 ^ (a.color[i]->address + a.color_slice[i]);
    return key;
}

void Renderer::CommitEarly() {
    commands_.Commit();
    send_ = false;
    KeepFound();
}

// What was found for the draw at hand counts as used by the pair that it goes into.
void Renderer::KeepFound() {
    for (size_t s = 0; s < stages_.size() && s < std::size(bindings_); s++)
        for (const Texture &t : bindings_[s])
            if (t.picture) textures_.Use(*t.picture);
}

bool Renderer::OpenPass(const Attachments &wanted) {
    uint32_t width, height;
    if (IsOpen(wanted, &width, &height)) {
        Select(pass_encoder_, pass_number_, kPass);
        return true;
    }

    const Picture *first = wanted.depth;
    for (uint32_t i = 8; i--;)
        if (wanted.color[i]) first = wanted.color[i];
    MTLRenderPassDescriptor *d = [MTLRenderPassDescriptor new];
    pass_ = wanted;
    for (uint32_t i = 0; i < 8; i++) {
        pass_textures_[i] = nil;
        Picture *p = wanted.color[i];
        if (!p) continue;
        Picture::Clear clear;
        MTLRenderPassColorAttachmentDescriptor *a = d.colorAttachments[i];
        a.texture = p->format == MTLPixelFormat(wanted.color_format[i]) ? p->texture
                                                                       : textures_.TargetView(*p, MTLPixelFormat(wanted.color_format[i]));
        a.slice = wanted.color_slice[i];
        a.storeAction = MTLStoreActionStore;
        a.loadAction = MTLLoadActionLoad;
        if (textures_.TakeClear(*p, wanted.color_slice[i], &clear)) {
            a.loadAction = MTLLoadActionClear;
            a.clearColor = MTLClearColorMake(clear.rgba[0], clear.rgba[1], clear.rgba[2], clear.rgba[3]);
        }
        if (!a.texture) return LeaveOut("no view of a target");
        pass_textures_[i] = p->texture;
        textures_.Use(*p);
    }
    pass_textures_[8] = nil;
    if (Picture *p = wanted.depth) {
        Picture::Clear clear;
        const bool cleared = textures_.TakeClear(*p, wanted.depth_slice, &clear);
        d.depthAttachment.texture = p->texture;
        d.depthAttachment.slice = wanted.depth_slice;
        d.depthAttachment.storeAction = MTLStoreActionStore;
        d.depthAttachment.loadAction = cleared && clear.depth ? MTLLoadActionClear : MTLLoadActionLoad;
        d.depthAttachment.clearDepth = std::clamp(clear.depth_value, 0.0, 1.0);
        if (p->format == MTLPixelFormatDepth32Float_Stencil8) {
            d.stencilAttachment.texture = p->texture;
            d.stencilAttachment.slice = wanted.depth_slice;
            d.stencilAttachment.storeAction = MTLStoreActionStore;
            d.stencilAttachment.loadAction = cleared && clear.stencil ? MTLLoadActionClear : MTLLoadActionLoad;
            d.stencilAttachment.clearStencil = clear.stencil_value;
        }
        pass_textures_[8] = p->texture;
        textures_.Use(*p);
    }
    pass_encoder_ = commands_.Render(d, [NSString stringWithFormat:@"%ux%u to 0x%llx", width, height, first->address]);
    pass_number_ = commands_.encoder();
    pass_width_ = width, pass_height_ = height;
    pass_written_ = 0;
    counts_.passes++;
    Select(pass_encoder_, pass_number_, kPass);
    return pass_encoder_ != nil;
}

// --- Draws ----------------------------------------------------------------------------------------

bool Renderer::Ready(const std::vector<ShaderStage> &stages) {
    if (stages.empty()) return LeaveOut("no program");
    for (const ShaderStage &stage : stages)
        if (!stage.program->error.empty()) return LeaveOut("program not translated");
    return true;
}

void Renderer::OnDraw(Queue &queue, const DrawCall &call) {
    FinishMove();
    const Registers &registers = queue.registers;
    const uint32_t *r = registers.value;
    queue.registers.changed = 0;
    counts_.draws++;
    Targets targets = DecodeTargets(registers);
    Raster raster = DecodeRaster(registers);
    DepthTest test = DecodeDepthTest(registers);
    Attachments to;

    // Draws that only tell the chip to finish its own bookkeeping. Ours has none, but a clear that
    // nothing drew over yet counts from here on.
    if (targets.mode == ColorMode::kEliminateClear) {
        for (uint32_t i = 0; i < 8; i++)
            if (targets.color[i].tiles) to.color[i] = textures_.Target(targets.color[i]);
        ClearTiles(targets, to);
        return;
    }
    if (targets.mode == ColorMode::kResolve) return void(LeaveOut("resolve"));
    if (targets.mode == ColorMode::kDecompress || r[kDepthRenderControl] & 0x60) return;

    KeepOrder();
    double start = Seconds();
    shaders_.ForDraw(registers, &stages_);
    counts_.shader_seconds += Seconds() - start;
    if (!Ready(stages_)) return;
    const bool patches = stages_[0].program->stage == gcn::Stage::kLocal;
    if (patches && call.indirect) return void(LeaveOut("indirect patches"));
    const size_t vertex_stage = patches ? 2 : 0;
    const bool pixels = stages_.back().program->stage == gcn::Stage::kPixel;
    const uint32_t exported = pixels ? stages_.back().program->metal.outputs : 0;

    // Where it draws to.
    bool drawn[8] = {};
    for (uint32_t i = 0; i < 8; i++) {
        const ColorTarget &t = targets.color[i];
        drawn[i] = targets.mode == ColorMode::kDraw && t.address && t.write_mask && exported >> i & 1;
        if (!drawn[i]) continue;
        to.color[i] = textures_.Target(t);
        if (!to.color[i]) return void(LeaveOut("target"));
        const uint8_t plain[4] = {4, 5, 6, 7};
        const TexelFormat texels = DecodeTexelFormat(t.format, t.number, plain);
        to.color_format[i] = uint16_t(PixelFormat(texels.format, texels.number));
        to.color_slice[i] = t.slice;
    }
    DepthTarget &d = targets.depth;
    const bool clears = d.clears_depth || d.clears_stencil;
    if ((d.has_depth || d.has_stencil) && (test.write || test.function != 7 || test.bounds || test.stencil || clears)) {
        to.depth = textures_.Target(d);
        if (!to.depth) return void(LeaveOut("depth target"));
        to.depth_slice = d.slice;
    }
    ClearTiles(targets, to);
    if (clears) {
        const float covered_x = std::abs(Float(r[kViewport])) * 2, covered_y = std::abs(Float(r[kViewport + 2])) * 2;
        if (raster.left == 0 && raster.top == 0 && raster.right >= d.width && raster.bottom >= d.height &&
            covered_x >= float(d.width) && covered_y >= float(d.height)) {
            Picture::Clear clear;
            clear.layer = d.slice;
            clear.depth = d.clears_depth;
            clear.stencil = d.clears_stencil;
            clear.depth_value = d.clear_depth;
            clear.stencil_value = d.clear_stencil;
            textures_.AddClear(*to.depth, clear);
            to.depth = nullptr;
            test = {};
        } else {
            // A part of it: draw with the value that it gets.
            raster.nearest = raster.farthest = std::clamp(d.clear_depth, 0.f, 1.f);
            raster.depth_clip = false;
            test = {};
            test.write = d.clears_depth;
            if (d.clears_stencil) {
                test.stencil = true;
                test.front.pass = kReplace;
                test.front.reference = d.clear_stencil;
                test.front.read_mask = test.front.write_mask = 0xFF;
                test.back = test.front;
            }
        }
    }
    if (!to.depth && std::none_of(to.color, to.color + 8, [](Picture *p) { return p; })) return;
    if (raster.primitive == kRectangles) raster.cull_front = raster.cull_back = false;
    if (raster.cull_front && raster.cull_back && raster.primitive >= kTriangles) return;

    ResolveTextures();
    AvoidFeedback(to);

    // The first instance is the programs' own business: they add it.
    const uint32_t first_vertex = r[kFirstVertexOffset];
    // This ends a pass, so it comes before opening one.
    if (call.indirect && raster.primitive == kRectangles && !FindRectangleArguments(call.indirect, &rectangle_draw_))
        return void(LeaveOut("indirect rectangles"));
    if (patches) {
        // The next time the pass that is open goes off before it begins, so that these need not end it.
        if (uint32_t width, height; IsOpen(to, &width, &height)) patched_[KeyOf(pass_)] = frame_;
        if (!PreparePatches(call, registers, first_vertex)) return;
    } else if (!call.indirect && (!commands_.Fresh() || commands_.encoder())) {
        // If patches will come in this pass, as in the last frame, what is before it goes off now, not in
        // the middle, where all targets would have to be stored and loaded again.
        const auto known = patched_.find(KeyOf(to));
        uint32_t width, height;
        if ((send_ || (known != patched_.end() && known->second + 2 >= frame_)) && !IsOpen(to, &width, &height)) CommitEarly();
    }
    due_ = false;
again:
    if (!OpenPass(to)) return;
    raster.right = std::min(raster.right, pass_width_);
    raster.bottom = std::min(raster.bottom, pass_height_);
    if (raster.left >= raster.right || raster.top >= raster.bottom) return void(LeaveOut("nothing in the visible area"));

    PipelineKey key;
    key.vertex = (__bridge const void *)pipelines_.Get(*stages_[vertex_stage].program).main;
    if (pixels) {
        key.pixel = (__bridge const void *)pipelines_.Get(*stages_.back().program).main;
        if (!key.pixel) return void(LeaveOut("pixel program does not compile"));
    }
    if (!key.vertex) return void(LeaveOut("vertex program does not compile"));
    for (uint32_t i = 0; i < 8; i++) {
        if (!pass_.color[i]) continue;
        key.color[i] = pass_.color_format[i];
        if (!drawn[i]) continue;
        const ColorTarget &t = targets.color[i];
        key.mask[i] = uint8_t(t.write_mask);
        if (t.blend) key.blend[i] = t.blend_control;
        // Which of the four values a program gives a target: 4 bits each.
        if (r[kShaderTargetMask] >> (4 * i + 3) & 1) key.alpha_written |= 1 << i;
    }
    if (pass_.depth) {
        key.depth = uint16_t(pass_.depth->format);
        if (pass_.depth->format == MTLPixelFormatDepth32Float_Stencil8) key.stencil = key.depth;
    }

    SetState(registers, raster, test);
    Bind(stages_[vertex_stage], bindings_[vertex_stage], kVertex, registers);
    if (pixels) Bind(stages_.back(), bindings_[stages_.size() - 1], kPixel, registers);
    if (call.indexed) Uses(call.index_address, uint64_t(call.indirect ? call.index_limit : call.first_index + call.count) * call.index_bytes);
    if (call.indirect) Uses(call.indirect, 20);
    if (std::exchange(due_, false)) { // nothing waits after this, so once
        commands_.Settle();
        goto again;
    }
    if (patches) {
        if (patched_.size() > 256) patched_.clear();
        patched_[KeyOf(pass_)] = frame_;
        DrawPatches(key, r[kPatchKind], call.instances);
    }
    else Draw(call, raster.primitive, key, first_vertex);

    // Once per pass is enough: whoever reads it ends the pass.
    const auto wrote = [&](Picture *p, uint32_t slice, uint32_t bit, bool stencil = false) {
        if (!(pass_written_ >> bit & 1)) textures_.Wrote(*p, 0, slice, nullptr, stencil);
        pass_written_ |= 1 << bit;
    };
    for (uint32_t i = 0; i < 8; i++) {
        if (!drawn[i]) continue;
        wrote(to.color[i], to.color_slice[i], i);
        const ColorTarget &t = targets.color[i];
        if (t.tiles && t.tiles_bytes) tiles_.Drawn(t.tiles, t.tiles_bytes);
    }
    if (to.depth && test.write) wrote(to.depth, to.depth_slice, 8);
    else if (to.depth && WritesStencil(test)) wrote(to.depth, to.depth_slice, pass_written_ >> 8 & 1 ? 8 : 9, true);
    for (size_t s = 0; s < stages_.size() && s < std::size(bindings_); s++)
        for (const Texture &t : bindings_[s])
            for (uint32_t layer = 0; t.written && t.picture && layer < t.layers; layer++)
                textures_.Wrote(*t.picture, t.level, t.layer + layer);
}

Slice Renderer::Indices(const DrawCall &call, uint32_t primitive, uint32_t *count, bool *wide) {
    const bool four = call.index_bytes == 4;
    const uint64_t address = call.index_address + uint64_t(call.first_index) * call.index_bytes;
    const uint64_t bytes = uint64_t(call.count) * call.index_bytes;
    const auto *from = call.indexed ? static_cast<const uint8_t *>(memory_.At(address, bytes)) : nullptr;
    *count = call.count;
    *wide = four;
    if (call.indexed && !from) return {};
    const auto index = [&](uint32_t i) -> uint32_t {
        if (!from) return i;
        if (four) return reinterpret_cast<const uint32_t *>(from)[i];
        return reinterpret_cast<const uint16_t *>(from)[i];
    };
    if (primitive == kQuads || primitive == kTriangleFan) {
        const uint32_t pieces = primitive == kQuads ? call.count / 4 : call.count < 3 ? 0 : call.count - 2;
        const uint32_t each = primitive == kQuads ? 6 : 3;
        *count = pieces * each;
        *wide = true;
        const Slice slice = commands_.Take(uint64_t(*count) * 4);
        auto *out = reinterpret_cast<uint32_t *>(slice.bytes);
        for (uint32_t i = 0; out && i < pieces; i++) {
            if (primitive == kQuads)
                for (uint32_t corner : {0, 1, 2, 0, 2, 3}) *out++ = index(4 * i + corner);
            else
                for (uint32_t corner : {0u, i + 1, i + 2}) *out++ = index(corner);
        }
        return slice;
    }
    const GuestBuffers::Place place = guest_.At(address, bytes);
    if (place.buffer && !(address & 3) && place.available >= bytes) return {place.buffer, place.offset, nullptr};
    const Slice slice = commands_.Take(bytes);
    if (slice.bytes) memcpy(slice.bytes, from, bytes);
    return slice;
}

void Renderer::Draw(const DrawCall &call, uint32_t primitive, const PipelineKey &key, uint32_t first_vertex) {
    MTLPrimitiveType type = MTLPrimitiveTypeTriangle;
    switch (primitive) {
        case kPoints: type = MTLPrimitiveTypePoint; break;
        case kLines: type = MTLPrimitiveTypeLine; break;
        case kLineStrip: type = MTLPrimitiveTypeLineStrip; break;
        case kTriangles: case kTriangleFan: case kQuads: case kRectangles: break;
        case kTriangleStrip: case kQuadStrip: type = MTLPrimitiveTypeTriangleStrip; break;
        default: return void(LeaveOut("kind of shape"));
    }
    if (!SetPipeline(key)) return;
    if (primitive == kRectangles) return DrawRectangles(call, first_vertex);
    auto render = (id<MTLRenderCommandEncoder>)encoder_;
    const bool made = primitive == kQuads || primitive == kTriangleFan;
    if (call.indirect) {
        const GuestBuffers::Place arguments = guest_.At(call.indirect, 20);
        if (!arguments.buffer || made) return void(LeaveOut("indirect draw"));
        if (!call.indexed) {
            [render drawPrimitives:type indirectBuffer:arguments.buffer indirectBufferOffset:arguments.offset];
            return;
        }
        const GuestBuffers::Place indices = guest_.At(call.index_address, uint64_t(call.index_limit) * call.index_bytes);
        if (!indices.buffer || call.index_address & 3) return void(LeaveOut("indices of an indirect draw"));
        [render drawIndexedPrimitives:type
                            indexType:call.index_bytes == 4 ? MTLIndexTypeUInt32 : MTLIndexTypeUInt16
                          indexBuffer:indices.buffer
                    indexBufferOffset:indices.offset
                       indirectBuffer:arguments.buffer
                 indirectBufferOffset:arguments.offset];
        return;
    }
    if (!call.indexed && !made) {
        [render drawPrimitives:type vertexStart:first_vertex vertexCount:call.count instanceCount:call.instances];
        return;
    }
    uint32_t count;
    bool wide;
    const Slice indices = Indices(call, primitive, &count, &wide);
    if (!indices.buffer) return void(LeaveOut("indices"));
    if (!count) return;
    [render drawIndexedPrimitives:type
                       indexCount:count
                        indexType:wide ? MTLIndexTypeUInt32 : MTLIndexTypeUInt16
                      indexBuffer:indices.buffer
                indexBufferOffset:indices.offset
                    instanceCount:call.instances
                       baseVertex:int32_t(first_vertex)
                     baseInstance:0];
}

// --- Rectangles -----------------------------------------------------------------------------------

// Arguments that a program wrote are turned into ours, many at once: it ends the pass.
bool Renderer::FindRectangleArguments(uint64_t address, Slice *out) {
    for (const Arguments &a : arguments_)
        if (a.pair == commands_.pair() && a.number == writes_ && address >= a.address &&
            address < a.address + kArgumentsAtOnce * 16 && !((address - a.address) & 15)) {
            *out = a.slice;
            out->offset += (address - a.address) / 16 * kArgumentsBytes;
            return true;
        }
    const GuestBuffers::Place place = guest_.At(address, kArgumentsAtOnce * 16);
    id<MTLComputePipelineState> pipeline = pipelines_.RectangleArguments();
    if (!place.buffer || address & 3 || !pipeline) return false;
    const uint32_t count = uint32_t(std::min<uint64_t>(kArgumentsAtOnce, place.available / 16));
    if (commands_.Waits(address, uint64_t(count) * 16)) commands_.Settle();
    id<MTLComputeCommandEncoder> compute = commands_.Compute();
    const Slice slice = commands_.TakePrivate(kArgumentsAtOnce * kArgumentsBytes);
    if (!count || !slice.buffer) return false;
    Select(compute, commands_.encoder(), kDispatches);
    if (bound_->pipeline != pipeline) [compute setComputePipelineState:pipeline];
    bound_->pipeline = pipeline;
    SetBuffer(kCompute, 0, place.buffer, place.offset);
    SetBuffer(kCompute, 1, slice.buffer, slice.offset);
    order_.Begin();
    order_.Memory(address, uint64_t(count) * 16, false);
    KeepApart(compute);
    [compute dispatchThreads:MTLSizeMake(count, 1, 1) threadsPerThreadgroup:MTLSizeMake(16, 1, 1)];
    if (arguments_.size() > 16) arguments_.clear();
    arguments_.push_back({slice, commands_.pair(), address, writes_});
    *out = slice;
    return true;
}

// The game gives three corners of each. The vertex program is written to run for all three of them
// and to give one of the six that two triangles have, see gcn/metal.cpp.
void Renderer::DrawRectangles(const DrawCall &call, uint32_t first_vertex) {
    const gcn::Metal &metal = stages_[0].program->metal;
    auto render = (id<MTLRenderCommandEncoder>)encoder_;
    if (call.indirect) {
        if (call.indexed) return void(LeaveOut("indirect rectangles with indices"));
        SetBuffer(kVertex, uint32_t(metal.indices), empty_, 0);
        SetBuffer(kVertex, uint32_t(metal.draw_numbers), rectangle_draw_.buffer, rectangle_draw_.offset + 16);
        [render drawPrimitives:MTLPrimitiveTypeTriangle indirectBuffer:rectangle_draw_.buffer indirectBufferOffset:rectangle_draw_.offset];
    } else {
        gcn::DrawNumbers numbers;
        numbers.first_vertex = first_vertex;
        Slice indices{empty_, 0, nullptr};
        if (call.indexed) {
            uint32_t count;
            bool wide;
            indices = Indices(call, kRectangles, &count, &wide);
            if (!indices.buffer) return void(LeaveOut("indices"));
            numbers.index_bytes = wide ? 4 : 2;
        }
        if (call.count < 3) return;
        SetBuffer(kVertex, uint32_t(metal.indices), indices.buffer, indices.offset);
        SetBytes(kVertex, uint32_t(metal.draw_numbers), &numbers, sizeof numbers);
        [render drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:call.count / 3 * 6 instanceCount:call.instances];
    }
    counts_.rectangles++;
}

// --- Patches --------------------------------------------------------------------------------------

bool Renderer::WaitsForPatches(const DrawCall &call) const {
    if (call.indexed && commands_.Waits(call.index_address, uint64_t(call.first_index + call.count) * call.index_bytes)) return true;
    for (size_t s = 0; s < 2; s++)
        for (size_t i = 0; i < stages_[s].program->resources().size(); i++)
            if (gcn::BufferDescriptor d; ShaderLibrary::Buffer(stages_[s], i, &d) && commands_.Waits(d.base_address & ~3ull, d.size_bytes())) return true;
    return false;
}

// The first two programs of patches run as dispatches, before the pass that draws them. As on the
// PS4 some patches share a piece of memory, in which each program finds what the one before left.
// The ground is a few hundred small jobs in a frame: if each waits for the one before, that waiting
// is all they cost, however few triangles there are. So they run side by side, see commands.h.
bool Renderer::PreparePatches(const DrawCall &call, const Registers &registers, uint32_t first_vertex) {
    id<MTLComputePipelineState> vertices = pipelines_.Dispatch(*stages_[0].program), control = pipelines_.Dispatch(*stages_[1].program);
    if (!vertices || !control) return LeaveOut("patches do not compile");
    const uint32_t layout = registers.value[kPatchLayout];
    gcn::DrawNumbers &numbers = patches_.numbers;
    numbers = {};
    numbers.first_vertex = first_vertex;
    numbers.patches = std::max(1u, layout & 0xFF);
    numbers.corners = layout >> 8 & 63;
    numbers.group_words = stages_[0].program->state.shared_bytes / 4;
    if (numbers.corners != 3 || (registers.value[kPatchKind] & 3) != 1 || !numbers.group_words) return LeaveOut("patches other than triangles");
    patches_.count = call.count / numbers.corners;
    if (!patches_.count) return false;
    Slice indices{empty_, 0, nullptr};
    // Then all draws of this pass can prepare theirs before it.
    if (!commands_.Fresh() || WaitsForPatches(call)) CommitEarly();
    if (call.indexed) {
        uint32_t count;
        bool wide;
        indices = Indices(call, kTriangles, &count, &wide);
        if (!indices.buffer) return LeaveOut("indices");
        numbers.index_bytes = wide ? 4 : 2;
    }

    const auto round = [](uint64_t bytes) { return (bytes + 255) & ~255ull; };
    const uint32_t groups = (patches_.count + numbers.patches - 1) / numbers.patches;
    patches_.memory_bytes = round(uint64_t(groups) * numbers.group_words * 4);
    patches_.factor_bytes = round(patches_.count * sizeof(MTLTriangleTessellationFactorsHalf));
    patches_.memory = commands_.TakePrivate(patches_.memory_bytes * call.instances);
    patches_.factors = commands_.TakePrivate(patches_.factor_bytes * call.instances);
    if (!patches_.memory.buffer || !patches_.factors.buffer) return LeaveOut("memory for patches");

    id<MTLComputeCommandEncoder> compute = nil;
    const auto writes = [](const gcn::Resource &r) { return r.written || r.storage; };
    const auto open = [&](size_t stage) {
        compute = stage ? commands_.ComputeBetween() : commands_.ComputeBefore();
        Select(compute, stage ? commands_.encoder_between() : commands_.encoder_before(), stage ? kPatchesSecond : kPatches);
        // None does, but the next one could look at it.
        const std::vector<gcn::Resource> &all = stages_[stage].program->resources();
        if (std::any_of(all.begin(), all.end(), writes)) [compute memoryBarrierWithScope:MTLBarrierScopeBuffers | MTLBarrierScopeTextures];
    };
    const auto run = [&](size_t stage, id<MTLComputePipelineState> pipeline, uint32_t threads, uint32_t instance) {
        const gcn::Metal &metal = stages_[stage].program->metal;
        Bind(stages_[stage], bindings_[stage], kCompute, registers);
        numbers.first_instance = instance;
        SetBytes(kCompute, uint32_t(metal.draw_numbers), &numbers, sizeof numbers);
        SetBuffer(kCompute, uint32_t(metal.group_memory), patches_.memory.buffer, patches_.memory.offset + instance * patches_.memory_bytes);
        if (metal.indices >= 0) SetBuffer(kCompute, uint32_t(metal.indices), indices.buffer, indices.offset);
        if (metal.factors >= 0)
            SetBuffer(kCompute, uint32_t(metal.factors), patches_.factors.buffer, patches_.factors.offset + instance * patches_.factor_bytes);
        if (bound_->pipeline != pipeline) [compute setComputePipelineState:pipeline];
        bound_->pipeline = pipeline;
        const NSUInteger group = std::min<NSUInteger>(64, pipeline.maxTotalThreadsPerThreadgroup);
        [compute dispatchThreads:MTLSizeMake(threads, 1, 1) threadsPerThreadgroup:MTLSizeMake(group, 1, 1)];
    };
    open(0);
    for (uint32_t i = 0; i < call.instances; i++) run(0, vertices, patches_.count * numbers.corners, i);
    open(1);
    for (uint32_t i = 0; i < call.instances; i++) run(1, control, patches_.count, i);
    counts_.patches += patches_.count * call.instances;
    return true;
}

void Renderer::DrawPatches(PipelineKey &key, uint32_t kind, uint32_t instances) {
    SetPatches(kind, &key);
    if (!SetPipeline(key)) return;
    const gcn::Metal &metal = stages_[2].program->metal;
    auto render = (id<MTLRenderCommandEncoder>)encoder_;
    SetBytes(kVertex, uint32_t(metal.draw_numbers), &patches_.numbers, sizeof patches_.numbers);
    for (uint32_t i = 0; i < instances; i++) {
        SetBuffer(kVertex, uint32_t(metal.group_memory), patches_.memory.buffer, patches_.memory.offset + i * patches_.memory_bytes);
        [render setTessellationFactorBuffer:patches_.factors.buffer
                                     offset:patches_.factors.offset + i * patches_.factor_bytes
                             instanceStride:0];
        [render drawPatches:3 patchStart:0 patchCount:patches_.count patchIndexBuffer:nil patchIndexBufferOffset:0 instanceCount:1 baseInstance:0];
    }
}

// --- Dispatches and the rest ----------------------------------------------------------------------

id<MTLTexture> Renderer::EnlargeWorld(const ShaderStage &stage, const DispatchCall &call, WorldScaling *scaling) {
    if (call.indirect || !FindWorldScaling(shaders_, stage, call.groups, memory_, scaling)) return nil;
    world_ = {scaling->width, scaling->height};
    const auto found = std::find_if(bindings_[0].begin(), bindings_[0].end(), [&](const Texture &t) { return t.resource == scaling->world; });
    if (found == bindings_[0].end()) return nil;
    const Texture &world = *found;
    const uint32_t width = uint32_t(std::lround(scaling->to_width * enlarges_to_)), height = uint32_t(std::lround(scaling->to_height * enlarges_to_));
    scaling->whole = scaling->width == scaling->to_width && scaling->height == scaling->to_height;
    if (scaling->width >= width || scaling->height >= height || !world.picture || world.picture->surface.levels != 1 ||
        world.picture->surface.layers != 1)
        return nil;
    id<MTLTexture> large = upscaler_.Enlarge(commands_, world.picture->texture, world.texture, width, height);
    world_.enlarged = large != nil, world_.failed = !large;
    scaling->whole = large && width == scaling->to_width && height == scaling->to_height;
    return large;
}

void Renderer::BindWorld(const ShaderStage &stage, const WorldScaling &scaling, id<MTLTexture> large) {
    const WorldTables tables = TablesFor(scaling, uint32_t(large.width), uint32_t(large.height));
    const auto set = [&](uint32_t resource, const std::vector<uint32_t> &words) {
        const Slice slice = commands_.Take(words.size() * 4);
        if (!slice.bytes) return;
        memcpy(slice.bytes, words.data(), words.size() * 4);
        SetBuffer(kCompute, uint32_t(stage.program->slot(resource)), slice.buffer, slice.offset);
    };
    set(scaling.columns, tables.columns);
    set(scaling.rows, tables.rows);
    set(scaling.constants, tables.constants);
    set(scaling.weights, tables.weights);
    SetTexture(kCompute, uint32_t(stage.program->slot(scaling.world)), large);
}

// The same program where MetalFX gave the world the frame's size: each pixel is the world's own, so ours leaves
// out the reading of four for each. (A world drawn at that size the game itself finishes with another program.)
// Only for the program that it was written after.
bool Renderer::MakeFrame(const ShaderStage &stage, const WorldScaling &s, id<MTLTexture> large, id<MTLComputeCommandEncoder> compute) {
    constexpr uint64_t kKnown = 0x47FA0E3B11BE0613;
    FrameNumbers numbers;
    gcn::BufferDescriptor places;
    if (shaders_.CodeHash(*stage.program) != kKnown || s.places >= stage.program->resources().size() || !ShaderLibrary::Buffer(stage, s.places, &places) ||
        !NumbersFor(s, available_[s.places], &numbers))
        return false;
    id<MTLTexture> pictures[4] = {large};
    for (const Texture &t : bindings_[0]) {
        const int n = t.written ? 3 : t.resource == s.world ? 0 : t.resource == s.curve ? 1 : t.resource == s.menus ? 2 : -1;
        if (n < 0 || !t.picture || t.texture.textureType != MTLTextureType2D) return false;
        if (!pictures[n]) pictures[n] = t.texture;
    }
    const uint32_t width = s.to_width, height = s.to_height;
    if (!pictures[1] || !pictures[2] || !pictures[3] || pictures[0].width != width || pictures[0].height != height) return false;
    const GuestBuffers::Place at = guest_.At(places.base_address, places.size_bytes());
    const std::vector<gcn::Resource> &all = stage.program->resources();
    uint32_t sampler[8];
    size_t n = s.curve;
    while (n < all.size() && all[n].kind != gcn::Resource::kSampler) n++;
    id<MTLComputePipelineState> pipeline = pipelines_.Frame();
    if (!at.buffer || n == all.size() || !pipeline) return false;
    ShaderLibrary::Words(stage, n, sampler);
    if (!std::exchange(said_frame_, true)) HeatLog("render", "the world has the frame's size: put into it without the filter");
    [compute setComputePipelineState:pipeline];
    bound_->pipeline = pipeline;
    for (uint32_t i = 0; i < 4; i++) SetTexture(kCompute, i, pictures[i]);
    SetSampler(kCompute, 0, Sampler(sampler, false));
    SetBytes(kCompute, 0, &numbers, sizeof numbers);
    SetBuffer(kCompute, 1, at.buffer, at.offset);
    KeepApart(compute);
    [compute dispatchThreads:MTLSizeMake(width, height, 1) threadsPerThreadgroup:MTLSizeMake(16, 16, 1)];
    return true;
}

// A program that writes a tile of blocks: into which compressed picture, if that can be done without the plain one.
void Renderer::FindTile(const ShaderStage &stage, const DispatchCall &call, const ShaderLibrary::Area &area) {
    const std::vector<gcn::Resource> &all = stage.program->resources();
    gcn::ImageDescriptor target;
    uint32_t targets = 0;
    for (size_t i = 0; i < all.size(); i++)
        if (all[i].kind == gcn::Resource::kImage && all[i].storage) targets += ShaderLibrary::Image(stage, i, &target) ? 1 : 2;
    if (targets != 1) return;
    tile_.to = textures_.Packed(target, area);
    tile_.width = call.groups[0] * stage.program->state.threads[0];
    tile_.height = call.groups[1] * stage.program->state.threads[1];
}

// The same constants, but with the tile at the start of its own small texture.
void Renderer::MoveTile(const ShaderStage &stage, const ShaderLibrary::TileWrite &write) {
    for (const Texture &t : bindings_[0])
        if (stage.program->resources()[t.resource].storage) tile_.texture = t.texture;
    gcn::BufferDescriptor d;
    ShaderLibrary::Buffer(stage, write.resource, &d);
    const uint64_t bytes = std::min<uint64_t>(d.size_bytes(), 256);
    const void *words = memory_.At(d.base_address & ~3ull, bytes);
    const Slice slice = commands_.Take(256);
    if (!slice.bytes || !words) return void(LeaveOut("constants of a tile"));
    memset(slice.bytes, 0, 256);
    memcpy(slice.bytes, words, bytes);
    for (const uint32_t at : write.at) memset(slice.bytes + at * 4, 0, 4);
    SetBuffer(kCompute, uint32_t(stage.program->slot(write.resource)), slice.buffer, slice.offset);
}

// Programs that ask which tiles were drawn to: all of those of a target that was.
void Renderer::ReadsMemory(uint64_t program, uint64_t address, uint64_t bytes) {
    tiles_.EachDrawn(address, bytes, [&](uint64_t from, uint64_t length) {
        const GuestBuffers::Place tiles = guest_.At(from, length);
        if (!tiles.buffer) return false;
        [commands_.Blit(@"fills of tiles") fillBuffer:tiles.buffer range:NSMakeRange(tiles.offset, std::min(length, tiles.available)) value:0xFF];
        return true;
    });
    if (const Picture *p = textures_.DrawnIn(address, bytes)) {
        LeaveOut("picture read as plain memory");
        if (said_[std::to_string(address)]++ == 0 && said_.size() <= 12)
            HeatLog("render", "program 0x%llx reads the picture 0x%llx (%ux%u) as memory", program, p->address, p->surface.width, p->surface.height);
    }
}

// Moves of the game's memory wait until something else comes, see MemoryMove. False: it is no move, or one that only the
// program can do.
bool Renderer::Moves(const ShaderStage &stage, const uint32_t groups[3]) {
    MemoryMove move;
    uint64_t numbers;
    if (groups[1] != 1 || groups[2] != 1 || !shaders_.Moves(stage, groups[0], &move, &numbers) || (move.source | move.target) & 3) return false;
    // What is to be moved must be known here, not only once the chip has written it.
    if (moving_.Writes(numbers, 12) || commands_.Waits(numbers, 12) || textures_.ChipWrote(numbers, 12)) return false;
    counts_.moves++;
    if (moving_.Join(move)) return true;
    FinishMove();
    // All that sends work off comes before the move begins: signals that follow it go off with the pair that is open now.
    KeepOrder();
    if (std::exchange(send_, false)) commands_.Commit();
    moving_ = move;
    moving_program_ = stage.program->address;
    return true;
}

void Renderer::FinishMove() {
    if (!moving_.bytes) return;
    const MemoryMove m = std::exchange(moving_, {});
    ReadsMemory(moving_program_, m.source, m.bytes);
    tiles_.Written(m.target, m.bytes);
    const GuestBuffers::Place from = guest_.At(m.source, m.bytes), to = guest_.At(m.target, m.bytes);
    id<MTLComputePipelineState> words = pipelines_.CopyWords();
    if (!from.buffer || !to.buffer || from.available < m.bytes || to.available < m.bytes || !words) return void(LeaveOut("move of memory"));
    if (commands_.Waits(m.source, m.bytes) || commands_.Waits(m.target, m.bytes)) commands_.Settle();
    if (commands_.timed()) commands_.End();
    id<MTLComputeCommandEncoder> compute = commands_.Compute();
    if (commands_.timed()) commands_.Name(@"moves of memory");
    commands_.Dispatches(moving_program_);
    Select(compute, commands_.encoder(), kDispatches);
    if (bound_->pipeline != words) [compute setComputePipelineState:words];
    bound_->pipeline = words;
    const auto copy = [&](const GuestBuffers::Place &source, const GuestBuffers::Place &target) {
        SetBuffer(kCompute, 0, source.buffer, source.offset);
        SetBuffer(kCompute, 1, target.buffer, target.offset);
        KeepApart(compute);
        [compute dispatchThreads:MTLSizeMake(m.bytes / 4, 1, 1) threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
    };
    order_.Begin();
    order_.Memory(m.source, m.bytes, false);
    if (m.Overlaps()) {
        const Slice between = commands_.TakePrivate(m.bytes);
        if (!between.buffer) return void(LeaveOut("move of memory"));
        const GuestBuffers::Place middle{between.buffer, between.offset, m.bytes};
        const auto *name = static_cast<const uint8_t *>((__bridge const void *)between.buffer) + between.offset;
        order_.Picture(name, true);
        copy(from, middle);
        order_.Begin();
        order_.Picture(name, false);
        order_.Memory(m.target, m.bytes, true);
        copy(middle, to);
    } else {
        order_.Memory(m.target, m.bytes, true);
        copy(from, to);
    }
    textures_.MemoryChanged(m.target, m.bytes, true);
    commands_.Note({m.target, m.bytes, m.source, 0});
    writes_++;
}

void Renderer::OnDispatch(Queue &queue, const DispatchCall &call) {
    const Registers &registers = queue.registers;
    queue.registers.changed = 0;
    counts_.dispatches++;
    const double start = Seconds();
    shaders_.ForDispatch(registers, &stages_);
    counts_.shader_seconds += Seconds() - start;
    if (!Ready(stages_)) return;
    const ShaderStage &stage = stages_[0];
    if (!call.indirect && Moves(stage, call.groups)) return;
    FinishMove();
    KeepOrder();
    if (std::exchange(send_, false)) commands_.Commit();
    if (!call.indirect && !(call.groups[0] && call.groups[1] && call.groups[2])) return;
    id<MTLComputePipelineState> pipeline = pipelines_.Dispatch(*stage.program);
    if (!pipeline) return void(LeaveOut("compute program does not compile"));

    if (!NoteTileFill(stage)) {
        const std::vector<gcn::Resource> &all = stage.program->resources();
        for (uint32_t i = 0; i < all.size(); i++)
            if (gcn::BufferDescriptor d; !all[i].written && ShaderLibrary::Buffer(stage, i, &d))
                ReadsMemory(stage.program->address, d.base_address, d.size_bytes());
        for (uint32_t i = 0; i < all.size(); i++)
            if (gcn::BufferDescriptor d; all[i].written && ShaderLibrary::Buffer(stage, i, &d)) tiles_.Written(d.base_address, d.size_bytes());
    }

    ShaderLibrary::TileWrite write;
    const bool tile = !call.indirect && shaders_.Tile(stage, call.groups, &write);
    tile_ = {};
    if (tile && write.packs) FindTile(stage, call, write.area);
    ResolveTextures();
    if (commands_.timed()) commands_.End();
    WorldScaling scaling;
    id<MTLTexture> large = EnlargeWorld(stage, call, &scaling);
    // Between two encoders Metal itself sees to it that the chip has the new numbers, see JobOrder::Wrote().
    if (call.indirect && commands_.computes() && order_.Wrote(commands_.encoder(), call.indirect & ~3ull, 12)) commands_.End(), counts_.splits++;
    const uint64_t before = commands_.encoder();
    id<MTLComputeCommandEncoder> compute = commands_.Compute();
    if (commands_.diagnoses() && commands_.encoder() != before)
        commands_.Name([NSString stringWithFormat:@"programs from 0x%llx on", stage.program->address]);
    if (commands_.timed()) commands_.Name([NSString stringWithFormat:@"program 0x%llx", stage.program->address]);
    if (!call.indirect) commands_.Dispatches(stage.program->address);
    Select(compute, commands_.encoder(), kDispatches);
    if (bound_->pipeline != pipeline) [compute setComputePipelineState:pipeline];
    bound_->pipeline = pipeline;
    const uint64_t groups = call.indirect ? 0 : uint64_t(call.groups[0]) * call.groups[1] * call.groups[2];
    due_ = false;
    ordered_ = true;
    order_.Begin();
    Bind(stage, bindings_[0], kCompute, registers);
    if (call.indirect) Uses(call.indirect, 12);
    if (std::exchange(due_, false)) {
        commands_.Settle();
        compute = commands_.Compute();
        Select(compute, commands_.encoder(), kDispatches);
        [compute setComputePipelineState:pipeline];
        bound_->pipeline = pipeline;
        order_.Begin();
        Bind(stage, bindings_[0], kCompute, registers);
    }
    ordered_ = false;
    if (large) BindWorld(stage, scaling, large);
    if (tile_.to) MoveTile(stage, write);
    const uint32_t *size = stage.program->state.threads;
    const MTLSize each = MTLSizeMake(size[0], size[1], size[2]);
    if (scaling.whole && MakeFrame(stage, scaling, large, compute)) {
    } else if (call.indirect) {
        const GuestBuffers::Place place = guest_.At(call.indirect, 12);
        if (!place.buffer) return void(LeaveOut("indirect dispatch"));
        order_.Memory(call.indirect & ~3ull, 12, false);
        KeepApart(compute);
        if (commands_.diagnoses()) commands_.Dispatches(stage.program->address, static_cast<const uint8_t *>(place.buffer.contents) + place.offset);
        [compute dispatchThreadgroupsWithIndirectBuffer:place.buffer indirectBufferOffset:place.offset threadsPerThreadgroup:each];
    } else {
        if (tile_.to) order_.Unknown(); // its small texture is no picture of the game
        KeepApart(compute);
        [compute dispatchThreadgroups:MTLSizeMake(call.groups[0], call.groups[1], call.groups[2]) threadsPerThreadgroup:each];
    }
    MemoryMove move;
    uint64_t numbers;
    if (shaders_.Moves(stage, groups, &move, &numbers)) commands_.Note({move.target, move.bytes, move.source, 0});
    if (tile_.to) textures_.PutTile(tile_.texture, *tile_.to, write.area);
    tile_ = {};
    for (const Texture &t : bindings_[0]) {
        if (!t.written || !t.picture) continue;
        for (uint32_t layer = 0; layer < t.layers; layer++) textures_.Wrote(*t.picture, t.level, t.layer + layer, tile ? &write.area : nullptr);
    }
}

void Renderer::OnSignal(Queue &queue, const Signal &signal) {
    // The game has a signal after each of its moves. It learns of it once the chip is done with the pair, so the move may
    // still wait for the next one, if only it goes off with that pair.
    if (signal.kind == Signal::kChipClock || textures_.owes()) FinishMove();
    textures_.GiveBack();
    if (signal.address) labels_.insert(signal.address & ~3ull);
    host_.OnSignal(queue, signal);
    if (commands_.ended() < kEncodersPerPair) return;
    FinishMove();
    // Not in the middle of a pass: that would store and load all of its targets once more.
    send_ = pass_number_ && commands_.encoder() == pass_number_;
    if (!send_) commands_.Commit();
}

void Renderer::OnWrite(Queue &, uint64_t address, const uint32_t *values, uint32_t count) {
    FinishMove();
    if (count <= 2 && labels_.count(address & ~3ull)) {
        // Signals are written by the processor once the work before them is done. What the graphics
        // chip writes there could come before one that the game asked for earlier.
        if (auto *to = static_cast<uint32_t *>(memory_.At(address & ~3ull, uint64_t(count) * 4))) {
            const uint32_t first = values[0], second = count > 1 ? values[1] : 0;
            textures_.GiveBack();
            commands_.Then([=] {
                __atomic_store_n(to, first, __ATOMIC_RELEASE);
                if (count > 1) __atomic_store_n(to + 1, second, __ATOMIC_RELEASE);
            });
            return;
        }
    }
    const GuestBuffers::Place place = guest_.At(address, uint64_t(count) * 4);
    const Slice slice = commands_.Take(uint64_t(count) * 4);
    if (!place.buffer || !slice.bytes || place.available < uint64_t(count) * 4) return void(LeaveOut("write"));
    memcpy(slice.bytes, values, size_t(count) * 4);
    commands_.Write(address, place, slice, uint64_t(count) * 4);
    textures_.MemoryChanged(address, uint64_t(count) * 4, true);
    tiles_.Written(address, uint64_t(count) * 4);
    for (uint32_t i = 0; i < count; i++) commands_.Note({address + uint64_t(i) * 4, 4, 0, values[i]});
    writes_++;
}

void Renderer::OnCopy(Queue &, const Copy &copy) {
    if (!copy.bytes) return;
    FinishMove();
    const auto find = [&](Copy::Place place, uint64_t address) -> GuestBuffers::Place {
        if (place == Copy::kMemory) return guest_.At(address, copy.bytes);
        if (address >= kSharedDataBytes) return {};
        return {shared_data_, address, kSharedDataBytes - address};
    };
    const GuestBuffers::Place to = find(copy.to, copy.target);
    if (!to.buffer || to.available < copy.bytes) return void(LeaveOut("copy"));
    GuestBuffers::Place from;
    Slice values;
    if (copy.from == Copy::kValue) {
        values = commands_.Take(copy.bytes);
        if (!values.bytes) return void(LeaveOut("copy"));
        const auto value = uint32_t(copy.source);
        for (uint32_t i = 0; i < copy.bytes; i++) values.bytes[i] = uint8_t(value >> 8 * (i & 3));
        from.buffer = values.buffer, from.offset = values.offset, from.available = copy.bytes;
    } else {
        from = find(copy.from, copy.source);
    }
    if (!from.buffer || from.available < copy.bytes) return void(LeaveOut("copy"));
    // Between dispatches a few words are one more of these: counters are set and read around every one,
    // and each change to copying and back would let the chip run empty.
    id<MTLComputePipelineState> words = nil;
    if (commands_.computes() && copy.bytes <= 64 && !((copy.bytes | from.offset | to.offset) & 3) &&
        !(copy.to == Copy::kMemory && commands_.Waits(copy.target, copy.bytes)) &&
        !(copy.from == Copy::kMemory && commands_.Waits(copy.source, copy.bytes)))
        words = pipelines_.CopyWords();
    if (words) {
        id<MTLComputeCommandEncoder> compute = commands_.Compute();
        Select(compute, commands_.encoder(), kDispatches);
        if (bound_->pipeline != words) [compute setComputePipelineState:words];
        bound_->pipeline = words;
        SetBuffer(kCompute, 0, from.buffer, from.offset);
        SetBuffer(kCompute, 1, to.buffer, to.offset);
        order_.Begin();
        if (copy.from == Copy::kMemory) order_.Memory(copy.source, copy.bytes, false);
        if (copy.to == Copy::kMemory) order_.Memory(copy.target, copy.bytes, true);
        if (copy.from == Copy::kSharedData) order_.SharedData(copy.source, copy.bytes, false);
        if (copy.to == Copy::kSharedData) order_.SharedData(copy.target, copy.bytes, true);
        KeepApart(compute);
        [compute dispatchThreads:MTLSizeMake(copy.bytes / 4, 1, 1) threadsPerThreadgroup:MTLSizeMake(16, 1, 1)];
    } else {
        [commands_.Blit(@"copies of memory") copyFromBuffer:from.buffer
                            sourceOffset:from.offset
                                toBuffer:to.buffer
                       destinationOffset:to.offset
                                    size:copy.bytes];
    }
    if (copy.to == Copy::kMemory) {
        textures_.MemoryChanged(copy.target, copy.bytes, true);
        tiles_.Written(copy.target, copy.bytes);
        if (copy.from != Copy::kSharedData)
            commands_.Note({copy.target, copy.bytes, copy.from == Copy::kMemory ? copy.source : 0, uint32_t(copy.source)});
        writes_++;
    }
}

bool Renderer::OnWait(Queue &, const Wait &wait) {
    labels_.insert(wait.address & ~3ull);
    counts_.waits++;
    return true; // met: see Submissions
}

} // namespace gpu

void HeatGraphicsSetAnisotropy(int most) { gpu::wanted_anisotropy = uint32_t(most); }
