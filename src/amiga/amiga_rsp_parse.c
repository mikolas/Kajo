#include "amiga_rsp_private.h"

#include <ctype.h>
#include <errno.h>
#include <json-glib/json-glib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void
amiga_stop_event_clear(AmigaStopEvent *ev)
{
  if (!ev) return;
  g_clear_pointer(&ev->entry_proc, g_free);
  g_clear_pointer(&ev->watch_kind, g_free);
  g_clear_pointer(&ev->raw, g_free);
}

void
amiga_stop_event_free(AmigaStopEvent *ev)
{
  if (!ev) return;
  amiga_stop_event_clear(ev);
  g_free(ev);
}

static void
amiga_segment_info_free(AmigaSegmentInfo *si)
{
  g_free(si);
}

void
amiga_segment_list_free(AmigaSegmentList *sl)
{
  if (!sl) return;
  g_free(sl->name);
  g_free(sl->command);
  if (sl->segments) g_ptr_array_unref(sl->segments);
  g_free(sl);
}

void
amiga_task_info_free(AmigaTaskInfo *ti)
{
  if (!ti) return;
  g_free(ti->name);
  g_free(ti->list_name);
  g_free(ti);
}

void
amiga_mem_region_free(AmigaMemRegion *mr)
{
  if (!mr) return;
  g_free(mr->type);
  g_free(mr->name);
  g_free(mr);
}

/* ─── Pure Helpers ─── */

uint8_t
amiga_rsp_checksum(const char *payload, size_t len)
{
  uint8_t sum = 0;
  if (!payload) return 0;
  for (size_t i = 0; i < len; i++) {
    sum = (uint8_t)(sum + (uint8_t)payload[i]);
  }
  return sum;
}

char *
amiga_rsp_frame_packet(const char *payload)
{
  const char *p = payload ? payload : "";
  size_t len = strlen(p);
  uint8_t cs = amiga_rsp_checksum(p, len);
  return g_strdup_printf("$%s#%02x", p, (unsigned)cs);
}

char *
amiga_rsp_hex_encode(const uint8_t *data, size_t len)
{
  static const char hex[] = "0123456789abcdef";
  char *out = g_malloc(len * 2u + 1u);
  for (size_t i = 0; i < len; i++) {
    out[i * 2u]      = hex[(data[i] >> 4) & 0x0Fu];
    out[i * 2u + 1u] = hex[data[i] & 0x0Fu];
  }
  out[len * 2u] = '\0';
  return out;
}

