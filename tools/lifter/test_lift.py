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
     ['if ((c->nzcv & FLAG_Z) != 0) call_at(c, 0x1020);']),
    ('b.ne +0x20', 'b.ne .+0x20',
     ['if ((c->nzcv & FLAG_Z) == 0) call_at(c, 0x1020);']),
    # the target is past the end of this one-instruction function, so it is a call
    ('cbz x0, +0x8', 'cbz x0, .+0x8',
     ['if ((c->x[0] == 0)) call_at(c, 0x1008);']),
    ('cbnz w0, +0x8', 'cbnz w0, .+0x8',
     ['if ((c->x[0] != 0)) call_at(c, 0x1008);']),
    ('tbz w0, #3, +0x8', 'tbz w0, #3, .+0x8',
     ['if ((((c->x[0] >> 3) & 1) == 0)) call_at(c, 0x1008);']),
    ('movz x0, #0x1234', 'movz x0, #0x1234',
     ['c->x[0] = (uint64_t)0x1234;']),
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
    ('adr x0, +0x10', 'adr x0, .+0x10',
     ['c->x[0] = (uint64_t)0x1010;']),
    ('b past the end of the function', 'b .+0x4',
     ['call_at(c, 0x1004); return;']),
    ('csetm x0, eq', 'csetm x0, eq',
     ['c->x[0] = ((c->nzcv & FLAG_Z) != 0) ? 0xffffffffffffffffULL : 0;']),
    ('mneg x0, x1, x2', 'mneg x0, x1, x2',
     ['c->x[0] = (uint64_t)-(c->x[1] * c->x[2]);']),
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
     ['c->v[0] = *(const uint64_t *)(c->x[0] + 0);',
      'c->vh[0] = *(const uint64_t *)(c->x[0] + 8);',
      'c->v[1] = *(const uint64_t *)(c->x[0] + 16);',
      'c->vh[1] = *(const uint64_t *)(c->x[0] + 24);']),
    ('st2 {v0.4s, v1.4s}, [x0]', 'st2 {v0.4s, v1.4s}, [x0]',
     ['*(uint32_t *)(c->x[0] + 0) = (uint32_t)vecq_get_lane(&c->v[0], &c->vh[0], 32, 0);',
      '*(uint32_t *)(c->x[0] + 4) = (uint32_t)vecq_get_lane(&c->v[1], &c->vh[1], 32, 0);']),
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
    ('ldar wzr, [x8]', 'ldar wzr, [x8]',
     ['(void)*(const uint32_t *)(guest_ptr(c->x[8]));']),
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
