#!/usr/bin/env python3
"""Exercise the actual Horizon close handler with host files and a handle fixture,
and the handle table it goes through: the list and hash of
horizon_server_link_handle_locked, horizon_server_unlink_handle_locked and
horizon_server_find_handle_locked. Handles belong to a guest process (Carafe
0147): one number in two processes is two handles, and a guest process that
ends closes what it holds and nothing of the root's. What the card has to do at
a file's last close is done without the lock every wait, event and window call
of the program needs, and a write it refused is told by that close. So is the
look into a folder that is to be deleted (FileDispositionInformation), which
has to be empty. Until the card has closed the file it is on the list of those
an open or a rename the card refuses waits for."""
from pathlib import Path
import re
import subprocess
import tempfile
root = Path(__file__).resolve().parents[2]
source = (root / 'dlls/ntdll/unix/horizon.c').read_text()

def function(name):
    start = source.index(name)
    brace = source.index('{', start)
    depth = 1
    end = brace + 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end]

# create_file's sharing check looks at the files create_file opened, kept on
# their own list, not at every handle of the program; a file counts only while
# it has a handle, as when the check walked the handles. An object leaves the
# list when it is freed.
create_file = function('static int horizon_server_handle_create_file(')
sharing = function('static int horizon_server_file_not_shared(')
assert create_file.index('\n    ask:\n') < create_file.index('horizon_server_file_not_shared( filename, access, request->sharing )') < \
    create_file.index('open( filename, flags, 0666 )')
assert 'horizon_server_shared_files' in sharing and 'horizon_server_handles' not in sharing
assert '!object->handle_count' in sharing
assert create_file.index('object->shared_file_pprev = &horizon_server_shared_files;') > \
    create_file.index('entry->object->file_shared = !is_dir;')
free_object = function('static void horizon_server_free_object(')
assert free_object.index('horizon_server_unlist_file_locked( object );') < free_object.index('free( object );')
assert 'object->shared_file_pprev = NULL;' in function('static void horizon_server_unlist_file_locked(')
assert 'entry->object->handle_count++' in function('static void horizon_server_link_handle_locked(')
assert 'entry->object->handle_count--' in function('static void horizon_server_unlink_handle_locked(')

hash_table = '\n'.join(re.findall(r'^(?:#define HORIZON_SERVER_HANDLE_HASH_SIZE .*|static struct horizon_server_handle_entry \*horizon_server_handle_hash\[.*;)$',
                                  source, re.M))
