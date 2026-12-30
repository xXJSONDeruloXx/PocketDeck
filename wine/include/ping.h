/* IcmpSendEcho without Wine's network driver, which is not here: iphlpapi asks over a socket itself (changes.py puts this into iphlpapi_main.c).
 * The server gives a program that wants a raw ICMP socket the kind that iOS lets every app have. */
struct ping
{
    struct icmp_apc_ctxt *ctxt;  /* set if the caller does not wait */
    IPAddr src, dst;
    int ttl, tos;                /* -1: as usual */
    ICMP_ECHO_REPLY *reply;
    DWORD reply_size, timeout;
    WORD size;
    struct ping_packet { BYTE type, code; WORD sum, id, seq; BYTE data[1]; } packet;
};

static WORD ping_sum( const BYTE *data, unsigned int size )
{
    DWORD sum = 0;
    unsigned int i;

    for (i = 0; i + 1 < size; i += 2) sum += data[i] | data[i + 1] << 8;
    if (size & 1) sum += data[size - 1];
    sum = (sum & 0xffff) + (sum >> 16);
    return ~(sum + (sum >> 16));
}

/* What an answer says about our question, or -1 if it is about another. */
static int ping_status( const struct ping *ping, const BYTE *data, int size )
{
    static const IP_STATUS unreachable[] = { IP_DEST_NET_UNREACHABLE, IP_DEST_HOST_UNREACHABLE, IP_DEST_PROT_UNREACHABLE, IP_DEST_PORT_UNREACHABLE,
                                             IP_PACKET_TOO_BIG, IP_BAD_ROUTE, IP_DEST_NET_UNREACHABLE };
    const struct ping_packet *answer = (const struct ping_packet *)data, *asked;
    int header;

    if (size < 8) return -1;
    if (!answer->type) return answer->id == ping->packet.id && answer->seq == ping->packet.seq ? IP_SUCCESS : -1;
    if (answer->type != 3 && answer->type != 11) return -1;
    /* the beginning of what we sent follows */
    if (size < 8 + 20 || data[8 + 9] != IPPROTO_ICMP) return -1;
    header = (data[8] & 15) * 4;
    if (size < 8 + header + 8) return -1;
    asked = (const struct ping_packet *)(data + 8 + header);
    if (asked->type != 8 || asked->id != ping->packet.id || asked->seq != ping->packet.seq) return -1;
    if (answer->type == 11) return answer->code == 1 ? IP_TTL_EXPIRED_REASSEM : IP_TTL_EXPIRED_TRANSIT;
    return answer->code < ARRAY_SIZE(unreachable) ? unreachable[answer->code] : IP_DEST_HOST_UNREACHABLE;
}

