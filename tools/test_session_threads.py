# SPDX-License-Identifier: GPL-3.0-only
"""Run the thread accounting in Session.m with a gated pthread entry."""
from pathlib import Path
import subprocess
import sys
import tempfile

def program(s):
    def part(start, end):
        a = s.index(start)
        return s[a:s.index(end, a)]

    threads = part('enum { THREADS', '// A fault that')
    # The test uses ordinary returns, without Wine fault recovery.
    threads = threads.replace('    pthread_self()->__cleanup_stack = NULL;', '')
    threads += part('int pthread_create(', 'int session_over(').replace(
        'int pthread_create(', 'int start_thread(')
    threads += part('static bool threads_left(', '// The threads that DXMT has')
    # Darwin pthread_t is a pointer. glibc uses an integer for the same sentinel.
    threads = threads.replace('change(pthread_self(), NULL)', 'change(pthread_self(), (pthread_t)0)')
    threads = threads.replace('change(NULL, pthread_self())', 'change((pthread_t)0, pthread_self())')
    return r"""
#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

static pthread_mutex_t gate = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t ready = PTHREAD_COND_INITIALIZER;
static bool running, finish, reject;
static void *(*entry)(void *);
static void *gated(void *arg) {
    pthread_mutex_lock(&gate);
    pthread_mutex_unlock(&gate);
    return entry(arg);
}
static int launch(pthread_t *t, const pthread_attr_t *attr, void *(*func)(void *), void *arg) {
    if (reject) return EAGAIN;
    entry = func;
    return pthread_create(t, attr, gated, arg);
}
#define REAL(name) launch
""" + threads + r"""
static void *worker(void *arg) {
    pthread_mutex_lock(&gate);
    running = true;
    pthread_cond_signal(&ready);
    while (!finish) pthread_cond_wait(&ready, &gate);
    pthread_mutex_unlock(&gate);
    return arg;
}
static void *helper(void *arg) {
    session_helper();
    return arg;
}
int main(void) {
    alarm(5);
    pthread_t thread, other;
    assert(!pthread_key_create(&living, leaving));
    reject = true;
    assert(start_thread(&thread, NULL, worker, NULL) == EAGAIN);
    assert(!threads_left(true, 0));
    reject = false;
    pthread_mutex_lock(&gate);
    assert(!start_thread(&thread, NULL, worker, NULL));
    bool pending = threads_left(true, 0);
    while (!running) pthread_cond_wait(&ready, &gate);
    pthread_mutex_unlock(&gate);
    assert(threads_left(false, 0));
    assert(!start_thread(&other, NULL, helper, NULL));
    assert(!pthread_join(other, NULL));
    bool busy = threads_left(false, 0);
    pthread_mutex_lock(&gate);
    finish = true;
    pthread_cond_signal(&ready);
    pthread_mutex_unlock(&gate);
    assert(!pthread_join(thread, NULL));
    assert(!threads_left(true, 0));
    assert(!pthread_key_delete(living));
    printf("pending=%d worker_after_helper_exit=%d\n", pending, busy);
    return !(pending && busy);
}
"""

if __name__ == '__main__':
    root = Path(__file__).resolve().parents[1]
    source = program((root / 'wine/Session.m').read_text())
    if sys.argv[1:] == ['--emit']:
        print(source)
    else:
        with tempfile.TemporaryDirectory() as folder:
            exe = Path(folder) / 'workers'
            subprocess.run(['cc', '-x', 'c', '-', '-o', exe], input=source, text=True, check=True)
            subprocess.run([exe], check=True, timeout=10)
