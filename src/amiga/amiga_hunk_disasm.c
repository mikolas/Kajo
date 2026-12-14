#include "amiga_hunk_disasm.h"

#include <ctype.h>
#include <gio/gio.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void
hunk_sym_free(AmigaHunkSym *s)
{
  if (!s) return;
  g_free(s->name);
  g_free(s);
}

static void
hunk_line_free(AmigaHunkLine *l)
{
  if (!l) return;
  g_free(l->file);
  g_free(l);
}

static void
hunk_section_free(AmigaHunkSection *sec)
{
  if (!sec) return;
  g_free(sec->name);
  g_free(sec->data);
  if (sec->relocs) g_array_unref(sec->relocs);
  if (sec->symbols) g_ptr_array_unref(sec->symbols);
  if (sec->lines) g_ptr_array_unref(sec->lines);
  g_free(sec);
}

void
amiga_hunk_info_free(AmigaHunkInfo *info)
{
  if (!info) return;
  g_free(info->path);
  if (info->sections) g_ptr_array_unref(info->sections);
  g_free(info);
}

const char *
amiga_hunk_kind_name(AmigaHunkKind kind)
{
  switch (kind) {
  case AMIGA_HUNK_KIND_CODE: return "CODE";
  case AMIGA_HUNK_KIND_DATA: return "DATA";
  case AMIGA_HUNK_KIND_BSS:  return "BSS";
  default:                   return "HUNK";
  }
}

const char *
amiga_hunk_mem_name(AmigaHunkMemFlags mem)
{
  switch (mem) {
  case AMIGA_HUNK_MEM_CHIP: return "MEMF_CHIP";
  case AMIGA_HUNK_MEM_FAST: return "MEMF_FAST";
  default:                  return "ANY";
  }
}

static bool
read_be32(const uint8_t *buf, gsize len, gsize *pos, uint32_t *out_val)
{
  if (*pos + 4u > len) return false;
  const uint8_t *p = buf + *pos;
  *out_val = ((uint32_t)p[0] << 24) |
             ((uint32_t)p[1] << 16) |
             ((uint32_t)p[2] << 8)  |
             (uint32_t)p[3];
  *pos += 4u;
  return true;
}

