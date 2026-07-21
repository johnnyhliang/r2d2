/*
 * r2d2 — a small RV32IM emulator  (an astromech for your instructions)
 *
 *          Beep boop. This little droid fetches, decodes, and executes
 *          RISC-V words all day and never complains. Mostly.
 *
 * A teaching emulator: read it top to bottom to see how a RISC-V core fetches,
 * decodes, and executes instructions. One file, machine mode only, flat RAM.
 *
 * Layout of this file:
 *   1. CPU + memory state
 *   2. Memory access helpers (little-endian, bounds-checked)
 *   3. Instruction field / immediate decoders
 *   4. The execute step (one big switch mirroring the RISC-V spec)
 *   5. The ecall syscall interface
 *   6. Binary loader + main()
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>

/* ------------------------------------------------------------------ *
 * 1. State
 * ------------------------------------------------------------------ */

#define MEM_SIZE   (1u << 20)   /* 1 MiB of flat RAM */
#define BASE_ADDR  0x0          /* binaries load here; pc starts here      */

typedef struct {
    uint32_t regs[32];   /* x0..x31; x0 is hardwired zero (enforced below) */
    uint32_t pc;
    uint8_t *mem;        /* MEM_SIZE bytes                                 */
    int      halted;
    int      exit_code;
    int      trace;      /* if set, print each instruction as it executes  */
} cpu_t;

/* ------------------------------------------------------------------ *
 * 2. Memory helpers  (RISC-V is little-endian)
 * ------------------------------------------------------------------ */

static void fault(cpu_t *c, const char *msg, uint32_t addr) {
    fprintf(stderr, "*bzzt* astromech malfunction: %s at 0x%08x (pc=0x%08x)\n",
            msg, addr, c->pc);
    c->halted = 1;
    c->exit_code = 1;
}

static uint32_t mem_read32(cpu_t *c, uint32_t a) {
    if (a + 4 > MEM_SIZE) { fault(c, "load out of bounds", a); return 0; }
    return (uint32_t)c->mem[a]
         | (uint32_t)c->mem[a + 1] << 8
         | (uint32_t)c->mem[a + 2] << 16
         | (uint32_t)c->mem[a + 3] << 24;
}
static uint16_t mem_read16(cpu_t *c, uint32_t a) {
    if (a + 2 > MEM_SIZE) { fault(c, "load out of bounds", a); return 0; }
    return (uint16_t)(c->mem[a] | c->mem[a + 1] << 8);
}
static uint8_t mem_read8(cpu_t *c, uint32_t a) {
    if (a >= MEM_SIZE) { fault(c, "load out of bounds", a); return 0; }
    return c->mem[a];
}
static void mem_write32(cpu_t *c, uint32_t a, uint32_t v) {
    if (a + 4 > MEM_SIZE) { fault(c, "store out of bounds", a); return; }
    c->mem[a]     = v & 0xff;
    c->mem[a + 1] = (v >> 8) & 0xff;
    c->mem[a + 2] = (v >> 16) & 0xff;
    c->mem[a + 3] = (v >> 24) & 0xff;
}
static void mem_write16(cpu_t *c, uint32_t a, uint16_t v) {
    if (a + 2 > MEM_SIZE) { fault(c, "store out of bounds", a); return; }
    c->mem[a]     = v & 0xff;
    c->mem[a + 1] = (v >> 8) & 0xff;
}
static void mem_write8(cpu_t *c, uint32_t a, uint8_t v) {
    if (a >= MEM_SIZE) { fault(c, "store out of bounds", a); return; }
    c->mem[a] = v;
}

/* ------------------------------------------------------------------ *
 * 3. Decode helpers
 *
 * A 32-bit instruction is sliced into fixed fields. Which fields are valid
 * depends on the instruction *format*; the opcode (bits 6:0) tells us which.
 * ------------------------------------------------------------------ */

#define OPCODE(i)  ((i) & 0x7f)
#define RD(i)      (((i) >> 7)  & 0x1f)
#define FUNCT3(i)  (((i) >> 12) & 0x07)
#define RS1(i)     (((i) >> 15) & 0x1f)
#define RS2(i)     (((i) >> 20) & 0x1f)
#define FUNCT7(i)  (((i) >> 25) & 0x7f)

