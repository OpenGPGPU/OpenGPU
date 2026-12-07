/* SPDX-License-Identifier: MIT */
#include "opengpu_native_five_internal.h"
#include <errno.h>

struct opengpu_native_five_program *opengpu_native_five_program_create(struct pipe_context *pipe,
    const struct opengpu_native_five_link *link, unsigned vertices)
{
    struct opengpu_native_five_input input = {0};
    if (opengpu_native_five_link_capture(link, &input)) { errno = EINVAL; return NULL; }
    return opengpu_native_five_compile(pipe, &input, vertices);
}

struct opengpu_native_five_program *opengpu_native_five_program_create_options(struct pipe_context *pipe,
    const struct opengpu_native_five_link *link, unsigned vertices,
    const struct opengpu_native_five_compile_options *options)
{
    struct opengpu_native_five_input input = {0};
    if (opengpu_native_five_link_capture(link, &input)) { errno = EINVAL; return NULL; }
    return opengpu_native_five_compile_options(pipe, &input, vertices, options);
}

struct opengpu_native_five_program *opengpu_native_five_program_create_driver(struct pipe_context *pipe,
    const struct opengpu_native_five_link *link, unsigned vertices)
{
    struct opengpu_native_five_input input = {0};
    if (opengpu_native_five_link_capture(link, &input)) { errno = EINVAL; return NULL; }
    return opengpu_native_five_compile_driver(pipe, &input, vertices, OPENGPU_FRAGMENT_RATE_FROM_SHADER, NULL);
}
