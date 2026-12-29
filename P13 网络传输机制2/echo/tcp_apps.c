#include "tcp_sock.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* 处理短写；返回成功只表示全部应用字节已交给协议栈。 */
static int write_all(struct tcp_sock *tsk, const char *data, int len){
	int offset = 0;
	while(offset < len){
		int count = tcp_sock_write(tsk, (char *)data+offset, len-offset);
		if(count <= 0){ return -1; }
		offset += count;
	}
	return 0;
}

/* OJ线程签名不变：每个读到的数据块前添加精确的echo前缀。 */
void *tcp_server(void *arg){
	struct tcp_sock *listener = alloc_tcp_sock();
	struct sock_addr addr = {.ip=0, .port=*(u16 *)arg};
	if(tcp_sock_bind(listener, &addr)<0 || tcp_sock_listen(listener, 3)<0){ exit(1); }
	struct tcp_sock *client = tcp_sock_accept(listener);
	char data[1000], reply[1015];
	int count;
	while((count = tcp_sock_read(client, data, sizeof(data)))>0){
		memcpy(reply, "server echoes: ", 15);
		memcpy(reply+15, data, count);
		if(write_all(client, reply, count+15)<0){ break; }
	}
	tcp_sock_close(client);
	tcp_sock_close(listener);
	return NULL;
}

/* 每轮等待完整回复再进行下一轮，TCP分段不能当成应用消息边界。 */
void *tcp_client(void *arg){
	struct tcp_sock *tsk = alloc_tcp_sock();
	if(tcp_sock_connect(tsk, arg)<0){ exit(1); }
	const char *alphabet = "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ";
	for(int i=0; i<10; ++i){
		char request[64], reply[79];
		int n = 0;
		for(int j=i; j<62; ++j){ request[n++] = alphabet[j]; }
		for(int j=0; j<=i; ++j){ request[n++] = alphabet[j]; }
		if(write_all(tsk, request, n)<0){ exit(1); }
		int total = 0;
		while(total < n+15){
			int count = tcp_sock_read(tsk, reply+total, n+15-total);
			if(count <= 0){ exit(1); }
			total += count;
		}
		if(memcmp(reply, "server echoes: ", 15) || memcmp(reply+15, request, n)){ exit(1); }
		/* 这是题目要求的echo内容，不是调试信息。 */
		fwrite(reply, 1, total, stdout); fputc('\n', stdout);
	}
	tcp_sock_close(tsk);
	return NULL;
}
