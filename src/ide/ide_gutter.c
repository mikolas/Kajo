#include "ide_gutter.h"

#include <math.h>
#include <pango/pangocairo.h>

struct _KajoIdeGutterRenderer {
  GtkSourceGutterRenderer      parent_instance;
  IdeBuffer                   *ide_buf;
  IdeGutterBreakpointToggledCb bp_cb;
  gpointer                     bp_cb_data;
  IdeGutterConditionalBpCb     cond_bp_cb;
  gpointer                     cond_bp_cb_data;
  IdeGutterAnnotateLineCb      annotate_cb;
  gpointer                     annotate_cb_data;
  int                          annotate_width_px;
  char                        *font_family;
  int                          font_size_px;
  gboolean                     relative_numbers;
  GWeakRef                     sbuf_weak;
  gulong                       cursor_sig_id;
  int                          last_cursor_line;

  /* Cached font descriptions rebuilt on init and font change */
  PangoFontDescription        *font_desc_normal;
  PangoFontDescription        *font_desc_bold;
  PangoFontDescription        *font_desc_ann;

  /* Per-frame resources initialized in begin() and released in end() */
  cairo_t                     *frame_cr;
  PangoLayout                 *frame_layout;
  guint                        frame_cursor_line_1based;
  guint                        frame_pc_line;
  double                       frame_y0;
  double                       frame_span_h;
};

static void
rebuild_font_descs(KajoIdeGutterRenderer *self)
{
  const char *family = (self->font_family && self->font_family[0] != '\0')
                         ? self->font_family
                         : "Fira Code";
  int base_px = self->font_size_px > 0 ? self->font_size_px : 13;
  int pt = MAX(7, base_px - 4);
  int ann_pt = MAX(9, base_px - 2);

  g_clear_pointer(&self->font_desc_normal, pango_font_description_free);
  g_clear_pointer(&self->font_desc_bold, pango_font_description_free);
  g_clear_pointer(&self->font_desc_ann, pango_font_description_free);

  g_autofree char *fstr_normal = g_strdup_printf("%s %d", family, pt);
  g_autofree char *fstr_bold = g_strdup_printf("%s Bold %d", family, pt);
  g_autofree char *fstr_ann = g_strdup_printf("%s %d", family, ann_pt);

  self->font_desc_normal = pango_font_description_from_string(fstr_normal);
  self->font_desc_bold = pango_font_description_from_string(fstr_bold);
  self->font_desc_ann = pango_font_description_from_string(fstr_ann);
}

static inline void
gutter_get_line_extent(GtkSourceGutterLines                *lines,
                       guint                                line,
                       GtkSourceGutterRendererAlignmentMode mode,
                       double                              *y,
                       double                              *h)
{
#if GTK_SOURCE_CHECK_VERSION(5, 18, 0)
  gtk_source_gutter_lines_get_line_extent(lines, line, mode, y, h);
#else
  gint yi = 0;
  gint hi = 0;
  gtk_source_gutter_lines_get_line_yrange(lines, line, mode, &yi, &hi);
  if (y) *y = (double)yi;
  if (h) *h = (double)hi;
#endif
}

G_DEFINE_FINAL_TYPE(KajoIdeGutterRenderer,
                    kajo_ide_gutter_renderer,
                    GTK_SOURCE_TYPE_GUTTER_RENDERER)

static void
detach_buffer_cursor_signal(KajoIdeGutterRenderer *self)
{
  g_autoptr(GtkSourceBuffer) sbuf = g_weak_ref_get(&self->sbuf_weak);
  if (sbuf != NULL && self->cursor_sig_id != 0) {
    g_signal_handler_disconnect(sbuf, self->cursor_sig_id);
  }
  self->cursor_sig_id = 0;
  g_weak_ref_set(&self->sbuf_weak, NULL);
  self->last_cursor_line = -1;
}

