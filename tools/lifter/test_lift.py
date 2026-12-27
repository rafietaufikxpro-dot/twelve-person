"""Tests for the lifter: the C it produces for hand-written instruction words.

The instruction words come from the aarch64 assembler (see asm_ref.py), so a test case
cannot drift from what the hardware really encodes. No game code is used here, as the
project rules require.

The expected C is compared after normalising whitespace, so the test says what matters
(the operations) without pinning the exact formatting.

Run: python tools/lifter/test_lift.py
"""
import re
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

from lift import Lifter

AS = r'C:/devkitPro/devkitA64/bin/aarch64-none-elf-as.exe'
OBJDUMP = r'C:/devkitPro/devkitA64/bin/aarch64-none-elf-objdump.exe'

BASE = 0x1000        # the address the test functions are lifted at


def assemble(lines):
    """Assemble the lines and return their instruction words."""
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        asm = tmp / 'a.s'
        # the crypto forms need the extension turned on for the assembler
        asm.write_text('.arch armv8-a+crypto+crc\n.text\n' + '\n'.join(lines) + '\n',
                       encoding='utf-8')
        obj = tmp / 'a.o'
        p = subprocess.run([AS, '-o', str(obj), str(asm)], capture_output=True, text=True)
        if p.returncode != 0:
            raise RuntimeError('as failed: ' + p.stderr)
        p = subprocess.run([OBJDUMP, '-d', str(obj)], capture_output=True, text=True)
        words = []
        for line in p.stdout.splitlines():
            line = line.strip()
            if not line or ':' not in line:
                continue
            _, _, rest = line.partition(':')
            parts = rest.split()
            if len(parts) >= 2:
                try:
                    words.append(int(parts[0], 16))
                except ValueError:
                    continue
        return words


