/* File operations shared by Files and the desktop: copy, move and delete (folders too), new items, a clipboard that works across
 * windows (a small file in /tmp), sizes and dates. All paths are absolute. */
#ifndef FILEOPS_H
#define FILEOPS_H

#include "ustatic.h"

void     fo_join(char *out, size_t cap, const char *dir, const char *name);
bool     fo_exists(const char *path);
bool     fo_is_dir(const char *path);
void     fo_unique(char *out, size_t cap, const char *dir, const char *name);   /* a free path in dir: name, "name - copy", "name - copy 2" ... */
bool     fo_remove(const char *path);                                           /* a file, or a folder with everything in it */
bool     fo_copy(const char *src, const char *dst_dir, char *out, size_t cap);  /* out: the path of the copy; refuses to copy a folder into itself */
bool     fo_move(const char *src, const char *dst_dir, char *out, size_t cap);
uint64_t fo_size(const char *path, int *files, int *dirs);                      /* total bytes below path; counts what is inside */
bool     fo_new_folder(const char *dir, char *out, size_t cap);                 /* "New folder", "New folder 2" ... */
bool     fo_new_text(const char *dir, char *out, size_t cap);                   /* an empty "New Text Document.txt" */
const char *fo_base(const char *path);                                          /* the name after the last slash */

void     fo_clip_set(const char *path, bool cut);
bool     fo_clip_get(char *path, size_t cap, bool *cut);
void     fo_clip_clear(void);
bool     fo_paste(const char *dir, char *out, size_t cap);                      /* copies or moves what the clipboard holds into dir */

const char *fo_type(const char *name, bool dir);                                /* "Folder", "Text document", "Image", ... */
void     fo_date(uint16_t date, uint16_t time, char *out, size_t cap);          /* FAT date and time as "2026-10-30 14:05" */

#endif
