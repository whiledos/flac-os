/* Ob: object manager - one namespace, symbolic links, parse-until-device lookup. */
#include "ob.h"
#include "mm.h"
#include "rtl.h"

static OBJECT *Root;

static const char *const TypeNames[] = { "?", "Directory", "SymbolicLink", "Device", "Driver" };

const char *ObTypeName(uint32_t type)
{
    return type < ARRAY_SIZE(TypeNames) ? TypeNames[type] : "?";
}

OBJECT *ObRoot(void) { return Root; }

void *ObAllocObject(uint32_t type, size_t size, const char *name)
{
    OBJECT *o = ExAllocateZeroPool(size);
    if (!o) return 0;
    o->magic = OB_MAGIC;
    o->type = type;
    o->refs = 1;
    if (name) strlcpy(o->name, name, OB_NAME_MAX);
    return o;
}

STATUS ObInsert(OBJECT *dir, OBJECT *obj)
{
    if (!dir || dir->type != OB_TYPE_DIRECTORY || !obj || !obj->name[0]) return ST_INVALID;

    OBJECT **link = &dir->first_child;
    for (; *link; link = &(*link)->next)
        if (!stricmp((*link)->name, obj->name)) return ST_EXISTS;
    *link = obj;
    obj->parent = dir;
    obj->next = 0;
    return ST_OK;
}

static OBJECT *FindChild(OBJECT *dir, const char *name, size_t len)
{
    for (OBJECT *c = dir->first_child; c; c = c->next)
        if (!strnicmp(c->name, name, len) && c->name[len] == 0) return c;
    return 0;
}

/* Walks 'path' creating directories as needed; returns the last directory. */
STATUS ObCreateDirectory(const char *path, OBJECT **out)
{
    OBJECT *cur = Root;
    const char *p = path;
    while (*p) {
        while (*p == '\\') p++;
        if (!*p) break;
        const char *end = p;
        while (*end && *end != '\\') end++;
        size_t len = (size_t)(end - p);
        if (len >= OB_NAME_MAX) return ST_INVALID;

        OBJECT *child = FindChild(cur, p, len);
        if (!child) {
            char name[OB_NAME_MAX];
            memcpy(name, p, len);
            name[len] = 0;
            child = ObAllocObject(OB_TYPE_DIRECTORY, sizeof(OBJECT), name);
            if (!child) return ST_NO_MEMORY;
            ObInsert(cur, child);
        } else if (child->type != OB_TYPE_DIRECTORY) {
            return ST_NOT_DIR;
        }
        cur = child;
        p = end;
    }
    if (out) *out = cur;
    return ST_OK;
}

STATUS ObInsertAt(const char *path, OBJECT *obj)
{
    char dir[OB_PATH_MAX];
    strlcpy(dir, path, sizeof(dir));
    char *slash = strrchr(dir, '\\');
    if (!slash) return ST_INVALID;
    const char *leaf = slash + 1;
    if (!*leaf || strlen(leaf) >= OB_NAME_MAX) return ST_INVALID;
    *slash = 0;

    OBJECT *parent;
    STATUS st = ObCreateDirectory(dir, &parent);
    if (!ST_SUCCESS(st)) return st;
    strlcpy(obj->name, leaf, OB_NAME_MAX);
    return ObInsert(parent, obj);
}

STATUS ObCreateSymlink(const char *path, const char *target)
{
    OB_SYMLINK *l = ObAllocObject(OB_TYPE_SYMLINK, sizeof(OB_SYMLINK), 0);
    if (!l) return ST_NO_MEMORY;
    strlcpy(l->target, target, sizeof(l->target));
    STATUS st = ObInsertAt(path, &l->hdr);
    if (!ST_SUCCESS(st)) ExFreePool(l);
    return st;
}

STATUS ObLookupEx(const char *path, OBJECT **out, char *rest, size_t rest_cap)
{
    char work[OB_PATH_MAX * 2];
    if (!path || path[0] != '\\') return ST_INVALID;
    strlcpy(work, path, sizeof(work));

    for (int links = 0; links < 16; links++) {
        OBJECT *cur = Root;
        const char *p = work;
        bool restart = false;

        for (;;) {
            while (*p == '\\') p++;
            if (!*p) {                              /* ran out of path */
                if (out) *out = cur;
                if (rest && rest_cap) rest[0] = 0;
                return ST_OK;
            }
            const char *end = p;
            while (*end && *end != '\\') end++;
            size_t len = (size_t)(end - p);

            OBJECT *child = FindChild(cur, p, len);
            if (!child) return ST_NOT_FOUND;

            if (child->type == OB_TYPE_SYMLINK) {
                char tail[OB_PATH_MAX * 2];
                strlcpy(tail, end, sizeof(tail));
                strlcpy(work, ((OB_SYMLINK *)child)->target, sizeof(work));
                strlcat(work, tail, sizeof(work));
                restart = true;
                break;
            }
            if (child->type != OB_TYPE_DIRECTORY) {  /* device etc.: stop and report the rest */
                if (out) *out = child;
                if (rest && rest_cap) strlcpy(rest, end, rest_cap);
                return ST_OK;
            }
            cur = child;
            p = end;
        }
        if (!restart) break;
    }
    return ST_NOT_FOUND;
}

STATUS ObLookup(const char *path, OBJECT **out)
{
    char rest[OB_PATH_MAX];
    STATUS st = ObLookupEx(path, out, rest, sizeof(rest));
    if (ST_SUCCESS(st) && rest[0]) return ST_NOT_FOUND;
    return st;
}

void ObFullPath(const OBJECT *obj, char *buf, size_t cap)
{
    if (!obj->parent) { strlcpy(buf, "\\", cap); return; }
    char parent[OB_PATH_MAX];
    ObFullPath(obj->parent, parent, sizeof(parent));
    strlcpy(buf, parent, cap);
    if (obj->parent->parent) strlcat(buf, "\\", cap);
    strlcat(buf, obj->name, cap);
}

void ObWalk(OBJECT *start, OB_WALK_CB cb, void *ctx)
{
    /* iterative pre-order, children in creation order */
    OBJECT *cur = start;
    int depth = 0;
    cb(cur, depth, ctx);
    for (;;) {
        if (cur->type == OB_TYPE_DIRECTORY && cur->first_child) {
            cur = cur->first_child; depth++;
            cb(cur, depth, ctx);
            continue;
        }
        while (cur != start && !cur->next) { cur = cur->parent; depth--; }
        if (cur == start) break;
        cur = cur->next;
        cb(cur, depth, ctx);
    }
}

STATUS ObInitialize(void)
{
    Root = ObAllocObject(OB_TYPE_DIRECTORY, sizeof(OBJECT), "");
    if (!Root) return ST_NO_MEMORY;
    static const char *const dirs[] = { "\\Device", "\\Driver", "\\FileSystem", "\\DosDevices" };
    for (size_t i = 0; i < ARRAY_SIZE(dirs); i++) {
        STATUS st = ObCreateDirectory(dirs[i], 0);
        if (!ST_SUCCESS(st)) return st;
    }
    return ST_OK;
}
