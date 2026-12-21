/* SPDX-License-Identifier: MIT */
#ifndef OPENGPU_IMAGE_SIZE_INSTRUCTION_H
#define OPENGPU_IMAGE_SIZE_INSTRUCTION_H

/* Internal imageSize, CUSTOM1 function 27. Operands are vector unit
 * indices and target/kind/optional-format controls. No captured parameter
 * tuples are consumed. This encoder does not establish hardware support. */
static inline int opengpu_image_size_instruction(unsigned *out, unsigned axis,
    unsigned destination, unsigned units, unsigned controls, unsigned unmasked)
{
    if (!out || axis > 3 || destination >= 32 || units >= 32 || controls >= 32 || unmasked > 1)
        return 0;
    *out = (27u << 26) | (unmasked << 25) | (controls << 20) |
        (units << 15) | (axis << 12) | (destination << 7) | 0x2bu;
    return 1;
}
/* Axis 0 is the original buffer count. Axes 1..3 select width,
 * height and array layers or volume depth respectively. */
static inline int opengpu_buffer_image_size_instruction(unsigned *out,
    unsigned destination, unsigned units, unsigned controls, unsigned unmasked)
{
    return opengpu_image_size_instruction(out, 0, destination, units, controls, unmasked);
}
#endif
