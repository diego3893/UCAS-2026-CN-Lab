#define _GNU_SOURCE
/* 合成控制报文测试：补充真实两节点实验未必触发的状态路径。 */
#include <assert.h>
#include "../echo/tcp_sock.c"
#include "../echo/tcp_in.c"
#include "../echo/tcp_timer.c"
const char *tcp_state_str[] = {"CLOSED", "LISTEN", "SYN_RECV", "SYN_SENT", "ESTABLISHED", "CLOSE_WAIT", "LAST_ACK", "FIN_WAIT_1", "FIN_WAIT_2", "CLOSING", "TIME_WAIT"};
u32 tcp_new_iss(){ return 42; }
rt_entry_t *longest_prefix_match(u32 ip){ return NULL; }
void tcp_send_reset(struct tcp_cb *cb){}
void tcp_send_control_packet(struct tcp_sock *tsk, u8 flags){
	/* 替代网络发送，保留控制报文消耗序号的真实语义。 */
	if(flags&(TCP_SYN|TCP_FIN)){ tsk->snd_nxt++; }
}
static struct tcp_sock *fresh(int state){
	struct tcp_sock *tsk = alloc_tcp_sock();
	tsk->state = state;
	tsk->snd_una = 100; tsk->snd_nxt = 101; tsk->rcv_nxt = 500;
	return tsk;
}
static void feed(struct tcp_sock *tsk, u8 flags, u32 seq, u32 ack){
	struct tcp_cb cb = {.flags=flags, .seq=seq, .seq_end=seq+!!(flags&TCP_FIN), .ack=ack, .rwnd=4096};
	tcp_process(tsk, &cb, NULL);
}
/* 数据收发由本单元直接注入；发送路径在Mininet中独立实测。 */
void tcp_send_packet(struct tcp_sock *tsk, char *packet, int len){ free(packet); }
static void transfer_cases(){
	struct tcp_sock *tsk = fresh(TCP_ESTABLISHED);
	char data[65535], out[65535];
	for(int i=0; i<65535; ++i){ data[i] = (char)(i%251); }
	struct tcp_cb cb = {.flags=TCP_ACK, .seq=503, .seq_end=506, .ack=101,
		.payload="def", .pl_len=3, .rwnd=65535};
	tcp_process(tsk, &cb, NULL);
	assert(tsk->rcv_nxt==500 && ring_buffer_empty(tsk->rcv_buf));
	cb.seq = 500; cb.seq_end = 503; cb.payload = "abc";
	tcp_process(tsk, &cb, NULL);
	assert(tcp_sock_read(tsk, out, 2)==2 && memcmp(out, "ab", 2)==0);
	assert(tcp_sock_read(tsk, out, 10)==4 && memcmp(out, "cdef", 4)==0);
	/* 重复数据不能重复入环形缓冲。 */
	tcp_process(tsk, &cb, NULL);
	assert(ring_buffer_empty(tsk->rcv_buf));
	cb.seq = 506; cb.seq_end = 506+65535; cb.pl_len = 65535; cb.payload = data;
	tcp_process(tsk, &cb, NULL);
	assert(tsk->rcv_wnd==0 && ring_buffer_used(tsk->rcv_buf)==65535);
	assert(tcp_sock_read(tsk, out, 1)==1 && out[0]==data[0] && tsk->rcv_wnd==1);
	/* 满窗口后读一个字节重新开窗，最后一个数据字节与FIN同时到达。 */
	cb.seq = tsk->rcv_nxt; cb.seq_end = cb.seq+2;
	cb.pl_len = 1; cb.payload = "Z"; cb.flags = TCP_ACK|TCP_FIN;
	tcp_process(tsk, &cb, NULL);
	assert(tsk->rx_eof && tsk->state==TCP_CLOSE_WAIT);
	assert(tcp_sock_read(tsk, out, 65535)==65535);
	assert(memcmp(out, data+1, 65534)==0 && out[65534]=='Z');
	assert(tcp_sock_read(tsk, out, 1)==0);
	tcp_finish(tsk); free_tcp_sock(tsk);
	puts("PASS out-of-order, duplicate, partial read, zero-window reopening, data+FIN, drain before EOF");
}
int main(){
	for(int i=0; i<TCP_HASH_SIZE; ++i){
		init_list_head(&tcp_sock_table.bind_table[i]);
		init_list_head(&tcp_sock_table.listen_table[i]);
		init_list_head(&tcp_sock_table.established_table[i]);
	}
	struct tcp_sock *tsk = fresh(TCP_FIN_WAIT_1);
	feed(tsk, TCP_FIN|TCP_ACK, 500, 101);
	assert(tsk->state==TCP_TIME_WAIT && tsk->rcv_nxt==501);
	/* 重复FIN不能重复增加rcv_nxt。 */
	feed(tsk, TCP_FIN|TCP_ACK, 500, 101);
	assert(tsk->rcv_nxt == 501);
	for(int i=0; i<20; ++i){ tcp_scan_timer_list(); }
	assert(tsk->state==TCP_CLOSED && tsk->ref_cnt==1);
	tcp_sock_close(tsk);
	puts("PASS combined FIN|ACK, duplicate FIN, 2MSL scan and reference release");
	tsk = fresh(TCP_FIN_WAIT_1);
	feed(tsk, TCP_FIN|TCP_ACK, 500, 100);
	assert(tsk->state == TCP_CLOSING);
	feed(tsk, TCP_ACK, 501, 101);
	assert(tsk->state == TCP_TIME_WAIT);
	for(int i=0; i<20; ++i){ tcp_scan_timer_list(); }
	tcp_sock_close(tsk);
	puts("PASS simultaneous close");
	tsk = fresh(TCP_ESTABLISHED);
	feed(tsk, TCP_RST|TCP_ACK, 500, 101);
	assert(tsk->state == TCP_CLOSED);
	tcp_sock_close(tsk);
	assert(less_than_32b(0xffffffffu, 0u));
	puts("PASS RST close and sequence wraparound comparison");
	struct tcp_sock *parent = alloc_tcp_sock();
	struct sock_addr addr = {.port=htons(10001)};
	assert(tcp_sock_bind(parent, &addr) == 0);
	assert(tcp_sock_listen(parent, 3) == 0);
	struct tcp_cb syn = {.saddr=0x0a000002, .daddr=0x0a000001, .sport=12345, .dport=10001, .seq=77, .flags=TCP_SYN};
	tcp_process(parent, &syn, NULL);
	assert(!list_empty(&parent->listen_queue));
	tcp_sock_close(parent);
	puts("PASS listener closes pending child without dangling references");
	transfer_cases();
	unsigned char odd[] = {0xff, 0xff, 1};
	assert(ntohs(checksum((u16 *)odd, 3, 0)) == 0xfeff);
	puts("PASS checksum carry after odd final byte");
	return 0;
}