/* Sign-extend the low `bits` bits of v to 32 bits. */
static int32_t sext(uint32_t v, int bits) {
    uint32_t m = 1u << (bits - 1);
    return (int32_t)((v ^ m) - m);
}

/* Immediates: each format reassembles the immediate from different bit ranges.
 * These follow the tables in the RISC-V spec (Vol I, "Immediate Encoding"). */
static int32_t imm_i(uint32_t i) { return sext(i >> 20, 12); }
static int32_t imm_s(uint32_t i) {
    return sext(((i >> 25) << 5) | ((i >> 7) & 0x1f), 12);
}
static int32_t imm_b(uint32_t i) {
    uint32_t v = ((i >> 31) & 1) << 12
               | ((i >> 7)  & 1) << 11
               | ((i >> 25) & 0x3f) << 5
               | ((i >> 8)  & 0xf)  << 1;
    return sext(v, 13);
}
static int32_t imm_u(uint32_t i) { return (int32_t)(i & 0xfffff000u); }
static int32_t imm_j(uint32_t i) {
    uint32_t v = ((i >> 31) & 1) << 20
               | ((i >> 12) & 0xff) << 12
               | ((i >> 20) & 1) << 11
               | ((i >> 21) & 0x3ff) << 1;
    return sext(v, 21);
}

/* Write a register, honoring the x0-is-zero rule. */
static void set_reg(cpu_t *c, uint32_t rd, uint32_t v) {
    if (rd != 0) c->regs[rd] = v;
}

/* ------------------------------------------------------------------ *
 * 5. ecall — the tiny syscall interface (declared before use in step)
 * ------------------------------------------------------------------ */
static void do_ecall(cpu_t *c) {
    uint32_t num = c->regs[17];               /* a7 */
    uint32_t a0 = c->regs[10], a1 = c->regs[11], a2 = c->regs[12];
    switch (num) {
    case 64: { /* write(fd, buf, len) */
        for (uint32_t k = 0; k < a2; k++)
            putchar(mem_read8(c, a1 + k));
        set_reg(c, 10, a2);                   /* return bytes written */
        break;
    }
    case 93: /* exit(code) */
        c->halted = 1;
        c->exit_code = (int)a0;
        break;
    default:
        fprintf(stderr, "unknown ecall %u (pc=0x%08x)\n", num, c->pc);
        c->halted = 1;
        c->exit_code = 1;
    }
}

/* ------------------------------------------------------------------ *
 * 4. Execute one instruction
 * ------------------------------------------------------------------ */
