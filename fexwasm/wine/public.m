// SPDX-License-Identifier: GPL-3.0-only
// Wine and what is built around it use some system functions that Apple does not publish for iOS, which an app in the App Store may not have. In the library
// that needs no unlock their names lead here: the same is done with published ones, or what they are asked for is left out.
#import <Foundation/Foundation.h>
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <mach/mach.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <sys/attr.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <sys/xattr.h>
#include <unistd.h>

static void *system_function(const char *name) {
    static void *library;
    if (!library) library = dlopen("/usr/lib/libSystem.B.dylib", RTLD_LAZY);
    return dlsym(library, name);
}
#define REAL(name) ({ static __typeof__(&name) f; if (!f) f = (__typeof__(&name))system_function(#name); f; })

#pragma GCC visibility push(hidden)  // for this library alone
// Memory. Those of <mach/vm_map.h> take 64-bit addresses as well.
kern_return_t mach_vm_protect(vm_map_t task, uint64_t at, uint64_t size, boolean_t most, vm_prot_t protection) { return vm_protect(task, at, size, most, protection); }
kern_return_t mach_vm_region(vm_map_t task, uint64_t *at, uint64_t *size, vm_region_flavor_t kind, vm_region_info_t about, mach_msg_type_number_t *count, mach_port_t *object) {
    return vm_region_64(task, (vm_address_t *)at, (vm_size_t *)size, kind, about, count, object);
}
kern_return_t mach_vm_region_recurse(vm_map_t task, uint64_t *at, uint64_t *size, natural_t *depth, vm_region_recurse_info_t about, mach_msg_type_number_t *count) {
    return vm_region_recurse_64(task, (vm_address_t *)at, (vm_size_t *)size, depth, about, count);
}
kern_return_t mach_vm_read_overwrite(vm_map_t task, uint64_t at, uint64_t size, uint64_t to, uint64_t *got) { return vm_read_overwrite(task, at, size, to, (vm_size_t *)got); }
kern_return_t mach_vm_write(vm_map_t task, uint64_t at, vm_offset_t from, mach_msg_type_number_t size) { return vm_write(task, at, from, size); }
kern_return_t mach_vm_purgable_control(vm_map_t task, uint64_t at, vm_purgable_t what, int *state) { return vm_purgable_control(task, at, what, state); }

// Waiting for a number in memory. Published since iOS 17.4, for <os/os_sync_wait_on_address.h>, which is newer than our SDK.
extern int os_sync_wait_on_address(void *at, uint64_t value, size_t size, uint32_t flags);
extern int os_sync_wait_on_address_with_timeout(void *at, uint64_t value, size_t size, uint32_t flags, uint32_t clock, uint64_t nanoseconds);
extern int os_sync_wake_by_address_any(void *at, size_t size, uint32_t flags), os_sync_wake_by_address_all(void *at, size_t size, uint32_t flags);
enum { KIND = 0xFF, SHARED = 3, WIDE = 5, WIDE_SHARED = 6, ALL = 0x100, NO_ERRNO = 0x1000000, UPTIME = 32 /* OS_CLOCK_MACH_ABSOLUTE_TIME */ };
static size_t width(uint32_t what) { return (what & KIND) == WIDE || (what & KIND) == WIDE_SHARED ? 8 : 4; }
static uint32_t shared(uint32_t what) { return (what & KIND) == SHARED || (what & KIND) == WIDE_SHARED; }
int __ulock_wait(uint32_t what, void *at, uint64_t value, uint32_t microseconds) {
    int r = microseconds ? REAL(os_sync_wait_on_address_with_timeout)(at, value, width(what), shared(what), UPTIME, microseconds * 1000ull) : REAL(os_sync_wait_on_address)(at, value, width(what), shared(what));
    return r < 0 && what & NO_ERRNO ? -errno : r;
}
int __ulock_wake(uint32_t what, void *at, uint64_t value) {
    int r = (what & ALL ? REAL(os_sync_wake_by_address_all) : REAL(os_sync_wake_by_address_any))(at, width(what), shared(what));
    return r < 0 && what & NO_ERRNO ? -errno : r;
}
int __pthread_kill(mach_port_t thread, int number) {
    pthread_t t = pthread_from_mach_thread_np(thread);
    return t ? pthread_kill(t, number) : ESRCH;
}

