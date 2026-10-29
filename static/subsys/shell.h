/* Internal interface between the zsh-style interpreter (zsh.c) and the builtin commands (cmds.c). */
#ifndef SHELL_H
#define SHELL_H

#include "types.h"
#include "fs.h"

/* ---- stdio of the running command ------------------------------------------------ */
void Out(const char *fmt, ...) PRINTF_FMT(1, 2);
void OutRaw(const char *s, size_t n);
bool OutIsTty(void);                         /* false when piped or redirected */
void ShErr(const char *cmd, const char *what, STATUS st);   /* "cmd: what: No such file or directory" */
void ShMsg(const char *fmt, ...) PRINTF_FMT(1, 2);          /* error text on the console */
const char *StrError(STATUS st);

typedef struct SH_INPUT {
    const char *buf;
    size_t      len;
    bool        present;                     /* stdin is a pipe or file */
} SH_INPUT;
extern SH_INPUT ShIn;

/* ---- environment and working directory ---------------------------------------------- */
const char *ShGetVar(const char *name);
void        ShSetVar(const char *name, const char *value, bool exported);
void        ShUnsetVar(const char *name);
void        ShForEachVar(void (*cb)(const char *name, const char *value, bool exported, void *ctx), void *ctx);
const char *ShCwd(void);
STATUS      ShChdir(const char *abs);
STATUS      ShResolve(const char *arg, char *out);     /* ~, relative paths, .. -> absolute */

/* ---- aliases, history, execution -------------------------------------------------------- */
const char *ShGetAlias(const char *name);
void        ShSetAlias(const char *name, const char *value);
void        ShUnsetAlias(const char *name);
void        ShForEachAlias(void (*cb)(const char *name, const char *value, void *ctx), void *ctx);
int         ShRunLine(const char *line);               /* returns the exit status */
int         ShSource(const char *abs_path);
void        ShRequestExit(void);

/* ---- services for the desktop terminal (syscalls) ------------------------------------ */
int         ShExecCapture(const char *line, char *out, size_t cap, size_t *outlen);   /* returns exit status */
void        ShPromptString(char *out, size_t cap);
int         ShComplete(const char *line, size_t pos, char *out, size_t cap, size_t *word_start);
void        ShStdoutWrite(const char *s, size_t n);     /* stdout of user programs */
bool        ShResolveProgram(const char *name, char *abs);
int         ShRunProgram(const char *abs, const char *args, bool wait);
bool        ShReadSecret(char *out, size_t cap);          /* a line without echo (passwords); false on Ctrl-D */

/* ---- builtins ------------------------------------------------------------------------------ */
typedef struct BUILTIN {
    const char *name;
    const char *usage;
    const char *help;
    int (*fn)(int argc, char **argv);
} BUILTIN;

extern const BUILTIN ShBuiltins[];
extern const size_t  ShBuiltinCount;

/* helpers shared with zsh.c for glob/completion */
typedef struct DIR_ENTRY {
    char     *name;
    FILE_INFO fi;
} DIR_ENTRY;

typedef struct DIR_LIST {
    DIR_ENTRY *e;
    int        n, cap;
} DIR_LIST;

STATUS DirRead(const char *abs, DIR_LIST *out);        /* all entries, including . and .. */
void   DirFree(DIR_LIST *l);
void   DirSort(DIR_LIST *l);                           /* case-insensitive by name */
bool   GlobMatch(const char *pat, const char *s);

#endif
