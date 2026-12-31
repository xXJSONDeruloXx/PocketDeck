// Brings the controller to Steam's pages, which is part of what Valve's "Steam Helper" does (its CGamepadAPITask): as Steam's own menus, app 769, it asks
// Steam Input which of the menus' actions are pressed and tells the pages what has changed.
#import <Foundation/Foundation.h>
#include <math.h>
#include <pthread.h>
#include <unistd.h>

extern void probe_log(const char *fmt, ...);
extern void *valve_symbol(const char *library, const char *name);  // ValveLoad.m
extern void *valve_function(void *f);
extern void web_host_pad(NSArray *message);                        // WebHost.m

// Places in the tables of Steam's internal interfaces, for client 1797911173
enum { CREATE_PIPE = 0, CONNECT_USER = 3, GET_CONTROLLER = 53, GET_SERIALIZED = 66 };  // IClientEngine
enum { DIGITAL_HANDLE = 8, ANALOG_HANDLE = 9 };                                        // IClientControllerSerialized
enum { INIT = 2, RUN_FRAME = 4, WAIT = 5, HAS_NEW = 6, CONNECTED = 13, DIGITAL = 15, ANALOG = 16, AT_INDEX = 44, APP_OF = 59,
       MENU_SIZE = 79, MENU_READ = 80, MENU_DATA = 81, MENU_PICTURE = 82 };            // IClientController
enum { MENUS = 769, CONTROLLERS = 16, MOUSE_MOVE = 4 };

typedef struct { bool on, active; } Digital;
typedef struct { int mode; float x, y; bool active; } Analog;
static struct { const char *name; int number; uint64_t handle; } digital[] = {
    {"A", 0}, {"B", 1}, {"X", 2}, {"Y", 3}, {"SELECT", 0x23}, {"START", 0x24}, {"LSHOULDER", 0x1e}, {"RSHOULDER", 0x1f}, {"LTRIGGER", 0x1c}, {"RTRIGGER", 0x1d},
    {"LEFTSTICK_CLICK", 0x19}, {"RIGHTSTICK_CLICK", 0x29}, {"LeftStick", 0x2b}, {"RightStick", 0x2a}, {"LeftTrackpad", 0x26}, {"LeftTrackpadClick", 0x25},
    {"RightTrackpad", 0x28}, {"RightTrackpadClick", 0x27}, {"RearLeftUpper", 0x2c}, {"RearLeftLower", 0x20}, {"RearRightUpper", 0x2d}, {"RearRightLower", 0x21},
    {"LEFTSTICK_UP", 0x14}, {"LEFTSTICK_RIGHT", 0x17}, {"LEFTSTICK_DOWN", 0x15}, {"LEFTSTICK_LEFT", 0x16}};
static struct { const char *name; int number; uint64_t handle; } analog[] = {{"Scroll", 0x2f}, {"LEFTPAD_ANALOG", 0x30}, {"RIGHTPAD_ANALOG", 0x31}};
enum { DIGITALS = sizeof digital / sizeof *digital, ANALOGS = sizeof analog / sizeof *analog };

static volatile bool wants_analog;
void menu_pad_analog(bool on) { wants_analog = on; }

typedef struct { void *self, *functions[MENU_PICTURE + 1]; } Object;
static void *of(Object *o, int n) { return o->functions[n] ?: (o->functions[n] = valve_function((*(void ***)o->self)[n])); }
#define CALL(result, object, n, types, ...) ((result (*) types)of(object, n))((object)->self, ##__VA_ARGS__)
static Object engine, all_controllers, all_actions, *const pad = &all_controllers, *const serialized = &all_actions;

