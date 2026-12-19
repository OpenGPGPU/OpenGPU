#include "native_host_simulation.hpp"
#include "native_verilator_initial_time.hpp"
#include "../driver/opengpu_compute_features.h"
#include "../driver/opengpu_native_preflight_features.h"
#include "../driver/opengpu_raster_capabilities.h"
#include "../driver/opengpu_native_sample_transport_features.h"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

static u32 read_register(void *context, u32 address)
{
    return static_cast<native_frame::Simulation *>(context)->read(address);
}

static void write_words(std::ostream &packet, native_frame::Simulation &sim, u32 base, u32 count)
{
    for (u32 i = 0; i < count; ++i) {
        const u32 word = sim.read(base + 4 * i);
        for (unsigned byte = 0; byte < 4; ++byte)
            packet.put(static_cast<char>(word >> (8 * byte)));
    }
}

int main(int argc, char **argv)
{
    try {
        const bool screen_linear = argc == 3 && std::string(argv[2]) == "--screen-linear";
        const bool fixed_depth = argc == 3 && std::string(argv[2]) == "--fixed-depth-filtering";
        const bool indexed_blend = argc == 3 && std::string(argv[2]) == "--indexed-blend";
        const bool raster = argc == 3 && std::string(argv[2]) == "--raster";
        if ((!screen_linear && !fixed_depth && !indexed_blend && !raster && argc != 2) || std::filesystem::exists(argv[1]))
            throw std::runtime_error("expected a new capability observation path");
        native_frame::Simulation sim(argc, argv);
        sim.reset(native_frame::Simulation::SramPresence::functional);
        const auto id = sim.read(GPU_REG_ID);
        const auto capabilities = sim.read(GPU_REG_CAPABILITIES);
        u32 features = 0;
        bool preflight = false;
        if (!opengpu_read_compute_features(id, 0x1000, &sim, read_register, &features))
            throw std::runtime_error("graphics probe could not decode compute resource discovery");

        if (screen_linear || indexed_blend) {
            opengpu_native_source_limits limits{};
            bool layered = false, sample = false;
            if (!opengpu_read_native_sample_transport_limits(id, features, capabilities, 0x1000, &sim,
                    read_register, &limits, &layered, &sample) || !layered || !sample)
                throw std::runtime_error("graphics capability probe requires verified GSS");
            if (screen_linear && !opengpu_read_native_screen_linear(&limits, 0x1000, &sim, read_register))
                throw std::runtime_error("screen-linear probe requires verified GSS and GFI1");
            if (indexed_blend && !opengpu_native_indexed_blend_supported(sample, 0x1000, &sim, read_register))
                throw std::runtime_error("indexed-blend probe requires verified GDB1");
        } else {
            if (!opengpu_read_native_preflight_support(id, features, capabilities, 0x1000, &sim,
                    read_register, &preflight) || !preflight)
                throw std::runtime_error("graphics texture probe requires verified GNP1");
            if (raster) {
                u32 width;
                if (!opengpu_read_native_raster_line_width(preflight, 0x1000, &sim, read_register, &width) || !width)
                    throw std::runtime_error("raster probe requires verified GRI1");
            } else if (fixed_depth) {
                if (!opengpu_native_fixed_depth_filtering_supported(preflight, 0x1000, &sim, read_register))
                    throw std::runtime_error("fixed-depth probe requires the verified GTO1 filtering bit");
            } else if (!opengpu_native_compressed_texture_formats_supported(preflight, 0x1000, &sim, read_register)) {
                throw std::runtime_error("GJP5 texture format probe requires verified GTF1");
            }
        }

        std::ofstream packet(argv[1], std::ios::binary);
        if (screen_linear) {
            packet.write("OGGFI001", 8);
            write_words(packet, sim, OPENGPU_NATIVE_BINNED_FRAGMENT_CAPABILITIES,
                        OPENGPU_NATIVE_BINNED_FRAGMENT_CAPABILITY_WORDS);
        } else if (raster) {
            packet.write("OGGRI001", 8);
            write_words(packet, sim, OPENGPU_NATIVE_BINNED_RASTER_CAPABILITIES,
                        OPENGPU_NATIVE_BINNED_RASTER_CAPABILITY_WORDS);
        } else if (indexed_blend) {
            packet.write("OGGDB001", 8);
            write_words(packet, sim, OPENGPU_NATIVE_BINNED_BLEND_CAPABILITIES,
                        OPENGPU_NATIVE_BINNED_BLEND_CAPABILITY_WORDS);
        } else if (fixed_depth) {
            packet.write("OGGTO001", 8);
            write_words(packet, sim, OPENGPU_NATIVE_BINNED_TEXTURE_CAPABILITIES,
                        OPENGPU_NATIVE_BINNED_TEXTURE_CAPABILITY_WORDS);
            write_words(packet, sim, OPENGPU_NATIVE_BINNED_TEXTURE_OPERATION_CAPABILITIES,
                        OPENGPU_NATIVE_BINNED_TEXTURE_OPERATION_CAPABILITY_WORDS);
        } else {
            packet.write("OGGTF001", 8);
            write_words(packet, sim, OPENGPU_NATIVE_BINNED_TEXTURE_FORMAT_CAPABILITIES,
                        OPENGPU_NATIVE_BINNED_TEXTURE_FORMAT_CAPABILITY_WORDS);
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
