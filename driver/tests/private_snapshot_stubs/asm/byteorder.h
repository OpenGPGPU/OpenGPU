#ifndef OPENGPU_TEST_BYTEORDER_H
#define OPENGPU_TEST_BYTEORDER_H

typedef uint32_t __le32;
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
#define cpu_to_le32(value) ((uint32_t)(value))
#define le32_to_cpu(value) ((uint32_t)(value))
#else
#define cpu_to_le32(value) __builtin_bswap32((uint32_t)(value))
#define le32_to_cpu(value) __builtin_bswap32((uint32_t)(value))
#endif

#endif