static void
on_buffer_cursor_moved(GObject    *obj,
                       GParamSpec *pspec G_GNUC_UNUSED,
                       gpointer    user_data)
{
  KajoIdeGutterRenderer *self = KAJO_IDE_GUTTER_RENDERER(user_data);
  if (!self->relative_numbers) {
    return;
  }
  GtkTextBuffer *tbuf = GTK_TEXT_BUFFER(obj);
  GtkTextMark *insert = gtk_text_buffer_get_insert(tbuf);
  if (insert == NULL) {
    return;
  }
  GtkTextIter cur;
  gtk_text_buffer_get_iter_at_mark(tbuf, &cur, insert);
  int line = gtk_text_iter_get_line(&cur);
  if (line != self->last_cursor_line) {
    self->last_cursor_line = line;
    gtk_widget_queue_draw(GTK_WIDGET(self));
  }
}

static void
attach_buffer_cursor_signal(KajoIdeGutterRenderer *self)
{
  detach_buffer_cursor_signal(self);
  if (self->ide_buf == NULL) {
    return;
  }
  GtkSourceBuffer *sbuf = ide_buffer_get_source_buffer(self->ide_buf);
  if (sbuf == NULL) {
    return;
  }
  g_weak_ref_set(&self->sbuf_weak, sbuf);
  self->cursor_sig_id = g_signal_connect_object(sbuf,
                                                "notify::cursor-position",
                                                G_CALLBACK(on_buffer_cursor_moved),
                                                self,
                                                0);
}

static void
kajo_ide_gutter_renderer_dispose(GObject *object)
{
  KajoIdeGutterRenderer *self = KAJO_IDE_GUTTER_RENDERER(object);
  detach_buffer_cursor_signal(self);
  g_clear_pointer(&self->frame_cr, cairo_destroy);
  g_clear_object(&self->frame_layout);
  G_OBJECT_CLASS(kajo_ide_gutter_renderer_parent_class)->dispose(object);
}

static void
kajo_ide_gutter_renderer_finalize(GObject *object)
{
  KajoIdeGutterRenderer *self = KAJO_IDE_GUTTER_RENDERER(object);
  g_weak_ref_clear(&self->sbuf_weak);
  g_clear_pointer(&self->frame_cr, cairo_destroy);
  g_clear_object(&self->frame_layout);
  g_clear_pointer(&self->font_desc_normal, pango_font_description_free);
  g_clear_pointer(&self->font_desc_bold, pango_font_description_free);
  g_clear_pointer(&self->font_desc_ann, pango_font_description_free);
  g_free(self->font_family);
  G_OBJECT_CLASS(kajo_ide_gutter_renderer_parent_class)->finalize(object);
}

static void
kajo_ide_gutter_renderer_measure(GtkWidget      *widget,
                                 GtkOrientation  orientation,
                                 int             for_size,
                                 int            *minimum,
                                 int            *natural,
                                 int            *minimum_baseline,
                                 int            *natural_baseline)
{
  KajoIdeGutterRenderer *self = KAJO_IDE_GUTTER_RENDERER(widget);
  (void)for_size;
  int extra = (self->annotate_cb != NULL && self->annotate_width_px > 0) ? self->annotate_width_px : 0;
  if (orientation == GTK_ORIENTATION_HORIZONTAL) {
    *minimum = 68 + extra;
    *natural = 68 + extra;
  } else {
    *minimum = 0;
    *natural = 0;
  }
  *minimum_baseline = -1;
  *natural_baseline = -1;
}

static inline gboolean
is_ascii_ws(gunichar c)
{
  return c < 0x80 && g_ascii_isspace((gchar)c);
}

