// Count instances reachable from primary outputs and non-CORE masters in a
// checked, structural Yosys mapping. Keep one graph per definition. Each
// physical occurrence gets independent marks, even for identical children.
#include <algorithm>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <functional>
#include <iostream>
#include <limits>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace {
using Id = uint32_t;
using Text = std::string_view;
constexpr Id none = std::numeric_limits<Id>::max();
constexpr Id parent = none - 1;

void check(bool ok, const char *message) {
    if (!ok) throw std::runtime_error(message);
}

Id indexOf(size_t size) {
    check(size < parent, "graph index overflow");
    return static_cast<Id>(size);
}

// This reader accepts only the net, slice, concatenation and named-pin
// syntax of the pinned writer. The caller has already checked the header,
// declarations, instance list, absence of assigns and source digests.
void space(Text &s) { s.remove_prefix(std::min(s.size(), s.find_first_not_of(" \t\r"))); }

bool take(Text &s, Text token) {
    space(s);
    if (s.substr(0, token.size()) != token) return false;
    s.remove_prefix(token.size());
    return true;
}

void need(Text &s, Text token) {
    if (!take(s, token)) throw std::runtime_error("expected " + std::string(token));
}

std::string name(Text &s) {
    space(s);
    // Keep escaped names distinct from bit selections, e.g. \bits[1] vs bits[1].
    size_t n = s.find_first_of(!s.empty() && s.front() == '\\' ? " \t" : " \t[]();,{}");
    n = std::min(n, s.size());
    check(n != 0, "missing identifier");
    std::string value(s.substr(0, n));
    s.remove_prefix(n);
    return value;
}

Id number(Text &s) {
    space(s);
    Id value = 0;
    auto result = std::from_chars(s.data(), s.data() + s.size(), value);
    check(result.ec == std::errc{} && value < parent, "invalid index");
    s.remove_prefix(result.ptr - s.data());
    return value;
}

struct Port {
    Id base = 0, width = 0;
    bool input = false;
};

struct Node { Id edge = none, master = none; };
struct Edge { Id next, instance, bit; };
struct Module;
struct Binding {
    const Module *module;
    std::vector<Id> upstream;
    std::string name;
};
struct Module {
    Id master = none, inputs = 0, outputs = 0;
    bool keep = false, timing = false;
    std::unordered_map<std::string, Port> ports;
    std::vector<Binding> children;
    std::vector<Node> nodes;
    std::vector<Edge> edges;
    std::vector<Id> seeds;
    // Pay for the pin indices and endpoint labels only for timing.
    std::vector<Id> pins;
    std::unordered_map<Id, std::string> registers;

    Id allocate(Id width) {
        Id base = indexOf(nodes.size());
        nodes.resize(indexOf(nodes.size() + width));
        return base;
    }

    void connect(Id src, Id instance, Id bit, Id pin = none) {
        auto &head = nodes.at(src).edge;
        if (nodes[src].master == none) check(head == none, "net has multiple drivers");
        edges.push_back({head, instance, bit});
        if (timing) pins.push_back(pin);
        head = indexOf(edges.size() - 1);
    }
};

using Library = std::map<std::string, Module>;
using Counts = std::map<std::string, uint64_t>;

class Reader {
    Module &mod;
    const Library &library;
    std::unordered_map<std::string, Port> wires;
    std::vector<Id> bits;
    std::vector<const Port *> connected;
    const Module *cell = nullptr;
    Id instance = none;

    void declaration(Text &s, const std::string &kind) {
        take(s, "signed ");
        Id width = 1;
        if (take(s, "[")) {
            width = number(s) + 1;
            need(s, ":");
            check(number(s) == 0, "unsupported bus offset");
            need(s, "]");
        }
        auto key = name(s);
        need(s, ";");
        auto [it, fresh] = wires.try_emplace(key);
        if (fresh) it->second = {mod.allocate(width), width};
        Port p = it->second;
        check(p.width == width, "conflicting widths");
        if (kind == "wire") return;
        if (kind == "input") {
            p.input = true;
            for (Id i = 0; i < width; ++i) mod.connect(p.base + i, parent, mod.inputs++);
            p.base = mod.inputs - width;
        }
        check(mod.ports.emplace(key, p).second, "repeated port");
    }