int
amiga_rsp_hex_nibble(char c)
{
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

bool
amiga_rsp_hex_decode(const char *hex, uint8_t **out_bytes, size_t *out_len)
{
  if (!hex || !out_bytes || !out_len) return false;
  size_t hlen = strlen(hex);
  if ((hlen % 2u) != 0) return false;
  size_t n = hlen / 2u;
  uint8_t *buf = g_malloc(n + 1u);
  for (size_t i = 0; i < n; i++) {
    int hi = amiga_rsp_hex_nibble(hex[i * 2u]);
    int lo = amiga_rsp_hex_nibble(hex[i * 2u + 1u]);
    if (hi < 0 || lo < 0) {
      g_free(buf);
      return false;
    }
    buf[i] = (uint8_t)((hi << 4) | lo);
  }
  buf[n] = '\0';
  *out_bytes = buf;
  *out_len = n;
  return true;
}

char *
amiga_rsp_expand_rle(const char *payload, size_t len)
{
  if (!payload) return g_strdup("");
  GString *out = g_string_sized_new(len);
  for (size_t i = 0; i < len; i++) {
    if (payload[i] == '*' && i + 1 < len && out->len > 0) {
      unsigned char rc = (unsigned char)payload[i + 1];
      if (rc >= 32u) {
        size_t repeat = (size_t)(rc - 29u);
        char ch = out->str[out->len - 1];
        for (size_t k = 0; k < repeat; k++) {
          g_string_append_c(out, ch);
        }
        i++;
        continue;
      }
    }
    g_string_append_c(out, payload[i]);
  }
  return g_string_free(out, FALSE);
}

bool
amiga_rsp_parse_regs_g(const char *hex_reply, AmigaCpuRegs *out_regs)
{
  if (!hex_reply || !out_regs) return false;
  g_autofree uint8_t *raw = NULL;
  size_t len = 0;
  if (!amiga_rsp_hex_decode(hex_reply, &raw, &len) || len < 18u * 4u) {
    return false;
  }
  memset(out_regs, 0, sizeof(*out_regs));
  uint32_t vals[18];
  for (size_t i = 0; i < 18; i++) {
    const uint8_t *p = raw + i * 4u;
    vals[i] = ((uint32_t)p[0] << 24) |
              ((uint32_t)p[1] << 16) |
              ((uint32_t)p[2] << 8)  |
              (uint32_t)p[3];
  }
  for (int i = 0; i < 8; i++) out_regs->d[i] = vals[i];
  for (int i = 0; i < 8; i++) out_regs->a[i] = vals[8 + i];
  out_regs->sr = vals[16];
  out_regs->pc = vals[17];
  return true;
}

static void
put_be32(uint8_t *p, uint32_t v)
{
  p[0] = (uint8_t)((v >> 24) & 0xFFu);
  p[1] = (uint8_t)((v >> 16) & 0xFFu);
  p[2] = (uint8_t)((v >> 8)  & 0xFFu);
  p[3] = (uint8_t)(v & 0xFFu);
}

char *
amiga_rsp_format_regs_G(const AmigaCpuRegs *regs)
{
  if (!regs) return NULL;
  uint8_t raw[18 * 4];
  for (int i = 0; i < 8; i++) put_be32(raw + (size_t)i * 4u, regs->d[i]);
  for (int i = 0; i < 8; i++) put_be32(raw + (size_t)(8 + i) * 4u, regs->a[i]);
  put_be32(raw + 16u * 4u, regs->sr);
  put_be32(raw + 17u * 4u, regs->pc);
  g_autofree char *hex = amiga_rsp_hex_encode(raw, sizeof(raw));
  return g_strdup_printf("G%s", hex);
}

bool
amiga_rsp_parse_stop_reply(const char *pkt, AmigaStopEvent *out_stop)
{
  if (!pkt || !out_stop || !pkt[0]) return false;
  memset(out_stop, 0, sizeof(*out_stop));
  out_stop->raw = g_strdup(pkt);

  char ch = pkt[0];
  if (ch == 'W' || ch == 'X') {
    out_stop->kind = AMIGA_STOP_EXIT;
    out_stop->exit_code = (int)strtol(pkt + 1, NULL, 16);
    return true;
  }
  if (ch == 'S') {
    out_stop->kind = AMIGA_STOP_SIGNAL;
    out_stop->signal_num = (uint8_t)strtoul(pkt + 1, NULL, 16);
    return true;
  }
  if (ch != 'T') {
    g_free(out_stop->raw);
    out_stop->raw = NULL;
    return false;
  }

  out_stop->kind = AMIGA_STOP_SIGNAL;
  if (isxdigit((unsigned char)pkt[1]) && isxdigit((unsigned char)pkt[2])) {
    char sigbuf[3] = { pkt[1], pkt[2], '\0' };
    out_stop->signal_num = (uint8_t)strtoul(sigbuf, NULL, 16);
  }
  const char *p = (strlen(pkt) >= 3) ? pkt + 3 : pkt + 1;
  g_auto(GStrv) pairs = g_strsplit(p, ";", -1);
  for (int i = 0; pairs[i] != NULL; i++) {
    if (!pairs[i][0]) continue;
    char *colon = strchr(pairs[i], ':');
    if (!colon) continue;
    *colon = '\0';
    const char *k = pairs[i];
    const char *v = colon + 1;
    if (g_strcmp0(k, "11") == 0) {
      out_stop->has_pc = true;
      out_stop->pc = (uint32_t)strtoul(v, NULL, 16);
    } else if (g_strcmp0(k, "winuae-entry") == 0) {
      out_stop->kind = AMIGA_STOP_WINUAE_ENTRY;
      g_free(out_stop->entry_proc);
      out_stop->entry_proc = g_strdup(v);
    } else if (g_strcmp0(k, "watch") == 0 ||
               g_strcmp0(k, "rwatch") == 0 ||
               g_strcmp0(k, "awatch") == 0) {
      out_stop->kind = AMIGA_STOP_WATCH;
      g_free(out_stop->watch_kind);
      out_stop->watch_kind = g_strdup(k);
      out_stop->watch_addr = (uint32_t)strtoul(v, NULL, 16);
    }
  }
  return true;
}

/* Safe JsonObject readers that never fire g_critical on missing/null keys */
static const char *
jobj_str(JsonObject *o, const char *k)
{
  if (!o || !json_object_has_member(o, k)) return NULL;
  JsonNode *n = json_object_get_member(o, k);
  if (!n || JSON_NODE_HOLDS_NULL(n) || json_node_get_value_type(n) != G_TYPE_STRING) return NULL;
  return json_node_get_string(n);
}

static uint64_t
jobj_u64(JsonObject *o, const char *k, uint64_t fallback)
{
  if (!o || !json_object_has_member(o, k)) return fallback;
  JsonNode *n = json_object_get_member(o, k);
  if (!n || JSON_NODE_HOLDS_NULL(n)) return fallback;
  GType t = json_node_get_value_type(n);
  if (t == G_TYPE_INT64) {
    gint64 v = json_node_get_int(n);
    return v >= 0 ? (uint64_t)v : fallback;
  }
  if (t == G_TYPE_STRING) {
    const char *s = json_node_get_string(n);
    if (s && s[0]) return g_ascii_strtoull(s, NULL, 0);
  }
  return fallback;
}

static bool
jobj_bool(JsonObject *o, const char *k, bool fallback)
{
  if (!o || !json_object_has_member(o, k)) return fallback;
  JsonNode *n = json_object_get_member(o, k);
  if (!n || JSON_NODE_HOLDS_NULL(n) || json_node_get_value_type(n) != G_TYPE_BOOLEAN) return fallback;
  return json_node_get_boolean(n);
}

static JsonObject *
parse_json_root_obj(const char *json_text, JsonParser **out_parser)
{
  if (!json_text || !json_text[0] || !out_parser) return NULL;
  JsonParser *p = json_parser_new();
  if (!json_parser_load_from_data(p, json_text, -1, NULL)) {
    g_object_unref(p);
    return NULL;
  }
  JsonNode *root = json_parser_get_root(p);
  if (!root || !JSON_NODE_HOLDS_OBJECT(root)) {
    g_object_unref(p);
    return NULL;
  }
  *out_parser = p;
  return json_node_get_object(root);
}

bool
amiga_rsp_parse_execution_status(const char *json_text, AmigaExecStatus *out_st)
{
  if (!out_st) return false;
  g_autoptr(JsonParser) parser = NULL;
  JsonObject *o = parse_json_root_obj(json_text, &parser);
  if (!o) return false;

  memset(out_st, 0, sizeof(*out_st));
  const char *ex = jobj_str(o, "execution");
  g_strlcpy(out_st->execution, ex ? ex : "unknown", sizeof(out_st->execution));
  out_st->debugger_stopped = jobj_bool(o, "debugger_stopped", false);
  out_st->host_pause = (int)jobj_u64(o, "host_pause", 0);
  out_st->frame = (uint32_t)jobj_u64(o, "frame", 0);
  out_st->vpos = (uint32_t)jobj_u64(o, "vpos", 0);
  out_st->hpos = (uint32_t)jobj_u64(o, "hpos", 0);
  out_st->cycles = jobj_u64(o, "cycles", 0);
  return true;
}

bool
amiga_rsp_parse_segments(const char *json_text, AmigaSegmentList **out_list)
{
  if (!out_list) return false;
  *out_list = NULL;
  g_autoptr(JsonParser) parser = NULL;
  JsonObject *o = parse_json_root_obj(json_text, &parser);
  if (!o) return false;

  AmigaSegmentList *sl = g_new0(AmigaSegmentList, 1);
  sl->process = (uint32_t)jobj_u64(o, "process", 0);
  sl->name = g_strdup(jobj_str(o, "name"));
  sl->command = g_strdup(jobj_str(o, "command"));
  sl->segments = g_ptr_array_new_with_free_func((GDestroyNotify)amiga_segment_info_free);

  if (json_object_has_member(o, "segments")) {
    JsonNode *sn = json_object_get_member(o, "segments");
    if (sn && JSON_NODE_HOLDS_ARRAY(sn)) {
      JsonArray *arr = json_node_get_array(sn);
      guint n = json_array_get_length(arr);
      for (guint i = 0; i < n; i++) {
        JsonObject *so = json_array_get_object_element(arr, i);
        if (!so) continue;
        AmigaSegmentInfo *si = g_new0(AmigaSegmentInfo, 1);
        si->index = (uint32_t)jobj_u64(so, "index", i);
        si->address = (uint32_t)jobj_u64(so, "address", 0);
        si->size = (uint32_t)jobj_u64(so, "size", 0);
        g_ptr_array_add(sl->segments, si);
      }
    }
  }

  *out_list = sl;
  return true;
}

bool
amiga_rsp_parse_tasks(const char *json_text, GPtrArray **out_tasks)
{
  if (!out_tasks) return false;
  *out_tasks = NULL;
  g_autoptr(JsonParser) parser = NULL;
  JsonObject *o = parse_json_root_obj(json_text, &parser);
  if (!o) return false;

  GPtrArray *out = g_ptr_array_new_with_free_func((GDestroyNotify)amiga_task_info_free);
  if (json_object_has_member(o, "tasks")) {
    JsonNode *tn = json_object_get_member(o, "tasks");
    if (tn && JSON_NODE_HOLDS_ARRAY(tn)) {
      JsonArray *arr = json_node_get_array(tn);
      guint n = json_array_get_length(arr);
      for (guint i = 0; i < n; i++) {
        JsonObject *to = json_array_get_object_element(arr, i);
        if (!to) continue;
        AmigaTaskInfo *ti = g_new0(AmigaTaskInfo, 1);
        ti->address = (uint32_t)jobj_u64(to, "address", 0);
        ti->name = g_strdup(jobj_str(to, "name"));
        ti->type = (uint32_t)jobj_u64(to, "type", 0);
        ti->state = (uint32_t)jobj_u64(to, "state", 0);
        ti->list_name = g_strdup(jobj_str(to, "list"));
        ti->signals_wait = (uint32_t)jobj_u64(to, "signals_wait", 0);
        ti->saved_sp = (uint32_t)jobj_u64(to, "saved_sp", 0);
        ti->stack_lower = (uint32_t)jobj_u64(to, "stack_lower", 0);
        ti->stack_upper = (uint32_t)jobj_u64(to, "stack_upper", 0);
        g_ptr_array_add(out, ti);
      }
    }
  }
  *out_tasks = out;
  return true;
}

bool
amiga_rsp_parse_guest_output(const char *json_text, GPtrArray **out_lines)
{
  if (!out_lines) return false;
  *out_lines = NULL;
  g_autoptr(JsonParser) parser = NULL;
  JsonObject *o = parse_json_root_obj(json_text, &parser);
  if (!o) return false;

  GPtrArray *out = g_ptr_array_new_with_free_func(g_free);
  const char *key = json_object_has_member(o, "records") ? "records"
                  : json_object_has_member(o, "entries") ? "entries"
                  : json_object_has_member(o, "lines") ? "lines" : NULL;
  if (key) {
    JsonNode *rn = json_object_get_member(o, key);
    if (rn && JSON_NODE_HOLDS_ARRAY(rn)) {
      JsonArray *arr = json_node_get_array(rn);
      guint n = json_array_get_length(arr);
      for (guint i = 0; i < n; i++) {
        JsonNode *el = json_array_get_element(arr, i);
        if (!el) continue;
        if (JSON_NODE_HOLDS_VALUE(el) && json_node_get_value_type(el) == G_TYPE_STRING) {
          g_ptr_array_add(out, g_strdup(json_node_get_string(el)));
        } else if (JSON_NODE_HOLDS_OBJECT(el)) {
          JsonObject *ro = json_node_get_object(el);
          const char *msg = jobj_str(ro, "text");
          if (!msg) msg = jobj_str(ro, "message");
          if (!msg) msg = jobj_str(ro, "line");
          if (msg) g_ptr_array_add(out, g_strdup(msg));
        }
      }
    }
  }
  *out_lines = out;
  return true;
}

bool
amiga_rsp_parse_watch_events(const char *json_text, GPtrArray **out_events)
{
  if (!out_events) return false;
  *out_events = NULL;
  g_autoptr(JsonParser) parser = NULL;
  JsonObject *o = parse_json_root_obj(json_text, &parser);
  if (!o) return false;

  GPtrArray *out = g_ptr_array_new_with_free_func(g_free);
  if (json_object_has_member(o, "events")) {
    JsonNode *en = json_object_get_member(o, "events");
    if (en && JSON_NODE_HOLDS_ARRAY(en)) {
      JsonArray *arr = json_node_get_array(en);
      guint n = json_array_get_length(arr);
      for (guint i = 0; i < n; i++) {
        JsonObject *eo = json_array_get_object_element(arr, i);
        if (!eo) continue;
        AmigaWatchEvent *ev = g_new0(AmigaWatchEvent, 1);
        ev->pc = (uint32_t)jobj_u64(eo, "pc", 0);
        ev->addr = (uint32_t)jobj_u64(eo, "addr", jobj_u64(eo, "address", 0));
        ev->size = (uint32_t)jobj_u64(eo, "size", 2);
        ev->rwi = (uint32_t)jobj_u64(eo, "rwi", 2);
        ev->src = (uint32_t)jobj_u64(eo, "src", 0);
        ev->old_val = (uint32_t)jobj_u64(eo, "old", jobj_u64(eo, "old_value", 0));
        ev->new_val = (uint32_t)jobj_u64(eo, "value", jobj_u64(eo, "new_value", 0));
        ev->frame = (uint32_t)jobj_u64(eo, "frame", 0);
        ev->vpos = (uint32_t)jobj_u64(eo, "vpos", 0);
        ev->hpos = (uint32_t)jobj_u64(eo, "hpos", 0);
        g_ptr_array_add(out, ev);
      }
    }
  }
  *out_events = out;
  return true;
}

bool
amiga_rsp_parse_history(const char *json_text, GPtrArray **out_entries)
{
  if (!out_entries) return false;
  *out_entries = NULL;
  g_autoptr(JsonParser) parser = NULL;
  JsonObject *o = parse_json_root_obj(json_text, &parser);
  if (!o) return false;

  GPtrArray *out = g_ptr_array_new_with_free_func(g_free);
  const char *key = json_object_has_member(o, "history") ? "history"
                  : json_object_has_member(o, "entries") ? "entries" : NULL;
  if (key) {
    JsonNode *hn = json_object_get_member(o, key);
    if (hn && JSON_NODE_HOLDS_ARRAY(hn)) {
      JsonArray *arr = json_node_get_array(hn);
      guint n = json_array_get_length(arr);
      for (guint i = 0; i < n; i++) {
        JsonObject *ho = json_array_get_object_element(arr, i);
        if (!ho) continue;
        AmigaHistoryEntry *he = g_new0(AmigaHistoryEntry, 1);
        he->pc = (uint32_t)jobj_u64(ho, "pc", 0);
        he->frame = (uint32_t)jobj_u64(ho, "frame", 0);
        he->vpos = (uint32_t)jobj_u64(ho, "vpos", 0);
        he->hpos = (uint32_t)jobj_u64(ho, "hpos", 0);
        if (json_object_has_member(ho, "registers")) {
          JsonNode *rn = json_object_get_member(ho, "registers");
          if (rn && JSON_NODE_HOLDS_ARRAY(rn)) {
            JsonArray *ra = json_node_get_array(rn);
            guint rlen = MIN(json_array_get_length(ra), 16u);
            for (guint r = 0; r < rlen; r++) {
              JsonNode *rnode = json_array_get_element(ra, r);
              if (rnode && json_node_get_value_type(rnode) == G_TYPE_INT64) {
                he->regs[r] = (uint32_t)json_node_get_int(rnode);
              }
            }
          }
        }
        g_ptr_array_add(out, he);
      }
    }
  }
  *out_entries = out;
  return true;
}

static bool
extract_xml_attr(const char *tag, const char *attr, char *out, size_t cap)
{
  g_autofree char *pat = g_strdup_printf("%s=\"", attr);
  const char *p = strstr(tag, pat);
  if (!p) {
    g_free(pat);
    pat = g_strdup_printf("%s='", attr);
    p = strstr(tag, pat);
    if (!p) return false;
  }
  char q = pat[strlen(pat) - 1];
  p += strlen(pat);
  const char *end = strchr(p, q);
  if (!end) return false;
  size_t n = MIN((size_t)(end - p), cap - 1u);
  memcpy(out, p, n);
  out[n] = '\0';
  return true;
}

bool
amiga_rsp_parse_memory_map(const char *text, GPtrArray **out_regions)
{
  if (!text || !text[0] || !out_regions) return false;
  *out_regions = NULL;

  /* JSON form */
  const char *ws = text;
  while (*ws && isspace((unsigned char)*ws)) ws++;
  if (*ws == '{') {
    g_autoptr(JsonParser) parser = NULL;
    JsonObject *o = parse_json_root_obj(ws, &parser);
    if (!o) return false;
    GPtrArray *out = g_ptr_array_new_with_free_func((GDestroyNotify)amiga_mem_region_free);
    const char *key = json_object_has_member(o, "regions") ? "regions"
                    : json_object_has_member(o, "memory") ? "memory" : NULL;
    if (key) {
      JsonNode *rn = json_object_get_member(o, key);
      if (rn && JSON_NODE_HOLDS_ARRAY(rn)) {
        JsonArray *arr = json_node_get_array(rn);
        guint n = json_array_get_length(arr);
        for (guint i = 0; i < n; i++) {
          JsonObject *ro = json_array_get_object_element(arr, i);
          if (!ro) continue;
          AmigaMemRegion *mr = g_new0(AmigaMemRegion, 1);
          mr->type = g_strdup(jobj_str(ro, "type"));
          mr->start = (uint32_t)jobj_u64(ro, "address", jobj_u64(ro, "start", 0));
          mr->length = (uint32_t)jobj_u64(ro, "size", jobj_u64(ro, "length", 0));
          mr->name = g_strdup(jobj_str(ro, "name"));
          g_ptr_array_add(out, mr);
        }
      }
    }
    *out_regions = out;
    return true;
  }

  /* XML GDB memory-map form */
  GPtrArray *out = g_ptr_array_new_with_free_func((GDestroyNotify)amiga_mem_region_free);
  const char *p = ws;
  while ((p = strstr(p, "<memory")) != NULL) {
    const char *close = strchr(p, '>');
    if (!close) break;
    g_autofree char *tag = g_strndup(p, (gsize)(close - p + 1));
    char tbuf[32] = "", sbuf[32] = "", lbuf[32] = "", nbuf[64] = "";
    extract_xml_attr(tag, "type", tbuf, sizeof(tbuf));
    extract_xml_attr(tag, "start", sbuf, sizeof(sbuf));
    extract_xml_attr(tag, "length", lbuf, sizeof(lbuf));
    extract_xml_attr(tag, "name", nbuf, sizeof(nbuf));
    if (sbuf[0] && lbuf[0]) {
      AmigaMemRegion *mr = g_new0(AmigaMemRegion, 1);
      mr->type = g_strdup(tbuf[0] ? tbuf : "ram");
      mr->start = (uint32_t)g_ascii_strtoull(sbuf, NULL, 0);
      mr->length = (uint32_t)g_ascii_strtoull(lbuf, NULL, 0);
      mr->name = nbuf[0] ? g_strdup(nbuf) : NULL;
      g_ptr_array_add(out, mr);
    }
    p = close + 1;
  }
  *out_regions = out;
  return out->len > 0;
}

static uint16_t
snap_u16(const uint8_t buf[512], uint16_t reg_off)
{
  return (uint16_t)(((uint16_t)buf[reg_off] << 8) | (uint16_t)buf[reg_off + 1u]);
}

static uint32_t
snap_ptr32(const uint8_t buf[512], uint16_t hi_off)
{
  uint16_t hi = snap_u16(buf, hi_off);
  uint16_t lo = snap_u16(buf, (uint16_t)(hi_off + 2u));
  return (((uint32_t)hi << 16) | (uint32_t)lo) & 0x00FFFFFFu;
}

void
amiga_rsp_decode_custom_snapshot(const uint8_t buf[512], AmigaCustomSnapshot *out)
{
  if (!buf || !out) return;
  memset(out, 0, sizeof(*out));
  memcpy(out->raw, buf, 512);

  out->dmaconr = snap_u16(buf, 0x002u);
  out->vposr   = snap_u16(buf, 0x004u);
  out->vhposr  = snap_u16(buf, 0x006u);
  out->clxdat  = snap_u16(buf, 0x00Eu);
  out->adkconr = snap_u16(buf, 0x010u);
  out->intenar = snap_u16(buf, 0x01Cu);
  out->intreqr = snap_u16(buf, 0x01Eu);
  out->copcon  = snap_u16(buf, 0x02Eu);

  out->bltcon0 = snap_u16(buf, 0x040u);
  out->bltcon1 = snap_u16(buf, 0x042u);
  out->bltafwm = snap_u16(buf, 0x044u);
  out->bltalwm = snap_u16(buf, 0x046u);
  for (int i = 0; i < 4; i++) {
    out->bltpt[i]  = snap_ptr32(buf, (uint16_t)(0x048u + i * 4));
    out->bltmod[i] = (int16_t)snap_u16(buf, (uint16_t)(0x060u + i * 2));
  }
  out->bltsize = snap_u16(buf, 0x058u);

  out->cop1lc  = snap_ptr32(buf, 0x080u);
  out->cop2lc  = snap_ptr32(buf, 0x084u);
  out->diwstrt = snap_u16(buf, 0x08Eu);
  out->diwstop = snap_u16(buf, 0x090u);
  out->ddfstrt = snap_u16(buf, 0x092u);
  out->ddfstop = snap_u16(buf, 0x094u);
  out->dmacon  = snap_u16(buf, 0x096u);
  out->intena  = snap_u16(buf, 0x09Au);
  out->intreq  = snap_u16(buf, 0x09Cu);

  for (int i = 0; i < 8; i++) {
    out->bplpt[i] = snap_ptr32(buf, (uint16_t)(0x0E0u + i * 4));
    out->sprpt[i] = snap_ptr32(buf, (uint16_t)(0x120u + i * 4));
  }
  out->bplcon[0] = snap_u16(buf, 0x100u);
  out->bplcon[1] = snap_u16(buf, 0x102u);
  out->bplcon[2] = snap_u16(buf, 0x104u);
  out->bplcon[3] = snap_u16(buf, 0x106u);
  out->bpl1mod   = (int16_t)snap_u16(buf, 0x108u);
  out->bpl2mod   = (int16_t)snap_u16(buf, 0x10Au);
  out->bplcon[4] = snap_u16(buf, 0x10Cu);

  for (int i = 0; i < 32; i++) {
    out->color[i] = snap_u16(buf, (uint16_t)(0x180u + i * 2)) & 0x0FFFu;
  }
  out->fmode = snap_u16(buf, 0x1FCu);
  out->ntsc  = (snap_u16(buf, 0x1FAu) & 0x0001u) != 0;
}

