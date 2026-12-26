// Single-clock, zero-wire-delay setup on the checked ASAP7 mapping.
// All identifiers below refer to physical occurrences in the live graph.
// A net is either a primary input or a specific leaf output pin.
struct Gate { Id master, input, output; };
struct Target {
    Id gate, occurrence, node;
    // For a primary output, gate == none and node is its driver net.
};

struct Circuit {
    const std::vector<Occurrence> &tree;
    const std::vector<std::string> &names;
    std::vector<const Module *> types;
    std::vector<Id> clocks;
    std::vector<Gate> gates;
    std::vector<Id> inputs, driver, starts, sinks;
    std::vector<Target> targets;
    std::vector<std::string> outputs;
    Id clock;

    Circuit(const std::vector<Occurrence> &t, const Library &library,
            const std::vector<std::string> &masters, const std::string &clk, Id fanout)
        : tree(t), names(masters) {
        const auto &top = *tree[0].module;
        const auto &port = top.ports.at(clk);
        check(port.input && port.width == 1, "expected one clock input");
        clock = port.base;
        for (const auto &name : names) {
            const auto &type = library.at(name);
            types.push_back(&type);
            Id pin = none;
            if (type.ports.count("CLK")) pin = type.ports.at("CLK").base;
            if (type.ports.count("clk")) pin = type.ports.at("clk").base;
            clocks.push_back(pin);
        }
        // Build dense indices in two passes. A leaf input can resolve to an
        // output in any other occurrence, including a later sibling.
        driver.resize(top.inputs, none);
        std::vector<std::vector<Id>> ids(tree.size());
        size_t args = 0;
        // Assign endpoint IDs depth first. Keep a bank's control logic
        // and descendant storage in nearby batches to reuse their cones.
        std::vector<Id> pending{0};
        while (!pending.empty()) {
            Id n = pending.back();
            pending.pop_back();
            const auto &mod = *tree[n].module;
            for (Id k = indexOf(mod.children.size()); k > 0; --k)
                pending.push_back(tree[n].firstChild + k - 1);
            ids[n].resize(mod.nodes.size(), none);
            for (Id v = 0; v < mod.nodes.size(); ++v) {
                Id m = mod.nodes[v].master;
                if (m == none || !tree[n].seen[v]) continue;
                Id id = ids[n][v] = indexOf(gates.size());
                gates.push_back({m, indexOf(args), indexOf(driver.size())});
                args += types[m]->inputs;
                driver.resize(indexOf(driver.size() + types[m]->outputs), id);
                if (clocks[m] != none) targets.push_back({id, n, v});
            }
        }
        auto net = [&](Id n, Id v) {
            while (true) {
                const auto &occ = tree.at(n);
                const auto &mod = *occ.module;
                Id edge = mod.nodes.at(v).edge;
                const Edge &e = mod.edges.at(edge);
                if (e.instance == parent) {
                    if (n == 0) return e.bit;
                    v = occ.binding->upstream.at(e.bit);
                    n = occ.up;
                } else if (e.instance != none) {
                    v = e.bit;
                    n = occ.firstChild + e.instance;
                } else {
                    const auto &gate = gates.at(ids[n].at(e.bit));
                    Id pin = mod.pins.at(edge);
                    check(pin < types[gate.master]->outputs, "missing driver pin");
                    return gate.output + pin;
                }
            }
        };
        inputs.resize(indexOf(args), none);
        for (Id n = 0; n < tree.size(); ++n) {
            const auto &mod = *tree[n].module;
            for (Id v = 0; v < mod.nodes.size(); ++v) {
                if (ids[n][v] == none) continue;
                const Gate &g = gates[ids[n][v]];
                const auto &type = *types[g.master];
                const auto &name = names[g.master];
                const bool ram = name == "srambank_64x4x64_6t122" || name == "srambank_64x4x32_6t122";
                const bool ff = name == "DFFHQNx1_ASAP7_75t_SL" || name == "DFFHQNx2_ASAP7_75t_SL" ||
                                name == "DFFHQNx3_ASAP7_75t_SL" || name == "DFFHQx4_ASAP7_75t_SL";
                check((clocks[g.master] != none) == (ff || ram) &&
                      name.compare(0, 2, "DH") != 0 && name.compare(0, 2, "DL") != 0,
                      "unsupported sequential master");
                Id connected = 0;
                for (Id edge = mod.nodes[v].edge; edge != none;) {
                    const Edge &e = mod.edges.at(edge);
                    Id signal = net(n, e.bit);
                    Id pin = mod.pins.at(edge);
                    check(pin < type.inputs && (signal == clock) == (pin == clocks[g.master]),
                          "expected direct clock only at sequential clock pins");
                    inputs.at(g.input + pin) = signal;
                    ++connected;
                    edge = e.next;
                }
                // The pinned SRAM LEF has five physical sdel pins absent
                // from the RTL and Liberty. All timing pins are mandatory.
                if (ram) {
                    const auto &p = type.ports.at("sdel");
                    for (Id i = 0; i < p.width; ++i)
                        check(inputs.at(g.input + p.base + i) == none, "unexpected sdel connection");
                    connected += p.width;
                }
                check(connected == type.inputs, "missing live cell input");
            }
        }
        for (const auto &[key, p] : top.ports) {
            if (p.input) continue;
            for (Id i = 0; i < p.width; ++i) {
                Id signal = net(0, p.base + i);
                check(driver[signal] != none, "unsupported output alias");
                targets.push_back({none, indexOf(outputs.size()), signal});
                outputs.push_back(key + (p.width == 1 ? "" : "[" + std::to_string(i) + "]"));
            }
        }
        ids.clear();
        // CSR fanout, including loads outside a target's backward cone.
        // The ideal primary inputs have no driving cell or external slew.
        countLoads();
        if (fanout) bufferLoads(fanout, library.at("BUFx2_ASAP7_75t_SL"));
        for (size_t i = 1; i < starts.size(); ++i) starts[i] += starts[i - 1];
        sinks.resize(starts.back());
        for (Id i = 0; i < gates.size(); ++i) {
            const Gate &g = gates[i];
            for (Id j = g.input; j < g.input + types[g.master]->inputs; ++j) {
                Id s = inputs[j];
                if (s != none && driver[s] != none) sinks[--starts[s + 1]] = i;
            }
        }
        starts.erase(starts.begin());
        starts.push_back(indexOf(sinks.size()));
    }

