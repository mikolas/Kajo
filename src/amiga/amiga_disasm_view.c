#include "amiga_disasm_view.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define AMIGA_TYPE_DISASM_ITEM (amiga_disasm_item_get_type())
G_DECLARE_FINAL_TYPE(AmigaDisasmItem, amiga_disasm_item, AMIGA, DISASM_ITEM, GObject)

struct _AmigaDisasmItem {
  GObject  parent_instance;
  bool     is_header;
  char    *header_text;
  uint32_t addr;
  char    *opcode_hex;
  char    *mnemonic;
  char    *operands;
  char    *symbol_name;
  char    *hw_reg_name;
  char    *lvo_name;
  char    *comment;
  char    *source_file;
  uint32_t source_line;
  bool     has_cycles;
  char     cycles_display[24];
  bool     has_target_addr;
  uint32_t target_addr;
  int      branch_taken;
};

G_DEFINE_FINAL_TYPE(AmigaDisasmItem, amiga_disasm_item, G_TYPE_OBJECT)

static void
amiga_disasm_item_finalize(GObject *obj)
{
  AmigaDisasmItem *it = AMIGA_DISASM_ITEM(obj);
  g_free(it->header_text);
  g_free(it->opcode_hex);
  g_free(it->mnemonic);
  g_free(it->operands);
  g_free(it->symbol_name);
  g_free(it->hw_reg_name);
  g_free(it->lvo_name);
  g_free(it->comment);
  g_free(it->source_file);
  G_OBJECT_CLASS(amiga_disasm_item_parent_class)->finalize(obj);
}

static void
amiga_disasm_item_class_init(AmigaDisasmItemClass *klass)
{
  G_OBJECT_CLASS(klass)->finalize = amiga_disasm_item_finalize;
}

static void
amiga_disasm_item_init(AmigaDisasmItem *it)
{
  it->branch_taken = -1;
}

typedef struct {
  uint32_t addr;
  guint    row_idx;
} DisasmAddrEntry;

typedef struct {
  AmigaDisasmView *view;
  AmigaDisasmItem *bound_item; /* borrowed while bound */
  GtkWidget       *root;
  GtkWidget       *header_lbl;
  GtkWidget       *bp_btn;
  GtkWidget       *addr_lbl;
  GtkWidget       *op_lbl;
  GtkWidget       *insn_lbl;
  GtkWidget       *cyc_lbl;
  GtkWidget       *sym_badge;
  GtkWidget       *note_badge;
} DisasmRowWidgets;

struct _AmigaDisasmView {
  GtkBox parent_instance;

  GtkWidget            *lbl_mode_badge;
  GtkWidget            *entry_goto;
  GtkWidget            *btn_back;
  GtkWidget            *btn_fwd;
  GtkWidget            *toggle_follow;
  GtkWidget            *btn_run_cursor;
  GtkWidget            *btn_set_pc;
  GtkWidget            *btn_patch;
  GtkWidget            *toggle_trace;
  GtkWidget            *btn_open_hunk;
  GtkWidget            *btn_reload_offline;
  GtkWidget            *scroll;
  GtkWidget            *listview;

  GListStore           *store;       /* AmigaDisasmItem* */
  GtkMultiSelection    *selection;
  GHashTable           *bound_rows;  /* DisasmRowWidgets* set */
  GHashTable           *bp_addrs;    /* GUINT_TO_POINTER(addr) -> 1 */
  GHashTable           *sym_to_addr; /* lowercase symbol -> GUINT_TO_POINTER(addr) */
  GArray               *addr_index;  /* DisasmAddrEntry sorted by (addr, row_idx) */

  GArray               *nav_history; /* uint32_t */
  int                   nav_idx;
  uint32_t              base_addr;
  uint32_t              current_pc;
  bool                  offline_mode;

  AmigaDisasmCallbacks  cbs;
  gpointer              user_data;
};

G_DEFINE_FINAL_TYPE(AmigaDisasmView, amiga_disasm_view, GTK_TYPE_BOX)

static void
amiga_disasm_view_dispose(GObject *obj)
{
  AmigaDisasmView *self = AMIGA_DISASM_VIEW(obj);
  memset(&self->cbs, 0, sizeof(self->cbs));
  self->user_data = NULL;
  if (self->listview) {
    gtk_list_view_set_model(GTK_LIST_VIEW(self->listview), NULL);
    gtk_list_view_set_factory(GTK_LIST_VIEW(self->listview), NULL);
    self->listview = NULL;
  }
  g_clear_object(&self->selection);
  g_clear_object(&self->store);
  G_OBJECT_CLASS(amiga_disasm_view_parent_class)->dispose(obj);
}

static void
amiga_disasm_view_finalize(GObject *obj)
{
  AmigaDisasmView *self = AMIGA_DISASM_VIEW(obj);
  g_clear_pointer(&self->bound_rows, g_hash_table_unref);
  g_clear_pointer(&self->bp_addrs, g_hash_table_unref);
  g_clear_pointer(&self->sym_to_addr, g_hash_table_unref);
  g_clear_pointer(&self->addr_index, g_array_unref);
  g_clear_pointer(&self->nav_history, g_array_unref);
  G_OBJECT_CLASS(amiga_disasm_view_parent_class)->finalize(obj);
}

static void
amiga_disasm_view_class_init(AmigaDisasmViewClass *klass)
{
  GObjectClass *oc = G_OBJECT_CLASS(klass);
  oc->dispose = amiga_disasm_view_dispose;
  oc->finalize = amiga_disasm_view_finalize;
}

