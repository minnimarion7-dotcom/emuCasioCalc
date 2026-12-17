#include "cpu.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#if defined(__GNUC__) || defined(__clang__)
#define LIKELY(x)   __builtin_expect(!!(x), 1)
#define UNLIKELY(x) __builtin_expect(!!(x), 0)
#define FORCE_INLINE static inline __attribute__((always_inline))
#else
#define LIKELY(x)   (x)
#define UNLIKELY(x) (x)
#define FORCE_INLINE static inline
#endif

#define RN  cpu->r[n]
#define RM  cpu->r[m]
#define R0  cpu->r[0]
#define T   (cpu->sr & SR_T)

FORCE_INLINE void set_t(Cpu *cpu, bool v)
{
    cpu->sr = v ? (cpu->sr | SR_T) : (cpu->sr & ~SR_T);
}

FORCE_INLINE void set_bit(Cpu *cpu, uint32_t bit, bool v)
{
    cpu->sr = v ? (cpu->sr | bit) : (cpu->sr & ~bit);
}

FORCE_INLINE uint32_t sext8(uint32_t v)  { return (uint32_t)(int32_t)(int8_t)v; }
FORCE_INLINE uint32_t sext16(uint32_t v) { return (uint32_t)(int32_t)(int16_t)v; }
FORCE_INLINE uint32_t sext12(uint32_t v) { return (uint32_t)((int32_t)(v << 20) >> 20); }

FORCE_INLINE bool bank1(uint32_t sr)
{
    return (sr & (SR_MD | SR_RB)) == (SR_MD | SR_RB);
}

void cpu_set_sr(Cpu *cpu, uint32_t sr)
{
    sr &= SR_MASK;
    if (bank1(sr) != bank1(cpu->sr)) {
        for (int i = 0; i < 8; i++) {
            uint32_t t = cpu->r[i];
            cpu->r[i] = cpu->bank[i];
            cpu->bank[i] = t;
        }
    }
    cpu->sr = sr;
    cpu->attention = true;
}

void cpu_set_irq(Cpu *cpu, int level, uint32_t code)
{
    if (level != cpu->irq_level || code != cpu->irq_code)
        cpu->attention = true;
    cpu->irq_level = level;
    cpu->irq_code = code;
}

