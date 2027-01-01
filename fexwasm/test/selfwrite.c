/* selfwrite.c: a function that writes next to itself, in a page of its own, as the unpackers of protected programs do; and one that changes its own code.
   Ends with 0 when every call gave the right number, 1 or 2 for the half that did not. */
#include <windows.h>
#include <string.h>
int main(void) {
    unsigned char *page = VirtualAlloc(NULL, 65536, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE), *at = page;
    DWORD counter = (DWORD)(page + 0x800), k;
    int first = 0, second = 0;
    if (!page) return 9;
    *at++ = 0xff; *at++ = 0x05; memcpy(at, &counter, 4); at += 4;      /* inc dword [counter] */
    *at++ = 0xa1; memcpy(at, &counter, 4); at += 4; *at++ = 0xc3;      /* mov eax, [counter]; ret */
    for (k = 1; k <= 300000; k++) first += ((DWORD (*)(void))page)() != k;
    at = page + 0x4000; at[0] = 0xb8; at[5] = 0xc3;                    /* mov eax, k; ret, with k written before each call */
    for (k = 0; k < 20000; k++) { memcpy(at + 1, &k, 4); second += ((DWORD (*)(void))at)() != k; }
    return (first ? 1 : 0) + (second ? 2 : 0);
}
