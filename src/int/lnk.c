/**
 * @author Sean Hobeck
 * @date 2026-12-24
 */
#define _GNU_SOURCE /*! needed for dl_iterate_phdr. */
#include "lnk.h"

/*! uses fprintf. */
#include <stdio.h>

/*! uses strcmp. */
#include <string.h>

/*! uses bool, true, false. */
#include <stdbool.h>

#ifdef TAPI_LINUX
/*! uses EM_..., ELF32/64_R_SYM/TYPE. */
#include <linux/elf.h>
#include <link.h>
#endif

/*! uses cs_insn, cs_disas. */
#include <capstone/capstone.h>

/*! uses elf_t, elf_parse, ... */
#include "elf.h"

/*! uses internal. */
#include "def.h"

/*! uses map_t, ... */
#include "map.h"

/*! uses sig_compare. */
#include "sig.h"

/* an internal list for all the plt entries. */
internal map_t* table;

#ifdef TAPI_LINUX
/* the elf base address. */
internal uintptr_t elf_address;

/* first object enumerated is the main program; dlpi_addr is its load bias. */
internal int
elf_baddrcb(struct dl_phdr_info* info, UNUSED size_t unused1, UNUSED void* unused2) {
    elf_address = info->dlpi_addr;
    return 1u; /* stop after first use. */
}

/**
 * @brief gather traversal info about the plt (procedural linkage table).
 *
 * @param mach the elf machine type.
 * @param addr the address of the first plt entry.
 * @param data the plt section data.
 * @param entry [out] plt entry size.
 * @param first [out] size of the first plt entry.
 */
internal void
elf_pltsz(elf_mach_t mach, uintptr_t addr, \
    uint8_t* data, uint64_t* entry, uint64_t* first) {
    switch (mach) {
        /* i386 and x86_64 are the same. */
        case EM_X86_64:
        case EM_386: {
            /* x86_64 plt0 can change apparently, not from what i have seen though.
             *  ref: https://groups.google.com/g/x86-64-abi/c/oi3i85b1uI0?pli=1. */
            *entry = *first = 16u;
            break;
        }
        /* aarch64 is 32 for plt0 and 16. */
        case EM_AARCH64: {
            *first = 32u;
            *entry = 16u;
            break;
        }
        case EM_ARM: {

            /* the only way we can detect plt sizes is by inspecting the first entry. */
            csh arm, thumb;
            cs_open(CS_ARCH_ARM, CS_MODE_ARM, &arm);
            cs_option(arm, CS_OPT_DETAIL, CS_OPT_ON);
            cs_open(CS_ARCH_ARM, CS_MODE_THUMB, &thumb);
            cs_option(thumb, CS_OPT_DETAIL, CS_OPT_ON);
            cs_insn* insn = 0x0, *tinsn = 0x0;
            size_t count = 0u, tcount = 0u;
            *first = 20u;

            /* disassemble the first 4 bytes for arm (checking for bx lr, nop), and then try arm-mode. */
            uintptr_t start = elf_address + addr + 20u;
            tcount = cs_disasm(thumb, data, 4u, start, 0u, &tinsn);
            count = cs_disasm(arm, data, 12u, start, 0u, &insn);
            if (tcount == 2u) {
                /* if bx lr, nop, then we are dealing with a 16-byte thumb entry. */
                if (sig_compare(ARMHF_PLT1, &tinsn[0]) && sig_compare(ARMHF_PLT2, &tinsn[1]))
                    *entry = 16u;
            }
            /* if we are matching the arm literal entry type (ldr, add, .word). */
            if (count == 2u) {
                if (sig_compare(ARM32L_PLT1, &insn[0]) && sig_compare(ARM32L_PLT2, &insn[1]))
                    *entry = 16u;
                else fprintf(stderr, "find_plt_sizes; unknown arm plt entry, doesn't match rare arm32 literal?");
            }
            else if (count == 3u) {
                if (sig_compare(ARM32_PLT1, &insn[0]) && \
                    sig_compare(ARM32_PLT2, &insn[1]) && \
                    sig_compare(ARM32_PLT3, &insn[2]))
                    *entry = 12u;
                else fprintf(stderr, "find_plt_sizes; unknown arm plt entry, doesn't match arm32?");
            }
            else fprintf(stderr, "find_plt_sizes; unknown arm plt entry, doesn't match thumb?");
            cs_close(&arm);
            cs_close(&thumb);
            cs_free(insn, count);
            cs_free(tinsn, tcount);
            break;
        }
        default:
            fprintf(stderr, "find_plt_sizes; unsupported arch.\n");
            break;
    }
};
#endif