static uint32_t
resolve_jump_expr(AmigaDisasmView *self, const char *expr, bool *ok)
{
  if (ok) *ok = false;
  if (!expr || !expr[0]) return 0;
  if (self->cbs.resolve_expr) {
    bool res_ok = false;
    uint32_t r = self->cbs.resolve_expr(self, expr, &res_ok, self->user_data);
    if (res_ok) {
      if (ok) *ok = true;
      return r;
    }
  }
  if (self->sym_to_addr) {
    g_autofree char *low = g_ascii_strdown(expr, -1);
    gpointer found = NULL;
    if (g_hash_table_lookup_extended(self->sym_to_addr, low, NULL, &found)) {
      if (ok) *ok = true;
      return GPOINTER_TO_UINT(found);
    }
  }
  const char *p = expr;
  bool has_hex_pfx = false;
  if (p[0] == '$') { p++; has_hex_pfx = true; }
  else if (g_ascii_strncasecmp(p, "0x", 2) == 0) { p += 2; has_hex_pfx = true; }
  char *end = NULL;
  unsigned long v = strtoul(p, &end, 16);
  if (end && end > p && (has_hex_pfx || *end == '\0')) {
    if (ok) *ok = true;
    return (uint32_t)v;
  }
  return 0;
}

static void
on_open_hunk_clicked(GtkButton *b G_GNUC_UNUSED, gpointer ud)
{
  AmigaDisasmView *self = AMIGA_DISASM_VIEW(ud);
  if (self->cbs.open_hunk) self->cbs.open_hunk(self, self->user_data);
}

static void
on_reload_offline_clicked(GtkButton *b G_GNUC_UNUSED, gpointer ud)
{
  AmigaDisasmView *self = AMIGA_DISASM_VIEW(ud);
  if (self->cbs.reload_offline) self->cbs.reload_offline(self, self->user_data);
}

static void
on_goto_activate(GtkEntry *e, gpointer ud)
{
  AmigaDisasmView *self = AMIGA_DISASM_VIEW(ud);
  bool ok = false;
  uint32_t addr = resolve_jump_expr(self, gtk_editable_get_text(GTK_EDITABLE(e)), &ok);
  if (ok) {
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(self->toggle_follow), FALSE);
    amiga_disasm_view_go_to(self, addr, true);
  }
}

static void
on_back_clicked(GtkButton *b G_GNUC_UNUSED, gpointer ud)
{
  amiga_disasm_view_nav_back(AMIGA_DISASM_VIEW(ud));
}

static void
on_fwd_clicked(GtkButton *b G_GNUC_UNUSED, gpointer ud)
{
  amiga_disasm_view_nav_fwd(AMIGA_DISASM_VIEW(ud));
}

static void
on_bp_dot_clicked(GtkButton *b G_GNUC_UNUSED, gpointer ud)
{
  DisasmRowWidgets *rw = ud;
  if (!rw || !rw->view || !rw->bound_item || rw->bound_item->is_header) return;
  if (rw->view->cbs.toggle_bp) {
    rw->view->cbs.toggle_bp(rw->view, rw->bound_item->addr, rw->view->user_data);
  }
}

static uint32_t
selected_first_addr(AmigaDisasmView *self, bool *ok)
{
  if (ok) *ok = false;
  if (!self->selection || !self->store) return 0;
  GtkBitset *bs = gtk_selection_model_get_selection(GTK_SELECTION_MODEL(self->selection));
  if (!bs || gtk_bitset_is_empty(bs)) {
    if (bs) gtk_bitset_unref(bs);
    return 0;
  }
  guint pos = gtk_bitset_get_minimum(bs);
  gtk_bitset_unref(bs);
  if (pos == GTK_INVALID_LIST_POSITION) return 0;
  g_autoptr(AmigaDisasmItem) item = g_list_model_get_item(G_LIST_MODEL(self->store), pos);
  if (!item || item->is_header) return 0;
  if (ok) *ok = true;
  return item->addr;
}

static void
on_run_cursor_clicked(GtkButton *b G_GNUC_UNUSED, gpointer ud)
{
  AmigaDisasmView *self = AMIGA_DISASM_VIEW(ud);
  bool ok = false;
  uint32_t addr = selected_first_addr(self, &ok);
  if (ok && self->cbs.run_to_cursor) {
    self->cbs.run_to_cursor(self, addr, self->user_data);
  }
}

static void
on_set_pc_clicked(GtkButton *b G_GNUC_UNUSED, gpointer ud)
{
  AmigaDisasmView *self = AMIGA_DISASM_VIEW(ud);
  bool ok = false;
  uint32_t addr = selected_first_addr(self, &ok);
  if (ok && self->cbs.set_pc) {
    self->cbs.set_pc(self, addr, self->user_data);
  }
}

typedef struct {
  AmigaDisasmView *view;
  uint32_t         addr;
  GtkWidget       *popover;
  GtkWidget       *entry;
} PatchCtx;

static void
on_patch_apply(GtkButton *b G_GNUC_UNUSED, gpointer ud)
{
  PatchCtx *pc = ud;
  const char *txt = gtk_editable_get_text(GTK_EDITABLE(pc->entry));
  if (txt && txt[0] == '$') txt++;
  uint16_t word = (uint16_t)strtoul(txt ? txt : "4e71", NULL, 16);
  if (pc->view->cbs.patch_word) {
    pc->view->cbs.patch_word(pc->view, pc->addr, word, pc->view->user_data);
  }
  gtk_popover_popdown(GTK_POPOVER(pc->popover));
}

static void
patch_ctx_destroy(gpointer data, GClosure *closure G_GNUC_UNUSED)
{
  g_free(data);
}

