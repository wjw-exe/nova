/* =====================================================================
 *  NovaOS -- network stack implementation
 *
 *  Driver : Realtek RTL8139 (PCI 10EC:8139), polled mode
 *  Proto  : Ethernet / ARP / IPv4 / ICMP / UDP / TCP / DHCP / DNS / HTTP
 * ===================================================================== */
#include <novaos.h>
#include "net.h"

extern void gui_flush(void);   /* keep the desktop alive while blocking */

static int sscanf_hex(const char *s, int *out);

/* ------------------------------------------------------------ constants */
#define RTL_VENDOR 0x10EC
#define RTL_DEVICE 0x8139

#define RX_RING_BYTES  (32u * 1024u + 16u + 2048u)
#define TX_BUF_BYTES   2048u
#define ETH_HDR_LEN    14u
#define ETH_MTU        1514u

#define ARP_CACHE_MAX  16
#define TCP_RX_CAP     (512u * 1024u)     /* browser page buffer          */

/* RTL8139 registers */
#define REG_MAC0     0x00
#define REG_MAR0     0x08
#define REG_TXSD0    0x10
#define REG_TSAD0    0x20
#define REG_RBSTART  0x30
#define REG_CMD      0x37
#define REG_CAPR     0x38
#define REG_CBA      0x3A
#define REG_IMR      0x3C
#define REG_ISR      0x3E
#define REG_TCR      0x40
#define REG_RCR      0x44
#define REG_9346CR   0x50
#define REG_CONFIG1  0x52

#define CMD_BUFE     0x01
#define CMD_TE       0x04
#define CMD_RE       0x08
#define CMD_RST      0x10

#define ISR_ROK      0x0001
#define ISR_TOK      0x0004

/* ---------------------------------------------------------------- state */
static uint16_t io_base = 0;
static uint8_t  mac[6];
static uint8_t  mac_bcast[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
static int      card_present = 0;
static int      link_up = 0;

static uint32_t our_ip = 0, our_subnet = 0, our_gw = 0, our_dns = 0;
static int      have_ip = 0;

static uint8_t  rx_ring[RX_RING_BYTES] __attribute__((aligned(16)));
static uint8_t  tx_frame[TX_BUF_BYTES] __attribute__((aligned(16)));
static uint8_t  tx_scratch[TX_BUF_BYTES] __attribute__((aligned(16)));
static uint32_t cur_rx = 0;
static uint32_t cur_tx_desc = 0;

static uint32_t stat_rx = 0, stat_tx = 0, stat_bytes_rx = 0, stat_bytes_tx = 0;

static char ip_str[16], mac_str[18], gw_str[16], dns_str[16];
static char last_error[96];

/* ---------------------------------------------------------- ARP cache */
struct arp_entry {
    uint32_t ip;
    uint8_t  mac[6];
    int      valid;
};
static struct arp_entry arp_cache[ARP_CACHE_MAX];

/* ------------------------------------------------------------- TCP */
enum {
    TCP_CLOSED = 0, TCP_SYN_SENT, TCP_ESTABLISHED,
    TCP_FIN_WAIT, TCP_CLOSING, TCP_CLOSED_WAIT
};

static struct {
    int      state;
    uint32_t rip;
    uint16_t rport, lport;
    uint32_t snd_una, snd_nxt;
    uint32_t rcv_nxt;
    uint32_t iss, irs;
    int      got_synack;
    int      got_fin;
    int      closed_by_peer;
    uint8_t *rx;
    int      rx_len;
    int      rx_cap;
} tcp;

/* --------------------------------------------------------- byte order */
static uint16_t htons_(uint16_t x) { return (uint16_t)(((x & 0xFF) << 8) | ((x >> 8) & 0xFF)); }
static uint32_t htonl_(uint32_t x)
{
    return ((x & 0xFF) << 24) | ((x & 0xFF00) << 8) | ((x >> 8) & 0xFF00) | ((x >> 24) & 0xFF);
}
#define ntohs_(x) htons_(x)
#define ntohl_(x) htonl_(x)

static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)(v & 0xFF); }
static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);  p[3] = (uint8_t)(v);
}
static uint16_t get16(const uint8_t *p) { return (uint16_t)(((uint16_t)p[0] << 8) | p[1]); }
static uint32_t get32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static uint16_t ip_checksum(const void *data, int len)
{
    const uint8_t *p = data;
    uint32_t sum = 0;
    while (len > 1) {
        sum += (uint32_t)(((uint16_t)p[0] << 8) | p[1]);
        p += 2;
        len -= 2;
    }
    if (len) sum += (uint32_t)((uint16_t)p[0] << 8);
    while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
    return (uint16_t)~sum;
}

static uint16_t pseudo_checksum(uint32_t src, uint32_t dst, uint8_t proto,
                                uint16_t len, const void *data)
{
    uint8_t ph[12];
    uint32_t sum = 0;
    const uint8_t *p = data;
    int n = len;

    put32(ph + 0, src);
    put32(ph + 4, dst);
    ph[8] = 0;
    ph[9] = proto;
    put16(ph + 10, len);

    for (int i = 0; i < 12; i += 2) sum += (uint32_t)(((uint16_t)ph[i] << 8) | ph[i + 1]);
    while (n > 1) {
        sum += (uint32_t)(((uint16_t)p[0] << 8) | p[1]);
        p += 2; n -= 2;
    }
    if (n) sum += (uint32_t)((uint16_t)p[0] << 8);
    while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
    return (uint16_t)~sum;
}

static void ip_to_str(uint32_t ip, char *buf)
{
    snprintf(buf, 16, "%u.%u.%u.%u", (ip >> 24) & 0xFF, (ip >> 16) & 0xFF,
             (ip >> 8) & 0xFF, ip & 0xFF);
}

static int parse_ipv4(const char *s, uint32_t *out)
{
    uint32_t v[4] = { 0, 0, 0, 0 };
    int n = 0;
    const char *p = s;
    while (*p && n < 4) {
        if (*p >= '0' && *p <= '9') {
            v[n] = v[n] * 10u + (uint32_t)(*p - '0');
            if (v[n] > 255) return 0;
        } else if (*p == '.') {
            n++;
        } else {
            return 0;
        }
        p++;
    }
    if (n != 3) return 0;
    *out = (v[0] << 24) | (v[1] << 16) | (v[2] << 8) | v[3];
    return 1;
}

/* ------------------------------------------------------------ RTL8139 */
static int rtl_find(void)
{
    uint8_t bus, slot, func;
    if (!pci_find(RTL_VENDOR, RTL_DEVICE, &bus, &slot, &func)) return 0;

    uint32_t bar0 = pci_read(bus, slot, func, 0x10);
    if (bar0 & 0x01) {
        io_base = (uint16_t)(bar0 & 0xFFFC);
    } else {
        uint32_t bar1 = pci_read(bus, slot, func, 0x14);
        io_base = (uint16_t)(bar1 & 0xFFFC);
        if (!io_base) return 0;
    }

    /* enable bus mastering + I/O space */
    uint32_t cmd = pci_read(bus, slot, func, 0x04);
    cmd |= 0x0005;
    pci_write(bus, slot, func, 0x04, cmd);
    return 1;
}

