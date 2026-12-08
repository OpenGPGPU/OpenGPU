#pragma once
#include "native_sample_owner_runtime.hpp"
#include "../driver/opengpu_visibility_query_abi.h"

namespace native_owner {
struct VisibilityTrace {
  uint64_t page, root, context, cookie, begin, end;

  static VisibilityTrace read(std::istream &input, bool draw) {
    magic(input, draw ? "OGVQDRW1" : "OGVQACT3");
    VisibilityTrace trace{};
    trace.page = read_le(input, 8);
    trace.root = read_le(input, 4);
    trace.context = draw ? read_le(input, 4) : 7;
    trace.cookie = draw ? read_le(input, 4) : 11;
    trace.begin = read_le(input, 4);
    trace.end = read_le(input, 4);
    require(trace.begin && trace.begin <= 4096 && trace.end && trace.end <= 4096,
            "invalid query action count");
    return trace;
  }
};

inline void replay_visibility_phase(ReplayBus<Simulation> &bus, const Agent &agent, const Memory &memory,
                         std::istream &input, const VisibilityTrace &trace, bool end, uint32_t samples) {
  bus.begin_record(20000);
  const auto count = end ? trace.end : trace.begin;
  for (uint64_t i = 0; i < count; ++i) {
    Action action{Kind(read_le(input, 4)), uint32_t(read_le(input, 4)),
                  uint32_t(read_le(input, 4)), uint32_t(read_le(input, 4))};
    Capture::address(action.address);
    bus.action(action);
  }
  const std::array<uint32_t, 16> expected = {
    OPENGPU_QUERY_COUNTED_RECORD_MAGIC, OPENGPU_QUERY_RECORD_BYTES,
    uint32_t(trace.context), uint32_t(trace.cookie), uint32_t(end), samples, 0, uint32_t(trace.root),
  };
  for (unsigned word = 0; word < expected.size(); ++word)
    for (unsigned byte = 0; byte < 4; ++byte)
      require(memory.byte(trace.page + word * 4 + byte) == uint8_t(expected[word] >> (byte * 8)),
              ("unexpected device query record at word " + std::to_string(word)).c_str());
  for (uint64_t address = trace.page + OPENGPU_QUERY_RECORD_BYTES; address < trace.page + Memory::page_bytes; ++address)
    require(memory.byte(address) == 0xa5, "query modified the record guard");
  require(agent.drained() && !(bus.read(GPU_REG_UCMD_STATUS) & GPU_UCMD_STATUS_COMPLETION),
          "device query completion did not retire");
}

inline void publish_visibility_result(const std::filesystem::path &path, const Memory &memory, uint64_t page) {
  atomic_json(path, [&](auto &out) {
    out.write("OGVQRES1", 8);
    for (unsigned byte = 0; byte < OPENGPU_QUERY_RECORD_BYTES; ++byte)
      out.put(char(memory.byte(page + byte)));
  });
}

inline void active_sample_visibility(Simulation &sim, Agent &agent, ReplayBus<Simulation> &bus,
    Memory &memory, const SampleCapture &draw, const std::filesystem::path &output,
    const std::filesystem::path &session, std::chrono::milliseconds timeout, unsigned samples) {
  const auto profile = probe_sample_profile(sim, agent, bus);
  std::ifstream input(session / "visibility.actions", std::ios::binary);
  const auto trace = VisibilityTrace::read(input, true);
  require(trace.root == owner_enqueued_satp(draw), "draw and query use different VM roots");
  require(!(trace.page & (Memory::page_bytes - 1)) && trace.page <= Memory::limit - Memory::page_bytes &&
          memory.contains_line(trace.page) && memory.contains_line(trace.page + Memory::page_bytes - 64),
          "invalid Linux query result page");

  PtePages pte;
  native_frame::ExecutionProgress progress(output);
  replay_visibility_phase(bus, agent, memory, input, trace, false, 0);
  run_sample_record(sim, agent, bus, memory, pte, profile, draw, output, session, timeout, 0, 1, &progress);
  replay_visibility_phase(bus, agent, memory, input, trace, true, 16 * samples);
  require(input.peek() == EOF, "trailing query actions");
  publish_visibility_result(session / "visibility.result", memory, trace.page);
  cleanup_records(sim, agent, bus, memory, session, pte, 1, timeout);
}

} // namespace native_owner
