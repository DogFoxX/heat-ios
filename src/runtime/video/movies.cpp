// libSceVideodec2: decodes the game's movies. The game gives one picture's data and a buffer at a time
// and may get a picture back, in the order they are shown. The memory the console's decoder asks for is
// not needed here, so it asks for little.
#include "h264.h"

#include "../core/call.h"
#include "../core/log.h"
#include "../core/reset.h"
#include "../gpu/game_renderer.h"

#include <algorithm>
#include <mutex>

namespace {

enum MovieError : int32_t {
    kFailed = int32_t(0x811D0100), kStructSize = int32_t(0x811D0101), kNoArgument = int32_t(0x811D0102), kNoDecoder = int32_t(0x811D0103),
    kBufferSize = int32_t(0x811D0106), kNoBuffer = int32_t(0x811D0107), kDataSize = int32_t(0x811D010D), kNoData = int32_t(0x811D010E),
    kCodec = int32_t(0x811D0204),
};
constexpr uint64_t kMemory = 1 << 20; // asked for; not used
constexpr uint32_t kH264 = 1;

struct Memory {
    uint64_t size, processor_bytes, processor, graphics_bytes, graphics, shared_bytes, shared, picture_bytes;
    uint32_t picture_alignment, unused;
};
struct Setup {
    uint64_t size;
    uint32_t resource, codec, profile, level;
    int32_t width, height, pictures;
    uint32_t depth;
    uint64_t queue, processors;
    int32_t priority;
    uint8_t options[4];
    uint64_t more;
};
struct Input {
    uint64_t size, data, bytes, shown_at, decoded_at, attached;
};
struct Buffer {
    uint64_t size, place, bytes;
    uint8_t used;
};
struct Output {
    uint64_t size;
    uint8_t there, broken, pictures;
    uint32_t codec, width, pitch, height;
    uint64_t place, bytes;
    uint32_t format, pitch_bytes; // not in the shorter form
};
struct Compute {
    uint64_t size, bytes, place;
};
static_assert(sizeof(Memory) == 0x48 && sizeof(Setup) == 0x48 && sizeof(Input) == 0x30 && sizeof(Buffer) == 0x20 && sizeof(Output) == 0x38);

struct Movie {
    explicit Movie(std::unique_ptr<video::PictureDecoder> decoder) : decoder(std::move(decoder)) {}
    std::mutex lock;
    video::Decoder decoder;
    uint32_t taken = 0, given = 0, broken = 0;
};

std::mutex lock;
std::shared_ptr<Movie> movies[16]; // handle - 1
const core::Reset reset([] {
    for (auto &movie : movies) movie = nullptr;
});

std::shared_ptr<Movie> MovieOf(uint64_t handle) {
    std::lock_guard hold(lock);
    return handle >= 1 && handle <= std::size(movies) ? movies[handle - 1] : nullptr;
}

constexpr uint32_t Up(uint32_t value, uint32_t to) { return (value + to - 1) / to * to; }
uint32_t PitchOf(uint32_t width) { return Up(width, 64); }
uint64_t BytesOf(uint32_t width, uint32_t height) { return uint64_t(PitchOf(width)) * Up(height, 16) * 3 / 2; }

int32_t Give(Movie &movie, Buffer *buffer, Output *output) {
    const video::ShownPicture *next = movie.decoder.Next();
    if (!next) return 0;
    const uint32_t pitch = PitchOf(next->width), lines = Up(next->height, 16);
    const uint64_t bytes = BytesOf(next->width, next->height);
    if (buffer->bytes < bytes) return kBufferSize;
    if (next->picture) {
        next->picture->Copy(guest::At(buffer->place), pitch, lines);
        if (gpu::GameRenderer *renderer = gpu::GameRenderer::Running()) renderer->MemoryWritten(buffer->place, bytes);
    }
    movie.given++;
    movie.broken += !next->picture;
    buffer->used = 1;
    output->there = 1;
    output->broken = !next->picture;
    output->pictures = 1;
    output->codec = kH264;
    output->width = Up(next->width, 16);
    output->pitch = pitch;
    output->height = lines;
    output->place = buffer->place;
    output->bytes = bytes;
    if (output->size == sizeof(Output)) output->format = 0, output->pitch_bytes = pitch;
    movie.decoder.Pop();
    return 0;
}

int32_t Clear(Buffer *buffer, Output *output) {
    if (!buffer || !output) return kNoArgument;
    if (buffer->size != sizeof(Buffer) || (output->size | 8) != sizeof(Output)) return kStructSize;
    buffer->used = 0;
    output->there = output->broken = output->pictures = 0;
    return 0;
}

} // namespace

