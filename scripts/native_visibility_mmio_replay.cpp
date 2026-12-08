// Replay the Linux visibility fixture on a prepared shared RTL model.
#include "native_sample_visibility_runtime.hpp"
#include "native_verilator_initial_time.hpp"

using namespace native_owner;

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
    replay_visibility_phase(bus, agent, memory, input, trace, false, 0);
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
    replay_visibility_phase(bus, agent, memory, input, trace, true, draw ? 16 : 0);
    require(input.peek() == EOF, "trailing query actions");
    if (draw)
      publish_visibility_result(session / "visibility.result", memory, trace.page);
    sim.model->final();
    std::cout << (draw ? "Dual-CU RTL counted 16 samples from the captured Mesa draw.\n" :
                 "Dual-CU RTL retired Linux counted BEGIN and END; empty GQO2 record and guard matched.\n");
    return 0;
  } catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
