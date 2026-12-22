#include <stdio.h>
#include "compute_sad_c.h"
#include "compute.h"

enum { COUNT = 48, PLANE = 96 * 96, SIZE_BYTES = COUNT * (sizeof(Search) + 2 * PLANE) };
_Static_assert(SIZE_BYTES <= (int)SVT_BATCH_BYTES, "test data must fit the mapped buffer");

static void prepare(Search* jobs) {
    uint8_t* bytes = (uint8_t*)jobs;
    uint32_t seed  = 17;
    for (unsigned i = 0; i < COUNT; i++) {
        unsigned src = COUNT * sizeof(Search) + 2 * i * PLANE + 1, ref = src + PLANE + 2;
        unsigned step = 1 + (i / 3) % 2, w = 16u << (i % 3);
        jobs[i] = (Search){.src = src,
                           .ref = ref,
                           .ss  = 91 * step,
                           .rs  = 93 * step,
                           .raw = 93,
                           .w   = w,
                           .h   = w / step,
                           .nx  = i < 6 ? 1 : 17,
                           .ny  = i < 6 ? 1 : 9};
        for (unsigned j = 0; j < PLANE - 4; j++) {
            seed           = 1664525u * seed + 1013904223u;
            bytes[src + j] = i < 12 ? 0 : seed >> 24;
            bytes[ref + j] = i < 6 ? 255 : i < 12 ? 0 : seed >> 16;
        }
    }
}

static int verify(Search* jobs) {
    uint8_t* bytes = (uint8_t*)jobs;
    for (unsigned i = 0; i < COUNT; i++) {
        Search   p = jobs[i];
        uint64_t sad;
        int16_t  x = 0, y = 0;
        svt_sad_loop_kernel_c(bytes + p.src, p.ss, bytes + p.ref, p.rs, p.h, p.w, &sad, &x, &y, p.raw, 0, p.nx, p.ny);
        if (p.sad != sad || p.x != (unsigned)x || p.y != (unsigned)y) {
            fprintf(stderr, "job %u got %u (%u,%u), expected %u (%d,%d)\n", i, p.sad, p.x, p.y, (unsigned)sad, x, y);
            return 1;
        }
    }
    printf("%d searches matched SVT scalar SAD and coordinates\n", COUNT);
    return 0;
}

int main(void) {
    SvtCompute* ctx = svt_compute_create();
    if (!ctx) {
        return 1;
    }
    Search* jobs = svt_compute_buffer(ctx);
    prepare(jobs);
    int result = svt_compute_dispatch(ctx, COUNT) || verify(jobs);
    svt_compute_destroy(ctx);
    return result;
}