// What the system knows of the app: whether a debugger allowed it to make code (none is needed here), and its memory limit, for which Wine asks
// os_proc_available_memory then.
int csops(pid_t process, unsigned what, void *to, size_t size) { errno = ENOSYS; return -1; }
int memorystatus_control(uint32_t what, int32_t process, uint32_t flags, void *to, size_t size) { errno = ENOSYS; return -1; }
int proc_pidfdinfo(int process, int fd, int what, void *to, int size) { return 0; }
// Whether a socket is the one that Wine opened (Session.m): those get a mark, a limit that is one byte from the usual.
enum { MARK = 2049 };
uint64_t socket_number(int fd, bool fresh) {
    int is = MARK;
    socklen_t size = sizeof is;
    if (fresh) setsockopt(fd, SOL_SOCKET, SO_SNDLOWAT, &is, size);
    return !getsockopt(fd, SOL_SOCKET, SO_SNDLOWAT, &is, &size) && is == MARK ? MARK : 0;
}

// The folder for Metal's compiled shaders stays the app's usual one.
NSString *MTLGetShaderCachePath(void) { return nil; }
void MTLSetShaderCachePath(NSString *path) {}

// Ports with names. Whoever asks for one is in this process too.
static struct { char name[128]; mach_port_t port; } ports[64];
static pthread_mutex_t ports_lock = PTHREAD_MUTEX_INITIALIZER;
kern_return_t bootstrap_register2(mach_port_t from, const char *name, mach_port_t port, uint64_t flags) {
    kern_return_t r = KERN_NO_SPACE;
    pthread_mutex_lock(&ports_lock);
    int place = -1;
    for (int i = 0; i < 64; i++) if (ports[i].name[0] ? !strcmp(ports[i].name, name) : place < 0) { place = i; if (ports[i].name[0]) break; }
    if (place >= 0 && strlen(name) < sizeof ports->name) {
        strcpy(ports[place].name, name);
        ports[place].port = port;
        r = KERN_SUCCESS;
    }
    pthread_mutex_unlock(&ports_lock);
    return r;
}
kern_return_t bootstrap_look_up(mach_port_t from, const char *name, mach_port_t *port) {
    kern_return_t r = 1102;  // BOOTSTRAP_UNKNOWN_SERVICE
    pthread_mutex_lock(&ports_lock);
    for (int i = 0; i < 64; i++) if (ports[i].name[0] && !strcmp(ports[i].name, name) && !(r = mach_port_mod_refs(mach_task_self(), ports[i].port, MACH_PORT_RIGHT_SEND, 1))) *port = ports[i].port;
    pthread_mutex_unlock(&ports_lock);
    return r;
}

