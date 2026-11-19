import sys
sys.path.insert(0, r'D:/Games/onetwoswitch-recomp/tools/sdk')
from demangle import Reader, Unknown

symbol = '_ZN2nn2os11SleepThreadENS_8TimeSpanE'
r = Reader(symbol)
r.pos = 3
try:
    name = r.nested()
    print('the name:', name, 'the pos:', r.pos, 'the rest:', symbol[r.pos:])
    print('the subs:', r.subs)
    print('the char after the name:', r.peek())
    print('  the rest:', symbol[r.pos:])
    print('  is it N?', r.peek() == 'N')
    try:
        t = r.type()
        print('  the type:', t)
        print('  the rest:', symbol[r.pos:])
    except Unknown as e:
        print('  unknown:', e)
        print('  the subs now:', r.subs)
except Unknown as e:
    print('unknown:', e)