static void
on_patch_clicked(GtkButton *b, gpointer ud)
{
  AmigaDisasmView *self = AMIGA_DISASM_VIEW(ud);
  bool ok = false;
  uint32_t addr = selected_first_addr(self, &ok);
  if (!ok) return;

  GtkWidget *pop = gtk_popover_new();
  gtk_widget_set_parent(pop, GTK_WIDGET(b));
  GtkWidget *hb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  gtk_widget_set_valign(hb, GTK_ALIGN_CENTER);
  gtk_widget_set_margin_top(hb, 8);
  gtk_widget_set_margin_bottom(hb, 8);
  gtk_widget_set_margin_start(hb, 8);
  gtk_widget_set_margin_end(hb, 8);

  g_autofree char *lbl = g_strdup_printf("Patch word @$%08X:", addr);
  GtkWidget *l = gtk_label_new(lbl);
  GtkWidget *entry = gtk_entry_new();
  gtk_widget_add_css_class(entry, "amiga-entry");
  gtk_editable_set_text(GTK_EDITABLE(entry), "4E71");
  GtkWidget *apply = gtk_button_new_with_label("WRITE WORD (M)");
  gtk_widget_add_css_class(apply, "ide-toolbar-btn");
  gtk_widget_add_css_class(apply, "accent-btn");

  gtk_box_append(GTK_BOX(hb), l);
  gtk_box_append(GTK_BOX(hb), entry);
  gtk_box_append(GTK_BOX(hb), apply);

  PatchCtx *pc = g_new0(PatchCtx, 1);
  pc->view = self;
  pc->addr = addr;
  pc->popover = pop;
  pc->entry = entry;

  g_signal_connect_data(apply, "clicked", G_CALLBACK(on_patch_apply),
                        pc, patch_ctx_destroy, 0);
  g_signal_connect(entry, "activate", G_CALLBACK(on_patch_apply), pc);
  g_signal_connect(pop, "closed", G_CALLBACK(gtk_widget_unparent), NULL);

  gtk_popover_set_child(GTK_POPOVER(pop), hb);
  gtk_popover_popup(GTK_POPOVER(pop));
}

static void
on_trace_toggled(GtkToggleButton *tb, gpointer ud)
{
  AmigaDisasmView *self = AMIGA_DISASM_VIEW(ud);
  if (self->cbs.toggle_history) {
    self->cbs.toggle_history(self, gtk_toggle_button_get_active(tb), self->user_data);
  }
}

static void
on_follow_pc_toggled(GtkToggleButton *tb, gpointer ud)
{
  AmigaDisasmView *self = AMIGA_DISASM_VIEW(ud);
  if (gtk_toggle_button_get_active(tb) && self->current_pc != 0) {
    amiga_disasm_view_go_to(self, self->current_pc, false);
  }
}

static void
on_list_item_activate(GtkListView *lv G_GNUC_UNUSED, guint position, gpointer ud)
{
  AmigaDisasmView *self = AMIGA_DISASM_VIEW(ud);
  if (!self->store) return;
  g_autoptr(AmigaDisasmItem) item = g_list_model_get_item(G_LIST_MODEL(self->store), position);
  if (!item) return;
  if (item->is_header && item->source_file && item->source_line > 0 && self->cbs.jump_source) {
    self->cbs.jump_source(self, item->source_file, item->source_line, self->user_data);
    return;
  }
  if (!item->is_header && item->has_target_addr) {
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(self->toggle_follow), FALSE);
    amiga_disasm_view_go_to(self, item->target_addr, true);
  }
}

static void
on_selection_changed(GtkSelectionModel *model,
                     guint              position G_GNUC_UNUSED,
                     guint              n_items G_GNUC_UNUSED,
                     gpointer           ud)
{
  AmigaDisasmView *self = AMIGA_DISASM_VIEW(ud);
  if (!self->cbs.selection_cycles || !self->store) return;

  GtkBitset *bs = gtk_selection_model_get_selection(model);
  GPtrArray *insns = g_ptr_array_new_with_free_func(g_free);
  if (bs && !gtk_bitset_is_empty(bs)) {
    GtkBitsetIter iter;
    guint idx = 0;
    if (gtk_bitset_iter_init_first(&iter, bs, &idx)) {
      do {
        g_autoptr(AmigaDisasmItem) item = g_list_model_get_item(G_LIST_MODEL(self->store), idx);
        if (item && !item->is_header && item->mnemonic) {
          char *full = (item->operands && item->operands[0])
                           ? g_strdup_printf("%s %s", item->mnemonic, item->operands)
                           : g_strdup(item->mnemonic);
          g_ptr_array_add(insns, full);
        }
      } while (gtk_bitset_iter_next(&iter, &idx));
    }
  }
  if (bs) gtk_bitset_unref(bs);

  if (insns->len >= 2) {
    AmigaCycleSum sum = amiga_m68k_sum_cycles(
        (const char *const *)insns->pdata, insns->len);
    g_autofree char *txt = (sum.min_cycles == sum.max_cycles)
                               ? g_strdup_printf("SEL: %u insn · %u(%u/%u) cyc%s",
                                                 sum.instr_count, sum.min_cycles,
                                                 sum.reads, sum.writes,
                                                 sum.has_variable_shift ? " (+2n)" : "")
                               : g_strdup_printf("SEL: %u insn · %u-%u(%u/%u) cyc",
                                                 sum.instr_count, sum.min_cycles, sum.max_cycles,
                                                 sum.reads, sum.writes);
    self->cbs.selection_cycles(self, txt, self->user_data);
  } else {
    self->cbs.selection_cycles(self, NULL, self->user_data);
  }
  g_ptr_array_unref(insns);
}

static void
sync_row_pc_bp(AmigaDisasmView *self, DisasmRowWidgets *rw, AmigaDisasmItem *item)
{
  if (!rw) return;
  if (!item || item->is_header) {
    gtk_widget_remove_css_class(rw->root, "pc-row");
    return;
  }
  bool is_pc = (self->current_pc != UINT32_MAX && item->addr == self->current_pc);
  bool has_bp = self->bp_addrs && g_hash_table_contains(self->bp_addrs, GUINT_TO_POINTER(item->addr));
  gtk_button_set_label(GTK_BUTTON(rw->bp_btn), is_pc ? "▶" : (has_bp ? "●" : "·"));
  if (has_bp) gtk_widget_add_css_class(rw->bp_btn, "bp-set");
  else gtk_widget_remove_css_class(rw->bp_btn, "bp-set");
  if (is_pc) gtk_widget_add_css_class(rw->root, "pc-row");
  else gtk_widget_remove_css_class(rw->root, "pc-row");
}

