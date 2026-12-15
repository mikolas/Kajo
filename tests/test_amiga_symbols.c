#include "../src/amiga/amiga_symbols.h"

#include <glib.h>
#include <glib/gstdio.h>
#include <string.h>

static void
push_be32(GByteArray *arr, uint32_t v)
{
  uint8_t b[4] = {
    (uint8_t)((v >> 24) & 0xFFu),
    (uint8_t)((v >> 16) & 0xFFu),
    (uint8_t)((v >> 8)  & 0xFFu),
    (uint8_t)(v & 0xFFu),
  };
  g_byte_array_append(arr, b, 4);
}

static void
test_hunk_symbol_debug_line_and_relocation(void)
{
  /* Build synthetic Amiga Hunk exe:
   * HUNK_HEADER (1 code hunk of 8 longs = 32 bytes)
   * HUNK_CODE (8 longs)
   * HUNK_SYMBOL (_start @ 0x0, _main @ 0x10)
   * HUNK_DEBUG "LINE" ("src/main.s", line 12@0x0, line 15@0x10, line 20@0x18)
   * HUNK_END */
  GByteArray *b = g_byte_array_new();
  push_be32(b, 0x000003F3u); /* HUNK_HEADER */
  push_be32(b, 0u);          /* no libs */
  push_be32(b, 1u);          /* table size */
  push_be32(b, 0u);          /* first */
  push_be32(b, 0u);          /* last */
  push_be32(b, 8u);          /* hunk 0 size = 8 longs */

  push_be32(b, 0x000003E9u); /* HUNK_CODE */
  push_be32(b, 8u);
  for (int i = 0; i < 8; i++) push_be32(b, 0x4E714E71u);

  push_be32(b, 0x000003F0u); /* HUNK_SYMBOL */
  push_be32(b, 2u);          /* "_start\0\0" = 8 bytes (2 longs) */
  g_byte_array_append(b, (const guint8 *)"_start\0\0", 8);
  push_be32(b, 0x00u);
  push_be32(b, 2u);          /* "_main\0\0\0" = 8 bytes (2 longs) */
  g_byte_array_append(b, (const guint8 *)"_main\0\0\0", 8);
  push_be32(b, 0x10u);
  push_be32(b, 0u);          /* end symbol table */

  push_be32(b, 0x000003F1u); /* HUNK_DEBUG */
  push_be32(b, 12u);         /* 12 longs */
  push_be32(b, 0u);          /* base offset */
  push_be32(b, 0x4C494E45u); /* "LINE" */
  push_be32(b, 3u);          /* "src/main.s\0\0" = 12 bytes (3 longs) */
  g_byte_array_append(b, (const guint8 *)"src/main.s\0\0", 12);
  push_be32(b, 12u); push_be32(b, 0x00u);
  push_be32(b, 15u); push_be32(b, 0x10u);
  push_be32(b, 20u); push_be32(b, 0x18u);

  push_be32(b, 0x000003F2u); /* HUNK_END */

  g_autoptr(GError) err = NULL;
  g_autofree char *tmp = g_dir_make_tmp("kajo-amiga-sym-XXXXXX", &err);
  g_autofree char *exe = g_build_filename(tmp, "demo.exe", NULL);
  g_assert_true(g_file_set_contents(exe, (const char *)b->data, (gssize)b->len, &err));
  g_byte_array_unref(b);

  AmigaSymbolTable *tbl = amiga_symbols_new();
  g_assert_true(amiga_symbols_load_hunk(tbl, exe, &err));
  g_assert_no_error(err);

  AmigaSegmentList sl = { .segments = g_ptr_array_new_with_free_func(g_free) };
  AmigaSegmentInfo *si = g_new0(AmigaSegmentInfo, 1);
  si->index = 0; si->address = 0x00020000u; si->size = 32;
  g_ptr_array_add(sl.segments, si);
  amiga_symbols_apply_segments(tbl, &sl);
  g_ptr_array_unref(sl.segments);

  const char *sym = NULL;
  uint32_t delta = 0;
  g_assert_true(amiga_symbols_resolve_addr(tbl, 0x00020014u, &sym, &delta));
  g_assert_cmpstr(sym, ==, "_main");
  g_assert_cmpuint(delta, ==, 4u);

  const char *file = NULL;
  uint32_t line = 0;
  g_assert_true(amiga_symbols_addr_to_line(tbl, 0x00020014u, &file, &line));
  g_assert_cmpstr(file, ==, "src/main.s");
  g_assert_cmpuint(line, ==, 15u);

  uint32_t saddr = 0, eaddr = 0;
  g_assert_true(amiga_symbols_line_to_addr(tbl, "main.s", 15, &saddr, &eaddr));
  g_assert_cmpuint(saddr, ==, 0x00020010u);
  g_assert_cmpuint(eaddr, ==, 0x00020018u);

  uint32_t main_addr = 0;
  g_assert_true(amiga_symbols_lookup_name(tbl, "_main", &main_addr));
  g_assert_cmpuint(main_addr, ==, 0x00020010u);

  amiga_symbols_free(tbl);

  /* Truncated Hunk error check */
  g_autofree char *bad = g_build_filename(tmp, "bad.exe", NULL);
  g_assert_true(g_file_set_contents(bad, "BAD!", 4, &err));
  AmigaSymbolTable *bt = amiga_symbols_new();
  g_assert_false(amiga_symbols_load_hunk(bt, bad, &err));
  g_clear_error(&err);
  amiga_symbols_free(bt);

  g_unlink(exe);
  g_unlink(bad);
  g_rmdir(tmp);
}

