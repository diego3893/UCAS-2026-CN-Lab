#include "tcp.h"
#include "tcp_sock.h"
#include "tcp_timer.h"

#include "log.h"
#include "ring_buffer.h"

#include <stdlib.h>
// update the snd_wnd of tcp_sock
//
// if the snd_wnd before updating is zero, notify tcp_sock_send (wait_send)
static inline void tcp_update_window(struct tcp_sock *tsk, struct tcp_cb *cb)
{
	u16 old_snd_wnd = tsk->snd_wnd;
	tsk->snd_wnd = cb->rwnd;
	if (old_snd_wnd == 0)
		wake_up(tsk->wait_send);
}

// update the snd_wnd safely: cb->ack should be between snd_una and snd_nxt
static inline void tcp_update_window_safe(struct tcp_sock *tsk, struct tcp_cb *cb)
{
	if (less_or_equal_32b(tsk->snd_una, cb->ack) && less_or_equal_32b(cb->ack, tsk->snd_nxt))
		tcp_update_window(tsk, cb);
}

#ifndef max
#	define max(x,y) ((x)>(y) ? (x) : (y))
#endif

// check whether the sequence number of the incoming packet is in the receiving
// window
static inline int is_tcp_seq_valid(struct tcp_sock *tsk, struct tcp_cb *cb)
{
	u32 rcv_end = tsk->rcv_nxt + max(tsk->rcv_wnd, 1);
	if (less_than_32b(cb->seq, rcv_end) && less_or_equal_32b(tsk->rcv_nxt, cb->seq_end)) {
		return 1;
	}
	else {
		log(ERROR, "received packet with invalid seq, drop it.");
		return 0;
	}
}

/* P14：乱序段按序号排序；数据复制到独立节点，不能引用收包后即释放的packet。 */
struct received_packet {
 struct list_head list;
 u32 seq;
 int len;
 char data[];
};
void tcp_receive_data(struct tcp_sock *tsk, struct tcp_cb *cb){
 int skip = less_than_32b(cb->seq, tsk->rcv_nxt) ? tsk->rcv_nxt-cb->seq : 0;
 u32 seq = cb->seq+skip;
 int len = cb->pl_len-skip;
 if(len>0 && seq-tsk->rcv_nxt<tsk->rcv_wnd){
  int available = tsk->rcv_wnd-(seq-tsk->rcv_nxt);
  if(len > available){ len = available; }
  struct received_packet *entry;
  struct list_head *before = &tsk->rcv_ofo_buf;
  int duplicate = 0;
  list_for_each_entry(entry, &tsk->rcv_ofo_buf, list){
   if(less_or_equal_32b(entry->seq, seq) && greater_or_equal_32b(entry->seq+entry->len, seq+len)){
    duplicate = 1; break;
   }
   if(greater_than_32b(entry->seq, seq)){ before = &entry->list; break; }
  }
  if(!duplicate){
   entry = malloc(sizeof(*entry)+len);
   if(!entry){ abort(); }
   entry->seq = seq; entry->len = len;
   memcpy(entry->data, cb->payload+skip, len);
   list_insert(&entry->list, before->prev, before);
  }
 }
 /* 只交付连续前缀；被后来的较长重传覆盖的节点直接丢弃。 */
 while(!list_empty(&tsk->rcv_ofo_buf)){
  struct received_packet *entry = list_entry(tsk->rcv_ofo_buf.next, struct received_packet, list);
  if(greater_than_32b(entry->seq, tsk->rcv_nxt)){ break; }
  int skip = tsk->rcv_nxt-entry->seq;
  int len = entry->len-skip;
  if(len>ring_buffer_free(tsk->rcv_buf)){ break; }
  if(len > 0){
   write_ring_buffer(tsk->rcv_buf, entry->data+skip, len);
   tsk->rcv_nxt += len;
  }
  list_delete_entry(&entry->list); free(entry);
 }
 tsk->rcv_wnd = ring_buffer_free(tsk->rcv_buf);
 wake_up(tsk->wait_recv);
 tcp_send_control_packet(tsk, TCP_ACK);
}

