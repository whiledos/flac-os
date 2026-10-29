/* Users: account table, session user, home directories. See users.h. */
#include "users.h"
#include "ke.h"
#include "rtl.h"
#include "fs.h"
#include "shell.h"

#define USERS_INI   "/etc/vivid/users.ini"
#define LEGACY_INI  "/etc/vivid/user.ini"

static USER Users[USER_MAX];
static int NUsers;
static bool Loaded;
static const USER *Current;                 /* NULL: signed out */

static bool ReadFile(const char *path, char *buf, size_t cap)
{
    size_t got = 0;
    if (!ST_SUCCESS(VfsRead(path, 0, buf, cap - 1, &got))) return false;
    buf[got] = 0;
    return true;
}

static bool WriteFile(const char *path, const char *text)
{
    FILE_INFO fi;
    if (!ST_SUCCESS(VfsStat(path, &fi))) { if (!ST_SUCCESS(VfsCreate(path, false))) return false; }
    else VfsTruncate(path, 0);
    size_t put = 0;
    return ST_SUCCESS(VfsWrite(path, 0, text, strlen(text), &put));
}

static void MakeDir(const char *path)
{
    FILE_INFO fi;
    if (!ST_SUCCESS(VfsStat(path, &fi))) VfsCreate(path, true);
}

bool UserNameValid(const char *n)
{
    size_t l = strlen(n);
    if (l < 1 || l > 23) return false;
    if (!((n[0] >= 'a' && n[0] <= 'z') || n[0] == '_')) return false;
    for (size_t i = 1; i < l; i++)
        if (!((n[i] >= 'a' && n[i] <= 'z') || (n[i] >= '0' && n[i] <= '9') || n[i] == '_' || n[i] == '-')) return false;
    return true;
}

static void Parse(char *text)
{
    USER *cur = 0;
    for (char *line = text; *line;) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = 0;
        size_t l = strlen(line);
        while (l && (line[l - 1] == '\r' || line[l - 1] == ' ')) line[--l] = 0;
        if (line[0] == '[' && l > 2 && line[l - 1] == ']' && NUsers < USER_MAX) {
            cur = &Users[NUsers++];
            memset(cur, 0, sizeof(*cur));
            line[l - 1] = 0;
            strlcpy(cur->name, line + 1, sizeof(cur->name));
            cur->uid = 1000;
        } else if (cur) {
            if (!strncmp(line, "uid=", 4)) { bool ok; uint64_t v = RtlParseU64(line + 4, 10, &ok); if (ok) cur->uid = (uint32_t)v; }
            else if (!strncmp(line, "salt=", 5)) strlcpy(cur->salt, line + 5, sizeof(cur->salt));
            else if (!strncmp(line, "hash=", 5)) strlcpy(cur->hash, line + 5, sizeof(cur->hash));
            else if (!strncmp(line, "home=", 5)) strlcpy(cur->home, line + 5, sizeof(cur->home));
        }
        if (!nl) break;
        line = nl + 1;
    }
    for (int i = 0; i < NUsers; i++)
        if (!Users[i].home[0]) RtlFormat(Users[i].home, sizeof(Users[i].home), "/home/%s", Users[i].name);
}

/* Older installations have a single account in user.ini (name=, salt=, hash=) whose home is /home/admin. */
static void ImportLegacy(void)
{
    char buf[512];
    if (!ReadFile(LEGACY_INI, buf, sizeof(buf))) return;
    USER u;
    memset(&u, 0, sizeof(u));
    u.uid = 1000;
    for (char *line = buf; *line;) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = 0;
        if (!strncmp(line, "name=", 5)) strlcpy(u.name, line + 5, sizeof(u.name));
        else if (!strncmp(line, "salt=", 5)) strlcpy(u.salt, line + 5, sizeof(u.salt));
        else if (!strncmp(line, "hash=", 5)) strlcpy(u.hash, line + 5, sizeof(u.hash));
        if (!nl) break;
        line = nl + 1;
    }
    if (!u.name[0]) return;
    FILE_INFO fi;
    strlcpy(u.home, ST_SUCCESS(VfsStat("/home/admin", &fi)) ? "/home/admin" : "/home/", sizeof(u.home));
    if (!strcmp(u.home, "/home/")) RtlFormat(u.home, sizeof(u.home), "/home/%s", u.name);
    Users[NUsers++] = u;
}