static bool
read_be16(const uint8_t *buf, gsize len, gsize *pos, uint16_t *out_val)
{
  if (*pos + 2u > len) return false;
  const uint8_t *p = buf + *pos;
  *out_val = (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
  *pos += 2u;
  return true;
}

static AmigaHunkSection *
get_or_make_section(AmigaHunkInfo *info, uint32_t hunk_idx)
{
  uint32_t rel = (hunk_idx >= info->first_hunk) ? (hunk_idx - info->first_hunk) : 0;
  if (rel < info->sections->len) {
    return g_ptr_array_index(info->sections, rel);
  }
  AmigaHunkSection *sec = g_new0(AmigaHunkSection, 1);
  sec->index = hunk_idx;
  sec->relocs = g_array_new(FALSE, FALSE, sizeof(AmigaHunkReloc));
  sec->symbols = g_ptr_array_new_with_free_func((GDestroyNotify)hunk_sym_free);
  sec->lines = g_ptr_array_new_with_free_func((GDestroyNotify)hunk_line_free);
  g_ptr_array_add(info->sections, sec);
  return sec;
}

static gint
cmp_hunk_reloc(gconstpointer a, gconstpointer b)
{
  const AmigaHunkReloc *x = a;
  const AmigaHunkReloc *y = b;
  if (x->offset != y->offset) return (x->offset < y->offset) ? -1 : 1;
  return (x->target_hunk < y->target_hunk) ? -1 : (x->target_hunk > y->target_hunk ? 1 : 0);
}

static gint
cmp_hunk_sym(gconstpointer a, gconstpointer b)
{
  const AmigaHunkSym *x = *(const AmigaHunkSym *const *)a;
  const AmigaHunkSym *y = *(const AmigaHunkSym *const *)b;
  return (x->offset < y->offset) ? -1 : (x->offset > y->offset) ? 1 : 0;
}

static gint
cmp_hunk_line(gconstpointer a, gconstpointer b)
{
  const AmigaHunkLine *x = *(const AmigaHunkLine *const *)a;
  const AmigaHunkLine *y = *(const AmigaHunkLine *const *)b;
  if (x->offset != y->offset) return (x->offset < y->offset) ? -1 : 1;
  return (x->line < y->line) ? -1 : (x->line > y->line) ? 1 : 0;
}

bool
amiga_hunk_inspect(const char     *exe_path,
                   AmigaHunkInfo **out_info,
                   GError        **error)
{
  if (!exe_path || !exe_path[0] || !out_info) {
    g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "Invalid Hunk path");
    return false;
  }
  *out_info = NULL;

  g_autofree char *raw = NULL;
  gsize len = 0;
  if (!g_file_get_contents(exe_path, &raw, &len, error)) return false;

  const uint8_t *buf = (const uint8_t *)raw;
  gsize pos = 0;
  uint32_t magic = 0;
  if (!read_be32(buf, len, &pos, &magic) || magic != 0x000003F3u) {
    g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                "Missing HUNK_HEADER ($000003F3) in '%s'", exe_path);
    return false;
  }

  for (;;) {
    uint32_t nlongs = 0;
    if (!read_be32(buf, len, &pos, &nlongs)) goto truncated;
    if (nlongs == 0) break;
    gsize skip = (gsize)nlongs * 4u;
    if (skip > len - pos) goto truncated;
    pos += skip;
  }

  uint32_t table_size = 0, first_hunk = 0, last_hunk = 0;
  if (!read_be32(buf, len, &pos, &table_size) ||
      !read_be32(buf, len, &pos, &first_hunk) ||
      !read_be32(buf, len, &pos, &last_hunk) ||
      last_hunk < first_hunk ||
      (last_hunk - first_hunk) > 1024u) {
    goto truncated;
  }

  AmigaHunkInfo *info = g_new0(AmigaHunkInfo, 1);
  info->path = g_strdup(exe_path);
  info->first_hunk = first_hunk;
  info->last_hunk = last_hunk;
  info->sections = g_ptr_array_new_with_free_func((GDestroyNotify)hunk_section_free);

  uint32_t nhunks = last_hunk - first_hunk + 1u;
  for (uint32_t i = 0; i < nhunks; i++) {
    uint32_t sz_raw = 0;
    if (!read_be32(buf, len, &pos, &sz_raw)) {
      amiga_hunk_info_free(info);
      goto truncated;
    }
    AmigaHunkMemFlags mflags = AMIGA_HUNK_MEM_ANY;
    uint32_t mtag = sz_raw >> 30;
    if (mtag == 1u) mflags = AMIGA_HUNK_MEM_CHIP;
    else if (mtag == 2u) mflags = AMIGA_HUNK_MEM_FAST;
    else if (mtag == 3u) {
      uint32_t ext = 0;
      if (!read_be32(buf, len, &pos, &ext)) {
        amiga_hunk_info_free(info);
        goto truncated;
      }
      if (ext & (1u << 1)) mflags = AMIGA_HUNK_MEM_CHIP;
      else if (ext & (1u << 2)) mflags = AMIGA_HUNK_MEM_FAST;
    }

    AmigaHunkSection *sec = g_new0(AmigaHunkSection, 1);
    sec->index = first_hunk + i;
    sec->mem_flags = mflags;
    sec->size_bytes = (sz_raw & 0x3FFFFFFFu) * 4u;
    sec->relocs = g_array_new(FALSE, FALSE, sizeof(AmigaHunkReloc));
    sec->symbols = g_ptr_array_new_with_free_func((GDestroyNotify)hunk_sym_free);
    sec->lines = g_ptr_array_new_with_free_func((GDestroyNotify)hunk_line_free);
    g_ptr_array_add(info->sections, sec);
  }

  uint32_t cur_hunk = first_hunk;
  while (pos < len) {
    uint32_t htype_raw = 0;
    if (!read_be32(buf, len, &pos, &htype_raw)) {
      amiga_hunk_info_free(info);
      goto truncated;
    }
    uint32_t htype = htype_raw & 0x0000FFFFu;

    if (htype == 0x03E8u) { /* HUNK_NAME */
      uint32_t nlongs = 0;
      if (!read_be32(buf, len, &pos, &nlongs)) { amiga_hunk_info_free(info); goto truncated; }
      gsize bytes = (gsize)nlongs * 4u;
      if (bytes > len - pos) { amiga_hunk_info_free(info); goto truncated; }
      AmigaHunkSection *sec = get_or_make_section(info, cur_hunk);
      g_free(sec->name);
      sec->name = g_strndup((const char *)(buf + pos), bytes);
      pos += bytes;
    } else if (htype == 0x03E9u || htype == 0x03EAu) { /* HUNK_CODE / HUNK_DATA */
      uint32_t nlongs = 0;
      if (!read_be32(buf, len, &pos, &nlongs)) { amiga_hunk_info_free(info); goto truncated; }
      gsize bytes = (gsize)nlongs * 4u;
      if (bytes > len - pos) { amiga_hunk_info_free(info); goto truncated; }
      AmigaHunkSection *sec = get_or_make_section(info, cur_hunk);
      sec->kind = (htype == 0x03E9u) ? AMIGA_HUNK_KIND_CODE : AMIGA_HUNK_KIND_DATA;
      if (sec->size_bytes == 0) sec->size_bytes = (uint32_t)bytes;
      g_free(sec->data);
      sec->data = (bytes > 0) ? g_memdup2(buf + pos, bytes) : NULL;
      sec->data_len = bytes;
      pos += bytes;
    } else if (htype == 0x03EBu) { /* HUNK_BSS */
      uint32_t nlongs = 0;
      if (!read_be32(buf, len, &pos, &nlongs)) { amiga_hunk_info_free(info); goto truncated; }
      AmigaHunkSection *sec = get_or_make_section(info, cur_hunk);
      sec->kind = AMIGA_HUNK_KIND_BSS;
      if (sec->size_bytes == 0) sec->size_bytes = (nlongs & 0x3FFFFFFFu) * 4u;
    } else if (htype == 0x03ECu || htype == 0x03F7u) { /* HUNK_RELOC32 / HUNK_DREL32 */
      AmigaHunkSection *sec = get_or_make_section(info, cur_hunk);
      for (;;) {
        uint32_t count = 0;
        if (!read_be32(buf, len, &pos, &count)) { amiga_hunk_info_free(info); goto truncated; }
        if (count == 0) break;
        uint32_t target_hunk = 0;
        if (!read_be32(buf, len, &pos, &target_hunk)) { amiga_hunk_info_free(info); goto truncated; }
        if ((gsize)count * 4u > len - pos) { amiga_hunk_info_free(info); goto truncated; }
        for (uint32_t r = 0; r < count; r++) {
          uint32_t off = 0;
          if (!read_be32(buf, len, &pos, &off)) { amiga_hunk_info_free(info); goto truncated; }
          AmigaHunkReloc rel = { .offset = off, .target_hunk = target_hunk };
          g_array_append_val(sec->relocs, rel);
        }
      }
    } else if (htype == 0x03FCu) { /* HUNK_RELOC32SHORT */
      AmigaHunkSection *sec = get_or_make_section(info, cur_hunk);
      gsize start_pos = pos;
      for (;;) {
        uint16_t count = 0;
        if (!read_be16(buf, len, &pos, &count)) { amiga_hunk_info_free(info); goto truncated; }
        if (count == 0) break;
        uint16_t target_hunk = 0;
        if (!read_be16(buf, len, &pos, &target_hunk)) { amiga_hunk_info_free(info); goto truncated; }
        if ((gsize)count * 2u > len - pos) { amiga_hunk_info_free(info); goto truncated; }
        for (uint16_t r = 0; r < count; r++) {
          uint16_t off = 0;
          if (!read_be16(buf, len, &pos, &off)) { amiga_hunk_info_free(info); goto truncated; }
          AmigaHunkReloc rel = { .offset = off, .target_hunk = target_hunk };
          g_array_append_val(sec->relocs, rel);
        }
      }
      if ((pos - start_pos) & 2u) {
        if (pos + 2u > len) { amiga_hunk_info_free(info); goto truncated; }
        pos += 2u;
      }
    } else if (htype == 0x03F0u) { /* HUNK_SYMBOL */
      AmigaHunkSection *sec = get_or_make_section(info, cur_hunk);
      for (;;) {
        uint32_t nlongs = 0;
        if (!read_be32(buf, len, &pos, &nlongs)) { amiga_hunk_info_free(info); goto truncated; }
        if (nlongs == 0) break;
        gsize nbytes = (gsize)nlongs * 4u;
        if (nbytes > len - pos || (len - pos - nbytes) < 4u) {
          amiga_hunk_info_free(info);
          goto truncated;
        }
        AmigaHunkSym *hs = g_new0(AmigaHunkSym, 1);
        hs->name = g_strndup((const char *)(buf + pos), nbytes);
        pos += nbytes;
        uint32_t off = 0;
        if (!read_be32(buf, len, &pos, &off)) {
          hunk_sym_free(hs);
          amiga_hunk_info_free(info);
          goto truncated;
        }
        hs->offset = off;
        g_ptr_array_add(sec->symbols, hs);
      }
    } else if (htype == 0x03F1u) { /* HUNK_DEBUG */
      uint32_t nlongs = 0;
      if (!read_be32(buf, len, &pos, &nlongs)) { amiga_hunk_info_free(info); goto truncated; }
      gsize dbytes = (gsize)nlongs * 4u;
      if (dbytes > len - pos) { amiga_hunk_info_free(info); goto truncated; }
      gsize end = pos + dbytes;
      if (nlongs >= 3) {
        gsize dp = pos;
        uint32_t base_off = 0, tag = 0, fn_longs = 0;
        if (read_be32(buf, end, &dp, &base_off) &&
            read_be32(buf, end, &dp, &tag) &&
            tag == 0x4C494E45u /* "LINE" */ &&
            read_be32(buf, end, &dp, &fn_longs)) {
          gsize fn_bytes = (gsize)fn_longs * 4u;
          if (fn_bytes <= end - dp) {
            g_autofree char *fname = g_strndup((const char *)(buf + dp), fn_bytes);
            dp += fn_bytes;
            AmigaHunkSection *sec = get_or_make_section(info, cur_hunk);
            while (dp + 8u <= end) {
              uint32_t ln = 0, loff = 0;
              if (!read_be32(buf, end, &dp, &ln) || !read_be32(buf, end, &dp, &loff)) break;
              AmigaHunkLine *hl = g_new0(AmigaHunkLine, 1);
              hl->file = g_strdup(fname);
              hl->line = ln & 0x00FFFFFFu;
              hl->offset = base_off + loff;
              g_ptr_array_add(sec->lines, hl);
            }
          }
        }
      }
      pos = end;
    } else if (htype == 0x03F2u) { /* HUNK_END */
      cur_hunk++;
    } else {
      g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                  "Unsupported hunk type $%04X in '%s'", htype, exe_path);
      amiga_hunk_info_free(info);
      return false;
    }
  }

  for (guint i = 0; i < info->sections->len; i++) {
    AmigaHunkSection *sec = g_ptr_array_index(info->sections, i);
    if (sec->relocs && sec->relocs->len > 1) {
      g_array_sort(sec->relocs, cmp_hunk_reloc);
    }
    if (sec->symbols && sec->symbols->len > 1) {
      g_ptr_array_sort(sec->symbols, cmp_hunk_sym);
    }
    if (sec->lines && sec->lines->len > 1) {
      g_ptr_array_sort(sec->lines, cmp_hunk_line);
    }
  }

  *out_info = info;
  return true;