static void step(cpu_t *c) {
    uint32_t inst = mem_read32(c, c->pc);
    if (c->halted) return;

    uint32_t next = c->pc + 4;    /* default: fall through to the next word */
    uint32_t op = OPCODE(inst), rd = RD(inst), f3 = FUNCT3(inst);
    uint32_t rs1 = c->regs[RS1(inst)], rs2 = c->regs[RS2(inst)];

    if (c->trace)
        fprintf(stderr, "pc=%08x  inst=%08x  op=%02x\n", c->pc, inst, op);

    switch (op) {
    case 0x37: /* LUI   */ set_reg(c, rd, (uint32_t)imm_u(inst)); break;
    case 0x17: /* AUIPC */ set_reg(c, rd, c->pc + (uint32_t)imm_u(inst)); break;

    case 0x6f: /* JAL */
        set_reg(c, rd, next);
        next = c->pc + (uint32_t)imm_j(inst);
        break;
    case 0x67: /* JALR */
        set_reg(c, rd, next);
        next = (rs1 + (uint32_t)imm_i(inst)) & ~1u;
        break;

    case 0x63: { /* BRANCH */
        int32_t off = imm_b(inst);
        int take = 0;
        switch (f3) {
        case 0x0: take = (rs1 == rs2); break;                       /* beq  */
        case 0x1: take = (rs1 != rs2); break;                       /* bne  */
        case 0x4: take = ((int32_t)rs1 <  (int32_t)rs2); break;     /* blt  */
        case 0x5: take = ((int32_t)rs1 >= (int32_t)rs2); break;     /* bge  */
        case 0x6: take = (rs1 <  rs2); break;                       /* bltu */
        case 0x7: take = (rs1 >= rs2); break;                       /* bgeu */
        default: fault(c, "bad branch funct3", c->pc); return;
        }
        if (take) next = c->pc + (uint32_t)off;
        break;
    }

    case 0x03: { /* LOAD */
        uint32_t a = rs1 + (uint32_t)imm_i(inst);
        switch (f3) {
        case 0x0: set_reg(c, rd, (uint32_t)sext(mem_read8(c, a), 8)); break;  /* lb  */
        case 0x1: set_reg(c, rd, (uint32_t)sext(mem_read16(c, a), 16)); break;/* lh  */
        case 0x2: set_reg(c, rd, mem_read32(c, a)); break;                    /* lw  */
        case 0x4: set_reg(c, rd, mem_read8(c, a)); break;                     /* lbu */
        case 0x5: set_reg(c, rd, mem_read16(c, a)); break;                    /* lhu */
        default: fault(c, "bad load funct3", c->pc); return;
        }
        break;
    }

    case 0x23: { /* STORE */
        uint32_t a = rs1 + (uint32_t)imm_s(inst);
        switch (f3) {
        case 0x0: mem_write8(c, a, rs2 & 0xff); break;    /* sb */
        case 0x1: mem_write16(c, a, rs2 & 0xffff); break; /* sh */
        case 0x2: mem_write32(c, a, rs2); break;          /* sw */
        default: fault(c, "bad store funct3", c->pc); return;
        }
        break;
    }

    case 0x13: { /* OP-IMM: reg = rs1 op imm */
        int32_t imm = imm_i(inst);
        uint32_t sh = (inst >> 20) & 0x1f;       /* shift amount for slli/srli/srai */
        switch (f3) {
        case 0x0: set_reg(c, rd, rs1 + (uint32_t)imm); break;                 /* addi  */
        case 0x2: set_reg(c, rd, (int32_t)rs1 < imm); break;                  /* slti  */
        case 0x3: set_reg(c, rd, rs1 < (uint32_t)imm); break;                 /* sltiu */
        case 0x4: set_reg(c, rd, rs1 ^ (uint32_t)imm); break;                 /* xori  */
        case 0x6: set_reg(c, rd, rs1 | (uint32_t)imm); break;                 /* ori   */
        case 0x7: set_reg(c, rd, rs1 & (uint32_t)imm); break;                 /* andi  */
        case 0x1: set_reg(c, rd, rs1 << sh); break;                           /* slli  */
        case 0x5:
            if (FUNCT7(inst) == 0x20) set_reg(c, rd, (uint32_t)((int32_t)rs1 >> sh)); /* srai */
            else                      set_reg(c, rd, rs1 >> sh);                      /* srli */
            break;
        }
        break;
    }

    case 0x33: { /* OP: reg = rs1 op rs2 (R-type: base + M extension) */
        uint32_t f7 = FUNCT7(inst);
        if (f7 == 0x01) {
            /* M extension */
            switch (f3) {
            case 0x0: set_reg(c, rd, (uint32_t)((int32_t)rs1 * (int32_t)rs2)); break;   /* mul */
            case 0x1: set_reg(c, rd, (uint32_t)(((int64_t)(int32_t)rs1 * (int64_t)(int32_t)rs2) >> 32)); break; /* mulh */
            case 0x2: set_reg(c, rd, (uint32_t)(((int64_t)(int32_t)rs1 * (uint64_t)rs2) >> 32)); break;         /* mulhsu */
            case 0x3: set_reg(c, rd, (uint32_t)(((uint64_t)rs1 * (uint64_t)rs2) >> 32)); break;                 /* mulhu */
            case 0x4: /* div */
                if (rs2 == 0) set_reg(c, rd, 0xffffffffu);
                else if (rs1 == 0x80000000u && rs2 == 0xffffffffu) set_reg(c, rd, 0x80000000u);
                else set_reg(c, rd, (uint32_t)((int32_t)rs1 / (int32_t)rs2));
                break;
            case 0x5: /* divu */
                set_reg(c, rd, rs2 == 0 ? 0xffffffffu : rs1 / rs2);
                break;
            case 0x6: /* rem */
                if (rs2 == 0) set_reg(c, rd, rs1);
                else if (rs1 == 0x80000000u && rs2 == 0xffffffffu) set_reg(c, rd, 0);
                else set_reg(c, rd, (uint32_t)((int32_t)rs1 % (int32_t)rs2));
                break;
            case 0x7: /* remu */
                set_reg(c, rd, rs2 == 0 ? rs1 : rs1 % rs2);
                break;
            }
        } else {
            uint32_t sh = rs2 & 0x1f;
            switch (f3) {
            case 0x0: set_reg(c, rd, f7 == 0x20 ? rs1 - rs2 : rs1 + rs2); break; /* add/sub */
            case 0x1: set_reg(c, rd, rs1 << sh); break;                          /* sll  */
            case 0x2: set_reg(c, rd, (int32_t)rs1 < (int32_t)rs2); break;        /* slt  */
            case 0x3: set_reg(c, rd, rs1 < rs2); break;                          /* sltu */
            case 0x4: set_reg(c, rd, rs1 ^ rs2); break;                          /* xor  */
            case 0x5: set_reg(c, rd, f7 == 0x20 ? (uint32_t)((int32_t)rs1 >> sh)
                                                : rs1 >> sh); break;             /* sra/srl */
            case 0x6: set_reg(c, rd, rs1 | rs2); break;                          /* or   */
            case 0x7: set_reg(c, rd, rs1 & rs2); break;                          /* and  */
            }
        }
        break;
    }

    case 0x73: /* SYSTEM — only ecall supported */
        do_ecall(c);
        break;

    default:
        fprintf(stderr, "*bzzt* that's not a word I know: opcode 0x%02x "
                "(inst=%08x, pc=%08x)\n", op, inst, c->pc);
        c->halted = 1;
        c->exit_code = 1;
        return;
    }

    c->regs[0] = 0;   /* x0 is always zero */
    c->pc = next;
}

