# MKW100 site lists, NTSC-U (RMCE01)

Ported 2026-12-26 from MKW100 (github.com/vinichenzo279-wq/mkw100, GPL-3.0; generated there by
scripts/mkw100/slot_sites.py and array_sites.py from the PAL game) with projects/mkwii-ntsc-u/mkw100/scripts/port_sites.py:
each PAL address moves with the function it's in (PAL MAP.txt -> projects/mkwii-ntsc-u/MAP.txt, same
offset), else by the mkw-sp chunk table (region_port.json). Each line keeps its PAL address.

- player-slot-sites.txt: 505 mulli 0xF0 sites + 324 deref lines (all of the base game's). Checked
  against the NTSC-U main.dol/StaticR.rel on the owner's machine (projects/mkwii-ntsc-u/mkw100/scripts/verify_usa.py): 829 of
  829 are the expected instruction.
- array-sites.txt: 2,077 base-game sites, all mapped; the instruction kinds checked (2,077 plausible).
- Lines of mod builds (profile=retro-rewind / item-fever / insane-kart / formula-kart) have no NTSC-U
  address: they point into those packs' code and come back when a pack is ported.
- array-classes.tsv: instance/ctor addresses moved by the chunk table / guest_versions.inc; gesso_manager
  by a neighbour's delta, to verify.
- 2026-12-26: two array-sites lines had kept their PAL address (port_sites.py left them unmoved): 0x80743094 -> 0x807331C8
  (the AI rank manager's per-CPU loop in 0x80733114; unmoved, its step ran over the rank manager's own sub-objects and the
  100-racer race crashed when the first racer finished) and 0x806BCC58 -> 0x806B87D0. Both checked against the NTSC-U
  StaticR.rel. A USA line whose address equals its PAL address is a red flag: check it.