# (name, assembly, expected C fragments)
CASES = [
    ('add x0, x1, #1', 'add x0, x1, #1',
     ['c->x[0] = (uint64_t)(c->x[1] + 0x1);']),
    ('add x0, x1, #0x1000', 'add x0, x1, #0x1000',
     ['c->x[0] = (uint64_t)(c->x[1] + 0x1000);']),
    ('sub x2, x3, #5', 'sub x2, x3, #5',
     ['c->x[2] = (uint64_t)(c->x[3] - 0x5);']),
    ('add w0, w1, #1', 'add w0, w1, #1',
     ['c->x[0] = (uint32_t)(c->x[1] + 0x1);']),
    ('add x0, x1, x2', 'add x0, x1, x2',
     ['c->x[0] = (uint64_t)(c->x[1] + c->x[2]);']),
    ('add x0, x1, x2, lsl #3', 'add x0, x1, x2, lsl #3',
     ['c->x[0] = (uint64_t)(c->x[1] + (c->x[2] << 3));']),
    ('ldr x0, [x1, #8]', 'ldr x0, [x1, #8]',
     ['c->x[0] = (uint64_t)*(const uint64_t *)(guest_ptr(c->x[1] + 0x8));']),
    # the forms that change the register the address comes from: the access is at
    # the base itself and the base takes the base plus the step (after), or the
    # access is at the base plus the step and the base takes that address (before)
    ('ldr x0, [x1], #8', 'ldr x0, [x1], #8',
     ['c->x[0] = (uint64_t)*(const uint64_t *)(guest_ptr(c->x[1]));',
      'c->x[1] = (uint64_t)(c->x[1] + 0x8);']),
    ('ldr x0, [x1, #8]!', 'ldr x0, [x1, #8]!',
     ['c->x[0] = (uint64_t)*(const uint64_t *)(guest_ptr(c->x[1] + 0x8));',
      'c->x[1] = (uint64_t)(c->x[1] + 0x8);']),
    ('str x0, [x1], #16', 'str x0, [x1], #16',
     ['*(uint64_t *)(guest_ptr(c->x[1])) = (uint64_t)c->x[0];',
      'c->x[1] = (uint64_t)(c->x[1] + 0x10);']),
    ('str x0, [x1, #16]!', 'str x0, [x1, #16]!',
     ['*(uint64_t *)(guest_ptr(c->x[1] + 0x10)) = (uint64_t)c->x[0];',
      'c->x[1] = (uint64_t)(c->x[1] + 0x10);']),
    ('str x0, [x1, #16]', 'str x0, [x1, #16]',
     ['*(uint64_t *)(guest_ptr(c->x[1] + 0x10)) = (uint64_t)c->x[0];']),
    ('ldr w0, [x1, #4]', 'ldr w0, [x1, #4]',
     ['c->x[0] = (uint32_t)*(const uint32_t *)(guest_ptr(c->x[1] + 0x4));']),
    ('ldrb w0, [x1, #4]', 'ldrb w0, [x1, #4]',
     ['c->x[0] = (uint32_t)*(const uint8_t *)(guest_ptr(c->x[1] + 0x4));']),
    ('ldrsh x0, [x1, #2]', 'ldrsh x0, [x1, #2]',
     ['c->x[0] = (uint64_t)(int16_t)*(const uint16_t *)(guest_ptr(c->x[1] + 0x2));']),
    ('ldr x0, [x1, x2]', 'ldr x0, [x1, x2]',
     ['c->x[0] = (uint64_t)*(const uint64_t *)(guest_ptr(c->x[1] + c->x[2]));']),
    ('ldr x20, [x9, x8, lsl #3]', 'ldr x20, [x9, x8, lsl #3]',
     ['c->x[20] = (uint64_t)*(const uint64_t *)(guest_ptr(c->x[9] + (c->x[8] << 3)));']),
    ('ldr w0, [x9, w8, uxtw #2]', 'ldr w0, [x9, w8, uxtw #2]',
     ['c->x[0] = (uint32_t)*(const uint32_t *)(guest_ptr(c->x[9] + ((uint64_t)(uint32_t)c->x[8] << 2)));']),
    ('ldr x0, [x9, w8, sxtw #3]', 'ldr x0, [x9, w8, sxtw #3]',
     ['c->x[0] = (uint64_t)*(const uint64_t *)(guest_ptr(c->x[9] + ((uint64_t)(int64_t)(int32_t)c->x[8] << 3)));']),
    ('add x8, x10, w8, sxtw #2', 'add x8, x10, w8, sxtw #2',
     ['c->x[8] = (uint64_t)(c->x[10] + ((uint64_t)(int64_t)(int32_t)c->x[8] << 2));']),
    ('stp x0, x1, [x2, #16]', 'stp x0, x1, [x2, #16]',
     ['*(uint64_t *)(guest_ptr(c->x[2] + 0x10)) = (uint64_t)c->x[0];',
      '*(uint64_t *)(guest_ptr(c->x[2] + 0x10) + 8) = (uint64_t)c->x[1];']),
    # x29/x30 are "fp"/"lr" to Capstone, so the pair must still move 64 bits
    ('stp x29, x30, [sp, #-16]!', 'stp x29, x30, [sp, #-16]!',
     ['*(uint64_t *)(guest_ptr(c->sp + (uint64_t)-16)) = (uint64_t)c->x[29];',
      '*(uint64_t *)(guest_ptr(c->sp + (uint64_t)-16) + 8) = (uint64_t)c->x[30];',
      'c->sp = (uint64_t)(c->sp + (uint64_t)-16);']),
    ('ldp x29, x30, [sp], #16', 'ldp x29, x30, [sp], #16',
     ['c->x[29] = (uint64_t)*(const uint64_t *)(guest_ptr(c->sp));',
      'c->x[30] = (uint64_t)*(const uint64_t *)(guest_ptr(c->sp) + 8);',
      'c->sp = (uint64_t)(c->sp + 0x10);']),
    ('stp w29, w30, [sp, #-8]!', 'stp w29, w30, [sp, #-8]!',
     ['*(uint32_t *)(guest_ptr(c->sp + (uint64_t)-8)) = (uint32_t)c->x[29];',
      '*(uint32_t *)(guest_ptr(c->sp + (uint64_t)-8) + 4) = (uint32_t)c->x[30];',
      'c->sp = (uint64_t)(c->sp + (uint64_t)-8);']),
    ('ldp w29, w30, [sp], #8', 'ldp w29, w30, [sp], #8',
     ['c->x[29] = (uint32_t)*(const uint32_t *)(guest_ptr(c->sp));',
      'c->x[30] = (uint32_t)*(const uint32_t *)(guest_ptr(c->sp) + 4);',
      'c->sp = (uint64_t)(c->sp + 0x8);']),
    ('add x29, sp, #0x80', 'add x29, sp, #0x80',
     ['c->x[29] = (uint64_t)(c->sp + 0x80);']),
    ('mov x29, sp', 'mov x29, sp',
     ['c->x[29] = (uint64_t)(c->sp);']),
    ('ldr x29, [x0]', 'ldr x29, [x0]',
     ['c->x[29] = (uint64_t)*(const uint64_t *)(guest_ptr(c->x[0]));']),
    ('str x30, [x0]', 'str x30, [x0]',
     ['*(uint64_t *)(guest_ptr(c->x[0])) = (uint64_t)c->x[30];']),
    ('bl +0x10', 'bl .+0x10',
     ['f_1010(c);']),
    ('ret', 'ret',
     ['return;']),
    ('b.eq +0x20', 'b.eq .+0x20',
     ['if ((c->nzcv & FLAG_Z) != 0) { call_at(c, 0x1020); return; }']),
    ('b.ne +0x20', 'b.ne .+0x20',
     ['if ((c->nzcv & FLAG_Z) == 0) { call_at(c, 0x1020); return; }']),
    # the target is past the end of this one-instruction function, so it is a call
    ('cbz x0, +0x8', 'cbz x0, .+0x8',
     ['if ((c->x[0] == 0)) { call_at(c, 0x1008); return; }']),
    ('cbnz w0, +0x8', 'cbnz w0, .+0x8',
     ['if ((c->x[0] != 0)) { call_at(c, 0x1008); return; }']),
    ('tbz w0, #3, +0x8', 'tbz w0, #3, .+0x8',
     ['if ((((c->x[0] >> 3) & 1) == 0)) { call_at(c, 0x1008); return; }']),
    ('strb w8, [x9, x10]', 'strb w8, [x9, x10]',
     ['*(uint8_t *)(guest_ptr(c->x[9] + c->x[10])) = (uint8_t)c->x[8];']),
    ('strb w8, [x9], #1', 'strb w8, [x9], #1',
     ['*(uint8_t *)(guest_ptr(c->x[9])) = (uint8_t)c->x[8];',
      'c->x[9] = (uint64_t)(c->x[9] + 0x1);']),
    ('movz x0, #0x1234', 'movz x0, #0x1234',
     ['c->x[0] = (uint64_t)0x1234;']),
    ('movz x1, #0xf, lsl #32', 'movz x1, #0xf, lsl #32',
     ['c->x[1] = (uint64_t)0xf00000000;']),
    ('movz w10, #0xc750, lsl #16', 'movz w10, #0xc750, lsl #16',
     ['c->x[10] = (uint32_t)(uint32_t)0xc7500000;']),
    ('movn x22, #0xff, lsl #48', 'movn x22, #0xff, lsl #48',
     ['c->x[22] = (uint64_t)(~(uint64_t)0xff000000000000);']),
    ('movk x0, #0x55, lsl #16', 'movk x0, #0x55, lsl #16',
     ['c->x[0] = (uint64_t)((c->x[0] & ~((uint64_t)0xffff << 16)) | ((uint64_t)0x55 << 16));']),
    ('orr x0, x1, #0xff', 'orr x0, x1, #0xff',
     ['c->x[0] = (uint64_t)(c->x[1] | 0xff);']),
    ('and x0, x1, #0xff', 'and x0, x1, #0xff',
     ['c->x[0] = (uint64_t)(c->x[1] & 0xff);']),
    ('eor x0, x1, #0xff', 'eor x0, x1, #0xff',
     ['c->x[0] = (uint64_t)(c->x[1] ^ 0xff);']),
    ('svc #0', 'svc #0',
     ['guest_svc(c, 0x0);']),
    ('stlrb w0, [x1]', 'stlrb w0, [x1]',
     ['*(uint8_t *)(guest_ptr(c->x[1])) = (uint8_t)c->x[0];']),
    ('stlrh w0, [x1]', 'stlrh w0, [x1]',
     ['*(uint16_t *)(guest_ptr(c->x[1])) = (uint16_t)c->x[0];']),
    ('stlxr w10, w20, [x19]', 'stlxr w10, w20, [x19]',
     ['c->x[10] = excl_st32((void *)(guest_ptr(c->x[19])), (uint32_t)c->x[20]);']),
    ('stxr w10, x20, [x19]', 'stxr w10, x20, [x19]',
     ['c->x[10] = excl_st64((void *)(guest_ptr(c->x[19])), (uint64_t)c->x[20]);']),
    ('mrs x8, tpidrro_el0', 'mrs x8, tpidrro_el0',
     ['c->x[8] = guest_thread_pointer();']),
    ('msr tpidr_el0, x8', 'msr tpidr_el0, x8',
     ['guest_set_thread_pointer(c->x[8]);']),
    ('mrs x8, cntpct_el0', 'mrs x8, cntpct_el0',
     ['c->x[8] = (uint64_t)guest_tick();']),
    ('mrs x1, fpcr', 'mrs x1, fpcr',
     ['c->x[1] = (uint64_t)guest_get_fpcr();']),
    ('msr fpsr, x2', 'msr fpsr, x2',
     ['guest_set_fpsr(c->x[2]);']),
    ('dmb ish', 'dmb ish', []),
    ('prfm pldl1keep, [x0]', 'prfm pldl1keep, [x0]', []),
    ('wfe', 'wfe', []),
    ('sevl', 'sevl', []),
    ('extr x0, x1, x2, #8', 'extr x0, x1, x2, #8',
     ['c->x[0] = (uint64_t)(((uint64_t)c->x[1] << 56) | ((uint64_t)c->x[2] >> 8));']),
    ('adc x0, x1, x2', 'adc x0, x1, x2',
     ['c->x[0] = (uint64_t)(c->x[1] + c->x[2] + ((c->nzcv & FLAG_C) != 0 ? 1 : 0));']),
    ('adcs x0, x1, x2', 'adcs x0, x1, x2',
     ['c->x[0] = (uint64_t)adc_flags_64((uint64_t)c->x[1], (uint64_t)c->x[2], &c->nzcv);']),
    ('sbc x0, x1, x2', 'sbc x0, x1, x2',
     ['c->x[0] = (uint64_t)(c->x[1] - c->x[2] - ((c->nzcv & FLAG_C) != 0 ? 0 : 1));']),
    ('sbcs x0, x1, x2', 'sbcs x0, x1, x2',
     ['c->x[0] = (uint64_t)sbc_flags_64((uint64_t)c->x[1], (uint64_t)c->x[2], &c->nzcv);']),
    ('ngcs x0, x1', 'ngcs x0, x1',
     ['c->x[0] = (uint64_t)sbc_flags_64((uint64_t)0, (uint64_t)c->x[1], &c->nzcv);']),
    ('mrs x8, ctr_el0', 'mrs x8, ctr_el0',
     ['c->x[8] = (uint64_t)0x8444c004ULL;']),
    ('dc civac, x0', 'dc civac, x0', []),
    ('ic ivau, x0', 'ic ivau, x0', []),
    ('adr x0, +0x10', 'adr x0, .+0x10',
     ['c->x[0] = (uint64_t)0x1010;']),
    ('b past the end of the function', 'b .+0x4',
     ['call_at(c, 0x1004); return;']),
    ('csetm x0, eq', 'csetm x0, eq',
     ['c->x[0] = ((c->nzcv & FLAG_Z) != 0) ? 0xffffffffffffffffULL : 0;']),
    ('mneg x0, x1, x2', 'mneg x0, x1, x2',
     ['c->x[0] = (uint64_t)-(c->x[1] * c->x[2]);']),
    ('madd x9, x11, x9, x21', 'madd x9, x11, x9, x21',
     ['c->x[9] = (uint64_t)(c->x[21] + (c->x[11] * c->x[9]));']),
    ('msub x9, x11, x9, x21', 'msub x9, x11, x9, x21',
     ['c->x[9] = (uint64_t)(c->x[21] - (c->x[11] * c->x[9]));']),
    ('smsubl x0, w1, w2, x3', 'smsubl x0, w1, w2, x3',
     ['c->x[0] = (uint64_t)(c->x[3] - ((int64_t)(int32_t)c->x[1] * (int64_t)(int32_t)c->x[2]));']),
    ('mvn x10, x12', 'mvn x10, x12',
     ['c->x[10] = (uint64_t)(~c->x[12]);']),
    ('udf #0', 'udf #0',
     ['/* udf #0 */ guest_bad_call(0x1000); return;']),
    ('ldursb x0, [x1, #-1]', 'ldursb x0, [x1, #-1]',
     ['c->x[0] = (uint64_t)(int8_t)*(const uint8_t *)(guest_ptr(c->x[1] + (uint64_t)-1));']),
    ('mvn v0.16b, v1.16b', 'mvn v0.16b, v1.16b',
     ['vecq_int3(&c->v[0], &c->vh[0], &c->v[1], &c->vh[1], &c->v[1], &c->vh[1], 8, 16, VQ_NOT);']),
    ('bsl v0.16b, v1.16b, v2.16b', 'bsl v0.16b, v1.16b, v2.16b',
     ['vecq_int3(&c->v[0], &c->vh[0], &c->v[1], &c->vh[1], &c->v[2], &c->vh[2], 8, 16, VQ_BSL);']),
    # the whole register: the halves are both moved, and all four lanes take part
    ('ldr q0, [x1]', 'ldr q0, [x1]',
     ['c->v[0] = *(const uint64_t *)(guest_ptr(c->x[1]));',
      'c->vh[0] = *(const uint64_t *)(guest_ptr(c->x[1]) + 8);']),
    ('ldr d0, [x1]', 'ldr d0, [x1]',
     ['c->v[0] = (uint64_t)*(const uint64_t *)(guest_ptr(c->x[1]));',
      'c->vh[0] = 0;']),
    ('str q0, [x1, #16]', 'str q0, [x1, #16]',
     ['*(uint64_t *)(guest_ptr(c->x[1] + 0x10)) = c->v[0];',
      '*(uint64_t *)(guest_ptr(c->x[1] + 0x10) + 8) = c->vh[0];']),
    ('fmla v0.4s, v1.4s, v2.4s', 'fmla v0.4s, v1.4s, v2.4s',
     ['vecq_fp3(&c->v[0], &c->vh[0], &c->v[1], &c->vh[1], &c->v[2], &c->vh[2], 32, 4, VQ_FMLA);']),
    ('add v0.4s, v1.4s, v2.4s', 'add v0.4s, v1.4s, v2.4s',
     ['vecq_int3(&c->v[0], &c->vh[0], &c->v[1], &c->vh[1], &c->v[2], &c->vh[2], 32, 4, VQ_ADD);']),
    ('cmeq v0.4s, v1.4s, #0', 'cmeq v0.4s, v1.4s, #0',
     ['vecq_cmp(&c->v[0], &c->vh[0], &c->v[1], &c->vh[1], NULL, 0, 32, 4, VQ_CMEQ);']),
    ('xtn v0.8b, v1.8h', 'xtn v0.8b, v1.8h',
     ['vecq_narrow(&c->v[0], &c->vh[0], &c->v[1], &c->vh[1], 16, 8, 0);']),
    ('xtn2 v0.16b, v1.8h', 'xtn2 v0.16b, v1.8h',
     ['vecq_narrow(&c->v[0], &c->vh[0], &c->v[1], &c->vh[1], 16, 8, 1);']),
    # a source named as one lane is copied into every lane first
    ('fmla v0.4s, v1.4s, v2.s[1]', 'fmla v0.4s, v1.4s, v2.s[1]',
     ['{ uint64_t _lane2[2] = {0, 0};',
      'vecq_dup_lane(&_lane2[0], &_lane2[1], &c->v[2], &c->vh[2], 32, 4, 1);',
      'vecq_fp3(&c->v[0], &c->vh[0], &c->v[1], &c->vh[1], &_lane2[0], &_lane2[1], 32, 4, VQ_FMLA); }']),
    ('shl v0.4s, v1.4s, #3', 'shl v0.4s, v1.4s, #3',
     ['vecq_shift(&c->v[0], &c->vh[0], &c->v[1], &c->vh[1], NULL, 0, 32, 4, VQ_SHL, 3);']),
    ('sshr v0.4s, v1.4s, #3', 'sshr v0.4s, v1.4s, #3',
     ['vecq_shift(&c->v[0], &c->vh[0], &c->v[1], &c->vh[1], NULL, 0, 32, 4, VQ_SSHR, 3);']),
    ('addv h0, v1.8h', 'addv h0, v1.8h',
     ['vecq_reduce(&c->v[0], &c->vh[0], &c->v[1], &c->vh[1], NULL, 0, 16, 8, VQ_ADDV);']),
    ('addp v0.4s, v1.4s, v2.4s', 'addp v0.4s, v1.4s, v2.4s',
     ['vecq_reduce(&c->v[0], &c->vh[0], &c->v[1], &c->vh[1], &c->v[2], &c->vh[2], 32, 4, VQ_ADDP);']),
    ('uzp1 v0.4s, v1.4s, v2.4s', 'uzp1 v0.4s, v1.4s, v2.4s',
     ['vecq_perm(&c->v[0], &c->vh[0], &c->v[1], &c->vh[1], &c->v[2], &c->vh[2], 32, 4, VQ_UZP1, 0);']),
    ('rev64 v0.4h, v1.4h', 'rev64 v0.4h, v1.4h',
     ['vecq_perm(&c->v[0], &c->vh[0], &c->v[1], &c->vh[1], &c->v[1], &c->vh[1], 16, 4, VQ_REV64, 0);']),
    ('cnt v0.16b, v1.16b', 'cnt v0.16b, v1.16b',
     ['vecq_reduce(&c->v[0], &c->vh[0], &c->v[1], &c->vh[1], NULL, 0, 8, 16, VQ_CNT);']),
    ('bit v0.16b, v1.16b, v2.16b', 'bit v0.16b, v1.16b, v2.16b',
     ['vecq_int3(&c->v[0], &c->vh[0], &c->v[1], &c->vh[1], &c->v[2], &c->vh[2], 8, 16, VQ_BIT);']),
    # the lanes above the first 64 bits are reachable
    ('umov x0, v1.d[1]', 'umov x0, v1.d[1]',
     ['c->x[0] = (uint64_t)vecq_get_lane(&c->v[1], &c->vh[1], 64, 1);']),
    ('mov v0.s[2], w0', 'mov v0.s[2], w0',
     ['vecq_ins_lane(&c->v[0], &c->vh[0], (uint64_t)c->x[0], 32, 2);']),
    # the groups: one register after the other, and the gathered ones
    ('ld1 {v0.16b, v1.16b}, [x0]', 'ld1 {v0.16b, v1.16b}, [x0]',
     ['c->v[0] = *(const uint64_t *)(guest_ptr(c->x[0]) + 0);',
      'c->vh[0] = *(const uint64_t *)(guest_ptr(c->x[0]) + 8);',
      'c->v[1] = *(const uint64_t *)(guest_ptr(c->x[0]) + 16);',
      'c->vh[1] = *(const uint64_t *)(guest_ptr(c->x[0]) + 24);']),
    ('st2 {v0.4s, v1.4s}, [x0]', 'st2 {v0.4s, v1.4s}, [x0]',
     ['*(uint32_t *)(guest_ptr(c->x[0]) + 0) = (uint32_t)vecq_get_lane(&c->v[0], &c->vh[0], 32, 0);',
      '*(uint32_t *)(guest_ptr(c->x[0]) + 4) = (uint32_t)vecq_get_lane(&c->v[1], &c->vh[1], 32, 0);']),
    # the forms the SDK modules use, which main does not
    ('sqadd v0.8b, v1.8b, v2.8b', 'sqadd v0.8b, v1.8b, v2.8b',
     ['vecq_sat3(&c->v[0], &c->vh[0], &c->v[1], &c->vh[1], &c->v[2], &c->vh[2], 8, 8, VQ_SQADD);']),
    ('uabd v0.8b, v1.8b, v2.8b', 'uabd v0.8b, v1.8b, v2.8b',
     ['vecq_abd3(&c->v[0], &c->vh[0], &c->v[1], &c->vh[1], &c->v[2], &c->vh[2], 8, 8, VQ_UABD);']),
    ('cmtst v0.4s, v1.4s, v2.4s', 'cmtst v0.4s, v1.4s, v2.4s',
     ['vecq_cmp(&c->v[0], &c->vh[0], &c->v[1], &c->vh[1], &c->v[2], &c->vh[2], 32, 4, VQ_CMTST);']),
    ('smax v0.4s, v1.4s, v2.4s', 'smax v0.4s, v1.4s, v2.4s',
     ['vecq_int3(&c->v[0], &c->vh[0], &c->v[1], &c->vh[1], &c->v[2], &c->vh[2], 32, 4, VQ_SMAX);']),
    ('smaxv s0, v1.4s', 'smaxv s0, v1.4s',
     ['vecq_reduce(&c->v[0], &c->vh[0], &c->v[1], &c->vh[1], NULL, 0, 32, 4, VQ_SMAXV);']),
    ('uaddlv h0, v1.8b', 'uaddlv h0, v1.8b',
     ['vecq_reduce(&c->v[0], &c->vh[0], &c->v[1], &c->vh[1], NULL, 0, 8, 8, VQ_UADDLV);']),
    ('usra v0.4s, v1.4s, #3', 'usra v0.4s, v1.4s, #3',
     ['vecq_sra(&c->v[0], &c->vh[0], &c->v[1], &c->vh[1], 32, 4, VQ_USRA, 3);']),
    ('sqrshrn v0.2s, v1.2d, #14', 'sqrshrn v0.2s, v1.2d, #14',
     ['vecq_shrn(&c->v[0], &c->vh[0], &c->v[1], &c->vh[1], 64, 2, VQ_SQRSHRN, 14);']),
    ('sqrshrn2 v0.4s, v1.2d, #15', 'sqrshrn2 v0.4s, v1.2d, #15',
     ['vecq_shrn(&c->v[0], &c->vh[0], &c->v[1], &c->vh[1], 64, 2, VQ_SQRSHRN2, 15);']),
    ('ushll2 v0.8h, v1.16b, #0', 'ushll2 v0.8h, v1.16b, #0',
     ['vecq_widen(&c->v[0], &c->vh[0], &c->v[1], &c->vh[1], 8, 8, 0, 0, 1);']),
    ('fcvtl v0.2d, v1.2s', 'fcvtl v0.2d, v1.2s',
     ['vecq_fcvtl(&c->v[0], &c->vh[0], &c->v[1], &c->vh[1], 64, 2, 0);']),
    ('smull v0.2d, v1.2s, v2.2s', 'smull v0.2d, v1.2s, v2.2s',
     ['vecq_mull(&c->v[0], &c->vh[0], &c->v[1], &c->vh[1], &c->v[2], &c->vh[2], 32, 2, VQ_SMULL, 0);']),
    ('pmull v0.1q, v1.1d, v2.1d', 'pmull v0.1q, v1.1d, v2.1d',
     ['vecq_pmull(&c->v[0], &c->vh[0], &c->v[1], &c->vh[1], &c->v[2], &c->vh[2], 64, 1, 0);']),
    # the constant of a vector form sits in every lane
    ('orr v0.4s, #0x90, lsl #24', 'orr v0.4s, #0x90, lsl #24',
     ['vecq_int_imm(&c->v[0], &c->vh[0], &c->v[0], &c->vh[0], 0x90000000ULL, 32, 4, VQ_IMM_ORR);']),
    # the crypto extensions: the state is the destination for aese/aesd
    ('aese v0.16b, v1.16b', 'aese v0.16b, v1.16b',
     ['vecq_aes(&c->v[0], &c->vh[0], NULL, 0, &c->v[1], &c->vh[1], 0, 1);']),
    ('aesimc v0.16b, v1.16b', 'aesimc v0.16b, v1.16b',
     ['vecq_aes(&c->v[0], &c->vh[0], &c->v[1], &c->vh[1], NULL, 0, 1, 0);']),
    ('sha1h s0, s1', 'sha1h s0, s1',
     ['vecq_sha1h(&c->v[0], &c->vh[0], &c->v[1], &c->vh[1]);']),
    ('sha256h q0, q1, v2.4s', 'sha256h q0, q1, v2.4s',
     ['vecq_sha256h(&c->v[0], &c->vh[0], &c->v[1], &c->vh[1], &c->v[2], &c->vh[2], 0);']),
    ('sha256h2 q0, q1, v2.4s', 'sha256h2 q0, q1, v2.4s',
     ['vecq_sha256h(&c->v[0], &c->vh[0], &c->v[1], &c->vh[1], &c->v[2], &c->vh[2], 1);']),
    ('sha256su0 v0.4s, v1.4s', 'sha256su0 v0.4s, v1.4s',
     ['vecq_sha256su0(&c->v[0], &c->vh[0], &c->v[1], &c->vh[1]);']),
    ('sha256su1 v0.4s, v1.4s, v2.4s', 'sha256su1 v0.4s, v1.4s, v2.4s',
     ['vecq_sha256su1(&c->v[0], &c->vh[0], &c->v[1], &c->vh[1], &c->v[2], &c->vh[2]);']),
    ('uaddl v0.8h, v1.8b, v2.8b', 'uaddl v0.8h, v1.8b, v2.8b',
     ['vecq_addl(&c->v[0], &c->vh[0], &c->v[1], &c->vh[1], &c->v[2], &c->vh[2], 8, 8, 0, 0);']),
    ('uabdl v0.8h, v1.8b, v2.8b', 'uabdl v0.8h, v1.8b, v2.8b',
     ['vecq_abdl(&c->v[0], &c->vh[0], &c->v[1], &c->vh[1], &c->v[2], &c->vh[2], 8, 8, 0, 0);']),
    ('smlal v0.2d, v1.2s, v2.2s', 'smlal v0.2d, v1.2s, v2.2s',
     ['vecq_mlal(&c->v[0], &c->vh[0], &c->v[1], &c->vh[1], &c->v[2], &c->vh[2], 32, 2, 1, 0);']),
    ('uhadd v0.8b, v1.8b, v2.8b', 'uhadd v0.8b, v1.8b, v2.8b',
     ['vecq_hadd(&c->v[0], &c->vh[0], &c->v[1], &c->vh[1], &c->v[2], &c->vh[2], 8, 8, 0);']),
    ('shll v0.8h, v1.8b, #8', 'shll v0.8h, v1.8b, #8',
     ['vecq_widen(&c->v[0], &c->vh[0], &c->v[1], &c->vh[1], 8, 8, 8, 0, 0);']),
    ('crc32b w0, w1, w2', 'crc32b w0, w1, w2',
     ['c->x[0] = (uint32_t)vecq_crc32((uint32_t)c->x[1], (uint64_t)c->x[2], 8, 0);']),
    ('frintx d0, d1', 'frintx d0, d1',
     ['c->v[0] = fp_frintx_d(c->v[1]);']),
    ('frinti d0, d1', 'frinti d0, d1',
     ['c->v[0] = fp_frinti_d(c->v[1]);']),
    ('fcvtn v0.2s, v1.2d', 'fcvtn v0.2s, v1.2d',
     ['vecq_fcvtn(&c->v[0], &c->vh[0], &c->v[1], &c->vh[1], 2);']),
    # a store from the zero register stores zeros, and a load into it throws the
    # value away - neither may name a C variable
    ('str xzr, [x8]', 'str xzr, [x8]',
     ['*(uint64_t *)(guest_ptr(c->x[8])) = (uint64_t)0;']),
    ('str wzr, [x8, #4]', 'str wzr, [x8, #4]',
     ['*(uint32_t *)(guest_ptr(c->x[8] + 0x4)) = (uint32_t)0;']),
    ('stp xzr, xzr, [x8, #16]', 'stp xzr, xzr, [x8, #16]',
     ['*(uint64_t *)(guest_ptr(c->x[8] + 0x10)) = (uint64_t)0;',
      '*(uint64_t *)(guest_ptr(c->x[8] + 0x10) + 8) = (uint64_t)0;']),
    ('stp q0, q1, [sp, #-32]!', 'stp q0, q1, [sp, #-32]!',
     ['*(uint64_t *)(guest_ptr(c->sp + (uint64_t)-32) + 0) = c->v[0];',
      '*(uint64_t *)(guest_ptr(c->sp + (uint64_t)-32) + 24) = c->vh[1];',
      'c->sp = (uint64_t)(c->sp + (uint64_t)-32);']),
    ('ldr q0, [x1], #16', 'ldr q0, [x1], #16',
     ['c->v[0] = *(const uint64_t *)(guest_ptr(c->x[1]));',
      'c->vh[0] = *(const uint64_t *)(guest_ptr(c->x[1]) + 8);',
      'c->x[1] = (uint64_t)(c->x[1] + 0x10);']),
    ('sbfiz x0, x22, #4, #32', 'sbfiz x0, x22, #4, #32',
     ['c->x[0] = (uint64_t)((uint64_t)((int64_t)((uint64_t)(c->x[22] & 0xffffffffULL) << 32) >> 32) << 4);']),
    ('ubfx x8, x10, #4, #28', 'ubfx x8, x10, #4, #28',
     ['c->x[8] = (uint64_t)(((uint64_t)c->x[10] >> 4) & 0xfffffffULL);']),
    ('bfxil x0, x1, #4, #8', 'bfxil x0, x1, #4, #8',
     ['c->x[0] = (uint64_t)(((uint64_t)c->x[0] & ~(uint64_t)0xffULL) | (((uint64_t)c->x[1] >> 4) & 0xffULL));']),
    ('rbit w8, w1', 'rbit w8, w1',
     ['c->x[8] = (uint32_t)__builtin_bitreverse32((uint32_t)c->x[1]);']),
    ('clz w8, w8', 'clz w8, w8',
     ['c->x[8] = (uint32_t)((uint32_t)c->x[8] ? __builtin_clz((uint32_t)c->x[8]) : 32);']),
    ('csinc x0, x1, x2, eq', 'csinc x0, x1, x2, eq',
     ['c->x[0] = (uint64_t)((c->nzcv & FLAG_Z) != 0 ? c->x[1] : (c->x[2] + 1));']),
    ('cneg x0, x1, lt', 'cneg x0, x1, lt',
     ['c->x[0] = (uint64_t)((!(c->nzcv & FLAG_N) != !(c->nzcv & FLAG_V)) ? (0 - c->x[1]) : c->x[1]);']),
    ('cinv x0, x1, ne', 'cinv x0, x1, ne',
     ['c->x[0] = (uint64_t)((c->nzcv & FLAG_Z) == 0 ? (~c->x[1]) : c->x[1]);']),
    ('ccmp x0, #1, #4, eq', 'ccmp x0, #1, #4, eq',
     ['if ((c->nzcv & FLAG_Z) != 0) c->nzcv = flags_set_64((uint64_t)c->x[0], (uint64_t)0x1); else c->nzcv = 0x4000000000000000ULL;']),
    ('cmp w9, #0xd, lsl #12', 'cmp w9, #0xd, lsl #12',
     ['c->nzcv = flags_set_32((uint32_t)c->x[9], (uint32_t)0xd000);']),
    ('cmp w8, w9, asr #1', 'cmp w8, w9, asr #1',
     ['c->nzcv = flags_set_32((uint32_t)c->x[8], (uint32_t)((int32_t)c->x[9] >> 1));']),
    ('add x0, x1, x2, lsr #3', 'add x0, x1, x2, lsr #3',
     ['c->x[0] = (uint64_t)(c->x[1] + (c->x[2] >> 3));']),
    ('orr x0, x1, x2, ror #4', 'orr x0, x1, x2, ror #4',
     ['c->x[0] = (uint64_t)(c->x[1] | rotate_64(c->x[2], 4));']),
    ('asr x0, x1, #4', 'asr x0, x1, #4',
     ['c->x[0] = (uint64_t)((int64_t)c->x[1] >> 4);']),
    ('asr w0, w1, w2', 'asr w0, w1, w2',
     ['c->x[0] = (uint32_t)((int32_t)c->x[1] >> (c->x[2] & 31));']),
    ('ldar wzr, [x8]', 'ldar wzr, [x8]',
     ['(void)*(const uint32_t *)(guest_ptr(c->x[8]));']),

    # Vector stur, fmov GP<->Vec, 32-bit scvtf, fcvtas
    ('stur d0, [x29, #-8]', 'stur d0, [x29, #-8]',
     ['*(uint64_t *)(guest_ptr(c->x[29] + (uint64_t)-8)) = (uint64_t)c->v[0];']),
    ('fmov x8, d0', 'fmov x8, d0',
     ['c->x[8] = (uint64_t)c->v[0];']),
    ('fmov d0, x8', 'fmov d0, x8',
     ['c->v[0] = (uint64_t)c->x[8];']),
    ('scvtf d0, w1', 'scvtf d0, w1',
     ['c->v[0] = fp_to_d((double)(int32_t)c->x[1]);']),
    ('fcvtas w0, d0', 'fcvtas w0, d0',
     ['c->x[0] = (uint32_t)(int64_t)round(fp_d(c->v[0]));']),
    ('mov x9, #0x0101010101010101', 'mov x9, #0x0101010101010101',
     ['c->x[9] = (uint64_t)(0 | 0x101010101010101);']),
    ('mov w8, #0x55555555', 'mov w8, #0x55555555',
     ['c->x[8] = (uint32_t)(0 | 0x55555555);']),
    ('sturb w1, [x8, #-1]', 'sturb w1, [x8, #-1]',
     ['*(uint8_t *)(guest_ptr(c->x[8] + (uint64_t)-1)) = (uint8_t)c->x[1];']),
    ('sturh w1, [x8, #-2]', 'sturh w1, [x8, #-2]',
     ['*(uint16_t *)(guest_ptr(c->x[8] + (uint64_t)-2)) = (uint16_t)c->x[1];']),
    ('ldrsb w0, [x1]', 'ldrsb w0, [x1]',
     ['c->x[0] = (uint32_t)(int8_t)*(const uint8_t *)(guest_ptr(c->x[1]));']),

    # Scalar DUP <V><d>, <Vn>.<T>[<index>] and hex lane indices (>= 10)
    ('mov s6, v0.s[1]', 'mov s6, v0.s[1]',
     ['c->v[6] = vecq_get_lane(&c->v[0], &c->vh[0], 32, 1);',
      'c->vh[6] = 0;']),
    ('mov d0, v1.d[1]', 'mov d0, v1.d[1]',
     ['c->v[0] = vecq_get_lane(&c->v[1], &c->vh[1], 64, 1);',
      'c->vh[0] = 0;']),
    ('mov s2, v3.s[0]', 'mov s2, v3.s[0]',
     ['c->v[2] = vecq_get_lane(&c->v[3], &c->vh[3], 32, 0);',
      'c->vh[2] = 0;']),
    ('mov v0.s[2], v1.s[0]', 'mov v0.s[2], v1.s[0]',
     ['vecq_ins_lane(&c->v[0], &c->vh[0], vecq_get_lane(&c->v[1], &c->vh[1], 32, 0), 32, 2);']),
    ('umov w18, v7.b[12]', 'umov w18, v7.b[12]',
     ['c->x[18] = (uint32_t)vecq_get_lane(&c->v[7], &c->vh[7], 8, 12);']),
    ('dup v3.8b, v24.b[10]', 'dup v3.8b, v24.b[10]',
     ['vecq_dup_lane(&c->v[3], &c->vh[3], &c->v[24], &c->vh[24], 8, 8, 10);']),
]


def normalise(text):
    """Collapse whitespace so the test compares operations, not layout."""
    return re.sub(r'\s+', ' ', text).strip()


def run():
    lifter = Lifter()
    failed = 0
    for name, source, expected in CASES:
        try:
            words = assemble([source])
        except RuntimeError as e:
            print('FAIL %-32s %s' % (name, e))
            failed += 1
            continue
        if not words:
            print('FAIL %-32s the assembler produced nothing' % name)
            failed += 1
            continue
        fn = lifter.lift_function(BASE, words)
        body = normalise(' '.join(s for _, s in fn.body if s))
        missing = [e for e in expected if normalise(e) not in body]
        if missing:
            print('FAIL %-32s missing: %s' % (name, missing))
            print('     got: %s' % body)
            failed += 1
            continue
        if not fn.ok:
            print('FAIL %-32s reported unsupported: %s' % (name, fn.unsupported))
            failed += 1
            continue
        print('ok   %-32s -> %s' % (name, body))

    print()
    print('%d cases, %d failed' % (len(CASES), failed))
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(run())