static bool find_actions(void) {
    uint64_t all[CONTROLLERS] = {0};
    if (CALL(int, pad, CONNECTED, (void *, uint64_t *), all) <= 0 || CALL(uint32_t, pad, APP_OF, (void *, uint64_t), all[0]) != MENUS) return false;
    for (int i = 0; i < DIGITALS; i++)
        if (!digital[i].handle && !(digital[i].handle = CALL(uint64_t, serialized, DIGITAL_HANDLE, (void *, uint32_t, const char *, bool), MENUS, digital[i].name, true))) return false;
    for (int i = 0; i < ANALOGS; i++)
        if (!analog[i].handle && !(analog[i].handle = CALL(uint64_t, serialized, ANALOG_HANDLE, (void *, uint32_t, const char *, bool), MENUS, analog[i].name, true))) return false;
    probe_log("pad: the menus' actions are there");
    return true;
}
// What Steam sends for its touch menus is not shown, but has to be taken
static void drop_menus(void) {
    static char *room;
    static int size;
    char small[64];
    for (int n, i = 0; i < 64 && (n = CALL(int, pad, MENU_SIZE, (void *))) > 0; i++) {
        if (n > size) { free(room); room = malloc(n); size = n; }
        if (!CALL(int, pad, MENU_READ, (void *, void *, int), room, n)) break;
    }
    for (int i = 0; i < 64 && CALL(bool, pad, MENU_DATA, (void *, void *), small); i++) {}
    for (int i = 0; i < 64 && CALL(bool, pad, MENU_PICTURE, (void *, void *), small); i++) {}
}
static void read_controllers(void) {
    static bool was_on[CONTROLLERS][DIGITALS];
    static float was_at[CONTROLLERS][ANALOGS][2];
    for (int c = 0; c < CONTROLLERS; c++) {
        uint64_t handle = CALL(uint64_t, pad, AT_INDEX, (void *, int), c);
        if (!handle) continue;
        for (int i = 0; i < DIGITALS; i++) {
            bool on = CALL(Digital, pad, DIGITAL, (void *, uint32_t, uint64_t, uint64_t), MENUS, handle, digital[i].handle).on;
            if (on == was_on[c][i]) continue;
            was_on[c][i] = on;
            web_host_pad(@[@(c), @(digital[i].number), @(on)]);
        }
        for (int i = 0; wants_analog && i < ANALOGS; i++) {
            Analog a = CALL(Analog, pad, ANALOG, (void *, uint32_t, uint64_t, uint64_t), MENUS, handle, analog[i].handle);
            float *was = was_at[c][i], x = a.x, y = a.y;
            if (a.mode == MOUSE_MOVE) { x += was[0]; y += was[1]; }
            if ((x == was[0] && y == was[1]) || !isfinite(x) || !isfinite(y)) continue;
            was[0] = x; was[1] = y;
            web_host_pad(@[@(c), @(analog[i].number), @NO, @(x), @(y)]);
        }
    }
}
static void *run(void *unused) {
    pthread_setname_np("Menu controller");
    void *(*make)(const char *, int *) = valve_symbol("steamclient.dylib", "CreateInterface");
    bool (*next_message)(int, void *) = valve_symbol("steamclient.dylib", "Steam_BGetCallback");
    void (*free_message)(int) = valve_symbol("steamclient.dylib", "Steam_FreeLastCallback");
    engine.self = make ? make("CLIENTENGINE_INTERFACE_VERSION005", NULL) : NULL;
    if (!engine.self) { probe_log("pad: Steam's library has no engine"); return NULL; }
    int pipe, user, tries = 0;
    while (!(pipe = CALL(int, &engine, CREATE_PIPE, (void *)))) { if (++tries == 40) probe_log("pad: Steam takes no connection"); usleep(250000); }
    probe_log("pad: connection %d after %d refusals", pipe, tries);
    while (!(user = CALL(int, &engine, CONNECT_USER, (void *, int), pipe))) usleep(250000);
    pad->self = CALL(void *, &engine, GET_CONTROLLER, (void *, int, int), user, pipe);
    serialized->self = CALL(void *, &engine, GET_SERIALIZED, (void *, int, int), user, pipe);
    if (!pad->self || !serialized->self) { probe_log("pad: Steam gives no controllers"); return NULL; }
    bool good = CALL(bool, pad, INIT, (void *, bool, void *, uint32_t, bool), false, serialized->self, MENUS, true);
    probe_log("pad: connected to Steam (pipe %d, user %d, %d)", pipe, user, good);
    bool found = false;
    for (time_t cleaned = 0;;) @autoreleasepool {
        CALL(void, pad, RUN_FRAME, (void *, bool), true);
        drop_menus();
        if (!found) found = find_actions();
        if (found && CALL(bool, pad, HAS_NEW, (void *))) read_controllers();
        if (next_message && free_message && time(NULL) - cleaned > 60) {
            char message[64];
            while (next_message(pipe, message)) free_message(pipe);
            cleaned = time(NULL);
        }
        CALL(bool, pad, WAIT, (void *, bool, bool, uint32_t), true, false, 2000);
    }
}
void menu_pad_start(void) {
    pthread_t t;
    pthread_attr_t a;
    pthread_attr_init(&a); pthread_attr_setstacksize(&a, 4 << 20);
    pthread_create(&t, &a, run, NULL);
}
