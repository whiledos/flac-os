/* musl test: a real libc on the Linux layer (built with zig cc -target x86_64-linux-musl -static). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include <unistd.h>
#include <dirent.h>
#include <errno.h>
#include <sys/stat.h>
#include <sys/wait.h>

static int failures;
#define CHECK(name, cond) do { int ok_ = (cond) ? 1 : 0; printf("  %s %s\n", ok_ ? "ok  " : "FAIL", name); if (!ok_) failures++; } while (0)

static int cmpint(const void *a, const void *b) { return *(const int *)a - *(const int *)b; }

int main(int argc, char **argv)
{
    printf("Hello from musl on FlacOS! argc=%d argv[0]=%s\n", argc, argv[0]);
    CHECK("printf returns", printf("%d %5.2f %s %c %x\n", 42, 3.14159, "str", 'z', 255) > 0);

    char buf[64];
    snprintf(buf, sizeof(buf), "%.3f", sqrt(2.0));
    CHECK("libm sqrt", !strcmp(buf, "1.414"));
    snprintf(buf, sizeof(buf), "%.4f", sin(1.0) * cos(1.0) + atan2(1.0, 2.0) + exp(1.0) + log(10.0) + pow(2.0, 0.5));
    CHECK("libm sin/cos/atan2/exp/log/pow", !strcmp(buf, "7.3534"));

    int *a = malloc(1000 * sizeof(int));
    for (int i = 0; i < 1000; i++) a[i] = (i * 7919) % 1000;
    qsort(a, 1000, sizeof(int), cmpint);
    int sorted = 1;
    for (int i = 1; i < 1000; i++) if (a[i - 1] > a[i]) sorted = 0;
    CHECK("malloc + qsort", sorted);
    a = realloc(a, 5 * 1024 * 1024);                      /* large: mmap / mremap path */
    memset(a, 7, 5 * 1024 * 1024);
    CHECK("realloc to 5 MiB", a && ((char *)a)[5 * 1024 * 1024 - 1] == 7);
    free(a);

    CHECK("getenv HOME", getenv("HOME") != NULL);
    char cwd[128];
    CHECK("getcwd", getcwd(cwd, sizeof(cwd)) != NULL);
    printf("  HOME=%s cwd=%s uid=%d\n", getenv("HOME") ? getenv("HOME") : "(none)", cwd, (int)getuid());

    FILE *f = fopen("/etc/hostname", "r");
    char line[64] = "";
    CHECK("fopen/fgets /etc/hostname", f && fgets(line, sizeof(line), f) && line[0]);
    if (f) fclose(f);

    f = fopen("/tmp/musl_test.txt", "w");
    fprintf(f, "line one\nline %d\n", 2);
    fclose(f);
    f = fopen("/tmp/musl_test.txt", "r");
    int n = 0;
    while (fgets(line, sizeof(line), f)) n++;
    fclose(f);
    CHECK("write and read a file with stdio", n == 2);
    struct stat st;
    CHECK("stat", stat("/tmp/musl_test.txt", &st) == 0 && st.st_size == 16);
    CHECK("unlink", unlink("/tmp/musl_test.txt") == 0);

    DIR *d = opendir("/bin");
    int entries = 0;
    struct dirent *e;
    while (d && (e = readdir(d))) entries++;
    if (d) closedir(d);
    CHECK("opendir/readdir /bin", entries > 5);

    time_t t = time(NULL);
    struct tm *tm = gmtime(&t);
    CHECK("time/gmtime", tm && tm->tm_year + 1900 >= 2024);
    clock_t c0 = clock();
    (void)c0;

    CHECK("strtod / atoi", strtod("2.5e3", NULL) == 2500.0 && atoi("-17") == -17);
    CHECK("errno on a missing file", fopen("/no/such/file", "r") == NULL && errno == ENOENT);

    pid_t pid = fork();
    if (pid == 0) _exit(5);
    int status = 0;
    CHECK("fork + waitpid", pid > 0 && waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 5);

    int pfd[2];
    CHECK("pipe", pipe(pfd) == 0);
    if (fork() == 0) { close(pfd[0]); write(pfd[1], "ping", 4); _exit(0); }
    close(pfd[1]);
    char pb[8] = "";
    CHECK("read from a child through a pipe", read(pfd[0], pb, 4) == 4 && !memcmp(pb, "ping", 4));
    wait(NULL);

    printf(failures ? "RESULT: FAILED\n" : "RESULT: ALL OK\n");
    return failures ? 1 : 0;
}
