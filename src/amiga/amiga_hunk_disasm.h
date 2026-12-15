#ifndef KAJO_AMIGA_HUNK_DISASM_H
#define KAJO_AMIGA_HUNK_DISASM_H

/* Pure GTK-free Amiga Hunk binary inspector and offline ELF / Hunk objdump
 * disassembly parser (MIT -> Motorola 68000 conversion, section summaries,
 * HUNK_RELOC32 / HUNK_SYMBOL / HUNK_DEBUG annotations, cycle timing). */

#include "amiga_disasm.h"
#include "amiga_symbols.h"
#include <gio/gio.h>
#include <glib.h>
#include <stdbool.h>
#include <stdint.h>

G_BEGIN_DECLS

typedef enum {
  AMIGA_HUNK_MEM_ANY  = 0,
  AMIGA_HUNK_MEM_CHIP = 1,
  AMIGA_HUNK_MEM_FAST = 2,
} AmigaHunkMemFlags;

typedef enum {
  AMIGA_HUNK_KIND_CODE = 0,
  AMIGA_HUNK_KIND_DATA,
  AMIGA_HUNK_KIND_BSS,
} AmigaHunkKind;

typedef struct {
  uint32_t offset;
  uint32_t target_hunk;
} AmigaHunkReloc;

typedef struct {
  char     *name;
  uint32_t  offset;
} AmigaHunkSym;

typedef struct {
  char     *file;
  uint32_t  line;
  uint32_t  offset;
} AmigaHunkLine;

typedef struct {
  uint32_t          index;
  AmigaHunkKind     kind;
  AmigaHunkMemFlags mem_flags;
  uint32_t          size_bytes;
  char             *name;      /* optional HUNK_NAME */
  uint8_t          *data;      /* raw CODE or DATA bytes */
  gsize             data_len;
  GArray           *relocs;    /* AmigaHunkReloc */
  GPtrArray        *symbols;   /* AmigaHunkSym* */
  GPtrArray        *lines;     /* AmigaHunkLine* */
} AmigaHunkSection;

typedef struct {
  char      *path;
  uint32_t   first_hunk;
  uint32_t   last_hunk;
  GPtrArray *sections; /* AmigaHunkSection* */
} AmigaHunkInfo;

void amiga_hunk_info_free(AmigaHunkInfo *info);

const char *amiga_hunk_kind_name(AmigaHunkKind kind);
const char *amiga_hunk_mem_name(AmigaHunkMemFlags mem);

/* Parses an AmigaDOS Hunk executable ($000003F3 HUNK_HEADER). Returns false with
 * `error` populated if unreadable, invalid magic, or malformed/truncated. */
bool amiga_hunk_inspect(const char     *exe_path,
                        AmigaHunkInfo **out_info,
                        GError        **error);

/* Converts GNU m68k objdump MIT syntax (`moveml`, `%sp@-`, `%fp`, `%pc@(...)`)
 * into idiomatic Motorola 68000 syntax (`movem.l`, `-(sp)`, `a6`, `...(pc)`). */
void amiga_disasm_mit_to_motorola(const char *mit_mnem,
                                  const char *mit_ops,
                                  char      **out_mnem,
                                  char      **out_ops,
                                  char      **out_sym_hint);

/* Parses `m68k-amiga-elf-objdump --disassemble -l` output (optionally
 * prepending Hunk layout headers if `hunk_info` is non-NULL). */
bool amiga_disasm_parse_objdump_elf(const char             *objdump_text,
                                    const AmigaHunkInfo    *hunk_info,
                                    const AmigaSymbolTable *syms,
                                    GPtrArray             **out_rows);

bool amiga_disasm_parse_objdump_elf_cancellable(const char             *objdump_text,
                                                const AmigaHunkInfo    *hunk_info,
                                                const AmigaSymbolTable *syms,
                                                GCancellable           *cancellable,
                                                GPtrArray             **out_rows);

/* Parses raw-binary `m68k-amiga-elf-objdump -D -b binary -m m68k:68000`
 * per-section output alongside `hunk_info` metadata (`section_objdump_texts[i]`
 * corresponds to `hunk_info->sections[i]`; DATA/BSS/unmatched CODE hunks work
 * even when NULL). */
bool amiga_disasm_parse_objdump_hunk(const AmigaHunkInfo  *hunk_info,
                                     const char *const    *section_objdump_texts,
                                     guint                 n_sections,
                                     const AmigaSymbolTable *syms,
                                     GPtrArray           **out_rows);

bool amiga_disasm_parse_objdump_hunk_cancellable(const AmigaHunkInfo    *hunk_info,
                                                 const char *const      *section_objdump_texts,
                                                 guint                   n_sections,
                                                 const AmigaSymbolTable *syms,
                                                 GCancellable           *cancellable,
                                                 GPtrArray             **out_rows);

G_END_DECLS

#endif /* KAJO_AMIGA_HUNK_DISASM_H */
