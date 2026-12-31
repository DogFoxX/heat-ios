#include "flow.h"

#include <algorithm>
#include <set>

// After Norman Ramsey, "Beyond Relooper: Recursive Translation of Unstructured Control Flow to
// Structured Control Flow" (ICFP 2022): the tree of dominators gives the nesting.
namespace gcn {
namespace {

// Of all loops of one thread together. Heat's need a few hundred; a list full of nonsense must not
// keep the graphics chip busy for the 2 s after which iOS stops it.
constexpr uint32_t kMostSteps = 8192;
constexpr uint32_t kEnd = ~0u; // behind the program

struct Node {
    enum Kind { kCode, kIf, kLoop, kBefore, kGo } kind;
    uint32_t block = 0;            // kLoop: its first; kBefore: the one that comes after; kGo: where to
    bool again = false;            // kGo: back to the start of a loop
    std::string text = {};         // kCode; kIf: the condition
    std::vector<Node> then = {}, other = {}; // kLoop, kBefore: `then`
};
using List = std::vector<Node>;

struct Builder {
    const Program &p;
    const std::function<std::string(uint32_t)> &code, &condition;
    bool apart;
    std::vector<std::vector<uint32_t>> children = {}, behind = {}; // `behind`: by the first block of a loop
    std::vector<bool> left = {};       // reached by leaving a loop
    bool uses_to = false;

    // By the tree of dominators, what follows a loop would be inside of it. Threads that wait for
    // each other there have to be out of the loop, all of them.
    void Arrange() {
        const size_t count = p.blocks.size();
        children.resize(count), behind.resize(count), left.assign(count, false);
        std::vector<std::vector<bool>> in(count); // by first block: which are in the loop
        for (const uint32_t b : p.order) {
            if (!p.blocks[b].loop) continue;
            std::vector<uint32_t> next;
            in[b].assign(count, false), in[b][b] = true;
            for (const uint32_t from : p.blocks[b].from)
                if (p.blocks[from].order >= p.blocks[b].order) next.push_back(from);
            while (!next.empty()) {
                const uint32_t at = next.back();
                next.pop_back();
                if (in[b][at]) continue;
                in[b][at] = true;
                next.insert(next.end(), p.blocks[at].from.begin(), p.blocks[at].from.end());
            }
        }
        for (const uint32_t b : p.order) {
            if (!b) continue;
            const uint32_t above = uint32_t(p.blocks[b].dominator);
            int outermost = -1;
            for (const uint32_t first : p.order)
                if (!in[first].empty() && in[first][above] && !in[first][b]) {
                    outermost = int(first); // they come from the outside in
                    break;
                }
            if (outermost < 0) children[above].push_back(b);
            else behind[size_t(outermost)].push_back(b), left[b] = true;
        }
    }

    bool Meets(uint32_t b) const {
        uint32_t forward = 0;
        for (const uint32_t from : p.blocks[b].from) forward += p.blocks[from].order < p.blocks[b].order;
        return forward > 1;
    }

    // --- The tree
    void Tree(uint32_t b, List *out) {
        std::sort(behind[b].begin(), behind[b].end(), [this](uint32_t x, uint32_t y) { return p.blocks[x].order > p.blocks[y].order; });
        Loop(b, 0, out);
    }
    void Loop(uint32_t b, size_t n, List *out) {
        if (n < behind[b].size()) {
            Node before{.kind = Node::kBefore, .block = behind[b][n]};
            Loop(b, n + 1, &before.then);
            out->push_back(std::move(before));
            Tree(behind[b][n], out);
            return;
        }
        std::vector<uint32_t> after;
        for (const uint32_t c : children[b])
            if (Meets(c)) after.push_back(c);
        std::sort(after.begin(), after.end(), [this](uint32_t x, uint32_t y) { return p.blocks[x].order > p.blocks[y].order; });
        if (p.blocks[b].loop) {
            Node loop{.kind = Node::kLoop, .block = b};
            Within(b, after, 0, &loop.then);
            out->push_back(std::move(loop));
        } else {
            Within(b, after, 0, out);
        }
    }
    void Within(uint32_t b, const std::vector<uint32_t> &after, size_t n, List *out) {
        if (n < after.size()) {
            Node before{.kind = Node::kBefore, .block = after[n]};
            Within(b, after, n + 1, &before.then);
            out->push_back(std::move(before));
            Tree(after[n], out);
            return;
        }
        if (std::string text = code(b); !text.empty()) out->push_back({.kind = Node::kCode, .text = std::move(text)});
        const Block &block = p.blocks[b];
        switch (block.end) {
        case Block::kReturns: out->push_back({.kind = Node::kGo, .block = kEnd}); break;
        case Block::kFalls:
            if (block.next < 0) out->push_back({.kind = Node::kGo, .block = kEnd});
            else Go(b, uint32_t(block.next), out);
            break;
        case Block::kJumps: Go(b, uint32_t(block.target), out); break;
        case Block::kBranches: {
            std::string jumps = condition(b);
            if (jumps.empty() || jumps == "true") {
                Go(b, uint32_t(jumps.empty() ? block.next : block.target), out);
                break;
            }
            Node choice{.kind = Node::kIf, .text = std::move(jumps)};
            Go(b, uint32_t(block.target), &choice.then);
            Go(b, uint32_t(block.next), &choice.other);
            out->push_back(std::move(choice));
        }
        }
    }
    void Go(uint32_t from, uint32_t to, List *out) {
        const bool again = p.blocks[to].order <= p.blocks[from].order;
        if (again || left[to] || Meets(to)) out->push_back({.kind = Node::kGo, .block = to, .again = again});
        else Tree(to, out);
    }