truncated:
  g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
              "Truncated Hunk binary '%s'", exe_path);
  return false;
}

/* MIT-to-Motorola mnemonic conversion: GNU objdump appends b/w/l (or s for short branch)
 * directly to the opcode stem (`movel`, `moveml`, `tstl`, `beqs`). */
static char *
convert_mit_mnemonic(const char *mit)
{
  if (!mit || !mit[0]) return g_strdup("");
  g_autofree char *low = g_ascii_strdown(mit, -1);
  if (strcmp(low, "dbra") == 0) return g_strdup("dbf");

  static const char *const k_unsuffixed[] = {
    "abcd", "sbcd", "nbcd", "moveq", "lea", "pea", "jsr", "jmp", "rts", "rte",
    "rtr", "nop", "reset", "illegal", "trap", "trapv", "stop", "swap", "exg",
    "btst", "bset", "bclr", "bchg", "tas", "chk", "link", "unlk", "mulu", "muls",
    "divu", "divs", "bra", "bsr", "bhi", "bls", "bcc", "bcs", "bne", "beq",
    "bvc", "bvs", "bpl", "bmi", "bge", "blt", "bgt", "ble", "dbf", "dbhi",
    "dbls", "dbcc", "dbcs", "dbne", "dbeq", "dbvc", "dbvs", "dbpl", "dbmi",
    "dbge", "dblt", "dbgt", "dble", "dbt", "st", "sf", "shi", "sls", "scc",
    "scs", "sne", "seq", "svc", "svs", "spl", "smi", "sge", "slt", "sgt", "sle"
  };
  for (size_t i = 0; i < G_N_ELEMENTS(k_unsuffixed); i++) {
    if (strcmp(low, k_unsuffixed[i]) == 0) return g_strdup(low);
  }

  size_t len = strlen(low);
  if (len >= 3) {
    char last = low[len - 1];
    g_autofree char *stem = g_strndup(low, len - 1);
    if (last == 's' && low[0] == 'b') {
      static const char *const k_branches[] = {
        "bra", "bsr", "bhi", "bls", "bcc", "bcs", "bne", "beq",
        "bvc", "bvs", "bpl", "bmi", "bge", "blt", "bgt", "ble"
      };
      for (size_t i = 0; i < G_N_ELEMENTS(k_branches); i++) {
        if (strcmp(stem, k_branches[i]) == 0) return g_strdup_printf("%s.s", stem);
      }
    }
    if (last == 'b' || last == 'w' || last == 'l') {
      static const char *const k_sized[] = {
        "move", "movea", "movem", "movep", "add", "adda", "addi", "addq", "addx",
        "sub", "suba", "subi", "subq", "subx", "cmp", "cmpa", "cmpi", "cmpm",
        "and", "andi", "or", "ori", "eor", "eori", "tst", "clr", "neg", "negx",
        "not", "ext", "extb", "asl", "asr", "lsl", "lsr", "rol", "ror", "roxl", "roxr",
        "bra", "bsr", "bhi", "bls", "bcc", "bcs", "bne", "beq",
        "bvc", "bvs", "bpl", "bmi", "bge", "blt", "bgt", "ble"
      };
      for (size_t i = 0; i < G_N_ELEMENTS(k_sized); i++) {
        if (strcmp(stem, k_sized[i]) == 0) return g_strdup_printf("%s.%c", stem, last);
      }
    }
  }
  return g_strdup(low);
}