static void
on_item_setup(GtkSignalListItemFactory *factory G_GNUC_UNUSED,
              GtkListItem              *list_item,
              gpointer                  ud)
{
  AmigaDisasmView *self = AMIGA_DISASM_VIEW(ud);
  DisasmRowWidgets *rw = g_new0(DisasmRowWidgets, 1);
  rw->view = self;

  rw->root = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
  gtk_widget_add_css_class(rw->root, "amiga-disasm-row");
  gtk_widget_set_valign(rw->root, GTK_ALIGN_CENTER);

  rw->header_lbl = gtk_label_new("");
  gtk_label_set_xalign(GTK_LABEL(rw->header_lbl), 0.0f);
  gtk_label_set_ellipsize(GTK_LABEL(rw->header_lbl), PANGO_ELLIPSIZE_MIDDLE);
  gtk_widget_set_hexpand(rw->header_lbl, TRUE);
  gtk_widget_set_valign(rw->header_lbl, GTK_ALIGN_CENTER);

  rw->bp_btn = gtk_button_new_with_label("·");
  gtk_widget_set_focusable(rw->bp_btn, FALSE);
  gtk_widget_add_css_class(rw->bp_btn, "amiga-disasm-bp-dot");
  gtk_widget_set_valign(rw->bp_btn, GTK_ALIGN_CENTER);
  g_signal_connect(rw->bp_btn, "clicked", G_CALLBACK(on_bp_dot_clicked), rw);

  rw->addr_lbl = gtk_label_new("");
  gtk_label_set_xalign(GTK_LABEL(rw->addr_lbl), 0.0f);
  gtk_widget_add_css_class(rw->addr_lbl, "amiga-disasm-addr");
  gtk_widget_set_valign(rw->addr_lbl, GTK_ALIGN_CENTER);

  rw->op_lbl = gtk_label_new("");
  gtk_label_set_xalign(GTK_LABEL(rw->op_lbl), 0.0f);
  gtk_widget_add_css_class(rw->op_lbl, "amiga-disasm-opcodes");
  gtk_widget_set_valign(rw->op_lbl, GTK_ALIGN_CENTER);

  rw->insn_lbl = gtk_label_new(NULL);
  gtk_label_set_xalign(GTK_LABEL(rw->insn_lbl), 0.0f);
  gtk_label_set_ellipsize(GTK_LABEL(rw->insn_lbl), PANGO_ELLIPSIZE_END);
  gtk_widget_add_css_class(rw->insn_lbl, "amiga-disasm-insn");
  gtk_widget_set_hexpand(rw->insn_lbl, TRUE);
  gtk_widget_set_valign(rw->insn_lbl, GTK_ALIGN_CENTER);

  rw->cyc_lbl = gtk_label_new("");
  gtk_label_set_xalign(GTK_LABEL(rw->cyc_lbl), 1.0f);
  gtk_widget_add_css_class(rw->cyc_lbl, "amiga-disasm-cycle-col");
  gtk_widget_set_valign(rw->cyc_lbl, GTK_ALIGN_CENTER);

  rw->sym_badge = gtk_label_new("");
  gtk_widget_add_css_class(rw->sym_badge, "amiga-disasm-badge");
  gtk_widget_set_valign(rw->sym_badge, GTK_ALIGN_CENTER);

  rw->note_badge = gtk_label_new("");
  gtk_widget_add_css_class(rw->note_badge, "amiga-disasm-badge");
  gtk_widget_set_valign(rw->note_badge, GTK_ALIGN_CENTER);

  gtk_box_append(GTK_BOX(rw->root), rw->header_lbl);
  gtk_box_append(GTK_BOX(rw->root), rw->bp_btn);
  gtk_box_append(GTK_BOX(rw->root), rw->addr_lbl);
  gtk_box_append(GTK_BOX(rw->root), rw->op_lbl);
  gtk_box_append(GTK_BOX(rw->root), rw->insn_lbl);
  gtk_box_append(GTK_BOX(rw->root), rw->cyc_lbl);
  gtk_box_append(GTK_BOX(rw->root), rw->sym_badge);
  gtk_box_append(GTK_BOX(rw->root), rw->note_badge);

  g_object_set_data_full(G_OBJECT(list_item), "row-widgets", rw, g_free);
  gtk_list_item_set_child(list_item, rw->root);
}

