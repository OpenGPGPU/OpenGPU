/* SPDX-License-Identifier: MIT */
#ifndef OPENGPU_NATIVE_NIR_TO_TGSI_H
#define OPENGPU_NATIVE_NIR_TO_TGSI_H

#include "compiler/nir/nir.h"
#ifdef __cplusplus
extern "C" {
#endif
#include "nir/nir_to_tgsi.h"
#ifdef __cplusplus
}
#endif

/* Mesa builds both halves of extended multiplication as a single 64-bit
 * result. TGSI represents them as separate 32-bit operations. */
static inline const struct tgsi_token *opengpu_native_nir_to_tgsi(nir_shader *nir, struct pipe_screen *screen)
{
    nir_shader_compiler_options options = *nir->options;
    options.lower_mul_2x32_64 = true;
    /* nir_to_tgsi consumes the shader before the temporary options expire. */
    nir->options = &options;
    return (const struct tgsi_token *)nir_to_tgsi(nir, screen);
}

#endif