#ifdef HAVE_ELFUTILS
static void
test_elf_dwarf_loader(void)
{
  g_autoptr(GError) err = NULL;
  g_autofree char *tmp = g_dir_make_tmp("kajo-amiga-elf-XXXXXX", &err);
  g_autofree char *src = g_build_filename(tmp, "sample.c", NULL);
  g_autofree char *elf = g_build_filename(tmp, "sample.elf", NULL);
  g_assert_true(g_file_set_contents(
      src, "int helper(int x) { return x + 1; }\nint main(void) { return helper(2); }\n",
      -1, &err));

  g_autofree char *cmd = g_strdup_printf("cc -g -O0 %s -o %s", src, elf);
  int status = 0;
  g_assert_true(g_spawn_command_line_sync(cmd, NULL, NULL, &status, &err));
  g_assert_cmpint(status, ==, 0);

  AmigaSymbolTable *tbl = amiga_symbols_new();
  g_assert_true(amiga_symbols_load_elf(tbl, elf, &err));
  g_assert_no_error(err);

  uint32_t addr = 0;
  g_assert_true(amiga_symbols_lookup_name(tbl, "main", &addr));
  g_assert_cmpuint(addr, >, 0);
  g_assert_cmpuint(amiga_symbols_get_lines(tbl)->len, >=, 2);

  amiga_symbols_free(tbl);
  g_unlink(src);
  g_unlink(elf);
  g_rmdir(tmp);
}
#endif

static void
test_map_and_outlines(void)
{
  const char *asm_src =
      "  section code,code_c\n"
      "COLOR00 equ $dff180\n"
      "WAITBLIT macro\n"
      "  endm\n"
      "init_copper:\n"
      "  rts\n";
  g_autoptr(GPtrArray) a_out = amiga_symbols_extract_outline(asm_src, false);
  g_assert_cmpuint(a_out->len, ==, 4);

  const char *c_src =
      "static int helper(int x) {\n"
      "  if (x > 0) { return x; }\n"
      "  return 0;\n"
      "}\n"
      "void effect_loop(void) {\n"
      "}\n";
  g_autoptr(GPtrArray) c_out = amiga_symbols_extract_outline(c_src, true);
  g_assert_cmpuint(c_out->len, ==, 2);
  AmigaOutlineItem *f0 = g_ptr_array_index(c_out, 0);
  g_assert_cmpstr(f0->name, ==, "helper");

  g_autoptr(GError) err = NULL;
  g_autofree char *tmp = g_dir_make_tmp("kajo-amiga-map-XXXXXX", &err);
  g_autofree char *mp = g_build_filename(tmp, "demo.map", NULL);
  g_assert_true(g_file_set_contents(
      mp, " .text 0x00000000 0x40 obj/main.o\n  0x00000018   copper_init\n", -1, &err));
  AmigaSymbolTable *tbl = amiga_symbols_new();
  g_assert_true(amiga_symbols_load_map(tbl, mp, &err));
  uint32_t addr = 0;
  g_assert_true(amiga_symbols_lookup_name(tbl, "copper_init", &addr));
  g_assert_cmpuint(addr, ==, 0x18u);
  amiga_symbols_free(tbl);
  g_unlink(mp);
  g_rmdir(tmp);
}

