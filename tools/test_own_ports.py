# SPDX-License-Identifier: GPL-3.0-only
"""test_own_ports.py <file.m>: the connections within the app (app/MacIpc.m) as a program for a Mac, which has its own sockets cut as iOS does when it
suspends an app: clang <file.m> -framework Foundation -o test && ./test"""
import sys
from pathlib import Path

source = (Path(__file__).resolve().parents[1] / "app/MacIpc.m").read_text(encoding="utf-8")


def part(start, end):
    return start + source.split(start, 1)[1].split(end, 1)[0]


Path(sys.argv[1]).write_text(r"""
#import <Foundation/Foundation.h>
#include <arpa/inet.h>
#include <dlfcn.h>
#include <netinet/tcp.h>
#include <sys/param.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/un.h>
#define EX
static void probe_log(const char *fmt, ...) {}
""" + part("static bool port_file(", "pid_t running_game(void);") + part("static const struct sockaddr *shorter(", "// iOS tells apps nothing about sleep") + r"""
#define A (struct sockaddr *)
static struct sockaddr_in at(int port) { return (struct sockaddr_in){.sin_len = 16, .sin_family = AF_INET, .sin_port = htons(port), .sin_addr = {htonl(INADDR_LOOPBACK)}}; }
static int failed;
static void check(bool ok, const char *what) { printf("%s %s\n", ok ? "ok  " : "FAIL", what); failed |= !ok; }
typedef struct {
    int (*bind)(int, const struct sockaddr *, socklen_t), (*connect)(int, const struct sockaddr *, socklen_t), (*accept)(int, struct sockaddr *, socklen_t *),
        (*name)(int, struct sockaddr *, socklen_t *), (*peer)(int, struct sockaddr *, socklen_t *), (*option)(int, int, int, const void *, socklen_t);
} Calls;
static bool one_way(int a, int b) { char c = 0; return write(a, "x", 1) == 1 && read(b, &c, 1) == 1 && c == 'x'; }
static bool talk(int a, int b) { return one_way(a, b) && one_way(b, a); }
static bool join(const Calls *c, int listener, int port, int *near, int *far) {
    struct sockaddr_in to = at(port), from;
    socklen_t n = sizeof from;
    *near = socket(AF_INET, SOCK_STREAM, 0);
    if (c->connect(*near, A &to, sizeof to)) return false;
    fcntl(listener, F_SETFL, 0);
    *far = c->accept(listener, A &from, &n);
    fcntl(listener, F_SETFL, O_NONBLOCK);
    int own = port_of(*near, c->name);
    return *far >= 0 && n == sizeof from && from.sin_family == AF_INET && from.sin_addr.s_addr == htonl(INADDR_LOOPBACK) && own && ntohs(from.sin_port) == own
        && port_of(*far, c->peer) == own && port_of(*near, c->peer) == port && port_of(*far, c->name) == port;
}
static void run(const Calls *c, bool survives) {
    int listener = socket(AF_INET, SOCK_STREAM, 0), second = socket(AF_INET, SOCK_STREAM, 0), one = 1, near, far, near2, far2;
    char b;
    struct sockaddr_in any = at(0);
    fcntl(listener, F_SETFL, O_NONBLOCK);
    check(!c->bind(listener, A &any, sizeof any) && !listen(listener, 8), "listens");
    int port = port_of(listener, c->name);
    check(port > 0 && fcntl(listener, F_GETFL) & O_NONBLOCK, "has a port and does not wait");
    check(accept(listener, NULL, NULL) < 0 && errno == EWOULDBLOCK, "nobody is there yet");
    check(join(c, listener, port, &near, &far) && talk(near, far), "both ends know each other and talk");
    check(!c->option(near, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one) && !c->option(far, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one), "TCP's options are taken");
    check(!survives || (only_we_use(port) && !only_we_use(1)), "what lsof answers");
    struct sockaddr_in same = at(port);
    check(c->bind(second, A &same, sizeof same) && errno == EADDRINUSE, "a port in use is refused");
    for (int extra; (extra = accept(listener, NULL, NULL)) >= 0;) close(extra);
    check(!syscall(SYS_pid_shutdown_sockets, getpid(), 2), "sockets are cut as in a suspended app");
    check(talk(near, far) == survives, survives ? "the connection is still there" : "(the connection is gone)");
    if (!survives) {
        near2 = socket(AF_INET, SOCK_STREAM, 0);
        check(c->connect(near2, A &same, sizeof same), "(no new one can be made)");
        return;
    }
    check(join(c, listener, port, &near2, &far2) && talk(near2, far2), "a new one can be made");
    close(near);
    check(read(far, &b, 1) == 0, "the other end sees when one closes");
    int outside = socket(AF_INET, SOCK_STREAM, 0), to = socket(AF_INET, SOCK_STREAM, 0), late = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in o = at(0);
    bind(outside, A &o, sizeof o); listen(outside, 8);
    o = at(port_of(outside, getsockname));
    check(!c->connect(to, A &o, sizeof o) && port_of(to, c->peer) == ntohs(o.sin_port), "an internet socket is reached as before");
    int gone = socket(AF_INET, SOCK_STREAM, 0), udp = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in from = {0}; socklen_t size = sizeof from;
    c->connect(gone, A &same, sizeof same); close(gone);
    int late_one = c->accept(listener, A &from, &size);
    check(late_one >= 0 && size == sizeof from && from.sin_family == AF_INET && from.sin_addr.s_addr == htonl(INADDR_LOOPBACK), "one that left before it was let in");
    check(!c->bind(udp, A &same, sizeof same), "UDP has ports of its own");
    close(listener); close(second);
    second = socket(AF_INET, SOCK_STREAM, 0);
    check(c->connect(late, A &same, sizeof same) && errno == ECONNREFUSED, "refused when nobody listens any more");
    if (errno != ECONNREFUSED) printf("%s\n", strerror(errno));
    check(!c->bind(second, A &same, sizeof same) && !listen(second, 8) && join(c, second, port, &near, &far) && talk(near, far), "the port can be used again");
}
int main(void) {
    signal(SIGPIPE, SIG_IGN);
    setvbuf(stdout, NULL, _IONBF, 0);
    puts("The system's own:");
    run(&(Calls){bind, connect, accept, getsockname, getpeername, setsockopt}, false);
    puts("Within the app:");
    run(&(Calls){Zind, Zonnect, Zccept, Zetsockname, Zetpeername, Zetsockopt}, true);
    return failed;
}
""", encoding="utf-8")
