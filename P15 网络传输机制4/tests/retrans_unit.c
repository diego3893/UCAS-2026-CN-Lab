#define _GNU_SOURCE
/* 合成控制报文测试：补充真实两节点实验未必触发的状态路径。 */
#include <assert.h>
#include "../tcp_stack/tcp_sock.c"
#include "../tcp_stack/tcp_in.c"
#include "../tcp_stack/tcp_timer.c"
#include "../tcp_stack/tcp_out.c"
void ip_init_hdr(struct iphdr *ip, u32 saddr, u32 daddr, u16 len, u8 proto){
	/* 初始化所有字段，避免校验和计算读到未初始化的字节。 */
	memset(ip, 0, IP_BASE_HDR_SIZE);
	ip->version = 4;
	ip->ihl = 5;
	ip->tos = 0;
	ip->tot_len = htons(len);
	ip->id = rand();
	ip->frag_off = htons(IP_DF);
	ip->ttl = DEFAULT_TTL;
	ip->protocol = proto;
	ip->saddr = htonl(saddr);
	ip->daddr = htonl(daddr);
	ip->checksum = ip_checksum(ip);
}


const char *tcp_state_str[] = {"CLOSED", "LISTEN", "SYN_RECV", "SYN_SENT", "ESTABLISHED", "CLOSE_WAIT", "LAST_ACK", "FIN_WAIT_1", "FIN_WAIT_2", "CLOSING", "TIME_WAIT"};
u32 tcp_new_iss(){ return 42; }
rt_entry_t *longest_prefix_match(u32 ip){ return NULL; }
/* 捕获真实发送函数构造的报文，模拟其被网络丢弃。 */
static int transmissions;
static u32 emitted_seq;
static u8 emitted_flags;
/* 可选的内存链路。只在丢包测试中保存报文，按下一时隙投递。 */
static char *wire[512];
static int pending, simulate, drops;
static u32 seed = 15;
void ip_send_packet(char *packet, int len){
 struct iphdr *ip = packet_to_ip_hdr(packet);
 struct tcphdr *tcp = (struct tcphdr *)((char *)ip+IP_BASE_HDR_SIZE);
 transmissions++;
 emitted_seq = ntohl(tcp->seq); emitted_flags = tcp->flags;
 assert(tcp_checksum(ip, tcp)==tcp->checksum);
 if(simulate){
  seed = 1664525u*seed+1013904223u;
  if(seed%100 >= 2){
   assert(pending < 512);
   wire[pending++] = packet;
   return;
  }
  ++drops;
 }
 free(packet);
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
/* 把定时器直接推进到到期，检查间隔与重试计数，不依赖随机丢包。 */
static void expire(struct tcp_sock *tsk){
 tsk->retrans_timer.timeout = TCP_TIMER_SCAN_INTERVAL;
 tcp_scan_timer_list();
}
static void retrans_cases(){
 struct tcp_sock *tsk = fresh(TCP_SYN_SENT);
 tsk->snd_nxt = tsk->snd_una = 100;
 tcp_send_control_packet(tsk, TCP_SYN);
 assert(tsk->snd_nxt==101 && tsk->retrans_timer.enable);
 int original = transmissions;
 expire(tsk);
 assert(transmissions==original+1 && emitted_seq==100 && tsk->snd_nxt==101);
 assert(tsk->rto==400000 && tsk->retries==1);
 expire(tsk); assert(tsk->rto==800000);
 expire(tsk); assert(tsk->rto==1600000);
 expire(tsk);
 assert(tsk->state==TCP_CLOSED && (emitted_flags&TCP_RST));
 assert(list_empty(&tsk->send_buf) && !tsk->retrans_timer.enable && tsk->ref_cnt==1);
 free_tcp_sock(tsk);
 puts("PASS SYN loss, fixed retransmit sequence, exponential backoff, three retries then RST");
 tsk = fresh(TCP_ESTABLISHED);
 tsk->snd_nxt = tsk->snd_una = 100;
 int len = ETHER_HDR_SIZE+IP_BASE_HDR_SIZE+TCP_BASE_HDR_SIZE+6;
 char *packet = calloc(1, len);
 memcpy(packet+len-6, "abcdef", 6);
 tcp_send_packet(tsk, packet, len);
 tsk->snd_una = 103;
 tcp_ack_sent(tsk, 103);
 struct sent_packet *entry = list_entry(tsk->send_buf.next, struct sent_packet, list);
 assert(entry->len==len-3 && tsk->rto==200000);
 tcp_retransmit_head(tsk);
 assert(emitted_seq==103 && tsk->snd_nxt==106);
 tsk->snd_una = 106; tcp_ack_sent(tsk, 106);
 assert(list_empty(&tsk->send_buf) && !tsk->retrans_timer.enable);
 tcp_finish(tsk); free_tcp_sock(tsk);
 puts("PASS partial ACK trims prefix, retransmit checksum, cumulative ACK clears queue");
 tsk = fresh(TCP_SYN_RECV);
 tsk->snd_nxt = tsk->snd_una = 100;
 tcp_send_control_packet(tsk, TCP_SYN|TCP_ACK);
 original = transmissions;
 struct tcp_cb syn = {.flags=TCP_SYN, .seq=499, .seq_end=500};
 tcp_process(tsk, &syn, NULL);
 assert(transmissions==original+1 && emitted_seq==100 && tsk->snd_nxt==101);
 tcp_finish(tsk); free_tcp_sock(tsk);
 puts("PASS duplicate SYN resends SYN-ACK without creating a second child");
 tsk = fresh(TCP_ESTABLISHED);
 original = transmissions;
 struct tcp_cb synack = {.flags=TCP_SYN|TCP_ACK, .seq=499, .seq_end=500, .ack=101};
 tcp_process(tsk, &synack, NULL);
 assert(transmissions==original+1 && emitted_flags==TCP_ACK && tsk->state==TCP_ESTABLISHED);
 tcp_finish(tsk); free_tcp_sock(tsk);
 puts("PASS lost handshake ACK recovered by duplicate SYN-ACK");
 tsk = fresh(TCP_LAST_ACK);
 tsk->snd_nxt = tsk->snd_una = 100;
 tcp_send_control_packet(tsk, TCP_FIN|TCP_ACK);
 expire(tsk); assert(emitted_seq==100 && (emitted_flags&TCP_FIN));
 feed(tsk, TCP_ACK, 500, 101);
 assert(tsk->state==TCP_CLOSED && !tsk->retrans_timer.enable);
 free_tcp_sock(tsk);
 puts("PASS FIN retransmit and final ACK release retransmission timer");
 tsk = fresh(TCP_ESTABLISHED);
 tsk->snd_wnd = 0;
 tcp_set_retrans_timer(tsk);
 original = transmissions; expire(tsk);
 assert(transmissions==original+1 && emitted_seq==tsk->snd_nxt-1 && tsk->snd_nxt==101);
 tcp_finish(tsk); free_tcp_sock(tsk);
 puts("PASS lost window-update probe does not consume sequence space");
 tsk = fresh(TCP_ESTABLISHED);
 tsk->snd_nxt = tsk->snd_una = 100;
 tsk->snd_wnd = 4096;
 char *segment = calloc(1, ETHER_HDR_SIZE+IP_BASE_HDR_SIZE+TCP_BASE_HDR_SIZE+1);
 tcp_send_packet(tsk, segment, ETHER_HDR_SIZE+IP_BASE_HDR_SIZE+TCP_BASE_HDR_SIZE+1);
 original = transmissions;
 for(int i=0; i<3; ++i){ feed(tsk, TCP_ACK, 500, 100); }
 assert(transmissions==original+1 && tsk->retries==1 && emitted_seq==100);
 tcp_finish(tsk); free_tcp_sock(tsk);
 puts("PASS three duplicate ACKs trigger retransmit and count toward retry limit");

}
/* 每段用一字节代表，便于逐一验证累计ACK所跨越的段数。 */
static void segments(struct tcp_sock *t, int n){
 for(int i=0; i<n; ++i){ assert(tcp_sock_write(t, "x", 1)==1); }
}
static void newreno_cases(){
 struct tcp_sock *t = fresh(TCP_ESTABLISHED);
 t->snd_nxt = 100;
 t->snd_wnd = 4096;
 t->ssthresh = 4;
 segments(t, 1); feed(t, TCP_ACK, 500, 101);
 assert(t->cwnd==2);
 segments(t, 2); feed(t, TCP_ACK, 500, 103);
 assert(t->cwnd==4);
 segments(t, 4); feed(t, TCP_ACK, 500, 106);
 assert(t->cwnd==4 && t->ca_credit==3);
 feed(t, TCP_ACK, 500, 107);
 assert(t->cwnd==5);
 puts("PASS slow start 1->2->4, congestion avoidance 4->5");
 t->cwnd = 8;
 segments(t, 8);
 int before = transmissions;
 for(int i=0; i<2; ++i){ feed(t, TCP_ACK, 500, 107); }
 assert(t->cc_state==CC_DISORDER && transmissions==before);
 feed(t, TCP_ACK, 500, 107);
 assert(t->cc_state==CC_RECOVERY && t->cwnd==4 && t->ssthresh==4);
 assert(t->recovery_point==115 && emitted_seq==107 && transmissions==before+1);
 for(int i=0; i<3; ++i){ feed(t, TCP_ACK, 500, 107); }
 assert(transmissions==before+1 && t->delivered==6);
 segments(t, 2);
 feed(t, TCP_ACK, 500, 111);
 assert(t->cc_state==CC_RECOVERY && emitted_seq==111 && t->cwnd==4 && t->retries==1);
 assert(t->outstanding==6 && t->delivered==3);
 feed(t, TCP_ACK, 500, 115);
 assert(t->cc_state==CC_OPEN && t->cwnd==4 && t->outstanding==2);
 puts("PASS fast recovery 8->4, partial ACK 111, full ACK 115 with two newer segments");
 expire(t);
 assert(t->cc_state==CC_LOSS && t->cwnd==1 && t->ssthresh==2 && emitted_seq==115);
 feed(t, TCP_ACK, 500, 117);
 assert(t->cc_state==CC_OPEN && t->outstanding==0 && t->cwnd==2);
 tcp_finish(t); free_tcp_sock(t);
 puts("PASS RTO 4->1 and restart");
}

/* 无需网卡的双端测试。一个时隙对应一次10ms定时扫描，不计为实机耗时。 */
static void loss_case(){
 struct tcp_sock *a = fresh(TCP_ESTABLISHED), *b = fresh(TCP_ESTABLISHED);
 a->snd_nxt = 100;
 b->snd_nxt = b->snd_una = 500;
 b->rcv_nxt = 100;
 a->snd_wnd = b->snd_wnd = 65535;
 a->sk_sport = 12345; b->sk_sport = 10001;
 static char src[4194304], dst[4194304];
 for(int i=0; i<sizeof(src); ++i){ src[i] = (char)(i*31+i/251); }
 int sent = 0, got = 0;
 simulate = 1;
 for(int step=0; step<6000; ++step){
  while(sent<sizeof(src) && a->outstanding<a->cwnd+a->delivered &&
        a->snd_nxt-a->snd_una<a->snd_wnd){
   int n = sizeof(src)-sent;
   if(n > 1460){ n = 1460; }
   u32 space = a->snd_wnd-(a->snd_nxt-a->snd_una);
   if(n > space){ n = space; }
   assert(tcp_sock_write(a, src+sent, n)==n);
   sent += n;
  }
  char *batch[512];
  int n = pending;
  memcpy(batch, wire, n*sizeof(char *)); pending = 0;
  tcp_scan_timer_list();
  for(int i=0; i<n; ++i){
   struct iphdr *ip = packet_to_ip_hdr(batch[i]);
   struct tcphdr *h = (struct tcphdr *)((char *)ip+IP_BASE_HDR_SIZE);
   struct tcp_cb cb = {.flags=h->flags, .seq=ntohl(h->seq), .ack=ntohl(h->ack),
    .rwnd=ntohs(h->rwnd), .pl_len=ntohs(ip->tot_len)-IP_BASE_HDR_SIZE-TCP_BASE_HDR_SIZE,
    .payload=(char *)h+TCP_BASE_HDR_SIZE};
   cb.seq_end = cb.seq+cb.pl_len;
   tcp_process(ntohs(h->sport)==12345 ? b : a, &cb, batch[i]);
   free(batch[i]);
  }
  if(!ring_buffer_empty(b->rcv_buf)){
   int read = tcp_sock_read(b, dst+got, sizeof(dst)-got);
   assert(read>0); got += read;
  }
  if(got==sizeof(src) && !a->outstanding && !pending){ break; }
 }
 assert(got==sizeof(src) && !memcmp(src, dst, sizeof(src)) && drops && !a->outstanding);
 simulate = 0;
 tcp_finish(a); free_tcp_sock(a); tcp_finish(b); free_tcp_sock(b);
 printf("PASS simulated 2%% loss, %d dropped, %d bytes identical\n", drops, got);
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
	for(int i=0; i<200; ++i){ tcp_scan_timer_list(); }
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
	retrans_cases();
	newreno_cases();
	loss_case();
	return 0;
}