static void
test_indexed_lookup_parity_and_clone(void)
{
  AmigaSymbolTable *tbl = amiga_symbols_new();

  /* Insert symbols unsorted with duplicate addresses across hunks */
  amiga_symbols_add_symbol(tbl, "late_fn", 0, 0x0080u, 16);
  amiga_symbols_add_symbol(tbl, "first_at_20", 0, 0x0020u, 8);
  amiga_symbols_add_symbol(tbl, "second_at_20", 0, 0x0020u, 8);
  amiga_symbols_add_symbol(tbl, "early_fn", 0, 0x0010u, 16);
  amiga_symbols_add_symbol(tbl, "hunk1_sym", 1, 0x0004u, 8);
  amiga_symbols_add_symbol(tbl, "third_at_20", 0, 0x0020u, 8);

  /* Address before first symbol */
  const char *name = NULL;
  uint32_t delta = 0;
  g_assert_false(amiga_symbols_resolve_addr(tbl, 0x0002u, &name, &delta));

  /* Duplicate address must preserve insertion-order tie-breaking */
  g_assert_true(amiga_symbols_resolve_addr(tbl, 0x0020u, &name, &delta));
  g_assert_cmpstr(name, ==, "first_at_20");
  g_assert_cmpuint(delta, ==, 0u);

  g_assert_true(amiga_symbols_resolve_addr(tbl, 0x0026u, &name, &delta));
  g_assert_cmpstr(name, ==, "first_at_20");
  g_assert_cmpuint(delta, ==, 6u);

  /* Unsorted line entries + finalize + lookup */
  amiga_symbols_add_line(tbl, "main.c", 30, 0, 0x0040u);
  amiga_symbols_add_line(tbl, "main.c", 10, 0, 0x0010u);
  amiga_symbols_add_line(tbl, "main.c", 20, 0, 0x0020u);
  amiga_symbols_finalize_line_ranges(tbl);

  const char *file = NULL;
  uint32_t line = 0;
  g_assert_false(amiga_symbols_addr_to_line(tbl, 0x000Eu, &file, &line));
  g_assert_true(amiga_symbols_addr_to_line(tbl, 0x0014u, &file, &line));
  g_assert_cmpstr(file, ==, "main.c");
  g_assert_cmpuint(line, ==, 10u);
  g_assert_true(amiga_symbols_addr_to_line(tbl, 0x002Eu, &file, &line));
  g_assert_cmpuint(line, ==, 20u);

  /* Relocate segments and verify index rebuilds cleanly */
  AmigaSegmentList sl = { .segments = g_ptr_array_new_with_free_func(g_free) };
  AmigaSegmentInfo *s0 = g_new0(AmigaSegmentInfo, 1);
  s0->index = 0; s0->address = 0x00040000u; s0->size = 0x200u;
  AmigaSegmentInfo *s1 = g_new0(AmigaSegmentInfo, 1);
  s1->index = 1; s1->address = 0x00050000u; s1->size = 0x200u;
  g_ptr_array_add(sl.segments, s0);
  g_ptr_array_add(sl.segments, s1);
  amiga_symbols_apply_segments(tbl, &sl);
  g_ptr_array_unref(sl.segments);

  g_assert_true(amiga_symbols_resolve_addr(tbl, 0x00040024u, &name, &delta));
  g_assert_cmpstr(name, ==, "first_at_20");
  g_assert_cmpuint(delta, ==, 4u);

  g_assert_true(amiga_symbols_resolve_addr(tbl, 0x00050008u, &name, &delta));
  g_assert_cmpstr(name, ==, "hunk1_sym");
  g_assert_cmpuint(delta, ==, 4u);

  g_assert_true(amiga_symbols_addr_to_line(tbl, 0x00040024u, &file, &line));
  g_assert_cmpuint(line, ==, 20u);

  /* Clone produces an independent immutable indexed snapshot */
  AmigaSymbolTable *snap = amiga_symbols_clone(tbl);
  g_assert_nonnull(snap);
  amiga_symbols_add_symbol(tbl, "mutated_only_in_orig", 0, 0x0024u, 4);
  amiga_symbols_free(tbl);

  g_assert_true(amiga_symbols_resolve_addr(snap, 0x00040024u, &name, &delta));
  g_assert_cmpstr(name, ==, "first_at_20");
  g_assert_cmpuint(delta, ==, 4u);
  g_assert_true(amiga_symbols_addr_to_line(snap, 0x00040024u, &file, &line));
  g_assert_cmpuint(line, ==, 20u);
  amiga_symbols_free(snap);
}