    void expression(Text &s) {
        bool concat = take(s, "{");
        do {
            auto key = name(s);
            auto it = wires.find(key);
            if (it == wires.end()) throw std::runtime_error("undeclared net or unsupported literal " + key);
            Port p = it->second;
            Id hi = p.width - 1, lo = 0;
            if (take(s, "[")) {
                hi = number(s);
                lo = take(s, ":") ? number(s) : hi;
                need(s, "]");
            }
            check(hi < p.width && lo <= hi, "out-of-range net");
            for (Id i = hi + 1; i > lo; --i) bits.push_back(p.base + i - 1);
        } while (concat && take(s, ","));
        if (concat) need(s, "}");
    }

    void pin(Text &s) {
        need(s, ".");
        auto key = name(s);
        auto it = cell->ports.find(key);
        if (it == cell->ports.end()) throw std::runtime_error("unknown pin " + key);
        // Sort once per instance to avoid a quadratic check on large buses.
        connected.push_back(&it->second);
        Port p = it->second;
        need(s, "(");
        if (take(s, ")")) {
            check(!p.input, "open input");
        } else {
            bits.clear();
            expression(s);
            need(s, ")");
            check(bits.size() == p.width, "pin width mismatch");
            for (Id i = 0; i < p.width; ++i) {
                const Id bit = bits[p.width - i - 1];
                if (cell->master != none) {
                    if (p.input) mod.connect(instance, none, bit, p.base + i);
                    else mod.connect(bit, none, instance, p.base + i);
                } else if (p.input) {
                    mod.children.at(instance).upstream.at(p.base + i) = bit;
                } else {
                    mod.connect(bit, instance, p.base + i);
                }
            }
        }
        take(s, ",");
    }

public:
    Counts instances;
    Reader(Module &m, const Library &lib) : mod(m), library(lib) {}

    void read(const std::string &path, const std::string &module) {
        std::ifstream stream(path);
        check(bool(stream), "no mapped netlist");
        std::string line;
        unsigned lineno = 0;
        bool header = false, started = false, ended = false;
        try {
            while (std::getline(stream, line)) {
                ++lineno;
                Text s(line);
                space(s);
                if (s.empty() || take(s, "/*")) continue;
                if (take(s, "(*")) {
                    check(!take(s, "dont_touch") && !take(s, "DONT_TOUCH"), "unsupported preservation constraint");
                    continue;
                }
                if (!started) {
                    need(s, "module ");
                    check(name(s) == module, "wrong module");
                    started = header = true;
                }
                if (header) {
                    header = s.find(");") == Text::npos;
                    continue;
                }
                if (cell) {
                    if (take(s, ");")) {
                        std::sort(connected.begin(), connected.end(), std::less<const Port *>());
                        check(std::adjacent_find(connected.begin(), connected.end()) == connected.end(),
                              "duplicate pin connection");
                        connected.clear();
                        cell = nullptr;
                    } else pin(s);
                } else if (take(s, "endmodule")) {
                    ended = true;
                } else {
                    auto kind = name(s);
                    if (kind == "input" || kind == "output" || kind == "wire") {
                        declaration(s, kind);
                    } else {
                        cell = &library.at(kind);
                        ++instances[kind];
                        std::string label = name(s);
                        if (!mod.timing) label.clear();
                        else if (label.front() == '\\') label.erase(0, 1);
                        need(s, "(");
                        if (cell->master == none) {
                            instance = indexOf(mod.children.size());
                            mod.children.push_back({cell, std::vector<Id>(cell->inputs, none), label});
                        } else {
                            instance = mod.allocate(1);
                            mod.nodes[instance].master = cell->master;
                            if (mod.timing && (cell->ports.count("CLK") || cell->ports.count("clk")))
                                mod.registers.emplace(instance, std::move(label));
                            if (cell->keep) mod.seeds.push_back(instance);
                        }
                    }
                }
                space(s);
                check(s.empty(), "trailing tokens");
            }
            check(stream.eof() && ended && !header && !cell, "incomplete module");
        } catch (const std::exception &e) {
            throw std::runtime_error(module + ":" + std::to_string(lineno) + ": " + e.what());
        }
    }
};

struct Occurrence {
    const Module *module;
    const Binding *binding;
    Id up, firstChild;
    std::vector<bool> seen;
};

