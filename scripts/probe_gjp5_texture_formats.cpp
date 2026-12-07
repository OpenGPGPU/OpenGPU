#include "native_host_simulation.hpp"
#include "native_verilator_initial_time.hpp"
#include "../driver/opengpu_compute_features.h"
#include "../driver/opengpu_native_preflight_features.h"
#include "../driver/opengpu_native_sample_transport_features.h"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

static u32 read_register(void *context, u32 address)
{
    return static_cast<native_frame::Simulation *>(context)->read(address);
}

int main(int argc, char **argv)
{
    try {
        const bool screen_linear = argc == 3 && std::string(argv[2]) == "--screen-linear";
        if ((!screen_linear && argc != 2) || std::filesystem::exists(argv[1]))
            throw std::runtime_error("expected a new capability observation path");
        native_frame::Simulation sim(argc, argv);
        sim.reset(native_frame::Simulation::SramPresence::functional);
        const auto id = sim.read(GPU_REG_ID);
        const auto capabilities = sim.read(GPU_REG_CAPABILITIES);
        u32 features = 0;
        bool preflight = false;
        if (!opengpu_read_compute_features(id, 0x1000, &sim, read_register, &features))
            throw std::runtime_error("graphics probe could not decode compute resource discovery");

        const u32 base = screen_linear ? OPENGPU_NATIVE_BINNED_FRAGMENT_CAPABILITIES
                                       : OPENGPU_NATIVE_BINNED_TEXTURE_FORMAT_CAPABILITIES;
        const u32 words = screen_linear ? OPENGPU_NATIVE_BINNED_FRAGMENT_CAPABILITY_WORDS
                                        : OPENGPU_NATIVE_BINNED_TEXTURE_FORMAT_CAPABILITY_WORDS;
        if (screen_linear) {
            opengpu_native_source_limits limits{};
            bool layered = false, sample = false;
            if (!opengpu_read_native_sample_transport_limits(id, features, capabilities, 0x1000, &sim,
                    read_register, &limits, &layered, &sample) || !layered || !sample ||
                !opengpu_read_native_screen_linear(&limits, 0x1000, &sim, read_register))
                throw std::runtime_error("screen-linear probe requires verified GSS and GFI1");
        } else if (!opengpu_read_native_preflight_support(id, features, capabilities, 0x1000, &sim,
                       read_register, &preflight) ||
                   !opengpu_native_compressed_texture_formats_supported(preflight, 0x1000, &sim, read_register)) {
            throw std::runtime_error("GJP5 texture format discovery did not verify GNP1 and GTF1");
        }

        std::ofstream packet(argv[1], std::ios::binary);
        packet.write(screen_linear ? "OGGFI001" : "OGGTF001", 8);
        for (unsigned i = 0; i < words; ++i) {
            const u32 word = sim.read(base + 4 * i);
            for (unsigned byte = 0; byte < 4; ++byte)
                packet.put(static_cast<char>(word >> (8 * byte)));
        }
        packet.close();
        if (!packet)
            throw std::runtime_error("could not write the observed graphics capability words");
        sim.model->final();
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
