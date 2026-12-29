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

/* 文件版监听10001等指定端口；收到EOF后关闭文件并启动TCP关闭。 */
void *tcp_server(void *arg){
	struct tcp_sock *listener = alloc_tcp_sock();
	struct sock_addr addr = {.ip=0, .port=*(u16 *)arg};
	if(tcp_sock_bind(listener, &addr)<0 || tcp_sock_listen(listener, 3)<0){ exit(1); }
	struct tcp_sock *client = tcp_sock_accept(listener);
	FILE *output = fopen("server-output.dat", "wb");
	if(!output){ perror("server-output.dat"); exit(1); }
	char data[32768];
	int count;
	while((count = tcp_sock_read(client, data, sizeof(data)))>0){
		if(fwrite(data, 1, count, output)!=(size_t)count){ exit(1); }
	}
	if(fclose(output) || count<0){ exit(1); }
	tcp_sock_close(client); tcp_sock_close(listener);
	return NULL;
}

/* OJ提供client-input.dat；不能将测试文件或固定内容嵌入程序。 */
void *tcp_client(void *arg){
	FILE *input = fopen("client-input.dat", "rb");
	if(!input){ perror("client-input.dat"); exit(1); }
	struct tcp_sock *tsk = alloc_tcp_sock();
	if(tcp_sock_connect(tsk, arg)<0){ exit(1); }
	char data[32768];
	size_t count;
	while((count = fread(data, 1, sizeof(data), input))>0){
		if(write_all(tsk, data, count)<0){ exit(1); }
	}
	if(ferror(input)){ exit(1); }
	fclose(input);
	/* FIN的序号跟在最后一个数据字节后，接收端据此判断文件结束。 */
	tcp_sock_close(tsk);
	return NULL;
}
