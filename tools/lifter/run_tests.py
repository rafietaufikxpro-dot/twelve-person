"""Run every lifter test and print one line each.

The tests are the three kinds that matter: the decoder against known words, the lifter
against known C, and the lifted C actually compiled and run.

Run: python tools/lifter/run_tests.py
"""
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent

TESTS = [
    ('the decoder', 'test_decode_cs.py'),
    ('the lifter', 'test_lift.py'),
    ('the lifted code, compiled and run', 'test_compile.py'),
    ('the jump table', 'test_jumptable.py'),
    ('the indirect branches', 'test_indirect.py'),
    ('the guest C library', 'test_guestlibc.py'),
]


def main():
    failed = 0
    for name, script in TESTS:
        p = subprocess.run([sys.executable, str(HERE / script)],
                           capture_output=True, text=True)
        out = (p.stdout + p.stderr).strip().splitlines()
        last = out[-1] if out else '(no output)'
        status = 'ok  ' if p.returncode == 0 else 'FAIL'
        print('%s %-40s %s' % (status, name, last))
        if p.returncode != 0:
            failed += 1
            for line in out:
                print('     %s' % line)
    print()
    print('%d tests, %d failed' % (len(TESTS), failed))
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
