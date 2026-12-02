#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace native_frame {
inline void require(bool value, const char *message) {
  if (!value) throw std::runtime_error(message);
}
inline uint64_t read_le(std::istream &in, unsigned bytes) {
  uint64_t value = 0;
  for (unsigned i = 0; i < bytes; ++i) {
    const int b = in.get(); require(b != EOF, "truncated native fixture");
    value |= uint64_t(uint8_t(b)) << (8 * i);
  }
  return value;
}
inline void write_le(std::ostream &out, uint64_t value, unsigned bytes) {
  for (unsigned i = 0; i < bytes; ++i) out.put(char(value >> (8 * i)));
  require(bool(out), "cannot write native fixture");
}
inline void magic(std::istream &in, const char *expected) {
  for (unsigned i = 0; i < 8; ++i)
    require(in.get() == uint8_t(expected[i]), "unknown native fixture format");
}

class Memory {
public:
  static constexpr uint64_t limit = uint64_t(1) << 32;
  static constexpr unsigned page_bytes = 4096;
  struct Range { uint64_t start, end; uint8_t fill; };
  std::vector<Range> ranges;
  std::map<uint64_t, std::array<uint8_t, page_bytes>> pages;

  uint8_t default_byte(uint64_t address) const {
    for (const auto &r : ranges)
      if (r.start <= address && address < r.end) return r.fill;
    return 0;
  }
  uint8_t byte(uint64_t address) const {
    require(address < limit, "memory read outside RV32");
    const auto p = pages.find(address & ~(uint64_t(page_bytes) - 1));
    return p == pages.end() ? default_byte(address) : p->second[address & (page_bytes - 1)];
  }
  void byte(uint64_t address, uint8_t value) {
    require(address < limit, "memory write outside RV32");
    const uint64_t base = address & ~(uint64_t(page_bytes) - 1);
    auto found = pages.find(base);
    if (found == pages.end()) {
      std::array<uint8_t, page_bytes> data;
      for (unsigned b = 0; b < page_bytes; ++b) data[b] = default_byte(base + b);
      found = pages.emplace(base, std::move(data)).first;
    }
    found->second[address - base] = value;
  }
  bool contains_line(uint64_t address) const {
    if ((address & 63) || address > limit - 64) return false;
    for (const auto &r : ranges)
      if (address >= r.start && address + 64 <= r.end) return true;
    return false;
  }
  // Add the next original owner's uploads without replacing prior physical
  // storage. A sparse page must never shadow another allocation's fill/data.
  void append_disjoint(const Memory &other) {
    require(this != &other && !other.ranges.empty(), "empty or aliased memory append");
    const auto intersects = [](uint64_t begin, uint64_t end, const Range &r) {
      return begin < r.end && r.start < end;
    };
    const auto validate = [&](const Memory &m) {
      uint64_t previous = 0;
      for (const auto &r : m.ranges) {
        require(previous <= r.start && r.start < r.end && r.end <= limit,
          "invalid appended memory allocation");
        previous = r.end;
      }
      for (const auto &p : m.pages) {
        require(!(p.first & (page_bytes - 1)) && p.first <= limit - page_bytes &&
          std::any_of(m.ranges.begin(), m.ranges.end(), [&](const auto &r) {
            return intersects(p.first, p.first + page_bytes, r);
          }), "orphan or invalid appended memory page");
      }
    };
    validate(*this); validate(other);
    for (const auto &r : other.ranges)
      for (const auto &old : ranges)
        require(!intersects(r.start, r.end, old), "appended memory allocations overlap");
    for (const auto &p : other.pages) {
      require(!pages.count(p.first), "appended sparse page already exists");
      for (const auto &old : ranges)
        require(!intersects(p.first, p.first + page_bytes, old),
          "appended sparse page shadows prior allocation");
    }
    for (const auto &p : pages)
      for (const auto &r : other.ranges)
        require(!intersects(p.first, p.first + page_bytes, r),
          "prior sparse page shadows appended allocation");
    Memory next = *this;
    next.ranges.clear();
    std::merge(ranges.begin(), ranges.end(), other.ranges.begin(), other.ranges.end(),
      std::back_inserter(next.ranges), [](const auto &a, const auto &b) { return a.start < b.start; });
    next.pages.insert(other.pages.begin(), other.pages.end());
    ranges.swap(next.ranges); pages.swap(next.pages);
  }
  static Memory read(const std::string &path) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    require(bool(in), "cannot open sparse memory");
    const auto length = in.tellg(); require(length >= 16, "short sparse memory header");
    in.seekg(0); magic(in, "OGMEM001");
    const uint64_t ranges = read_le(in, 4), pages = read_le(in, 4);
    require(ranges <= 0x7fffffff && pages <= limit / page_bytes, "invalid sparse memory counts");
    require(uint64_t(length) == 16 + ranges * 24 + pages * (page_bytes + 8), "sparse memory size mismatch");
    Memory result;
    uint64_t previous_end = 0;
    for (uint64_t n = 0; n < ranges; ++n) {
      const uint64_t start = read_le(in, 8), end = read_le(in, 8), fill = read_le(in, 4);
      require(read_le(in, 4) == 0, "nonzero sparse memory reserved field");
      require(start >= previous_end && start < end && end <= limit && fill <= 255,
              "invalid sparse memory allocation");
      result.ranges.push_back({start, end, uint8_t(fill)}); previous_end = end;
    }
    uint64_t previous = 0;
    for (uint64_t n = 0; n < pages; ++n) {
      const uint64_t base = read_le(in, 8);
      require((base & (page_bytes - 1)) == 0 && base <= limit - page_bytes &&
              (n == 0 || base > previous), "invalid or duplicate sparse page");
      std::array<uint8_t, page_bytes> data;
      in.read(reinterpret_cast<char *>(data.data()), data.size());
      require(bool(in), "truncated sparse page");
      result.pages.emplace(base, std::move(data)); previous = base;
    }
    require(in.peek() == EOF, "trailing sparse memory data");
    return result;
  }
  void write(const std::string &path) const {
    std::ofstream out(path, std::ios::binary);
    require(bool(out), "cannot create sparse memory");
    out.write("OGMEM001", 8); write_le(out, ranges.size(), 4); write_le(out, pages.size(), 4);
    for (const auto &r : ranges) {
      write_le(out, r.start, 8); write_le(out, r.end, 8);
      write_le(out, r.fill, 4); write_le(out, 0, 4);
    }
    for (const auto &p : pages) {
      write_le(out, p.first, 8);
      out.write(reinterpret_cast<const char *>(p.second.data()), p.second.size());
    }
    out.flush();
    require(bool(out), "cannot write sparse memory");
  }
};