    void countLoads() {
        starts.assign(driver.size() + 1, 0);
        for (Id s : inputs)
            if (s != none && driver[s] != none) ++starts[s + 1];
    }

    // Group receiver pins in occurrence order. Use equally deep paths even
    // for the last partial group. Each level differs by at most one load.
    static Id group(Id first, Id index, Id groups, Id loads) {
        return first + static_cast<Id>(uint64_t(index) * groups / loads);
    }

    Id addLevel(Id root, Id width, Id limit, Id master) {
        const Id parents = 1 + (width - 1) / limit;
        const Id above = parents == 1 ? root : addLevel(root, parents, limit, master);
        const Id first = indexOf(driver.size());
        for (Id i = 0; i < width; ++i) {
            const Id gate = indexOf(gates.size());
            gates.push_back({master, indexOf(inputs.size()), indexOf(driver.size())});
            driver.push_back(gate);
            inputs.push_back(group(above, i, parents, width));
        }
        return first;
    }

    void bufferLoads(Id limit, const Module &buffer) {
        const Id master = buffer.master;
        check(master != none && clocks.at(master) == none && buffer.inputs == 1 && buffer.outputs == 1 &&
              buffer.ports.at("A").input && !buffer.ports.at("Y").input, "unexpected buffer pins");
        // Budget growth before touching the flat arrays. Reallocating these
        // geometrically for even one buffer can cost several GiB on the host.
        const Id originalNets = indexOf(driver.size()), originalPins = indexOf(inputs.size());
        const Id before = *std::max_element(starts.begin(), starts.end());
        size_t extra = 0;
        for (Id n : starts)
            while (n > limit) {
                n = 1 + (n - 1) / limit;
                extra += n;
            }
        gates.reserve(indexOf(gates.size() + extra));
        driver.reserve(indexOf(driver.size() + extra));
        inputs.reserve(indexOf(inputs.size() + extra));
        struct Tree { Id first, width, next; };
        std::unordered_map<Id, Tree> trees;
        for (Id s = 0; s < originalNets; ++s) {
            if (starts[s + 1] <= limit) continue;
            const Id width = 1 + (starts[s + 1] - 1) / limit;
            trees.emplace(s, Tree{addLevel(s, width, limit, master), width, 0});
        }
        check(driver.size() == originalNets + extra, "buffer count differs");
        for (Id i = 0; i < originalPins; ++i) {
            Id s = inputs[i];
            if (s == none || starts[s + 1] <= limit) continue;
            auto &t = trees.at(s);
            inputs[i] = group(t.first, t.next++, t.width, starts[s + 1]);
            // Check every rerouted pin by contracting only the new buffers.
            Id net = inputs[i];
            while (net >= originalNets) {
                const Gate &g = gates.at(driver.at(net));
                check(g.master == master && g.output == net && inputs.at(g.input) < net, "invalid buffer path");
                net = inputs[g.input];
            }
            check(net == s, "changed driver after buffering");
        }
        countLoads();
        const Id after = *std::max_element(starts.begin(), starts.end());
        check(after <= limit, "unbounded data fanout");
        std::ofstream log("buffering");
        log.exceptions(std::ios::badbit | std::ios::failbit);
        log << names[master] << ' ' << limit << ' ' << trees.size() << ' ' << extra << ' '
            << before << ' ' << after << '\n';
        log.close();
    }