gboolean
ide_gutter_line_has_fold_start(IdeBuffer *ide_buf, guint line_0based)
{
  if (!ide_buf) return FALSE;
  GtkSourceBuffer *sbuf = ide_buffer_get_source_buffer(ide_buf);
  if (!sbuf) return FALSE;
  GtkTextBuffer *tbuf = GTK_TEXT_BUFFER(sbuf);
  GtkTextIter start, end;
  gtk_text_buffer_get_iter_at_line(tbuf, &start, (int)line_0based);
  end = start;
  if (!gtk_text_iter_ends_line(&end)) {
    gtk_text_iter_forward_to_line_end(&end);
  }
  if (gtk_text_iter_equal(&start, &end)) {
    return FALSE;
  }

  /* Skip leading ASCII whitespace to match g_strstrip() without copying text. */
  while (gtk_text_iter_compare(&start, &end) < 0) {
    gunichar c = gtk_text_iter_get_char(&start);
    if (!is_ascii_ws(c)) {
      break;
    }
    if (!gtk_text_iter_forward_char(&start)) {
      break;
    }
  }
  if (gtk_text_iter_compare(&start, &end) >= 0) {
    return FALSE;
  }

  /* Skip trailing ASCII whitespace and check for trailing '{'. */
  while (gtk_text_iter_compare(&end, &start) > 0) {
    GtkTextIter prev = end;
    if (!gtk_text_iter_backward_char(&prev)) {
      break;
    }
    gunichar c = gtk_text_iter_get_char(&prev);
    if (!is_ascii_ws(c)) {
      if (c == '{') {
        return TRUE;
      }
      break;
    }
    end = prev;
  }

  /* Check for Markdown heading prefix "# " or "##" within the trimmed range. */
  if (gtk_text_iter_get_char(&start) == '#') {
    GtkTextIter next = start;
    if (gtk_text_iter_forward_char(&next) && gtk_text_iter_compare(&next, &end) < 0) {
      gunichar c2 = gtk_text_iter_get_char(&next);
      if (c2 == ' ' || c2 == '#') {
        return TRUE;
      }
    }
  }
  return FALSE;
}

static void
kajo_ide_gutter_renderer_begin(GtkSourceGutterRenderer *renderer,
                               GtkSourceGutterLines    *lines)
{
  KajoIdeGutterRenderer *self = KAJO_IDE_GUTTER_RENDERER(renderer);

  g_clear_pointer(&self->frame_cr, cairo_destroy);
  g_clear_object(&self->frame_layout);

  self->frame_pc_line = self->ide_buf ? ide_buffer_get_dap_pc_line(self->ide_buf) : 0;
  self->frame_cursor_line_1based = 0;
  if (self->relative_numbers && self->ide_buf != NULL) {
    GtkSourceBuffer *sbuf = ide_buffer_get_source_buffer(self->ide_buf);
    if (sbuf != NULL) {
      GtkTextMark *insert = gtk_text_buffer_get_insert(GTK_TEXT_BUFFER(sbuf));
      if (insert != NULL) {
        GtkTextIter cur;
        gtk_text_buffer_get_iter_at_mark(GTK_TEXT_BUFFER(sbuf), &cur, insert);
        self->frame_cursor_line_1based = (guint)gtk_text_iter_get_line(&cur) + 1;
      }
    }
  }

  /* Create one PangoLayout per frame from the widget's current PangoContext
   * so DPI / font-context changes take effect automatically. */
  self->frame_layout = gtk_widget_create_pango_layout(GTK_WIDGET(self), "");

  self->frame_y0 = 0.0;
  self->frame_span_h = 0.0;
  if (lines != NULL) {
    guint first = gtk_source_gutter_lines_get_first(lines);
    guint last = gtk_source_gutter_lines_get_last(lines);
    double y_first = 0.0, h_first = 0.0;
    gutter_get_line_extent(lines,
                           first,
                           GTK_SOURCE_GUTTER_RENDERER_ALIGNMENT_MODE_CELL,
                           &y_first,
                           &h_first);
    double y_end = y_first + MAX(0.0, h_first);
    if (last > first) {
      double y_last = 0.0, h_last = 0.0;
      gutter_get_line_extent(lines,
                             last,
                             GTK_SOURCE_GUTTER_RENDERER_ALIGNMENT_MODE_CELL,
                             &y_last,
                             &h_last);
      if (y_last + h_last > y_end) {
        y_end = y_last + h_last;
      }
    }
    self->frame_y0 = y_first;
    self->frame_span_h = MAX(0.0, y_end - y_first);
  }
}