fixture = r'''
#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "horizon_file_access.h"
#define HORIZON_STATUS_SUCCESS 0
#define HORIZON_STATUS_INVALID_HANDLE 0xc0000008u
#define HORIZON_STATUS_ACCESS_DENIED 0xc0000022u
#define HORIZON_STATUS_OBJECT_TYPE_MISMATCH 0xc0000024u
#define HORIZON_STATUS_DIRECTORY_NOT_EMPTY 0xc0000101u
#define HORIZON_SERVER_OBJECT_FILE 1
#define HORIZON_SERVER_OBJECT_COMPLETION 2
#define HORIZON_SERVER_OBJECT_SOCK 3
#define HORIZON_SERVER_OBJECT_NAMED_PIPE 4
#define HORIZON_SERVER_OBJECT_DEVICE 5
#define HORIZON_SERVER_OBJECT_MAPPING 6
/* Closing a socket ends what waits on it (check_horizon_async_sockets.py); no socket here. */
static struct { void *head; } horizon_asyncs;
static unsigned long long horizon_async_now(void) { return 0; }
static unsigned horizon_async_cancel_for_pid(void *list, unsigned pid, unsigned sock, unsigned long long iosb,
                                             unsigned tid, unsigned long long now, int closing) {
    (void)list; (void)pid; (void)sock; (void)iosb; (void)tid; (void)now; (void)closing; return 0; }
#define horizon_trace(...) ((void)0)
struct horizon_server_object { unsigned refs, type, file_options, file_access, handle_count; char *file_name; int file_is_dir, file_fd, file_moving, file_delete, completion_closed; DIR *dir_stream; void *reg_key; };
struct horizon_server_handle_entry { unsigned handle, owner_pid; struct horizon_server_object *object; struct horizon_server_handle_entry *next, **pprev, *hash_next; };
static struct horizon_server_handle_entry *horizon_server_handles;
static unsigned horizon_server_root_pid = 0x20;
static unsigned current_pid = 0x20;
static unsigned horizon_server_current_pid(void) { return current_pid; }
''' + hash_table + r'''
static pthread_mutex_t horizon_server_objects_mutex = PTHREAD_ERRORCHECK_MUTEX_INITIALIZER_NP;
static pthread_mutex_t horizon_server_files_mutex = PTHREAD_MUTEX_INITIALIZER;
static int horizon_registry;
static void horizon_reg_handle_closed(int *reg, void *key, unsigned handle) { (void)reg; (void)key; (void)handle; }
static void horizon_sync_notify_async_locked(void) {}
static void horizon_sync_notify_object_locked(struct horizon_server_object *o, int satisfy) {
    (void)o; assert(!satisfy);
}
static unsigned horizon_server_errno_status(int e) { return 0xc0000000u | e; }
struct horizon_memfile;
static struct horizon_memfile *horizon_memfile_from_fd(int fd) { (void)fd; return NULL; }
static __thread unsigned card_result;
static unsigned fsdevGetLastResult(void) { return card_result; }
@CLOSING@
static unsigned objects, unlisted;
static void horizon_server_unlist_file_locked(struct horizon_server_object *o) { (void)o; unlisted++; }
static void horizon_server_free_object(struct horizon_server_object *o) {
    /* The card was asked for all it has to do before. */
    assert(o->file_fd == -1 && !o->dir_stream);
    free(o->file_name); free(o); objects--;
}
static int expected_closed_fd = -1, object_fd = -1;
static const char *object_path;
/* Not with the lock, but for what a program that ended left open. */
static int program_ended, card_requests, refuse_close;
static void card_request(void) {
    __atomic_add_fetch(&card_requests, 1, __ATOMIC_SEQ_CST);
    if (program_ended) return;
    assert(!pthread_mutex_lock(&horizon_server_objects_mutex));   /* this thread's own lock is an error */
    pthread_mutex_unlock(&horizon_server_objects_mutex);
}
/* The file a close is asking the card about, before its descriptor is closed and after. */
static void closing(const char *path, int closed) {
    const struct horizon_closing_file *file;
    if (program_ended) return;
    pthread_mutex_lock(&horizon_server_objects_mutex);
    for (file = horizon_server_closing_files; file && (strcmp(file->name, path) || file->closed != closed); file = file->next) ;
    assert(file && (file->deletes || !closed));
    pthread_mutex_unlock(&horizon_server_objects_mutex);
}
/* Threads that want the file meanwhile (others_wait). */
static void (*during_close)(void), (*during_unlink)(void);
/* How often the card finds the file open that is to be deleted. */
static int refuse_unlinks, unlinks;
static int checked_unlink(const char *path) {
    card_request();
    if (!strcmp(path, object_path)) closing(path, 1);
    if (expected_closed_fd != -1) assert(fcntl(expected_closed_fd, F_GETFD) == -1 && errno == EBADF);
    if (during_unlink) during_unlink();
    __atomic_add_fetch(&unlinks, 1, __ATOMIC_SEQ_CST);
    if (__atomic_sub_fetch(&refuse_unlinks, 1, __ATOMIC_SEQ_CST) >= 0) { card_result = 0xe02; errno = EIO; return -1; }
    return unlink(path);
}
static int checked_rmdir(const char *path) { card_request(); closing(path, 1); return rmdir(path); }
static int checked_close(int fd) {
    int ret;
    card_request();
    if (fd == object_fd) { closing(object_path, 0); object_fd = -1; if (during_close) during_close(); }
    ret = close(fd);
    if (refuse_close) { errno = ENOSPC; return -1; }
    return ret;
}
static DIR *checked_opendir(const char *path) { card_request(); return opendir(path); }
static struct dirent *checked_readdir(DIR *dir) { card_request(); return readdir(dir); }
#define unlink checked_unlink
#define rmdir checked_rmdir
#define close checked_close
struct horizon_server_connection { int reply_fd; };
static unsigned written_status;
static int horizon_server_write_status(int fd, unsigned status) { (void)fd; written_status = status; return 0; }
''' + '\n'.join(function('struct ' + name + '\n{') + ';' for name in
                  ('horizon_server_request_header', 'horizon_set_fd_disp_info_request')) + '\n'
helpers = '\n'.join(function(name) for name in (
    'static struct horizon_server_handle_entry **horizon_server_handle_bucket(',
    'static struct horizon_server_handle_entry *horizon_server_find_handle_for_pid_locked(',
    'static struct horizon_server_handle_entry *horizon_server_find_handle_locked(',
    'static void horizon_server_link_handle_locked(',
    'static void horizon_server_unlink_handle_locked(',
    'static int horizon_server_object_has_handles_locked(')) + '\n'