static void
on_item_bind(GtkSignalListItemFactory *factory G_GNUC_UNUSED,
             GtkListItem              *list_item,
             gpointer                  ud)
{
  AmigaDisasmView *self = AMIGA_DISASM_VIEW(ud);
  DisasmRowWidgets *rw = g_object_get_data(G_OBJECT(list_item), "row-widgets");
  AmigaDisasmItem *item = AMIGA_DISASM_ITEM(gtk_list_item_get_item(list_item));
  if (!rw || !item) return;

  rw->bound_item = item;
  if (self->bound_rows) g_hash_table_add(self->bound_rows, rw);

  if (item->is_header) {
    gtk_widget_set_visible(rw->header_lbl, TRUE);
    gtk_widget_set_visible(rw->bp_btn, FALSE);
    gtk_widget_set_visible(rw->addr_lbl, FALSE);
    gtk_widget_set_visible(rw->op_lbl, FALSE);
    gtk_widget_set_visible(rw->insn_lbl, FALSE);
    gtk_widget_set_visible(rw->cyc_lbl, FALSE);
    gtk_widget_set_visible(rw->sym_badge, FALSE);
    gtk_widget_set_visible(rw->note_badge, FALSE);

    gtk_label_set_text(GTK_LABEL(rw->header_lbl), item->header_text ? item->header_text : "");
    bool is_src = (item->source_file && item->source_line > 0);
    if (is_src) {
      gtk_widget_remove_css_class(rw->header_lbl, "amiga-disasm-header");
      gtk_widget_add_css_class(rw->header_lbl, "amiga-disasm-source-hdr");
      gtk_widget_set_tooltip_text(rw->header_lbl, "Double-click or press Enter to open source line");
    } else {
      gtk_widget_remove_css_class(rw->header_lbl, "amiga-disasm-source-hdr");
      gtk_widget_add_css_class(rw->header_lbl, "amiga-disasm-header");
      gtk_widget_set_tooltip_text(rw->header_lbl, NULL);
    }
    gtk_widget_remove_css_class(rw->root, "pc-row");
    return;
  }

  gtk_widget_set_visible(rw->header_lbl, FALSE);
  gtk_widget_set_visible(rw->bp_btn, TRUE);
  gtk_widget_set_visible(rw->addr_lbl, TRUE);
  gtk_widget_set_visible(rw->op_lbl, TRUE);
  gtk_widget_set_visible(rw->insn_lbl, TRUE);
  gtk_widget_set_visible(rw->cyc_lbl, TRUE);

  char addr_s[16];
  snprintf(addr_s, sizeof(addr_s), "$%08X", item->addr);
  gtk_label_set_text(GTK_LABEL(rw->addr_lbl), addr_s);
  gtk_label_set_text(GTK_LABEL(rw->op_lbl), item->opcode_hex ? item->opcode_hex : "");

  g_autofree char *m_esc = g_markup_escape_text(item->mnemonic ? item->mnemonic : "", -1);
  g_autofree char *o_esc = g_markup_escape_text(item->operands ? item->operands : "", -1);
  const char *op_col = (item->hw_reg_name != NULL || strstr(o_esc, "dff")) ? "#ff8c00" : "#4ec9b0";
  g_autofree char *insn_mk = g_strdup_printf(
      "<span foreground='#569cd6' weight='bold'>%-8s</span> <span foreground='%s'>%s</span>",
      m_esc, op_col, o_esc);
  gtk_label_set_markup(GTK_LABEL(rw->insn_lbl), insn_mk);

  gtk_label_set_text(GTK_LABEL(rw->cyc_lbl), item->has_cycles ? item->cycles_display : "");

  if (item->symbol_name) {
    gtk_label_set_text(GTK_LABEL(rw->sym_badge), item->symbol_name);
    gtk_widget_set_visible(rw->sym_badge, TRUE);
  } else {
    gtk_widget_set_visible(rw->sym_badge, FALSE);
  }

  if (item->hw_reg_name || item->lvo_name || item->comment || item->branch_taken >= 0) {
    g_autoptr(GString) note = g_string_new("");
    if (item->hw_reg_name) g_string_append_printf(note, "%s ", item->hw_reg_name);
    if (item->lvo_name) g_string_append_printf(note, "%s ", item->lvo_name);
    if (item->comment) g_string_append_printf(note, "%s ", item->comment);
    if (item->branch_taken == 1) g_string_append(note, "(T)");
    else if (item->branch_taken == 0) g_string_append(note, "(F)");
    gtk_label_set_text(GTK_LABEL(rw->note_badge), note->str);
    gtk_widget_set_visible(rw->note_badge, TRUE);
  } else {
    gtk_widget_set_visible(rw->note_badge, FALSE);
  }

  sync_row_pc_bp(self, rw, item);
}

static void
on_item_unbind(GtkSignalListItemFactory *factory G_GNUC_UNUSED,
               GtkListItem              *list_item,
               gpointer                  ud)
{
  AmigaDisasmView *self = AMIGA_DISASM_VIEW(ud);
  DisasmRowWidgets *rw = g_object_get_data(G_OBJECT(list_item), "row-widgets");
  if (!rw) return;
  rw->bound_item = NULL;
  if (self->bound_rows) g_hash_table_remove(self->bound_rows, rw);
}

