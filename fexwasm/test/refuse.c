// A native library without signed code must be refused, and the program must go on. With LIBRARY it is that library.
#include <stdio.h>
#include <windows.h>
#ifdef LIBRARY
__declspec(dllexport) int seven(void) { return 7; }
BOOL WINAPI DllMain(HINSTANCE h, DWORD why, void *x) { return TRUE; }
#else
int main(void) {
    HMODULE h = LoadLibraryA("refuseec.dll");
    const DWORD error = GetLastError();
    int (*seven)(void) = h ? (int (*)(void))(void *)GetProcAddress(h, "seven") : NULL;
    if (h) fprintf(stderr, "guest: refuse loaded, seven is %d%c", seven ? seven() : -1, 10);
    else fprintf(stderr, "guest: refuse not loaded, error %lu%c", error, 10);
    fprintf(stderr, "guest: done%c", 10);
    return 0;
}
#endif
