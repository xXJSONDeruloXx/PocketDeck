// What a game sees of the internet: names, connections, HTTPS in Windows' two ways, and what Windows says when it is asked whether there is a connection.
#define COBJMACROS
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <icmpapi.h>
#include <winhttp.h>
// wininet.h does not go together with winhttp.h
WINBASEAPI BOOL WINAPI InternetGetConnectedState(DWORD *flags, DWORD reserved);
WINBASEAPI HINTERNET WINAPI InternetOpenA(const char *agent, DWORD access, const char *proxy, const char *bypass, DWORD flags);
WINBASEAPI HINTERNET WINAPI InternetOpenUrlA(HINTERNET in, const char *url, const char *headers, DWORD length, DWORD flags, DWORD_PTR context);
WINBASEAPI BOOL WINAPI HttpQueryInfoA(HINTERNET request, DWORD what, void *to, DWORD *size, DWORD *index);
#include <netlistmgr.h>
#include <stdarg.h>
#include <stdio.h>

static int bad;

static void say(BOOL ok, const char *what, const char *f, ...) {
    char line[400];
    DWORD n = snprintf(line, 100, "guest: net %s %s, ", what, ok ? "ok" : "FAILED");
    va_list a;
    va_start(a, f);
    n += vsnprintf(line + n, sizeof line - n - 1, f, a);
    va_end(a);
    if (n > sizeof line - 2) n = sizeof line - 2;
    line[n++] = '\n';
    WriteFile(GetStdHandle(STD_ERROR_HANDLE), line, n, &n, NULL);
    bad += !ok;
}

static void adapters(void) {
    static char room[65536];
    IP_ADAPTER_ADDRESSES *a = (void *)room;
    DWORD size = sizeof room;
    ULONG r = GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_INCLUDE_GATEWAYS, NULL, a, &size);
    int up = 0, gateways = 0, dns = 0;
    for (; !r && a; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK || !a->FirstUnicastAddress) continue;
        up++, gateways += !!a->FirstGatewayAddress, dns += !!a->FirstDnsServerAddress;
    }
    say(!r && up && gateways && dns, "adapters", "error %lu, %d up, %d with a gateway, %d with a name server", r, up, gateways, dns);

    IP_ADAPTER_INFO *i = (void *)room;
    size = sizeof room;
    r = GetAdaptersInfo(i, &size);
    int with = 0;
    for (; !r && i; i = i->Next) with += strcmp(i->IpAddressList.IpAddress.String, "0.0.0.0") != 0;
    say(!r && with, "adapters, the old way", "error %lu, %d with an address", r, with);

    DWORD best = 0;
    r = GetBestInterface(inet_addr("1.1.1.1"), &best);
    say(!r, "route", "error %lu, interface %lu", r, best);
}

static void asked(void) {
    DWORD flags = 0;
    BOOL on = InternetGetConnectedState(&flags, 0);
    say(on, "InternetGetConnectedState", "flags %lx, error %lu", flags, on ? 0 : GetLastError());

    INetworkListManager *m = NULL;
    VARIANT_BOOL is = 0;
    NLM_CONNECTIVITY c = 0;
    HRESULT r = CoCreateInstance(&CLSID_NetworkListManager, NULL, CLSCTX_ALL, &IID_INetworkListManager, (void **)&m);
    if (SUCCEEDED(r)) r = m->lpVtbl->IsConnectedToInternet(m, &is);
    if (SUCCEEDED(r)) r = m->lpVtbl->GetConnectivity(m, &c);
    say(SUCCEEDED(r) && is && c & (NLM_CONNECTIVITY_IPV4_INTERNET | NLM_CONNECTIVITY_IPV6_INTERNET), "network list", "result %lx, internet %d, connectivity %x", r, is, c);
}

