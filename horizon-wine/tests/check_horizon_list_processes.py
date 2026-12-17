#!/usr/bin/env python3
"""The Horizon server's list_processes (horizon.c), which NtQuerySystemInformation's
process list and CreateToolhelp32Snapshot read: MinHook suspends every other
thread of the process from such a snapshot before it writes a hook, and refused
every hook while the request was not served. Built from horizon.c's own handler
on the host: the root with its name from the PEB and its live threads, a guest
child, ended and system threads left out, the layout Wine's ntdll reads, and a
buffer too small answered with the sizes."""
from pathlib import Path
import os
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
source = (root / 'dlls/ntdll/unix/horizon.c').read_text()


def block(text, signature):
    start = text.index(signature)
    brace = text.index('{', start)
    depth, end = 1, brace + 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[start:end]


assert '#define HORIZON_REQ_LIST_PROCESSES 76\n' in source
assert 'case HORIZON_REQ_LIST_PROCESSES:\n            status = horizon_server_handle_list_processes( connection, message );' in source
# The request's number is Wine's.
protocol = (root / 'include/wine/server_protocol.h').read_text()
requests = re.findall(r'REQ_[a-z_0-9]+', protocol[protocol.index('enum request\n'):protocol.index('REQ_NB_REQUESTS')])
assert requests.index('REQ_list_processes') == 76

definitions = '\n'.join(re.findall(r'^#define HORIZON_STATUS_\w* .*', source, re.M))
structures = '\n'.join(block(source, 'struct ' + name + '\n') + ';' for name in (
    'horizon_server_request_header', 'horizon_server_reply_header', 'horizon_list_processes_reply',
    'horizon_process_info_wire', 'horizon_thread_info_wire'))
handler = (block(source, 'static unsigned int horizon_root_image_name(') + '\n' +
           block(source, 'static int horizon_server_handle_list_processes('))