std::vector<uint64_t> trace(const Module &top, size_t masters, std::vector<Occurrence> &tree) {
    // Child indices are relative to the occurrence, so a path crossing a
    // module boundary always reaches the correct caller and actual input.
    tree.push_back({&top, nullptr, none, 0, {}});
    std::vector<std::pair<Id, Id>> todo;
    for (Id n = 0; n < tree.size(); ++n) {
        const Module &mod = *tree[n].module;
        tree[n].firstChild = indexOf(tree.size());
        tree[n].seen.resize(mod.nodes.size());
        for (auto id : mod.seeds) todo.emplace_back(n, id);
        for (const auto &c : mod.children) tree.push_back({c.module, &c, n, 0, {}});
    }
    for (const auto &[key, p] : top.ports) {
        if (!p.input) {
            for (Id i = 0; i < p.width; ++i) todo.emplace_back(0, p.base + i);
        }
    }
    std::vector<uint64_t> counts(masters);
    while (!todo.empty()) {
        auto [n, v] = todo.back();
        todo.pop_back();
        auto &here = tree.at(n);
        if (here.seen.at(v)) continue;
        here.seen[v] = true;
        const auto &mod = *here.module;
        const auto &node = mod.nodes.at(v);
        if (node.master != none) ++counts.at(node.master);
        else check(node.edge != none, "undriven net on a live path");
        for (Id id = node.edge; id != none;) {
            const auto &e = mod.edges.at(id);
            if (e.instance == parent) {
                if (here.up != none) todo.emplace_back(here.up, here.binding->upstream.at(e.bit));
            } else {
                todo.emplace_back(e.instance == none ? n : here.firstChild + e.instance, e.bit);
            }
            id = e.next;
        }
    }
    return counts;
}

#include "yosys_setup.h"

// The plan lists physical masters and their signal pins first, followed
// by hardware definitions in child-before-parent order and requested roots.
void run(const std::string &parts, bool timing, bool buffered) {
    Library library;
    std::vector<std::string> masters;
    std::string command, key;
    while (std::cin >> command >> key) {
        if (command == "ROOT") {
            std::vector<Occurrence> tree;
            auto counts = trace(library.at(key), masters.size(), tree);
            if (timing) {
                Id limit;
                std::string clock;
                check(bool(std::cin >> clock >> limit) && limit > 0, "missing cone limit");
                Id fanout = 0, reference = 0;
                if (buffered)
                    check(bool(std::cin >> fanout >> reference) && fanout >= 2 && fanout < parent &&
                          reference <= 1, "invalid buffer plan");
                setup(tree, library, masters, clock, limit, fanout, reference != 0);
            }
            for (Id i = 0; i < counts.size(); ++i)
                if (counts[i]) std::cout << key << ' ' << masters[i] << ' ' << counts[i] << '\n';
            std::cout << key << " END 0\n";
            continue;
        }
        Module current;
        current.timing = timing;
        if (command == "MASTER") {
            std::string type, port, direction;
            size_t pins;
            check(bool(std::cin >> type >> pins), "missing master");
            current.master = indexOf(masters.size());
            current.keep = type != "CORE";
            masters.push_back(key);
            for (size_t i = 0; i < pins; ++i) {
                Id width;
                check(bool(std::cin >> port >> direction >> width) && width > 0 &&
                      (direction == "INPUT" || direction == "OUTPUT"), "unsupported master pin");
                bool input = direction == "INPUT";
                Id &base = input ? current.inputs : current.outputs;
                check(current.ports.emplace(port, Port{base, width, input}).second, "duplicate pin");
                base = indexOf(size_t(base) + width);
            }
        } else {
            check(command == "MODULE", "bad plan command");
            Reader reader(current, library);
            reader.read(parts + "/" + key + "/mapped.v", key);
            size_t types;
            check(bool(std::cin >> types) && reader.instances.size() == types, "cell inventory differs");
            for (size_t i = 0; i < types; ++i) {
                std::string kind;
                uint64_t count;
                check(bool(std::cin >> kind >> count) && reader.instances.at(kind) == count, "wrong master count");
                reader.instances.erase(kind);
            }
        }
        check(library.emplace(key, std::move(current)).second, "duplicate definition");
    }
    check(std::cin.eof(), "missing plan");
}
} // namespace

int main(int argc, char **argv) {
    try {
        const bool buffered = argc == 3 && Text(argv[2]) == "--buffered-setup";
        check(argc == 2 || buffered || (argc == 3 && Text(argv[2]) == "--setup"),
              "usage: reachability parts [--setup|--buffered-setup] < plan");
        run(argv[1], argc == 3, buffered);
    } catch (const std::exception &e) {
        std::cerr << "Reachability check failed: " << e.what() << '\n';
        return 1;
    }
}
