/* ZoomBlaster test simulator: a 6502 processor (documented instructions only).
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "cpu6502.h"
#include <stdio.h>
#include <stdlib.h>

enum { FLAG_C = 1, FLAG_Z = 2, FLAG_I = 4, FLAG_D = 8, FLAG_B = 16, FLAG_U = 32, FLAG_V = 64, FLAG_N = 128 };

static const uint8_t base_cycles[256] = {
    7,6,0,0,0,3,5,0,3,2,2,0,0,4,6,0, 2,5,0,0,0,4,6,0,2,4,0,0,0,4,7,0,
    6,6,0,0,3,3,5,0,4,2,2,0,4,4,6,0, 2,5,0,0,0,4,6,0,2,4,0,0,0,4,7,0,
    6,6,0,0,0,3,5,0,3,2,2,0,3,4,6,0, 2,5,0,0,0,4,6,0,2,4,0,0,0,4,7,0,
    6,6,0,0,0,3,5,0,4,2,2,0,5,4,6,0, 2,5,0,0,0,4,6,0,2,4,0,0,0,4,7,0,
    0,6,0,0,3,3,3,0,2,0,2,0,4,4,4,0, 2,6,0,0,4,4,4,0,2,5,2,0,0,5,0,0,
    2,6,2,0,3,3,3,0,2,2,2,0,4,4,4,0, 2,5,0,0,4,4,4,0,2,4,2,0,4,4,4,0,
    2,6,0,0,3,3,5,0,2,2,2,0,4,4,6,0, 2,5,0,0,0,4,6,0,2,4,0,0,0,4,7,0,
    2,6,0,0,3,3,5,0,2,2,2,0,4,4,6,0, 2,5,0,0,0,4,6,0,2,4,0,0,0,4,7,0
};

static uint8_t rd(cpu6502 *c, uint16_t a) { return c->read(c->owner, a); }
static void wr(cpu6502 *c, uint16_t a, uint8_t v) { c->write(c->owner, a, v); }
static uint16_t rd16(cpu6502 *c, uint16_t a) { return (uint16_t)(rd(c, a) | rd(c, (uint16_t)(a + 1)) << 8); }
static uint8_t fetch(cpu6502 *c) { return rd(c, c->program_counter++); }
static uint16_t fetch16(cpu6502 *c) { uint16_t lo = fetch(c); return (uint16_t)(lo | fetch(c) << 8); }
static void push(cpu6502 *c, uint8_t v) { wr(c, (uint16_t)(0x100 | c->stack_pointer--), v); }
static uint8_t pull(cpu6502 *c) { return rd(c, (uint16_t)(0x100 | ++c->stack_pointer)); }
static void flag(cpu6502 *c, int f, int on) { if (on) c->status |= (uint8_t)f; else c->status &= (uint8_t)~f; }
static uint8_t nz(cpu6502 *c, uint8_t v) { flag(c, FLAG_Z, v == 0); flag(c, FLAG_N, v & 0x80); return v; }

void cpu6502_reset(cpu6502 *c)
{
    c->stack_pointer = 0xfd;
    c->status = FLAG_I | FLAG_U;
    c->program_counter = rd16(c, 0xfffc);
}

static void interrupt(cpu6502 *c, uint16_t vector, int from_brk)
{
    push(c, (uint8_t)(c->program_counter >> 8));
    push(c, (uint8_t)c->program_counter);
    push(c, (uint8_t)((c->status | FLAG_U | (from_brk ? FLAG_B : 0)) & (from_brk ? 0xff : ~FLAG_B)));
    flag(c, FLAG_I, 1);
    c->program_counter = rd16(c, vector);
}

void cpu6502_irq(cpu6502 *c)
{
    if (c->status & FLAG_I) return;
    interrupt(c, 0xfffe, 0);
    c->cycles += 7;
}

void cpu6502_set_overflow(cpu6502 *c) { flag(c, FLAG_V, 1); }

static void adc(cpu6502 *c, uint8_t v)
{
    unsigned carry = c->status & FLAG_C, sum = c->a + v + carry;
    flag(c, FLAG_V, ~(c->a ^ v) & (c->a ^ sum) & 0x80);
    if (c->status & FLAG_D) {
        unsigned low = (c->a & 15) + (v & 15) + carry, high = (c->a >> 4) + (v >> 4);
        if (low > 9) { low += 6; high++; }
        if (high > 9) high += 6;
        flag(c, FLAG_C, high > 15);
        c->a = nz(c, (uint8_t)(high << 4 | (low & 15)));
        return;
    }
    flag(c, FLAG_C, sum > 255);
    c->a = nz(c, (uint8_t)sum);
}

static void sbc(cpu6502 *c, uint8_t v)
{
    unsigned borrow = !(c->status & FLAG_C), diff = c->a - v - borrow;
    flag(c, FLAG_V, (c->a ^ v) & (c->a ^ diff) & 0x80);
    if (c->status & FLAG_D) {
        int low = (c->a & 15) - (v & 15) - (int)borrow, high = (c->a >> 4) - (v >> 4);
        if (low < 0) { low += 10; high--; }
        if (high < 0) high += 10;
        flag(c, FLAG_C, diff < 256);
        c->a = nz(c, (uint8_t)(high << 4 | (low & 15)));
        return;
    }
    flag(c, FLAG_C, diff < 256);
    c->a = nz(c, (uint8_t)diff);
}

static void compare(cpu6502 *c, uint8_t reg, uint8_t v) { flag(c, FLAG_C, reg >= v); nz(c, (uint8_t)(reg - v)); }

static uint8_t shift(cpu6502 *c, int kind, uint8_t v)
{
    int carry = c->status & FLAG_C;
    switch (kind) {
    case 0: flag(c, FLAG_C, v & 0x80); v = (uint8_t)(v << 1); break;
    case 1: flag(c, FLAG_C, v & 0x80); v = (uint8_t)(v << 1 | carry); break;
    case 2: flag(c, FLAG_C, v & 1); v >>= 1; break;
    default: flag(c, FLAG_C, v & 1); v = (uint8_t)(v >> 1 | carry << 7); break;
    }
    return nz(c, v);
}

static int branch(cpu6502 *c, int taken)
{
    int8_t offset = (int8_t)fetch(c);
    uint16_t old = c->program_counter;
    if (!taken) return 0;
    c->program_counter = (uint16_t)(old + offset);
    return ((old ^ c->program_counter) & 0xff00) ? 2 : 1;
}

int cpu6502_step(cpu6502 *c)
{
    uint8_t op = fetch(c);
    int extra = 0, t = base_cycles[op];
    uint16_t ea = 0, base;
    uint8_t v;

    if (c->rockwell && (op & 7) == 7) {                 /* single bits of the zero page */
        uint8_t where = fetch(c), bit = (uint8_t)(1 << (op >> 4 & 7));
        v = !(op & 8) && c->read_latch ? c->read_latch(c->owner, where) : rd(c, where);
        if (!(op & 8)) { wr(c, where, op & 0x80 ? (uint8_t)(v | bit) : (uint8_t)(v & ~bit)); t = 5; }
        else { int set = (v & bit) != 0; t = 5 + branch(c, (op & 0x80) ? set : !set); }
        c->cycles += (unsigned)t;
        return t;
    }
    if (!t) {
        fprintf(stderr, "simulated 6502: undocumented opcode %02x at %04x\n", op, (unsigned)(c->program_counter - 1));
        exit(99);
    }
    /* Work out the operand address for the regular addressing modes. */
    if ((op & 0x1f) != 0x10 && (op & 0x0f) != 0x08 && op != 0x20 && op != 0x00 && op != 0x40 && op != 0x60 && op != 0x6c) {
        int use_y_index = (op == 0x96 || op == 0xb6 || op == 0xbe);
        switch (op & 0x1f) {
        case 0x01: v = (uint8_t)(fetch(c) + c->x); ea = (uint16_t)(rd(c, v) | rd(c, (uint8_t)(v + 1)) << 8); break;
        case 0x11: v = fetch(c); base = (uint16_t)(rd(c, v) | rd(c, (uint8_t)(v + 1)) << 8); ea = (uint16_t)(base + c->y);
                   if (op != 0x91 && ((base ^ ea) & 0xff00)) extra = 1;
                   break;
        case 0x04: case 0x05: case 0x06: ea = fetch(c); break;
        case 0x14: case 0x15: case 0x16: ea = (uint8_t)(fetch(c) + (use_y_index ? c->y : c->x)); break;
        case 0x0c: case 0x0d: case 0x0e: ea = fetch16(c); break;
        case 0x1c: case 0x1d: case 0x1e: base = fetch16(c); ea = (uint16_t)(base + (use_y_index ? c->y : c->x));
                   if (t == 4 && ((base ^ ea) & 0xff00)) extra = 1;
                   break;
        case 0x19: base = fetch16(c); ea = (uint16_t)(base + c->y);
                   if (op != 0x99 && ((base ^ ea) & 0xff00)) extra = 1;
                   break;
        case 0x00: case 0x02: case 0x09: ea = c->program_counter++; break;   /* immediate */
        default: break;                                                      /* implied / accumulator */
        }
    }
    switch (op) {
    case 0x00: c->program_counter++; interrupt(c, 0xfffe, 1); break;
    case 0x20: ea = fetch16(c); base = (uint16_t)(c->program_counter - 1); push(c, (uint8_t)(base >> 8)); push(c, (uint8_t)base); c->program_counter = ea; break;
    case 0x40: c->status = (uint8_t)((pull(c) & ~FLAG_B) | FLAG_U); ea = pull(c); ea |= (uint16_t)(pull(c) << 8); c->program_counter = ea; break;
    case 0x60: ea = pull(c); ea |= (uint16_t)(pull(c) << 8); c->program_counter = (uint16_t)(ea + 1); break;
    case 0x4c: c->program_counter = ea; break;
    case 0x6c: ea = fetch16(c); c->program_counter = (uint16_t)(rd(c, ea) | rd(c, (uint16_t)((ea & 0xff00) | ((ea + 1) & 0xff))) << 8); break;
    case 0x10: extra = branch(c, !(c->status & FLAG_N)); break;
    case 0x30: extra = branch(c, c->status & FLAG_N); break;
    case 0x50: extra = branch(c, !(c->status & FLAG_V)); break;
    case 0x70: extra = branch(c, c->status & FLAG_V); break;
    case 0x90: extra = branch(c, !(c->status & FLAG_C)); break;
    case 0xb0: extra = branch(c, c->status & FLAG_C); break;
    case 0xd0: extra = branch(c, !(c->status & FLAG_Z)); break;
    case 0xf0: extra = branch(c, c->status & FLAG_Z); break;
    case 0x08: push(c, c->status | FLAG_B | FLAG_U); break;
    case 0x28: c->status = (uint8_t)((pull(c) & ~FLAG_B) | FLAG_U); break;
    case 0x48: push(c, c->a); break;
    case 0x68: c->a = nz(c, pull(c)); break;
    case 0x18: flag(c, FLAG_C, 0); break;
    case 0x38: flag(c, FLAG_C, 1); break;
    case 0x58: flag(c, FLAG_I, 0); break;
    case 0x78: flag(c, FLAG_I, 1); break;
    case 0xb8: flag(c, FLAG_V, 0); break;
    case 0xd8: flag(c, FLAG_D, 0); break;
    case 0xf8: flag(c, FLAG_D, 1); break;
    case 0x88: c->y = nz(c, (uint8_t)(c->y - 1)); break;
    case 0xc8: c->y = nz(c, (uint8_t)(c->y + 1)); break;
    case 0xca: c->x = nz(c, (uint8_t)(c->x - 1)); break;
    case 0xe8: c->x = nz(c, (uint8_t)(c->x + 1)); break;
    case 0x8a: c->a = nz(c, c->x); break;
    case 0x98: c->a = nz(c, c->y); break;
    case 0xa8: c->y = nz(c, c->a); break;
    case 0xaa: c->x = nz(c, c->a); break;
    case 0xba: c->x = nz(c, c->stack_pointer); break;
    case 0x9a: c->stack_pointer = c->x; break;
    case 0xea: break;
    case 0x0a: case 0x2a: case 0x4a: case 0x6a: { static const int kind[4] = {0, 1, 2, 3}; c->a = shift(c, kind[op >> 5], c->a); break; }
    case 0x24: case 0x2c: v = rd(c, ea); flag(c, FLAG_Z, !(c->a & v)); flag(c, FLAG_N, v & 0x80); flag(c, FLAG_V, v & 0x40); break;
    case 0x84: case 0x94: case 0x8c: wr(c, ea, c->y); break;
    case 0x86: case 0x96: case 0x8e: wr(c, ea, c->x); break;
    case 0xa0: case 0xa4: case 0xb4: case 0xac: case 0xbc: c->y = nz(c, rd(c, ea)); break;
    case 0xa2: case 0xa6: case 0xb6: case 0xae: case 0xbe: c->x = nz(c, rd(c, ea)); break;
    case 0xc0: case 0xc4: case 0xcc: compare(c, c->y, rd(c, ea)); break;
    case 0xe0: case 0xe4: case 0xec: compare(c, c->x, rd(c, ea)); break;
    default:
        if ((op & 3) == 1) {
            switch (op >> 5) {
            case 0: c->a = nz(c, c->a | rd(c, ea)); break;
            case 1: c->a = nz(c, c->a & rd(c, ea)); break;
            case 2: c->a = nz(c, c->a ^ rd(c, ea)); break;
            case 3: adc(c, rd(c, ea)); break;
            case 4: wr(c, ea, c->a); break;
            case 5: c->a = nz(c, rd(c, ea)); break;
            case 6: compare(c, c->a, rd(c, ea)); break;
            default: sbc(c, rd(c, ea)); break;
            }
        } else {
            v = rd(c, ea);
            if (op >> 5 < 4) v = shift(c, op >> 5, v);
            else v = nz(c, (uint8_t)(v + (op >> 5 == 6 ? -1 : 1)));
            wr(c, ea, v);
        }
    }
    c->cycles += (unsigned)(t + extra);
    return t + extra;
}
