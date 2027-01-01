# Prints where a function's code lies in an ELF (from its symbols): "lo hi" in hex. test/hostguard-test.sh: host_main of Harbor's Linux build.
import sys
from elftools.elf.elffile import ELFFile
f = ELFFile(open(sys.argv[1], 'rb'))
for s in f.get_section_by_name('.symtab').iter_symbols():
    if s.name == sys.argv[2] and s['st_info']['type'] == 'STT_FUNC': print(f"{s['st_value']:x} {s['st_value'] + s['st_size']:x}"); break
