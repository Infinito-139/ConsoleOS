#!/usr/bin/env python3
"""
Pack an ARM32 ET_EXEC ELF (linked at base 0x0 with --emit-relocs) into a
compact ConsoleOS COSC v1 relocatable core module.

Because ConsoleOS always loads cores into a 1 MB-aligned arena (low 16 bits
of load bias are 0x0000), MOVW instructions never change and MOVT instructions
never suffer a carry from the low 16 bits. Only these relocations need patching
at load time:
  - R_ARM_ABS32 (2) / R_ARM_TARGET1 (38): *(u32 *)p += load_bias
  - R_ARM_MOVT_ABS (44):                  add (load_bias >> 16) to ARM MOVT imm16
  - R_ARM_THM_MOVT_ABS (48):              add (load_bias >> 16) to Thumb-2 MOVT imm16
"""
import struct
import sys

ELF_MAGIC = b"\x7fELF"
PT_LOAD = 1
SHT_SYMTAB = 2
SHT_REL = 9
SHF_ALLOC = 0x2
SHN_UNDEF = 0

R_ARM_ABS32 = 2
R_ARM_TARGET1 = 38
R_ARM_MOVT_ABS = 44
R_ARM_THM_MOVT_ABS = 48

# Compact COSC relocation types stored in .core
COSC_REL_ABS32 = 1
COSC_REL_MOVT_ARM = 2
COSC_REL_MOVT_THUMB = 3

COSC_MAGIC = b"COSC"
COSC_VERSION = 1


