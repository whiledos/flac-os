/* Con - console subsystem (the "terminal"): key input and the line editor. */
#ifndef CON_H
#define CON_H

#include "types.h"

/*
 * Tab completion hook. Fills 'out' with candidates separated by '\n' (already
 * escaped, each a full replacement for the word that starts at *word_start and
 * ends at 'pos'), and returns the number of candidates.
 */
typedef int (*CON_COMPLETER)(const char *line, size_t pos, char *out, size_t cap, size_t *word_start);

extern bool ConInteractive;                  /* text-console session: programs may read the keyboard themselves */

void ConInitialize(void);                    /* opens the console devices */
int  ConReadKey(void);                       /* blocks; returns a key code */
int  ConPollKey(void);                       /* -1 if nothing pending */
void ConClear(void);

/* Prints 'prompt' and edits a line. Returns its length, or -1 on Ctrl-D at an empty line. */
int  ConReadLine(const char *prompt, char *buf, size_t cap);
void ConSetCompleter(CON_COMPLETER c);

void        ConHistoryAdd(const char *line);
void        ConHistoryReplaceLast(const char *line);
int         ConHistoryCount(void);           /* total lines ever added */
const char *ConHistoryGet(int index);        /* 0-based, NULL if rotated out */

NORETURN void ShellMain(void);               /* never returns */

#endif