/* ------------------------------------------------------------------ *
 * 6. Loader + main
 * ------------------------------------------------------------------ */
/* Astromech boot banner — printed to stderr so guest stdout stays clean. */
static void banner(void) {
    fputs(
        "        .-\"\"\"\"-.\n"
        "       /  .--.  \\      r2d2 :: RV32IM astromech\n"
        "      |  |    |  |     ---------------------------\n"
        "      |  | () |  |     unit online. beep boop.\n"
        "       \\  '--'  /      thrusters (M-extension) nominal.\n"
        "        '-....-'       awaiting instruction stream...\n"
        "         |__|\n"
        "        /____\\\n\n", stderr);
}

static long load_binary(cpu_t *c, const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) { perror("open"); return -1; }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n < 0 || (uint32_t)(BASE_ADDR + n) > MEM_SIZE) {
        fprintf(stderr, "binary too large\n"); fclose(f); return -1;
    }
    if (fread(c->mem + BASE_ADDR, 1, (size_t)n, f) != (size_t)n) {
        perror("read"); fclose(f); return -1;
    }
    fclose(f);
    return n;
}

int main(int argc, char **argv) {
    int trace = 0, quiet = 0, argi = 1;
    for (; argi < argc && argv[argi][0] == '-'; argi++) {
        if      (strcmp(argv[argi], "-t") == 0) trace = 1;   /* trace each inst */
        else if (strcmp(argv[argi], "-q") == 0) quiet = 1;   /* hush the droid  */
        else { fprintf(stderr, "unknown flag %s\n", argv[argi]); return 2; }
    }
    if (argi >= argc) {
        fprintf(stderr, "usage: %s [-t] [-q] program.bin\n", argv[0]);
        return 2;
    }

    if (!quiet) banner();

    cpu_t cpu;
    memset(&cpu, 0, sizeof cpu);
    cpu.mem = calloc(MEM_SIZE, 1);
    if (!cpu.mem) { perror("calloc"); return 1; }
    cpu.pc = BASE_ADDR;
    cpu.trace = trace;
    /* Give sp a sane starting value (top of RAM), as a real loader would. */
    cpu.regs[2] = MEM_SIZE - 4;

    if (load_binary(&cpu, argv[argi]) < 0) { free(cpu.mem); return 1; }

    long budget = 10 * 1000 * 1000;   /* guard against runaway loops */
    while (!cpu.halted && budget-- > 0)
        step(&cpu);

    if (!cpu.halted)
        fprintf(stderr, "\n*whirr* instruction budget exhausted — powering down.\n");
    else if (!quiet)
        fprintf(stderr, "\nr2d2 powering down (exit %d). beep boop.\n", cpu.exit_code);

    free(cpu.mem);
    return cpu.exit_code;
}
