// libSceJson2 (sce::Json), as far as the game uses it: to read the answers of EA's servers.
//
// The game makes a Value itself (32 bytes) and only ever passes it on; of what the getters refer to
// it reads the plain values. Text and what a Value contains are ours, not from the game's allocator.
#include "../core/call.h"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

enum Type : uint32_t { kNull, kBoolean, kInteger, kUnsigned, kReal, kString, kArray, kObject };

struct Content;
struct Value {
    uint32_t type = kNull, unused = 0;
    union {
        bool boolean;
        int64_t integer;
        uint64_t number;
        double real;
        Content *content;
    };
    const Value *parent = nullptr;
    struct NullAccess *null_access = nullptr;

    Value() : number(0) {}
};
static_assert(sizeof(Value) == 32);

struct Content {
    std::vector<std::pair<std::string, Value>> values;
    std::string text;
    uint64_t text_address = 0; // the String that getString refers to
};
struct NullAccess {
    uint64_t function, argument;
};

const Value nothing;
const uint64_t no_text = 0;

bool Contains(const Value &value) { return value.type >= kString; }

void Clear(Value &value) {
    if (Contains(value)) {
        for (auto &[name, inner] : value.content->values) Clear(inner);
        delete value.content;
    }
    value.type = kNull, value.number = 0;
}

// What the game gets instead of a value that isn't there: its own function decides, else Null.
const Value *Missing(const Value *value, Type wanted) {
    for (const Value *at = value; at; at = at->parent)
        if (at->null_access) return guest::At<const Value>(guest::Call(at->null_access->function, {wanted, guest::Address(value), at->null_access->argument}));
    return &nothing;
}

const Value *As(const Value *value, Type type) {
    if (value && value->type == type) return value;
    const Value *other = Missing(value, type);
    return other && other->type == type ? other : &nothing;
}

struct Parser {
    const char *at, *end;

    void Blank() {
        while (at < end && (*at == ' ' || *at == '\t' || *at == '\n' || *at == '\r')) at++;
    }
    bool Take(char c) {
        Blank();
        return at < end && *at == c ? (at++, true) : false;
    }
    bool Word(const char *word) {
        const size_t bytes = strlen(word);
        if (size_t(end - at) < bytes || memcmp(at, word, bytes)) return false;
        at += bytes;
        return true;
    }
    bool Hex(uint32_t &value) {
        value = 0;
        if (end - at < 4) return false;
        for (int i = 0; i < 4; i++, at++) {
            const char c = *at | 0x20;
            const int digit = *at >= '0' && *at <= '9' ? *at - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
            if (digit < 0) return false;
            value = value << 4 | uint32_t(digit);
        }
        return true;
    }
    static void Append(std::string &text, uint32_t c) {
        if (c < 0x80) return void(text += char(c));
        if (c < 0x800) return text += char(0xC0 | c >> 6), void(text += char(0x80 | (c & 63)));
        if (c < 0x10000) text += char(0xE0 | c >> 12);
        else text += char(0xF0 | c >> 18), text += char(0x80 | (c >> 12 & 63));
        text += char(0x80 | (c >> 6 & 63)), text += char(0x80 | (c & 63));
    }
    bool String(std::string &text) {
        if (!Take('"')) return false;
        while (at < end) {
            char c = *at++;
            if (c == '"') return true;
            if (c != '\\') {
                text += c;
                continue;
            }
            if (at == end) return false;
            c = *at++;
            static constexpr char kFrom[] = "\"\\/bfnrt", kTo[] = "\"\\/\b\f\n\r\t";
            if (const char *found = c ? strchr(kFrom, c) : nullptr) {
                text += kTo[found - kFrom];
                continue;
            }
            uint32_t first, second;
            if (c != 'u' || !Hex(first)) return false;
            if (first >= 0xD800 && first < 0xDC00) {
                if (!Word("\\u") || !Hex(second) || second < 0xDC00 || second > 0xDFFF) return false;
                first = 0x10000 + ((first - 0xD800) << 10) + (second - 0xDC00);
            }
            Append(text, first);
        }
        return false;
    }
    bool Number(Value &value) {
        const char *start = at;
        bool real = false;
        while (at < end && strchr("+-0123456789.eE", *at) && *at) real |= !strchr("-0123456789", *at), at++;
        const std::string text(start, at);
        if (text.empty()) return false;
        char *stop;
        errno = 0;
        if (!real) {
            value.type = kInteger, value.integer = strtoll(text.c_str(), &stop, 10);
            if (errno && text[0] != '-') errno = 0, value.type = kUnsigned, value.number = strtoull(text.c_str(), &stop, 10);
        }
        if (real || errno) value.type = kReal, value.real = strtod(text.c_str(), &stop);
        return !*stop;
    }
    bool Read(Value &value, int depth) {
        Blank();
        if (at == end || depth > 200) return false;
        const bool object = *at == '{';
        if (object || *at == '[') {
            at++;
            value.content = new Content;
            value.type = object ? kObject : kArray;
            const char last = object ? '}' : ']';
            if (Take(last)) return true;
            do {
                auto &[name, inner] = value.content->values.emplace_back();
                if (object && (!String(name) || !Take(':'))) return false;
                if (!Read(inner, depth + 1)) return false;
            } while (Take(','));
            return Take(last);
        }
        if (*at == '"') {
            value.content = new Content;
            value.type = kString;
            if (!String(value.content->text)) return false;
            value.content->text_address = guest::Address(value.content->text.c_str());
            return true;
        }
        if (Word("null")) return true;
        if (Word("true")) return value.type = kBoolean, value.boolean = true;
        if (Word("false")) return value.type = kBoolean, true;
        return Number(value);
    }
};