setup = r'''
static void setup(const char *name, unsigned options, int directory, int duplicates)
{
    struct horizon_server_object *o = calloc(1, sizeof(*o));
    objects++;
    object_path = name;
    o->file_fd = open(name, O_RDONLY); expected_closed_fd = object_fd = o->file_fd; o->refs = duplicates; o->type = HORIZON_SERVER_OBJECT_FILE;
    o->file_options = options; o->file_name = strdup(name); o->file_is_dir = directory;
    for (int i = 1; i <= duplicates; i++) {
        struct horizon_server_handle_entry *h = calloc(1, sizeof(*h));
        h->handle = i; h->object = o; horizon_server_link_handle_locked(h);
    }
}

/* Every entry is in the list once, in its bucket once, and the back links agree. */
static unsigned check_table(void)
{
    unsigned count = 0, bucketed = 0, i;
    struct horizon_server_handle_entry *e, **pprev = &horizon_server_handles;

    for (e = horizon_server_handles; e; pprev = &e->next, e = e->next, count++) {
        assert(e->pprev == pprev);
        assert(horizon_server_find_handle_for_pid_locked(e->owner_pid, e->handle) == e);
    }
    for (i = 0; i < HORIZON_SERVER_HANDLE_HASH_SIZE; i++)
        for (e = horizon_server_handle_hash[i]; e; e = e->hash_next, bucketed++)
            assert((struct horizon_server_handle_entry **)&horizon_server_handle_hash[i] ==
                   horizon_server_handle_bucket(e->owner_pid, e->handle));
    assert(count == bucketed);
    return count;
}

/* Handles as the server allocates them (by 4, never reused), added and removed
 * in a random order, as a long session opens and closes them. */
static void stress_table(void)
{
    enum { SLOTS = 20000 };
    static struct horizon_server_handle_entry *live[SLOTS];
    static struct horizon_server_object object;
    unsigned next_handle = 0, rng = 1, live_count = 0, i;

    for (i = 0; i < 40 * SLOTS; i++) {
        unsigned slot;
        rng = rng * 1103515245 + 12345;
        slot = (rng >> 8) % SLOTS;
        if (live[slot]) {
            horizon_server_unlink_handle_locked(live[slot]);
            assert(!horizon_server_find_handle_locked(live[slot]->handle));
            free(live[slot]);
            live[slot] = NULL;
            live_count--;
        } else {
            live[slot] = calloc(1, sizeof(*live[slot]));
            live[slot]->handle = next_handle += 4;
            live[slot]->object = &object;
            horizon_server_link_handle_locked(live[slot]);
            live_count++;
        }
        if (i % 50000 == 0) assert(check_table() == live_count);
        /* The object counts its handles, which the sharing check of create_file reads. */
        assert(object.handle_count == live_count);
    }
    assert(check_table() == live_count);
    for (i = 0; i < SLOTS; i++) if (live[i]) { horizon_server_unlink_handle_locked(live[i]); free(live[i]); }
    assert(!horizon_server_handles && check_table() == 0 && !object.handle_count);
}

'''
tests = r'''
/* A child's handle 4 and the root's handle 4 are two entries; the child's end
 * closes its own and leaves the root's. */
static void per_process_handles(void)
{
    struct horizon_server_object *root_obj = calloc(1, sizeof(*root_obj)), *child_obj = calloc(1, sizeof(*child_obj));
    struct horizon_server_handle_entry *root_h = calloc(1, sizeof(*root_h)), *child_h = calloc(1, sizeof(*child_h));
    struct horizon_server_handle_entry *child_h2 = calloc(1, sizeof(*child_h2));
    int fds[2];

    assert(!pipe(fds));
    objects += 2;
    root_obj->refs = 1; root_obj->file_fd = -1;
    child_obj->refs = 2; child_obj->file_fd = fds[0]; child_obj->type = HORIZON_SERVER_OBJECT_FILE;
    root_h->handle = 4; root_h->object = root_obj; horizon_server_link_handle_locked(root_h);
    assert(root_h->owner_pid == 0x20);
    current_pid = 0x40;
    child_h->handle = 4; child_h->object = child_obj; horizon_server_link_handle_locked(child_h);
    child_h2->handle = 8; child_h2->object = child_obj; horizon_server_link_handle_locked(child_h2);
    assert(child_h->owner_pid == 0x40);
    assert(horizon_server_find_handle_locked(4) == child_h);
    assert(horizon_server_find_handle_for_pid_locked(0x20, 4) == root_h);
    assert(horizon_server_find_handle_for_pid_locked(0, 4) == root_h);
    assert(!horizon_server_find_handle_for_pid_locked(0x20, 8));
    current_pid = 0x20;
    assert(horizon_server_find_handle_locked(4) == root_h);
    assert(check_table() == 3);
    pthread_mutex_lock(&horizon_server_objects_mutex);
    program_ended = 1;
    horizon_server_close_all_handles_for_pid_locked(0x40);
    program_ended = 0;
    pthread_mutex_unlock(&horizon_server_objects_mutex);
    assert(check_table() == 1 && horizon_server_find_handle_locked(4) == root_h);
    assert(objects == 1 && fcntl(fds[0], F_GETFD) == -1);
    close(fds[1]);
    /* The root's own handles are never closed this way. */
    horizon_server_close_all_handles_for_pid_locked(0x20);
    horizon_server_close_all_handles_for_pid_locked(0);
    assert(check_table() == 1);
    assert(!horizon_server_close_object_handle(4) && check_table() == 0 && !objects);
}

/* The card refused bytes the program was told were written: the last close of
 * a handle that writes tells it. One that only reads has nothing to tell, and
 * a file that is deleted has nothing to lose. */
static void refused_writes(const char *path)
{
    setup(path, 0, 0, 2);
    horizon_server_handles->object->file_access = 0x0002;
    refuse_close = 1;
    assert(!horizon_server_close_object_handle(1));   /* not the last */
    assert(horizon_server_close_object_handle(2) == horizon_server_errno_status(ENOSPC));
    setup(path, 0, 0, 1);
    horizon_server_handles->object->file_access = 0x0001;
    assert(!horizon_server_close_object_handle(1));
    /* A mapping kept the file open after its handle. */
    setup(path, 0, 0, 1);
    horizon_server_handles->object->file_access = 0x0003;
    horizon_server_handles->object->type = HORIZON_SERVER_OBJECT_MAPPING;
    horizon_server_handles->object->file_options = 0x1000;   /* no file object's */
    assert(horizon_server_close_object_handle(1) == horizon_server_errno_status(ENOSPC) && access(path, F_OK) == 0);
    setup(path, 0x1000, 0, 1);
    horizon_server_handles->object->file_access = 0x0002;
    assert(!horizon_server_close_object_handle(1) && access(path, F_OK) == -1);
    refuse_close = 0;
    int fd = open(path, O_CREAT | O_RDWR, 0600); assert(fd >= 0); close(fd);
}

/* SetFileInformationByHandle(FileDispositionInfo) of handle 1. */
static unsigned disposition(unsigned flags)
{
    struct horizon_set_fd_disp_info_request request = { .handle = 1, .flags = flags };
    struct horizon_server_connection connection = { -1 };
    unsigned refs = horizon_server_handles->object->refs;

    assert(!horizon_server_handle_set_fd_disp_info(&connection, (const unsigned char *)&request));
    assert(horizon_server_handles->object->refs == refs);
    assert(!pthread_mutex_trylock(&horizon_server_files_mutex));
    pthread_mutex_unlock(&horizon_server_files_mutex);
    return written_status;
}

/* A folder marked for deletion has to be empty, and goes at the last close. */
static void dispositions(void)
{
    char dir[] = "/tmp/wine-nx-delete-dir-XXXXXX", inside[80];
    int fd;

    assert(mkdtemp(dir));
    snprintf(inside, sizeof(inside), "%s/file", dir);
    fd = open(inside, O_CREAT | O_RDWR, 0600); assert(fd >= 0); close(fd);
    setup(dir, 0, 1, 2);
    assert(disposition(1) == HORIZON_STATUS_ACCESS_DENIED);   /* opened without DELETE */
    horizon_server_handles->object->file_access = 0x00010000u;
    card_requests = 0;
    assert(disposition(1) == HORIZON_STATUS_DIRECTORY_NOT_EMPTY && !horizon_server_handles->object->file_delete);
    assert(card_requests >= 2);
    expected_closed_fd = -1;
    assert(!unlink(inside));
    assert(!disposition(1) && horizon_server_handles->object->file_delete);
    assert(!disposition(0) && !horizon_server_handles->object->file_delete);   /* taken back */
    assert(!disposition(1));
    assert(!horizon_server_close_object_handle(1) && !access(dir, F_OK));
    assert(!horizon_server_close_object_handle(2) && access(dir, F_OK) == -1 && !objects);
}

static void make(const char *path)
{
    int fd = open(path, O_CREAT | O_RDWR, 0600);
    assert(fd >= 0 && !(close)(fd));
}

/* Another handle of the file, with a descriptor of its own. */
static void another(unsigned handle, const char *path, unsigned options, unsigned access)
{
    struct horizon_server_object *o = calloc(1, sizeof(*o));
    struct horizon_server_handle_entry *h = calloc(1, sizeof(*h));

    objects++;
    o->file_fd = open(path, O_RDONLY); o->refs = 1; o->type = HORIZON_SERVER_OBJECT_FILE;
    o->file_options = options; o->file_access = access; o->file_name = strdup(path);
    h->handle = handle; h->object = o; horizon_server_link_handle_locked(h);
}

static void *close_handle(void *handle)
{
    /* Refused when the other handle is still there; the one closed last deletes the file. */
    unsigned status = horizon_server_close_object_handle((unsigned)(size_t)handle);
    assert(!status || status == horizon_server_errno_status(EIO));
    return NULL;
}

/* The card deletes no file that is open, and one can be for a moment that
 * nobody tells the end of: a thread asks for its size. */
static void refused_deletions(const char *path)
{
    struct timespec start, end;
    pthread_t threads[2];

    setup(path, 0x1000, 0, 1);
    refuse_unlinks = 4; unlinks = 0;
    assert(!horizon_server_close_object_handle(1) && access(path, F_OK) == -1 && unlinks == 5);
    /* Or for longer, which is not waited for. */
    make(path);
    setup(path, 0x1000, 0, 1);
    refuse_unlinks = 1000; unlinks = 0;
    clock_gettime(CLOCK_MONOTONIC, &start);
    assert(horizon_server_close_object_handle(1) == horizon_server_errno_status(EIO) && !access(path, F_OK) && unlinks == 11);
    clock_gettime(CLOCK_MONOTONIC, &end);
    assert((end.tv_sec - start.tv_sec) * 1000 + (end.tv_nsec - start.tv_nsec) / 1000000 < 500);
    /* Nor is a handle that has the file; one for its attributes alone is in nobody's way. */
    setup(path, 0x1000, 0, 1);
    another(2, path, 0, 0x0001);
    unlinks = 0;
    assert(horizon_server_close_object_handle(1) == horizon_server_errno_status(EIO) && !access(path, F_OK) && unlinks == 1);
    refuse_unlinks = 0;
    assert(!horizon_server_close_object_handle(2));
    setup(path, 0x1000, 0, 1);
    another(2, path, 0, 0x0080);
    refuse_unlinks = 2; unlinks = 0;
    assert(!horizon_server_close_object_handle(1) && access(path, F_OK) == -1 && unlinks == 3);
    assert(!horizon_server_close_object_handle(2) && !objects);
    /* Two that delete the same file wait for each other's close at most. */
    for (int i = 0; i < 50; i++) {
        make(path);
        setup(path, 0x1000, 0, 1);
        another(2, path, 0x1000, 0x00010000u);
        expected_closed_fd = -1;
        refuse_unlinks = 2 + i % 6;
        for (size_t t = 0; t < 2; t++) assert(!pthread_create(&threads[t], NULL, close_handle, (void *)(t + 1)));
        for (size_t t = 0; t < 2; t++) pthread_join(threads[t], NULL);
        assert(access(path, F_OK) == -1 && !objects);
        refuse_unlinks = 0;
    }
    make(path);
}

/* Who was refused the file waits for its close and asks again, while the thread
 * that closed it may still be deleting it. Who has made it anew waits for that:
 * the deletion goes by the file's name. */
static pthread_t asker, maker;
static int asker_back, maker_back;
static void *ask(void *path)
{
    unsigned asked = 0;
    assert(horizon_server_ask_again(path, NULL, 0, NULL, &asked) == 1 && asked == 1);
    __atomic_store_n(&asker_back, 1, __ATOMIC_SEQ_CST);
    return NULL;
}
static void *make_anew(void *path)
{
    pthread_mutex_lock(&horizon_server_objects_mutex);
    horizon_server_await_deletion_locked("/some/other/file");
    horizon_server_await_deletion_locked(path);
    pthread_mutex_unlock(&horizon_server_objects_mutex);
    assert(access(path, F_OK) == -1);
    __atomic_store_n(&maker_back, 1, __ATOMIC_SEQ_CST);
    return NULL;
}
static void others_wait(void)
{
    unsigned waiting = 0;

    assert(!pthread_create(&asker, NULL, ask, (void *)object_path));
    assert(!pthread_create(&maker, NULL, make_anew, (void *)object_path));
    while (waiting != 2) {
        usleep(100);
        pthread_mutex_lock(&horizon_server_objects_mutex);
        waiting = horizon_server_closing_waiters;
        pthread_mutex_unlock(&horizon_server_objects_mutex);
    }
    assert(!asker_back && !maker_back);
}
static void asker_asks(void)
{
    while (!__atomic_load_n(&asker_back, __ATOMIC_SEQ_CST)) usleep(100);
    usleep(1000);
    assert(!__atomic_load_n(&maker_back, __ATOMIC_SEQ_CST));
}
static void waits(const char *path)
{
    setup(path, 0x1000, 0, 1);
    during_close = others_wait;
    during_unlink = asker_asks;
    assert(!horizon_server_close_object_handle(1));
    during_close = during_unlink = NULL;
    pthread_join(asker, NULL);
    pthread_join(maker, NULL);
    assert(maker_back && !objects);
    make(path);
}

int main(void)
{
    char path[] = "/tmp/wine-nx-delete-XXXXXX";
    alarm(60);   /* threads that wait for each other */
    stress_table();
    per_process_handles();
    dispositions();
    int fd = mkstemp(path); assert(fd >= 0); close(fd);
    refused_writes(path);
    refused_deletions(path);
    waits(path);
    setup(path, 0, 0, 1);
    card_requests = unlisted = 0;
    assert(!horizon_server_close_object_handle(1) && access(path, F_OK) == 0);
    assert(card_requests == 1 && unlisted == 1);
    setup(path, 0x1000, 0, 2);
    assert(!horizon_server_close_object_handle(1) && access(path, F_OK) == 0);
    assert(!horizon_server_close_object_handle(2) && access(path, F_OK) == -1 && errno == ENOENT);
    assert(horizon_server_close_object_handle(2) == HORIZON_STATUS_INVALID_HANDLE);
    /* Trying file unlink on a directory must not silently succeed. */
    assert(mkdir(path, 0700) == 0);
    setup(path, 0x1000, 0, 1);
    assert(horizon_server_close_object_handle(1) != 0 && access(path, F_OK) == 0);
    setup(path, 0x1000, 1, 1);
    /* Its listing ends first, too. */
    horizon_server_handles->object->dir_stream = opendir(path);
    assert(!horizon_server_close_object_handle(1) && access(path, F_OK) == -1);
    assert(check_table() == 0 && !objects);
    /* Nothing is being closed any more, and nobody is kept waiting. */
    assert(!horizon_server_closing_files && !horizon_server_closing_waiters);
    puts("Horizon close: handle table under random opens and closes, handles of each guest process, normal close, final duplicate deletion, error propagation, refused writes, deletions the card refuses for a moment, directory deletion and dispositions passed, the card asked without the lock of all objects");
}
'''
with tempfile.TemporaryDirectory(prefix='wine-nx-delete-test-') as tmp:
    c = Path(tmp) / 'test.c'
    exe = Path(tmp) / 'test'
    c.write_text('#define _GNU_SOURCE\n#include <sys/stat.h>\n' +
                 fixture.replace('@CLOSING@', source[source.index('struct horizon_closing_file\n{'):
                                                     source.index('/* What the card has to do for a file or a mapping nothing refers to any more:')]) +
                 helpers + setup +
                 function('static unsigned int horizon_server_end_file(') + '\n' +
                 function('static struct horizon_server_object *horizon_server_close_handle_entry_locked(') + '\n' +
                 function('static void horizon_server_close_all_handles_for_pid_locked(') + '\n' +
                 function('static unsigned int horizon_server_close_object_handle(') + '\n' +
                 function('static struct horizon_server_object *horizon_server_use_file(') + '\n' +
                 function('static void horizon_server_done_with_file(') + '\n' +
                 '#define opendir checked_opendir\n#define readdir checked_readdir\n' +
                 function('static int horizon_server_dir_is_empty(') + '\n' +
                 '#undef opendir\n#undef readdir\n' +
                 function('static int horizon_server_handle_set_fd_disp_info(') + '\n' + tests)
    subprocess.run(['clang', '-pthread', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-fsanitize=address,undefined',
                    '-I' + str(root / 'dlls/ntdll/unix'), str(c), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