// The product host has a 256-bit external AXI port and 64-byte memory lines.
struct Requests {
  bool arvalid = false, awvalid = false, wvalid = false, wlast = false;
  bool rready = false, bready = false;
  uint64_t araddr = 0, awaddr = 0;
  uint32_t arid = 0, awid = 0, arlen = 0, awlen = 0;
  uint32_t arsize = 5, awsize = 5, arburst = 1, awburst = 1;
  std::array<uint8_t, 32> wdata{};
  uint32_t wstrb = 0;
};
struct Responses {
  bool arready = false, awready = false, wready = false;
  bool rvalid = false, rlast = false, bvalid = false;
  uint32_t rid = 0, bid = 0, rresp = 0, bresp = 0;
  std::array<uint8_t, 32> rdata{};
};
struct Traffic {
  uint64_t reads = 0, read_beats = 0, read_bus_bytes = 0;
  uint64_t writes = 0, write_beats = 0, write_bus_bytes = 0, enabled_write_bytes = 0;
  uint64_t read_faults = 0, write_faults = 0, acknowledgements = 0;
};
enum class ResponseChannel { read, write };

/** Two-phase AXI service: drive every input, settle the RTL, then observe all
  * handshakes at the same pre-edge snapshot. Read snapshots precede writes.
  * A response remains stable through stalls. W may arrive before AW.
  */
