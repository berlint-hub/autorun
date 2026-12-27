#!/usr/bin/env python3
"""Check the production positioned-I/O shims, including OpenTTD's header probe.
A file on the card is read by the card's cache, without the position or the lock
(source/sd_cache.c, tests/sd_cache_device.c); any other device is moved and moved
back. A read that the device fails on the way is a failure, not a short one."""
from pathlib import Path
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[2]
path = 'horizon-wine/source/runtime_platform.c'
source = (root / path).read_text()
if '--baseline' in sys.argv:
    source = subprocess.check_output(['git', '-C', str(root), 'show', f'HEAD:{path}'], text=True)
start = source.index('ssize_t pread(')
code = source[start:source.index('int openat(', start)]
code = code.replace('pread(', 'nx_pread(').replace('pwrite(', 'nx_pwrite(')
prefix = r'''
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
static pthread_mutex_t positioned_io_mutex = PTHREAD_MUTEX_INITIALIZER;
extern ssize_t wine_nx_sd_read_open_file(int fd, void *buf, size_t size, long long offset) __attribute__((weak));
static int fail_after;  /* the device fails once it has given this many bytes */
static ssize_t device_read(int fd, void *buf, size_t size)
{
    ssize_t ret;

    if (!fail_after) return read(fd, buf, size);
    if (fail_after < 0) { errno = EIO; return -1; }
    if (size > (size_t)fail_after) size = fail_after;
    if ((ret = read(fd, buf, size)) > 0 && !(fail_after -= ret)) fail_after = -1;
    return ret;
}
#define read device_read
'''
card = r'''
/* The card has the file with descriptor card_fd. */
static int card_fd = -1, card_calls;
ssize_t wine_nx_sd_read_open_file(int fd, void *buf, size_t size, long long offset)
{
    if (fd != card_fd) return -2;
    card_calls++;
    assert(!pthread_mutex_trylock(&positioned_io_mutex));
    pthread_mutex_unlock(&positioned_io_mutex);
    if (offset == 1000) { errno = EIO; return -1; }
    memset(buf, 'c', size);
    return size;
}
'''
test = r'''
#undef read
int main(void) {
    char name[] = "/tmp/wine-nx-position-XXXXXX", data[128] = "LANG\xab\x09\xd1\x2a", buf[32];
    int fd = mkstemp(name);
    assert(fd >= 0 && write(fd, data, sizeof(data)) == sizeof(data));
    assert(lseek(fd, 0, SEEK_SET) == 0);
    assert(nx_pread(fd, buf, 23, 0) == 23); /* Wine device-placeholder probe */
    assert(read(fd, buf, 8) == 8);
    assert(!memcmp(buf, data, 8)); /* OpenTTD must receive LANG + version. */
    assert(lseek(fd, 37, SEEK_SET) == 37);
    assert(nx_pread(fd, buf, 32, 120) == 8);
    assert(lseek(fd, 0, SEEK_CUR) == 37);
    assert(nx_pread(fd, buf, 32, 200) == 0);
    assert(lseek(fd, 0, SEEK_CUR) == 37);
    assert(nx_pread(fd, buf, 0, 0) == 0);
    assert(lseek(fd, 0, SEEK_CUR) == 37);
    assert(nx_pread(fd, buf, 8, -1) == -1 && errno == EINVAL);
    assert(lseek(fd, 0, SEEK_CUR) == 37);
    assert(nx_pwrite(fd, "test", 4, 8) == 4);
    assert(lseek(fd, 0, SEEK_CUR) == 37);
    assert(nx_pread(fd, buf, 4, 8) == 4 && !memcmp(buf, "test", 4));
    int ro = open(name, O_RDONLY);
    assert(ro >= 0 && lseek(ro, 19, SEEK_SET) == 19);
    assert(nx_pwrite(ro, "x", 1, 0) == -1 && errno == EBADF);
    assert(lseek(ro, 0, SEEK_CUR) == 19);
    /* Half of what was asked for and then a failure is no end of the file. */
    fail_after = 10;
    assert(nx_pread(fd, buf, 32, 0) == -1 && errno == EIO);
    fail_after = 0;
    assert(lseek(fd, 0, SEEK_CUR) == 37);
#ifdef CARD
    card_fd = ro;
    assert(nx_pread(ro, buf, 32, 0) == 32 && buf[31] == 'c' && card_calls == 1);
    assert(nx_pread(ro, buf, 32, 1000) == -1 && errno == EIO && card_calls == 2);
    assert(lseek(ro, 0, SEEK_CUR) == 19);
    assert(nx_pread(fd, buf, 8, 0) == 8 && !memcmp(buf, "LANG", 4) && card_calls == 2);
#endif
    close(ro); close(fd); unlink(name);
#ifdef CARD
    puts("PASS: a file on the card is read by its cache");
#else
    puts("PASS: language header after probe, nonzero cursor, EOF, short/zero reads, positioned write, failures");
#endif
}
'''
with tempfile.TemporaryDirectory(prefix='wine-nx-io-') as temp:
    src, exe = Path(temp) / 'test.c', Path(temp) / 'test'
    # Without the card's cache, as the tests of other parts link it, and with it.
    for parts, options in (((prefix, code, test), []), ((prefix, card, code, test), ['-DCARD'])):
        src.write_text(''.join(parts))
        subprocess.run(['cc', '-fsanitize=address,undefined', '-fno-sanitize-recover=undefined', '-pthread',
                        *options, str(src), '-o', str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
