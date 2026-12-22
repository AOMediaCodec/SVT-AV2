#pragma once
#include <stdint.h>
typedef struct SvtCompute SvtCompute;

enum { SVT_BATCH_BYTES = 1024 * 1024 };

typedef struct {
    uint32_t src, ref, ss, rs, raw, w, h, nx, ny, sad, x, y;
} Search;

_Static_assert(sizeof(Search) == 48, "shader ABI");

SvtCompute* svt_compute_create(void);
void        svt_compute_destroy(SvtCompute* ctx);
Search*     svt_compute_buffer(SvtCompute* ctx);
int         svt_compute_dispatch(SvtCompute* ctx, unsigned count);