// A current folder for each thread. Only paths that do not begin with / depend on it, and those are made whole here for all of this library.
static pthread_key_t folder_key;
static pthread_once_t folder_once = PTHREAD_ONCE_INIT;
static void make_key(void) { pthread_key_create(&folder_key, free); }
static const char *folder(void) { pthread_once(&folder_once, make_key); return pthread_getspecific(folder_key); }
static int stay(const char *path) {
    pthread_once(&folder_once, make_key);
    free(pthread_getspecific(folder_key));
    char *copy = strdup(path);
    return copy && !pthread_setspecific(folder_key, copy) ? 0 : (errno = ENOMEM, -1);
}
int pthread_fchdir_np(int fd) {
    char path[PATH_MAX];
    struct stat s;
    if (fstat(fd, &s)) return -1;
    if (!S_ISDIR(s.st_mode)) return errno = ENOTDIR, -1;
    return fcntl(fd, F_GETPATH, path) ? -1 : stay(path);
}
int pthread_chdir_np(const char *path) {
    extern int open(const char *, int, ...);
    int fd = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return -1;
    int r = pthread_fchdir_np(fd), was = errno;
    close(fd);
    errno = was;
    return r;
}
const char *placed(const char *path, char *whole) {
    const char *in;
    if (!path || !path[0] || path[0] == '/' || !(in = folder())) return path;
    return snprintf(whole, PATH_MAX, "%s/%s", in, path) < PATH_MAX ? whole : path;
}
char *getcwd(char *to, size_t size) {
    const char *in = folder();
    char path[PATH_MAX];
    if (!in && !(in = realpath(".", path))) return NULL;
    if (!to) return strdup(in);
    if (strlen(in) >= size) return errno = ERANGE, NULL;
    return strcpy(to, in);
}
#define WHOLE(path) placed(path, (char[PATH_MAX]){0})
int stat(const char *path, struct stat *s) { return fstatat(AT_FDCWD, WHOLE(path), s, 0); }
int lstat(const char *path, struct stat *s) { return fstatat(AT_FDCWD, WHOLE(path), s, AT_SYMLINK_NOFOLLOW); }
int access(const char *path, int how) { return faccessat(AT_FDCWD, WHOLE(path), how, 0); }
int mkdir(const char *path, mode_t mode) { return mkdirat(AT_FDCWD, WHOLE(path), mode); }
int unlink(const char *path) { return unlinkat(AT_FDCWD, WHOLE(path), 0); }
int rmdir(const char *path) { return unlinkat(AT_FDCWD, WHOLE(path), AT_REMOVEDIR); }
int remove(const char *path) {
    struct stat s;
    return lstat(path, &s) ? -1 : S_ISDIR(s.st_mode) ? rmdir(path) : unlink(path);
}
int rename(const char *from, const char *to) { return renameat(AT_FDCWD, WHOLE(from), AT_FDCWD, WHOLE(to)); }
int symlink(const char *to, const char *path) { return symlinkat(to, AT_FDCWD, WHOLE(path)); }
int link(const char *from, const char *to) { return linkat(AT_FDCWD, WHOLE(from), AT_FDCWD, WHOLE(to), 0); }
ssize_t readlink(const char *path, char *to, size_t size) { return readlinkat(AT_FDCWD, WHOLE(path), to, size); }
int chmod(const char *path, mode_t mode) { return fchmodat(AT_FDCWD, WHOLE(path), mode, 0); }
int utimes(const char *path, const struct timeval times[2]) {
    struct timespec t[2];
    for (int i = 0; times && i < 2; i++) t[i] = (struct timespec){times[i].tv_sec, times[i].tv_usec * 1000};
    return utimensat(AT_FDCWD, WHOLE(path), times ? t : NULL, 0);
}
DIR *opendir(const char *path) {
    int fd = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    DIR *d = fd < 0 ? NULL : fdopendir(fd);
    if (fd >= 0 && !d) close(fd);
    return d;
}
// The address of a socket holds 104 characters, less than the path of the app's folder has. The server's lies in the current folder; it gets a short name in
// the folder for temporary files on the way.
static bool shorten(const struct sockaddr *to, socklen_t size, struct sockaddr_un *a, char *path) {
    if (!to || to->sa_family != AF_UNIX || size <= offsetof(struct sockaddr_un, sun_path)) return false;
    char name[sizeof a->sun_path + 1] = "";
    memcpy(name, ((const struct sockaddr_un *)to)->sun_path, MIN(size - offsetof(struct sockaddr_un, sun_path), sizeof a->sun_path));
    if (!name[0] || name[0] == '/' || !folder()) return false;
    static _Atomic int count;
    *a = (struct sockaddr_un){.sun_family = AF_UNIX, .sun_len = sizeof *a};
    strlcpy(path, placed(name, (char[PATH_MAX]){0}), PATH_MAX);
    return snprintf(a->sun_path, sizeof a->sun_path, "%ss%x", NSTemporaryDirectory().fileSystemRepresentation, atomic_fetch_add(&count, 1)) < sizeof a->sun_path;
}
int bind(int fd, const struct sockaddr *to, socklen_t size) {
    struct sockaddr_un a;
    char path[PATH_MAX];
    if (!shorten(to, size, &a, path)) return REAL(bind)(fd, to, size);
    unlinkat(AT_FDCWD, a.sun_path, 0);
    if (REAL(bind)(fd, (struct sockaddr *)&a, sizeof a)) return -1;
    return renameatx_np(AT_FDCWD, a.sun_path, AT_FDCWD, path, RENAME_EXCL) ? (unlinkat(AT_FDCWD, a.sun_path, 0), errno = EADDRINUSE, -1) : 0;
}
int connect(int fd, const struct sockaddr *to, socklen_t size) {
    struct sockaddr_un a;
    char path[PATH_MAX];
    if (!shorten(to, size, &a, path)) return REAL(connect)(fd, to, size);
    unlinkat(AT_FDCWD, a.sun_path, 0);
    if (symlinkat(path, AT_FDCWD, a.sun_path)) return -1;
    int r = REAL(connect)(fd, (struct sockaddr *)&a, sizeof a), was = errno;
    unlinkat(AT_FDCWD, a.sun_path, 0);
    errno = was;
    return r;
}
int getattrlist(const char *path, void *what, void *to, size_t size, unsigned int options) { return REAL(getattrlist)(WHOLE(path), what, to, size, options); }
ssize_t getxattr(const char *path, const char *name, void *to, size_t size, uint32_t at, int options) { return REAL(getxattr)(WHOLE(path), name, to, size, at, options); }
ssize_t listxattr(const char *path, char *to, size_t size, int options) { return REAL(listxattr)(WHOLE(path), to, size, options); }
