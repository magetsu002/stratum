// Guest-only LD_PRELOAD fault shim for resize2fs. Not a production library.
#define _GNU_SOURCE
#include <dlfcn.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include <stdlib.h>

static void after_write(int fd, ssize_t count) {
    struct stat st;
    if (count <= 0 || fstat(fd, &st) || !S_ISBLK(st.st_mode)) return;
    // A real block-device write completed; flush it, then stop the tool.
    if (fsync(fd)) _exit(125);
    const char marker[] = "RESIZE_TOOL_WRITE_COMPLETED\nCRASH_READY\n";
    if (write(STDOUT_FILENO, marker, sizeof(marker)-1) != sizeof(marker)-1) _exit(125);
    raise(SIGSTOP);
}
ssize_t pwrite64(int fd, const void *buf, size_t n, off64_t offset) {
    ssize_t (*real)(int, const void *, size_t, off64_t) = dlsym(RTLD_NEXT, "pwrite64");
    if (!real) _exit(125);
    ssize_t r = real(fd, buf, n, offset);
    after_write(fd, r);
    return r;
}
ssize_t pwrite(int fd, const void *buf, size_t n, off_t offset) {
    ssize_t (*real)(int, const void *, size_t, off_t) = dlsym(RTLD_NEXT, "pwrite");
    if (!real) _exit(125);
    ssize_t r = real(fd, buf, n, offset);
    after_write(fd, r);
    return r;
}