static void
kajo_ide_gutter_renderer_end(GtkSourceGutterRenderer *renderer)
{
  KajoIdeGutterRenderer *self = KAJO_IDE_GUTTER_RENDERER(renderer);

  g_clear_pointer(&self->frame_cr, cairo_destroy);
  g_clear_object(&self->frame_layout);
  self->frame_y0 = 0.0;
  self->frame_span_h = 0.0;
}

static void
kajo_ide_gutter_renderer_snapshot_line(GtkSourceGutterRenderer *renderer,
                                       GtkSnapshot             *snapshot,
                                       GtkSourceGutterLines    *lines,
                                       guint                    line)
{
  KajoIdeGutterRenderer *self = KAJO_IDE_GUTTER_RENDERER(renderer);

  double y = 0.0;
  double h = 0.0;
  gutter_get_line_extent(lines,
                         line,
                         GTK_SOURCE_GUTTER_RENDERER_ALIGNMENT_MODE_CELL,
                         &y,
                         &h);
  if (h <= 0.0) {
    return;
  }

  guint line_1based = line + 1;
  gboolean is_cursor_line = gtk_source_gutter_lines_is_cursor(lines, line);
  gboolean has_bp = self->ide_buf ? ide_buffer_has_breakpoint(self->ide_buf, line_1based) : FALSE;
  const IdeDiagnostic *diag = self->ide_buf ? ide_buffer_get_line_diagnostic(self->ide_buf, line_1based) : NULL;
  guint pc_line = self->frame_pc_line;
  IdeDiffState diff_state = self->ide_buf ? ide_buffer_get_line_diff(self->ide_buf, line_1based) : IDE_DIFF_NONE;
  gboolean has_fold = ide_gutter_line_has_fold_start(self->ide_buf, line);

  int extra = (self->annotate_cb != NULL && self->annotate_width_px > 0) ? self->annotate_width_px : 0;
  float total_w = (float)(68 + extra);
  if (self->frame_cr == NULL) {
    double span_y = self->frame_span_h > 0.0 ? self->frame_y0 : y;
    double span_h = self->frame_span_h > 0.0 ? self->frame_span_h : h;
    if (y < span_y) {
      span_h += (span_y - y);
      span_y = y;
    }
    if (y + h > span_y + span_h) {
      span_h = (y + h) - span_y;
    }
    graphene_rect_t bounds = GRAPHENE_RECT_INIT(0.0f, (float)span_y, total_w, (float)span_h);
    self->frame_cr = gtk_snapshot_append_cairo(snapshot, &bounds);
  }
  cairo_t *cr = self->frame_cr;
  double cy = y + h * 0.5;

  /* Background cell tint (#121212 default, #171717 on active cursor line) */
  if (is_cursor_line) {
    cairo_set_source_rgb(cr, 0.090, 0.090, 0.090); /* #171717 */
  } else {
    cairo_set_source_rgb(cr, 0.071, 0.071, 0.071); /* #121212 */
  }
  cairo_rectangle(cr, 0.0, y, total_w, h);
  cairo_fill(cr);

  /* 1. DAP Breakpoint circle (● #e81123; amber ring #ff8c00 when conditional) at x = 6 */
  if (has_bp) {
    gboolean is_cond = self->ide_buf ? ide_buffer_has_breakpoint_condition(self->ide_buf, line_1based) : FALSE;
    cairo_set_source_rgb(cr, 0.910, 0.067, 0.137); /* #e81123 */
    cairo_arc(cr, 6.0, cy, is_cond ? 3.2 : 3.8, 0.0, 2.0 * G_PI);
    cairo_fill(cr);
    if (is_cond) {
      cairo_set_source_rgb(cr, 1.0, 0.549, 0.0); /* #ff8c00 */
      cairo_set_line_width(cr, 1.4);
      cairo_arc(cr, 6.0, cy, 4.3, 0.0, 2.0 * G_PI);
      cairo_stroke(cr);
    }
  }

  /* 2. Diagnostic indicator at x = 15 */
  if (diag != NULL) {
    if (diag->severity == IDE_DIAG_ERROR) {
      cairo_set_source_rgb(cr, 0.910, 0.067, 0.137); /* #e81123 */
      cairo_set_line_width(cr, 1.8);
      cairo_move_to(cr, 12.0, cy - 3.5);
      cairo_line_to(cr, 18.0, cy + 3.5);
      cairo_move_to(cr, 18.0, cy - 3.5);
      cairo_line_to(cr, 12.0, cy + 3.5);
      cairo_stroke(cr);
    } else if (diag->severity == IDE_DIAG_WARNING) {
      cairo_set_source_rgb(cr, 1.0, 0.549, 0.0); /* #ff8c00 */
      cairo_move_to(cr, 15.0, cy - 4.0);
      cairo_line_to(cr, 19.0, cy + 3.5);
      cairo_line_to(cr, 11.0, cy + 3.5);
      cairo_close_path(cr);
      cairo_fill(cr);
    } else {
      cairo_set_source_rgb(cr, 0.0, 0.847, 0.941); /* #00d8f0 */
      cairo_arc(cr, 15.0, cy, 3.0, 0.0, 2.0 * G_PI);
      cairo_fill(cr);
    }
  }

  /* 3. DAP Execution PC arrow (▶ #ffd700) at x = 23 */
  if (pc_line == line_1based && pc_line > 0) {
    cairo_set_source_rgb(cr, 1.0, 0.843, 0.0); /* #ffd700 */
    cairo_move_to(cr, 20.0, cy - 4.5);
    cairo_line_to(cr, 26.5, cy);
    cairo_line_to(cr, 20.0, cy + 4.5);
    cairo_close_path(cr);
    cairo_fill(cr);
  }

  /* 4. Right-aligned Line Number at x = 25..49 */
  guint display_line = ide_gutter_display_line_number(line_1based,
                                                      self->frame_cursor_line_1based,
                                                      self->relative_numbers);
  char num_buf[16];
  g_snprintf(num_buf, sizeof(num_buf), "%u", display_line);
  if (self->frame_layout == NULL) {
    self->frame_layout = gtk_widget_create_pango_layout(GTK_WIDGET(self), "");
  }
  PangoLayout *layout = self->frame_layout;
  pango_layout_set_font_description(layout,
                                    is_cursor_line ? self->font_desc_bold : self->font_desc_normal);
  pango_layout_set_text(layout, num_buf, -1);
  int tw = 0, th = 0;
  pango_layout_get_pixel_size(layout, &tw, &th);

  if (is_cursor_line) {
    /* Gallery spec: active cursor line number in bold @metro-accent (#0078d4 / #1890ef) */
    cairo_set_source_rgb(cr, 0.094, 0.565, 0.937);
  } else {
    cairo_set_source_rgb(cr, 0.400, 0.400, 0.400); /* #666666 */
  }
  cairo_move_to(cr, 49.0 - tw, y + (h - th) * 0.5);
  pango_cairo_show_layout(cr, layout);

  /* 5. Git / Agent Diff vertical bar at x = 52..55 */
  if (diff_state != IDE_DIFF_NONE) {
    switch (diff_state) {
      case IDE_DIFF_ADDED:
        cairo_set_source_rgb(cr, 0.063, 0.537, 0.243); /* #10893e */
        break;
      case IDE_DIFF_MODIFIED:
        cairo_set_source_rgb(cr, 0.0, 0.471, 0.831); /* #0078d4 */
        break;
      case IDE_DIFF_DELETED:
        cairo_set_source_rgb(cr, 0.910, 0.067, 0.137); /* #e81123 */
        break;
      case IDE_DIFF_AGENT:
      default:
        cairo_set_source_rgb(cr, 0.706, 0.0, 0.620); /* #b4009e */
        break;
    }
    cairo_rectangle(cr, 52.0, y + 1.0, 3.0, MAX(2.0, h - 2.0));
    cairo_fill(cr);
  }

  /* 6. Fold Indicator Chevron (▾ #666666) at x = 58..64 */
  if (has_fold) {
    cairo_set_source_rgb(cr, 0.45, 0.45, 0.45);
    cairo_move_to(cr, 58.5, cy - 2.0);
    cairo_line_to(cr, 63.5, cy - 2.0);
    cairo_line_to(cr, 61.0, cy + 2.5);
    cairo_close_path(cr);
    cairo_fill(cr);
  }

  /* 7. Optional Column 7 Annotation (e.g. 68000 cycles in kajo-amiga) */
  if (extra > 0) {
    cairo_set_source_rgb(cr, 0.133, 0.133, 0.133);
    cairo_rectangle(cr, 67.0, y, 1.0, h);
    cairo_fill(cr);

    char ann_buf[64] = {0};
    double r = 0.0, g = 0.847, b = 0.941; /* #00d8f0 */
    if (self->annotate_cb(self->ide_buf, line_1based, ann_buf, sizeof(ann_buf),
                          &r, &g, &b, self->annotate_cb_data) &&
        ann_buf[0] != '\0') {
      pango_layout_set_font_description(layout, self->font_desc_ann);
      pango_layout_set_text(layout, ann_buf, -1);
      int aw = 0, ah = 0;
      pango_layout_get_pixel_size(layout, &aw, &ah);
      cairo_set_source_rgb(cr, r, g, b);
      cairo_move_to(cr, (double)(68 + extra - 5) - aw, y + (h - ah) * 0.5);
      pango_cairo_show_layout(cr, layout);
    }
  }

  /* Subtle right separator line (#222222) */
  cairo_set_source_rgb(cr, 0.133, 0.133, 0.133);
  cairo_rectangle(cr, (double)total_w - 1.0, y, 1.0, h);
  cairo_fill(cr);
}