static void
append_mit_token(GString *out, const char *tok, size_t tok_len)
{
  /* %fp -> a6 (Amiga library / frame convention in GNU objdump), strip % on regs */
  if (tok_len == 3 && tok[0] == '%' &&
      g_ascii_tolower(tok[1]) == 'f' && g_ascii_tolower(tok[2]) == 'p') {
    g_string_append(out, "a6");
    return;
  }
  if (tok_len >= 2 && tok[0] == '%') {
    g_string_append_len(out, tok + 1, (gssize)(tok_len - 1));
    return;
  }
  g_string_append_len(out, tok, (gssize)tok_len);
}

static bool
is_hex_span(const char *s, size_t n)
{
  if (n == 0) return false;
  for (size_t i = 0; i < n; i++) {
    if (!isxdigit((unsigned char)s[i])) return false;
  }
  return true;
}

void
amiga_disasm_mit_to_motorola(const char *mit_mnem,
                              const char *mit_ops,
                              char      **out_mnem,
                              char      **out_ops,
                              char      **out_sym_hint)
{
  if (out_mnem) *out_mnem = convert_mit_mnemonic(mit_mnem);
  if (out_sym_hint) *out_sym_hint = NULL;
  if (!out_ops) return;
  if (!mit_ops || !mit_ops[0]) {
    *out_ops = g_strdup("");
    return;
  }

  /* Strip `<sym>` annotations while capturing first one for comment column */
  g_autoptr(GString) sym_acc = g_string_new("");
  g_autoptr(GString) raw = g_string_new("");
  for (const char *p = mit_ops; *p; ) {
    if (*p == '<') {
      const char *gt = strchr(p + 1, '>');
      if (gt) {
        while (raw->len > 0 && raw->str[raw->len - 1] == ' ') {
          g_string_truncate(raw, raw->len - 1);
        }
        if (sym_acc->len > 0) g_string_append(sym_acc, ", ");
        g_string_append_len(sym_acc, p + 1, (gssize)(gt - (p + 1)));
        p = gt + 1;
        while (*p == ' ') p++;
        continue;
      }
    }
    g_string_append_c(raw, *p++);
  }
  g_strchomp(raw->str);
  raw->len = strlen(raw->str);

  g_autoptr(GString) out = g_string_new("");
  const char *p = raw->str;
  while (*p) {
    /* %reg@-(...) / %reg@+ / %reg@(inner) / %reg@ */
    if (*p == '%') {
      const char *rstart = p + 1;
      const char *rend = rstart;
      while (*rend && (isalnum((unsigned char)*rend))) rend++;
      if (*rend == '@') {
        size_t rlen = (size_t)(rend - rstart);
        bool is_fp = (rlen == 2 && g_ascii_strncasecmp(rstart, "fp", 2) == 0);
        const char *reg_name = is_fp ? "a6" : rstart;
        size_t reg_out_len = is_fp ? 2 : rlen;
        p = rend + 1;
        if (*p == '-') {
          p++;
          g_string_append(out, "-(");
          g_string_append_len(out, reg_name, (gssize)reg_out_len);
          g_string_append_c(out, ')');
        } else if (*p == '+') {
          p++;
          g_string_append_c(out, '(');
          g_string_append_len(out, reg_name, (gssize)reg_out_len);
          g_string_append(out, ")+");
        } else if (*p == '(') {
          p++;
          int depth = 1;
          const char *istart = p;
          while (*p && depth > 0) {
            if (*p == '(') depth++;
            else if (*p == ')') depth--;
            if (depth > 0) p++;
          }
          const char *iend = p;
          if (*p == ')') p++;
          /* Split inner at first comma if present: disp,idx:w -> disp(reg,idx.w) */
          const char *comma = NULL;
          for (const char *c = istart; c < iend; c++) {
            if (*c == ',') { comma = c; break; }
          }
          size_t disp_len = (size_t)((comma ? comma : iend) - istart);
          g_autofree char *disp = g_strstrip(g_strndup(istart, disp_len));
          if (strncmp(disp, "0x", 2) == 0 || strncmp(disp, "0X", 2) == 0) {
            g_string_append_printf(out, "$%s", disp + 2);
          } else if (strncmp(disp, "-0x", 3) == 0 || strncmp(disp, "-0X", 3) == 0) {
            g_string_append_printf(out, "-$%s", disp + 3);
          } else if (is_hex_span(disp, strlen(disp)) &&
                     (strlen(disp) >= 2 || is_fp || strncmp(rstart, "pc", 2) == 0)) {
            g_string_append_printf(out, "$%s", disp);
          } else if (disp[0]) {
            g_string_append(out, disp);
          }
          g_string_append_c(out, '(');
          g_string_append_len(out, reg_name, (gssize)reg_out_len);
          if (comma) {
            g_string_append_c(out, ',');
            for (const char *q = comma + 1; q < iend; q++) {
              if (*q == '%' && q + 2 < iend && g_ascii_strncasecmp(q + 1, "fp", 2) == 0) {
                g_string_append(out, "a6");
                q += 2;
              } else if (*q == '%') {
                continue;
              } else if (*q == ':') {
                g_string_append_c(out, '.');
              } else if (!isspace((unsigned char)*q)) {
                g_string_append_c(out, *q);
              }
            }
          }
          g_string_append_c(out, ')');
        } else {
          g_string_append_c(out, '(');
          g_string_append_len(out, reg_name, (gssize)reg_out_len);
          g_string_append_c(out, ')');
        }
        continue;
      }
      append_mit_token(out, p, (size_t)(rend - p));
      p = rend;
      continue;
    }

    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
      p += 2;
      g_string_append_c(out, '$');
      while (isxdigit((unsigned char)*p)) g_string_append_c(out, *p++);
      continue;
    }

    /* Standalone objdump hex address token (e.g. `dff000`, `144`, `bfe001`) */
    if (isxdigit((unsigned char)*p) &&
        (p == raw->str || p[-1] == ',' || p[-1] == '#' || p[-1] == ' ' || p[-1] == '-')) {
      const char *h = p;
      while (isxdigit((unsigned char)*h)) h++;
      size_t hlen = (size_t)(h - p);
      if ((*h == '\0' || *h == ',' || *h == ' ') && (p == raw->str || p[-1] != '#')) {
        bool has_alpha_hex = false;
        for (size_t k = 0; k < hlen; k++) {
          if (!isdigit((unsigned char)p[k])) { has_alpha_hex = true; break; }
        }
        if (has_alpha_hex || hlen >= 2 || (sym_acc->len > 0)) {
          g_string_append_c(out, '$');
          g_string_append_len(out, p, (gssize)hlen);
          p = h;
          continue;
        }
      }
    }

    g_string_append_c(out, *p++);
  }

  *out_ops = g_string_free(g_steal_pointer(&out), FALSE);
  g_strchomp(*out_ops);
  if (out_sym_hint && sym_acc->len > 0) {
    *out_sym_hint = g_string_free(g_steal_pointer(&sym_acc), FALSE);
  }
}