static void
amiga_disasm_view_init(AmigaDisasmView *self)
{
  gtk_orientable_set_orientation(GTK_ORIENTABLE(self), GTK_ORIENTATION_VERTICAL);
  self->nav_history = g_array_new(FALSE, FALSE, sizeof(uint32_t));
  self->nav_idx = -1;
  self->current_pc = UINT32_MAX;
  self->bound_rows = g_hash_table_new(g_direct_hash, g_direct_equal);
  self->bp_addrs = g_hash_table_new(g_direct_hash, g_direct_equal);
  self->sym_to_addr = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  self->addr_index = g_array_new(FALSE, FALSE, sizeof(DisasmAddrEntry));

  GtkWidget *tb = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
  gtk_widget_add_css_class(tb, "amiga-disasm-toolbar");

  GtkWidget *r1 = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
  gtk_widget_set_valign(r1, GTK_ALIGN_CENTER);

  self->entry_goto = gtk_entry_new();
  gtk_widget_add_css_class(self->entry_goto, "amiga-entry");
  gtk_entry_set_placeholder_text(GTK_ENTRY(self->entry_goto), "$Addr / Symbol / PC (Ctrl+G)");
  gtk_editable_set_width_chars(GTK_EDITABLE(self->entry_goto), 18);
  gtk_widget_set_hexpand(self->entry_goto, TRUE);
  gtk_widget_set_valign(self->entry_goto, GTK_ALIGN_CENTER);
  g_signal_connect(self->entry_goto, "activate", G_CALLBACK(on_goto_activate), self);

  self->btn_back = gtk_button_new_with_label("←");
  gtk_widget_add_css_class(self->btn_back, "ide-toolbar-btn");
  gtk_widget_set_sensitive(self->btn_back, FALSE);
  g_signal_connect(self->btn_back, "clicked", G_CALLBACK(on_back_clicked), self);

  self->btn_fwd = gtk_button_new_with_label("→");
  gtk_widget_add_css_class(self->btn_fwd, "ide-toolbar-btn");
  gtk_widget_set_sensitive(self->btn_fwd, FALSE);
  g_signal_connect(self->btn_fwd, "clicked", G_CALLBACK(on_fwd_clicked), self);

  self->lbl_mode_badge = gtk_label_new("LIVE RAM");
  gtk_widget_add_css_class(self->lbl_mode_badge, "amiga-badge-live");
  gtk_widget_set_valign(self->lbl_mode_badge, GTK_ALIGN_CENTER);

  self->toggle_follow = gtk_toggle_button_new_with_label("📌 PC");
  gtk_widget_add_css_class(self->toggle_follow, "amiga-seg-btn");
  gtk_widget_set_tooltip_text(self->toggle_follow, "Follow PC on stop");
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(self->toggle_follow), TRUE);
  g_signal_connect(self->toggle_follow, "toggled", G_CALLBACK(on_follow_pc_toggled), self);

  gtk_box_append(GTK_BOX(r1), self->lbl_mode_badge);
  gtk_box_append(GTK_BOX(r1), self->btn_back);
  gtk_box_append(GTK_BOX(r1), self->btn_fwd);
  gtk_box_append(GTK_BOX(r1), self->entry_goto);
  gtk_box_append(GTK_BOX(r1), self->toggle_follow);

  GtkWidget *r2 = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 3);
  gtk_widget_set_valign(r2, GTK_ALIGN_CENTER);

  self->btn_open_hunk = gtk_button_new_with_label("📂 OPEN HUNK…");
  gtk_widget_add_css_class(self->btn_open_hunk, "ide-toolbar-btn");
  gtk_widget_set_tooltip_text(self->btn_open_hunk, "Inspect Amiga Hunk (.exe) or ELF (.elf) binary offline");
  gtk_widget_set_visible(self->btn_open_hunk, FALSE);
  g_signal_connect(self->btn_open_hunk, "clicked", G_CALLBACK(on_open_hunk_clicked), self);

  self->btn_reload_offline = gtk_button_new_with_label("↻ RELOAD");
  gtk_widget_add_css_class(self->btn_reload_offline, "ide-toolbar-btn");
  gtk_widget_set_tooltip_text(self->btn_reload_offline, "Re-disassemble built target or Hunk file");
  gtk_widget_set_visible(self->btn_reload_offline, FALSE);
  g_signal_connect(self->btn_reload_offline, "clicked", G_CALLBACK(on_reload_offline_clicked), self);

  self->btn_run_cursor = gtk_button_new_with_label("⏩ CURSOR");
  gtk_widget_add_css_class(self->btn_run_cursor, "ide-toolbar-btn");
  gtk_widget_set_tooltip_text(self->btn_run_cursor, "Run to Cursor (Ctrl+F10)");
  g_signal_connect(self->btn_run_cursor, "clicked", G_CALLBACK(on_run_cursor_clicked), self);

  self->btn_set_pc = gtk_button_new_with_label("🎯 PC");
  gtk_widget_add_css_class(self->btn_set_pc, "ide-toolbar-btn");
  gtk_widget_set_tooltip_text(self->btn_set_pc, "Set PC to Selected Instruction");
  g_signal_connect(self->btn_set_pc, "clicked", G_CALLBACK(on_set_pc_clicked), self);

  self->btn_patch = gtk_button_new_with_label("✏ PATCH");
  gtk_widget_add_css_class(self->btn_patch, "ide-toolbar-btn");
  gtk_widget_set_tooltip_text(self->btn_patch, "Patch Opcode Hex");
  g_signal_connect(self->btn_patch, "clicked", G_CALLBACK(on_patch_clicked), self);

  self->toggle_trace = gtk_toggle_button_new_with_label("📜 TRACE");
  gtk_widget_add_css_class(self->toggle_trace, "amiga-seg-btn");
  gtk_widget_set_tooltip_text(self->toggle_trace, "Overlay Qemu Trace History");
  g_signal_connect(self->toggle_trace, "toggled", G_CALLBACK(on_trace_toggled), self);

  gtk_box_append(GTK_BOX(r2), self->btn_open_hunk);
  gtk_box_append(GTK_BOX(r2), self->btn_reload_offline);
  gtk_box_append(GTK_BOX(r2), self->btn_run_cursor);
  gtk_box_append(GTK_BOX(r2), self->btn_set_pc);
  gtk_box_append(GTK_BOX(r2), self->btn_patch);
  gtk_box_append(GTK_BOX(r2), self->toggle_trace);

  gtk_box_append(GTK_BOX(tb), r1);
  gtk_box_append(GTK_BOX(tb), r2);
  gtk_box_append(GTK_BOX(self), tb);

  self->scroll = gtk_scrolled_window_new();
  gtk_widget_set_hexpand(self->scroll, TRUE);
  gtk_widget_set_vexpand(self->scroll, TRUE);

  self->store = g_list_store_new(AMIGA_TYPE_DISASM_ITEM);
  self->selection = gtk_multi_selection_new(G_LIST_MODEL(g_object_ref(self->store)));
  g_signal_connect(self->selection, "selection-changed", G_CALLBACK(on_selection_changed), self);

  GtkListItemFactory *factory = gtk_signal_list_item_factory_new();
  g_signal_connect(factory, "setup", G_CALLBACK(on_item_setup), self);
  g_signal_connect(factory, "bind", G_CALLBACK(on_item_bind), self);
  g_signal_connect(factory, "unbind", G_CALLBACK(on_item_unbind), self);

  self->listview = gtk_list_view_new(GTK_SELECTION_MODEL(g_object_ref(self->selection)), factory);
  gtk_widget_add_css_class(self->listview, "amiga-disasm-list");
  gtk_list_view_set_single_click_activate(GTK_LIST_VIEW(self->listview), FALSE);
  g_signal_connect(self->listview, "activate", G_CALLBACK(on_list_item_activate), self);

  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(self->scroll), self->listview);
  gtk_box_append(GTK_BOX(self), self->scroll);
}

