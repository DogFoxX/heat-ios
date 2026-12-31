#include "settings.h"

#include "../core/call.h"
#include "../kernel/game.h"
#include "../kernel/memory.h"
#include "../kernel/modules.h"

#include <cstring>

namespace game {
namespace {

// Of version 01.07, in the image.
constexpr uint64_t kManager = 0x55909e0; // points to what has all the settings
constexpr uint64_t kBool = 0x55ac0b8, kFloat = 0x55ac898, kInt = 0x55ac518; // types

// A type: its description first. The description: name at 0, what it is at +0x18.. (not needed), number
// of fields at +0x32, fields at +0x40. A field: name, hash and place, type.
struct Description {
    uint64_t name, hash, more[4];
    uint16_t size, fields_count;
    uint32_t pad;
    uint64_t choices, fields; // of an enumeration, of a class; at `choices` a class has the type of its parent
};
struct Choice {
    uint64_t name;
    uint32_t hash;
    int64_t value;
};
struct Field {
    uint64_t name;
    uint32_t hash;
    uint16_t flags, place;
    uint64_t type;
};
static_assert(offsetof(Description, fields) == 0x40 && sizeof(Field) == 24);
// The classes: a hash table by the type's address. Its last bucket ends every search.
struct Node {
    uint64_t type, object, next;
};

uint64_t Image(uint64_t address) { return kernel::Modules::Get().At(address); }

bool Mapped(uint64_t address, uint64_t bytes) {
    kernel::Memory::Found found;
    return address && !(address & 7) && kernel::Memory::Get().Find(address, false, &found) &&
           found.area.kind != kernel::Memory::Area::kReserved && address + bytes <= found.address + found.area.bytes;
}

template <class T> const T *Read(uint64_t address) { return Mapped(address, sizeof(T)) ? guest::At<const T>(address) : nullptr; }

std::string Name(uint64_t address) {
    if (!Mapped(address & ~7ull, 64)) return "";
    const char *text = guest::At<const char>(address);
    return std::string(text, strnlen(text, 48));
}

const Description *Describe(uint64_t type) {
    const auto *place = Read<uint64_t>(type);
    return place ? Read<Description>(*place) : nullptr;
}

// The game has types for numbers without a sign too.
bool Whole(uint64_t type) {
    const Description *d = Describe(type);
    return d && Name(d->name) == "Uint32";
}

// Null: the type is no enumeration. The names of its values begin with its own: "PostProcessAAMode_None".
const Choice *Choices(uint64_t type, std::string *prefix, uint32_t *count) {
    const Description *d = Describe(type);
    if (!d || d->fields || !d->fields_count || d->fields_count > 200 || !Mapped(d->choices, d->fields_count * sizeof(Choice))) return nullptr;
    const auto *choices = guest::At<const Choice>(d->choices);
    *prefix = Name(d->name) + "_";
    *count = d->fields_count;
    return Name(choices->name).starts_with(*prefix) ? choices : nullptr;
}

} // namespace

std::string Setting::Text() const {
    char text[64] = "?";
    switch (kind) {
    case kEnum: {
        std::string prefix;
        uint32_t count = 0;
        const Choice *choices = Choices(type, &prefix, &count);
        for (uint32_t i = 0; choices && i < count; i++)
            if (choices[i].value == *guest::At<int32_t>(address)) return Name(choices[i].name).substr(prefix.size());
        break;
    }
    case kBool: return *guest::At<uint8_t>(address) ? "true" : "false";
    case kInt: snprintf(text, sizeof text, "%d", *guest::At<int32_t>(address)); break;
    case kFloat: snprintf(text, sizeof text, "%g", double(*guest::At<float>(address))); break;
    default: break;
    }
    return text;
}

bool Setting::Choose(const char *name) const {
    std::string prefix;
    uint32_t count = 0;
    const Choice *choices = kind == kEnum ? Choices(type, &prefix, &count) : nullptr;
    for (uint32_t i = 0; choices && i < count; i++)
        if (Name(choices[i].name) == prefix + name) return *guest::At<int32_t>(address) = int32_t(choices[i].value), true;
    return false;
}

std::string Settings::name() const {
    const Description *type = Describe(type_);
    return type ? Name(type->name) : "";
}

void Settings::Each(const std::function<void(const std::string &, const Setting &)> &each) const {
    const Description *own = Describe(type_);
    if (!object_ || !own) return;
    if (own->choices && own->choices != type_) Settings(object_, own->choices).Each(each); // places are of the whole object
    if (!own->fields_count || !Mapped(own->fields, own->fields_count * sizeof(Field))) return;
    const auto *fields = guest::At<const Field>(own->fields);
    for (int i = 0; i < own->fields_count; i++) {
        const uint64_t type = fields[i].type;
        std::string prefix;
        uint32_t count;
        const Setting::Kind kind = type == Image(kBool) ? Setting::kBool : type == Image(kFloat) ? Setting::kFloat : type == Image(kInt) || Whole(type) ? Setting::kInt
                                   : Choices(type, &prefix, &count) ? Setting::kEnum : Setting::kOther;
        each(Name(fields[i].name), {kind, object_ + fields[i].place, type});
    }
}

Setting Settings::Find(const char *field) const {
    Setting found;
    Each([&](const std::string &name, const Setting &setting) {
        if (name == field) found = setting;
    });
    return found;
}

void Settings::EachClass(const std::function<void(const Settings &)> &each) {
    if (strcmp(kernel::game.title_version, "01.07")) return;
    const auto *manager = Read<uint64_t>(Image(kManager));
    const auto *table = manager ? Read<uint64_t[2]>(*manager + 0xb8) : nullptr;
    if (!table) return;
    const uint64_t buckets = (*table)[0];
    const uint32_t count = uint32_t((*table)[1]);
    if (count > 10000 || !Mapped(buckets, (count + 1) * 8)) return;
    const uint64_t end = guest::At<uint64_t>(buckets)[count];
    for (uint32_t i = 0; i < count; i++)
        for (uint64_t at = guest::At<uint64_t>(buckets)[i]; at && at != end;) {
            const Node *node = Read<Node>(at);
            if (!node) break;
            each(Settings(node->object, node->type));
            at = node->next;
        }
}

Settings Settings::Get(const char *name) {
    Settings found;
    EachClass([&](const Settings &settings) {
        if (!found && settings.name() == name) found = settings;
    });
    return found;
}

} // namespace game
