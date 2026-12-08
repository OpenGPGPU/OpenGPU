// Replay the Linux command staging fixture on the actual shared RTL model.
#include "native_owner_runtime.hpp"
#include "../driver/opengpu_visibility_query_abi.h"

using namespace native_owner;

int main(int argc, char **argv) {
  try {
    require(argc == 3, "usage: native_visibility_mmio_replay ACTIONS MEMORY");
    std::ifstream input(argv[1], std::ios::binary);
    magic(input, "OGVQACT3");
    const auto record = read_le(input, 8);
    const auto root = read_le(input, 4);
    const auto begin_count = read_le(input, 4);
    const auto end_count = read_le(input, 4);
    require(begin_count && begin_count <= 4096 && end_count && end_count <= 4096,
            "invalid query action count");
    Memory memory = Memory::read(argv[2]);
    require(!(record & (Memory::page_bytes - 1)) && record <= Memory::limit - Memory::page_bytes &&
            memory.contains_line(record) && memory.contains_line(record + Memory::page_bytes - 64),
            "invalid Linux query result page");

    Simulation sim(argc, argv);
    sim.reset(Simulation::SramPresence::functional);
    Agent agent(memory);
    ReplayBus<Simulation> bus(sim, agent, 100000);
    const auto replay_phase = [&](uint64_t actions, uint32_t available) {
      for (uint64_t i = 0; i < actions; ++i) {
        Action action{Kind(read_le(input, 4)), uint32_t(read_le(input, 4)),
                      uint32_t(read_le(input, 4)), uint32_t(read_le(input, 4))};
        Capture::address(action.address);
        bus.action(action);
      }
      const std::array<uint32_t, 16> expected = {
        OPENGPU_QUERY_COUNTED_RECORD_MAGIC, OPENGPU_QUERY_RECORD_BYTES, 7, 11, available, 0, 0, uint32_t(root),
      };
      for (unsigned word = 0; word < expected.size(); ++word)
        for (unsigned byte = 0; byte < 4; ++byte)
          require(memory.byte(record + word * 4 + byte) == uint8_t(expected[word] >> (byte * 8)),
                  "unexpected device query record");
      for (uint64_t address = record + OPENGPU_QUERY_RECORD_BYTES; address < record + Memory::page_bytes; ++address)
        require(memory.byte(address) == 0xa5, "query modified the record guard");
      require(agent.drained() && !(bus.read(GPU_REG_UCMD_STATUS) & GPU_UCMD_STATUS_COMPLETION),
              "device query completion did not retire");
    };
    replay_phase(begin_count, 0);
    replay_phase(end_count, 1);
    require(input.peek() == EOF, "trailing query actions");
    sim.model->final();
    std::cout << "Dual-CU RTL retired Linux counted BEGIN and END; empty GQO2 record and guard matched.\n";
    return 0;
  } catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
