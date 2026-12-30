"""exports.py k2xpc_game.def OUTDIR [kz2_calls.def]: what stands for the .def file on Linux.
  exports.cpp    goes into the game module: a table of the functions the runtime calls, by name
  trampolines.S  goes into the program: each of those names jumps through a slot that game_link.cpp fills from that table
  missing.S      names only the second list has (Killzone 2's, which this game's module does not hold) stop with a message (kz_missing_call)"""
import re, sys
names = re.findall(r'\?((?:orig|sub)_[0-9A-F]{8})@@', open(sys.argv[1]).read()); assert names; out = sys.argv[2]; other = sorted(set(re.findall(r'\?((?:orig|sub)_[0-9A-F]{8})@@', open(sys.argv[3]).read())) - set(names)) if len(sys.argv) > 3 else []
with open(out + '/exports.cpp', 'w', newline='\n') as f:
    f.write('// The functions of the game module that the runtime calls, in the order of trampolines.S (linux/game/exports.py)\n#include "kz/ppu_context.h"\n')
    f.writelines(f'void {n}(PPUContext& __restrict ctx, uint8_t* base);\n' for n in names)
    f.write('extern "C" __attribute__((visibility("default"))) const unsigned kz_exports_count; extern "C" __attribute__((visibility("default"))) void (*const kz_exports[])(PPUContext& __restrict ctx, uint8_t* base);\n')
    f.write(f'const unsigned kz_exports_count = {len(names)};\nvoid (*const kz_exports[])(PPUContext& __restrict ctx, uint8_t* base) = {{\n' + ''.join(f'    {n},\n' for n in names) + '};\n')
with open(out + '/trampolines.S', 'w', newline='\n') as f:
    f.write('.text\n'); slots = '.bss\n.balign 8\n.globl kz_export_slots\nkz_export_slots:\n'
    for i, n in enumerate(names): s = f'_Z{len(n)}{n}R10PPUContextPh'; f.write(f'.globl {s}\n.type {s},@function\n{s}: jmp *kz_export_slots+{i * 8}(%rip)\n.size {s},.-{s}\n')
    f.write(slots + f'.zero {len(names) * 8}\n.section .rodata\n.balign 4\n.globl kz_export_slots_count\nkz_export_slots_count: .long {len(names)}\n.section .note.GNU-stack,"",@progbits\n')
with open(out + '/missing.S', 'w', newline='\n') as f:
    f.write('.text\n')
    for n in other: s = f'_Z{len(n)}{n}R10PPUContextPh'; f.write(f'.weak {s}\n.type {s},@function\n{s}: leaq .L{n}(%rip), %rdi\n jmp kz_missing_call\n.size {s},.-{s}\n')
    f.write('.section .rodata\n' + ''.join(f'.L{n}: .asciz "{n}"\n' for n in other) + '.section .note.GNU-stack,"",@progbits\n')