/** @brief fill the hashmap corresponding a name of a procedure to its stub within the plt. */
void
lnk_init(void)
{
#ifdef TAPI_LINUX
    /* get the elf base address. */
    dl_iterate_phdr(elf_baddrcb, 0x0);
    table = map_make();

    /* get the elf structure for the current process. */
    elf_t* elf = elf_parse("/proc/self/exe");
    elf_shdr_t* plt = elf->spec_hdrs[ELF_SPC_PLT], \
        *rel = elf->spec_hdrs[ELF_SPC_REL];
    uint8_t* sym_data = elf->spec[ELF_SPC_SYM], \
        *str_data = elf->spec[ELF_SPC_STR], \
        *rel_data = elf->spec[ELF_SPC_REL], \
        *plt_data = elf->spec[ELF_SPC_PLT];
    uint64_t entry, first;
    elf_pltsz(elf->machine, plt->sh_addr, plt_data, &entry, &first);

    if (elf->class == ELF_CLASS_64) {
        elf64_rela_t* p_rel = (elf64_rela_t*)rel_data;
        elf64_sym_t* p_sym = (elf64_sym_t*)sym_data;
        size_t num_rel = rel->sh_size / rel->sh_entsize;

        /* are we iterating over plt.sec? if so, ignore plt0. */
        uintptr_t plt_address = plt->sh_addr;
        bool is_pltsec = !strcmp(".plt.sec", elf_shdr_name(elf, plt));

        /* iterate... */
        for (size_t i = 0u; i < num_rel; i++) {
            uint32_t sym_idx = ELF64_R_SYM(p_rel[i].r_info);
            if (sym_idx == 0) continue;

            /* calculate the name and addr for the symbol. */
            char* name = (char*)str_data + p_sym[sym_idx].st_name;
            if (!name || name[0] == '\0' || name[0] == '_') continue;
            if (strstr(name, "tapi_")) continue;

            uintptr_t offset = first + entry * i;
            if (is_pltsec) offset -= first;
            void* assoc_addr = (void*)(elf_address + plt_address + offset);
            map_push(table, name, assoc_addr);
        }
    }
    else if (elf->class == ELF_CLASS_32) {
        elf32_sym_t* p_sym = (elf32_sym_t*)sym_data;
        size_t num_rel = rel->sh_size / rel->sh_entsize;
        uintptr_t plt_address = plt->sh_addr;

        /* determine if we are using .rel.plt or .rela.plt */
        if (elf->is_rel) {
            elf32_rel_t* p_rel = (elf32_rel_t*)rel_data;
            for (size_t i = 0u; i < num_rel; i++) {
                uint32_t sym_idx = ELF32_R_SYM(p_rel[i].r_info);
                if (sym_idx == 0) continue;

                char* name = (char*)str_data + p_sym[sym_idx].st_name;
                if (!name || name[0] == '\0') continue;
                if (strstr(name, "tapi_")) continue;

                uintptr_t offset = first + entry * i;
                void* assoc_addr = (void*)(elf_address + plt_address + offset);
                if (!strcmp(name, "fopen64")) map_push(table, "fopen", assoc_addr);
                else if (!strcmp(name, "__time64")) map_push(table, "time", assoc_addr);
                else if (!strcmp(name, "open64")) map_push(table, "open", assoc_addr);
                else map_push(table, name, assoc_addr);
            }
        }
        else {
            elf32_rela_t* p_rel = (elf32_rela_t*)rel_data;
            for (size_t i = 0u; i < num_rel; i++) {
                uint32_t sym_idx = ELF32_R_SYM(p_rel[i].r_info);
                if (sym_idx == 0) continue;

                char* name = (char*)str_data + p_sym[sym_idx].st_name;
                if (!name || name[0] == '\0') continue;
                if (strstr(name, "tapi_")) continue;

                uintptr_t offset = first + entry * i;
                void* assoc_addr = (void*)(elf_address + plt_address + offset);
                if (!strcmp(name, "fopen64")) map_push(table, "fopen", assoc_addr);
                else if (!strcmp(name, "__time64")) map_push(table, "time", assoc_addr);
                else if (!strcmp(name, "open64")) map_push(table, "open", assoc_addr);
                else map_push(table, name, assoc_addr);
            }
        }
    }

    /* free everything. */
    elf_free(elf);
#elif defined(TAPI_WINDOWS)
    /* create the map. */
    table = map_make();

    /* get the base module, dos and nt headers. */
    PBYTE base_module = (PBYTE) GetModuleHandleA(0x0);
    PIMAGE_DOS_HEADER dos_header = (PIMAGE_DOS_HEADER)(base_module);
    PIMAGE_NT_HEADERS nt_header = (PIMAGE_NT_HEADERS)(base_module + dos_header->e_lfanew);
    IMAGE_DATA_DIRECTORY directory = nt_header->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!directory.VirtualAddress) {
        /* NOLINTNEXTLINE */
        fprintf_s(stderr, "tapi, lnk_init; could not resolve iat virtual address\n");
        return;
    }

    /* iterate... */
    PIMAGE_IMPORT_DESCRIPTOR desc_iter = (PIMAGE_IMPORT_DESCRIPTOR)(base_module + directory.VirtualAddress);
    for (; desc_iter->Name; ++desc_iter) {
        /* we need to calculate the original thunk address, sometimes desc_iter->FirstThunk == 0. */
        PIMAGE_THUNK_DATA thunk_orig = (PIMAGE_THUNK_DATA)(base_module + desc_iter->OriginalFirstThunk),
            thunk_first = (PIMAGE_THUNK_DATA)(base_module + desc_iter->FirstThunk);
        if (!thunk_orig) thunk_orig = thunk_first;
        for (; thunk_orig->u1.AddressOfData; ++thunk_orig, ++thunk_first) {
            if (IMAGE_SNAP_BY_ORDINAL(thunk_orig->u1.Ordinal)) /* ordinal number instead of fun name. */
                continue;
            PIMAGE_IMPORT_BY_NAME import = (PIMAGE_IMPORT_BY_NAME)(base_module + thunk_orig->u1.AddressOfData);
            map_push(table, import->Name, &thunk_first->u1.Function);
        }
    }
