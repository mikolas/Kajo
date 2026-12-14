#include "../src/amiga/amiga_disasm.h"
#include "../src/amiga/amiga_hunk_disasm.h"

#include <glib.h>
#include <glib/gstdio.h>
#include <string.h>

static void
test_disasm_parse_and_enrichment(void)
{
  const char *raw =
      "Segment 00 ($00020000)\n"
      "00020000 33fc 0f00 00df f180  move.w #$0f00,$00dff180\n"
      "00020008 4eae ff7c            jsr -$0084(a6) == $00f81234\n"
      "0002000c 66f2                 bne.b #$f2 == $00020000 (T)\n"
      "0002000e c300                 abcd d0,d1\n";

  AmigaSymbolTable *syms = amiga_symbols_new();
  amiga_symbols_add_symbol(syms, "start_loop", 0, 0x0u, 0);
  AmigaSegmentList sl = { .segments = g_ptr_array_new_with_free_func(g_free) };
  AmigaSegmentInfo *si = g_new0(AmigaSegmentInfo, 1);
  si->index = 0; si->address = 0x00020000u; si->size = 0x100u;
  g_ptr_array_add(sl.segments, si);
  amiga_symbols_apply_segments(syms, &sl);
  g_ptr_array_unref(sl.segments);

  g_autoptr(GPtrArray) rows = NULL;
  g_assert_true(amiga_disasm_parse(raw, syms, &rows));
  g_assert_cmpuint(rows->len, ==, 5);

  AmigaDisasmRow *r0 = g_ptr_array_index(rows, 0);
  g_assert_true(r0->is_header);

  AmigaDisasmRow *r1 = g_ptr_array_index(rows, 1);
  g_assert_false(r1->is_header);
  g_assert_cmpuint(r1->addr, ==, 0x00020000u);
  g_assert_cmpstr(r1->symbol_name, ==, "start_loop");
  g_assert_cmpstr(r1->mnemonic, ==, "move.w");
  g_assert_nonnull(r1->hw_reg_name);
  g_assert_nonnull(strstr(r1->hw_reg_name, "COLOR00"));
  g_assert_true(r1->cycles.has_cycles);

  AmigaDisasmRow *r2 = g_ptr_array_index(rows, 2);
  g_assert_cmpstr(r2->lvo_name, ==, "_LVOForbid");
  g_assert_true(r2->has_ea_value);
  g_assert_cmpuint(r2->ea_value, ==, 0x00F81234u);

  AmigaDisasmRow *r3 = g_ptr_array_index(rows, 3);
  g_assert_cmpint(r3->branch_taken, ==, 1);
  g_assert_true(r3->has_target_addr);
  g_assert_cmpuint(r3->target_addr, ==, 0x00020000u);

  AmigaDisasmRow *r4 = g_ptr_array_index(rows, 4);
  g_assert_cmpstr(r4->mnemonic, ==, "abcd");

  amiga_symbols_free(syms);
}

