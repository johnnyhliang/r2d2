# small rv32im emulator


A RISC-V core is a loop. It holds 32 general-purpose registers (`x0`–`x31`,
each 32 bits) and a program counter `pc`. Register `x0` is hardwired to zero —
writes to it are discarded. Each step: **fetch** the 32-bit word at `pc`,
**decode** it into an operation + operands, **execute** it (updating registers
and/or memory), and advance `pc` (by 4, unless a branch/jump changed it)
That's the whole machine.

## Instruction formats & immediates

RISC-V packs immediates across non-contiguous bit ranges so that the same bits
land in the same place across formats (simplifies real hardware). We decode:

- **R** — `rd, rs1, rs2` (add, sub, and, mul, div, ...) No immediate.
- **I** — 12-bit signed imm (addi, loads, jalr, ecall)
- **S** — 12-bit signed imm split across two fields (stores).
- **B** — 13-bit signed branch offset, low bit always 0 (beq, bne, ...)
- **U** — 20-bit upper immediate (lui, auipc)
- **J** — 21-bit signed jump offset, low bit always 0 (jal)

## Instruction set implemented

- **Integer/base (RV32I):** lui, auipc, jal, jalr, beq/bne/blt/bge/bltu/bgeu,
  lb/lh/lw/lbu/lhu, sb/sh/sw, addi/slti/sltiu/xori/ori/andi/slli/srli/srai,
  add/sub/sll/slt/sltu/xor/srl/sra/or/and, ecall.
- **M extension:** mul, mulh, mulhu, mulhsu, div, divu, rem, remu

## System interface (`ecall`)

We emulate a minimal syscall ABI (Linux-like register usage):
- `a7` (x17) selects the call, arguments in `a0`–`a2` (x10–x12)
- **64 = write:** `write(fd=a0, buf=a1, len=a2)` — write to host stdout
- **93 = exit:** halt the machine with code `a0`

This is enough to run a "hello world" that prints a string and exits cleanly


```
make
./r2d2 program.bin
./r2d2 -t program.bin
./r2d2 -q program.bin
make test
```