void
amiga_disasm_view_set_offline_mode(AmigaDisasmView *self,
                                   bool             offline,
                                   const char      *source_label)
{
  g_return_if_fail(AMIGA_IS_DISASM_VIEW(self));
  self->offline_mode = offline;

  gtk_widget_remove_css_class(self->lbl_mode_badge, "amiga-badge-live");
  gtk_widget_remove_css_class(self->lbl_mode_badge, "amiga-badge-snapshot");
  if (offline) {
    gtk_widget_add_css_class(self->lbl_mode_badge, "amiga-badge-snapshot");
    if (source_label && source_label[0]) {
      g_autofree char *bn = g_path_get_basename(source_label);
      g_autofree char *txt = g_strdup_printf("HUNK/ELF · %s", bn);
      gtk_label_set_text(GTK_LABEL(self->lbl_mode_badge), txt);
    } else {
      gtk_label_set_text(GTK_LABEL(self->lbl_mode_badge), "HUNK / ELF");
    }
  } else {
    gtk_widget_add_css_class(self->lbl_mode_badge, "amiga-badge-live");
    gtk_label_set_text(GTK_LABEL(self->lbl_mode_badge), "LIVE RAM");
  }

  gtk_widget_set_visible(self->btn_open_hunk, offline);
  gtk_widget_set_visible(self->btn_reload_offline, offline);
  gtk_widget_set_visible(self->toggle_follow, !offline);
  gtk_widget_set_visible(self->btn_run_cursor, !offline);
  gtk_widget_set_visible(self->btn_set_pc, !offline);
  gtk_widget_set_visible(self->btn_patch, !offline);
  gtk_widget_set_visible(self->toggle_trace, !offline);
}

AmigaDisasmView *
amiga_disasm_view_new(void)
{
  return g_object_new(AMIGA_TYPE_DISASM_VIEW, NULL);
}

void
amiga_disasm_view_set_callbacks(AmigaDisasmView            *self,
                                const AmigaDisasmCallbacks *cbs,
                                gpointer                    user_data)
{
  g_return_if_fail(AMIGA_IS_DISASM_VIEW(self));
  if (cbs) self->cbs = *cbs;
  else memset(&self->cbs, 0, sizeof(self->cbs));
  self->user_data = user_data;
}

static gint
cmp_addr_entry(gconstpointer a, gconstpointer b)
{
  const DisasmAddrEntry *ea = a;
  const DisasmAddrEntry *eb = b;
  if (ea->addr != eb->addr) return (ea->addr < eb->addr) ? -1 : 1;
  return (ea->row_idx < eb->row_idx) ? -1 : (ea->row_idx > eb->row_idx ? 1 : 0);
}

static void
copy_bp_set(AmigaDisasmView *self, GHashTable *bp_set)
{
  g_hash_table_remove_all(self->bp_addrs);
  if (!bp_set) return;
  GHashTableIter iter;
  gpointer key = NULL;
  gpointer val = NULL;
  g_hash_table_iter_init(&iter, bp_set);
  while (g_hash_table_iter_next(&iter, &key, &val)) {
    g_hash_table_insert(self->bp_addrs, key, val);
  }
}

static inline char *
dup_nonempty(const char *s)
{
  return (s && s[0]) ? g_strdup(s) : NULL;
}

void
amiga_disasm_view_set_rows(AmigaDisasmView *self,
                           GPtrArray       *rows,
                           uint32_t         current_pc,
                           GHashTable      *bp_set)
{
  g_return_if_fail(AMIGA_IS_DISASM_VIEW(self));
  self->current_pc = current_pc;
  copy_bp_set(self, bp_set);
  g_array_set_size(self->addr_index, 0);
  g_hash_table_remove_all(self->sym_to_addr);

  guint old_len = g_list_model_get_n_items(G_LIST_MODEL(self->store));
  if (!rows || rows->len == 0) {
    if (old_len > 0) {
      g_list_store_remove_all(self->store);
    }
    return;
  }

  g_autoptr(GPtrArray) items = g_ptr_array_new_full(rows->len, g_object_unref);
  bool is_sorted = true;
  uint32_t prev_addr = 0;
  bool have_prev = false;

  for (guint i = 0; i < rows->len; i++) {
    const AmigaDisasmRow *r = g_ptr_array_index(rows, i);
    AmigaDisasmItem *it = g_object_new(AMIGA_TYPE_DISASM_ITEM, NULL);
    it->is_header = r->is_header;
    it->header_text = dup_nonempty(r->header_text);
    it->addr = r->addr;
    it->opcode_hex = dup_nonempty(r->opcode_hex);
    it->mnemonic = dup_nonempty(r->mnemonic);
    it->operands = dup_nonempty(r->operands);
    it->symbol_name = dup_nonempty(r->symbol_name);
    it->hw_reg_name = dup_nonempty(r->hw_reg_name);
    it->lvo_name = dup_nonempty(r->lvo_name);
    it->comment = dup_nonempty(r->comment);
    it->source_file = dup_nonempty(r->source_file);
    it->source_line = r->source_line;
    it->has_cycles = r->cycles.has_cycles;
    if (r->cycles.has_cycles) {
      memcpy(it->cycles_display, r->cycles.display, sizeof(it->cycles_display));
    }
    it->has_target_addr = r->has_target_addr;
    it->target_addr = r->target_addr;
    it->branch_taken = r->branch_taken;
    g_ptr_array_add(items, it);

    if (!r->is_header) {
      DisasmAddrEntry ae = { .addr = r->addr, .row_idx = i };
      g_array_append_val(self->addr_index, ae);
      if (have_prev && r->addr < prev_addr) {
        is_sorted = false;
      }
      prev_addr = r->addr;
      have_prev = true;

      if (r->symbol_name && r->symbol_name[0]) {
        char *low = g_ascii_strdown(r->symbol_name, -1);
        if (!g_hash_table_contains(self->sym_to_addr, low)) {
          g_hash_table_insert(self->sym_to_addr, low, GUINT_TO_POINTER(r->addr));
        } else {
          g_free(low);
        }
      }
    }
  }

  if (!is_sorted && self->addr_index->len > 1) {
    g_array_sort(self->addr_index, cmp_addr_entry);
  }

  g_list_store_splice(self->store, 0, old_len, items->pdata, items->len);
}