static gboolean
kajo_ide_gutter_renderer_query_activatable(GtkSourceGutterRenderer *renderer,
                                           GtkTextIter             *iter,
                                           GdkRectangle            *area)
{
  return TRUE;
}

static void
kajo_ide_gutter_renderer_activate(GtkSourceGutterRenderer *renderer,
                                  GtkTextIter             *iter,
                                  GdkRectangle            *area,
                                  guint                    button,
                                  GdkModifierType          state,
                                  gint                     n_presses)
{
  KajoIdeGutterRenderer *self = KAJO_IDE_GUTTER_RENDERER(renderer);
  if (self->ide_buf == NULL || iter == NULL || button != GDK_BUTTON_PRIMARY) {
    return;
  }

  guint line_1based = (guint)gtk_text_iter_get_line(iter) + 1;
  if ((state & GDK_SHIFT_MASK) != 0 && self->cond_bp_cb != NULL) {
    self->cond_bp_cb(self->ide_buf, line_1based, self->cond_bp_cb_data);
    return;
  }
  gboolean enabled = ide_buffer_toggle_breakpoint(self->ide_buf, line_1based);
  gtk_widget_queue_draw(GTK_WIDGET(self));
  if (self->bp_cb != NULL) {
    self->bp_cb(self->ide_buf, line_1based, enabled, self->bp_cb_data);
  }
}

