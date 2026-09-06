/* =====================================================================
 *  NovaOS -- network stack: RTL8139 driver + ARP / IP / UDP / TCP
 *            + DHCP / DNS / ICMP / HTTP
 * ===================================================================== */
#ifndef NOVA_NET_H
#define NOVA_NET_H

#include <novaos.h>

int  net_init(void);
int  net_link_up(void);
int  net_present(void);
void net_poll(void);
void net_irq(void);
int  net_irq_line(void);

const char *net_ip_string(void);
const char *net_mac_string(void);
const char *net_gateway_string(void);
const char *net_dns_string(void);

int  dns_resolve(const char *name, uint32_t *out_ip);
int  net_ping(uint32_t ip, uint32_t *rtt_ms);
void net_dhcp_renew(void);

/* blocking HTTP/1.1 GET; returns body length (0..maxlen-1) or -1 on error */
int  http_get(const char *url, char *out, int maxlen);
int  http_status_code(void);
const char *net_last_error(void);

/* stats */
uint32_t net_packets_rx(void);
uint32_t net_packets_tx(void);
uint32_t net_bytes_rx(void);
uint32_t net_bytes_tx(void);

#endif /* NOVA_NET_H */