    std::string label(const Target &target) const {
        if (target.gate == none) return outputs[target.occurrence];
        Id n = target.occurrence;
        std::string path = tree[n].module->registers.at(target.node);
        for (; n != 0; n = tree[n].up) path = tree[n].binding->name + "/" + path;
        return path;
    }
};

// Each batch owns complete sequential instances and/or primary outputs.
// Launch flops and SRAMs need only their clock for this library. Other
// receivers of a driven net remain as real pin loads with no paths back
// into the cone. Only explicitly owned endpoints contribute to the result.
class Cones {
    const Circuit &c;
    std::vector<bool> present, active, target, output, counted;
    std::vector<Id> cells, nets, work;
    Id batch = 0;

    void include(Id g) {
        if (!present[g]) {
            cells.push_back(g);
            present[g] = true;
        }
    }

    void fanin(Id id) {
        const Gate &g = c.gates[id];
        for (Id pin = 0; pin < c.types[g.master]->inputs; ++pin) {
            Id net = c.inputs[g.input + pin];
            if (net != none) work.push_back(net);
        }
    }

    bool add(const Target &end, Id limit) {
        if (end.gate != none) {
            target[end.gate] = true;
            include(end.gate);
            fanin(end.gate);
        } else {
            check(!output[end.node], "multiple output aliases");
            output[end.node] = true;
            work.push_back(end.node);
        }
        while (!work.empty() && cells.size() <= limit) {
            Id net = work.back();
            work.pop_back();
            if (active[net]) continue;
            active[net] = true;
            nets.push_back(net);
            Id gate = c.driver[net];
            if (gate == none) continue;
            include(gate);
            for (Id i = c.starts[net]; i < c.starts[net + 1]; ++i) include(c.sinks[i]);
            if (c.clocks[c.gates[gate].master] == none) fanin(gate);
        }
        return cells.size() <= limit;
    }

    void write(Id first, Id last) {
        auto stem = "batch" + std::to_string(batch++);
        std::ofstream v(stem + ".v"), pins(stem + ".pins"), boundary(stem + ".boundary");
        v.exceptions(std::ios::badbit | std::ios::failbit);
        pins.exceptions(std::ios::badbit | std::ios::failbit);
        boundary.exceptions(std::ios::badbit | std::ios::failbit);
        auto wire = [&](Id s) {
            if (s == c.clock) v << "clock";
            else v << (output[s] ? 'y' : 'n') << s;
        };
        v << "module Cone(clock";
        for (Id s : nets) {
            if (s != c.clock && (output[s] || c.driver[s] == none)) {
                v << ',';
                wire(s);
            }
        }
        v << ");\nwire floating;\n";
        for (Id s : nets) {
            v << (output[s] ? "output " : c.driver[s] == none ? "input " : "wire ");
            wire(s);
            v << ";\n";
        }
        for (Id id : cells) {
            const Gate &g = c.gates[id];
            v << c.names[g.master] << (target[id] ? " e" : " g") << id << '(';
            // Count sequential cells at their capture batch. Count a
            // combinational gate the first time it drives a traced net,
            // never when it appears only as a load with missing inputs.
            const auto &type = *c.types[g.master];
            bool own = target[id];
            if (!counted[id] && c.clocks[g.master] == none) {
                own = type.inputs == 0;
                for (Id pin = 0; pin < type.outputs; ++pin)
                    if (active[g.output + pin]) own = true;
            }
            if (own) {
                check(!counted[id], "repeated area owner");
                counted[id] = true;
                boundary << (target[id] ? 'e' : 'g') << id << ' ' << c.names[g.master] << '\n';
            }
            bool comma = false;
            for (const auto &port : c.types[g.master]->ports) {
                const auto &key = port.first;
                const Port &p = port.second;
                auto net = [&](Id i) {
                    return p.input ? c.inputs[g.input + p.base + i] : g.output + p.base + i;
                };
                bool any = false;
                for (Id i = 0; i < p.width; ++i) {
                    Id s = net(i);
                    if (s != none && active[s]) any = true;
                    else if (own && p.input && s != none)
                        throw std::runtime_error("open input on owned cell");
                    // An off-path copy of a sequential cell can have open
                    // data inputs. Predict the exact unconstrained pin set
                    // independently of OpenSTA. Owners have no such cuts.
                    else if (s != none && p.input && !target[id] && c.clocks[g.master] != none) {
                        boundary << 'g' << id << '/' << key;
                        if (p.width > 1) boundary << '[' << i << ']';
                        boundary << '\n';
                    }
                }
                if (!any) continue;
                if (comma) v << ',';
                comma = true;
                v << '.' << key << '(';
                if (p.width > 1) v << '{';
                for (Id i = p.width; i > 0; --i) {
                    Id s = net(i - 1);
                    if (i != p.width) v << ',';
                    if (active.at(s)) wire(s);
                    else if (p.input) v << "floating";
                    else v << "unused" << s;
                }
                if (p.width > 1) v << '}';
                v << ')';
            }
            v << ");\n";
        }
        v << "endmodule\n";
        v.close();
        boundary.close();
        pins << "COUNT " << cells.size() << ' ' << (last - first) << '\n';
        for (Id i = first; i < last; ++i) {
            const auto &end = c.targets[i];
            auto path = c.label(end);
            if (end.gate == none) {
                pins << 'y' << end.node << ' ' << path << '\n';
                continue;
            }
            const Gate &g = c.gates[end.gate];
            for (const auto &[key, p] : c.types[g.master]->ports) {
                if (!p.input || p.base == c.clocks[g.master] || key == "sdel") continue;
                for (Id bit = 0; bit < p.width; ++bit) {
                    std::string pin = "/" + key + (p.width == 1 ? "" : "[" + std::to_string(bit) + "]");
                    pins << 'e' << end.gate << pin << ' ' << path << pin << '\n';
                }
            }
        }
        pins.close();
    }

public:
    explicit Cones(const Circuit &c) : c(c), present(c.gates.size()), active(c.driver.size()),
                                      target(c.gates.size()), output(c.driver.size()), counted(c.gates.size()) {}