class Agent {
  struct Read {
    uint64_t due, base; uint32_t id, beats, beat, offset, response;
    std::array<uint8_t, 64> data;
  };
  struct Ack { uint64_t due, base; uint32_t id, response; };
  struct Hold {
    ResponseChannel channel;
    uint64_t begin, end, cycles_at_arm;
    bool read_bypass;
    uint64_t companion_line = 0, companion_cycles = 0;
    bool companion_released = false;
    bool released = false;
  };
  Memory &memory;
  std::deque<Read> reads;
  std::optional<size_t> presented_read;
  std::deque<Ack> acks;
  bool have_aw = false, have_last = false;
  uint64_t write_address = 0;
  uint32_t write_id = 0, expected_beats = 0, write_beats = 0;
  std::array<uint8_t, 64> write_data{};
  uint64_t write_mask = 0;
  std::optional<std::pair<uint64_t, uint64_t>> read_fault_range;
  uint64_t injected_reads = 0;
  std::optional<std::pair<uint64_t, uint64_t>> first_write_fault_range;
  bool write_fault_pending = false;
  bool commit_failed_write = false;
  uint64_t injected_writes = 0;
  uint64_t committed_error_writes = 0;
  uint64_t matched_writes = 0;
  std::optional<Hold> response_hold;
  uint64_t read_hold_cycles = 0, write_hold_cycles = 0;
  bool gated(ResponseChannel channel, uint64_t base) const {
    return response_hold && !response_hold->released && response_hold->channel == channel &&
      response_hold->begin <= base && base < response_hold->end;
  }
  bool companion_gated(uint64_t base) const {
    return response_hold && response_hold->companion_line && !response_hold->companion_released &&
      response_hold->companion_line == base;
  }
  bool read_gated(uint64_t base) const {
    return gated(ResponseChannel::read, base) || companion_gated(base);
  }
  size_t read_position(uint64_t cycle) const {
    if (presented_read) return *presented_read;
    if (reads.empty() || reads.front().due > cycle) return reads.size();
    if (!read_gated(reads.front().base)) return 0;
    if (!response_hold->read_bypass) return reads.size();
    // Requests with older responses under the same AXI ID cannot bypass.
    for (size_t index = 1; index < reads.size() && reads[index].due <= cycle; ++index) {
      const auto &next = reads[index];
      if (!read_gated(next.base) &&
          std::none_of(reads.begin(), reads.begin() + index,
                       [&](const auto &older) { return older.id == next.id; }))
        return index;
    }
    return reads.size();
  }
public:
  Traffic traffic;
  explicit Agent(Memory &backing) : memory(backing) {}

  // The physical fault plan is immutable until all accepted R/B traffic has
  // drained. Counters remain cumulative when a later healthy owner reuses RAM.
  void arm_read_faults(uint64_t begin, uint64_t end) {
    require(drained() && !read_fault_range, "physical read fault plan is already active or busy");
    require(begin < end && !(begin & 63) && !(end & 63) && end <= Memory::limit &&
      std::any_of(memory.ranges.begin(), memory.ranges.end(), [&](const auto &r) {
        return r.start <= begin && end <= r.end;
      }), "physical read fault range is not aligned and fully backed");
    read_fault_range = std::make_pair(begin, end);
  }
  void disarm_read_faults() {
    require(drained() && bool(read_fault_range), "physical read fault plan is absent or busy");
    read_fault_range.reset();
  }
  uint64_t injected_read_faults() const { return injected_reads; }

  // Fail one actual matching lower write, with its original backing retained.
  // Later writes in the interval succeed, including another workgroup's RMW.
  void arm_first_write_fault(uint64_t begin, uint64_t end) {
    arm_write_error(begin,end,false);
  }
  void arm_accepted_write_error(uint64_t begin, uint64_t end) {
    arm_write_error(begin,end,true);
  }
private:
  void arm_write_error(uint64_t begin, uint64_t end, bool commit) {
    require(drained() && !first_write_fault_range,"physical first-write fault plan is already active or busy");
    require(begin < end && !(begin & 63) && !(end & 63) && end <= Memory::limit &&
      std::any_of(memory.ranges.begin(),memory.ranges.end(),[&](const auto &r) {
        return r.start <= begin && end <= r.end;
      }),"physical first-write fault range is not aligned and fully backed");
    first_write_fault_range=std::make_pair(begin,end);write_fault_pending=true;matched_writes=0;
    commit_failed_write=commit;
  }
public:
  void disarm_first_write_fault() {
    require(drained() && first_write_fault_range && !write_fault_pending,
      "physical first-write fault plan is absent, unused or busy");
    first_write_fault_range.reset();
  }
  uint64_t injected_write_faults() const { return injected_writes; }
  uint64_t accepted_write_faults() const { return committed_error_writes; }
  uint64_t first_write_attempts() const { return matched_writes; }