    // --- The text
    struct Place {
        // What reaching the end of the list that is being written leads to.
        std::vector<std::pair<uint32_t, bool>> end;
        // The same for `break` in the innermost loop, and whether `continue` goes to a block.
        const std::vector<std::pair<uint32_t, bool>> *leave = nullptr;
        uint32_t loop = kEnd - 1;
        std::set<std::pair<uint32_t, bool>> *escapes = nullptr; // out of it, over more than one
    };

    // Whether a jump to `to` in the list needs a `break` of its own: it is not at the end of things.
    static bool NeedsLoop(const List &list, uint32_t to, bool at_end) {
        for (size_t n = 0; n < list.size(); n++) {
            const Node &node = list[n];
            const bool last = at_end && n + 1 == list.size();
            switch (node.kind) {
            case Node::kGo:
                if (node.block == to && !node.again && !last) return true;
                break;
            case Node::kIf:
                if (NeedsLoop(node.then, to, last) || NeedsLoop(node.other, to, last)) return true;
                break;
            case Node::kLoop:
                if (!last && NeedsLoop(node.then, to, false)) return true;
                break;
            case Node::kBefore:
                if (NeedsLoop(node.then, to, false)) return true;
                break;
            default: break;
            }
        }
        return false;
    }

    static bool Has(const std::vector<std::pair<uint32_t, bool>> &list, std::pair<uint32_t, bool> to) { return std::find(list.begin(), list.end(), to) != list.end(); }
    std::string Jump(std::pair<uint32_t, bool> to, const Place &place) {
        if (Has(place.end, to)) return "";
        if (to.second && place.loop == to.first) return "continue;\n";
        if (place.leave && Has(*place.leave, to)) return "break;\n";
        if (!place.leave) return "#error a jump that leads nowhere\n";
        uses_to = true;
        place.escapes->insert(to);
        return "to = " + Name(to) + "; break;\n";
    }
    std::string Name(std::pair<uint32_t, bool> to) const { return std::to_string(to.first == kEnd ? 1 : 2 + p.blocks[to.first].order * 2 + to.second) + "u"; }

    std::string Write(const List &list, const Place &place) {
        std::string out;
        for (size_t n = 0; n < list.size(); n++) {
            const Node &node = list[n];
            Place here = place;
            if (n + 1 < list.size()) here.end.clear();
            switch (node.kind) {
            case Node::kCode: out += node.text; break;
            case Node::kGo: out += Jump({node.block, node.again}, here); break;
            case Node::kIf: {
                const std::string yes = Write(node.then, here), no = Write(node.other, here);
                if (!yes.empty()) out += "if (" + node.text + ") {\n" + yes + "}" + (no.empty() ? "\n" : " else {\n" + no + "}\n");
                else if (!no.empty()) out += "if (" + (node.text[0] == '!' && node.text.find(' ') == std::string::npos ? node.text.substr(1) : "!(" + node.text + ")") + ") {\n" + no + "}\n";
                break;
            }
            case Node::kBefore: {
                // Its end is where the next node starts.
                Place inside = here;
                inside.end = {{node.block, false}};
                if (!NeedsLoop(node.then, node.block, true)) {
                    out += Write(node.then, inside);
                    break;
                }
                const std::vector<std::pair<uint32_t, bool>> leave = inside.end;
                std::set<std::pair<uint32_t, bool>> escapes;
                inside.leave = &leave, inside.loop = kEnd - 1, inside.escapes = &escapes;
                out += "do {\n" + Write(node.then, inside) + "} while (false);\n" + After(escapes, here);
                break;
            }
            case Node::kLoop: {
                Place inside;
                inside.end = {{node.block, true}};
                std::set<std::pair<uint32_t, bool>> escapes;
                inside.leave = &here.end, inside.loop = node.block, inside.escapes = &escapes;
                const std::string body = Write(node.then, inside);
                out += apart ? "for (uint left = " + std::to_string(kMostSteps) + "u; left != 0u; left--) {\n" : "for (; steps != 0u; steps--) {\n";
                out += body + "}\n" + After(escapes, here);
                break;
            }
            }
        }
        return out;
    }
    // Behind a loop that jumps left whose goal is further out.
    std::string After(const std::set<std::pair<uint32_t, bool>> &escapes, const Place &place) {
        std::string out;
        for (const auto &to : escapes) {
            std::string jump;
            if (Has(place.end, to)) jump = "to = 0u;\n";
            else if ((to.second && place.loop == to.first) || (place.leave && Has(*place.leave, to))) jump = "to = 0u; " + Jump(to, place);
            else jump = Jump(to, place);
            out += "if (to == " + Name(to) + ") { " + jump + "}\n";
        }
        return out;
    }
};

} // namespace

std::string Structure(const Program &program, const std::function<std::string(uint32_t)> &code, const std::function<std::string(uint32_t)> &condition,
                      bool apart) {
    Builder b{program, code, condition, apart};
    b.Arrange();
    List all;
    Node whole{.kind = Node::kBefore, .block = kEnd};
    b.Tree(0, &whole.then);
    all.push_back(std::move(whole));
    Builder::Place place;
    const std::string body = b.Write(all, place);
    const bool loops = std::any_of(program.blocks.begin(), program.blocks.end(), [](const Block &x) { return x.loop && x.reached; });
    return (loops && !apart ? "uint steps = " + std::to_string(kMostSteps) + "u;\n" : "") + (b.uses_to ? "uint to = 0u;\n" : "") + body;
}

} // namespace gcn
