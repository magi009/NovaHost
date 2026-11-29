#ifndef NOVAHOST_HOOKS_H
#define NOVAHOST_HOOKS_H

// Gancho de lwIP (LWIP_HOOK_IP4_INPUT): ve cada paquete IPv4 recibido para
// registrar consultas DNS e intentos de conexion a otros puertos.
struct pbuf;
struct netif;
int novahost_ip4_input_hook(struct pbuf *p, struct netif *inp);

#endif