#elif defined(TAPI_UNIX)
#error "tapi does not support macos/apple for automock resolving."
#endif
};

/**
 * @brief resolve a library/system call's plt stub address. this is done via searching through
 *  the processes elf/peb/mach-o headers to read through a generated plt table.
 *
 * @param name the name of the given library/system call.
 * @return an address corresponding to the plt stub function, or 0x0 o.w.
 */
void*
lnk_resolve(const char* name) {
    entry_t* entry = map_lookup(table, name);
    if (entry == 0x0)
        return 0x0;
    return entry->value;
};

#ifdef TAPI_WINDOWS
/*! uses get_arch. */
#include "arch.h"

/**
 * @brief quickly resolve a windows thunk.
 *
 * @param address the address of the thunk.
 * @return the actual address of what is being called at the thunk.
 */
void*
lnk_qr_thunk(void* address) {
    /* to resolve these incremental thunks, we simply evaluate the address of the jmp. */
    csh handle;
    arch_t arch = get_arch(); /* we don't need to worry about arm32th (thank god). */
    cs_open(arch.arch, arch.mode, &handle);
    cs_option(handle, CS_OPT_DETAIL, CS_OPT_ON);
    cs_insn* insn = cs_malloc(handle);
    if (!insn) {
        cs_close(&handle);
        /* NOLINTNEXTLINE */
        fprintf(stderr, "lnk_qr_thunk; cs_malloc failed; could not allocate memory for "
            "instructions.");
        return 0;
    }
    
    /* disassemble just the jump (e9 rel32). */
    const uint8_t* bytes = (uint8_t*)address;
    cs_disasm(handle, bytes, 5u, (uintptr_t)address, 1u, &insn);
    if (!insn->op_str) return 0x0;
    uintptr_t value = strtoll((char*)(insn->op_str + 2u), 0x0, 16u);
    return value;
};
#endif  

/** @brief clean up the internal table. */
void
lnk_cleanup(void) {
    map_cleanup(table);
};