static void
append_hunk_summary_rows(const AmigaHunkInfo *hunk_info, GPtrArray *rows)
{
  if (!hunk_info || !hunk_info->sections || hunk_info->sections->len == 0) return;

  AmigaDisasmRow *top = g_new0(AmigaDisasmRow, 1);
  top->is_header = true;
  g_autofree char *bname = hunk_info->path ? g_path_get_basename(hunk_info->path) : g_strdup("binary");
  top->header_text = g_strdup_printf("══ HUNK LAYOUT: %s (%u hunk%s) ══",
                                     bname, hunk_info->sections->len,
                                     hunk_info->sections->len == 1 ? "" : "s");
  g_ptr_array_add(rows, top);

  for (guint i = 0; i < hunk_info->sections->len; i++) {
    const AmigaHunkSection *sec = g_ptr_array_index(hunk_info->sections, i);
    AmigaDisasmRow *hr = g_new0(AmigaDisasmRow, 1);
    hr->is_header = true;
    hr->header_text = g_strdup_printf(
        "  HUNK #%u  %-4s  [%-9s]  %u B · %u reloc%s · %u sym%s%s%s",
        sec->index,
        amiga_hunk_kind_name(sec->kind),
        amiga_hunk_mem_name(sec->mem_flags),
        sec->size_bytes,
        sec->relocs ? sec->relocs->len : 0u,
        (sec->relocs && sec->relocs->len == 1) ? "" : "s",
        sec->symbols ? sec->symbols->len : 0u,
        (sec->symbols && sec->symbols->len == 1) ? "" : "s",
        (sec->name && sec->name[0]) ? " · " : "",
        (sec->name && sec->name[0]) ? sec->name : "");
    g_ptr_array_add(rows, hr);
  }
}

