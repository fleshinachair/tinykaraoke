/* Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only */
#include "library.h"
#include "miniz.h"

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

int kar_strcasecmp(const char *a, const char *b)
{
    for (;; a++, b++) {
        int ca = tolower((unsigned char)*a), cb = tolower((unsigned char)*b);
        if (ca != cb || !ca) return ca - cb;
    }
}

int kar_has_ext(const char *name, const char *ext)
{
    size_t n = strlen(name), m = strlen(ext);
    return n > m && kar_strcasecmp(name + n - m, ext) == 0;
}

int kar_read_file(const char *path, uint8_t **data, size_t *len, size_t max)
{
    *data = NULL;
    *len = 0;
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return -1; }
    long sz = ftell(f);
    if (sz < 0 || (size_t)sz > max) { fclose(f); return -1; }
    rewind(f);
    uint8_t *buf = malloc(sz > 0 ? (size_t)sz : 1);
    if (!buf) { fclose(f); return -1; }
    size_t got = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    if (got != (size_t)sz) { free(buf); return -1; }
    *data = buf;
    *len = got;
    return 0;
}

/* ------------------------------------------------------------------ scan */
typedef struct {
    kar_entry *e;
    int n, cap, skipped;
} scan_t;

static kar_entry *push_entry(scan_t *s)
{
    if (s->n >= KAR_MAX_SONGS) return NULL;
    if (s->n == s->cap) {
        int nc = s->cap ? s->cap * 2 : 256;
        kar_entry *ne = realloc(s->e, (size_t)nc * sizeof(kar_entry));
        if (!ne) return NULL;
        s->e = ne;
        s->cap = nc;
    }
    kar_entry *e = &s->e[s->n++];
    memset(e, 0, sizeof(*e));
    return e;
}

static void stem_of(const char *file, char *out, size_t cap)
{
    snprintf(out, cap, "%s", file);
    char *dot = strrchr(out, '.');
    if (dot && dot != out) *dot = '\0';
}

static int join(char *out, size_t cap, const char *dir, const char *name)
{
    int n = snprintf(out, cap, "%s/%s", dir, name);
    return n > 0 && (size_t)n < cap;
}

static void scan_dir(scan_t *s, const char *dir, int depth)
{
    DIR *d = opendir(dir);
    if (!d) return;
    /* collect names first: loose pairs need to see the whole folder */
    char **names = NULL;
    int nn = 0, cap = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') continue;          /* ., .., hidden files, macOS ._ forks */
        if (nn == cap) {
            int nc = cap ? cap * 2 : 64;
            char **nb = realloc(names, (size_t)nc * sizeof(char *));
            if (!nb) break;
            names = nb;
            cap = nc;
        }
        names[nn] = malloc(strlen(de->d_name) + 1);
        if (!names[nn]) break;
        strcpy(names[nn], de->d_name);
        nn++;
    }
    closedir(d);

    char path[KAR_PATH_MAX];
    for (int i = 0; i < nn; i++) {
        const char *nm = names[i];
        if (!join(path, sizeof(path), dir, nm)) continue;
        struct stat st;
        if (stat(path, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            if (depth < KAR_SCAN_DEPTH) scan_dir(s, path, depth + 1);
            continue;
        }
        if (kar_has_ext(nm, ".zip")) {
            kar_entry *e = push_entry(s);
            if (!e) break;
            e->kind = KAR_KIND_ZIP;
            e->bytes = (uint32_t)st.st_size;
            stem_of(nm, e->name, sizeof(e->name));
            snprintf(e->path, sizeof(e->path), "%s", path);
        } else if (kar_has_ext(nm, ".mp3")) {
            char stem[KAR_NAME_MAX * 2], other[KAR_NAME_MAX * 2];
            stem_of(nm, stem, sizeof(stem));
            int found = -1;
            for (int j = 0; j < nn && found < 0; j++) {
                if (!kar_has_ext(names[j], ".cdg")) continue;
                stem_of(names[j], other, sizeof(other));
                if (kar_strcasecmp(stem, other) == 0) found = j;
            }
            if (found < 0) { s->skipped++; continue; }
            kar_entry *e = push_entry(s);
            if (!e) break;
            e->kind = KAR_KIND_LOOSE;
            e->bytes = (uint32_t)st.st_size;
            snprintf(e->name, sizeof(e->name), "%s", stem);
            snprintf(e->path, sizeof(e->path), "%s", path);
            if (!join(e->cdg_path, sizeof(e->cdg_path), dir, names[found])) s->n--;
        }
    }
    for (int i = 0; i < nn; i++) free(names[i]);
    free(names);
}

static int cmp_entry(const void *a, const void *b)
{
    const kar_entry *x = a, *y = b;
    int c = kar_strcasecmp(x->name, y->name);
    return c ? c : strcmp(x->path, y->path);
}

int kar_json_escape(char *out, int cap, const char *s)
{
    int n = 0;
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (n + 3 > cap) { if (cap > 0) out[cap - 1] = '\0'; return -1; }
        if (c == '"' || c == '\\') out[n++] = '\\';
        out[n++] = c < 0x20 ? ' ' : (char)c;
    }
    if (n >= cap) return -1;
    out[n] = '\0';
    return n;
}

static void build_list(kar_library *lib)
{
    lib->list = malloc(KAR_LIST_MAX);
    if (!lib->list) return;
    int n = 0;
    for (int i = 0; i < lib->count; i++) {
        char one[KAR_NAME_MAX * 2 + 1];
        int len = kar_json_escape(one, (int)sizeof(one), lib->e[i].name);
        if (len < 0 || n + len + 3 > KAR_LIST_MAX) break;
        if (i) { lib->list[n++] = '\\'; lib->list[n++] = 'n'; }
        memcpy(lib->list + n, one, (size_t)len);
        n += len;
    }
    lib->list[n] = '\0';
    lib->list_len = n;
}

