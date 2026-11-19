"""Show the imports of a module: what it needs, and from which module."""
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from nro import Nro

nro_dir = Path(sys.argv[1] if len(sys.argv) > 1 else
               r'D:/Games/onetwoswitch-recomp/game_data/romfs/nro/NX_Release')
for p in sorted(nro_dir.glob('*.nro'))[:3]:
    n = Nro(p)
    print('===', p.name, 'the needed:', n.needed)
    imports = n.imports()
    print('   the imports: %d' % len(imports))
    for entry in imports[:12]:
        print('      %r' % (entry,))