def pack_core(in_elf_path: str, out_core_path: str) -> None:
    with open(in_elf_path, "rb") as f:
        data = f.read()

    if data[:4] != ELF_MAGIC or data[4] != 1 or data[5] != 1:
        raise SystemExit(f"Not a little-endian ELF32 file: {in_elf_path}")

    (
        e_type, e_machine, e_version, e_entry, e_phoff, e_shoff,
        e_flags, e_ehsize, e_phentsize, e_phnum, e_shentsize, e_shnum, e_shstrndx
    ) = struct.unpack_from("<HHIIIIIHHHHHH", data, 16)

    if e_machine != 40:  # EM_ARM
        raise SystemExit(f"Expected EM_ARM (40), got {e_machine}")

    # Find PT_LOAD span
    min_vaddr = None
    max_vaddr = 0
    loads = []
    for i in range(e_phnum):
        p_type, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_flags, p_align = \
            struct.unpack_from("<IIIIIIII", data, e_phoff + i * e_phentsize)
        if p_type == PT_LOAD:
            loads.append((p_offset, p_vaddr, p_filesz, p_memsz))
            if min_vaddr is None or p_vaddr < min_vaddr:
                min_vaddr = p_vaddr
            end = p_vaddr + p_memsz
            if end > max_vaddr:
                max_vaddr = end

    if min_vaddr is None or min_vaddr != 0:
        raise SystemExit(f"Expected PT_LOAD base 0x0, got {min_vaddr}")

    image_filesz = max(v + fs for (_, v, fs, _) in loads)
    image_memsz = max_vaddr
    image = bytearray(image_filesz)
    for p_offset, p_vaddr, p_filesz, _ in loads:
        if p_filesz > 0:
            image[p_vaddr:p_vaddr + p_filesz] = data[p_offset:p_offset + p_filesz]

    # Parse section headers
    shdrs = []
    for i in range(e_shnum):
        sh = struct.unpack_from("<IIIIIIIIII", data, e_shoff + i * e_shentsize)
        shdrs.append(sh)

    # Load symbol table (for skipping undefined weak symbols and locating
    # linker-generated ARM->Thumb veneers whose literal pool lacks R_ARM_ABS32).
    symtab = None
    strtab_data = b""
    for sh in shdrs:
        sh_type, _, _, sh_offset, sh_size, sh_link, _, _, sh_entsize = sh[1:]
        if sh_type == SHT_SYMTAB and sh_entsize >= 16:
            symtab = (sh_offset, sh_size, sh_entsize)
            if sh_link < len(shdrs):
                str_off = shdrs[sh_link][4]
                str_sz = shdrs[sh_link][5]
                strtab_data = data[str_off:str_off + str_sz]
            break

    def is_undef_sym(sym_idx: int) -> bool:
        if symtab is None or sym_idx == 0:
            return False
        off, sz, ent = symtab
        pos = off + sym_idx * ent
        if pos + 16 > len(data):
            return False
        st_shndx = struct.unpack_from("<H", data, pos + 14)[0]
        return st_shndx == SHN_UNDEF

    relocs = []
    reloc_offsets = set()
    counts = {COSC_REL_ABS32: 0, COSC_REL_MOVT_ARM: 0, COSC_REL_MOVT_THUMB: 0}
    skipped_undef = 0
    veneer_count = 0

    for sh in shdrs:
        sh_name, sh_type, sh_flags, sh_addr, sh_offset, sh_size, sh_link, sh_info, sh_addralign, sh_entsize = sh
        if sh_type != SHT_REL or sh_info >= len(shdrs):
            continue
        target_sh = shdrs[sh_info]
        target_flags = target_sh[2]
        if not (target_flags & SHF_ALLOC):
            continue

        for off in range(sh_offset, sh_offset + sh_size, sh_entsize):
            r_offset, r_info = struct.unpack_from("<II", data, off)
            r_type = r_info & 0xFF
            r_sym = r_info >> 8
            if r_type in (R_ARM_ABS32, R_ARM_TARGET1):
                if is_undef_sym(r_sym):
                    skipped_undef += 1
                    continue
                if r_offset + 4 <= image_filesz and r_offset not in reloc_offsets:
                    relocs.append((r_offset, COSC_REL_ABS32))
                    reloc_offsets.add(r_offset)
                    counts[COSC_REL_ABS32] += 1
            elif r_type == R_ARM_MOVT_ABS:
                if is_undef_sym(r_sym):
                    skipped_undef += 1
                    continue
                if r_offset + 4 <= image_filesz and r_offset not in reloc_offsets:
                    relocs.append((r_offset, COSC_REL_MOVT_ARM))
                    reloc_offsets.add(r_offset)
                    counts[COSC_REL_MOVT_ARM] += 1
            elif r_type == R_ARM_THM_MOVT_ABS:
                if is_undef_sym(r_sym):
                    skipped_undef += 1
                    continue
                if r_offset + 4 <= image_filesz and r_offset not in reloc_offsets:
                    relocs.append((r_offset, COSC_REL_MOVT_THUMB))
                    reloc_offsets.add(r_offset)
                    counts[COSC_REL_MOVT_THUMB] += 1

    # Add missing relocations for linker-generated ARM->Thumb veneers:
    #   ldr pc, [pc, #-4]  (0xe51ff004)
    #   .word <thumb_target_addr>
    if symtab is not None and strtab_data:
        sym_off, sym_sz, sym_ent = symtab
        for pos in range(sym_off, sym_off + sym_sz, sym_ent):
            st_name, st_value, st_size, st_info, st_other, st_shndx = struct.unpack_from("<IIIBBH", data, pos)
            if st_shndx == SHN_UNDEF or st_size < 8 or st_name >= len(strtab_data):
                continue
            end_nm = strtab_data.find(b"\0", st_name)
            sym_name = strtab_data[st_name:end_nm].decode("ascii", errors="ignore")
            if not sym_name.endswith("_from_arm"):
                continue
            if st_value + 8 <= image_filesz:
                insn = struct.unpack_from("<I", image, st_value)[0]
                lit_off = st_value + 4
                if insn == 0xE51FF004 and lit_off not in reloc_offsets:
                    relocs.append((lit_off, COSC_REL_ABS32))
                    reloc_offsets.add(lit_off)
                    counts[COSC_REL_ABS32] += 1
                    veneer_count += 1

    # Add missing relocations for .got entries:
    # In ARM32 ET_EXEC --emit-relocs builds, GNU ld resolves R_ARM_GOT_BREL
    # into the .got section without emitting R_ARM_ABS32 for the populated
    # .got slots. Without relocating them, any core reading a vtable/function
    # pointer or global address through .got jumps into the kernel address space!
    got_count = 0
    if e_shstrndx < len(shdrs):
        shstr_off = shdrs[e_shstrndx][4]
        shstr_sz = shdrs[e_shstrndx][5]
        shstr_data = data[shstr_off:shstr_off + shstr_sz]
        for sh in shdrs:
            sh_name, sh_type, sh_flags, sh_addr, sh_offset, sh_size = sh[:6]
            if sh_name >= len(shstr_data):
                continue
            end_nm = shstr_data.find(b"\0", sh_name)
            sec_name = shstr_data[sh_name:end_nm].decode("ascii", errors="ignore")
            if sec_name != ".got":
                continue
            for off in range(sh_addr, sh_addr + sh_size, 4):
                if off + 4 > image_filesz or off in reloc_offsets:
                    continue
                val = struct.unpack_from("<I", image, off)[0]
                if 0 < val < image_memsz:
                    relocs.append((off, COSC_REL_ABS32))
                    reloc_offsets.add(off)
                    counts[COSC_REL_ABS32] += 1
                    got_count += 1

    # Header: magic(4) version(4) entry(4) filesz(4) memsz(4) reloc_count(4) reserved(8) = 32 bytes
    header = struct.pack(
        "<4sIIIIIQ",
        COSC_MAGIC,
        COSC_VERSION,
        e_entry,
        image_filesz,
        image_memsz,
        len(relocs),
        0,
    )

    rel_buf = bytearray()
    for r_off, r_kind in relocs:
        rel_buf += struct.pack("<I", (r_off & 0x3FFFFFFF) | ((r_kind & 0x3) << 30))

    with open(out_core_path, "wb") as f:
        f.write(header)
        f.write(image)
        f.write(rel_buf)

    total = len(header) + len(image) + len(rel_buf)
    print(
        f"Packed {out_core_path}: {total} bytes "
        f"(img={image_filesz}, mem={image_memsz}, "
        f"abs32={counts[COSC_REL_ABS32]}, movt_arm={counts[COSC_REL_MOVT_ARM]}, "
        f"movt_thm={counts[COSC_REL_MOVT_THUMB]}, veneers={veneer_count}, got={got_count}, skipped_undef={skipped_undef})"
    )


if __name__ == "__main__":
    if len(sys.argv) != 3:
        raise SystemExit("Usage: pack_core.py <input.elf> <output.core>")
    pack_core(sys.argv[1], sys.argv[2])