static void
kajo_ide_gutter_renderer_class_init(KajoIdeGutterRendererClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS(klass);
  GtkWidgetClass *widget_class = GTK_WIDGET_CLASS(klass);
  GtkSourceGutterRendererClass *renderer_class = GTK_SOURCE_GUTTER_RENDERER_CLASS(klass);

  object_class->dispose = kajo_ide_gutter_renderer_dispose;
  object_class->finalize = kajo_ide_gutter_renderer_finalize;
  widget_class->measure = kajo_ide_gutter_renderer_measure;
  renderer_class->begin = kajo_ide_gutter_renderer_begin;
  renderer_class->snapshot_line = kajo_ide_gutter_renderer_snapshot_line;
  renderer_class->end = kajo_ide_gutter_renderer_end;
  renderer_class->query_activatable = kajo_ide_gutter_renderer_query_activatable;
  renderer_class->activate = kajo_ide_gutter_renderer_activate;
}

static void
kajo_ide_gutter_renderer_init(KajoIdeGutterRenderer *self)
{
  self->font_family = g_strdup("Fira Code");
  self->font_size_px = 13;
  self->relative_numbers = FALSE;
  self->last_cursor_line = -1;
  g_weak_ref_init(&self->sbuf_weak, NULL);
  rebuild_font_descs(self);
  gtk_widget_add_css_class(GTK_WIDGET(self), "ide-gutter-renderer");
}