static void ping_ask( struct ping *ping )
{
    ICMP_ECHO_REPLY *reply = ping->reply;
    struct sockaddr_in addr = { .sin_family = AF_INET };
    LARGE_INTEGER start, now, frequency;
    IP_STATUS status = IP_REQ_TIMED_OUT;
    const DWORD room = 65536;
    BYTE *buffer = NULL;
    SOCKET s = INVALID_SOCKET;
    WSADATA wsa;

    memset( reply, 0, sizeof(*reply) );
    reply->Address = ping->dst;
    if (WSAStartup( MAKEWORD( 2, 2 ), &wsa ))
    {
        reply->Status = IP_GENERAL_FAILURE;
        return;
    }
    addr.sin_addr.s_addr = ping->src;
    if (!(buffer = malloc( room )) || (s = socket( AF_INET, SOCK_RAW, IPPROTO_ICMP )) == INVALID_SOCKET ||
        (ping->src && bind( s, (struct sockaddr *)&addr, sizeof(addr) )))
    {
        WARN( "no socket, error %d\n", WSAGetLastError() );
        status = IP_GENERAL_FAILURE;
        goto done;
    }
    if (ping->ttl >= 0) setsockopt( s, IPPROTO_IP, IP_TTL, (char *)&ping->ttl, sizeof(ping->ttl) );
    if (ping->tos > 0) setsockopt( s, IPPROTO_IP, IP_TOS, (char *)&ping->tos, sizeof(ping->tos) );

    QueryPerformanceFrequency( &frequency );
    QueryPerformanceCounter( &start );
    addr.sin_addr.s_addr = ping->dst;
    if (sendto( s, (char *)&ping->packet, 8 + ping->size, 0, (struct sockaddr *)&addr, sizeof(addr) ) < 0)
    {
        const int error = WSAGetLastError();
        status = error == WSAENETUNREACH ? IP_DEST_NET_UNREACHABLE : error == WSAEHOSTUNREACH ? IP_DEST_HOST_UNREACHABLE :
                 error == WSAEMSGSIZE ? IP_PACKET_TOO_BIG : IP_GENERAL_FAILURE;
        goto done;
    }
    for (;;)
    {
        struct sockaddr_in from;
        int size, header = 0, said, len = sizeof(from);
        DWORD elapsed, left;

        QueryPerformanceCounter( &now );
        elapsed = (now.QuadPart - start.QuadPart) * 1000 / frequency.QuadPart;
        if (elapsed >= ping->timeout) break;
        left = ping->timeout - elapsed;
        setsockopt( s, SOL_SOCKET, SO_RCVTIMEO, (char *)&left, sizeof(left) );
        if ((size = recvfrom( s, (char *)buffer, room, 0, (struct sockaddr *)&from, &len )) < 0)
        {
            if (WSAGetLastError() == WSAETIMEDOUT) break;
            status = IP_GENERAL_FAILURE;
            break;
        }
        QueryPerformanceCounter( &now );
        if (size >= 20 && buffer[0] >> 4 == 4) header = (buffer[0] & 15) * 4;
        if (size < header || (said = ping_status( ping, buffer + header, size - header )) < 0) continue;

        status = said;
        size = status == IP_SUCCESS ? size - header - 8 : 0;
        if (size > ping->reply_size - sizeof(*reply))
        {
            status = IP_BUF_TOO_SMALL;
            break;
        }
        reply->Address = from.sin_addr.s_addr;
        reply->RoundTripTime = (now.QuadPart - start.QuadPart) * 1000 / frequency.QuadPart;
        reply->Reserved = 1;  /* how many answers, for IcmpParseReplies */
        reply->DataSize = size;
        reply->Data = reply + 1;
        if (header)
        {
            reply->Options.Tos = buffer[1];
            reply->Options.Ttl = buffer[8];
        }
        memcpy( reply + 1, buffer + header + 8, size );
        break;
    }
done:
    reply->Status = status;
    if (s != INVALID_SOCKET) closesocket( s );
    free( buffer );
    WSACleanup();
}

static DWORD CALLBACK ping_thread( void *arg )
{
    struct ping *ping = arg;

    ping_ask( ping );
    ping->ctxt->iosb.Status = STATUS_SUCCESS;
    icmp_iocp_callback( 0, 0, (OVERLAPPED *)ping->ctxt );
    free( ping );
    return 0;
}

static NTSTATUS ping( HANDLE event, PIO_APC_ROUTINE apc_routine, void *apc_ctxt, const SOCKADDR_INET *src, const SOCKADDR_INET *dst,
                      const void *request, WORD request_size, const IP_OPTION_INFORMATION *opts, void *reply, DWORD reply_size, DWORD timeout )
{
    static LONG count;
    struct icmp_apc_ctxt *ctxt = NULL;
    struct ping *ping;

    if (dst->si_family != AF_INET) return STATUS_NOT_SUPPORTED;
    if (reply_size < sizeof(ICMP_ECHO_REPLY)) return STATUS_INVALID_PARAMETER;
    if (!(ping = calloc( 1, sizeof(*ping) + request_size ))) return STATUS_NO_MEMORY;
    ping->src = src->Ipv4.sin_addr.s_addr;
    ping->dst = dst->Ipv4.sin_addr.s_addr;
    ping->ttl = opts ? opts->Ttl : -1;
    ping->tos = opts ? opts->Tos : -1;
    ping->reply = reply;
    ping->reply_size = reply_size;
    ping->timeout = timeout;
    ping->size = request_size;
    ping->packet.type = 8;
    ping->packet.id = GetCurrentProcessId() >> 2;
    ping->packet.seq = InterlockedIncrement( &count );
    if (request_size) memcpy( ping->packet.data, request, request_size );
    ping->packet.sum = ping_sum( (const BYTE *)&ping->packet, 8 + request_size );

    if (!event && !apc_routine)
    {
        ping_ask( ping );
        free( ping );
        return STATUS_SUCCESS;
    }
    if (!(ctxt = calloc( 1, sizeof(*ctxt) ))) goto failed;
    ctxt->event = event;
    ctxt->apc_routine = apc_routine;
    ctxt->apc_ctxt = apc_ctxt;
    if (!event && !DuplicateHandle( GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &ctxt->thread, 0, FALSE, DUPLICATE_SAME_ACCESS )) goto failed;
    ping->ctxt = ctxt;
    if (QueueUserWorkItem( ping_thread, ping, WT_EXECUTELONGFUNCTION )) return STATUS_PENDING;
    if (ctxt->thread) CloseHandle( ctxt->thread );
failed:
    free( ctxt );
    free( ping );
    return STATUS_NO_MEMORY;
}
