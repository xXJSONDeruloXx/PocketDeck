// Second test: Valve's client. Opens its interface, makes a session of a server without an account and waits for Steam to answer. No user's account is used.
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <time.h>
#include <unistd.h>
extern "C" uint64_t valve_call5(uint64_t at, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) __asm("_valve_call");
uint64_t valve_symbol(const char *library, const char *name);

static double now() { timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }
static uint64_t method(uint64_t object, unsigned n, uint64_t a = 0, uint64_t b = 0, uint64_t c = 0, uint64_t d = 0) {
    return valve_call5((*reinterpret_cast<uint64_t **>(object))[n], object, a, b, c, d);
}

int test(int argc, char **argv) {
    const double began = now();
    const uint64_t factory = valve_symbol("steamclient.dylib", "_CreateInterface");
    printf("CreateInterface at %llx\n", factory);
    uint64_t client = 0;
    for (const char *name : {"SteamClient023", "SteamClient022", "SteamClient021", "SteamClient020"}) if (!client && (client = valve_call5(factory, uint64_t(name), 0, 0, 0, 0))) printf("%s: %llx, %.0f ms\n", name, client, (now() - began) * 1000);
    fflush(stdout);
    if (!client || argc < 1) return !client;
    int32_t pipe = 0;
    const int user = int(method(client, 3, uint64_t(&pipe), 4)); // CreateLocalUser, a server without an account
    printf("session: user %d, pipe %d, %.0f ms\n", user, pipe, (now() - began) * 1000);
    fflush(stdout);
    if (!user) return 1;
    const uint64_t server = method(client, 6, user, pipe, uint64_t("SteamGameServer015"));
    printf("server: %llx\n", server);
    fflush(stdout);
    if (!server) return 1;
    method(server, 1, uint64_t("droiddeck-test"));
    method(server, 2, uint64_t("test"));
    method(server, 6); // LogOnAnonymous
    const uint64_t get = valve_symbol("steamclient.dylib", "_Steam_BGetCallback"), drop = valve_symbol("steamclient.dylib", "_Steam_FreeLastCallback");
    const double asked = now();
    bool on = false;
    while (now() - asked < atoi(argv[0]) && !on) {
        struct { int32_t user, kind; void *data; int32_t size; } message;
        while (get && valve_call5(get, uint64_t(uint32_t(pipe)), uint64_t(&message), 0, 0, 0) & 255) {
            printf("  message %d, %d bytes, after %.0f ms\n", message.kind, message.size, (now() - asked) * 1000);
            valve_call5(drop, uint64_t(uint32_t(pipe)), 0, 0, 0, 0);
        }
        on = method(server, 8) & 255;
        usleep(20000);
    }
    printf("signed in: %s after %.0f ms\n", on ? "yes" : "no", (now() - asked) * 1000);
    fflush(stdout);
    return !on;
}