static void rtl_reset(void)
{
    outb(io_base + REG_CONFIG1, 0x00);           /* wake up                 */
    outb(io_base + REG_CMD, CMD_RST);
    uint32_t t = 0;
    while ((inb(io_base + REG_CMD) & CMD_RST) && t++ < 1000000) io_wait();
}

static void rtl_init(void)
{
    rtl_reset();

    for (int i = 0; i < 6; i++) mac[i] = inb(io_base + REG_MAC0 + i);

    memset(rx_ring, 0, RX_RING_BYTES);
    cur_rx = 0;

    outl(io_base + REG_RBSTART, (uint32_t)(uintptr_t)rx_ring);

    /* no interrupts: the stack is polled */
    outw(io_base + REG_IMR, 0x0000);
    outw(io_base + REG_ISR, 0xFFFF);

    /* RCR: accept broadcast / multicast / physical match, 32K+16 ring     */
    outl(io_base + REG_RCR, 0x0Fu | (2u << 11u));
    /* TCR: default interframe gap, DMA */
    outl(io_base + REG_TCR, 0x03000700u);

    outb(io_base + REG_CMD, CMD_TE | CMD_RE);
    outl(io_base + REG_9346CR, 0);

    snprintf(mac_str, sizeof(mac_str), "%02x:%02x:%02x:%02x:%02x:%02x",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
}

static int rtl_send(const void *data, int len)
{
    if (len <= 0 || len > (int)TX_BUF_BYTES) return 0;
    memcpy(tx_scratch, data, (size_t)len);
    if (len < 60) memset(tx_scratch + len, 0, (size_t)(60 - len));

    outl(io_base + REG_TSAD0 + cur_tx_desc * 4, (uint32_t)(uintptr_t)tx_scratch);
    outl(io_base + REG_TXSD0 + cur_tx_desc * 4, (uint32_t)(len < 60 ? 60 : len));

    uint32_t t = 0;
    while (t++ < 2000000) {
        if (inl(io_base + REG_TXSD0 + cur_tx_desc * 4) & 0x8000u) break;
        io_wait();
    }
    cur_tx_desc = (cur_tx_desc + 1) & 3;

    stat_tx++;
    stat_bytes_tx += (uint32_t)len;
    return 1;
}

/* returns a pointer into rx_ring, or NULL; caller must not hold across
 * further net_poll() calls */
static const uint8_t *rtl_recv(int *len)
{
    if (inb(io_base + REG_CMD) & CMD_BUFE) return NULL;

    uint32_t off = cur_rx % 0x2000u;    /* 8K window is enough for polling  */
    const uint8_t *hdr = rx_ring + cur_rx;
    uint16_t status = (uint16_t)(hdr[0] | ((uint16_t)hdr[1] << 8));
    uint16_t plen = (uint16_t)(hdr[2] | ((uint16_t)hdr[3] << 8));

    (void)off;
    (void)status;

    if (plen == 0 || plen > 1600) {
        /* resynchronise */
        cur_rx = 0;
        outw(io_base + REG_CAPR, (uint16_t)(cur_rx - 0x10u));
        return NULL;
    }

    const uint8_t *payload = hdr + 4;
    *len = (int)plen;
    return payload;
}

static void rtl_recv_done(int len)
{
    cur_rx = (cur_rx + (uint32_t)len + 4u + 3u) & ~3u;
    if (cur_rx >= 0x2000u) cur_rx -= 0x2000u;
    outw(io_base + REG_CAPR, (uint16_t)(cur_rx - 0x10u));
    outw(io_base + REG_ISR, ISR_ROK | ISR_TOK);
    stat_rx++;
    stat_bytes_rx += (uint32_t)len;
}

/* --------------------------------------------------------- ARP helpers */
static struct arp_entry *arp_lookup(uint32_t ip)
{
    for (int i = 0; i < ARP_CACHE_MAX; i++)
        if (arp_cache[i].valid && arp_cache[i].ip == ip) return &arp_cache[i];
    return NULL;
}

static void arp_learn(uint32_t ip, const uint8_t *hw)
{
    struct arp_entry *e = arp_lookup(ip);
    if (!e) {
        for (int i = 0; i < ARP_CACHE_MAX; i++)
            if (!arp_cache[i].valid) { e = &arp_cache[i]; break; }
    }
    if (!e) e = &arp_cache[0];
    e->ip = ip;
    e->valid = 1;
    memcpy(e->mac, hw, 6);
}

static void arp_send_request(uint32_t ip)
{
    uint8_t pkt[42];
    memset(pkt, 0, sizeof(pkt));
    memcpy(pkt + 0, mac_bcast, 6);
    memcpy(pkt + 6, mac, 6);
    put16(pkt + 12, 0x0806);                       /* ARP                  */
    put16(pkt + 14, 0x0001);                       /* Ethernet             */
    put16(pkt + 16, 0x0800);                       /* IPv4                 */
    pkt[18] = 6; pkt[19] = 4;
    put16(pkt + 20, 0x0001);                       /* request              */
    memcpy(pkt + 22, mac, 6);
    put32(pkt + 28, our_ip);
    memset(pkt + 32, 0, 6);
    put32(pkt + 38, ip);
    rtl_send(pkt, (int)sizeof(pkt));
}

static void arp_send_reply(const uint8_t *dst_mac, uint32_t dst_ip)
{
    uint8_t pkt[42];
    memset(pkt, 0, sizeof(pkt));
    memcpy(pkt + 0, dst_mac, 6);
    memcpy(pkt + 6, mac, 6);
    put16(pkt + 12, 0x0806);
    put16(pkt + 14, 0x0001);
    put16(pkt + 16, 0x0800);
    pkt[18] = 6; pkt[19] = 4;
    put16(pkt + 20, 0x0002);                       /* reply                */
    memcpy(pkt + 22, mac, 6);
    put32(pkt + 28, our_ip);
    memcpy(pkt + 32, dst_mac, 6);
    put32(pkt + 38, dst_ip);
    rtl_send(pkt, (int)sizeof(pkt));
}

/* resolve an IP to a MAC, sending up to 6 ARP requests over ~3 s */
static int arp_resolve(uint32_t ip, uint8_t *out_mac)
{
    /* Broadcast needs no ARP at all, and it is the *only* thing we can
     * send before DHCP has given us an address.  Bailing out on
     * !have_ip here meant the DHCP DISCOVER was never transmitted, so
     * the whole handshake could never start. */
    if (ip == 0xFFFFFFFFu) { memcpy(out_mac, mac_bcast, 6); return 1; }
    if (!have_ip) return 0;

    /* same subnet -> direct, otherwise use the gateway */
    uint32_t target = ip;
    if (our_subnet && (ip & our_subnet) != (our_ip & our_subnet)) target = our_gw;

    for (int attempt = 0; attempt < 6; attempt++) {
        struct arp_entry *e = arp_lookup(target);
        if (e) { memcpy(out_mac, e->mac, 6); return 1; }

        arp_send_request(target);
        uint32_t start = (uint32_t)uptime_ms();
        while ((uint32_t)uptime_ms() - start < 500) {
            net_poll();
            e = arp_lookup(target);
            if (e) { memcpy(out_mac, e->mac, 6); return 1; }
            gui_flush();
        }
    }
    snprintf(last_error, sizeof(last_error), "ARP: no answer for %u.%u.%u.%u",
             (target >> 24) & 0xFF, (target >> 16) & 0xFF, (target >> 8) & 0xFF, target & 0xFF);
    return 0;
}

/* --------------------------------------------------------- frame sending */
static int send_ip_frame(uint32_t dst_ip, uint8_t proto, const uint8_t *payload, int len)
{
    uint8_t dst_mac[6];
    int total = (int)ETH_HDR_LEN + 20 + len;
    if (total > (int)TX_BUF_BYTES) return 0;
    if (!arp_resolve(dst_ip, dst_mac)) return 0;

    uint8_t *p = tx_frame;
    memset(p, 0, (size_t)total);
    memcpy(p, dst_mac, 6);
    memcpy(p + 6, mac, 6);
    put16(p + 12, 0x0800);

    uint8_t *ip = p + 14;
    ip[0] = 0x45;
    ip[1] = 0x00;
    put16(ip + 2, (uint16_t)(20 + len));
    static uint16_t ip_id = 0x1234;
    put16(ip + 4, ip_id++);
    put16(ip + 6, 0x4000);                       /* don't fragment         */
    ip[8] = 64;                                  /* TTL                    */
    ip[9] = proto;
    put32(ip + 12, our_ip);
    put32(ip + 16, dst_ip);
    put16(ip + 10, 0);
    put16(ip + 10, ip_checksum(ip, 20));

    if (len) memcpy(ip + 20, payload, (size_t)len);
    return rtl_send(p, total);
}

/* --------------------------------------------------------- UDP / DHCP */
static uint16_t udp_checksum(uint32_t src, uint32_t dst, const uint8_t *udp, int len)
{
    return pseudo_checksum(src, dst, 17, (uint16_t)len, udp);
}

static int udp_send(uint32_t dst_ip, uint16_t sport, uint16_t dport,
                    const uint8_t *payload, int len)
{
    int ulen = 8 + len;
    uint8_t *p = tx_frame;
    uint8_t dst_mac[6];
    int total = (int)ETH_HDR_LEN + 20 + ulen;

    if (total > (int)TX_BUF_BYTES) return 0;
    if (!arp_resolve(dst_ip, dst_mac)) return 0;

    memset(p, 0, (size_t)total);
    memcpy(p, dst_mac, 6);
    memcpy(p + 6, mac, 6);
    put16(p + 12, 0x0800);

    uint8_t *ip = p + 14;
    ip[0] = 0x45; ip[1] = 0x00;
    put16(ip + 2, (uint16_t)(20 + ulen));
    put16(ip + 4, 0x4242);
    put16(ip + 6, 0x4000);
    ip[8] = 64; ip[9] = 17;
    put32(ip + 12, our_ip);
    put32(ip + 16, dst_ip);
    put16(ip + 10, 0);
    put16(ip + 10, ip_checksum(ip, 20));

    uint8_t *u = ip + 20;
    put16(u + 0, sport);
    put16(u + 2, dport);
    put16(u + 4, (uint16_t)ulen);
    put16(u + 6, 0);
    if (len) memcpy(u + 8, payload, (size_t)len);
    put16(u + 6, udp_checksum(our_ip, dst_ip, u, ulen));

    return rtl_send(p, total);
}

/* ---------------------------------------------------------------- DHCP */
static int  dhcp_state = 0;             /* 0 none, 1 sent discover, 2 bound */
static uint32_t dhcp_server = 0;
static uint32_t dhcp_xid = 0;
static uint32_t dhcp_start_ms = 0;

static uint8_t *dhcp_put_option(uint8_t *p, uint8_t code, uint8_t len, const void *val)
{
    *p++ = code;
    *p++ = len;
    if (len) { memcpy(p, val, len); p += len; }
    return p;
}

static void dhcp_build(uint8_t *pkt, uint8_t msg_type, uint32_t requested)
{
    memset(pkt, 0, 300);
    pkt[0] = 1;                     /* boot request                        */
    pkt[1] = 1;                     /* Ethernet                            */
    pkt[2] = 6;                     /* hw addr length                      */
    pkt[3] = 0;                     /* hops                                */
    put32(pkt + 4, dhcp_xid);
    put16(pkt + 8, 0);              /* secs                                */
    put16(pkt + 10, 0x8000);        /* broadcast flag                      */
    memcpy(pkt + 28, mac, 6);

    /* magic cookie */
    pkt[236] = 99; pkt[237] = 130; pkt[238] = 83; pkt[239] = 99;

    uint8_t *o = pkt + 240;
    o = dhcp_put_option(o, 53, 1, &msg_type);
    if (msg_type == 3) {
        /* Go through put32: taking &requested would copy the raw host
         * (little endian) bytes into the packet, so the server saw a
         * byte-reversed address and answered NAK. */
        uint8_t req[4];
        put32(req, requested);
        o = dhcp_put_option(o, 50, 4, req);
        uint8_t sid[4];
        put32(sid, dhcp_server);
        o = dhcp_put_option(o, 54, 4, sid);
    }
    if (msg_type == 1) {
        uint8_t prl[4] = { 1, 3, 6, 15 };
        o = dhcp_put_option(o, 55, 4, prl);
    }
    uint8_t end = 255;
    *o++ = end;
}

static void dhcp_parse_options(const uint8_t *opt, int len)
{
    int i = 0;
    while (i + 1 < len) {
        uint8_t code = opt[i];
        if (code == 0) { i++; continue; }
        if (code == 255) break;
        uint8_t olen = opt[i + 1];
        const uint8_t *val = opt + i + 2;
        if (i + 2 + olen > len) break;

        if (code == 1 && olen == 4) our_subnet = get32(val);
        else if (code == 3 && olen >= 4) our_gw = get32(val);
        else if (code == 6 && olen >= 4) our_dns = get32(val);
        else if (code == 51 && olen == 4) { /* lease time, ignored */ }

        i += 2 + olen;
    }
}

static void dhcp_send(uint8_t type)
{
    uint8_t pkt[300];
    dhcp_build(pkt, type, our_ip);
    udp_send(0xFFFFFFFFu, 68, 67, pkt, 272);
}

static void dhcp_start(void)
{
    dhcp_xid = 0x4E4F5641u ^ (uint32_t)timer_ticks();
    dhcp_state = 1;
    dhcp_start_ms = (uint32_t)uptime_ms();
    our_ip = 0;
    dhcp_send(1);
}

static void dhcp_process(const uint8_t *udp, int len, uint32_t src_ip)
{
    if (len < 240) return;
    if (get32(udp + 4) != dhcp_xid) return;
    if (memcmp(udp + 28, mac, 6) != 0) return;

    uint8_t type = 0;
    const uint8_t *opt = udp + 240;
    int i = 0, optlen = len - 240;
    while (i + 1 < optlen) {
        uint8_t code = opt[i];
        if (code == 0) { i++; continue; }
        if (code == 255) break;
        if (code == 53) { type = opt[i + 2]; break; }
        i += 2 + opt[i + 1];
        if (i > optlen) break;
    }

    if (type == 2 && dhcp_state == 1) {           /* OFFER                 */
        our_ip = get32(udp + 16);
        dhcp_server = src_ip;
        dhcp_parse_options(udp + 240, len - 240);
        dhcp_send(3);
    } else if (type == 5 && dhcp_state == 1) {    /* ACK                   */
        our_ip = get32(udp + 16);
        dhcp_parse_options(udp + 240, len - 240);
        if (!our_gw) our_gw = (our_ip & (our_subnet ? our_subnet : 0xFFFFFF00u)) | 1u;
        if (!our_subnet) our_subnet = 0xFFFFFF00u;
        if (!our_dns) our_dns = our_gw;
        have_ip = 1;
        dhcp_state = 2;
        link_up = 1;
        ip_to_str(our_ip, ip_str);
        ip_to_str(our_gw, gw_str);
        ip_to_str(our_dns, dns_str);
        kprintf("net: DHCP bound %s gw %s dns %s\n", ip_str, gw_str, dns_str);
    }
}

/* ----------------------------------------------------------------- DNS */
static uint16_t dns_port = 0xC000;
static uint16_t dns_xid = 1;
static uint32_t dns_answer_ip = 0;
static int      dns_done = 0;

int dns_resolve(const char *name, uint32_t *out_ip)
{
    if (!card_present) { snprintf(last_error, sizeof(last_error), "no network card"); return 0; }
    if (!have_ip) { snprintf(last_error, sizeof(last_error), "no IP address"); return 0; }

    if (parse_ipv4(name, &dns_answer_ip)) {
        if (out_ip) *out_ip = dns_answer_ip;
        return 1;
    }

    dns_done = 0;
    dns_answer_ip = 0;
    dns_xid++;
    dns_port++;
    if (dns_port > 0xCFFF) dns_port = 0xC000;

    uint8_t pkt[512];
    int n = 0;
    put16(pkt + 0, dns_xid); n += 2;
    put16(pkt + n, 0x0100); n += 2;              /* standard query         */
    put16(pkt + n, 1); n += 2;                   /* QDCOUNT                */
    put16(pkt + n, 0); n += 2;                   /* ANCOUNT                */
    put16(pkt + n, 0); n += 2;                   /* NSCOUNT                */
    put16(pkt + n, 0); n += 2;                   /* ARCOUNT                */

    /* encode the name */
    const char *p = name;
    while (*p && n < 480) {
        const char *dot = strchr(p, '.');
        int lablen = dot ? (int)(dot - p) : (int)strlen(p);
        if (lablen == 0) break;
        if (lablen > 63) lablen = 63;
        pkt[n++] = (uint8_t)lablen;
        memcpy(pkt + n, p, (size_t)lablen);
        n += lablen;
        if (!dot) break;
        p = dot + 1;
    }
    pkt[n++] = 0;
    put16(pkt + n, 1); n += 2;                   /* QTYPE A                */
    put16(pkt + n, 1); n += 2;                   /* QCLASS IN              */

    if (!udp_send(our_dns, dns_port, 53, pkt, n)) return 0;

    uint32_t start = (uint32_t)uptime_ms();
    while (!dns_done && ((uint32_t)uptime_ms() - start) < 6000) {
        net_poll();
        gui_flush();
    }

    if (!dns_done) {
        snprintf(last_error, sizeof(last_error), "DNS timeout for '%s'", name);
        return 0;
    }
    if (out_ip) *out_ip = dns_answer_ip;
    return 1;
}

static void dns_process(const uint8_t *udp, int len)
{
    if (len < 12) return;
    if (get16(udp + 0) != dns_xid) return;

    int qd = (int)get16(udp + 4);
    int an = (int)get16(udp + 6);
    int i = 12;

    /* skip the question section */
    for (int q = 0; q < qd && i < len; q++) {
        while (i < len && udp[i]) {
            if (udp[i] & 0xC0) { i += 2; break; }
            i += udp[i] + 1;
        }
        if (i < len && udp[i] == 0) i++;
        i += 4;
        if (i > len) return;
    }

    for (int a = 0; a < an && i + 10 < len; a++) {
        /* name (possibly compressed) */
        if ((udp[i] & 0xC0) == 0xC0) i += 2;
        else {
            while (i < len && udp[i]) i += udp[i] + 1;
            i++;
        }
        uint16_t type = get16(udp + i);
        uint16_t cls  = get16(udp + i + 2);
        uint32_t ttl  = get32(udp + i + 4);
        uint16_t rdlen = get16(udp + i + 8);
        const uint8_t *rdata = udp + i + 10;
        (void)cls; (void)ttl;

        if (type == 1 && rdlen == 4) {
            dns_answer_ip = get32(rdata);
            dns_done = 1;
            return;
        }
        i += 10 + rdlen;
    }
}

/* ----------------------------------------------------------------- ICMP */
static uint32_t ping_reply_ip = 0;
static int      ping_reply_done = 0;

static void icmp_process(const uint8_t *icmp, int len, uint32_t src_ip)
{
    if (len < 8) return;

    /* ICMP types: 8 = echo request, 0 = echo reply.  These were swapped,
     * so an incoming reply was answered with another reply and
     * ping_reply_done was never set -- every ping timed out, and we
     * never answered anybody else's ping either. */
    if (icmp[0] == 8 && icmp[1] == 0) {           /* echo request -> reply  */
        uint8_t reply[128];
        int n = len > 120 ? 120 : len;
        memcpy(reply, icmp, (size_t)n);
        reply[0] = 0;                             /* echo reply             */
        reply[1] = 0;
        put16(reply + 2, 0);
        put16(reply + 2, ip_checksum(reply, n));
        send_ip_frame(src_ip, 1, reply, n);
    } else if (icmp[0] == 0 && icmp[1] == 0) {    /* echo reply             */
        ping_reply_ip = src_ip;
        ping_reply_done = 1;
    }
}

int net_ping(uint32_t ip, uint32_t *rtt_ms)
{
    if (!have_ip) return 0;
    ping_reply_done = 0;
    uint8_t pkt[64];
    memset(pkt, 0, sizeof(pkt));
    pkt[0] = 8; pkt[1] = 0;
    put16(pkt + 4, 0x1234);
    put16(pkt + 6, 0x0001);
    memcpy(pkt + 8, "novaos", 6);
    put16(pkt + 2, 0);
    put16(pkt + 2, ip_checksum(pkt, sizeof(pkt)));

    uint32_t start = (uint32_t)uptime_ms();
    if (!send_ip_frame(ip, 1, pkt, (int)sizeof(pkt))) return 0;

    while (!ping_reply_done && ((uint32_t)uptime_ms() - start) < 4000) {
        net_poll();
        gui_flush();
    }
    if (!ping_reply_done) return 0;
    if (rtt_ms) *rtt_ms = (uint32_t)uptime_ms() - start;
    return 1;
}

/* ----------------------------------------------------------------- TCP */
#define TCP_FIN 0x01
#define TCP_SYN 0x02
#define TCP_RST 0x04
#define TCP_PSH 0x08
#define TCP_ACK 0x10

static int tcp_transmit(uint8_t flags, const uint8_t *data, int len)
{
    uint8_t dst_mac[6];
    int total = (int)ETH_HDR_LEN + 20 + 20 + len;
    if (total > (int)TX_BUF_BYTES) return 0;
    if (!arp_resolve(tcp.rip, dst_mac)) return 0;

    uint8_t *p = tx_frame;
    memset(p, 0, (size_t)total);
    memcpy(p, dst_mac, 6);
    memcpy(p + 6, mac, 6);
    put16(p + 12, 0x0800);

    uint8_t *ip = p + 14;
    ip[0] = 0x45; ip[1] = 0x00;
    put16(ip + 2, (uint16_t)(20 + 20 + len));
    put16(ip + 4, 0x5555);
    put16(ip + 6, 0x4000);
    ip[8] = 64; ip[9] = 6;
    put32(ip + 12, our_ip);
    put32(ip + 16, tcp.rip);
    put16(ip + 10, 0);
    put16(ip + 10, ip_checksum(ip, 20));

    uint8_t *t = ip + 20;
    put16(t + 0, tcp.lport);
    put16(t + 2, tcp.rport);
    put32(t + 4, tcp.snd_nxt);
    put32(t + 8, (flags & TCP_ACK) ? tcp.rcv_nxt : 0);
    t[12] = (uint8_t)((5 << 4));
    t[13] = flags;
    put16(t + 14, 8192);                        /* window                  */
    put16(t + 16, 0);
    put16(t + 18, 0);
    if (len && data) memcpy(t + 20, data, (size_t)len);

    uint16_t tlen = (uint16_t)(20 + len);
    put16(t + 16, 0);
    put16(t + 16, pseudo_checksum(our_ip, tcp.rip, 6, tlen, t));

    int rc = rtl_send(p, total);
    if (rc) tcp.snd_nxt += (uint32_t)((len ? len : 0) + ((flags & (TCP_SYN | TCP_FIN)) ? 1 : 0));
    return rc;
}

static void tcp_process(const uint8_t *t, int len, uint32_t src_ip)
{
    if (len < 20) return;
    uint16_t sport = get16(t + 0);
    uint16_t dport = get16(t + 2);
    uint32_t seq = get32(t + 4);
    uint32_t ack = get32(t + 8);
    uint8_t dataoff = (uint8_t)((t[12] >> 4) * 4);
    uint8_t flags = t[13];
    uint16_t win = get16(t + 14);
    const uint8_t *payload = t + dataoff;
    int plen = len - dataoff;
    if (plen < 0) plen = 0;
    (void)win;

    if (tcp.state == TCP_CLOSED || dport != tcp.lport || sport != tcp.rport ||
        src_ip != tcp.rip) {
        /* unsolicited segment: reset it */
        return;
    }

    if (flags & TCP_RST) {
        tcp.state = TCP_CLOSED;
        tcp.closed_by_peer = 1;
        return;
    }

    if (flags & TCP_SYN) {
        if (tcp.state == TCP_SYN_SENT) {
            tcp.irs = seq;
            tcp.rcv_nxt = seq + 1;
            if (flags & TCP_ACK) {
                tcp.snd_una = ack;
                tcp.got_synack = 1;
                tcp.state = TCP_ESTABLISHED;
                tcp_transmit(TCP_ACK, NULL, 0);
            }
        }
        return;
    }

    if (tcp.state != TCP_ESTABLISHED && tcp.state != TCP_FIN_WAIT) return;

    if (flags & TCP_ACK) tcp.snd_una = ack;

    if (plen > 0) {
        if (seq == tcp.rcv_nxt) {
            int space = tcp.rx_cap - tcp.rx_len;
            int take = plen > space ? space : plen;
            if (take > 0) {
                memcpy(tcp.rx + tcp.rx_len, payload, (size_t)take);
                tcp.rx_len += take;
            }
            tcp.rcv_nxt += (uint32_t)plen;
            tcp_transmit(TCP_ACK, NULL, 0);
        } else if ((int32_t)(seq - tcp.rcv_nxt) > 0) {
            /* out of order: drop (no reassembly in this tiny stack)        */
            tcp_transmit(TCP_ACK, NULL, 0);
        }
    }

    if (flags & TCP_FIN) {
        tcp.rcv_nxt++;
        tcp.got_fin = 1;
        tcp_transmit(TCP_ACK, NULL, 0);
        if (tcp.state == TCP_ESTABLISHED) tcp.state = TCP_CLOSED_WAIT;
        else tcp.state = TCP_CLOSED;
        tcp.closed_by_peer = 1;
    }
}

/* Ephemeral source port allocator.
 *
 * The port used to come straight from timer_ticks().  Following a
 * redirect opens a new connection within a few milliseconds of closing
 * the previous one, so both connections picked the same source port --
 * SLiRP still held the old four-tuple, dropped the SYN, and the
 * connection timed out.  That is why a 301 never resolved to a page.
 * Advancing a counter guarantees every connection gets a fresh port. */
static uint16_t tcp_next_lport(void)
{
    static uint16_t next = 0;

    if (next == 0)
        next = (uint16_t)(0xC000u + (uint16_t)(timer_ticks() & 0x3FFFu));
    next++;
    if (next < 0xC000u) next = 0xC000u;      /* wrap inside the range */
    return next;
}

static int tcp_connect(uint32_t ip, uint16_t port)
{
    if (!have_ip) { snprintf(last_error, sizeof(last_error), "no IP address"); return 0; }

    memset(&tcp, 0, sizeof(tcp));
    tcp.rip = ip;
    tcp.rport = port;
    tcp.iss = 0x10000000u + (uint32_t)(timer_ticks() * 1024u);
    tcp.rx = kmalloc(TCP_RX_CAP);
    if (!tcp.rx) { snprintf(last_error, sizeof(last_error), "out of memory"); return 0; }
    tcp.rx_cap = (int)TCP_RX_CAP;
    tcp.rx_len = 0;

    for (int attempt = 0; attempt < 4; attempt++) {
        /* A fresh source port for every attempt: reusing the port of a
         * just-closed connection makes SLiRP drop the SYN. */
        tcp.lport = tcp_next_lport();
        tcp.state = TCP_SYN_SENT;
        tcp.got_synack = 0;
        tcp.got_fin = 0;
        tcp.closed_by_peer = 0;
        tcp.rx_len = 0;
        tcp.snd_nxt = tcp.iss;
        tcp.snd_una = tcp.iss;
        tcp_transmit(TCP_SYN, NULL, 0);
        uint32_t start = (uint32_t)uptime_ms();
        while (!tcp.got_synack && ((uint32_t)uptime_ms() - start) < 2500) {
            net_poll();
            gui_flush();
            if (tcp.state == TCP_CLOSED) break;
        }
        if (tcp.state == TCP_ESTABLISHED) return 1;
        if (tcp.state == TCP_CLOSED) break;
    }
    snprintf(last_error, sizeof(last_error), "TCP connect timed out");
    kfree(tcp.rx);
    tcp.rx = NULL;
    tcp.state = TCP_CLOSED;
    return 0;
}

static int tcp_send_all(const uint8_t *data, int len)
{
    const uint8_t *p = data;
    int left = len;
    while (left > 0) {
        int chunk = left > 1400 ? 1400 : left;
        if (!tcp_transmit(TCP_PSH | TCP_ACK, p, chunk)) return 0;
        p += chunk;
        left -= chunk;
    }
    return 1;
}

static void tcp_close(void)
{
    if (tcp.state == TCP_CLOSED) return;
    if (tcp.state == TCP_ESTABLISHED) {
        tcp_transmit(TCP_FIN | TCP_ACK, NULL, 0);
        tcp.state = TCP_FIN_WAIT;
        uint32_t start = (uint32_t)uptime_ms();
        while (tcp.state != TCP_CLOSED && ((uint32_t)uptime_ms() - start) < 1500) {
            net_poll();
            gui_flush();
        }
    }
    tcp.state = TCP_CLOSED;
    if (tcp.rx) { kfree(tcp.rx); tcp.rx = NULL; }
}

/* ---------------------------------------------------------------- HTTP */
static int http_status = 0;

int http_status_code(void) { return http_status; }

/* strip "http://" and split host / port / path */
/* Strip trailing spaces and CR in place -- header values arrive with a
 * dangling CR when the server ends the line with bare LF. */
static void rtrim_copy(char *s)
{
    int n = (int)strlen(s);
    while (n > 0) {
        char c = s[n - 1];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') n--;
        else break;
    }
    s[n] = 0;
}

static int url_split(const char *url, char *host, int hostmax,
                     uint16_t *port, char *path, int pathmax)
{
    const char *p = url;
    if (!strncmp(p, "http://", 7)) p += 7;
    else if (!strncmp(p, "https://", 8)) {
        snprintf(last_error, sizeof(last_error), "https is not supported");
        return 0;
    }

    const char *slash = strchr(p, '/');
    const char *colon = strchr(p, ':');
    int hlen;

    if (colon && (!slash || colon < slash)) {
        hlen = (int)(colon - p);
        *port = (uint16_t)atoi(colon + 1);
        if (!*port) *port = 80;
    } else if (slash) {
        hlen = (int)(slash - p);
        *port = 80;
    } else {
        hlen = (int)strlen(p);
        *port = 80;
    }
    if (hlen <= 0 || hlen >= hostmax) {
        snprintf(last_error, sizeof(last_error), "bad host in URL");
        return 0;
    }
    memcpy(host, p, (size_t)hlen);
    host[hlen] = 0;

    if (slash) snprintf(path, pathmax, "%s", slash);
    else snprintf(path, pathmax, "/");
    if (path[0] == 0) snprintf(path, pathmax, "/");
    return 1;
}

/* One request/response exchange.  When the server answers with a 3xx,
 * the Location header is turned into an absolute URL and stored in
 * 'redirect' (left empty when there is nothing to follow).
 * Keeping this separate lets http_get() loop over redirects without
 * nesting the whole state machine. */
static int http_get_once(const char *url, char *out, int maxlen,
                         char *redirect, int redir_max)
{
    char host[128], path[512];
    uint16_t port = 80;
    uint32_t ip = 0;
    int need_https = 0;
    http_status = 0;

    if (redirect && redir_max > 0) redirect[0] = 0;
    if (!card_present) {
        snprintf(last_error, sizeof(last_error), "no network card detected");
        return -1;
    }
    if (!url_split(url, host, sizeof(host), &port, path, sizeof(path))) return -1;
    if (!dns_resolve(host, &ip)) return -1;
    if (!tcp_connect(ip, port)) return -1;

    char req[768];
    int n = snprintf(req, sizeof(req),
                     "GET %s HTTP/1.1\r\n"
                     "Host: %s\r\n"
                     "User-Agent: NovaBrowser/1.0 (NovaOS)\r\n"
                     "Accept: text/html,text/plain,*/*\r\n"
                     "Connection: close\r\n"
                     "\r\n", path, host);
    if (!tcp_send_all((const uint8_t *)req, n)) {
        tcp_close();
        snprintf(last_error, sizeof(last_error), "send failed");
        return -1;
    }

    /* collect the response */
    uint32_t start = (uint32_t)uptime_ms();
    int body_start = -1;
    int content_length = -1;
    int chunked = 0;

    while (((uint32_t)uptime_ms() - start) < 15000) {
        net_poll();
        gui_flush();

        if (body_start < 0 && tcp.rx_len > 4) {
            /* look for the end of the headers */
            for (int i = 0; i + 3 < tcp.rx_len; i++) {
                if (tcp.rx[i] == '\r' && tcp.rx[i + 1] == '\n' &&
                    tcp.rx[i + 2] == '\r' && tcp.rx[i + 3] == '\n') {
                    body_start = i + 4;
                    break;
                }
            }
            if (body_start >= 0) {
                /* parse the status line and headers */
                if (tcp.rx_len >= 12 && !strncmp((const char *)tcp.rx, "HTTP/", 5)) {
                    http_status = atoi((const char *)tcp.rx + 9);
                }
                /* find content-length and transfer-encoding */
                char hdr[1024];
                int hl = body_start - 4 < (int)sizeof(hdr) - 1 ? body_start - 4 : (int)sizeof(hdr) - 1;
                memcpy(hdr, tcp.rx, (size_t)hl);
                hdr[hl] = 0;
                for (int i = 0; i < hl; i++) if (hdr[i] == '\n') hdr[i] = 0;

                for (int i = 0; i < hl - 15; ) {
                    const char *line = hdr + i;
                    int ll = (int)strlen(line);
                    if (!strncmp(line, "Content-Length:", 15) ||
                        !strncmp(line, "content-length:", 15))
                        content_length = atoi(line + 15);
                    if (!strncmp(line, "Transfer-Encoding:", 18) ||
                        !strncmp(line, "transfer-encoding:", 18)) {
                        if (strstr(line, "chunked")) chunked = 1;
                    }
                    if (redirect && redir_max > 0 &&
                        (!strncmp(line, "Location:", 9) ||
                         !strncmp(line, "location:", 9))) {
                        const char *loc = line + 9;
                        while (*loc == ' ' || *loc == '\t') loc++;
                        rtrim_copy((char *)loc);
                        if (*loc) {
                            if (!strncmp(loc, "http://", 7) ||
                                !strncmp(loc, "HTTP://", 7)) {
                                strncpy(redirect, loc, (size_t)(redir_max - 1));
                            } else if (!strncmp(loc, "https://", 8) ||
                                       !strncmp(loc, "HTTPS://", 8)) {
                                /* Nearly every modern site upgrades plain
                                 * HTTP to TLS.  There is no TLS stack here,
                                 * so report it instead of falling through to
                                 * the relative branch, which used to turn
                                 * the URL into garbage and silently load
                                 * the wrong page. */
                                need_https = 1;
                            } else if (loc[0] == '/' && loc[1] == '/') {
                                /* protocol relative: //host/path */
                                snprintf(redirect, (size_t)redir_max,
                                         "http:%s", loc);
                            } else if (*loc == '/') {
                                /* relative to the host we just used */
                                if (port != 80)
                                    snprintf(redirect, (size_t)redir_max,
                                             "http://%s:%u%s", host,
                                             (unsigned)port, loc);
                                else
                                    snprintf(redirect, (size_t)redir_max,
                                             "http://%s%s", host, loc);
                            } else {
                                /* relative to the current directory */
                                char base[512];
                                snprintf(base, sizeof(base), "%s", path);
                                {
                                    char *sl = strrchr(base, '/');
                                    if (sl) *(sl + 1) = 0;
                                }
                                if (port != 80)
                                    snprintf(redirect, (size_t)redir_max,
                                             "http://%s:%u%s%s", host,
                                             (unsigned)port, base, loc);
                                else
                                    snprintf(redirect, (size_t)redir_max,
                                             "http://%s%s%s", host, base, loc);
                            }
                            redirect[redir_max - 1] = 0;
                        }
                    }
                    i += ll + 1;
                    if (ll == 0) break;
                }
            }
        }

        if (need_https) {
            tcp_close();
            snprintf(last_error, sizeof(last_error),
                     "%s redirects to HTTPS, which is not supported", host);
            return -1;
        }

        if (body_start >= 0) {
            int avail = tcp.rx_len - body_start;
            if (!chunked && content_length >= 0 && avail >= content_length) break;
            if (tcp.closed_by_peer && avail > 0) break;
            if (tcp.closed_by_peer && content_length == 0) break;
        }
        if (tcp.closed_by_peer && body_start < 0 && tcp.rx_len > 0) {
            /* server closed before headers completed: take what we have */
            body_start = 0;
            break;
        }
        if (tcp.state == TCP_CLOSED && body_start >= 0) break;
    }

    int body_len = 0;
    if (body_start >= 0) body_len = tcp.rx_len - body_start;

    if (chunked) {
        /* reassemble chunked bodies into out[] */
        int src = body_start;
        int dst = 0;
        while (src < tcp.rx_len) {
            char line[32];
            int i = 0;
            while (src < tcp.rx_len && i < 30) {
                char c = (char)tcp.rx[src++];
                if (c == '\n') break;
                if (c != '\r') line[i++] = c;
            }
            line[i] = 0;
            if (i == 0) continue;
            int clen = 0;
            sscanf_hex(line, &clen);
            if (clen == 0) break;
            if (src + clen > tcp.rx_len) break;
            {
                /* Never let the remaining room go negative: as a size_t
                 * that becomes an enormous memcpy length. */
                int room = maxlen - dst - 1;
                if (room <= 0) break;
                int take = clen < room ? clen : room;
                memcpy(out + dst, tcp.rx + src, (size_t)take);
                dst += take;
            }
            src += clen + 2;            /* skip the chunk and its CRLF    */
        }
        out[dst] = 0;
        tcp_close();
        return dst;
    }

    int copy = body_len < (maxlen - 1) ? body_len : (maxlen - 1);
    if (copy > 0 && out) memcpy(out, tcp.rx + body_start, (size_t)copy);
    if (out) out[copy] = 0;

    tcp_close();
    if (body_start < 0) {
        snprintf(last_error, sizeof(last_error), "no response from server");
        return -1;
    }
    return copy;
}

int http_get(const char *url, char *out, int maxlen)
{
    static char cur[512];
    static char redir[512];
    int hops = 0;

    if (!out || maxlen <= 1) {
        snprintf(last_error, sizeof(last_error), "no output buffer");
        return -1;
    }
    if (!url || !*url) {
        snprintf(last_error, sizeof(last_error), "empty URL");
        return -1;
    }
    strncpy(cur, url, sizeof(cur) - 1);
    cur[sizeof(cur) - 1] = 0;
    redir[0] = 0;

    /* Most sites answer with a 3xx first; without following it we would
     * save the redirect notice as if it were the file. */
    for (;;) {
        int got = http_get_once(cur, out, maxlen, redir, sizeof(redir));
        if (got < 0) return got;
        if (redir[0] && http_status >= 300 && http_status < 400 && hops < 4) {
            hops++;
            strncpy(cur, redir, sizeof(cur) - 1);
            cur[sizeof(cur) - 1] = 0;
            redir[0] = 0;
            continue;
        }
        /* Still a 3xx after the last hop: hand back an error rather than a
         * blank redirect stub, which is what used to reach the renderer. */
        if (http_status >= 300 && http_status < 400) {
            snprintf(last_error, sizeof(last_error),
                     "too many redirects (HTTP %d)", http_status);
            return -1;
        }
        return got;
    }
}

/* parse a hexadecimal string ("1a3f") into *out; returns 1 on success */
static int sscanf_hex(const char *s, int *out)
{
    int v = 0, digits = 0;
    while (*s == ' ' || *s == '\t') s++;
    while (*s) {
        int d;
        char c = *s++;
        if (c >= '0' && c <= '9') d = c - '0';
        else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
        else break;
        v = v * 16 + d;
        digits++;
        if (digits > 8) break;
    }
    if (!digits) return 0;
    if (out) *out = v;
    return 1;
}

/* ------------------------------------------------------------- dispatch */
static void ip_process(const uint8_t *ip, int len)
{
    if (len < 20) return;
    if ((ip[0] >> 4) != 4) return;

    int ihl = (ip[0] & 0x0F) * 4;
    int total = (int)get16(ip + 2);
    if (total > len) total = len;
    uint8_t proto = ip[9];
    uint32_t src = get32(ip + 12);
    const uint8_t *payload = ip + ihl;
    int plen = total - ihl;
    if (plen < 0) return;

    switch (proto) {
    case 1:  icmp_process(payload, plen, src); break;
    case 6:  tcp_process(payload, plen, src); break;
    case 17: {
        if (plen < 8) break;
        uint16_t dport = get16(payload + 2);
        uint16_t sport = get16(payload + 0);
        if (dport == 68 && sport == 67) dhcp_process(payload + 8, plen - 8, src);
        else if (sport == 53 && dport == dns_port) dns_process(payload + 8, plen - 8);
        break;
    }
    default: break;
    }
}

static void eth_process(const uint8_t *pkt, int len)
{
    if (len < 14) return;
    uint16_t type = get16(pkt + 12);

    if (type == 0x0806) {                          /* ARP                   */
        if (len < 28) return;
        uint16_t op = get16(pkt + 20);
        uint32_t spa = get32(pkt + 28);
        uint32_t tpa = get32(pkt + 38);
        if (op == 2 || op == 1) arp_learn(spa, pkt + 22);
        if (op == 1 && have_ip && tpa == our_ip) arp_send_reply(pkt + 22, spa);
        return;
    }
    if (type == 0x0800) ip_process(pkt + 14, len - 14);
}

void net_poll(void)
{
    if (!card_present) return;

    int guard = 0;
    while (guard++ < 32) {
        int len = 0;
        const uint8_t *pkt = rtl_recv(&len);
        if (!pkt) break;
        /* the payload may point into the ring; copy it before recursion */
        uint8_t local[1600];
        int n = len > 1600 ? 1600 : len;
        memcpy(local, pkt, (size_t)n);
        rtl_recv_done(len);
        eth_process(local, n);
    }

    /* DHCP retry / static fallback */
    if (dhcp_state == 1 && ((uint32_t)uptime_ms() - dhcp_start_ms) > 8000) {
        /* fall back to the classic QEMU user-mode addressing */
        our_ip     = (10u << 24) | (0u << 16) | (2u << 8) | 15u;
        our_subnet = 0xFFFFFF00u;
        our_gw     = (10u << 24) | (0u << 16) | (2u << 8) | 2u;
        our_dns    = our_gw;
        have_ip = 1;
        dhcp_state = 2;
        link_up = 1;
        ip_to_str(our_ip, ip_str);
        ip_to_str(our_gw, gw_str);
        ip_to_str(our_dns, dns_str);
        kprintf("net: DHCP timed out, using static %s\n", ip_str);
    }
}

void net_irq(void)
{
    /* the stack polls, so the interrupt handler only clears the source */
    if (!card_present) return;
    uint16_t isr = inw(io_base + REG_ISR);
    outw(io_base + REG_ISR, isr);
}

int net_irq_line(void) { return -1; }

/* ------------------------------------------------------------------ API */
void net_dhcp_renew(void)
{
    if (!card_present) return;
    have_ip = 0;
    link_up = 0;
    dhcp_state = 0;
    dhcp_server = 0;
    memset(arp_cache, 0, sizeof(arp_cache));
    dhcp_start();
    uint32_t start = (uint32_t)uptime_ms();
    while (dhcp_state != 2 && ((uint32_t)uptime_ms() - start) < 9000)
        net_poll();
    if (!have_ip) {
        our_ip     = (10u << 24) | (0u << 16) | (2u << 8) | 15u;
        our_subnet = 0xFFFFFF00u;
        our_gw     = (10u << 24) | (0u << 16) | (2u << 8) | 2u;
        our_dns    = our_gw;
        have_ip = 1;
        dhcp_state = 2;
        link_up = 1;
        ip_to_str(our_ip, ip_str);
        ip_to_str(our_gw, gw_str);
        ip_to_str(our_dns, dns_str);
    }
}

int net_present(void)          { return card_present; }
int net_link_up(void)          { return card_present && link_up && have_ip; }
const char *net_ip_string(void)    { return have_ip ? ip_str : "not configured"; }
const char *net_mac_string(void)   { return mac_str; }
const char *net_gateway_string(void) { return have_ip ? gw_str : "-"; }
const char *net_dns_string(void)   { return have_ip ? dns_str : "-"; }
const char *net_last_error(void)   { return last_error; }
uint32_t net_packets_rx(void)  { return stat_rx; }
uint32_t net_packets_tx(void)  { return stat_tx; }
uint32_t net_bytes_rx(void)    { return stat_bytes_rx; }
uint32_t net_bytes_tx(void)    { return stat_bytes_tx; }

int net_init(void)
{
    last_error[0] = 0;
    ip_str[0] = 0; mac_str[0] = 0; gw_str[0] = 0; dns_str[0] = 0;

    if (!rtl_find()) {
        card_present = 0;
        kprintf("net: no RTL8139 found\n");
        return 0;
    }
    rtl_init();
    card_present = 1;
    kprintf("net: RTL8139 at 0x%04x MAC %s\n", io_base, mac_str);

    dhcp_start();

    /* give DHCP a short window during boot */
    uint32_t start = (uint32_t)uptime_ms();
    uint32_t spins = 0;
    /* the spin bound is a safety net: never hang the boot if the time
       source is not advancing for whatever reason */
    while (dhcp_state != 2 &&
           ((uint32_t)uptime_ms() - start) < 6000 &&
           spins++ < 300000u) {
        net_poll();
    }

    if (!have_ip) {
        our_ip     = (10u << 24) | (0u << 16) | (2u << 8) | 15u;
        our_subnet = 0xFFFFFF00u;
        our_gw     = (10u << 24) | (0u << 16) | (2u << 8) | 2u;
        our_dns    = our_gw;
        have_ip = 1;
        dhcp_state = 2;
        link_up = 1;
        ip_to_str(our_ip, ip_str);
        ip_to_str(our_gw, gw_str);
        ip_to_str(our_dns, dns_str);
        kprintf("net: using static address %s\n", ip_str);
    }
    return 1;
}
