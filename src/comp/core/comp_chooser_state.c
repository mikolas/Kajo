/* comp_chooser_state.c — pure-C persistence for per-app file chooser geometry. */
#include "comp_chooser_state.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void
normalize_app_id(const char *app_id, char out[COMP_CHOOSER_APP_MAX])
{
    const char *src = (app_id && *app_id != '\0') ? app_id : "_default";
    size_t k = 0;
    for (size_t i = 0; src[i] != '\0' && k + 1 < COMP_CHOOSER_APP_MAX; i++) {
        unsigned char c = (unsigned char)src[i];
        if (c == '\t' || c == '\n' || c == '\r' || c < 0x20)
            continue;
        out[k++] = (char)c;
    }
    if (k == 0) {
        static const char def[] = "_default";
        memcpy(out, def, sizeof(def));
    } else {
        out[k] = '\0';
    }
}

static char *
resolve_default_state_path(void)
{
    if (getenv("KAJO_COMP_NO_STATE"))
        return NULL;

    const char *state_home = getenv("XDG_STATE_HOME");
    if (state_home && *state_home != '\0') {
        size_t need = strlen(state_home) + strlen("/kajo/comp_chooser_geom.tsv") + 1;
        char *buf = malloc(need);
        if (!buf) return NULL;
        snprintf(buf, need, "%s/kajo/comp_chooser_geom.tsv", state_home);
        return buf;
    }

    const char *home = getenv("HOME");
    if (home && *home != '\0') {
        size_t need = strlen(home) + strlen("/.local/state/kajo/comp_chooser_geom.tsv") + 1;
        char *buf = malloc(need);
        if (!buf) return NULL;
        snprintf(buf, need, "%s/.local/state/kajo/comp_chooser_geom.tsv", home);
        return buf;
    }

    return NULL;
}

static void
ensure_parent_dirs(const char *file_path)
{
    if (!file_path)
        return;
    const char *slash = strrchr(file_path, '/');
    if (!slash || slash == file_path)
        return;

    size_t dir_len = (size_t)(slash - file_path);
    char *dir = malloc(dir_len + 1);
    if (!dir)
        return;
    memcpy(dir, file_path, dir_len);
    dir[dir_len] = '\0';

    for (char *p = dir + 1; *p != '\0'; p++) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(dir, 0700) != 0 && errno != EEXIST) {
                free(dir);
                return;
            }
            *p = '/';
        }
    }
    (void)mkdir(dir, 0700);
    free(dir);
}

void
comp_chooser_state_init(CompChooserState *st, const char *path)
{
    if (!st)
        return;
    memset(st, 0, sizeof(*st));
    if (path == NULL) {
        st->path = resolve_default_state_path();
    } else if (*path != '\0') {
        size_t n = strlen(path) + 1;
        st->path = malloc(n);
        if (st->path)
            memcpy(st->path, path, n);
    }
}

void
comp_chooser_state_finish(CompChooserState *st)
{
    if (!st)
        return;
    free(st->path);
    st->path = NULL;
    st->count = 0;
}

bool
comp_chooser_state_load(CompChooserState *st)
{
    if (!st || !st->path)
        return false;

    FILE *fp = fopen(st->path, "r");
    if (!fp)
        return false;

    st->count = 0;
    char line[512];
    while (fgets(line, (int)sizeof(line), fp) != NULL && st->count < COMP_CHOOSER_STATE_MAX) {
        char *tab1 = strchr(line, '\t');
        if (!tab1 || tab1 == line)
            continue;
        *tab1 = '\0';

        char *cursor = tab1 + 1;
        char *endp = NULL;
        double x = strtod(cursor, &endp);
        if (endp == cursor || *endp != '\t') continue;
        cursor = endp + 1;
        double y = strtod(cursor, &endp);
        if (endp == cursor || *endp != '\t') continue;
        cursor = endp + 1;
        double w = strtod(cursor, &endp);
        if (endp == cursor || *endp != '\t') continue;
        cursor = endp + 1;
        double h = strtod(cursor, &endp);
        if (endp == cursor || (*endp != '\0' && *endp != '\n' && *endp != '\r')) continue;

        if (!isfinite(x) || !isfinite(y) || !isfinite(w) || !isfinite(h) || w < 200.0 || h < 200.0)
            continue;

        CompChooserGeomEntry *e = &st->entries[st->count++];
        normalize_app_id(line, e->app_id);
        e->x = x;
        e->y = y;
        e->w = w;
        e->h = h;
    }

    fclose(fp);
    return true;
}

bool
comp_chooser_state_save(const CompChooserState *st)
{
    if (!st || !st->path)
        return false;

    ensure_parent_dirs(st->path);

    size_t tmp_need = strlen(st->path) + 32;
    char *tmp_path = malloc(tmp_need);
    if (!tmp_path)
        return false;
    snprintf(tmp_path, tmp_need, "%s.tmp.%ld", st->path, (long)getpid());

    FILE *fp = fopen(tmp_path, "w");
    if (!fp) {
        free(tmp_path);
        return false;
    }

    for (size_t i = 0; i < st->count; i++) {
        const CompChooserGeomEntry *e = &st->entries[i];
        fprintf(fp, "%s\t%.0f\t%.0f\t%.0f\t%.0f\n", e->app_id, e->x, e->y, e->w, e->h);
    }

    if (fclose(fp) != 0) {
        (void)unlink(tmp_path);
        free(tmp_path);
        return false;
    }

    if (rename(tmp_path, st->path) != 0) {
        (void)unlink(tmp_path);
        free(tmp_path);
        return false;
    }

    free(tmp_path);
    return true;
}

bool
comp_chooser_state_get(const CompChooserState *st, const char *app_id, CompRect *out_rect)
{
    if (!st || !out_rect)
        return false;

    char norm[COMP_CHOOSER_APP_MAX];
    normalize_app_id(app_id, norm);

    for (size_t i = 0; i < st->count; i++) {
        if (strcmp(st->entries[i].app_id, norm) == 0) {
            out_rect->x = st->entries[i].x;
            out_rect->y = st->entries[i].y;
            out_rect->w = st->entries[i].w;
            out_rect->h = st->entries[i].h;
            return true;
        }
    }
    return false;
}

void
comp_chooser_state_set(CompChooserState *st, const char *app_id, CompRect rect)
{
    if (!st || !isfinite(rect.x) || !isfinite(rect.y) ||
        !isfinite(rect.w) || !isfinite(rect.h) || rect.w < 200.0 || rect.h < 200.0)
        return;

    char norm[COMP_CHOOSER_APP_MAX];
    normalize_app_id(app_id, norm);

    size_t idx = st->count;
    for (size_t i = 0; i < st->count; i++) {
        if (strcmp(st->entries[i].app_id, norm) == 0) {
            idx = i;
            break;
        }
    }

    if (idx == st->count) {
        if (st->count < COMP_CHOOSER_STATE_MAX) {
            idx = st->count++;
        } else {
            memmove(&st->entries[0], &st->entries[1],
                    (COMP_CHOOSER_STATE_MAX - 1) * sizeof(st->entries[0]));
            idx = COMP_CHOOSER_STATE_MAX - 1;
        }
    }

    memcpy(st->entries[idx].app_id, norm, sizeof(norm));
    st->entries[idx].x = rect.x;
    st->entries[idx].y = rect.y;
    st->entries[idx].w = rect.w;
    st->entries[idx].h = rect.h;

    (void)comp_chooser_state_save(st);
}