  // Arm only before traffic: a VALID already exposed to the master must never
  // be withdrawn. Release only opens the gate; plan changes require full drain.
  void arm_response_hold(ResponseChannel channel, uint64_t begin, uint64_t end, bool read_bypass = false,
      uint64_t companion_line = 0) {
    require(channel == ResponseChannel::read || channel == ResponseChannel::write,
      "unknown AXI response hold channel");
    require(!read_bypass || channel == ResponseChannel::read, "AXI read bypass requires a read hold");
    require(drained() && !response_hold, "response hold plan is already active or busy");
    require(begin < end && !(begin & 63) && !(end & 63) && end <= Memory::limit &&
      std::any_of(memory.ranges.begin(), memory.ranges.end(), [&](const auto &r) {
        return r.start <= begin && end <= r.end;
      }), "response hold interval is not aligned and fully backed");
    require(!companion_line || (read_bypass && memory.contains_line(companion_line) &&
      (companion_line + 64 <= begin || end <= companion_line)), "companion read requires a separate backed line");
    response_hold = Hold{channel, begin, end,
      channel == ResponseChannel::read ? read_hold_cycles : write_hold_cycles, read_bypass, companion_line};
  }
  void release_companion_response_hold() {
    require(response_hold && response_hold->companion_cycles && !response_hold->companion_released && !drained(),
      "no companion read response to release");
    response_hold->companion_released = true;
  }
  void release_response_hold() {
    require(response_hold && !response_hold->released && !drained(), "response hold is absent, released or idle");
    const auto cycles = response_hold->channel == ResponseChannel::read ? read_hold_cycles : write_hold_cycles;
    require(cycles > response_hold->cycles_at_arm, "no selected due response was withheld");
    response_hold->released = true;
  }
  void disarm_response_hold() {
    require(response_hold && drained(), "response hold plan is absent or busy");
    response_hold.reset();
  }
  uint64_t held_read_cycles() const { return read_hold_cycles; }
  uint64_t held_write_cycles() const { return write_hold_cycles; }
  uint64_t held_companion_cycles() const { return response_hold ? response_hold->companion_cycles : 0; }
  bool read_pending(uint64_t line) const {
    return std::any_of(reads.begin(), reads.end(), [line](const auto &burst) { return burst.base == line; });
  }
  uint64_t sole_held_read_cycles(uint64_t line) const {
    if (!gated(ResponseChannel::read, line) || response_hold->begin != line ||
        response_hold->end != line + 64 || reads.size() != 1 || reads.front().base != line ||
        reads.front().beat || presented_read || !acks.empty() || have_aw || have_last || write_beats)
      return 0;
    return read_hold_cycles - response_hold->cycles_at_arm;
  }

  Responses drive(uint64_t cycle) const {
    Responses out;
    out.arready = reads.size() < 16;
    out.awready = !have_aw;
    out.wready = !have_last;
    const size_t selected = read_position(cycle);
    if (selected < reads.size()) {
      const auto &r = reads[selected];
      out.rvalid = true; out.rlast = r.beat + 1 == r.beats;
      out.rid = r.id; out.rresp = r.response;
      std::copy_n(r.data.begin() + r.offset + r.beat * 32, 32, out.rdata.begin());
    }
    if (!acks.empty()) {
      out.bvalid = acks.front().due <= cycle && !gated(ResponseChannel::write, acks.front().base);
      out.bid = acks.front().id; out.bresp = acks.front().response;
    }
    return out;
  }