/* Rewrites users.ini, the legacy user.ini (first account, for older tools) and /etc/passwd. */
static void Save(void)
{
    static char ini[USER_MAX * 200 + 64], pw[USER_MAX * 100 + 64];
    size_t io = 0, po = 0;
    ini[0] = pw[0] = 0;
    for (int i = 0; i < NUsers; i++) {
        const USER *u = &Users[i];
        io += (size_t)RtlFormat(ini + io, sizeof(ini) - io, "[%s]\nuid=%u\nsalt=%s\nhash=%s\nhome=%s\n\n", u->name, u->uid, u->salt, u->hash, u->home);
        po += (size_t)RtlFormat(pw + po, sizeof(pw) - po, "%s:x:%u:%u:%s:%s:/bin/zsh\n", u->name, u->uid, u->uid, u->name, u->home);
    }
    MakeDir("/etc/vivid");
    WriteFile(USERS_INI, ini);
    WriteFile("/etc/passwd", pw);
    if (NUsers) {
        char legacy[256];
        RtlFormat(legacy, sizeof(legacy), "name=%s\nsalt=%s\nhash=%s\n", Users[0].name, Users[0].salt, Users[0].hash);
        WriteFile(LEGACY_INI, legacy);
    }
}

int UsersLoad(void)
{
    if (Loaded) return NUsers;
    Loaded = true;
    static char buf[USER_MAX * 220 + 64];
    if (ReadFile(USERS_INI, buf, sizeof(buf))) Parse(buf);
    if (!NUsers) ImportLegacy();
    if (!NUsers) {                                          /* a bare system: one account without a password */
        USER *u = &Users[NUsers++];
        memset(u, 0, sizeof(*u));
        strlcpy(u->name, "admin", sizeof(u->name));
        u->uid = 1000;
        strlcpy(u->home, "/home/admin", sizeof(u->home));
    }
    if (!UserHasPassword(&Users[0]) && NUsers == 1) Current = &Users[0];       /* nothing to sign in to */
    KeLog("users", "%d account(s): %s%s", NUsers, Users[0].name, NUsers > 1 ? ", ..." : "");
    return NUsers;
}

int UsersCount(void) { UsersLoad(); return NUsers; }
const USER *UserAt(int i) { UsersLoad(); return i >= 0 && i < NUsers ? &Users[i] : 0; }

const USER *UserFind(const char *name)
{
    UsersLoad();
    for (int i = 0; i < NUsers; i++) if (!strcmp(Users[i].name, name)) return &Users[i];
    return 0;
}

bool UserHasPassword(const USER *u) { return u->hash[0] != 0; }

static void HashPassword(const char *salt, const char *password, char *hex)
{
    char tmp[96];
    uint8_t h[32];
    int n = RtlFormat(tmp, sizeof(tmp), "%s:%s", salt, password);
    RtlSha256(tmp, (size_t)n, h);
    for (int i = 0; i < 32; i++) RtlFormat(hex + 2 * i, 3, "%02x", h[i]);
}

bool UserPasswordOk(const USER *u, const char *password)
{
    if (!UserHasPassword(u)) return true;
    char hex[68];
    HashPassword(u->salt, password, hex);
    return !strcmp(hex, u->hash);
}

bool UsersNeedLogin(void) { UsersLoad(); return NUsers > 1 || UserHasPassword(&Users[0]); }

const USER *UserCurrent(void) { UsersLoad(); return Current ? Current : &Users[0]; }
bool UserSignedIn(void) { UsersLoad(); return Current != 0; }
void UserLogout(void) { Current = 0; }

