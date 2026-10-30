/*
 * Ob - object manager.
 *
 * Every named kernel entity (devices, drivers, symbolic links) is an OBJECT
 * living in one hierarchical namespace rooted at "\". Lookups follow symbolic
 * links and stop at the first non-directory object, handing the unparsed rest
 * of the path to the caller - that is how "S:\FlacOS\System" reaches the file
 * system driver:
 *
 *     \DosDevices\S:  ->  \Device\Harddisk0\Partition1   (device) + "\FlacOS\System"
 */
#ifndef OB_H
#define OB_H

#include "types.h"

#define OB_NAME_MAX   48
#define OB_PATH_MAX   256
#define OB_MAGIC      0x4F424A54u   /* 'OBJT' */

typedef enum OB_TYPE {
    OB_TYPE_DIRECTORY = 1,
    OB_TYPE_SYMLINK,
    OB_TYPE_DEVICE,
    OB_TYPE_DRIVER,
} OB_TYPE;

typedef struct OBJECT {
    uint32_t       magic;
    uint32_t       type;
    int32_t        refs;
    uint32_t       reserved;
    char           name[OB_NAME_MAX];
    struct OBJECT *parent;
    struct OBJECT *first_child;
    struct OBJECT *next;               /* next sibling */
} OBJECT;

typedef struct OB_SYMLINK {
    OBJECT hdr;
    char   target[OB_PATH_MAX];
} OB_SYMLINK;

typedef void (*OB_WALK_CB)(OBJECT *obj, int depth, void *ctx);

STATUS      ObInitialize(void);
OBJECT     *ObRoot(void);
void       *ObAllocObject(uint32_t type, size_t size, const char *name);
STATUS      ObInsert(OBJECT *dir, OBJECT *obj);
STATUS      ObInsertAt(const char *path, OBJECT *obj);       /* creates parents */
STATUS      ObCreateDirectory(const char *path, OBJECT **out); /* mkdir -p */
STATUS      ObCreateSymlink(const char *path, const char *target);
STATUS      ObLookup(const char *path, OBJECT **out);          /* full resolve */
STATUS      ObLookupEx(const char *path, OBJECT **out, char *rest, size_t rest_cap);
void        ObFullPath(const OBJECT *obj, char *buf, size_t cap);
void        ObWalk(OBJECT *start, OB_WALK_CB cb, void *ctx);
const char *ObTypeName(uint32_t type);

#endif
