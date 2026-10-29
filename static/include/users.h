/*
 * Users - the accounts of this machine and the signed-in session user.
 *
 * Accounts live in /etc/vivid/users.ini (blocks "[name]" with uid=, salt=, hash=, home=); the hash is the
 * hex SHA-256 of "salt:password", empty for an account without a password. /etc/passwd is generated from the
 * same list for Linux programs. Every user has a home directory (/home/<name>) with its own ~/.config.
 * There is no privilege separation: the file system (FAT) has no owners or permissions, so this separates
 * settings and files by convention, not by enforcement.
 */
#ifndef USERS_H
#define USERS_H

#include "types.h"

#define USER_MAX 8

typedef struct USER {
    char     name[24];
    uint32_t uid;
    char     salt[20];
    char     hash[68];
    char     home[64];
} USER;

int         UsersLoad(void);                                   /* reads the account files once; returns the number of accounts */
int         UsersCount(void);
const USER *UserAt(int index);
const USER *UserFind(const char *name);
bool        UserHasPassword(const USER *u);
bool        UserPasswordOk(const USER *u, const char *password);   /* an account without a password accepts anything */
bool        UsersNeedLogin(void);                              /* more than one account, or the first one has a password */

const USER *UserCurrent(void);                                 /* the session user (the first account until somebody signs in) */
void        UserLogin(const USER *u);                          /* makes u the session user: shell environment, working directory */
void        UserLogout(void);                                  /* nobody is signed in until the next UserLogin */
bool        UserSignedIn(void);

STATUS      UserAdd(const char *name, const char *password, bool make_home);
STATUS      UserSetPassword(const char *name, const char *password);
STATUS      UserDelete(const char *name, bool remove_home);
bool        UserNameValid(const char *name);

#endif