void SetParents(Value &value) {
    if (value.type != kArray && value.type != kObject) return;
    for (auto &[name, inner] : value.content->values) inner.parent = &value, SetParents(inner);
}

} // namespace


// The library's own objects hold nothing for us.
PS4(uint64_t, _ZN3sce4Json11InitializerC1Ev, uint64_t self) { return self; }
PS4(void, _ZN3sce4Json11InitializerD1Ev) {}
PS4(int32_t, _ZN3sce4Json11Initializer10initializeEPKNS0_13InitParameterE) { return 0; }
PS4(uint64_t, _ZN3sce4Json12MemAllocatorC2Ev, uint64_t self) { return self; }
PS4(void, _ZN3sce4Json12MemAllocatorD2Ev) {}

PS4(Value *, _ZN3sce4Json5ValueC1Ev, Value *value) { return new (value) Value; }
PS4(void, _ZN3sce4Json5ValueD1Ev, Value *value) {
    Clear(*value);
    delete value->null_access;
    value->null_access = nullptr;
}
PS4(void, _ZN3sce4Json5Value5clearEv, Value *value) { Clear(*value); }
PS4(int32_t, _ZN3sce4Json5Value21setNullAccessCallBackEPFRKS1_NS0_9ValueTypeEPS2_PvES6_, Value *value, uint64_t function, uint64_t argument) {
    delete value->null_access;
    value->null_access = function ? new NullAccess{function, argument} : nullptr;
    return 0;
}
PS4(int32_t, _ZN3sce4Json6Parser5parseERNS0_5ValueEPKcm, Value *value, const char *text, uint64_t bytes) {
    Clear(*value);
    if (!text) return int32_t(0x80920102);
    Parser parser{text, text + bytes};
    if (!parser.Read(*value, 0)) return Clear(*value), int32_t(0x80920102);
    SetParents(*value);
    return 0;
}

PS4(uint32_t, _ZNK3sce4Json5Value7getTypeEv, const Value *value) { return value->type; }
PS4(const bool *, _ZNK3sce4Json5Value10getBooleanEv, const Value *value) { return &As(value, kBoolean)->boolean; }
PS4(const int64_t *, _ZNK3sce4Json5Value10getIntegerEv, const Value *value) { return &As(value, kInteger)->integer; }
PS4(const uint64_t *, _ZNK3sce4Json5Value9getStringEv, const Value *value) {
    const Value *text = As(value, kString);
    return text->type == kString ? &text->content->text_address : &no_text;
}
PS4(const char *, _ZNK3sce4Json6String5c_strEv, const uint64_t *text) { return *text ? guest::At<const char>(*text) : ""; }
PS4(const Value *, _ZNK3sce4Json5ValueixEPKc, const Value *value, const char *name) {
    if (value->type == kObject && name)
        for (const auto &[key, inner] : value->content->values)
            if (key == name) return &inner;
    return Missing(value, kNull);
}
PS4(const Value *, _ZNK3sce4Json5ValueixEm, const Value *value, uint64_t index) {
    if (value->type == kArray && index < value->content->values.size()) return &value->content->values[index].second;
    return Missing(value, kNull);
}
