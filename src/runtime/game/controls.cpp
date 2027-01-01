#include "controls.h"

#include "../core/call.h"
#include "../core/hook.h"
#include "../core/log.h"
#include "../core/reset.h"
#include "../kernel/modules.h"
#include "game.h"

#include <algorithm>
#include <mutex>
#include <string_view>

namespace game {
namespace {

uint64_t Image(uint64_t address) { return kernel::Modules::Get().At(address); }

// Of version 01.07: the class of what reads the player's input in each frame, one of its methods, called just before
// it does, the type of PadInput, and the devices, each with a list of its own.
constexpr uint64_t kReader = 0x4c992e0, kBeforeSlot = 0x68, kBefore = 0xf5ff50, kPadInput = 0x5c9fbd0, kDevices = 0x5c9e590;

// The game's numbers for what the player can do (InputConceptIdentifier), each on the button that the action has in the
// game. The D-pad's have no names there, and each of its buttons does two things.
struct Part {
    size_t action;
    uint32_t concept_id;
    bool second = false;
    consteval Part(std::string_view name, uint32_t id, bool is_second = false) : action(0), concept_id(id), second(is_second) {
        while (kActions[action].name != name) action++;
    }
};
constexpr Part kParts[] = {
    {"accelerate", 0x321d55b0},      // ConceptMoveFB
    {"brake", 0xb4073aba},           // ConceptBrake
    {"handbrake", 0xb0981a79},       // ConceptHandBrake
    {"nitrous", 0x5a9f7567},         // ConceptSprint
    {"shiftUp", 0x2d480911},         // ConceptGearUp
    {"shiftDown", 0x9f77e006},       // ConceptGearDown
    {"special", 0x6289a59d},         // ConceptFire
    {"camera", 0x2ebbbe8e},          // ConceptToggleCamera
    {"openMap", 0x628bb3ee},         // ConceptBack
    {"chat", 0x3cdfad49},            // ConceptSpectatorTargetPrevInSquad
    {"chat", 0x1d8115c7},            // ConceptSelectPosition3
    {"phone", 0xe9e3579f},           // ConceptSwitchToDynamicGadget2
    {"phone", 0x1d8115c2},           // ConceptSelectPosition6
    {"objectives", 0xe9e3579c},      // ConceptSwitchToDynamicGadget1
    {"objectives", 0x1d8115c1},      // ConceptSelectPosition5
    {"nextSong", 0x5d7a9b06},        // ConceptTeamChat
    {"nextSong", 0x1d8115c0},        // ConceptSelectPosition4
    {"horn", 0xbfa13a4a},            // ConceptBreathControl
    {"engineOff", 0x64164ec0},       // ConceptSelectInventoryItem2
    {"engineOff", 0x64164ec3, true}, // ConceptSelectInventoryItem1
    {"snapshot", 0xa59560a9},        // ConceptSquadChat
};
constexpr uint32_t kCameraX = 0xc456f933, kCameraY = 0x369aabda; // ConceptCameraYaw, ConceptCameraPitch

std::mutex lock;
Binding wanted[std::size(kActions)];
bool set, changed; // by the app; since the reader last looked

// Only the game's thread that reads input.
struct State {
    Binding bindings[std::size(kActions)];
    uint32_t known[std::size(kParts)] = {};
    bool active = false; // something is not, or was not, as the game has it
} state;

// A list of the game's: a hash table by number, each with the inputs that do it.
struct Input {
    uint64_t device, data, concept_id;
};
struct Node {
    int32_t concept_id, pad;
    uint64_t begin, end, more[2], next;
};
struct Table {
    uint64_t pad, buckets;
    uint32_t count;
};

template <class Each> void EachInput(uint64_t list, uint32_t concept_id, const Each &each) {
    const auto *table = guest::At<const Table>(list);
    if (!table || !table->buckets || !table->count) return;
    const auto *buckets = guest::At<const uint64_t>(table->buckets);
    const auto *node = guest::At<const Node>(buckets[uint64_t(int64_t(int32_t(concept_id))) % table->count]);
    while (node && uint32_t(node->concept_id) != concept_id) node = guest::At<const Node>(node->next);
    if (!node || guest::Address(node) == buckets[table->count]) return; // the last bucket marks the end
    for (uint64_t at = node->begin; at < node->end; at += sizeof(Input)) {
        auto *input = guest::At<PadInput>(guest::At<const Input>(at)->data);
        if (input && input->type == Image(kPadInput)) each(input);
    }
}

void Apply(uint64_t list) {
    if (!list) return;
    const auto stick = [](Control control) {
        for (const Binding &each : state.bindings)
            if (each.first == control || each.second == control) return true;
        return false;
    };
    int count = 0;
    for (size_t i = 0; i < std::size(kParts); i++) {
        const Part &part = kParts[i];
        const Binding own = Default(kActions[part.action]), now = state.bindings[part.action];
        const Control second = now.second == Control::kNone ? now.first : now.second; // one button for what takes two
        EachInput(list, part.concept_id, [&](PadInput *input) {
            count += Bind(input, part.second ? own.second : own.first, part.second ? second : now.first, &state.known[i]);
        });
    }
    EachInput(list, kCameraX, [&](PadInput *input) { count += BindCamera(input, false, stick(Control::kStickLeft), stick(Control::kStickRight)); });
    EachInput(list, kCameraY, [&](PadInput *input) { count += BindCamera(input, true, stick(Control::kStickUp), stick(Control::kStickDown)); });
    if (count) HeatLog("game", "controls: %d inputs changed", count);
}

// The list in use, found as the reader itself does: that of what the player drives, or the general one.
void BeforeInput(GuestContext *ctx) {
    const uint64_t reader = ctx->rdi;
    {
        std::lock_guard hold(lock);
        if (changed) {
            std::copy(std::begin(wanted), std::end(wanted), state.bindings);
            changed = false, state.active = true;
        }
    }
    if (state.active) {
        const auto at = [](uint64_t address) { return *guest::At<uint64_t>(address); };
        const uint64_t held = at(reader + 0x1c8), own = at(reader + 0x1f0);
        const bool other = held && at(held) && at(held) == own && at(reader + 0x1e0);
        const uint64_t driven = other ? at(reader + 0x1e0) : own;
        if (driven) {
            const uint64_t seat = at(at(driven + 0x230) + 8 * uint64_t(*guest::At<uint32_t>(reader + (other ? 0x1e8 : 0x1f8))));
            if (const uint64_t list = seat ? at(seat + 0x108) : 0) Apply(at(list + 0x88));
        }
        if (const uint64_t list = at(reader + 0x258)) Apply(at(list + 0x88));
        for (uint64_t each = at(Image(kDevices)); each < at(Image(kDevices) + 8); each += 8)
            if (const uint64_t device = at(at(each) + 8)) Apply(at(device + 0x90));
    }
    guest::Call(Image(kBefore), {ctx->rdi, ctx->rsi, ctx->rdx});
    ctx->rsp += 8;
}

const core::Reset reset([] { state = {}, changed = set; });

} // namespace

void InstallControls() {
    uint64_t &method = *guest::At<uint64_t>(Image(kReader + kBeforeSlot));
    if (method != Image(kBefore)) return HeatLog("game", "the controls are not where they should be, and stay as they are");
    if (const uint64_t ours = MakeCallable(BeforeInput)) method = ours;
}

} // namespace game

extern "C" void HeatGameSetControl(const char *action, const char *control) {
    std::lock_guard hold(game::lock);
    if (!game::set)
        for (size_t i = 0; i < std::size(game::kActions); i++) game::wanted[i] = game::Default(game::kActions[i]);
    for (size_t i = 0; i < std::size(game::kActions); i++)
        if (std::string_view(action) == game::kActions[i].name && game::wanted[i] != game::ReadBinding(control))
            game::wanted[i] = game::ReadBinding(control), game::set = game::changed = true;
}
