// Replay the Linux command staging fixture on the actual shared RTL model.
#include "native_owner_runtime.hpp"
#include "../driver/opengpu_visibility_query_abi.h"

using namespace native_owner;

static void put_word(Memory &memory, uint32_t address, uint32_t value) {
  for (unsigned byte = 0; byte < 4; ++byte)
    memory.byte(address + byte, value >> (byte * 8));
}

int main(int argc, char **argv) {
  try {
    require(argc == 2, "usage: native_visibility_mmio_replay ACTIONS");
    std::ifstream input(argv[1], std::ios::binary);
    magic(input, "OGVQACT1");
    const auto count = read_le(input, 4);
    require(count && count <= 4096, "invalid query action count");

    // The fixture stages SATP 0x80c71000 and a record ending at 4 GiB.
    // Back that address with a writable, uncached leaf and guarded memory.
    constexpr uint32_t root = 0x71000000, table = root + 4096, page = table + 4096;
    constexpr uint32_t record = page + 4096 - OPENGPU_QUERY_RECORD_BYTES;
    Memory memory;
    memory.ranges = {{root, page, 0}, {page, page + 4096, 0xa5}};
    put_word(memory, root + 4092, (table >> 12) << 10 | 1);
    put_word(memory, table + 4092, (page >> 12) << 10 | 0x2c7);

    Simulation sim(argc, argv);
    sim.reset(Simulation::SramPresence::functional);
    Agent agent(memory);
    ReplayBus<Simulation> bus(sim, agent, 100000);
    for (uint64_t i = 0; i < count; ++i) {
      Action action{Kind(read_le(input, 4)), uint32_t(read_le(input, 4)),
                    uint32_t(read_le(input, 4)), uint32_t(read_le(input, 4))};
      Capture::address(action.address);
      bus.action(action);
    }
    require(input.peek() == EOF, "trailing query actions");
    const std::array<uint32_t, 16> expected = {
      OPENGPU_QUERY_COUNTED_RECORD_MAGIC, OPENGPU_QUERY_RECORD_BYTES, 7, 11, 1, 0, 0, 0x80c71000,
    };
    for (unsigned word = 0; word < expected.size(); ++word)
      for (unsigned byte = 0; byte < 4; ++byte)
        require(memory.byte(record + word * 4 + byte) == uint8_t(expected[word] >> (byte * 8)),
                "unexpected device query record");
    for (uint32_t address = page; address < record; ++address)
      require(memory.byte(address) == 0xa5, "query modified the record guard");
    require(agent.drained() && !(bus.read(GPU_REG_UCMD_STATUS) & GPU_UCMD_STATUS_COMPLETION),
            "device query completion did not retire");
    sim.model->final();
    std::cout << "Dual-CU RTL retired Linux counted BEGIN and END; empty GQO2 record and guard matched.\n";
    return 0;
  } catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