GtkSourceGutterRenderer *
kajo_ide_gutter_renderer_new(IdeBuffer *buf)
{
  KajoIdeGutterRenderer *self = g_object_new(KAJO_TYPE_IDE_GUTTER_RENDERER, NULL);
  self->ide_buf = buf;
  attach_buffer_cursor_signal(self);
  return GTK_SOURCE_GUTTER_RENDERER(self);
}

void
kajo_ide_gutter_renderer_set_buffer(KajoIdeGutterRenderer *self, IdeBuffer *buf)
{
  g_return_if_fail(KAJO_IS_IDE_GUTTER_RENDERER(self));
  self->ide_buf = buf;
  attach_buffer_cursor_signal(self);
  gtk_widget_queue_draw(GTK_WIDGET(self));
}

void
kajo_ide_gutter_renderer_set_breakpoint_callback(KajoIdeGutterRenderer       *self,
                                                 IdeGutterBreakpointToggledCb cb,
                                                 gpointer                     user_data)
{
  g_return_if_fail(KAJO_IS_IDE_GUTTER_RENDERER(self));
  self->bp_cb = cb;
  self->bp_cb_data = user_data;
}

void
kajo_ide_gutter_renderer_set_conditional_bp_callback(KajoIdeGutterRenderer   *self,
                                                     IdeGutterConditionalBpCb cb,
                                                     gpointer                 user_data)
{
  g_return_if_fail(KAJO_IS_IDE_GUTTER_RENDERER(self));
  self->cond_bp_cb = cb;
  self->cond_bp_cb_data = user_data;
}

void
kajo_ide_gutter_renderer_set_annotation_callback(KajoIdeGutterRenderer  *self,
                                                 IdeGutterAnnotateLineCb cb,
                                                 int                     width_px,
                                                 gpointer                user_data)
{
  g_return_if_fail(KAJO_IS_IDE_GUTTER_RENDERER(self));
  self->annotate_cb = cb;
  self->annotate_cb_data = user_data;
  self->annotate_width_px = CLAMP(width_px, 0, 160);
  gtk_widget_queue_resize(GTK_WIDGET(self));
  gtk_widget_queue_draw(GTK_WIDGET(self));
}

void
kajo_ide_gutter_renderer_set_font(KajoIdeGutterRenderer *self,
                                  const char            *font_family,
                                  int                    font_size_px)
{
  g_return_if_fail(KAJO_IS_IDE_GUTTER_RENDERER(self));
  char *new_family = g_strdup((font_family && font_family[0] != '\0') ? font_family : "Fira Code");
  g_free(self->font_family);
  self->font_family = new_family;
  self->font_size_px = CLAMP(font_size_px, 9, 28);
  rebuild_font_descs(self);
  gtk_widget_queue_draw(GTK_WIDGET(self));
}

guint
ide_gutter_display_line_number(guint    line_1based,
                               guint    cursor_line_1based,
                               gboolean relative)
{
  if (!relative || cursor_line_1based == 0 || line_1based == cursor_line_1based) {
    return line_1based;
  }
  return line_1based > cursor_line_1based
    ? (line_1based - cursor_line_1based)
    : (cursor_line_1based - line_1based);
}

void
kajo_ide_gutter_renderer_set_relative_numbers(KajoIdeGutterRenderer *self,
                                              gboolean               relative)
{
  g_return_if_fail(KAJO_IS_IDE_GUTTER_RENDERER(self));
  gboolean normalized = relative ? TRUE : FALSE;
  if (self->relative_numbers != normalized) {
    self->relative_numbers = normalized;
    self->last_cursor_line = -1;
    gtk_widget_queue_draw(GTK_WIDGET(self));
  }
}

gboolean
kajo_ide_gutter_renderer_get_relative_numbers(KajoIdeGutterRenderer *self)
{
  g_return_val_if_fail(KAJO_IS_IDE_GUTTER_RENDERER(self), FALSE);
  return self->relative_numbers;
}