// Process the incoming packet according to TCP state machine. 
void tcp_process(struct tcp_sock *tsk, struct tcp_cb *cb, char *packet){
	/* 无丢包数据传输与连接管理共用状态机；调用者持有tcp_lock。 */
	if(!tsk){
		if(!(cb->flags&TCP_RST)){ tcp_send_reset(cb); }
		return;
	}
	if(tsk->state == TCP_LISTEN){
		if(cb->flags&TCP_RST){ return; }
		if(cb->flags&TCP_ACK){ tcp_send_reset(cb); return; }
		if(!(cb->flags&TCP_SYN) || tcp_sock_accept_queue_full(tsk)){ return; }
		struct tcp_sock *child = alloc_tcp_sock();
		child->parent = tsk;
		child->sk_sip = cb->daddr; child->sk_dip = cb->saddr;
		child->sk_sport = cb->dport; child->sk_dport = cb->sport;
		child->iss = tcp_new_iss();
		child->snd_una = child->snd_nxt = child->iss;
		child->rcv_nxt = cb->seq+1;
		child->snd_wnd = cb->rwnd;
		child->snd_wl1 = cb->seq; child->snd_wl2 = cb->ack;
		list_add_tail(&child->list, &tsk->listen_queue);
		tcp_set_state(child, TCP_SYN_RECV);
		tcp_hash(child);
		tcp_send_control_packet(child, TCP_SYN|TCP_ACK);
		return;
	}
	if(tsk->state == TCP_SYN_SENT){
		/* ACK必须精确确认本端SYN，不能让任意ACK建立连接。 */
		if((cb->flags&TCP_ACK) && cb->ack!=tsk->snd_nxt){ return; }
		if(cb->flags&TCP_RST){
			if(cb->flags&TCP_ACK){ tcp_finish(tsk); }
			return;
		}
		if((cb->flags&(TCP_SYN|TCP_ACK)) != (TCP_SYN|TCP_ACK)){ return; }
		tsk->snd_una = cb->ack;
		tcp_ack_sent(tsk, cb->ack);
		tsk->rcv_nxt = cb->seq+1;
		tsk->snd_wl1 = cb->seq; tsk->snd_wl2 = cb->ack;
		tcp_update_window(tsk, cb);
		tcp_set_state(tsk, TCP_ESTABLISHED);
		tcp_send_control_packet(tsk, TCP_ACK);
		wake_up(tsk->wait_connect);
		return;
	}
	/* SYN或握手末次ACK丢失后，重复SYN/SYN|ACK必须回复而不能重建连接。 */
 if((cb->flags&TCP_SYN) && cb->seq+1==tsk->rcv_nxt){
  if(tsk->state == TCP_SYN_RECV){ tcp_retransmit_head(tsk); }
  else if(cb->flags&TCP_ACK){ tcp_send_control_packet(tsk, TCP_ACK); }
  return;
 }
	if(!is_tcp_seq_valid(tsk, cb)){
		if(!(cb->flags&TCP_RST)){ tcp_send_control_packet(tsk, TCP_ACK); }
		return;
	}
	if(cb->flags&TCP_RST){ tcp_finish(tsk); return; }
	if(!(cb->flags&TCP_ACK) || greater_than_32b(cb->ack, tsk->snd_nxt)){ return; }
	if(tsk->state == TCP_SYN_RECV){
		if(cb->ack!=tsk->snd_nxt || cb->seq!=tsk->rcv_nxt){ return; }
		/* 下面统一按新ACK推进snd_una和回收SYN|ACK。 */
		tcp_set_state(tsk, TCP_ESTABLISHED);
		tcp_sock_accept_enqueue(tsk);
		wake_up(tsk->parent->wait_accept);
	}
	if(greater_than_32b(cb->ack, tsk->snd_una)){
  tsk->snd_una = cb->ack;
  tcp_ack_sent(tsk, cb->ack);
 }
 else if(cb->ack==tsk->snd_una && cb->pl_len==0 && cb->rwnd==tsk->snd_wnd && !list_empty(&tsk->send_buf)){
  /* 三个重复ACK表明前方有缺口；提前重传队首，超时仍作为兜底。 */
  if(++tsk->dup_acks==3 && tsk->retries<3){
   tcp_retransmit_head(tsk);
   tsk->retries++;
  }
 }
	/* 按SEG.SEQ/ACK过滤旧窗口通知，累计ACK和开窗都可唤醒发送线程。 */
	if(less_or_equal_32b(tsk->snd_una, cb->ack) &&
		(greater_than_32b(cb->seq, tsk->snd_wl1) ||
		(cb->seq==tsk->snd_wl1 && greater_or_equal_32b(cb->ack, tsk->snd_wl2)))){
		tsk->snd_wnd = cb->rwnd;
		tsk->snd_wl1 = cb->seq; tsk->snd_wl2 = cb->ack;
	}
	wake_up(tsk->wait_send);
	/* 先处理ACK再处理FIN，使合并的FIN|ACK也能正确进入TIME_WAIT。 */
	if(tsk->state==TCP_FIN_WAIT_1 && cb->ack==tsk->snd_nxt){ tcp_set_state(tsk, TCP_FIN_WAIT_2); }
	else if(tsk->state==TCP_CLOSING && cb->ack==tsk->snd_nxt){
		tcp_set_state(tsk, TCP_TIME_WAIT); tcp_set_timewait_timer(tsk);
	}
	else if(tsk->state==TCP_LAST_ACK && cb->ack==tsk->snd_nxt){ tcp_finish(tsk); return; }
	/* P14使用链表缓存乱序段，重复数据不交付给应用。 */
 if(cb->pl_len>0 && !tsk->rx_eof){ tcp_receive_data(tsk, cb); }
	/* FIN也必须按序交付，不能跳过尚未收齐的字节提前报告EOF。 */
	if((cb->flags&TCP_FIN) && !tsk->rx_eof &&
		greater_or_equal_32b(cb->seq+cb->pl_len, tsk->rcv_nxt) &&
		cb->seq+cb->pl_len-tsk->rcv_nxt<=tsk->rcv_wnd){
		tsk->fin_seq = cb->seq+cb->pl_len; tsk->fin_pending = 1;
	}
	if((cb->flags&TCP_FIN) || (tsk->fin_pending && tsk->fin_seq==tsk->rcv_nxt)){
		if(tsk->fin_pending && tsk->fin_seq==tsk->rcv_nxt){
			tsk->fin_pending = 0; tsk->rx_eof = 1;
			tsk->rcv_nxt++;
			if(tsk->state == TCP_ESTABLISHED){ tcp_set_state(tsk, TCP_CLOSE_WAIT); }
			else if(tsk->state == TCP_FIN_WAIT_1){ tcp_set_state(tsk, TCP_CLOSING); }
			else if(tsk->state == TCP_FIN_WAIT_2){ tcp_set_state(tsk, TCP_TIME_WAIT); tcp_set_timewait_timer(tsk); }
		}
		/* 重复FIN仍回ACK，TIME_WAIT重置等待时长。 */
		if(tsk->state == TCP_TIME_WAIT){ tcp_set_timewait_timer(tsk); }
		tcp_send_control_packet(tsk, TCP_ACK);
		wake_up(tsk->wait_recv);
	}
}
