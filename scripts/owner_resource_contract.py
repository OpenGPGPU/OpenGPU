"""Intermediate complete-owner resource composition, not execution evidence.

The old v1 table remains frozen. The compute stage adds checked shared atomics
on both CUs while preserving all its native/compute transports. Final v2 GS,
layered draws, query/TF and image qualification remain separate open gates;
this intermediate identity cannot be relabeled as the final product.
"""
from prepare_native_owner_flashsim import EXPECTED_WORDS as V1_WORDS

VERSION = 2
PROFILE = 'two-cu-vga60-owner-v2'
COMPUTE_STAGE = PROFILE + '-compute-stage'
COMPUTE_SCHEMA = 'opengpu-compute-owner-profile-v2'
COMPUTE_WORDS = [dict(word, value=word['value'] | (1 << 18))
                 if word['address'] == 0x368 else dict(word) for word in V1_WORDS]

# GNJ2/GNF3/GNY2 is a different packet factory. In particular the actual layered
# memory namespaces use 11 native transaction-ID bits instead of the old nine.
FULL_STAGE = 'geometry-compute'
FULL_COMPUTE_SCHEMA = 'opengpu-compute-owner-profile-v3'
FULL_WORDS = [dict(word, value={0x368: 0xfffff, 0x160: 0x474e4305,
    0x168: 0x474e4a02, 0x17c: 0x8813db02}.get(word['address'], word['value']))
    for word in V1_WORDS] + [dict(address=0x500+4*i, value=value) for i,value in enumerate(
        (0x47475301, 8, 31, 0x474e4a02, 0x474e4603, 0x474e5902, 0xff840206, 0x04001000))]

# Sample inputs require their own complete factory; the 104-word target stays
# frozen. Neither contract is a statement of execution or full API qualification.
SAMPLE_PROFILE = PROFILE + '-sample-stage'
SAMPLE_STAGE = 'geometry-compute-sample'
SAMPLE_WORDS = [dict(word, value=0x1fffff if word['address'] == 0x368 else word['value'])
    for word in FULL_WORDS] + [dict(address=0x520+4*i, value=value) for i,value in enumerate(
        (0x47535301, 8, 1, 31, 0xc0, 0x4d041004, 0x7ff, 7))]
SAMPLE_COVERAGE_PROFILE = PROFILE + '-sample-coverage-stage'
SAMPLE_COVERAGE_STAGE = SAMPLE_STAGE + '-coverage'
SAMPLE_COVERAGE_WORDS = [dict(word, value={0x520: 0x47535302, 0x528: 2, 0x52c: 63}.get(
    word['address'], word['value'])) for word in SAMPLE_WORDS]
SAMPLE_INTERPOLATION_PROFILE = PROFILE + '-sample-interpolation-stage'
SAMPLE_INTERPOLATION_STAGE = SAMPLE_STAGE + '-interpolation'
SAMPLE_INTERPOLATION_WORDS = [dict(word, value={0x520: 0x47535303, 0x528: 3, 0x52c: 127}.get(
    word['address'], word['value'])) for word in SAMPLE_WORDS]
SAMPLE_RASTER_MASK_PROFILE = PROFILE + '-sample-raster-mask-stage'
SAMPLE_RASTER_MASK_STAGE = SAMPLE_STAGE + '-raster-mask'
SAMPLE_RASTER_MASK_WORDS = [dict(word, value={0x520: 0x47535304, 0x528: 4, 0x52c: 255}.get(
    word['address'], word['value'])) for word in SAMPLE_WORDS]
SAMPLE_PIXEL_MASK_PROFILE = PROFILE + '-sample-pixel-mask-stage'
SAMPLE_PIXEL_MASK_STAGE = SAMPLE_STAGE + '-pixel-mask'
SAMPLE_PIXEL_MASK_WORDS = [dict(word, value={0x520: 0x47535305, 0x528: 5, 0x52c: 511, 0x530: 448}.get(
    word['address'], word['value'])) for word in SAMPLE_WORDS]
SAMPLE_CENTER_COVERAGE_PROFILE = PROFILE + '-sample-center-coverage-stage'
SAMPLE_CENTER_COVERAGE_STAGE = SAMPLE_STAGE + '-center-coverage'
SAMPLE_CENTER_COVERAGE_WORDS = [dict(word, value={0x520: 0x47535306, 0x528: 6, 0x52c: 1023}.get(
    word['address'], word['value'])) for word in SAMPLE_PIXEL_MASK_WORDS]