    void emit(Id limit) {
        Id first = 0;
        while (first < c.targets.size()) {
            // Keep every root input, including unused ports, so every batch
            // applies the same clock and complete input delay inventory.
            for (Id s = 0; s < c.tree[0].module->inputs; ++s) {
                active[s] = true;
                nets.push_back(s);
            }
            Id last = first;
            while (last < c.targets.size()) {
                const auto &end = c.targets[last];
                size_t nc = cells.size(), nn = nets.size();
                if (add(end, limit)) {
                    ++last;
                    continue;
                }
                if (first == last)
                    throw std::runtime_error("single setup cone exceeds cell limit at " + c.label(end));
                // Roll back this endpoint only. Try it in a fresh batch.
                if (end.gate == none) output[end.node] = false;
                else target[end.gate] = false;
                work.clear();
                while (cells.size() > nc) {
                    present[cells.back()] = false;
                    cells.pop_back();
                }
                while (nets.size() > nn) {
                    active[nets.back()] = false;
                    nets.pop_back();
                }
                break;
            }
            // OpenROAD preserves non-CORE tie cells even if their only
            // receivers disappeared. They need no timing endpoints.
            if (last == c.targets.size()) {
                for (Id i = 0; i < c.gates.size(); ++i) {
                    if (counted[i] || present[i]) continue;
                    const auto &type = *c.types[c.gates[i].master];
                    check(type.keep && type.inputs == 0, "unaccounted live gate");
                    check(cells.size() < limit, "no room for preserved ties in final setup batch");
                    include(i);
                }
            }
            write(first, last);
            for (Id g : cells) present[g] = target[g] = false;
            for (Id s : nets) active[s] = output[s] = false;
            cells.clear();
            nets.clear();
            first = last;
        }
        check(batch != 0, "no setup targets");
        check(std::find(counted.begin(), counted.end(), false) == counted.end(), "incomplete area ownership");
    }
};

void setup(const std::vector<Occurrence> &tree, const Library &library,
           const std::vector<std::string> &masters, const std::string &clock, Id limit, Id fanout, bool reference) {
    Circuit circuit(tree, library, masters, clock, fanout);
    if (reference) {
        // The original hierarchical reference has no inserted buffers.
        // Emit this exact buffered circuit uncut for a separate OpenROAD link.
        Cones(circuit).emit(parent);
        check(std::rename("batch0.v", "reference.v") == 0, "missing uncut buffer reference");
    }
    Cones(circuit).emit(limit);
}
