/* swap.c: large blocks of memory, which are in the swap files (wine/changes.py): what is written stays, given-back pages are zeros, neighbours are left alone.
   Writes its results to C:/swapcheck.txt and ends with 0 when all was right. */
#include <windows.h>
#include <stdio.h>
typedef unsigned long long u64;
enum { MB = 1 << 20, PAGE = 4096 };
static u64 mark(u64 at, u64 salt) { return (at * 0x9E3779B97F4A7C15ull) ^ salt; }
static int wrong, checks; static FILE *out;
static void fill(char *p, u64 from, u64 to, u64 salt) { for (u64 i = from; i < to; i += 512) *(u64 *)(p + i) = mark(i, salt); }
static void same(const char *what, char *p, u64 from, u64 to, u64 salt, int zero) {
    u64 bad = 0, first = 0; for (u64 i = from; i < to; i += 512) { u64 want = zero ? 0 : mark(i, salt); if (*(u64 *)(p + i) != want && !bad++) first = i; }
    checks++; if (bad) { wrong++; fprintf(out, "WRONG %s: %u places, first at %u KB", what, (unsigned)bad, (unsigned)(first >> 10)); fputc(10, out); }
}
int main(void) {
    out = fopen("C:/swapcheck.txt", "w"); if (!out) return 3;
    static const int sizes[] = {1, 3, 63, 64, 65, 130, 300, 700}; char *kept[8]; DWORD t = GetTickCount();
    for (int i = 0; i < 8; i++) { kept[i] = VirtualAlloc(0, (u64)sizes[i] * MB, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE); if (!kept[i]) { fprintf(out, "no %d MB, error %lu", sizes[i], GetLastError()); fputc(10, out); wrong++; continue; } same("fresh", kept[i], 0, (u64)sizes[i] * MB, 0, 1); fill(kept[i], 0, (u64)sizes[i] * MB, i + 1); }
    for (int i = 0; i < 8; i++) if (kept[i]) same("kept", kept[i], 0, (u64)sizes[i] * MB, i + 1, 0);
    /* give back a part over the border of two files, and take it again */
    for (int i = 5; i < 8; i++) if (kept[i]) {
        u64 a = 40ull * MB + 12 * PAGE, b = 90ull * MB + 4 * PAGE, all = (u64)sizes[i] * MB;
        VirtualFree(kept[i] + a, b - a, MEM_DECOMMIT); VirtualAlloc(kept[i] + a, b - a, MEM_COMMIT, PAGE_READWRITE);
        same("given back", kept[i], a, b, 0, 1); same("before it", kept[i], 0, a, i + 1, 0); same("behind it", kept[i], b, all, i + 1, 0);
        DWORD old; VirtualProtect(kept[i] + a, b - a, PAGE_READONLY, &old); VirtualProtect(kept[i] + a, b - a, PAGE_READWRITE, &old); fill(kept[i], a, b, i + 1); same("again", kept[i], 0, all, i + 1, 0);
    }
    /* a large reservation, taken in small steps */
    char *big = VirtualAlloc(0, 1500ull * MB, MEM_RESERVE, PAGE_READWRITE);
    if (big) { for (u64 at = 0; at < 1500ull * MB; at += 5 * MB) { VirtualAlloc(big + at, 64 * 1024, MEM_COMMIT, PAGE_READWRITE); fill(big, at, at + 64 * 1024, 77); } for (u64 at = 0; at < 1500ull * MB; at += 5 * MB) same("steps", big, at, at + 64 * 1024, 77, 0); }
    /* freed and taken again, with others in between */
    for (int round = 0; round < 12; round++) { int i = round % 8, j = (round * 5 + 3) % 8; if (!kept[i]) continue; VirtualFree(kept[i], 0, MEM_RELEASE); u64 n = (u64)sizes[i] * MB; kept[i] = VirtualAlloc(0, n, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE); if (!kept[i]) { wrong++; continue; } same("fresh again", kept[i], 0, n, 0, 1); fill(kept[i], 0, n, i + 1); if (kept[j]) same("others", kept[j], 0, (u64)sizes[j] * MB, j + 1, 0); }
    fprintf(out, "done: %d checks, %d wrong, %lu ms", checks, wrong, GetTickCount() - t); fputc(10, out); fclose(out); return wrong != 0;
}
