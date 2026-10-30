#include "fileops.h"

#define CLIP_FILE "/tmp/.clipboard"

void fo_join(char *out, size_t cap, const char *dir, const char *name)
{
    if (!strcmp(dir, "/")) RtlFormat(out, cap, "/%s", name);
    else RtlFormat(out, cap, "%s/%s", dir, name);
}

const char *fo_base(const char *path)
{
    const char *s = strrchr(path, '/');
    return s ? s + 1 : path;
}

bool fo_exists(const char *path) { ABI_STAT st; return u_stat(path, &st) == 0; }

bool fo_is_dir(const char *path)
{
    ABI_STAT st;
    return u_stat(path, &st) == 0 && (st.attr & ABI_ATTR_DIR) != 0;
}

/* "report.txt" -> "report - copy.txt" -> "report - copy 2.txt" */
void fo_unique(char *out, size_t cap, const char *dir, const char *name)
{
    fo_join(out, cap, dir, name);
    if (!fo_exists(out)) return;
    char stem[100], ext[24] = "";
    strlcpy(stem, name, sizeof(stem));
    char *dot = strrchr(stem, '.');
    if (dot && dot != stem) { strlcpy(ext, dot, sizeof(ext)); *dot = 0; }
    for (int n = 1; n < 1000; n++) {
        char cand[140];
        if (n == 1) RtlFormat(cand, sizeof(cand), "%s - copy%s", stem, ext);
        else RtlFormat(cand, sizeof(cand), "%s - copy %d%s", stem, n, ext);
        fo_join(out, cap, dir, cand);
        if (!fo_exists(out)) return;
    }
}

static bool RemoveRec(const char *path, int depth)
{
    if (fo_is_dir(path)) {
        if (depth > 8) return false;
        ABI_DIRENT d;
        /* removing shifts the indices: always look at entry 0 until nothing is left (skipping what cannot be removed) */
        int skip = 0;
        while (u_readdir(path, skip, &d) == 0) {
            if (!strcmp(d.name, ".") || !strcmp(d.name, "..")) { skip++; continue; }
            char child[256];
            fo_join(child, sizeof(child), path, d.name);
            if (!RemoveRec(child, depth + 1)) skip++;
        }
    }
    return u_unlink(path) == 0;
}

bool fo_remove(const char *path)
{
    if (!strcmp(path, "/") || strlen(path) < 2) return false;
    return RemoveRec(path, 0);
}

static bool CopyFile(const char *src, const char *dst)
{
    int in = u_open(src, OPEN_READ);
    if (in < 0) return false;
    int out = u_open(dst, OPEN_WRITE);
    if (out < 0) { u_close(in); return false; }
    uint8_t *buf = malloc(32768);
    bool ok = buf != 0;
    long n;
    while (ok && (n = u_read(in, buf, 32768)) > 0)
        if (u_write(out, buf, (size_t)n) != n) ok = false;
    free(buf);
    u_close(in);
    u_close(out);
    return ok;
}

static bool CopyRec(const char *src, const char *dst, int depth)
{
    if (!fo_is_dir(src)) return CopyFile(src, dst);
    if (depth > 8 || u_mkdir(dst) != 0) return false;
    ABI_DIRENT d;
    bool ok = true;
    for (int i = 0; u_readdir(src, i, &d) == 0; i++) {
        if (!strcmp(d.name, ".") || !strcmp(d.name, "..")) continue;
        char s[256], t[256];
        fo_join(s, sizeof(s), src, d.name);
        fo_join(t, sizeof(t), dst, d.name);
        if (!CopyRec(s, t, depth + 1)) ok = false;
    }
    return ok;
}

static bool Inside(const char *dir, const char *folder)       /* is dir the folder itself or below it? */
{
    size_t n = strlen(folder);
    return !strncmp(dir, folder, n) && (dir[n] == 0 || dir[n] == '/');
}

bool fo_copy(const char *src, const char *dst_dir, char *out, size_t cap)
{
    char dst[256];
    if (fo_is_dir(src) && Inside(dst_dir, src)) return false;
    fo_unique(dst, sizeof(dst), dst_dir, fo_base(src));
    bool ok = CopyRec(src, dst, 0);
    if (out) strlcpy(out, dst, cap);
    return ok;
}

bool fo_move(const char *src, const char *dst_dir, char *out, size_t cap)
{
    char dst[256];
    if (fo_is_dir(src) && Inside(dst_dir, src)) return false;
    fo_unique(dst, sizeof(dst), dst_dir, fo_base(src));
    if (u_rename(src, dst) == 0) { if (out) strlcpy(out, dst, cap); return true; }
    bool ok = CopyRec(src, dst, 0) && fo_remove(src);          /* another volume: copy, then delete the original */
    if (out) strlcpy(out, dst, cap);
    return ok;
}

