// ArmPlay exec shim (LD_PRELOAD) for the Wii recompile toolkit running inside the ArmPlay app.
//
// Android does not let an app execute files from its own data folder (W^X for apps targeting
// Android 10+), but it does let it map them as code, which is what /system/bin/linker64 does when
// it is started with a program as its first argument. Every program the build starts (CMake,
// Ninja's commands through /system/bin/sh, clang starting lld, the translator) goes through this
// library: an exec or spawn of a file under /data/ becomes "/system/bin/linker64 <file> <args>".
//
// A program started that way sees /system/bin/linker64 as /proc/self/exe, and CMake and clang find
// their own folders (CMAKE_ROOT, clang's resource and tool folders) from it. So the real program's
// path travels in ARMPLAY_SELF_EXE and readlink / realpath of /proc/self/exe answer with it while
// the process really is linker64.
//
// Everything here may run in a forked child before exec: no malloc, only the stack.

#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define LINKER "/system/bin/linker64"
#define SELF_ENV "ARMPLAY_SELF_EXE="
#define MAX_ARGS 4096
#define MAX_ENV 1024

extern char** environ;

static int needs_linker(const char* path) {
    return path != NULL && strncmp(path, "/data/", 6) == 0;
}

// file without a slash: the first executable match on PATH, into out (as execvp does)
static const char* search_path(const char* file, char* out, size_t outSize) {
    if (file == NULL || strchr(file, '/') != NULL) return file;
    const char* pathEnv = getenv("PATH");
    if (pathEnv == NULL) pathEnv = "/system/bin";
    const char* p = pathEnv;
    while (*p) {
        const char* end = strchr(p, ':');
        size_t len = end ? (size_t)(end - p) : strlen(p);
        if (len > 0 && len + 1 + strlen(file) + 1 <= outSize) {
            memcpy(out, p, len);
            out[len] = '/';
            strcpy(out + len + 1, file);
            if (access(out, X_OK) == 0 || (needs_linker(out) && access(out, R_OK) == 0)) return out;
        }
        if (!end) break;
        p = end + 1;
    }
    return file;
}

static size_t count(char* const* v) {
    size_t n = 0;
    while (v && v[n]) n++;
    return n;
}

// argv for linker64: LINKER, path, argv[1..]
static int linker_argv(const char* path, char* const argv[], char** out, size_t outCap) {
    size_t n = count(argv);
    if (n + 2 > outCap) return -1;
    out[0] = (char*)LINKER;
    out[1] = (char*)path;
    for (size_t i = 1; i < n; i++) out[i + 1] = argv[i];
    out[n > 0 ? n + 1 : 2] = NULL;
    return 0;
}

// envp with ARMPLAY_SELF_EXE=<path> (replacing an inherited one); selfBuf holds the new entry
static int self_env(const char* path, char* const envp[], char** out, size_t outCap, char* selfBuf, size_t selfSize) {
    size_t k = 0;
    if (strlen(SELF_ENV) + strlen(path) + 1 > selfSize) return -1;
    strcpy(selfBuf, SELF_ENV);
    strcat(selfBuf, path);
    for (size_t i = 0; envp && envp[i]; i++) {
        if (strncmp(envp[i], SELF_ENV, strlen(SELF_ENV)) == 0) continue;
        if (k + 2 >= outCap) return -1;
        out[k++] = envp[i];
    }
    out[k++] = selfBuf;
    out[k] = NULL;
    return 0;
}

typedef int (*execve_fn)(const char*, char* const[], char* const[]);
static execve_fn real_execve_fn(void) {
    static execve_fn fn;
    if (!fn) fn = (execve_fn)dlsym(RTLD_NEXT, "execve");
    return fn;
}

int execve(const char* path, char* const argv[], char* const envp[]) {
    if (!needs_linker(path)) return real_execve_fn()(path, argv, envp);
    char* args[MAX_ARGS];
    char* env[MAX_ENV];
    char self[PATH_MAX + 32];
    if (linker_argv(path, argv, args, MAX_ARGS) != 0 || self_env(path, envp, env, MAX_ENV, self, sizeof self) != 0) {
        errno = E2BIG;
        return -1;
    }
    return real_execve_fn()(LINKER, args, env);
}

int execv(const char* path, char* const argv[]) { return execve(path, argv, environ); }

int execvpe(const char* file, char* const argv[], char* const envp[]) {
    char found[PATH_MAX];
    const char* path = search_path(file, found, sizeof found);
    if (strchr(path, '/') == NULL) {
        errno = ENOENT;
        return -1;
    }
    return execve(path, argv, envp);
}

int execvp(const char* file, char* const argv[]) { return execvpe(file, argv, environ); }

// execl / execlp / execle: gather the arguments, then the matching v form
#define GATHER(first)                                    \
    char* args[MAX_ARGS];                                \
    size_t n = 0;                                        \
    va_list ap;                                          \
    va_start(ap, first);                                 \
    args[n++] = (char*)(first);                          \
    while (n < MAX_ARGS - 1) {                           \
        char* a = va_arg(ap, char*);                     \
        args[n++] = a;                                   \
        if (a == NULL) break;                            \
    }

int execl(const char* path, const char* arg, ...) {
    GATHER(arg)
    va_end(ap);
    args[n] = NULL;
    return execve(path, args, environ);
}

