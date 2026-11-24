#pragma once
/* lwIP's BSD sockets are the Mac's own. */
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#define closesocket close
/* fcntl that also tells sim_tls.c a TLS socket went non-blocking (reads then
 * return at once instead of waiting a little for data). */
#ifdef __cplusplus
extern "C"
#endif
int sim_lwip_fcntl(int fd, int cmd, int val);
#define lwip_fcntl sim_lwip_fcntl
