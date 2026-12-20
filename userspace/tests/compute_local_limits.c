/* The public wrapper publishes no partial result on a failed or invalid query. */
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stddef.h>
#include "opengpu_drm.h"

static uint64_t values[2];
static int calls, fail_call;
static uint32_t bounds_query;
static int fake_ioctl(int fd, unsigned long request, struct drm_opengpu_param *param)
{
    assert(fd == 7 && request == DRM_IOCTL_OPENGPU_GET_PARAM);
    if (bounds_query) {
        assert(param->param == bounds_query);
        assert(++calls == 1);
        if (fail_call) { errno = EINVAL; return -1; }
        param->value = values[0];
        return 0;
    }
    assert(param->param == (calls ? OPENGPU_PARAM_COMPUTE_LOCAL_AXIS : OPENGPU_PARAM_COMPUTE_LOCAL_ITEMS));
    if (++calls == fail_call) { errno = EINVAL; return -1; }
    param->value = values[calls - 1];
    return 0;
}
#define ioctl fake_ioctl
#include "local_limits_under_test.inc"

int main(void)
{
    uint32_t items = 7, axis = 9;
    values[0] = values[1] = 128;
    assert(!opengpu_compute_local_limits(7, &items, &axis) && items == 128 && axis == 128);
    calls = 0; values[0] = values[1] = 8;
    assert(!opengpu_compute_local_limits(7, &items, &axis) && items == 8 && axis == 8);
    calls = 0; values[0] = values[1] = 0;
    assert(!opengpu_compute_local_limits(7, &items, &axis) && !items && !axis);
    calls = 0; fail_call = 1; items = 7; axis = 9;
    assert(opengpu_compute_local_limits(7, &items, &axis) == -1 && errno == EINVAL && items == 7 && axis == 9);
    calls = 0; fail_call = 2;
    assert(opengpu_compute_local_limits(7, &items, &axis) == -1 && errno == EINVAL && items == 7 && axis == 9);
    fail_call = 0; calls = 0; values[0] = UINT64_C(0x100000000); values[1] = 1;
    assert(opengpu_compute_local_limits(7, &items, &axis) == -1 && errno == EPROTO && items == 7 && axis == 9);
    calls = 0; values[0] = 8; values[1] = 9;
    assert(opengpu_compute_local_limits(7, &items, &axis) == -1 && errno == EPROTO && items == 7 && axis == 9);
    calls = 0; values[0] = 8; values[1] = 0;
    assert(opengpu_compute_local_limits(7, &items, &axis) == -1 && errno == EPROTO && items == 7 && axis == 9);
    calls = 0;
    assert(opengpu_compute_local_limits(7, NULL, &axis) == -1 && errno == EINVAL && !calls);
    assert(opengpu_compute_local_limits(7, &items, NULL) == -1 && errno == EINVAL && !calls);
    assert(opengpu_compute_local_limits(7, &items, &items) == -1 && errno == EINVAL && !calls);
    const uint64_t replies[] = {0, 1, 2, UINT64_C(0x100000001)};
    for (unsigned texture = 0; texture <= 1; ++texture) {
        int (*supported)(int) = texture ? opengpu_compute_texel_fetch_bounds_supported :
                                          opengpu_compute_buffer_bounds_supported;
        bounds_query = texture ? OPENGPU_PARAM_COMPUTE_TEXEL_FETCH_BOUNDS :
                                 OPENGPU_PARAM_COMPUTE_BUFFER_BOUNDS;
        fail_call = 0;
        for (unsigned i = 0; i < sizeof(replies) / sizeof(replies[0]); ++i) {
            calls = 0; values[0] = replies[i];
            assert(supported(7) == (replies[i] == 1) && calls == 1);
        }
        calls = 0; fail_call = 1; values[0] = 1;
        assert(!supported(7) && calls == 1);
    }
    return 0;
}
