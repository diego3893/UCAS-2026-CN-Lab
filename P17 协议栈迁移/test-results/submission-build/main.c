#include "base.h"
#include "ether.h"
#include "arp.h"
#include "arpcache.h"
#include "ip.h"
#include "rtable.h"
#include "tcp_sock.h"
#include "tcp_apps.h"

#include "log.h"

#include <stdlib.h>
#include <unistd.h>
#include <libgen.h>
#include <time.h>

void handle_packet(iface_info_t *iface, char *packet, int len)
{
	struct ether_header *eh = (struct ether_header *)packet;

	// log(DEBUG, "got packet from %s, %d bytes, proto: 0x%04hx\n", 
	// 		iface->name, len, ntohs(eh->ether_type));
	switch (ntohs(eh->ether_type)) {
		case ETH_P_IP:
			handle_ip_packet(iface, packet, len);
			break;
		case ETH_P_ARP:
			handle_arp_packet(iface, packet, len);
			break;
		default:
			log(ERROR, "Unknown packet type 0x%04hx, ingore it.", \
					ntohs(eh->ether_type));
			break;
	}
}

void ustack_run()
{
	struct sockaddr_ll addr;
	socklen_t addr_len = sizeof(addr);
	char buf[ETH_FRAME_LEN];
	int len;

	while (1) {
		int ready = poll(instance->fds, instance->nifs, -1);
		if (ready < 0) {
			perror("Poll failed!");
			break;
		}
		else if (ready == 0)
			continue;

		for (int i = 0; i < instance->nifs; i++) {
			if (instance->fds[i].revents & POLLIN) {
				len = recvfrom(instance->fds[i].fd, buf, ETH_FRAME_LEN, 0, \
						(struct sockaddr*)&addr, &addr_len);
				if (len <= 0) {
					log(ERROR, "receive packet error: %s", strerror(errno));
				}
				else if (addr.sll_pkttype == PACKET_OUTGOING) {
					// XXX: Linux raw socket will capture both incoming and
					// outgoing packets, we only care about the incoming ones.

					// log(DEBUG, "received packet which is sent from the "
					// 		"interface itself, drop it.");
				}
				else {
					iface_info_t *iface = fd_to_iface(instance->fds[i].fd);
					char *packet = malloc(len);
					if (!packet) {
						log(ERROR, "malloc failed when receiving packet.");
						continue;
					}
					memcpy(packet, buf, len);
					handle_packet(iface, packet, len);
				}
			}
		}
	}
}

int main(void){
    if(getuid() && geteuid()){ return 1; }
	init_ustack();

	arpcache_init();

	init_rtable();
	load_rtable_from_kernel();

	/* 为每次运行选择不同的初始序号序列。 */
	srand((unsigned int)time(NULL)^(unsigned int)getpid());
	init_tcp_stack();

    /* 主线程负责收包，HTTP监听线程独立等待连接。 */
    pthread_t server;
    if(pthread_create(&server, NULL, tcp_server, NULL) != 0){ return 1; }
    pthread_detach(server);
    ustack_run();
    return 0;
}