static void
append_be32(GByteArray *arr, uint32_t v)
{
  uint8_t b[4] = {
    (uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v
  };
  g_byte_array_append(arr, b, 4);
}

static void
test_mit_to_motorola_and_elf_objdump(void)
{
  g_autofree char *mn = NULL;
  g_autofree char *op = NULL;
  g_autofree char *hint = NULL;

  amiga_disasm_mit_to_motorola("moveml", "%d2-%d7/%a2-%fp,%sp@-", &mn, &op, &hint);
  g_assert_cmpstr(mn, ==, "movem.l");
  g_assert_cmpstr(op, ==, "d2-d7/a2-a6,-(sp)");
  g_clear_pointer(&mn, g_free);
  g_clear_pointer(&op, g_free);

  amiga_disasm_mit_to_motorola("lea", "%pc@(40 <dh_jmptable>),%fp", &mn, &op, &hint);
  g_assert_cmpstr(mn, ==, "lea");
  g_assert_cmpstr(op, ==, "$40(pc),a6");
  g_assert_cmpstr(hint, ==, "dh_jmptable");
  g_clear_pointer(&mn, g_free);
  g_clear_pointer(&op, g_free);
  g_clear_pointer(&hint, g_free);

  const char *elf_txt =
      "/tmp/test.elf:     file format elf32-m68k\n"
      "\n"
      "Disassembly of section .text:\n"
      "\n"
      "00000000 <_start>:\n"
      "/tmp/demo.asm:25\n"
      "   0:\t48e7 3f3e      \tmoveml %d2-%d7/%a2-%fp,%sp@-\n"
      "   4:\t4bf9 00df f000 \tlea dff000 <CUSTOM>,%a5\n"
      "  1e:\t0839 0006 00bf \tbtst #6,bfe001 <CIAA>\n"
      "  24:\te001 \n"
      "  26:\t66f6           \tbnes 1e <_start+0x1e>\n";

  g_autoptr(GPtrArray) rows = NULL;
  g_assert_true(amiga_disasm_parse_objdump_elf(elf_txt, NULL, NULL, &rows));
  g_assert_cmpuint(rows->len, ==, 7);

  AmigaDisasmRow *src_hdr = g_ptr_array_index(rows, 2);
  g_assert_true(src_hdr->is_header);
  g_assert_cmpstr(src_hdr->source_file, ==, "/tmp/demo.asm");
  g_assert_cmpuint(src_hdr->source_line, ==, 25);

  AmigaDisasmRow *r_movem = g_ptr_array_index(rows, 3);
  g_assert_false(r_movem->is_header);
  g_assert_cmpstr(r_movem->mnemonic, ==, "movem.l");
  g_assert_true(r_movem->cycles.has_cycles);

  AmigaDisasmRow *r_lea = g_ptr_array_index(rows, 4);
  g_assert_cmpstr(r_lea->mnemonic, ==, "lea");
  g_assert_nonnull(r_lea->hw_reg_name);
  g_assert_nonnull(strstr(r_lea->hw_reg_name, "BLTDDAT"));

  /* Continuation line `24: e001` merged into `1e` instruction opcodes */
  AmigaDisasmRow *r_btst = g_ptr_array_index(rows, 5);
  g_assert_cmpuint(r_btst->addr, ==, 0x1Eu);
  g_assert_nonnull(strstr(r_btst->opcode_hex, "e001"));

  AmigaDisasmRow *r_bne = g_ptr_array_index(rows, 6);
  g_assert_cmpstr(r_bne->mnemonic, ==, "bne.s");
  g_assert_true(r_bne->has_target_addr);
  g_assert_cmpuint(r_bne->target_addr, ==, 0x1Eu);
}

static void
test_hunk_inspect_and_disasm_parser(void)
{
  /* Construct a synthetic 3-hunk binary: CODE (CHIP, 1 symbol, 1 line, 1 reloc), DATA, BSS */
  GByteArray *bin = g_byte_array_new();
  append_be32(bin, 0x000003F3u); /* HUNK_HEADER */
  append_be32(bin, 0u);          /* resident lib terminator */
  append_be32(bin, 3u);          /* table_size */
  append_be32(bin, 0u);          /* first */
  append_be32(bin, 2u);          /* last */
  append_be32(bin, (1u << 30) | 1u); /* Hunk 0: CHIP, 4 bytes */
  append_be32(bin, (1u << 30) | 1u); /* Hunk 1: CHIP, 4 bytes */
  append_be32(bin, 4u);              /* Hunk 2: BSS 16 bytes */

  /* Hunk 0: HUNK_CODE */
  append_be32(bin, 0x000003E9u);
  append_be32(bin, 1u);
  append_be32(bin, 0x4E754E71u); /* rts ; nop */
  /* HUNK_RELOC32 */
  append_be32(bin, 0x000003ECu);
  append_be32(bin, 1u); /* 1 reloc targeting Hunk 1 at offset 0 */
  append_be32(bin, 1u);
  append_be32(bin, 0u);
  append_be32(bin, 0u);
  /* HUNK_SYMBOL */
  append_be32(bin, 0x000003F0u);
  append_be32(bin, 1u);
  const uint8_t sname[4] = { 'm', 'a', 'i', 'n' };
  g_byte_array_append(bin, sname, 4);
  append_be32(bin, 0u);
  append_be32(bin, 0u);
  /* HUNK_DEBUG LINE */
  append_be32(bin, 0x000003F1u);
  append_be32(bin, 6u);          /* total longs: base(1)+LINE(1)+fnlong(1)+fn(1)+pair(2) = 6 */
  append_be32(bin, 0u);          /* base_off */
  append_be32(bin, 0x4C494E45u); /* "LINE" */
  append_be32(bin, 1u);
  const uint8_t fname[4] = { 'a', '.', 's', '\0' };
  g_byte_array_append(bin, fname, 4);
  append_be32(bin, 7u); /* line 7 */
  append_be32(bin, 0u); /* offset 0 */
  append_be32(bin, 0x000003F2u); /* HUNK_END */

  /* Hunk 1: HUNK_DATA */
  append_be32(bin, 0x000003EAu);
  append_be32(bin, 1u);
  append_be32(bin, 0x01800F00u);
  append_be32(bin, 0x000003F2u);

  /* Hunk 2: HUNK_BSS */
  append_be32(bin, 0x000003EBu);
  append_be32(bin, 4u);
  append_be32(bin, 0x000003F2u);

  g_autofree char *tmp_exe = NULL;
  int fd = g_file_open_tmp("kajo-test-hunk-XXXXXX.exe", &tmp_exe, NULL);
  g_assert_cmpint(fd, >=, 0);
  g_close(fd, NULL);
  g_assert_true(g_file_set_contents(tmp_exe, (const char *)bin->data, (gssize)bin->len, NULL));
  g_byte_array_unref(bin);

  AmigaHunkInfo *info = NULL;
  g_autoptr(GError) err = NULL;
  g_assert_true(amiga_hunk_inspect(tmp_exe, &info, &err));
  g_assert_no_error(err);
  g_assert_nonnull(info);
  g_assert_cmpuint(info->sections->len, ==, 3);

  AmigaHunkSection *s0 = g_ptr_array_index(info->sections, 0);
  g_assert_cmpint(s0->kind, ==, AMIGA_HUNK_KIND_CODE);
  g_assert_cmpint(s0->mem_flags, ==, AMIGA_HUNK_MEM_CHIP);
  g_assert_cmpuint(s0->relocs->len, ==, 1);
  g_assert_cmpuint(s0->symbols->len, ==, 1);
  g_assert_cmpuint(s0->lines->len, ==, 1);

  AmigaHunkSection *s1 = g_ptr_array_index(info->sections, 1);
  g_assert_cmpint(s1->kind, ==, AMIGA_HUNK_KIND_DATA);
  g_assert_cmpint(s1->mem_flags, ==, AMIGA_HUNK_MEM_CHIP);

  AmigaHunkSection *s2 = g_ptr_array_index(info->sections, 2);
  g_assert_cmpint(s2->kind, ==, AMIGA_HUNK_KIND_BSS);
  g_assert_cmpuint(s2->size_bytes, ==, 16);

  const char *sec_texts[3] = {
    "   0:\t4e75           \trts\n   2:\t4e71           \tnop\n",
    NULL,
    NULL
  };
  g_autoptr(GPtrArray) rows = NULL;
  g_assert_true(amiga_disasm_parse_objdump_hunk(info, sec_texts, 3, NULL, &rows));
  g_assert_cmpuint(rows->len, >=, 10);

  bool saw_line_hdr = false, saw_reloc = false, saw_dcw = false;
  for (guint i = 0; i < rows->len; i++) {
    AmigaDisasmRow *r = g_ptr_array_index(rows, i);
    if (r->is_header && r->source_file && r->source_line == 7) saw_line_hdr = true;
    if (!r->is_header && r->comment && strstr(r->comment, "reloc -> HUNK#1")) saw_reloc = true;
    if (!r->is_header && g_strcmp0(r->mnemonic, "dc.w") == 0) saw_dcw = true;
  }
  g_assert_true(saw_line_hdr);
  g_assert_true(saw_reloc);
  g_assert_true(saw_dcw);

  amiga_hunk_info_free(info);
  g_unlink(tmp_exe);
}

static void
test_hunk_unsorted_relocs_and_cancellable(void)
{
  /* Build a synthetic 2-hunk binary with unsorted relocs (0x10, 0x00) and unsorted symbols */
  GByteArray *bin = g_byte_array_new();
  append_be32(bin, 0x000003F3u); /* HUNK_HEADER */
  append_be32(bin, 0u);
  append_be32(bin, 2u);
  append_be32(bin, 0u);
  append_be32(bin, 1u);
  append_be32(bin, 6u); /* Hunk 0: 24 bytes */
  append_be32(bin, 1u); /* Hunk 1: 4 bytes */

  /* Hunk 0: CODE */
  append_be32(bin, 0x000003E9u);
  append_be32(bin, 6u);
  for (int i = 0; i < 6; i++) append_be32(bin, 0x4E714E71u);
  /* HUNK_RELOC32 with unsorted offsets: 0x10 then 0x00 */
  append_be32(bin, 0x000003ECu);
  append_be32(bin, 2u);
  append_be32(bin, 1u);
  append_be32(bin, 0x10u);
  append_be32(bin, 0x00u);
  append_be32(bin, 0u);
  /* HUNK_SYMBOL with unsorted offsets: target_fn @ 0x10, start_fn @ 0x00 */
  append_be32(bin, 0x000003F0u);
  append_be32(bin, 3u);
  g_byte_array_append(bin, (const guint8 *)"target_fn\0\0\0", 12);
  append_be32(bin, 0x10u);
  append_be32(bin, 2u);
  g_byte_array_append(bin, (const guint8 *)"start_fn", 8);
  append_be32(bin, 0x00u);
  append_be32(bin, 0u);
  append_be32(bin, 0x000003F2u); /* HUNK_END */

  /* Hunk 1: DATA */
  append_be32(bin, 0x000003EAu);
  append_be32(bin, 1u);
  append_be32(bin, 0x12345678u);
  append_be32(bin, 0x000003F2u);

  g_autofree char *tmp_exe = NULL;
  int fd = g_file_open_tmp("kajo-test-reloc-XXXXXX.exe", &tmp_exe, NULL);
  g_assert_cmpint(fd, >=, 0);
  g_close(fd, NULL);
  g_assert_true(g_file_set_contents(tmp_exe, (const char *)bin->data, (gssize)bin->len, NULL));
  g_byte_array_unref(bin);

  AmigaHunkInfo *info = NULL;
  g_autoptr(GError) err = NULL;
  g_assert_true(amiga_hunk_inspect(tmp_exe, &info, &err));
  g_assert_no_error(err);

  /* Verify relocs were sorted by offset */
  AmigaHunkSection *s0 = g_ptr_array_index(info->sections, 0);
  g_assert_cmpuint(s0->relocs->len, ==, 2);
  g_assert_cmpuint(g_array_index(s0->relocs, AmigaHunkReloc, 0).offset, ==, 0x00u);
  g_assert_cmpuint(g_array_index(s0->relocs, AmigaHunkReloc, 1).offset, ==, 0x10u);

  const char *sec_texts[2] = {
    "   0:\t4e71           \tnop\n"
    "   6:\t4eb9 0000 0010 \tjsr 10\n"
    "  10:\t4e75           \trts\n",
    NULL
  };
  g_autoptr(GPtrArray) rows = NULL;
  g_assert_true(amiga_disasm_parse_objdump_hunk(info, sec_texts, 2, NULL, &rows));

  bool saw_reloc_0 = false, saw_reloc_10 = false, saw_target_sym = false;
  for (guint i = 0; i < rows->len; i++) {
    AmigaDisasmRow *r = g_ptr_array_index(rows, i);
    if (!r->is_header && r->addr == 0x00u && r->comment && strstr(r->comment, "reloc -> HUNK#1")) {
      saw_reloc_0 = true;
    }
    if (!r->is_header && r->addr == 0x06u && r->comment && strstr(r->comment, "-> target_fn")) {
      saw_target_sym = true;
    }
    if (!r->is_header && r->addr == 0x10u && r->comment && strstr(r->comment, "reloc -> HUNK#1")) {
      saw_reloc_10 = true;
    }
  }
  g_assert_true(saw_reloc_0);
  g_assert_true(saw_reloc_10);
  g_assert_true(saw_target_sym);

  /* Verify GCancellable cleanly aborts ELF and Hunk parsing */
  g_autoptr(GCancellable) cancel = g_cancellable_new();
  g_cancellable_cancel(cancel);
  GPtrArray *cancelled_rows = NULL;
  g_assert_false(amiga_disasm_parse_objdump_hunk_cancellable(info, sec_texts, 2, NULL, cancel, &cancelled_rows));
  g_assert_null(cancelled_rows);
  g_assert_false(amiga_disasm_parse_objdump_elf_cancellable("   0:\t4e71\tnop\n", NULL, NULL, cancel, &cancelled_rows));
  g_assert_null(cancelled_rows);

  amiga_hunk_info_free(info);
  g_unlink(tmp_exe);
}

int
main(int argc, char **argv)
{
  g_test_init(&argc, &argv, NULL);
  g_test_add_func("/amiga/disasm/parse-and-enrichment", test_disasm_parse_and_enrichment);
  g_test_add_func("/amiga/disasm/mit-to-motorola-and-elf", test_mit_to_motorola_and_elf_objdump);
  g_test_add_func("/amiga/disasm/hunk-inspect-and-parse", test_hunk_inspect_and_disasm_parser);
  g_test_add_func("/amiga/disasm/hunk-unsorted-relocs-and-cancellable", test_hunk_unsorted_relocs_and_cancellable);
  return g_test_run();
}