static bool
parse_objdump_insn_line(const char *raw_line,
                        uint32_t   *out_addr,
                        char      **out_ophex,
                        char      **out_mnem,
                        char      **out_ops,
                        bool       *out_is_cont)
{
  if (!raw_line) return false;
  const char *p = raw_line;
  while (*p == ' ') p++;
  const char *astart = p;
  while (isxdigit((unsigned char)*p)) p++;
  if (p == astart || *p != ':') return false;

  uint32_t addr = (uint32_t)strtoul(astart, NULL, 16);
  p++;
  if (*p != '\t' && *p != ' ') return false;
  while (*p == '\t' || *p == ' ') p++;

  /* Read raw hex words until tab or >=2 consecutive spaces */
  const char *hex_start = p;
  const char *hex_end = hex_start;
  while (*hex_end && *hex_end != '\t') {
    if (hex_end[0] == ' ' && hex_end[1] == ' ') break;
    hex_end++;
  }
  g_autofree char *ophex = g_strstrip(g_strndup(hex_start, (gsize)(hex_end - hex_start)));
  p = hex_end;
  while (*p == '\t' || *p == ' ') p++;

  *out_addr = addr;
  *out_ophex = g_steal_pointer(&ophex);
  if (*p == '\0') {
    *out_is_cont = true;
    *out_mnem = NULL;
    *out_ops = NULL;
    return true;
  }

  *out_is_cont = false;
  const char *mstart = p;
  while (*p && !isspace((unsigned char)*p)) p++;
  *out_mnem = g_strndup(mstart, (gsize)(p - mstart));
  while (*p && isspace((unsigned char)*p)) p++;
  *out_ops = g_strdup(p);
  g_strchomp(*out_ops);
  return true;
}

static bool
parse_source_loc_line(const char *ln, char **out_file, uint32_t *out_line)
{
  const char *colon = strrchr(ln, ':');
  if (!colon || colon == ln || !isdigit((unsigned char)colon[1])) return false;
  /* Avoid matching Windows drive-less `hex:` lines; require digits only after last ':' */
  for (const char *d = colon + 1; *d; d++) {
    if (!isdigit((unsigned char)*d)) return false;
  }
  /* Also require a path separator or extension dot before ':' so `symbol:` doesn't match */
  g_autofree char *fpath = g_strndup(ln, (gsize)(colon - ln));
  if (!strchr(fpath, '/') && !strchr(fpath, '.')) return false;
  *out_file = g_steal_pointer(&fpath);
  *out_line = (uint32_t)strtoul(colon + 1, NULL, 10);
  return true;
}

bool
amiga_disasm_parse_objdump_elf_cancellable(const char             *objdump_text,
                                           const AmigaHunkInfo    *hunk_info,
                                           const AmigaSymbolTable *syms,
                                           GCancellable           *cancellable,
                                           GPtrArray             **out_rows)
{
  if (!objdump_text || !out_rows) return false;
  *out_rows = NULL;
  if (cancellable && g_cancellable_is_cancelled(cancellable)) return false;

  GPtrArray *rows = g_ptr_array_new_with_free_func((GDestroyNotify)amiga_disasm_row_free);
  append_hunk_summary_rows(hunk_info, rows);

  g_auto(GStrv) lines = g_strsplit(objdump_text, "\n", -1);
  AmigaDisasmRow *last_insn = NULL;
  for (int i = 0; lines[i] != NULL; i++) {
    if (cancellable && (i & 63) == 0 && g_cancellable_is_cancelled(cancellable)) {
      g_ptr_array_unref(rows);
      return false;
    }
    const char *raw = lines[i];
    g_autofree char *trimmed = g_strdup(raw);
    g_strstrip(trimmed);
    if (!trimmed[0]) continue;
    if (strstr(trimmed, ":     file format ") != NULL) continue;

    /* Symbol header line: `00000000 <_start>:` or function tag `_start():` */
    if (trimmed[strlen(trimmed) - 1] == ':') {
      last_insn = NULL;
      AmigaDisasmRow *hdr = g_new0(AmigaDisasmRow, 1);
      hdr->is_header = true;
      hdr->header_text = g_strdup(trimmed);
      g_ptr_array_add(rows, hdr);
      continue;
    }

    char *sfile = NULL;
    uint32_t sline = 0;
    if (parse_source_loc_line(trimmed, &sfile, &sline)) {
      last_insn = NULL;
      AmigaDisasmRow *hdr = g_new0(AmigaDisasmRow, 1);
      hdr->is_header = true;
      hdr->source_file = sfile;
      hdr->source_line = sline;
      g_autofree char *bname = g_path_get_basename(sfile);
      hdr->header_text = g_strdup_printf("↳ %s:%u", bname, sline);
      g_ptr_array_add(rows, hdr);
      continue;
    }

    uint32_t addr = 0;
    g_autofree char *ophex = NULL;
    g_autofree char *mit_m = NULL;
    g_autofree char *mit_o = NULL;
    bool is_cont = false;
    if (parse_objdump_insn_line(raw, &addr, &ophex, &mit_m, &mit_o, &is_cont)) {
      if (is_cont && last_insn && ophex && ophex[0]) {
        g_autofree char *merged = (last_insn->opcode_hex && last_insn->opcode_hex[0])
                                      ? g_strdup_printf("%s %s", last_insn->opcode_hex, ophex)
                                      : g_strdup(ophex);
        g_free(last_insn->opcode_hex);
        last_insn->opcode_hex = g_steal_pointer(&merged);
        continue;
      }

      AmigaDisasmRow *row = g_new0(AmigaDisasmRow, 1);
      row->branch_taken = -1;
      row->addr = addr;
      row->opcode_hex = g_steal_pointer(&ophex);
      char *sym_hint = NULL;
      amiga_disasm_mit_to_motorola(mit_m, mit_o, &row->mnemonic, &row->operands, &sym_hint);
      if (sym_hint) {
        row->comment = sym_hint;
      }
      amiga_disasm_enrich_row(row, syms);
      g_ptr_array_add(rows, row);
      last_insn = row;
      continue;
    }

    /* Remaining non-empty header lines (section titles or interleaved source) */
    last_insn = NULL;
    if (g_str_has_prefix(trimmed, "Disassembly of section ")) {
      AmigaDisasmRow *hdr = g_new0(AmigaDisasmRow, 1);
      hdr->is_header = true;
      hdr->header_text = g_strdup(trimmed);
      g_ptr_array_add(rows, hdr);
    }
  }

  *out_rows = rows;
  return true;
}