SAMPLE_JOINT_GEOMETRY_PROFILE = PROFILE + '-sample-joint-geometry-stage'
SAMPLE_JOINT_GEOMETRY_STAGE = SAMPLE_STAGE + '-joint-geometry'
SAMPLE_JOINT_GEOMETRY_WORDS = [dict(word, value=0x1bfe7ff if word['address'] == 0x368 else word['value'])
                               for word in SAMPLE_CENTER_COVERAGE_WORDS]
SAMPLE_JOINT_DITHER_PROFILE = PROFILE + '-sample-joint-dither-stage'
SAMPLE_JOINT_DITHER_STAGE = SAMPLE_STAGE + '-joint-dither'
SAMPLE_JOINT_DITHER_WORDS = [dict(word, value={0x520: 0x47535307, 0x528: 7, 0x52c: 2047}.get(
    word['address'], word['value'])) for word in SAMPLE_JOINT_GEOMETRY_WORDS]
SAMPLE_JOINT_BUFFER_PROFILE = PROFILE + '-sample-joint-fragment-buffers-stage'
SAMPLE_JOINT_BUFFER_STAGE = SAMPLE_STAGE + '-joint-fragment-buffers'
SAMPLE_JOINT_BUFFER_WORDS = [dict(word, value=31 if word['address'] == 0x4f8 else word['value'])
                             for word in SAMPLE_JOINT_DITHER_WORDS]
SAMPLE_JOINT_RESOURCE_PROFILE = PROFILE + '-sample-joint-resource-bounds-stage'
SAMPLE_JOINT_RESOURCE_STAGE = SAMPLE_STAGE + '-joint-resource-bounds'
SAMPLE_JOINT_RESOURCE_WORDS = [dict(word, value={0x368: 0xfbfe7ff, 0x3ac: 255, 0x4f8: 127}.get(
    word['address'], word['value'])) for word in SAMPLE_JOINT_BUFFER_WORDS]
IMAGE_FLOAT_PROFILE = PROFILE + '-image-float-stage'
IMAGE_FLOAT_STAGE = 'geometry-compute-sample-image-float'
IMAGE_FLOAT_WORDS = [dict(word, value=0x3fffff if word['address'] == 0x368 else word['value'])
                     for word in SAMPLE_WORDS]
TESSELLATION_UNIFORM_PROFILE = PROFILE + '-tessellation-uniform-stage'
TESSELLATION_UNIFORM_STAGE = IMAGE_FLOAT_STAGE + '-tessellation-uniform'
SAMPLE_FACTORY_CONTRACTS = {
    SAMPLE_PROFILE: (SAMPLE_STAGE, SAMPLE_WORDS),
    SAMPLE_COVERAGE_PROFILE: (SAMPLE_COVERAGE_STAGE, SAMPLE_COVERAGE_WORDS),
    IMAGE_FLOAT_PROFILE: (IMAGE_FLOAT_STAGE, IMAGE_FLOAT_WORDS),
}
NATIVE_SAMPLE_FACTORY_CONTRACTS = {
    **SAMPLE_FACTORY_CONTRACTS,
    SAMPLE_INTERPOLATION_PROFILE: (SAMPLE_INTERPOLATION_STAGE, SAMPLE_INTERPOLATION_WORDS),
    SAMPLE_RASTER_MASK_PROFILE: (SAMPLE_RASTER_MASK_STAGE, SAMPLE_RASTER_MASK_WORDS),
    SAMPLE_PIXEL_MASK_PROFILE: (SAMPLE_PIXEL_MASK_STAGE, SAMPLE_PIXEL_MASK_WORDS),
    SAMPLE_CENTER_COVERAGE_PROFILE: (SAMPLE_CENTER_COVERAGE_STAGE, SAMPLE_CENTER_COVERAGE_WORDS),
}
FULL_COMPUTE_CONTRACTS = {
    PROFILE: (FULL_STAGE, FULL_WORDS),
    SAMPLE_PROFILE: (SAMPLE_STAGE, SAMPLE_WORDS),
    IMAGE_FLOAT_PROFILE: (IMAGE_FLOAT_STAGE, IMAGE_FLOAT_WORDS),
}