  void observe(uint64_t cycle, const Requests &in, const Responses &out) {
    const size_t selected = read_position(cycle);
    if (response_hold && response_hold->companion_line) {
      bool primary = false, companion = false;
      for (const auto &pending : reads) {
        if (pending.due > cycle) break;
        primary |= gated(ResponseChannel::read, pending.base);
        companion |= companion_gated(pending.base);
      }
      read_hold_cycles += primary;
      response_hold->companion_cycles += companion;
    } else if (!reads.empty() && reads.front().due <= cycle && gated(ResponseChannel::read, reads.front().base)) {
      ++read_hold_cycles;
    }
    require(!out.rvalid || (selected < reads.size() && !read_gated(reads[selected].base)),
      "held read response escaped its gate");
    if (!acks.empty() && acks.front().due <= cycle && gated(ResponseChannel::write, acks.front().base)) {
      require(!out.bvalid, "held write response escaped its gate");
      ++write_hold_cycles;
    }
    // AR snapshots the backing before a concurrent W changes any byte.
    if (in.arvalid && out.arready) {
      require(in.arsize <= 5 && in.arburst == 1 && in.arlen <= 1 &&
              in.araddr < Memory::limit &&
              (in.arlen == 0 || (in.arsize == 5 && (in.araddr & 63) == 0)),
              "unsupported product AXI read burst");
      const uint64_t base = in.araddr & ~uint64_t(63);
      const bool backed = memory.contains_line(base);
      const bool injected = read_fault_range && read_fault_range->first <= base && base < read_fault_range->second;
      require(!injected || backed, "physical fault source lost its original backing");
      const bool fault = !backed || injected;
      Read r{cycle + 3, base, in.arid, in.arlen + 1, 0, uint32_t(in.araddr & 32), uint32_t(fault ? 2 : 0), {}};
      for (unsigned b = 0; b < 64; ++b) r.data[b] = memory.byte(base + b);
      reads.push_back(r); ++traffic.reads; traffic.read_faults += fault;
      injected_reads += injected;
    }
    if (in.awvalid && out.awready) {
      require(in.awsize <= 5 && in.awburst == 1 && in.awlen <= 1 &&
              in.awaddr < Memory::limit &&
              (in.awlen == 0 || (in.awsize == 5 && (in.awaddr & 63) == 0)),
              "unsupported product AXI write burst");
      have_aw = true; write_address = in.awaddr; write_id = in.awid;
      expected_beats = in.awlen + 1; ++traffic.writes;
    }
    if (in.wvalid && out.wready) {
      require(write_beats < 2, "too many AXI write beats before WLAST");
      std::copy(in.wdata.begin(), in.wdata.end(), write_data.begin() + write_beats * 32);
      write_mask |= uint64_t(in.wstrb) << (write_beats * 32);
      ++write_beats; have_last = in.wlast;
      ++traffic.write_beats; traffic.write_bus_bytes += 32;
      traffic.enabled_write_bytes += __builtin_popcount(in.wstrb);
    }
    if (have_aw && have_last) {
      require(write_beats == expected_beats, "AWLEN and WLAST disagree");
      const unsigned offset = write_address & 32;
      require(offset + write_beats * 32 <= 64, "write burst crosses a memory line");
      const uint64_t base = write_address & ~uint64_t(63);
      const bool backed = memory.contains_line(base);
      const bool selected = first_write_fault_range &&
        first_write_fault_range->first <= base && base < first_write_fault_range->second;
      const bool injected = selected && write_fault_pending;
      matched_writes += selected;
      require(!injected || backed,"physical write fault target lost its original backing");
      const bool fault = !backed || injected;
      if(injected) { write_fault_pending=false;++injected_writes; }
      if (!fault || (injected && commit_failed_write))
        for (unsigned b = 0; b < write_beats * 32; ++b)
          if ((write_mask >> b) & 1) memory.byte(base + offset + b, write_data[b]);
      committed_error_writes += injected && commit_failed_write;
      acks.push_back({cycle + (injected ? 37 : 7), base, write_id, uint32_t(fault ? 2 : 0)});
      traffic.write_faults += fault;
      have_aw = false; have_last = false; write_beats = 0; write_mask = 0;
    }
    if (out.rvalid) {
      auto &r = reads[selected];
      // Keep the selected response stable through backpressure and between
      // beats, including when the previously held request is released.
      presented_read = selected;
      if (in.rready) {
        ++traffic.read_beats; traffic.read_bus_bytes += 32;
        if (++r.beat == r.beats) {
          if (!selected) reads.pop_front();
          else reads.erase(reads.begin() + selected);
          presented_read.reset();
        }
      }
    }
    if (out.bvalid && in.bready) {
      acks.pop_front(); ++traffic.acknowledgements;
    }
  }

  bool drained() const { return reads.empty() && acks.empty() && !have_aw && !have_last && write_beats == 0; }
};
} // namespace native_frame
