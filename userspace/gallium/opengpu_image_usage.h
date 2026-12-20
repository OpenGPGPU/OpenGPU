/* SPDX-License-Identifier: MIT */
#ifndef OPENGPU_IMAGE_USAGE_H
#define OPENGPU_IMAGE_USAGE_H
/* Static unit usage from a validated shader, before binding GEM views. */
struct opengpu_image_usage {
    unsigned declared, writable, targets[4], formats[4];
    unsigned reads, writes, queries, atomics, float_exchange;
};
static inline unsigned opengpu_image_units(const struct opengpu_image_usage *images)
{
    return images->reads | images->writes | images->queries;
}
#endif