void UserLogin(const USER *u)
{
    Current = u;
    ShSetVar("USER", u->name, true);
    ShSetVar("LOGNAME", u->name, true);
    ShSetVar("HOME", u->home, true);
    char hist[96];
    RtlFormat(hist, sizeof(hist), "%s/.zsh_history", u->home);
    ShSetVar("HISTFILE", hist, false);
    FILE_INFO fi;
    if (ST_SUCCESS(VfsStat(u->home, &fi))) ShChdir(u->home);
    KeLog("users", "%s signed in", u->name);
}

static void MakeHome(const USER *u)
{
    char p[96];
    MakeDir("/home");
    MakeDir(u->home);
    RtlFormat(p, sizeof(p), "%s/.config", u->home); MakeDir(p);
    RtlFormat(p, sizeof(p), "%s/Documents", u->home); MakeDir(p);
    RtlFormat(p, sizeof(p), "%s/.zshrc", u->home);
    FILE_INFO fi;
    if (!ST_SUCCESS(VfsStat(p, &fi))) WriteFile(p, "# ~/.zshrc - personal zsh startup (alias, export, PROMPT=...)\n");
    RtlFormat(p, sizeof(p), "%s/readme.txt", u->home);
    if (!ST_SUCCESS(VfsStat(p, &fi))) {
        char t[200];
        RtlFormat(t, sizeof(t), "Welcome to Vivid, %s.\n\nThis is your home directory (%s).\nYour settings are in .config.\n", u->name, u->home);
        WriteFile(p, t);
    }
}

static void SetPassword(USER *u, const char *password)
{
    if (!password || !password[0]) { u->salt[0] = u->hash[0] = 0; return; }
    uint64_t r = HalRandom64();
    RtlFormat(u->salt, sizeof(u->salt), "%016llx", (unsigned long long)r);
    HashPassword(u->salt, password, u->hash);
}

STATUS UserAdd(const char *name, const char *password, bool make_home)
{
    UsersLoad();
    if (!UserNameValid(name)) return ST_INVALID;
    if (UserFind(name)) return ST_EXISTS;
    if (NUsers >= USER_MAX) return ST_NO_SPACE;
    uint32_t uid = 1000;
    for (int i = 0; i < NUsers; i++) if (Users[i].uid >= uid) uid = Users[i].uid + 1;
    const USER *cur = Current;                              /* Users[] does not move on add, but keep the pointer valid anyway */
    USER *u = &Users[NUsers++];
    memset(u, 0, sizeof(*u));
    strlcpy(u->name, name, sizeof(u->name));
    u->uid = uid;
    RtlFormat(u->home, sizeof(u->home), "/home/%s", name);
    SetPassword(u, password);
    Current = cur;
    if (make_home) MakeHome(u);
    Save();
    return ST_OK;
}

STATUS UserSetPassword(const char *name, const char *password)
{
    USER *u = (USER *)UserFind(name);
    if (!u) return ST_NOT_FOUND;
    SetPassword(u, password);
    Save();
    return ST_OK;
}

STATUS UserDelete(const char *name, bool remove_home)
{
    UsersLoad();
    int idx = -1;
    for (int i = 0; i < NUsers; i++) if (!strcmp(Users[i].name, name)) idx = i;
    if (idx < 0) return ST_NOT_FOUND;
    if (NUsers == 1) return ST_INVALID;                     /* the last account stays */
    if (Current == &Users[idx]) return ST_INVALID;          /* nobody deletes the account they are using */
    if (remove_home) {
        VfsRemove(Users[idx].home);                         /* only an empty directory goes: files are never deleted behind the user's back */
    }
    const USER *cur = Current;
    int cur_idx = cur ? (int)(cur - Users) : -1;
    for (int i = idx; i + 1 < NUsers; i++) Users[i] = Users[i + 1];
    NUsers--;
    if (cur_idx > idx) cur_idx--;
    Current = cur_idx >= 0 ? &Users[cur_idx] : 0;
    Save();
    return ST_OK;
}
