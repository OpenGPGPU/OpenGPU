// Replay Linux visibility command staging on the shared RTL model.
#include "native_sample_owner_runtime.hpp"
#include "native_verilator_initial_time.hpp"
#include "../driver/opengpu_visibility_query_abi.h"

using namespace native_owner;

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

static void replay_phase(ReplayBus<Simulation> &bus, const Agent &agent, const Memory &memory,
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

int main(int argc, char **argv) {
  try {
    require(argc == 3, "usage: native_visibility_mmio_replay ACTIONS MEMORY | --mesa-session DIRECTORY");
    const bool draw = std::string(argv[1]) == "--mesa-session";
    const std::filesystem::path session = argv[2];
    std::ifstream input(draw ? session / "visibility.actions" : std::filesystem::path(argv[1]), std::ios::binary);
    const auto trace = VisibilityTrace::read(input, draw);
    Memory memory = Memory::read(draw ? (session / "union.memory").string() : argv[2]);
    require(!(trace.page & (Memory::page_bytes - 1)) && trace.page <= Memory::limit - Memory::page_bytes &&
            memory.contains_line(trace.page) && memory.contains_line(trace.page + Memory::page_bytes - 64),
            "invalid Linux query result page");

    Simulation sim(argc, argv);
    sim.reset(Simulation::SramPresence::functional);
    Agent agent(memory);
    ReplayBus<Simulation> bus(sim, agent, 100000);
    const auto profile = draw ? std::optional(probe_sample_profile(sim, agent, bus)) : std::nullopt;
    replay_phase(bus, agent, memory, input, trace, false, 0);
    if (draw) {
      const auto capture = SampleCapture::read((session / "record-0.capture").string(), true);
      match_profile(capture, *profile);
      require(trace.root == owner_enqueued_satp(capture), "draw and query use different VM roots");
      native_frame::ExecutionProgress progress(session);
      progress.begin("query-bracketed-attachmentless", 1, 1, capture.max_cycles,
                     native_frame::progress_counters(0, bus.cycles, agent.traffic));
      const auto held = hold_record(sim, agent, bus, memory, capture, true, &progress);
      require(held.result.completion & 0x8000, "attachmentless draw did not complete");
      bus.write(GPU_REG_UCMD_COMPLETION_POP, 1);
      bus.write(GPU_REG_IRQ, GPU_IRQ_ENABLE | GPU_IRQ_PENDING);
      progress.finish(native_frame::progress_counters(bus.cycles - held.start_cycles, bus.cycles, agent.traffic));
    }
    replay_phase(bus, agent, memory, input, trace, true, draw ? 16 : 0);
    require(input.peek() == EOF, "trailing query actions");
    if (draw)
      atomic_json(session / "visibility.result", [&](auto &out) {
        out.write("OGVQRES1", 8);
        for (unsigned byte = 0; byte < OPENGPU_QUERY_RECORD_BYTES; ++byte)
          out.put(char(memory.byte(trace.page + byte)));
      });
    sim.model->final();
    std::cout << (draw ? "Dual-CU RTL counted 16 samples from the captured Mesa draw.\n" :
                 "Dual-CU RTL retired Linux counted BEGIN and END; empty GQO2 record and guard matched.\n");
    return 0;
  } catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
