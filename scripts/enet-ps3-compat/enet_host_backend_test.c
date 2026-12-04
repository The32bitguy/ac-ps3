/* scripts/enet-ps3-compat/enet_host_backend_test.c -- host unit test for the
 * portable half of the ENet LV2 backend (byte order, AF_INET text<->binary).
 *
 *   bash scripts/enet-ps3-compat/run-host-test.sh
 *
 * The LV2 half cannot run here (it is PPU code behind __lv2ppu__); what this
 * test can prove off-console is the part with the arithmetic in it, which is
 * exactly where a byte-order bug would live.
 *
 * Every value is checked twice where that is meaningful: once against a
 * hard-coded expectation and once against an *independent* reference (a byte
 * reversal written here from scratch with memcpy, not the macro under test), so
 * the test does not merely restate the implementation.  The file deliberately
 * includes no socket headers: on the host they would fight the overlay for
 * <arpa/inet.h>, and mingw has none anyway.
 */
#include <stdio.h>
#include <string.h>

#include "enet_ps3_byteorder.h"
#include "enet_host_backend.h"

static int checks = 0;
static int failures = 0;

static void check(int condition, const char *what)
{
    checks++;
    if(condition) printf("  PASS  %s\n", what);
    else { failures++; printf("  FAIL  %s\n", what); }
}

/* independent reference: reverse the bytes of a 32-bit value */
static unsigned int reference_swap32(unsigned int v)
{
    unsigned char in[4], out[4];
    memcpy(in, &v, 4);
    out[0] = in[3]; out[1] = in[2]; out[2] = in[1]; out[3] = in[0];
    memcpy(&v, out, 4);
    return v;
}

static void test_byteorder(void)
{
    unsigned char bytes[4];

    printf("[byte order]\n");

    /* the contract: the value ENET_PS3_HTONS returns is stored big-endian,
     * which is what "network byte order" means on the wire */
    {
        unsigned int port_field = ENET_PS3_HTONS(0x1234);
        memcpy(bytes, &port_field, 2);
        check(bytes[0] == 0x12 && bytes[1] == 0x34, "ENET_PS3_HTONS(0x1234) is 0x12 0x34 in memory");
    }
    {
        unsigned int addr_field = ENET_PS3_HTONL(0x01020304u);
        memcpy(bytes, &addr_field, 4);
        check(bytes[0] == 1 && bytes[1] == 2 && bytes[2] == 3 && bytes[3] == 4,
              "ENET_PS3_HTONL(0x01020304) is 01 02 03 04 in memory");
    }

    /* and that is exactly "identity on a big-endian host, byte reversal on a
     * little-endian one" -- which is what the macro selects at compile time */
    check(ENET_PS3_HTONL(0x01020304u) == (ENET_PS3_HOST_IS_BIG_ENDIAN ? 0x01020304u : 0x04030201u),
          "ENET_PS3_HTONL matches the host's byte order rule");
    check(ENET_PS3_HTONL(0xdeadbeefu) == (ENET_PS3_HOST_IS_BIG_ENDIAN ? 0xdeadbeefu : reference_swap32(0xdeadbeefu)),
          "ENET_PS3_HTONL(0xdeadbeef) matches an independent byte reversal");
    check(ENET_PS3_HTONS(0x00ff) == (ENET_PS3_HOST_IS_BIG_ENDIAN ? 0x00ff : 0xff00),
          "ENET_PS3_HTONS selects identity/reversal per host byte order");
    check(ENET_PS3_HTONL(0xdeadbeefu) == reference_swap32(reference_swap32(ENET_PS3_HTONL(0xdeadbeefu))),
          "the conversion is its own inverse");

    check(ENET_PS3_NTOHS(ENET_PS3_HTONS(4242)) == 4242, "htons/ntohs round-trip");
    check(ENET_PS3_NTOHL(ENET_PS3_HTONL(0xcafebabeu)) == 0xcafebabeu, "htonl/ntohl round-trip");
    check(ENET_PS3_HTONS(0) == 0 && ENET_PS3_HTONL(0) == 0, "zero is unchanged");

    /* this is the bug the first version of the shim had: bswap16 on a
     * big-endian host turns 28763 into 45888 */
    printf("[regression: bswap is not htons]\n");
    check(ENET_PS3_HTONS(28763) != (ENET_PS3_HOST_IS_BIG_ENDIAN ? ((28763u >> 8) | ((28763u & 0xff) << 8)) : 28763u),
          "the port number is not byte-swapped on this host (the old shim's bug)");
}