bool
amiga_disasm_parse_objdump_elf(const char             *objdump_text,
                               const AmigaHunkInfo    *hunk_info,
                               const AmigaSymbolTable *syms,
                               GPtrArray             **out_rows)
{
  return amiga_disasm_parse_objdump_elf_cancellable(objdump_text, hunk_info, syms, NULL, out_rows);
}

static void
append_section_data_rows(const AmigaHunkSection *sec, GPtrArray *rows)
{
  if (!sec->data || sec->data_len == 0) return;
  gsize max_bytes = MIN(sec->data_len, (gsize)128u);
  for (gsize off = 0; off < max_bytes; off += 8u) {
    gsize chunk = MIN((gsize)8u, max_bytes - off);
    g_autoptr(GString) hex = g_string_new("");
    g_autoptr(GString) words = g_string_new("");
    g_autoptr(GString) asc = g_string_new("; \"");
    for (gsize j = 0; j < chunk; j += 2u) {
      uint8_t b0 = sec->data[off + j];
      uint8_t b1 = (j + 1u < chunk) ? sec->data[off + j + 1u] : 0u;
      if (hex->len > 0) g_string_append_c(hex, ' ');
      g_string_append_printf(hex, "%02x%02x", b0, b1);
      if (words->len > 0) g_string_append_c(words, ',');
      g_string_append_printf(words, "$%04X", (unsigned)(((unsigned)b0 << 8) | b1));
      g_string_append_c(asc, (b0 >= 32 && b0 < 127) ? (char)b0 : '.');
      if (j + 1u < chunk) {
        g_string_append_c(asc, (b1 >= 32 && b1 < 127) ? (char)b1 : '.');
      }
    }
    g_string_append_c(asc, '"');

    AmigaDisasmRow *row = g_new0(AmigaDisasmRow, 1);
    row->branch_taken = -1;
    row->addr = (uint32_t)off;
    row->opcode_hex = g_string_free(g_steal_pointer(&hex), FALSE);
    row->mnemonic = g_strdup("dc.w");
    row->operands = g_string_free(g_steal_pointer(&words), FALSE);
    row->comment = g_string_free(g_steal_pointer(&asc), FALSE);
    g_ptr_array_add(rows, row);
  }
  if (sec->data_len > max_bytes) {
    AmigaDisasmRow *more = g_new0(AmigaDisasmRow, 1);
    more->is_header = true;
    more->header_text = g_strdup_printf("  ... (+%zu more bytes in HUNK #%u DATA)",
                                        sec->data_len - max_bytes, sec->index);
    g_ptr_array_add(rows, more);
  }
}

static const AmigaHunkSym *
find_hunk_sym_by_offset(const GPtrArray *symbols, uint32_t offset)
{
  if (!symbols || symbols->len == 0) return NULL;
  guint lo = 0;
  guint hi = symbols->len;
  while (lo < hi) {
    guint mid = lo + (hi - lo) / 2u;
    const AmigaHunkSym *hs = g_ptr_array_index(symbols, mid);
    if (hs->offset < offset) {
      lo = mid + 1u;
    } else {
      hi = mid;
    }
  }
  for (guint i = lo; i < symbols->len; i++) {
    const AmigaHunkSym *hs = g_ptr_array_index(symbols, i);
    if (hs->offset != offset) break;
    if (hs->name && hs->name[0]) return hs;
  }
  return NULL;
}