void
amiga_disasm_view_update_state(AmigaDisasmView *self,
                               uint32_t         current_pc,
                               GHashTable      *bp_set)
{
  g_return_if_fail(AMIGA_IS_DISASM_VIEW(self));
  self->current_pc = current_pc;
  copy_bp_set(self, bp_set);

  if (!self->bound_rows) return;
  GHashTableIter iter;
  gpointer key = NULL;
  g_hash_table_iter_init(&iter, self->bound_rows);
  while (g_hash_table_iter_next(&iter, &key, NULL)) {
    DisasmRowWidgets *rw = key;
    if (rw->bound_item) {
      sync_row_pc_bp(self, rw, rw->bound_item);
    }
  }
}

static void
sync_nav_buttons(AmigaDisasmView *self)
{
  gtk_widget_set_sensitive(self->btn_back, self->nav_idx > 0);
  gtk_widget_set_sensitive(
      self->btn_fwd, self->nav_idx >= 0 && (guint)(self->nav_idx + 1) < self->nav_history->len);
}

void
amiga_disasm_view_go_to(AmigaDisasmView *self, uint32_t addr, bool push_history)
{
  g_return_if_fail(AMIGA_IS_DISASM_VIEW(self));
  self->base_addr = addr;
  if (push_history) {
    if (self->nav_idx + 1 < (int)self->nav_history->len) {
      g_array_set_size(self->nav_history, (guint)(self->nav_idx + 1));
    }
    g_array_append_val(self->nav_history, addr);
    self->nav_idx = (int)self->nav_history->len - 1;
    sync_nav_buttons(self);
  }
  g_autofree char *s = g_strdup_printf("$%08X", addr);
  gtk_editable_set_text(GTK_EDITABLE(self->entry_goto), s);

  if (self->offline_mode && self->addr_index && self->addr_index->len > 0) {
    /* Lower-bound binary search on sorted instruction addresses */
    guint lo = 0;
    guint hi = self->addr_index->len;
    while (lo < hi) {
      guint mid = lo + (hi - lo) / 2u;
      const DisasmAddrEntry *e = &g_array_index(self->addr_index, DisasmAddrEntry, mid);
      if (e->addr < addr) {
        lo = mid + 1u;
      } else {
        hi = mid;
      }
    }

    guint best_row = 0;
    if (lo < self->addr_index->len &&
        g_array_index(self->addr_index, DisasmAddrEntry, lo).addr == addr) {
      best_row = g_array_index(self->addr_index, DisasmAddrEntry, lo).row_idx;
    } else if (lo == 0) {
      best_row = g_array_index(self->addr_index, DisasmAddrEntry, 0).row_idx;
    } else if (lo >= self->addr_index->len) {
      best_row = g_array_index(self->addr_index, DisasmAddrEntry, self->addr_index->len - 1u).row_idx;
    } else {
      const DisasmAddrEntry *prev = &g_array_index(self->addr_index, DisasmAddrEntry, lo - 1u);
      const DisasmAddrEntry *next = &g_array_index(self->addr_index, DisasmAddrEntry, lo);
      uint32_t d_prev = addr - prev->addr;
      uint32_t d_next = next->addr - addr;
      best_row = (d_prev <= d_next) ? prev->row_idx : next->row_idx;
    }

    gtk_selection_model_select_item(GTK_SELECTION_MODEL(self->selection), best_row, TRUE);
    gtk_list_view_scroll_to(GTK_LIST_VIEW(self->listview), best_row, GTK_LIST_SCROLL_FOCUS, NULL);
    return;
  }

  if (self->cbs.fetch_disasm) {
    self->cbs.fetch_disasm(self, addr, 64, self->user_data);
  }
}

void
amiga_disasm_view_focus_goto(AmigaDisasmView *self)
{
  g_return_if_fail(AMIGA_IS_DISASM_VIEW(self));
  gtk_widget_grab_focus(self->entry_goto);
  gtk_editable_select_region(GTK_EDITABLE(self->entry_goto), 0, -1);
}

bool
amiga_disasm_view_nav_back(AmigaDisasmView *self)
{
  g_return_val_if_fail(AMIGA_IS_DISASM_VIEW(self), false);
  if (self->nav_idx <= 0) return false;
  self->nav_idx--;
  sync_nav_buttons(self);
  uint32_t addr = g_array_index(self->nav_history, uint32_t, (guint)self->nav_idx);
  amiga_disasm_view_go_to(self, addr, false);
  return true;
}

bool
amiga_disasm_view_nav_fwd(AmigaDisasmView *self)
{
  g_return_val_if_fail(AMIGA_IS_DISASM_VIEW(self), false);
  if (self->nav_idx < 0 || (guint)(self->nav_idx + 1) >= self->nav_history->len) return false;
  self->nav_idx++;
  sync_nav_buttons(self);
  uint32_t addr = g_array_index(self->nav_history, uint32_t, (guint)self->nav_idx);
  amiga_disasm_view_go_to(self, addr, false);
  return true;
}

bool
amiga_disasm_view_get_follow_pc(AmigaDisasmView *self)
{
  g_return_val_if_fail(AMIGA_IS_DISASM_VIEW(self), true);
  return gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(self->toggle_follow));
}

uint32_t
amiga_disasm_view_get_base_addr(AmigaDisasmView *self)
{
  g_return_val_if_fail(AMIGA_IS_DISASM_VIEW(self), 0);
  return self->base_addr;
}