static void
test_symbol_resolve_benchmark_scaling(void)
{
  const struct {
    guint n_rows;
    guint n_syms;
  } cases[] = {
    { 20000u,  5000u },
    { 50000u, 10000u },
  };

  double ms_20k = 0.0;
  double ms_50k = 0.0;

  for (size_t c = 0; c < G_N_ELEMENTS(cases); c++) {
    guint n_rows = cases[c].n_rows;
    guint n_syms = cases[c].n_syms;
    AmigaSymbolTable *tbl = amiga_symbols_new();

    /* Insert symbols in scrambled order */
    for (guint i = 0; i < n_syms; i++) {
      guint perm = (i * 2654435761u) % n_syms;
      char sname[32];
      g_snprintf(sname, sizeof(sname), "sym_%05u", perm);
      amiga_symbols_add_symbol(tbl, sname, 0, perm * 16u, 16u);
    }

    /* Warm index build via clone (matches offline worker snapshot path) */
    AmigaSymbolTable *snap = amiga_symbols_clone(tbl);
    amiga_symbols_free(tbl);

    gint64 t0 = g_get_monotonic_time();
    guint resolved = 0;
    for (guint r = 0; r < n_rows; r++) {
      uint32_t addr = (r * 4u) % (n_syms * 16u) + 2u; /* non-exact address */
      const char *sname = NULL;
      uint32_t delta = 0;
      if (amiga_symbols_resolve_addr(snap, addr, &sname, &delta)) {
        resolved++;
      }
    }
    gint64 t1 = g_get_monotonic_time();
    double elapsed_ms = (double)(t1 - t0) / 1000.0;
    g_assert_cmpuint(resolved, ==, n_rows);
    g_test_message("Benchmark %u rows x %u symbols: %.2f ms", n_rows, n_syms, elapsed_ms);
    if (c == 0) ms_20k = elapsed_ms;
    else ms_50k = elapsed_ms;

    amiga_symbols_free(snap);
  }

  /* Verify sub-linear / O(R log S) scaling and fast absolute runtime */
  g_assert_cmpfloat(ms_50k, <, 100.0);
  if (ms_20k > 0.2) {
    g_assert_cmpfloat(ms_50k / ms_20k, <, 4.5);
  }
}

int
main(int argc, char **argv)
{
  g_test_init(&argc, &argv, NULL);
  g_test_add_func("/amiga/symbols/hunk-debug-line-and-relocation", test_hunk_symbol_debug_line_and_relocation);
#ifdef HAVE_ELFUTILS
  g_test_add_func("/amiga/symbols/elf-dwarf-loader", test_elf_dwarf_loader);
#endif
  g_test_add_func("/amiga/symbols/map-and-outlines", test_map_and_outlines);
  g_test_add_func("/amiga/symbols/indexed-lookup-parity-and-clone", test_indexed_lookup_parity_and_clone);
  g_test_add_func("/amiga/symbols/benchmark-scaling", test_symbol_resolve_benchmark_scaling);
  return g_test_run();
}
