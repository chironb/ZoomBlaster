/* ZoomBlaster test simulator: a 6502 processor.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ZB_CPU6502_H
#define ZB_CPU6502_H
#include <stdint.h>

typedef struct cpu6502 {
    uint8_t a, x, y, stack_pointer, status;
    uint16_t program_counter;
    uint64_t cycles;
    int rockwell;                        /* also rmb, smb, bbr and bbs, as on the MSD's 6511Q */
    uint8_t (*read_latch)(void *owner, uint16_t address);  /* what rmb and smb change: a port's own setting, not its wires */
    void *owner;
    uint8_t (*read)(void *owner, uint16_t address);
    void (*write)(void *owner, uint16_t address, uint8_t value);
} cpu6502;

void cpu6502_reset(cpu6502 *cpu);
void cpu6502_irq(cpu6502 *cpu);          /* honours the interrupt-disable flag */
int cpu6502_step(cpu6502 *cpu);          /* runs one instruction, returns its cycles */
void cpu6502_set_overflow(cpu6502 *cpu); /* the 1541's "byte ready" signal */
#endif
