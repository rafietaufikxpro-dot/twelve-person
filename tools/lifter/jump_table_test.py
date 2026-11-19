"""The test program of the jump table, written in assembly by hand.

It is the pattern clang uses for a dense switch: a bounds check, a table of byte
offsets from an anchor, and a branch through the anchor. The values it returns say
which case was taken, so a test can check the jump went to the right place.

No game code is used here, as the project rules require.
"""

# The cases: each one returns its own number, so the result says where the jump went.
CASES = [
    ('case_0', 0),
    ('case_1', 1),
    ('case_2', 2),
    ('case_3', 3),
    ('case_4', 4),
]


def assemble_jump_table():
    """The assembly of the test program."""
    lines = [
        '.text',
        '.globl f',
        'f:',
        '    cmp     w8, #4',
        '    b.hi    .Ldefault',
        '    adrp    x9, table',
        '    add     x9, x9, :lo12:table',
        '    adr     x10, .Ldispatch',
        '    ldrb    w11, [x9, x8]',
        '    add     x10, x10, x11, lsl #2',
        '    br      x10',
        '.Ldispatch:',
    ]
    # one block per case, each returning its own number
    for name, value in CASES:
        lines += [
            '%s:' % name,
            '    mov     w0, #%d' % value,
            '    ret',
        ]
    lines += [
        '.Ldefault:',
        '    mov     w0, #-1',
        '    ret',
        '.section .rodata',
        '.align  2',
        'table:',
    ]
    # The table holds the distance from the dispatch block to each case, counted in
    # instructions: the branch multiplies the entry by four. Each case block is two
    # instructions, so the entries are two apart.
    lines.append('    .byte   ' + ', '.join(str(2 * i) for i in range(len(CASES))))
    return '\n'.join(lines) + '\n'


def expected_values():
    """The value the program returns for each index, and the one for an index too big."""
    out = {}
    for index, (_, value) in enumerate(CASES):
        out[index] = value
    # the default case: "mov w0, #-1" is movn of zero, so all 32 bits are set
    out[len(CASES)] = 0xffffffff
    return out
