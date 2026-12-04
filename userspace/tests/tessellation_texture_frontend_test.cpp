/* SPDX-License-Identifier: MIT */
#include "opengpu_native_tess_uniform_emit.h"
#include "opengpu_tess_frontend.h"
#include <cassert>
#include <cstdio>
#include <string>

static void save_program(const std::string &path, const opengpu_native_tess_program &program)
{
    FILE *file = fopen(path.c_str(), "wb");
    assert(file && program.words <= 512);
    for (unsigned i = 0; i < program.words; ++i)
        for (unsigned byte = 0; byte < 4; ++byte)
            assert(fputc((program.code[i] >> (8 * byte)) & 255, file) != EOF);
    assert(!fclose(file));
}

static void compile_case(const std::string &input, const std::string &output, bool buffer)
{
    const std::string source = input + "/texture";
    const std::string stages = source + (buffer ? "-buffer" : "");
    const std::string vs = source + ".vert", tc = stages + ".tesc", te = stages + ".tese", fs = source + ".frag";
    const char *files[] = {vs.c_str(), tc.c_str(), te.c_str(), nullptr, fs.c_str()};
    void *link = opengpu_tess_frontend_texture_compile(files, (output + "/actual").c_str());
    assert(link);
    opengpu_native_tess_program programs[2] = {};
    opengpu_native_tess_texture_link maps[2] = {};
    assert(!opengpu_tess_frontend_texture_programs(link, 2, &programs[0], &programs[1], &maps[0], &maps[1]));
    for (unsigned i = 0; i < 2; ++i) {
        assert(maps[i].samplers == 1 && maps[i].units[0] == 95);
        unsigned operations[7] = {};
        for (unsigned j = 0; j < programs[i].words; ++j) {
            uint32_t inst = programs[i].code[j];
            unsigned function = inst >> 26;
            if ((inst & 127) == 0x2b && function >= 3 && function <= 6)
                ++operations[function];
        }
        if (buffer) {
            assert(operations[3] == 8 && operations[4] == 0);
            assert(operations[5] == 4 && operations[6] == i);
        } else {
            assert(operations[3] == (i ? 16u : 8u) && operations[4] == 4);
            assert(operations[5] == 4 * i && operations[6] == 2 * i);
        }
        save_program(output + (i ? "/native-tes.words" : "/native-tcs.words"), programs[i]);
    }
    const auto &c = programs[0].layout;
    const auto &e = programs[1].layout;
    FILE *layout = fopen((output + "/layout.args").c_str(), "w");
    assert(layout);
    assert(fprintf(layout, "%u %u %u %u %u %u\n", c.input_vertices, c.input_components,
                   c.output_vertices, c.output_components, c.patch_components, e.output_components) > 0);
    assert(!fclose(layout));
    opengpu_tess_frontend_destroy(link);
}

int main(int argc, char **argv)
{
    assert(argc == 3);
    const std::string output = argv[2];
    compile_case(argv[1], output + "/texture", false);
    compile_case(argv[1], output + "/texture-buffer", true);
    puts("Original Mesa TCS/TES API95 2D sample/fetch/size and buffer fetch/size compile passed");
}
