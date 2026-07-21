/*
 * Generates tests/hello.bin — a tiny RV32IM program for r2d2.
 *
 * Rather than hand-encode hex, we build instructions with small encoders (one
 * per RISC-V format). The program demonstrates the full pipeline: it uses the
 * M extension (mul) to compute a string length, prints the string with an
 * `ecall write`, then exits with `ecall exit`.
 *
 * Equivalent assembly:
 *     addi a7, x0, 64     # write syscall
 *     addi a0, x0, 1      # fd = stdout
 *     addi a1, x0, STR    # buf = address of the string (absolute; base is 0)
 *     addi t0, x0, 5
 *     addi t1, x0, 3
 *     mul  a2, t0, t1     # len = 5 * 3 = 15  <-- exercises the M extension
 *     ecall               # write(1, STR, 15)
 *     addi a7, x0, 93     # exit syscall
 *     addi a0, x0, 0      # code = 0
 *     ecall               # exit(0)
 *     STR: "Hello, RISC-V!\n"
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>

/* register numbers */
enum { x0 = 0, t0 = 5, t1 = 6, a0 = 10, a1 = 11, a2 = 12, a7 = 17 };

static uint32_t enc_i(uint32_t imm, uint32_t rs1, uint32_t f3, uint32_t rd, uint32_t op) {
    return ((imm & 0xfff) << 20) | (rs1 << 15) | (f3 << 12) | (rd << 7) | op;
}
static uint32_t enc_r(uint32_t f7, uint32_t rs2, uint32_t rs1, uint32_t f3, uint32_t rd, uint32_t op) {
    return (f7 << 25) | (rs2 << 20) | (rs1 << 15) | (f3 << 12) | (rd << 7) | op;
}

/* convenience wrappers */
#define ADDI(rd, rs1, imm)  enc_i((uint32_t)(imm), (rs1), 0x0, (rd), 0x13)
#define MUL(rd, rs1, rs2)   enc_r(0x01, (rs2), (rs1), 0x0, (rd), 0x33)
#define ECALL()             enc_i(0, 0, 0, 0, 0x73)

int main(void) {
    const char *msg = "Hello, RISC-V!\n";
    uint32_t code[] = {
        ADDI(a7, x0, 64),
        ADDI(a0, x0, 1),
        ADDI(a1, x0, 0),     /* patched below with STR address */
        ADDI(t0, x0, 5),
        ADDI(t1, x0, 3),
        MUL(a2, t0, t1),
        ECALL(),
        ADDI(a7, x0, 93),
        ADDI(a0, x0, 0),
        ECALL(),
    };
    int ninst = sizeof(code) / sizeof(code[0]);
    uint32_t str_addr = (uint32_t)(ninst * 4);
    code[2] = ADDI(a1, x0, str_addr);   /* now that we know where the string lands */

    FILE *f = fopen("tests/hello.bin", "wb");
    if (!f) { perror("open"); return 1; }
    for (int i = 0; i < ninst; i++) {          /* little-endian words */
        uint8_t b[4] = { code[i] & 0xff, (code[i] >> 8) & 0xff,
                         (code[i] >> 16) & 0xff, (code[i] >> 24) & 0xff };
        fwrite(b, 1, 4, f);
    }
    fwrite(msg, 1, strlen(msg), f);
    fclose(f);
    printf("wrote tests/hello.bin (%d instructions, string at 0x%x)\n",
           ninst, str_addr);
    return 0;
}