static void sockets(void) {
    struct addrinfo want = {.ai_socktype = SOCK_STREAM}, *found = NULL, *i;
    int r = getaddrinfo("example.com", "80", &want, &found), four = 0, six = 0;
    for (i = found; i; i = i->ai_next) four += i->ai_family == AF_INET, six += i->ai_family == AF_INET6;
    say(!r && four, "name", "error %d, %d of IPv4 and %d of IPv6", r, four, six);
    struct hostent *old = gethostbyname("example.com");
    say(old != NULL, "name, the old way", "error %d", old ? 0 : WSAGetLastError());

    for (i = found; i && i->ai_family != AF_INET; i = i->ai_next) {}
    if (!i) return;
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    u_long yes = 1;
    ioctlsocket(s, FIONBIO, &yes);
    r = connect(s, i->ai_addr, (int)i->ai_addrlen);
    int first = r ? WSAGetLastError() : 0, e = -1, size = sizeof e;
    fd_set w, x;
    struct timeval t = {8, 0};
    FD_ZERO(&w); FD_ZERO(&x); FD_SET(s, &w); FD_SET(s, &x);
    r = select(0, NULL, &w, &x, &t);
    getsockopt(s, SOL_SOCKET, SO_ERROR, (char *)&e, &size);
    say(r == 1 && FD_ISSET(s, &w) && !e, "connect", "first %d, select %d, error %d", first, r, e);

    static const char ask[] = "GET / HTTP/1.1\r\nHost: example.com\r\nConnection: close\r\n\r\n";
    char answer[64] = "";
    r = send(s, ask, sizeof ask - 1, 0);
    WSAEVENT ev = WSACreateEvent();
    WSAEventSelect(s, ev, FD_READ | FD_CLOSE);
    DWORD wait = WSAWaitForMultipleEvents(1, &ev, FALSE, 8000, FALSE);
    int got = recv(s, answer, 15, 0);
    say(got > 8 && !memcmp(answer, "HTTP/", 5), "send and receive", "sent %d, wait %lu, got %d: %.15s", r, wait, got, answer);
    closesocket(s), freeaddrinfo(found);

    // A question to a name server, in UDP as games' own connections are
    static const char question[] = "\x12\x34\x01\x00\x00\x01\x00\x00\x00\x00\x00\x00\x07" "example\x03" "com\x00\x00\x01\x00\x01";
    struct sockaddr_in to = {.sin_family = AF_INET, .sin_port = htons(53)};
    to.sin_addr.s_addr = inet_addr("1.1.1.1");
    s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    DWORD limit = 5000;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (char *)&limit, sizeof limit);
    char back[512];
    r = sendto(s, question, sizeof question - 1, 0, (struct sockaddr *)&to, sizeof to);
    e = r < 0 ? WSAGetLastError() : 0;
    got = recvfrom(s, back, sizeof back, 0, NULL, NULL);
    say(got > 12 && back[0] == 0x12 && back[1] == 0x34, "UDP", "sent %d, error %d, got %d", r, e, got);
    closesocket(s);

    HANDLE h = IcmpCreateFile();
    char echo[256];
    DWORD n = h != INVALID_HANDLE_VALUE ? IcmpSendEcho(h, inet_addr("1.1.1.1"), "abcd", 4, NULL, echo, sizeof echo, 4000) : 0;
    ICMP_ECHO_REPLY *reply = (ICMP_ECHO_REPLY *)echo;
    say(n == 1 && !reply->Status && reply->DataSize == 4 && !memcmp(reply->Data, "abcd", 4), "ping", "%lu answers, error %lu, %lu ms", n, n ? 0 : GetLastError(),
        n ? reply->RoundTripTime : 0);
    // One that is not waited for, then one that may only go to the next computer on the way
    HANDLE answered = CreateEventA(NULL, FALSE, FALSE, NULL);
    memset(echo, 0, sizeof echo);
    n = IcmpSendEcho2(h, answered, NULL, NULL, inet_addr("1.1.1.1"), "efgh", 4, NULL, echo, sizeof echo, 4000);
    e = GetLastError(), wait = WaitForSingleObject(answered, 6000);
    say(!n && e == ERROR_IO_PENDING && !wait && !reply->Status && !memcmp(echo + sizeof *reply, "efgh", 4), "ping without waiting", "error %d, wait %lu, status %lu", e,
        wait, reply->Status);
    IP_OPTION_INFORMATION one = {.Ttl = 1};
    n = IcmpSendEcho(h, inet_addr("1.1.1.1"), "abcd", 4, &one, echo, sizeof echo, 3000);
    say(reply->Status == IP_TTL_EXPIRED_TRANSIT, "ping of one step", "%lu answers, status %lu", n, reply->Status);
    IcmpCloseHandle(h), CloseHandle(answered);
}

static void https(void) {
    DWORD status = 0, size = sizeof status;
    HINTERNET s = WinHttpOpen(L"test", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, NULL, NULL, 0), c = NULL, r = NULL;
    if (s) WinHttpSetTimeouts(s, 8000, 8000, 8000, 8000), c = WinHttpConnect(s, L"example.com", 443, 0);
    if (c) r = WinHttpOpenRequest(c, L"GET", L"/", NULL, NULL, NULL, WINHTTP_FLAG_SECURE);
    BOOL ok = r && WinHttpSendRequest(r, NULL, 0, NULL, 0, 0, 0) && WinHttpReceiveResponse(r, NULL);
    DWORD e = ok ? 0 : GetLastError();
    if (ok) WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, NULL, &status, &size, NULL);
    say(status == 200, "HTTPS with WinHTTP", "status %lu, error %lu", status, e);

    status = 0, size = sizeof status, e = 0;
    HINTERNET i = InternetOpenA("test", 0, NULL, NULL, 0);
    HINTERNET u = i ? InternetOpenUrlA(i, "https://example.com/", NULL, 0, 0x84000000, 0) : NULL;
    if (!u) e = GetLastError();
    else HttpQueryInfoA(u, 19 | 0x20000000, &status, &size, NULL);
    say(status == 200, "HTTPS with WinINet", "status %lu, error %lu", status, e);
}

int main(void) {
    WSADATA d;
    int r = WSAStartup(MAKEWORD(2, 2), &d);
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (r) say(FALSE, "start", "error %d", r);
    adapters();
    asked();
    sockets();
    https();
    say(!bad, "all", "%d failed", bad);
    fprintf(stderr, "guest: done\n");
    return bad != 0;
}
