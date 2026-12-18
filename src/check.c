#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

typedef struct { int op; int field[4]; } DisasContext;

/* Standalone equivalents of QEMU bit extraction for these sub-32-bit fields. */
static uint32_t extract32(uint32_t word, int start, int len) {
    return (word >> start) & ((1u << len) - 1);
}
static int sextract32(uint32_t word, int start, int len) {
    int sign = 1 << (len - 1);
    return ((int)extract32(word, start, len) ^ sign) - sign;
}
#include "decode.inc"
#include "handlers.inc"

int main(void) {
    unsigned word, count = 0;
    DisasContext expected;
    int *v = expected.field;
    while (scanf("%x%d%d%d%d%d",&word,&expected.op,v,v+1,v+2,v+3) == 6) {
        DisasContext actual = {-1, {0}};
        bool found = decode(&actual, word);
        if (found != (expected.op >= 0) || actual.op != expected.op) {
            fprintf(stderr,"Opcode mismatch for %08x\n",word);
            return EXIT_FAILURE;
        }
        for (int i=0; i<4; i++) {
            if (actual.field[i] != v[i]) {
                fprintf(stderr,"Field %d mismatch for %08x\n",i,word);
                return EXIT_FAILURE;
            }
        }
        count++;
    }
    if (!feof(stdin) || count != 512) return EXIT_FAILURE;
    printf("QEMU decodetree matches Rust for %u opcode and field probes\n",count);
    return EXIT_SUCCESS;
}