PS4(int32_t, sceVideodec2QueryComputeMemoryInfo, Compute *info) {
    if (!info) return kNoArgument;
    if (info->size != sizeof(Compute)) return kStructSize;
    info->bytes = kMemory, info->place = 0;
    return 0;
}
PS4(int32_t, sceVideodec2AllocateComputeQueue, const void *setup, const Compute *memory, uint64_t *queue) {
    if (!setup || !memory || !queue) return kNoArgument;
    *queue = memory->place;
    return 0;
}
PS4(int32_t, sceVideodec2ReleaseComputeQueue) { return 0; }

PS4(int32_t, sceVideodec2QueryDecoderMemoryInfo, const Setup *setup, Memory *memory) {
    if (!setup || !memory) return kNoArgument;
    if (setup->size != sizeof(Setup) || memory->size != sizeof(Memory)) return kStructSize;
    if (setup->codec != kH264) return kCodec;
    const uint32_t width = setup->width > 0 ? setup->width : 1920, height = setup->height > 0 ? setup->height : 1088;
    *memory = {sizeof(Memory), kMemory, 0, kMemory, 0, kMemory, 0, Up(uint32_t(BytesOf(width, height)), 0x100), 0x100, 0};
    return 0;
}
PS4(int32_t, sceVideodec2CreateDecoder, const Setup *setup, const Memory *memory, uint64_t *handle) {
    if (!setup || !memory || !handle) return kNoArgument;
    if (setup->size != sizeof(Setup) || memory->size != sizeof(Memory)) return kStructSize;
    if (setup->codec != kH264) {
        HeatLog("video", "a movie of the unknown kind %u", setup->codec);
        return kCodec;
    }
    std::unique_ptr<video::PictureDecoder> decoder = video::PictureDecoder::Create();
    if (!decoder) return kFailed;
    std::lock_guard hold(lock);
    for (uint32_t i = 0; i < std::size(movies); i++) {
        if (movies[i]) continue;
        movies[i] = std::make_shared<Movie>(std::move(decoder));
        *handle = i + 1;
        HeatLogDebug("video", "movie %u: up to %dx%d", i + 1, setup->width, setup->height);
        return 0;
    }
    return kFailed;
}
PS4(int32_t, sceVideodec2DeleteDecoder, uint64_t handle) {
    const std::shared_ptr<Movie> movie = MovieOf(handle);
    if (!movie) return kNoDecoder;
    HeatLogDebug("video", "movie %u closed: %u pictures in, %u out, %u broken", uint32_t(handle), movie->taken, movie->given, movie->broken);
    std::lock_guard hold(lock);
    movies[handle - 1] = nullptr;
    return 0;
}
PS4(int32_t, sceVideodec2Decode, uint64_t handle, const Input *input, Buffer *buffer, Output *output) {
    const std::shared_ptr<Movie> movie = MovieOf(handle);
    if (!movie) return kNoDecoder;
    if (!input) return kNoArgument;
    if (input->size != sizeof(Input)) return kStructSize;
    if (const int32_t error = Clear(buffer, output)) return error;
    if (!input->data) return kNoData;
    if (!input->bytes) return kDataSize;
    if (!buffer->place) return kNoBuffer;
    std::lock_guard hold(movie->lock);
    movie->taken++;
    movie->decoder.Decode(guest::At(input->data), input->bytes);
    return Give(*movie, buffer, output);
}
PS4(int32_t, sceVideodec2Flush, uint64_t handle, Buffer *buffer, Output *output) {
    const std::shared_ptr<Movie> movie = MovieOf(handle);
    if (!movie) return kNoDecoder;
    if (const int32_t error = Clear(buffer, output)) return error;
    std::lock_guard hold(movie->lock);
    movie->decoder.Finish();
    return Give(*movie, buffer, output);
}
PS4(int32_t, sceVideodec2Reset, uint64_t handle) {
    const std::shared_ptr<Movie> movie = MovieOf(handle);
    if (!movie) return kNoDecoder;
    std::lock_guard hold(movie->lock);
    movie->decoder.Reset();
    return 0;
}