kar_library *kar_library_scan(const char *const *dirs, int ndirs)
{
    scan_t s = {0};
    for (int i = 0; i < ndirs; i++) if (dirs[i] && dirs[i][0]) scan_dir(&s, dirs[i], 1);
    if (s.n > 1) qsort(s.e, (size_t)s.n, sizeof(kar_entry), cmp_entry);
    kar_library *lib = calloc(1, sizeof(*lib));
    if (!lib) { free(s.e); return NULL; }
    lib->count = s.n;
    lib->skipped_mp3 = s.skipped;
    lib->e = s.e;
    lib->keys = malloc((size_t)(s.n ? s.n : 1) * sizeof(*lib->keys));
    if (!lib->keys) { free(s.e); free(lib); return NULL; }
    for (int i = 0; i < s.n; i++) atomic_init(&lib->keys[i], (signed char)KAR_KEY_UNKNOWN);
    build_list(lib);
    return lib;
}

void kar_library_free(kar_library *lib)
{
    if (!lib) return;
    free(lib->e);
    free(lib->list);
    free((void *)lib->keys);
    free(lib);
}

/* ------------------------------------------------------------------ song files */
static void set_err(char *err, int errlen, const char *msg)
{
    if (err && errlen > 0) snprintf(err, (size_t)errlen, "%s", msg);
}

static int zip_extract(mz_zip_archive *z, int idx, uint8_t **out, size_t *len)
{
    size_t n = 0;
    void *p = mz_zip_reader_extract_to_heap(z, (mz_uint)idx, &n, 0);
    if (!p) return -1;
    /* hand back a malloc() block so every caller frees the same way */
    uint8_t *b = malloc(n ? n : 1);
    if (!b) { mz_free(p); return -1; }
    memcpy(b, p, n);
    mz_free(p);
    *out = b;
    *len = n;
    return 0;
}

static int song_zip(const kar_entry *e, uint8_t **mp3, size_t *mp3_len,
                    uint8_t **cdg, size_t *cdg_len, char *err, int errlen)
{
    uint8_t *zbuf;
    size_t zlen;
    if (kar_read_file(e->path, &zbuf, &zlen, KAR_MAX_FILE) != 0) { set_err(err, errlen, "can't read the .zip"); return -1; }
    mz_zip_archive z;
    memset(&z, 0, sizeof(z));
    if (!mz_zip_reader_init_mem(&z, zbuf, zlen, 0)) { free(zbuf); set_err(err, errlen, "not a valid .zip"); return -1; }
    int n = (int)mz_zip_reader_get_num_files(&z);
    int i_mp3 = -1, i_cdg = -1;
    char stem_mp3[512] = "", stem_cdg[512];
    for (int i = 0; i < n; i++) {
        char nm[512];
        if (mz_zip_reader_is_file_a_directory(&z, (mz_uint)i)) continue;
        mz_zip_reader_get_filename(&z, (mz_uint)i, nm, sizeof(nm));
        const char *base = strrchr(nm, '/');
        base = base ? base + 1 : nm;
        if (base[0] == '.') continue;                         /* __MACOSX/._song.mp3 and friends */
        if (strncmp(nm, "__MACOSX/", 9) == 0) continue;
        if (i_mp3 < 0 && kar_has_ext(base, ".mp3")) { i_mp3 = i; stem_of(base, stem_mp3, sizeof(stem_mp3)); }
    }
    for (int i = 0; i < n; i++) {
        char nm[512];
        if (mz_zip_reader_is_file_a_directory(&z, (mz_uint)i)) continue;
        mz_zip_reader_get_filename(&z, (mz_uint)i, nm, sizeof(nm));
        const char *base = strrchr(nm, '/');
        base = base ? base + 1 : nm;
        if (base[0] == '.' || strncmp(nm, "__MACOSX/", 9) == 0 || !kar_has_ext(base, ".cdg")) continue;
        stem_of(base, stem_cdg, sizeof(stem_cdg));
        if (i_cdg < 0 || kar_strcasecmp(stem_cdg, stem_mp3) == 0) i_cdg = i;   /* prefer the matching name */
    }
    int rc = 0;
    *mp3 = *cdg = NULL;
    if (i_mp3 < 0) { set_err(err, errlen, "no .mp3 in the .zip"); rc = -1; }
    else if (i_cdg < 0) { set_err(err, errlen, "no .cdg in the .zip"); rc = -1; }
    else if (zip_extract(&z, i_mp3, mp3, mp3_len) != 0 || zip_extract(&z, i_cdg, cdg, cdg_len) != 0) {
        set_err(err, errlen, "can't unpack the .zip");
        free(*mp3);
        *mp3 = NULL;
        rc = -1;
    }
    mz_zip_reader_end(&z);
    free(zbuf);
    return rc;
}

int kar_song_files(const kar_entry *e, uint8_t **mp3, size_t *mp3_len,
                   uint8_t **cdg, size_t *cdg_len, char *err, int errlen)
{
    *mp3 = *cdg = NULL;
    *mp3_len = *cdg_len = 0;
    if (e->kind == KAR_KIND_ZIP) return song_zip(e, mp3, mp3_len, cdg, cdg_len, err, errlen);
    if (kar_read_file(e->path, mp3, mp3_len, KAR_MAX_FILE) != 0) { set_err(err, errlen, "can't read the .mp3"); return -1; }
    if (kar_read_file(e->cdg_path, cdg, cdg_len, KAR_MAX_FILE) != 0) {
        free(*mp3);
        *mp3 = NULL;
        set_err(err, errlen, "can't read the .cdg");
        return -1;
    }
    return 0;
}