static void SizeRec(const char *path, uint64_t *bytes, int *files, int *dirs, int depth)
{
    ABI_STAT st;
    if (u_stat(path, &st) < 0) return;
    if (!(st.attr & ABI_ATTR_DIR)) { *bytes += st.size; (*files)++; return; }
    if (depth > 8) return;
    ABI_DIRENT d;
    for (int i = 0; u_readdir(path, i, &d) == 0; i++) {
        if (!strcmp(d.name, ".") || !strcmp(d.name, "..")) continue;
        char child[256];
        fo_join(child, sizeof(child), path, d.name);
        if (d.attr & ABI_ATTR_DIR) (*dirs)++;
        SizeRec(child, bytes, files, dirs, depth + 1);
    }
}

uint64_t fo_size(const char *path, int *files, int *dirs)
{
    uint64_t bytes = 0;
    int f = 0, d = 0;
    SizeRec(path, &bytes, &f, &d, 0);
    if (files) *files = f;
    if (dirs) *dirs = d;
    return bytes;
}

bool fo_new_folder(const char *dir, char *out, size_t cap)
{
    char p[256];
    for (int n = 1; n < 1000; n++) {
        char name[40];
        if (n == 1) strlcpy(name, "New folder", sizeof(name)); else RtlFormat(name, sizeof(name), "New folder %d", n);
        fo_join(p, sizeof(p), dir, name);
        if (fo_exists(p)) continue;
        bool ok = u_mkdir(p) == 0;
        if (out) strlcpy(out, p, cap);
        return ok;
    }
    return false;
}

bool fo_new_text(const char *dir, char *out, size_t cap)
{
    char p[256];
    for (int n = 1; n < 1000; n++) {
        char name[48];
        if (n == 1) strlcpy(name, "New Text Document.txt", sizeof(name)); else RtlFormat(name, sizeof(name), "New Text Document %d.txt", n);
        fo_join(p, sizeof(p), dir, name);
        if (fo_exists(p)) continue;
        int fd = u_open(p, OPEN_WRITE);
        if (out) strlcpy(out, p, cap);
        if (fd < 0) return false;
        u_close(fd);
        return true;
    }
    return false;
}

/* ---- the clipboard: line 1 "copy" or "cut", line 2 the path ---- */

void fo_clip_set(const char *path, bool cut)
{
    int fd = u_open(CLIP_FILE, OPEN_WRITE);
    if (fd < 0) return;
    char buf[300];
    int n = RtlFormat(buf, sizeof(buf), "%s\n%s\n", cut ? "cut" : "copy", path);
    u_write(fd, buf, (size_t)n);
    u_close(fd);
}

bool fo_clip_get(char *path, size_t cap, bool *cut)
{
    int fd = u_open(CLIP_FILE, OPEN_READ);
    if (fd < 0) return false;
    char buf[300];
    long n = u_read(fd, buf, sizeof(buf) - 1);
    u_close(fd);
    if (n < 6) return false;
    buf[n] = 0;
    char *nl = strchr(buf, '\n');
    if (!nl) return false;
    *nl = 0;
    char *p = nl + 1;
    char *e = strchr(p, '\n');
    if (e) *e = 0;
    if (p[0] != '/' || !fo_exists(p)) return false;
    if (cut) *cut = !strcmp(buf, "cut");
    if (path) strlcpy(path, p, cap);
    return true;
}

void fo_clip_clear(void) { u_unlink(CLIP_FILE); }

bool fo_paste(const char *dir, char *out, size_t cap)
{
    char src[256];
    bool cut = false;
    if (!fo_clip_get(src, sizeof(src), &cut)) return false;
    bool ok;
    if (cut) {
        char parent[256];
        strlcpy(parent, src, sizeof(parent));
        char *s = strrchr(parent, '/');
        if (s == parent) parent[1] = 0; else if (s) *s = 0;
        if (!strcmp(parent, dir)) { if (out) strlcpy(out, src, cap); fo_clip_clear(); return true; }      /* moved onto itself: nothing to do */
        ok = fo_move(src, dir, out, cap);
        if (ok) fo_clip_clear();
    } else ok = fo_copy(src, dir, out, cap);
    return ok;
}

/* ---- names and dates ---- */

const char *fo_type(const char *name, bool dir)
{
    if (dir) return "Folder";
    const char *dot = strrchr(name, '.');
    if (!dot || dot == name) return "File";
    static const struct { const char *ext, *type; } map[] = {
        { "txt", "Text document" }, { "md", "Text document" }, { "ini", "Settings file" }, { "log", "Log file" },
        { "png", "Image" }, { "jpg", "Image" }, { "jpeg", "Image" }, { "gif", "Image" }, { "bmp", "Image" }, { "svg", "Image" },
        { "wav", "Audio" }, { "html", "Web page" }, { "htm", "Web page" }, { "css", "Style sheet" }, { "js", "Script" },
        { "c", "C source" }, { "h", "C header" }, { "py", "Python script" }, { "fnt", "Font" }, { "pak", "Resource pack" }, { "sys", "System file" },
    };
    for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++)
        if (!stricmp(dot + 1, map[i].ext)) return map[i].type;
    return "File";
}

void fo_date(uint16_t date, uint16_t time, char *out, size_t cap)
{
    if (!date) { strlcpy(out, "-", cap); return; }
    RtlFormat(out, cap, "%04d-%02d-%02d %02d:%02d", 1980 + (date >> 9), (date >> 5) & 15, date & 31, time >> 11, (time >> 5) & 63);
}