bool
amiga_disasm_parse_objdump_hunk_cancellable(const AmigaHunkInfo    *hunk_info,
                                            const char *const      *section_objdump_texts,
                                            guint                   n_sections,
                                            const AmigaSymbolTable *syms,
                                            GCancellable           *cancellable,
                                            GPtrArray             **out_rows)
{
  if (!hunk_info || !out_rows) return false;
  *out_rows = NULL;
  if (cancellable && g_cancellable_is_cancelled(cancellable)) return false;

  GPtrArray *rows = g_ptr_array_new_with_free_func((GDestroyNotify)amiga_disasm_row_free);
  append_hunk_summary_rows(hunk_info, rows);

  for (guint i = 0; i < hunk_info->sections->len; i++) {
    if (cancellable && g_cancellable_is_cancelled(cancellable)) {
      g_ptr_array_unref(rows);
      return false;
    }
    const AmigaHunkSection *sec = g_ptr_array_index(hunk_info->sections, i);
    AmigaDisasmRow *shdr = g_new0(AmigaDisasmRow, 1);
    shdr->is_header = true;
    shdr->header_text = g_strdup_printf("─── HUNK #%u (%s · %s · %u B) ───",
                                        sec->index,
                                        amiga_hunk_kind_name(sec->kind),
                                        amiga_hunk_mem_name(sec->mem_flags),
                                        sec->size_bytes);
    g_ptr_array_add(rows, shdr);

    if (sec->kind == AMIGA_HUNK_KIND_BSS) {
      for (guint s = 0; sec->symbols && s < sec->symbols->len; s++) {
        const AmigaHunkSym *sym = g_ptr_array_index(sec->symbols, s);
        AmigaDisasmRow *sr = g_new0(AmigaDisasmRow, 1);
        sr->is_header = true;
        sr->header_text = g_strdup_printf("  $%06X  %s  (BSS)", sym->offset, sym->name);
        g_ptr_array_add(rows, sr);
      }
      continue;
    }

    if (sec->kind == AMIGA_HUNK_KIND_DATA) {
      for (guint s = 0; sec->symbols && s < sec->symbols->len; s++) {
        const AmigaHunkSym *sym = g_ptr_array_index(sec->symbols, s);
        AmigaDisasmRow *sr = g_new0(AmigaDisasmRow, 1);
        sr->is_header = true;
        sr->header_text = g_strdup_printf("  $%06X  %s:", sym->offset, sym->name);
        g_ptr_array_add(rows, sr);
      }
      append_section_data_rows(sec, rows);
      continue;
    }

    const char *raw_text = (section_objdump_texts && i < n_sections)
                               ? section_objdump_texts[i] : NULL;
    if (!raw_text || !raw_text[0]) continue;

    /* Index symbols/lines/relocs by offset for inline annotation during CODE walk */
    g_auto(GStrv) lines = g_strsplit(raw_text, "\n", -1);
    AmigaDisasmRow *last_insn = NULL;
    guint sym_cursor = 0;
    guint line_cursor = 0;
    guint reloc_cursor = 0;
    for (int li = 0; lines[li] != NULL; li++) {
      if (cancellable && (li & 63) == 0 && g_cancellable_is_cancelled(cancellable)) {
        g_ptr_array_unref(rows);
        return false;
      }
      uint32_t addr = 0;
      g_autofree char *ophex = NULL;
      g_autofree char *mit_m = NULL;
      g_autofree char *mit_o = NULL;
      bool is_cont = false;
      if (!parse_objdump_insn_line(lines[li], &addr, &ophex, &mit_m, &mit_o, &is_cont)) {
        continue;
      }
      if (is_cont && last_insn && ophex && ophex[0]) {
        g_autofree char *merged = (last_insn->opcode_hex && last_insn->opcode_hex[0])
                                      ? g_strdup_printf("%s %s", last_insn->opcode_hex, ophex)
                                      : g_strdup(ophex);
        g_free(last_insn->opcode_hex);
        last_insn->opcode_hex = g_steal_pointer(&merged);
        continue;
      }

      while (sec->symbols && sym_cursor < sec->symbols->len) {
        const AmigaHunkSym *hs = g_ptr_array_index(sec->symbols, sym_cursor);
        if (hs->offset > addr) break;
        if (hs->offset == addr) {
          AmigaDisasmRow *sh = g_new0(AmigaDisasmRow, 1);
          sh->is_header = true;
          sh->header_text = g_strdup_printf("%08x <%s>:", hs->offset, hs->name);
          g_ptr_array_add(rows, sh);
        }
        sym_cursor++;
      }

      while (sec->lines && line_cursor < sec->lines->len) {
        const AmigaHunkLine *hl = g_ptr_array_index(sec->lines, line_cursor);
        if (hl->offset > addr) break;
        if (hl->offset == addr && hl->file && hl->line > 0) {
          AmigaDisasmRow *lh = g_new0(AmigaDisasmRow, 1);
          lh->is_header = true;
          lh->source_file = g_strdup(hl->file);
          lh->source_line = hl->line;
          g_autofree char *bn = g_path_get_basename(hl->file);
          lh->header_text = g_strdup_printf("↳ %s:%u", bn, hl->line);
          g_ptr_array_add(rows, lh);
        }
        line_cursor++;
      }

      AmigaDisasmRow *row = g_new0(AmigaDisasmRow, 1);
      row->branch_taken = -1;
      row->addr = addr;
      row->opcode_hex = g_steal_pointer(&ophex);
      char *sym_hint = NULL;
      amiga_disasm_mit_to_motorola(mit_m, mit_o, &row->mnemonic, &row->operands, &sym_hint);
      if (sym_hint) row->comment = sym_hint;

      uint32_t hex_nibbles = 0;
      if (row->opcode_hex) {
        for (const char *hp = row->opcode_hex; *hp; hp++) {
          if (isxdigit((unsigned char)*hp)) hex_nibbles++;
        }
      }
      uint32_t insn_bytes = MAX(2u, hex_nibbles / 2u);

      while (sec->relocs && reloc_cursor < sec->relocs->len) {
        AmigaHunkReloc rel = g_array_index(sec->relocs, AmigaHunkReloc, reloc_cursor);
        if (rel.offset < addr) {
          reloc_cursor++;
          continue;
        }
        if (rel.offset < addr + insn_bytes) {
          g_autofree char *rnote = g_strdup_printf("reloc -> HUNK#%u", rel.target_hunk);
          if (row->comment && row->comment[0]) {
            g_autofree char *joined = g_strdup_printf("%s · %s", row->comment, rnote);
            g_free(row->comment);
            row->comment = g_steal_pointer(&joined);
          } else {
            g_free(row->comment);
            row->comment = g_steal_pointer(&rnote);
          }
        }
        break;
      }

      amiga_disasm_enrich_row(row, syms);
      if (row->has_target_addr && sec->symbols && !strstr(row->comment ? row->comment : "", "-> ")) {
        const AmigaHunkSym *hs = find_hunk_sym_by_offset(sec->symbols, row->target_addr);
        if (hs) {
          g_autofree char *prev = g_steal_pointer(&row->comment);
          row->comment = (prev && prev[0])
                             ? g_strdup_printf("-> %s · %s", hs->name, prev)
                             : g_strdup_printf("-> %s", hs->name);
        }
      }
      g_ptr_array_add(rows, row);
      last_insn = row;
    }
  }

  *out_rows = rows;
  return true;
}

bool
amiga_disasm_parse_objdump_hunk(const AmigaHunkInfo    *hunk_info,
                                const char *const      *section_objdump_texts,
                                guint                   n_sections,
                                const AmigaSymbolTable *syms,
                                GPtrArray             **out_rows)
{
  return amiga_disasm_parse_objdump_hunk_cancellable(
      hunk_info, section_objdump_texts, n_sections, syms, NULL, out_rows);
}