void cpu_report(Cpu *cpu, const char *fmt, ...)
{
    char line[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    fprintf(stderr, "%s\n", line);
    while (strlen(cpu->error) + strlen(line) + 2 > sizeof cpu->error) {
        char *nl = strchr(cpu->error, '\n');
        if (!nl) {
            cpu->error[0] = '\0';
            break;
        }
        memmove(cpu->error, nl + 1, strlen(nl + 1) + 1);
    }
    if (cpu->error[0])
        strcat(cpu->error, "\n");
    strcat(cpu->error, line);
}

static void exec(Cpu *cpu, uint32_t pc);

static void take_exception(Cpu *cpu, uint32_t code, uint32_t offset, uint32_t spc)
{
    cpu->exception = true;
    if (!cpu->vbr || (cpu->sr & SR_BL)) {
        cpu_report(cpu, "cpu: exception 0x%03X at 0x%08X with no handler%s", code, spc,
                cpu->vbr ? " (SR.BL is set)" : " (VBR is 0)");
        cpu->state = CPU_ERROR;
        return;
    }
    if (cpu->trace_exceptions)
        fprintf(stderr, "cpu: exception 0x%03X at 0x%08X\n", code, spc);
    cpu->expevt = code;
    cpu->spc = spc;
    cpu->ssr = cpu->sr;
    cpu->sgr = cpu->r[15];
    cpu_set_sr(cpu, cpu->sr | SR_MD | SR_RB | SR_BL);
    cpu->pc = cpu->vbr + offset;
}

static void accept_interrupt(Cpu *cpu)
{
    cpu->intevt = cpu->irq_code;
    cpu->spc = cpu->pc;
    cpu->ssr = cpu->sr;
    cpu->sgr = cpu->r[15];
    uint32_t sr = cpu->sr | SR_MD | SR_RB | SR_BL;
    if (cpu->intmu)
        sr = (sr & ~SR_IMASK) | ((uint32_t)cpu->irq_level << 4);
    cpu_set_sr(cpu, sr);
    cpu->pc = cpu->vbr + 0x600;
    cpu->sleeping = false;
}

static void illegal(Cpu *cpu, uint16_t op, uint32_t pc)
{
    cpu_report(cpu, "cpu: illegal or unimplemented instruction 0x%04X at 0x%08X", op, pc);
    if (cpu->in_delay_slot)
        take_exception(cpu, EXC_ILLEGAL_SLOT, 0x100, pc - 2);
    else
        take_exception(cpu, EXC_ILLEGAL, 0x100, pc);
}

FORCE_INLINE void delayed_branch(Cpu *cpu, uint32_t pc, uint32_t target)
{
    if (UNLIKELY(cpu->in_delay_slot)) {
        illegal(cpu, mem_read16(cpu->mem, pc), pc);
        return;
    }
    cpu->in_delay_slot = true;
    exec(cpu, pc + 2);
    cpu->in_delay_slot = false;
    if (UNLIKELY(cpu->exception || cpu->mem->fault || cpu->state != CPU_RUNNING)) {
        cpu->op_pc = pc;
        return;
    }
    cpu->pc = target;
}

static void div1(Cpu *cpu, unsigned n, unsigned m)
{
    bool old_q = (cpu->sr & SR_Q) != 0;
    bool M = (cpu->sr & SR_M) != 0;
    bool msb = (RN >> 31) != 0;
    uint32_t before = (RN << 1) | T;
    uint32_t after;
    bool carry;
    if (old_q == M) {
        after = before - RM;
        carry = after > before;
    } else {
        after = before + RM;
        carry = after < before;
    }
    RN = after;
    bool q = M ? !(msb ^ carry) : (msb ^ carry);
    set_bit(cpu, SR_Q, q);
    set_t(cpu, q == M);
}

static void mac_l(Cpu *cpu, unsigned n, unsigned m)
{
    Memory *mem = cpu->mem;
    int64_t a = (int32_t)mem_read32(mem, RN);
    RN += 4;
    int64_t b = (int32_t)mem_read32(mem, RM);
    RM += 4;
    int64_t acc = (int64_t)(((uint64_t)cpu->mach << 32) | cpu->macl) + a * b;
    if (cpu->sr & SR_S) {
        const int64_t lim = (int64_t)1 << 47;
        if (acc < -lim) acc = -lim;
        if (acc > lim - 1) acc = lim - 1;
    }
    cpu->mach = (uint32_t)((uint64_t)acc >> 32);
    cpu->macl = (uint32_t)acc;
}

static void mac_w(Cpu *cpu, unsigned n, unsigned m)
{
    Memory *mem = cpu->mem;
    int32_t a = (int16_t)mem_read16(mem, RN);
    RN += 2;
    int32_t b = (int16_t)mem_read16(mem, RM);
    RM += 2;
    int64_t prod = (int64_t)a * b;
    if (cpu->sr & SR_S) {
        int64_t r = (int64_t)(int32_t)cpu->macl + prod;
        if (r > INT32_MAX || r < INT32_MIN) {
            cpu->macl = r > 0 ? INT32_MAX : (uint32_t)INT32_MIN;
            cpu->mach |= 1;
        } else {
            cpu->macl = (uint32_t)r;
        }
    } else {
        uint64_t acc = (((uint64_t)cpu->mach << 32) | cpu->macl) + (uint64_t)prod;
        cpu->mach = (uint32_t)(acc >> 32);
        cpu->macl = (uint32_t)acc;
    }
}

FORCE_INLINE uint32_t shad(uint32_t rn, uint32_t rm)
{
    int32_t s = (int32_t)rm;
    if (s >= 0)
        return rn << (s & 0x1F);
    if ((s & 0x1F) == 0)
        return (int32_t)rn < 0 ? 0xFFFFFFFFu : 0;
    return (uint32_t)((int32_t)rn >> ((~s & 0x1F) + 1));
}

FORCE_INLINE uint32_t shld(uint32_t rn, uint32_t rm)
{
    int32_t s = (int32_t)rm;
    if (s >= 0)
        return rn << (s & 0x1F);
    if ((s & 0x1F) == 0)
        return 0;
    return rn >> ((~s & 0x1F) + 1);
}

static uint32_t *ctrl_reg(Cpu *cpu, unsigned sel)
{
    switch (sel) {
    case 0x1: return &cpu->gbr;
    case 0x2: return &cpu->vbr;
    case 0x3: return &cpu->ssr;
    case 0x4: return &cpu->spc;
    case 0x5: return &cpu->mod;
    case 0x6: return &cpu->rs;
    case 0x7: return &cpu->re;
    }
    return sel >= 8 ? &cpu->bank[sel & 7] : NULL;
}

static uint32_t *sys_reg(Cpu *cpu, unsigned sel, bool load)
{
    switch (sel) {
    case 0x0: return &cpu->mach;
    case 0x1: return &cpu->macl;
    case 0x2: return &cpu->pr;
    case 0x3: return load ? NULL : &cpu->sgr;
    case 0x6: case 0x7: case 0x8: case 0x9: case 0xA: case 0xB: return &cpu->dsp[sel - 6];
    case 0xF: return &cpu->dbr;
    }
    return NULL;
}

static uint32_t read_ctrl(Cpu *cpu, unsigned sel)
{
    if (sel == 0)
        return cpu->sr;
    uint32_t *r = ctrl_reg(cpu, sel);
    return r ? *r : 0;
}

static bool write_ctrl(Cpu *cpu, unsigned sel, uint32_t v)
{
    if (sel == 0) {
        cpu_set_sr(cpu, v);
        return true;
    }
    uint32_t *r = ctrl_reg(cpu, sel);
    if (r)
        *r = v;
    return r != NULL;
}

FORCE_INLINE void set_rc(Cpu *cpu, uint32_t rc)
{
    cpu->sr = (cpu->sr & ~SR_RC) | ((rc & 0xFFF) << 16);
}

static uint32_t read_unaligned32(Memory *mem, uint32_t a)
{
    return ((uint32_t)mem_read8(mem, a) << 24) | ((uint32_t)mem_read8(mem, a + 1) << 16) |
           ((uint32_t)mem_read8(mem, a + 2) << 8) | mem_read8(mem, a + 3);
}

/* --- Top-level opcode handlers indexed by (op >> 8) --- */

static void op_0(Cpu *cpu, uint16_t op, uint32_t pc)
{
    Memory *mem = cpu->mem;
    unsigned n = (op >> 8) & 0xF, m = (op >> 4) & 0xF;
    uint32_t *r;
    switch (op & 0xF) {
    case 0x2:
        if (m == 0 || ctrl_reg(cpu, m)) {
            RN = read_ctrl(cpu, m);
            return;
        }
        break;
    case 0x3:
        switch (m) {
        case 0x0: cpu->pr = pc + 4; delayed_branch(cpu, pc, pc + 4 + RN); return;
        case 0x2: delayed_branch(cpu, pc, pc + 4 + RN); return;
        case 0x6: R0 = mem_read32(mem, RN); return;
        case 0x7: mem_write32(mem, RN, R0); set_t(cpu, true); return;
        case 0xC: mem_write32(mem, RN, R0); return;
        case 0x8: case 0x9: case 0xA: case 0xB: case 0xD: case 0xE: return;
        }
        break;
    case 0x4: mem_write8(mem, R0 + RN, (uint8_t)RM); return;
    case 0x5: mem_write16(mem, R0 + RN, (uint16_t)RM); return;
    case 0x6: mem_write32(mem, R0 + RN, RM); return;
    case 0x7: cpu->macl = RN * RM; return;
    case 0x8:
        switch (op) {
        case 0x0008: set_t(cpu, false); return;
        case 0x0018: set_t(cpu, true); return;
        case 0x0028: cpu->mach = cpu->macl = 0; return;
        case 0x0038: return;
        case 0x0048: set_bit(cpu, SR_S, false); return;
        case 0x0058: set_bit(cpu, SR_S, true); return;
        }
        break;
    case 0x9:
        if (op == 0x0009) return;
        if (op == 0x0019) { cpu->sr &= ~(SR_M | SR_Q | SR_T); return; }
        if (m == 2) { RN = T; return; }
        break;
    case 0xA:
        if ((r = sys_reg(cpu, m, false))) {
            RN = *r;
            return;
        }
        break;
    case 0xB:
        if (op == 0x000B) { delayed_branch(cpu, pc, cpu->pr); return; }
        if (op == 0x001B) { cpu->sleeping = cpu->attention = true; return; }
        if (op == 0x002B) {
            uint32_t target = cpu->spc;
            cpu_set_sr(cpu, cpu->ssr);
            delayed_branch(cpu, pc, target);
            return;
        }
        if (op == 0x00AB) return;
        break;
Use code with caution.
case 0xC: RN = sext8(mem_read8(mem, R0 + RM)); return;
case 0xD: RN = sext16(mem_read16(mem, R0 + RM)); return;
case 0xE: RN = mem_read32(mem, R0 + RM); return;
case 0xF: mac_l(cpu, n, m); return;
}
illegal(cpu, op, pc);
}
static void op_1(Cpu *cpu, uint16_t op, uint32_t pc)
{
(void)pc;
unsigned n = (op >> 8) & 0xF, m = (op >> 4) & 0xF;
mem_write32(cpu->mem, RN + ((op & 0xF) << 2), RM);
}
static void op_2(Cpu *cpu, uint16_t op, uint32_t pc)
{
Memory *mem = cpu->mem;
unsigned n = (op >> 8) & 0xF, m = (op >> 4) & 0xF;
uint32_t t;
switch (op & 0xF) {
case 0x0: mem_write8(mem, RN, (uint8_t)RM); return;
case 0x1: mem_write16(mem, RN, (uint16_t)RM); return;
case 0x2: mem_write32(mem, RN, RM); return;
case 0x4: t = RM; mem_write8(mem, RN - 1, (uint8_t)t); RN -= 1; return;
case 0x5: t = RM; mem_write16(mem, RN - 2, (uint16_t)t); RN -= 2; return;
case 0x6: t = RM; mem_write32(mem, RN - 4, t); RN -= 4; return;
case 0x7:
set_bit(cpu, SR_Q, RN >> 31);
set_bit(cpu, SR_M, RM >> 31);
set_t(cpu, (RN >> 31) != (RM >> 31));
return;
case 0x8: set_t(cpu, (RN & RM) == 0); return;
case 0x9: RN &= RM; return;
case 0xA: RN ^= RM; return;
case 0xB: RN |= RM; return;
case 0xC:
t = RN ^ RM;
set_t(cpu, !(t & 0xFF000000u) || !(t & 0x00FF0000u) || !(t & 0x0000FF00u) || !(t & 0x000000FFu));
return;
case 0xD: RN = (RM << 16) | (RN >> 16); return;
case 0xE: cpu->macl = (uint32_t)(uint16_t)RN * (uint16_t)RM; return;
case 0xF: cpu->macl = (uint32_t)((int32_t)(int16_t)RN * (int16_t)RM); return;
}
illegal(cpu, op, pc);
}
static void op_3(Cpu *cpu, uint16_t op, uint32_t pc)
{
unsigned n = (op >> 8) & 0xF, m = (op >> 4) & 0xF;
uint64_t u;
int64_t s;
switch (op & 0xF) {
case 0x0: set_t(cpu, RN == RM); return;
case 0x2: set_t(cpu, RN >= RM); return;
case 0x3: set_t(cpu, (int32_t)RN >= (int32_t)RM); return;
case 0x4: div1(cpu, n, m); return;
case 0x5: u = (uint64_t)RN * RM; cpu->mach = (uint32_t)(u >> 32); cpu->macl = (uint32_t)u; return;
case 0x6: set_t(cpu, RN > RM); return;
case 0x7: set_t(cpu, (int32_t)RN > (int32_t)RM); return;
case 0x8: RN -= RM; return;
case 0xA: u = (uint64_t)RN - RM - T; RN = (uint32_t)u; set_t(cpu, (u >> 32) & 1); return;
case 0xB: s = (int64_t)(int32_t)RN - (int32_t)RM; RN = (uint32_t)s; set_t(cpu, s != (int32_t)s); return;
case 0xC: RN += RM; return;
case 0xD:
s = (int64_t)(int32_t)RN * (int32_t)RM;
cpu->mach = (uint32_t)((uint64_t)s >> 32);
cpu->macl = (uint32_t)s;
return;
case 0xE: u = (uint64_t)RN + RM + T; RN = (uint32_t)u; set_t(cpu, u >> 32); return;
case 0xF: s = (int64_t)(int32_t)RN + (int32_t)RM; RN = (uint32_t)s; set_t(cpu, s != (int32_t)s); return;
}
illegal(cpu, op, pc);
}
static void op_4(Cpu *cpu, uint16_t op, uint32_t pc)
{
Memory *mem = cpu->mem;
unsigned n = (op >> 8) & 0xF, m = (op >> 4) & 0xF;
unsigned sel = m;
uint32_t t, *r;
switch (op & 0xF) {
case 0xC: RN = shad(RN, RM); return;
case 0xD: RN = shld(RN, RM); return;
case 0xF: mac_w(cpu, n, m); return;
case 0x2:
if ((r = sys_reg(cpu, sel, false))) {
mem_write32(mem, RN - 4, *r);
RN -= 4;
return;
}
break;
case 0x3:
if (sel == 0 || ctrl_reg(cpu, sel)) {
mem_write32(mem, RN - 4, read_ctrl(cpu, sel));
RN -= 4;
return;
}
break;
case 0x6:
if ((r = sys_reg(cpu, sel, true))) {
t = mem_read32(mem, RN);
RN += 4;
*r = t;
return;
}
break;
case 0x7:
t = mem_read32(mem, RN);
if (sel == 0 || ctrl_reg(cpu, sel)) {
RN += 4;
write_ctrl(cpu, sel, t);
return;
}
break;
case 0xA:
if ((r = sys_reg(cpu, sel, true))) {
*r = RN;
return;
}
break;
case 0xE:
if (write_ctrl(cpu, sel, RN))
return;
break;
}
switch (op & 0xFF) {
case 0x00: case 0x20: set_t(cpu, RN >> 31); RN <<= 1; return;
case 0x01: set_t(cpu, RN & 1); RN >>= 1; return;
case 0x21: set_t(cpu, RN & 1); RN = (uint32_t)((int32_t)RN >> 1); return;
case 0x04: t = RN >> 31; RN = (RN << 1) | t; set_t(cpu, t); return;
case 0x05: t = RN & 1; RN = (RN >> 1) | (t << 31); set_t(cpu, t); return;
case 0x24: t = RN >> 31; RN = (RN << 1) | T; set_t(cpu, t); return;
case 0x25: t = RN & 1; RN = (RN >> 1) | ((uint32_t)T << 31); set_t(cpu, t); return;
case 0x08: RN <<= 2; return;
case 0x18: RN <<= 8; return;
case 0x28: RN <<= 16; return;
case 0x09: RN >>= 2; return;
case 0x19: RN >>= 8; return;
case 0x29: RN >>= 16; return;
case 0x10: RN -= 1; set_t(cpu, RN == 0); return;
case 0x11: set_t(cpu, (int32_t)RN >= 0); return;
case 0x15: set_t(cpu, (int32_t)RN > 0); return;
case 0x1B: t = mem_read8(mem, RN); set_t(cpu, t == 0); mem_write8(mem, RN, (uint8_t)(t | 0x80)); return;
case 0x14: case 0x34: set_rc(cpu, RN); return;
case 0xA9: R0 = read_unaligned32(mem, RN); return;
case 0xE9: t = read_unaligned32(mem, RN); RN += 4; R0 = t; return;
case 0x0B: t = RN; cpu->pr = pc + 4; delayed_branch(cpu, pc, t); return;
case 0x2B: delayed_branch(cpu, pc, RN); return;
}
illegal(cpu, op, pc);
}
static void op_5(Cpu *cpu, uint16_t op, uint32_t pc)
{
(void)pc;
unsigned n = (op >> 8) & 0xF, m = (op >> 4) & 0xF;
RN = mem_read32(cpu->mem, RM + ((op & 0xF) << 2));
}
static void op_6(Cpu *cpu, uint16_t op, uint32_t pc)
{
(void)pc;
Memory *mem = cpu->mem;
unsigned n = (op >> 8) & 0xF, m = (op >> 4) & 0xF;
uint32_t t;
uint64_t u;
switch (op & 0xF) {
case 0x0: RN = sext8(mem_read8(mem, RM)); return;
case 0x1: RN = sext16(mem_read16(mem, RM)); return;
case 0x2: RN = mem_read32(mem, RM); return;
case 0x3: RN = RM; return;
case 0x4: t = sext8(mem_read8(mem, RM)); if (n != m) RM += 1; RN = t; return;
case 0x5: t = sext16(mem_read16(mem, RM)); if (n != m) RM += 2; RN = t; return;
case 0x6: t = mem_read32(mem, RM); if (n != m) RM += 4; RN = t; return;
case 0x7: RN = ~RM; return;
case 0x8: RN = (RM & 0xFFFF0000u) | ((RM & 0xFF) << 8) | ((RM >> 8) & 0xFF); return;
case 0x9: RN = (RM << 16) | (RM >> 16); return;
case 0xA: u = 0 - (uint64_t)RM - T; RN = (uint32_t)u; set_t(cpu, (u >> 32) & 1); return;
case 0xB: RN = 0 - RM; return;
case 0xC: RN = RM & 0xFF; return;
case 0xD: RN = RM & 0xFFFF; return;
case 0xE: RN = sext8(RM); return;
case 0xF: RN = sext16(RM); return;
}
}
static void op_7(Cpu *cpu, uint16_t op, uint32_t pc)
{
(void)pc;
unsigned n = (op >> 8) & 0xF;
RN += sext8(op & 0xFF);
}
static void op_80(Cpu *cpu, uint16_t op, uint32_t pc)
{
(void)pc;
unsigned m = (op >> 4) & 0xF;
mem_write8(cpu->mem, RM + (op & 0xF), (uint8_t)R0);
}
static void op_81(Cpu *cpu, uint16_t op, uint32_t pc)
{
(void)pc;
unsigned m = (op >> 4) & 0xF;
mem_write16(cpu->mem, RM + ((op & 0xF) << 1), (uint16_t)R0);
}
static void op_82_8a(Cpu *cpu, uint16_t op, uint32_t pc)
{
(void)pc;
set_rc(cpu, op & 0xFF);
}
static void op_84(Cpu *cpu, uint16_t op, uint32_t pc)
{
(void)pc;
unsigned m = (op >> 4) & 0xF;
R0 = sext8(mem_read8(cpu->mem, RM + (op & 0xF)));
}
static void op_85(Cpu *cpu, uint16_t op, uint32_t pc)
{
(void)pc;
unsigned m = (op >> 4) & 0xF;
R0 = sext16(mem_read16(cpu->mem, RM + ((op & 0xF) << 1)));
}
static void op_88(Cpu *cpu, uint16_t op, uint32_t pc)
{
(void)pc;
set_t(cpu, R0 == sext8(op & 0xFF));
}
static void op_89(Cpu *cpu, uint16_t op, uint32_t pc)
{
if (T)
cpu->pc = pc + 4 + (sext8(op & 0xFF) << 1);
}
static void op_8b(Cpu *cpu, uint16_t op, uint32_t pc)
{
if (!T)
cpu->pc = pc + 4 + (sext8(op & 0xFF) << 1);
}
static void op_8c(Cpu *cpu, uint16_t op, uint32_t pc)
{
cpu->rs = pc + 4 + (sext8(op & 0xFF) << 1);
}
static void op_8d(Cpu *cpu, uint16_t op, uint32_t pc)
{
if (T)
delayed_branch(cpu, pc, pc + 4 + (sext8(op & 0xFF) << 1));
}
static void op_8e(Cpu *cpu, uint16_t op, uint32_t pc)
{
cpu->re = pc + 4 + (sext8(op & 0xFF) << 1);
}
static void op_8f(Cpu *cpu, uint16_t op, uint32_t pc)
{
if (!T)
delayed_branch(cpu, pc, pc + 4 + (sext8(op & 0xFF) << 1));
}
static void op_8_illegal(Cpu *cpu, uint16_t op, uint32_t pc)
{
illegal(cpu, op, pc);
}
static void op_9(Cpu *cpu, uint16_t op, uint32_t pc)
{
unsigned n = (op >> 8) & 0xF;
RN = sext16(mem_read16(cpu->mem, pc + 4 + ((op & 0xFF) << 1)));
}
static void op_a(Cpu *cpu, uint16_t op, uint32_t pc)
{
delayed_branch(cpu, pc, pc + 4 + (sext12(op & 0xFFF) << 1));
}
static void op_b(Cpu *cpu, uint16_t op, uint32_t pc)
{
cpu->pr = pc + 4;
delayed_branch(cpu, pc, pc + 4 + (sext12(op & 0xFFF) << 1));
}
static void op_c(Cpu *cpu, uint16_t op, uint32_t pc)
{
Memory *mem = cpu->mem;
unsigned n = (op >> 8) & 0xF;
uint32_t i8 = op & 0xFF;
uint32_t addr = cpu->gbr + R0;
switch (n) {
case 0x0: mem_write8(mem, cpu->gbr + i8, (uint8_t)R0); return;
case 0x1: mem_write16(mem, cpu->gbr + (i8 << 1), (uint16_t)R0); return;
case 0x2: mem_write32(mem, cpu->gbr + (i8 << 2), R0); return;
case 0x3:
if (cpu->in_delay_slot)
break;
cpu->tra = i8 << 2;
take_exception(cpu, EXC_TRAPA, 0x100, pc + 2);
return;
case 0x4: R0 = sext8(mem_read8(mem, cpu->gbr + i8)); return;
case 0x5: R0 = sext16(mem_read16(mem, cpu->gbr + (i8 << 1))); return;
case 0x6: R0 = mem_read32(mem, cpu->gbr + (i8 << 2)); return;
case 0x7: R0 = (pc & ~3u) + 4 + (i8 << 2); return;
case 0x8: set_t(cpu, (R0 & i8) == 0); return;
case 0x9: R0 &= i8; return;
case 0xA: R0 ^= i8; return;
case 0xB: R0 |= i8; return;
case 0xC: set_t(cpu, (mem_read8(mem, addr) & i8) == 0); return;
case 0xD: mem_write8(mem, addr, (uint8_t)(mem_read8(mem, addr) & i8)); return;
case 0xE: mem_write8(mem, addr, (uint8_t)(mem_read8(mem, addr) ^ i8)); return;
case 0xF: mem_write8(mem, addr, (uint8_t)(mem_read8(mem, addr) | i8)); return;
}
illegal(cpu, op, pc);
}
static void op_d(Cpu *cpu, uint16_t op, uint32_t pc)
{
unsigned n = (op >> 8) & 0xF;
RN = mem_read32(cpu->mem, (pc & ~3u) + 4 + ((op & 0xFF) << 2));
}
static void op_e(Cpu *cpu, uint16_t op, uint32_t pc)
{
(void)pc;
unsigned n = (op >> 8) & 0xF;
RN = sext8(op & 0xFF);
}
static void op_f(Cpu *cpu, uint16_t op, uint32_t pc)
{
illegal(cpu, op, pc);
}
typedef void (*OpFn)(Cpu *cpu, uint16_t op, uint32_t pc);
static const OpFn g_op_table[256] = {
/* 0x00..0x0F / op_0, op_0, op_0, op_0, op_0, op_0, op_0, op_0, op_0, op_0, op_0, op_0, op_0, op_0, op_0, op_0,
/ 0x10..0x1F / op_1, op_1, op_1, op_1, op_1, op_1, op_1, op_1, op_1, op_1, op_1, op_1, op_1, op_1, op_1, op_1,
/ 0x20..0x2F / op_2, op_2, op_2, op_2, op_2, op_2, op_2, op_2, op_2, op_2, op_2, op_2, op_2, op_2, op_2, op_2,
/ 0x30..0x3F / op_3, op_3, op_3, op_3, op_3, op_3, op_3, op_3, op_3, op_3, op_3, op_3, op_3, op_3, op_3, op_3,
/ 0x40..0x4F / op_4, op_4, op_4, op_4, op_4, op_4, op_4, op_4, op_4, op_4, op_4, op_4, op_4, op_4, op_4, op_4,
/ 0x50..0x5F / op_5, op_5, op_5, op_5, op_5, op_5, op_5, op_5, op_5, op_5, op_5, op_5, op_5, op_5, op_5, op_5,
/ 0x60..0x6F / op_6, op_6, op_6, op_6, op_6, op_6, op_6, op_6, op_6, op_6, op_6, op_6, op_6, op_6, op_6, op_6,
/ 0x70..0x7F / op_7, op_7, op_7, op_7, op_7, op_7, op_7, op_7, op_7, op_7, op_7, op_7, op_7, op_7, op_7, op_7,
/ 0x80..0x8F / op_80, op_81, op_82_8a, op_8_illegal, op_84, op_85, op_8_illegal, op_8_illegal,
op_88, op_89, op_82_8a, op_8b, op_8c, op_8d, op_8e, op_8f,
/ 0x90..0x9F / op_9, op_9, op_9, op_9, op_9, op_9, op_9, op_9, op_9, op_9, op_9, op_9, op_9, op_9, op_9, op_9,
/ 0xA0..0xAF / op_a, op_a, op_a, op_a, op_a, op_a, op_a, op_a, op_a, op_a, op_a, op_a, op_a, op_a, op_a, op_a,
/ 0xB0..0xBF / op_b, op_b, op_b, op_b, op_b, op_b, op_b, op_b, op_b, op_b, op_b, op_b, op_b, op_b, op_b, op_b,
/ 0xC0..0xCF / op_c, op_c, op_c, op_c, op_c, op_c, op_c, op_c, op_c, op_c, op_c, op_c, op_c, op_c, op_c, op_c,
/ 0xD0..0xDF / op_d, op_d, op_d, op_d, op_d, op_d, op_d, op_d, op_d, op_d, op_d, op_d, op_d, op_d, op_d, op_d,
/ 0xE0..0xEF / op_e, op_e, op_e, op_e, op_e, op_e, op_e, op_e, op_e, op_e, op_e, op_e, op_e, op_e, op_e, op_e,
/ 0xF0..0xFF */ op_f, op_f, op_f, op_f, op_f, op_f, op_f, op_f, op_f, op_f, op_f, op_f, op_f, op_f, op_f, op_f,
};
static void exec(Cpu *cpu, uint32_t pc)
{
Memory *mem = cpu->mem;
cpu->op_pc = pc;
uint16_t op = mem_read16(mem, pc);
if (UNLIKELY(mem->fault))
return;
cpu->pc = pc + 2;
cpu->instructions++;
g_op_table[op >> 8](cpu, op, pc);
}
static const char *fault_name(FaultKind k)
{
switch (k) {
case FAULT_MISALIGNED: return "misaligned";
case FAULT_READONLY: return "read-only";
default: return "unmapped";
}
}
static void memory_exception(Cpu *cpu)
{
Memory *mem = cpu->mem;
uint32_t addr = mem->fault_addr;
bool write = mem->fault_write;
FaultKind kind = mem->fault;
mem->fault = FAULT_NONE;
cpu_report(cpu, "cpu: %s %s at 0x%08X by instruction at 0x%08X", fault_name(kind),
write ? "write" : "read", addr, cpu->op_pc);
cpu->tea = addr;
bool translated = addr < 0x80000000u || (addr >= 0xC0000000u && addr < 0xE0000000u);
if (kind == FAULT_UNMAPPED && translated)
take_exception(cpu, write ? EXC_TLB_MISS_WRITE : EXC_TLB_MISS_READ, 0x400, cpu->op_pc);
else if (kind == FAULT_READONLY)
take_exception(cpu, EXC_TLB_PROT_WRITE, 0x100, cpu->op_pc);
else
take_exception(cpu, write ? EXC_ADDR_ERR_WRITE : EXC_ADDR_ERR_READ, 0x100, cpu->op_pc);
}
void cpu_reset(Cpu *cpu, Memory *mem, uint32_t entry, uint32_t stack_top)
{
SyscallHandler handler = cpu->syscall;
void *user = cpu->syscall_user;
EventHandler event = cpu->event;
void *event_user = cpu->event_user;
bool trace = cpu->trace_exceptions;
*cpu = (Cpu){0};
cpu->mem = mem;
cpu->syscall = handler;
cpu->syscall_user = user;
cpu->event = event;
cpu->event_user = event_user;
cpu->trace_exceptions = trace;
cpu->next_event = UINT64_MAX;
cpu->pc = entry;
cpu->pr = EXIT_ADDR;
cpu->sr = SR_MD;
cpu->r[15] = stack_top;
cpu->state = CPU_RUNNING;
}
FORCE_INLINE void step_one(Cpu *cpu)
{
uint32_t pc = cpu->pc;
if (UNLIKELY((pc & ~(SYSCALL_ENTRY ^ SYSCALL_ENTRY_FX)) == (SYSCALL_ENTRY & SYSCALL_ENTRY_FX))) {
if (cpu->syscall) {
cpu->syscall(cpu, cpu->syscall_user);
} else {
cpu_report(cpu, "cpu: syscall 0x%04X with no handler", cpu->r[0]);
cpu->state = CPU_ERROR;
}
cpu->attention = true;
return;
}
if (UNLIKELY(pc == EXIT_ADDR)) {
cpu->state = CPU_EXITED;
cpu->attention = true;
return;
}
if (UNLIKELY(pc == CALL_RETURN)) {
cpu->state = CPU_RETURNED;
cpu->attention = true;
return;
}
cpu->exception = false;
exec(cpu, pc);
Memory *mem = cpu->mem;
if (UNLIKELY(mem->stall_cycles)) {
cpu->instructions += mem->stall_cycles;
mem->stall_cycles = 0;
}
if (UNLIKELY(mem->fault)) {
memory_exception(cpu);
return;
}
if (UNLIKELY(cpu->sr & SR_RC)) {
uint32_t rc = (cpu->sr & SR_RC) >> 16;
if (!cpu->exception && cpu->op_pc == cpu->re && cpu->pc == cpu->op_pc + 2) {
set_rc(cpu, --rc);
if (rc)
cpu->pc = cpu->rs;
}
}
}
static void run_until(Cpu *cpu, uint64_t end)
{
while (cpu->state == CPU_RUNNING && cpu->instructions < end) {
cpu->attention = false;
if (cpu->instructions >= cpu->next_event && cpu->event)
cpu->event(cpu, cpu->event_user);
if (cpu->irq_level > (int)((cpu->sr & SR_IMASK) >> 4) && !(cpu->sr & SR_BL) && cpu->vbr)
accept_interrupt(cpu);
if (cpu->sleeping) {
uint64_t t = cpu->next_event < end ? cpu->next_event : end;
if (t > cpu->instructions)
cpu->instructions = t;
continue;
}
uint64_t limit = cpu->next_event < end ? cpu->next_event : end;
while (!cpu->attention && cpu->state == CPU_RUNNING && cpu->instructions < limit)
step_one(cpu);
}
}
void cpu_run(Cpu *cpu, uint64_t max_instructions)
{
run_until(cpu, cpu->instructions + max_instructions);
}
bool cpu_call(Cpu *cpu, uint32_t fn, uint64_t max_cycles)
{
if (cpu->state != CPU_RUNNING)
return false;
Cpu saved = *cpu;
cpu->pc = fn;
cpu->pr = CALL_RETURN;
cpu->r[15] = (saved.r[15] - 64) & ~3u;
cpu->sleeping = false;
cpu->in_delay_slot = false;
run_until(cpu, cpu->instructions + max_cycles);
CpuState state = cpu->state;
if (state == CPU_RUNNING || state == CPU_ERROR || state == CPU_EXITED) {
if (state == CPU_RUNNING)
cpu_report(cpu, "function at 0x%08X called by the OS did not return", fn);
cpu->state = state == CPU_EXITED ? CPU_EXITED : CPU_ERROR;
return false;
}
uint64_t instructions = cpu->instructions, next_event = cpu->next_event;
int irq_level = cpu->irq_level;
uint32_t irq_code = cpu->irq_code;
*cpu = saved;
cpu->instructions = instructions;
cpu->next_event = next_event;
cpu->irq_level = irq_level;
cpu->irq_code = irq_code;
cpu->attention = true;
return true;
}
void cpu_dump(const Cpu *cpu)
{
for (int i = 0; i < 16; i++)
fprintf(stderr, "r%-2d=%08X%s", i, cpu->r[i], i % 4 == 3 ? "\n" : "  ");
fprintf(stderr, "pc =%08X  pr =%08X  sr =%08X  gbr=%08X  vbr=%08X\n",
cpu->pc, cpu->pr, cpu->sr, cpu->gbr, cpu->vbr);
fprintf(stderr, "spc=%08X  ssr=%08X  mach=%08X macl=%08X\n", cpu->spc, cpu->ssr, cpu->mach, cpu->macl);
fprintf(stderr, "last op at %08X  %llu instructions\n", cpu->op_pc,
(unsigned long long)cpu->instructions);
}