int execlp(const char* file, const char* arg, ...) {
    GATHER(arg)
    va_end(ap);
    args[n] = NULL;
    return execvp(file, args);
}

int execle(const char* path, const char* arg, ...) {
    GATHER(arg)
    char* const* envp = va_arg(ap, char* const*);
    va_end(ap);
    args[n] = NULL;
    return execve(path, args, envp);
}

typedef int (*spawn_fn)(pid_t*, const char*, const posix_spawn_file_actions_t*, const posix_spawnattr_t*,
                        char* const[], char* const[]);

static int spawn_common(const char* sym, pid_t* pid, const char* path, const posix_spawn_file_actions_t* fa,
                        const posix_spawnattr_t* attr, char* const argv[], char* const envp[]) {
    static spawn_fn realSpawn;
    if (!realSpawn) realSpawn = (spawn_fn)dlsym(RTLD_NEXT, "posix_spawn");
    if (!needs_linker(path)) {
        if (strcmp(sym, "posix_spawnp") == 0) {
            static spawn_fn realSpawnp;
            if (!realSpawnp) realSpawnp = (spawn_fn)dlsym(RTLD_NEXT, "posix_spawnp");
            return realSpawnp(pid, path, fa, attr, argv, envp);
        }
        return realSpawn(pid, path, fa, attr, argv, envp);
    }
    char* args[MAX_ARGS];
    char* env[MAX_ENV];
    char self[PATH_MAX + 32];
    if (linker_argv(path, argv, args, MAX_ARGS) != 0 || self_env(path, envp ? envp : environ, env, MAX_ENV, self, sizeof self) != 0)
        return E2BIG;
    return realSpawn(pid, LINKER, fa, attr, args, env);
}

int posix_spawn(pid_t* pid, const char* path, const posix_spawn_file_actions_t* fa, const posix_spawnattr_t* attr,
                char* const argv[], char* const envp[]) {
    return spawn_common("posix_spawn", pid, path, fa, attr, argv, envp);
}

int posix_spawnp(pid_t* pid, const char* file, const posix_spawn_file_actions_t* fa, const posix_spawnattr_t* attr,
                 char* const argv[], char* const envp[]) {
    char found[PATH_MAX];
    const char* path = search_path(file, found, sizeof found);
    if (needs_linker(path)) return spawn_common("posix_spawn", pid, path, fa, attr, argv, envp);
    return spawn_common("posix_spawnp", pid, file, fa, attr, argv, envp);
}

// ---- /proc/self/exe while the process is linker64 ----

static const char* self_override(void) {
    const char* self = getenv("ARMPLAY_SELF_EXE");
    return (self && *self) ? self : NULL;
}

typedef ssize_t (*readlink_fn)(const char*, char*, size_t);
typedef ssize_t (*readlinkat_fn)(int, const char*, char*, size_t);

static int is_proc_self_exe(const char* p) {
    return p && (strcmp(p, "/proc/self/exe") == 0 || strcmp(p, "/proc/thread-self/exe") == 0);
}

static int really_linker(ssize_t len, const char* buf) {
    static const char tail[] = "/linker64";
    size_t t = sizeof tail - 1;
    return len >= (ssize_t)t && memcmp(buf + len - t, tail, t) == 0;
}

static ssize_t answer(const char* self, char* buf, size_t size) {
    size_t len = strlen(self);
    if (len > size) len = size;
    memcpy(buf, self, len);
    return (ssize_t)len;
}

ssize_t readlink(const char* path, char* buf, size_t size) {
    static readlink_fn real;
    if (!real) real = (readlink_fn)dlsym(RTLD_NEXT, "readlink");
    ssize_t r = real(path, buf, size);
    const char* self = self_override();
    if (self && is_proc_self_exe(path) && really_linker(r, buf)) return answer(self, buf, size);
    return r;
}

ssize_t readlinkat(int dirfd, const char* path, char* buf, size_t size) {
    static readlinkat_fn real;
    if (!real) real = (readlinkat_fn)dlsym(RTLD_NEXT, "readlinkat");
    ssize_t r = real(dirfd, path, buf, size);
    const char* self = self_override();
    if (self && is_proc_self_exe(path) && really_linker(r, buf)) return answer(self, buf, size);
    return r;
}

typedef char* (*realpath_fn)(const char*, char*);
char* realpath(const char* path, char* resolved) {
    static realpath_fn real;
    if (!real) real = (realpath_fn)dlsym(RTLD_NEXT, "realpath");
    const char* self = self_override();
    if (self && is_proc_self_exe(path)) {
        char tmp[PATH_MAX];
        char* r = real(path, tmp);
        if (r && really_linker((ssize_t)strlen(tmp), tmp)) return real(self, resolved);
    }
    return real(path, resolved);
}

// _FORTIFY_SOURCE callers reach these instead of readlink / readlinkat
ssize_t __readlink_chk(const char* path, char* buf, size_t size, size_t bufSize) {
    if (size > bufSize) abort();
    return readlink(path, buf, size);
}

ssize_t __readlinkat_chk(int dirfd, const char* path, char* buf, size_t size, size_t bufSize) {
    if (size > bufSize) abort();
    return readlinkat(dirfd, path, buf, size);
}
