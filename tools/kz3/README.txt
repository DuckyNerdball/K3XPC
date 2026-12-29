Tools used to find Killzone 3's equivalents of K2XPC's hooks (docs/INPUT_KZ3.md). All read only; Python 3 with capstone.
- eboot.py   module: EBOOT segments, the TOC, the function list of generated/ppu, disassembly, references to an address, direct callers, data words.
             Killzone 2 1.29 with KZ_EBOOT, KZ_GEN and KZ_TEXT_END=0 (see its head). Caches the function list in build/.
- rtti.py    module: the engine's type records (name at +0x30, size +0xC, constructor +0x10), constructors, vtables, which vtable slot holds a function.
- hints.py   DIR [OUT.json]: the hints with controller pictures in every language from extracted level text lumps (its head says how to extract).
- strings.py EBOOT OUT: the strings of an EBOOT with their addresses.
- watch.py   [SECONDS]: in a running Killzone 3 (read only, tools/debug/peek.py): whether the game or a menu has the controller, and the profile's motion switch.
Example: cd tools/kz3; python -c "import eboot as m; print([hex(m.fn(a)) for a,how in m.refs(0xEB6E04)])"