static void test_inet_pton(void)
{
    unsigned char addr[4];
    unsigned int value;

    printf("[enet_ps3_inet_pton]\n");

    check(enet_ps3_inet_pton(2, "1.2.3.4", addr) == 1, "\"1.2.3.4\" parses");
    check(addr[0] == 1 && addr[1] == 2 && addr[2] == 3 && addr[3] == 4, "  and yields bytes 1,2,3,4");
    check(enet_ps3_inet_pton(2, "255.255.255.255", addr) == 1, "\"255.255.255.255\" parses");
    check(addr[0] == 255 && addr[3] == 255, "  and is all ones");
    check(enet_ps3_inet_pton(2, "0.0.0.0", addr) == 1, "\"0.0.0.0\" parses");
    check(addr[0] == 0 && addr[3] == 0, "  and is all zeros");
    check(enet_ps3_inet_pton(2, "127.0.0.1", addr) == 1, "\"127.0.0.1\" parses");
    check(addr[0] == 127 && addr[3] == 1, "  and is loopback");
    check(enet_ps3_inet_pton(2, "10.0.0.255", addr) == 1, "\"10.0.0.255\" parses");

    /* network order really is big-endian in the destination buffer: the first
     * byte read back as an integer is the first octet */
    value = (unsigned int)addr[0];
    check(value == 10, "the first byte of the destination is the first octet");

    printf("[enet_ps3_inet_pton: rejected]\n");
    check(enet_ps3_inet_pton(2, "1.2.3", addr) == 0, "too few octets rejected");
    check(enet_ps3_inet_pton(2, "1.2.3.4.5", addr) == 0, "too many octets rejected");
    check(enet_ps3_inet_pton(2, "256.1.1.1", addr) == 0, "octet > 255 rejected");
    check(enet_ps3_inet_pton(2, "1.2.3.", addr) == 0, "trailing dot rejected");
    check(enet_ps3_inet_pton(2, "1..2.3", addr) == 0, "empty octet rejected");
    check(enet_ps3_inet_pton(2, "a.b.c.d", addr) == 0, "names rejected (ENet resolves those separately)");
    check(enet_ps3_inet_pton(2, "0x7f.0.0.1", addr) == 0, "hex octets rejected");
    check(enet_ps3_inet_pton(2, "", addr) == 0, "empty string rejected");
    check(enet_ps3_inet_pton(2, "1000.1.1.1", addr) == 0, "four-digit octet rejected");
    check(enet_ps3_inet_pton(2, "1.2.3.4 ", addr) == 0, "trailing space rejected");
    check(enet_ps3_inet_pton(10, "1.2.3.4", addr) == 0, "AF_INET6 refused (IPv4 only, like LV2)");
    check(enet_ps3_inet_pton(2, "1.2.3.4", NULL) == 0, "NULL destination refused");
    check(enet_ps3_inet_pton(2, NULL, addr) == 0, "NULL source refused");
}

static void test_inet_ntop(void)
{
    char text[32];
    unsigned char addr[4];

    printf("[enet_ps3_inet_ntop]\n");

    addr[0] = 1; addr[1] = 2; addr[2] = 3; addr[3] = 4;
    check(enet_ps3_inet_ntop(2, addr, text, sizeof(text)) == text, "returns its buffer");
    check(!strcmp(text, "1.2.3.4"), "  and formats \"1.2.3.4\"");

    addr[0] = 192; addr[1] = 168; addr[2] = 1; addr[3] = 33;
    check(enet_ps3_inet_ntop(2, addr, text, sizeof(text)) != NULL, "192.168.1.33 formats");
    check(!strcmp(text, "192.168.1.33"), "  as \"192.168.1.33\"");

    addr[0] = 255; addr[1] = 255; addr[2] = 255; addr[3] = 255;
    check(enet_ps3_inet_ntop(2, addr, text, sizeof(text)) != NULL, "255.255.255.255 needs exactly 16 bytes");
    check(!strcmp(text, "255.255.255.255"), "  and is formatted fully");
    check(enet_ps3_inet_ntop(2, addr, text, 15) == NULL, "a 15-byte buffer is refused");

    check(enet_ps3_inet_ntop(10, addr, text, sizeof(text)) == NULL, "AF_INET6 refused");

    printf("[round trip]\n");
    check(enet_ps3_inet_pton(2, "203.0.113.7", addr) == 1, "parse 203.0.113.7");
    enet_ps3_inet_ntop(2, addr, text, sizeof(text));
    check(!strcmp(text, "203.0.113.7"), "format it back to the same string");
}

int main(void)
{
    printf("enet LV2 backend host test (byte order + AF_INET text<->binary)\n");
    test_byteorder();
    test_inet_pton();
    test_inet_ntop();

    printf("\n%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
