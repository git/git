#ifndef XF_RELAY_H
#define XF_RELAY_H
int xp_relay_can_multiplex(const char *endpoint);
void xp_relay_pump(int sockets[2]);
int xp_relay_stream(const char *endpoint, int publish);
int xp_relay_run(const char *listen_endpoint);
int xp_socket_open(const char *endpoint, int server);
#endif