program = r'''
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "windef.h"
#include "winternl.h"
#include "wine/server.h"
#include "horizon_threads.h"
''' + definitions + '\n' + structures + r'''
struct horizon_server_object {
    struct horizon_server_object *thread_next;
    struct horizon_thread_state thread;
    struct { unsigned pid, ppid; int exiting, terminated; struct horizon_server_object *next; } process;
};
struct horizon_server_connection { int reply_fd; };
static pthread_mutex_t horizon_server_objects_mutex = PTHREAD_MUTEX_INITIALIZER;
static struct horizon_server_object *horizon_server_threads, *horizon_server_processes;
static unsigned horizon_server_root_pid = 0x20;
static unsigned long long horizon_process_peb;
static long long horizon_process_start_time = 1234;
static unsigned char sent[4096];
static size_t sent_size, sent_data;

static int horizon_server_write_reply(int fd, const void *reply, size_t size, const void *data, size_t data_size) {
    (void)fd;
    memset(sent, 0, sizeof(sent));
    memcpy(sent, reply, size);
    if (data_size) memcpy(sent + 64, data, data_size);
    sent_size = size;
    sent_data = data_size;
    return 0;
}
''' + handler + r'''
static struct horizon_server_object threads[5], child;

static void add_thread(struct horizon_server_object *t, unsigned tid, unsigned pid, int is_system, int terminated) {
    memset(t, 0, sizeof(*t));
    t->thread.tid = tid;
    t->thread.pid = pid;
    t->thread.is_system = is_system;
    t->thread.terminated = terminated;
    t->thread.teb = 0x7ffd0000ull + tid;
    t->thread.entry = 0x401000ull + tid;
    t->thread.base_priority = 8;
    t->thread.creation_time = 100 + tid;
    t->thread_next = horizon_server_threads;
    horizon_server_threads = t;
}

static struct list_processes_reply call(unsigned max, const unsigned char **data) {
    struct horizon_server_request_header request = { 76, 0, max };
    struct horizon_server_connection connection = { -1 };
    struct list_processes_reply reply;

    assert(!horizon_server_handle_list_processes(&connection, (const unsigned char *)&request));
    assert(sent_size == sizeof(struct horizon_list_processes_reply));
    memcpy(&reply, sent, sizeof(reply));
    *data = sent + 64;
    return reply;
}

int main(void) {
    /* The wire's structures are Wine's. */
    assert(sizeof(struct horizon_process_info_wire) == sizeof(struct process_info));
    assert(sizeof(struct horizon_thread_info_wire) == sizeof(struct thread_info));
    assert(offsetof(struct horizon_list_processes_reply, total_name_len) == offsetof(struct list_processes_reply, total_name_len));

    static const WCHAR image[] = L"\\??\\Z:\\Roms\\Windows\\Prey\\CoDSP.exe";
    RTL_USER_PROCESS_PARAMETERS params = {0};
    PEB peb = {0};
    params.ImagePathName.Buffer = (WCHAR *)image;
    params.ImagePathName.Length = sizeof(image) - sizeof(WCHAR);
    peb.ProcessParameters = &params;
    assert(offsetof(PEB, ProcessParameters) == 0x20);
    assert(offsetof(RTL_USER_PROCESS_PARAMETERS, ImagePathName) == 0x60);
    horizon_process_peb = (uintptr_t)&peb;

    add_thread(&threads[0], 0x24, 0x20, 0, 0);
    add_thread(&threads[1], 0x28, 0x20, 0, 0);
    add_thread(&threads[2], 0x2c, 0x20, 1, 0);  /* the server's own */
    add_thread(&threads[3], 0x30, 0x20, 0, 1);  /* ended */
    add_thread(&threads[4], 0x44, 0x40, 0, 0);  /* the child's */
    child.process.pid = 0x40;
    child.process.ppid = 0x20;
    horizon_server_processes = &child;

    const unsigned char *data;
    struct list_processes_reply reply = call(4096, &data);
    assert(!reply.__header.error);
    assert(reply.process_count == 2 && reply.total_thread_count == 3);
    assert(reply.total_name_len == sizeof(image) - sizeof(WCHAR));
    assert(reply.__header.reply_size == reply.info_size && sent_data == reply.info_size);

    /* Walked as get_system_process_info walks it. */
    unsigned pos = 0, total = 0;
    for (int i = 0; i < reply.process_count; i++) {
        const struct process_info *process;
        pos = (pos + 7) & ~7u;
        process = (const struct process_info *)(data + pos);
        pos += sizeof(*process);
        if (!i) {
            assert(process->pid == 0x20 && process->parent_pid == 0 && process->thread_count == 2);
            assert(process->name_len == sizeof(image) - sizeof(WCHAR));
            assert(!memcmp(data + pos, image, process->name_len));
            assert(process->start_time == 1234);
        } else {
            assert(process->pid == 0x40 && process->parent_pid == 0x20 && process->thread_count == 1);
            assert(process->name_len == 0);
        }
        pos += process->name_len;
        pos = (pos + 7) & ~7u;
        for (int j = 0; j < process->thread_count; j++) {
            const struct thread_info *thread = (const struct thread_info *)(data + pos);
            assert(thread->tid != 0x2c && thread->tid != 0x30);
            assert(thread->teb == 0x7ffd0000ull + thread->tid && thread->entry_point == 0x401000ull + thread->tid);
            assert(thread->start_time == 100 + thread->tid && thread->base_priority == 8);
            pos += sizeof(*thread);
            total++;
        }
    }
    assert(total == 3 && pos == reply.info_size);

    /* A buffer too small: the sizes, no data. */
    unsigned needed = reply.info_size;
    reply = call(needed - 1, &data);
    assert(reply.__header.error == (unsigned)STATUS_INFO_LENGTH_MISMATCH && sent_data == 0);
    assert(reply.info_size == needed && reply.process_count == 2 && reply.total_thread_count == 3);

    /* A child that is going away, and no PEB yet: the root alone, unnamed. */
    child.process.exiting = 1;
    horizon_process_peb = 0;
    reply = call(4096, &data);
    assert(!reply.__header.error && reply.process_count == 1 && reply.total_thread_count == 2 && !reply.total_name_len);
    puts("Horizon list_processes: the root and its children with their live threads, Wine's layout and sizes");
    return 0;
}
'''

with tempfile.TemporaryDirectory() as directory:
    build = Path(directory)
    path = build / 'list_processes.c'
    path.write_text(program)
    subprocess.run([os.environ.get('WINE_NX_HOST_CC', '/usr/bin/clang'), '-std=gnu11',
                    '-fms-extensions', '-fshort-wchar', '-Wall', '-Wextra', '-Werror',
                    '-Wno-missing-field-initializers', '-fsanitize=address,undefined', '-pthread',
                    '-D__WINESRC__', '-D_WIN64', '-I' + str(root / 'include'), '-I' + str(root / 'dlls/ntdll/unix'),
                    str(path), '-o', str(build / 'list_processes')], check=True)
    subprocess.run([str(build / 'list_processes')], check=True)
