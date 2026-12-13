#include "../app/edge_correlate.h"
#include "../app/payload.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>

#define N LORA_PAYLOAD_SAMPLES
static uint32_t rng = 1;
static unsigned random_u32(void) {
    rng ^= rng << 13;
    rng ^= rng >> 17;
    rng ^= rng << 5;
    return rng;
}
static float samples[N], scores[N];
static int32_t prefix[N + 1];
static void check(unsigned edge_count, unsigned template_edges) {
    unsigned template_count = 1 + random_u32() % 32;
    int level = 1;
    for(unsigned i = 0; i < N; ++i) {
        if(i && edge_count && random_u32() % N < edge_count) level = -level;
        samples[i] = scores[i] = level;
    }
    level = 1;
    prefix[0] = 0;
    for(unsigned i = 0; i < N; ++i) {
        if(i && template_edges && random_u32() % N < template_edges) level = -level;
        prefix[i + 1] = prefix[i] + level * (int)template_count;
    }
    unsigned actual_edges = 0;
    for(unsigned i = 1; i < N; ++i)
        actual_edges += scores[i] != scores[i - 1];
    bool ok = lora_edge_correlate(samples, prefix, template_count);
    assert(ok == (actual_edges <= 64));
    if(!ok) return;
    for(unsigned x = 0; x < N; ++x) {
        int32_t expected = 0;
        for(unsigned i = 0; i < N; ++i)
            expected += (int)scores[i] * (prefix[((i + x) & (N - 1)) + 1] -
                                          prefix[(i + x) & (N - 1)]);
        assert((int32_t)samples[x] == expected / (int)template_count);
    }
}
int main(void) {
    for(unsigned i = 0; i < 64; ++i) check(0, i);
    for(unsigned i = 0; i < 128; ++i) check(20 + i % 40, 2 + i % 50);
    for(unsigned i = 0; i < 64; ++i) check(70 + i, 4);
    assert(!lora_edge_correlate(NULL, prefix, 1));
    assert(!lora_edge_correlate(samples, prefix, 0));
    puts("PASS exact sparse edge correlation across constant, noisy and overflow traces");
}
