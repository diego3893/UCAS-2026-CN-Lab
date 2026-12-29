#include "tcp.h"
#include "tcp_timer.h"
#include "tcp_sock.h"
#include "ip.h"
#include "ether.h"
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <stdio.h>
#include <time.h>

/* 仅本地实验设置TCP_CWND_LOG。以首段为时间原点，避免系统时间调整影响曲线。 */
static void cc_record(struct tcp_sock *tsk, const char *event){
 const char *path = getenv("TCP_CWND_LOG");
 if(!path || !*path){ return; }
 struct timespec now;
 clock_gettime(CLOCK_MONOTONIC, &now);
 unsigned long long us = now.tv_sec*1000000ULL+now.tv_nsec/1000;
 FILE *fp = fopen(path, tsk->trace_start ? "a" : "w");
 if(!fp){ return; }
 if(!tsk->trace_start){
  tsk->trace_start = us;
  fputs("time_us,cwnd,ssthresh,event,ack,recovery_point\n", fp);
 }
 fprintf(fp, "%llu,%u,%u,%s,%u,%u\n", us-tsk->trace_start, tsk->cwnd,
         tsk->ssthresh, event, tsk->snd_una, tsk->recovery_point);
 fclose(fp);
}

/* 同一轮快速恢复只减窗一次。RTO覆盖原来的恢复状态。 */
static void cc_reduce(struct tcp_sock *tsk, int timeout){
 tsk->ssthresh = tsk->cwnd/2;
 if(tsk->ssthresh < 2){ tsk->ssthresh = 2; }
 tsk->ca_credit = 0;
 tsk->recovery_point = tsk->snd_nxt;
 if(timeout){
  tsk->cc_state = CC_LOSS;
  tsk->cwnd = 1;
  tsk->dup_acks = tsk->delivered = 0;
 } else {
  tsk->cc_state = CC_RECOVERY;
  tsk->cwnd = tsk->ssthresh;
 }
 cc_record(tsk, timeout ? "RTO" : "FAST");
}

/* 重传替代丢失段，二者在在途估计中抵消。至少保留队首缺口这一段。 */
void tcp_cc_duplicate(struct tcp_sock *tsk){
 if(tsk->delivered+1 < tsk->outstanding){ ++tsk->delivered; }
 if(tsk->cc_state == CC_RECOVERY){ return; }
 tsk->cc_state = CC_DISORDER;
 if(++tsk->dup_acks==3 && tsk->retries<3){
  cc_reduce(tsk, 0);
  tcp_retransmit_head(tsk);
  ++tsk->retries;
  tcp_set_retrans_timer(tsk);
 }
}

/* 先从发送队列移除已确认的段，再决定是否立即补发新的队首。 */
static void cc_progress(struct tcp_sock *tsk, u32 ack, u32 count){
 if(tsk->cc_state == CC_RECOVERY){
  if(less_than_32b(ack, tsk->recovery_point) && tsk->outstanding){
   /* 一段为刚补齐的缺口，其他累计确认的段可能已经计入delivered。 */
   u32 old = count ? count-1 : 0;
   tsk->delivered = tsk->delivered>old ? tsk->delivered-old : 0;
   if(tsk->delivered >= tsk->outstanding){ tsk->delivered = tsk->outstanding-1; }
   cc_record(tsk, "PARTIAL");
   tcp_retransmit_head(tsk);
   ++tsk->retries;
   return;
  }
  tsk->cc_state = CC_OPEN;
  tsk->delivered = 0;
  cc_record(tsk, "FULL");
  return;
 }
 tsk->cc_state = CC_OPEN;
 tsk->delivered = 0;
 /* 延迟ACK可能一次确认多段。拥塞避免按当前窗口大小累计整段信用。 */
 for(u32 i=0; i<count; ++i){
  if(tsk->cwnd < tsk->ssthresh){
   ++tsk->cwnd;
   cc_record(tsk, "SS");
  } else if(++tsk->ca_credit >= tsk->cwnd){
   tsk->ca_credit = 0;
   ++tsk->cwnd;
   cc_record(tsk, "CA");
  }
 }
}

/* 发送队列保存拥有独立内存的完整报文，end为右开区间末端。 */
struct sent_packet {
 struct list_head list;
 u32 end;
 int len, payload;
 char data[];
};
static struct list_head timer_list = {&timer_list, &timer_list};

/* 每个活动定时器持有一个Socket引用，防止应用close后对象提前释放。 */
void tcp_set_retrans_timer(struct tcp_sock *tsk){
 tsk->retrans_timer.timeout = tsk->rto;
 if(!tsk->retrans_timer.enable){
  tsk->retrans_timer.type = 1;
  tsk->retrans_timer.enable = 1;
  tsk->ref_cnt++;
  list_add_tail(&tsk->retrans_timer.list, &timer_list);
 }
}
void tcp_unset_retrans_timer(struct tcp_sock *tsk){
 if(tsk->retrans_timer.enable){
  list_delete_entry(&tsk->retrans_timer.list);
  init_list_head(&tsk->retrans_timer.list);
  tsk->retrans_timer.enable = 0;
  free_tcp_sock(tsk);
 }
}

/* 入队必须发生在首次发送之前；只在原队列为空时启动计时。 */
void tcp_queue_sent(struct tcp_sock *tsk, const char *packet, int len){
 struct sent_packet *entry = malloc(sizeof(*entry)+len);
 if(!entry){ abort(); }
 int empty = list_empty(&tsk->send_buf);
 entry->len = len;
 /* SYN和FIN占用序号，但不参与数据窗口增长。 */
 entry->payload = len>ETHER_HDR_SIZE+IP_BASE_HDR_SIZE+TCP_BASE_HDR_SIZE;
 if(entry->payload){
  if(!tsk->trace_start){ cc_record(tsk, "INIT"); }
  ++tsk->outstanding;
 }
 entry->end = tsk->snd_nxt;
 memcpy(entry->data, packet, len);
 list_add_tail(&entry->list, &tsk->send_buf);
 if(empty){
  tsk->rto = TCP_RETRANS_INTERVAL_INITIAL;
  tsk->retries = 0;
  tcp_set_retrans_timer(tsk);
 }
}

/* ACK只释放已被累计确认的副本；部分ACK保留段并裁掉已确认前缀。 */
void tcp_ack_sent(struct tcp_sock *tsk, u32 ack){
 u32 count = 0;
 int had_data = tsk->outstanding!=0;
 struct sent_packet *entry, *next;
 list_for_each_entry_safe(entry, next, &tsk->send_buf, list){
  if(less_or_equal_32b(entry->end, ack)){
   if(entry->payload){ ++count; --tsk->outstanding; }
   list_delete_entry(&entry->list);
   free(entry);
  }
  else {
   struct iphdr *ip = packet_to_ip_hdr(entry->data);
   struct tcphdr *tcp = (struct tcphdr *)((char *)ip+IP_BASE_HDR_SIZE);
   u32 seq = ntohl(tcp->seq);
   if(greater_than_32b(ack, seq) && !(tcp->flags&(TCP_SYN|TCP_FIN))){
    int cut = ack-seq;
    int hdr = ETHER_HDR_SIZE+IP_BASE_HDR_SIZE+TCP_BASE_HDR_SIZE;
    memmove(entry->data+hdr, entry->data+hdr+cut, entry->len-hdr-cut);
    entry->len -= cut;
    tcp->seq = htonl(ack);
    ip->tot_len = htons(entry->len-ETHER_HDR_SIZE);
   }
   break;
  }
 }
 tsk->rto = TCP_RETRANS_INTERVAL_INITIAL;
 tsk->retries = 0;
 tsk->dup_acks = 0;
 if(had_data){ cc_progress(tsk, ack, count); }
 if(list_empty(&tsk->send_buf)){ tcp_unset_retrans_timer(tsk); }
 else { tcp_set_retrans_timer(tsk); }
}

/* 重发只复制队首，不调用首次发送函数，不推进snd_nxt或重复入队。 */
void tcp_retransmit_head(struct tcp_sock *tsk){
 if(list_empty(&tsk->send_buf)){ return; }
 struct sent_packet *entry = list_entry(tsk->send_buf.next, struct sent_packet, list);
 char *packet = malloc(entry->len);
 if(!packet){ return; }
 memcpy(packet, entry->data, entry->len);
 struct iphdr *ip = packet_to_ip_hdr(packet);
 struct tcphdr *tcp = (struct tcphdr *)((char *)ip+IP_BASE_HDR_SIZE);
 /* ACK与窗口可能已经变化，不能直接发送副本中的旧确认信息。 */
 if(tcp->flags&TCP_ACK){ tcp->ack = htonl(tsk->rcv_nxt); }
 tcp->rwnd = htons(tsk->rcv_wnd);
 tcp->checksum = tcp_checksum(ip, tcp);
 ip->checksum = ip_checksum(ip);
 ip_send_packet(packet, entry->len);
}

/* 丢失开窗通知时发送窗口左边界外的旧字节，诱使对端重发当前ACK。 */
static void tcp_probe_window(struct tcp_sock *tsk){
 u32 saved = tsk->snd_nxt;
 int len = ETHER_HDR_SIZE+IP_BASE_HDR_SIZE+TCP_BASE_HDR_SIZE+1;
 char *packet = calloc(1, len);
 if(!packet){ return; }
 struct iphdr *ip = packet_to_ip_hdr(packet);
 struct tcphdr *tcp = (struct tcphdr *)((char *)ip+IP_BASE_HDR_SIZE);
 ip_init_hdr(ip, tsk->sk_sip, tsk->sk_dip, len-ETHER_HDR_SIZE, IPPROTO_TCP);
 tcp->sport = htons(tsk->sk_sport); tcp->dport = htons(tsk->sk_dport);
 tcp->seq = htonl(saved-1); tcp->ack = htonl(tsk->rcv_nxt);
 tcp->off = TCP_HDR_OFFSET; tcp->flags = TCP_ACK; tcp->rwnd = htons(tsk->rcv_wnd);
 tcp->checksum = tcp_checksum(ip, tcp);
 ip_send_packet(packet, len);
}

void tcp_scan_timer_list(){
 pthread_mutex_lock(&tcp_lock);
 struct tcp_timer *timer, *next;
 list_for_each_entry_safe(timer, next, &timer_list, list){
  timer->timeout -= TCP_TIMER_SCAN_INTERVAL;
  if(timer->timeout > 0){ continue; }
  struct tcp_sock *tsk = timer->type ? retranstimer_to_tcp_sock(timer) : timewait_to_tcp_sock(timer);
  /* 扫描期间持临时引用，允许finish摘除其他所有者。 */
  tsk->ref_cnt++;
  if(timer->type == 0){
   list_delete_entry(&timer->list); init_list_head(&timer->list);
   timer->enable = 0;
   tcp_finish(tsk);
   free_tcp_sock(tsk);
  }
  else if(list_empty(&tsk->send_buf)){
   if(tsk->snd_wnd==0 && (tsk->state==TCP_ESTABLISHED || tsk->state==TCP_CLOSE_WAIT)){
    tcp_probe_window(tsk);
    timer->timeout = TCP_RETRANS_INTERVAL_INITIAL;
   }
   else { tcp_unset_retrans_timer(tsk); }
  }
  else if(tsk->retries >= 3){
   /* 三次重传仍未确认：通知对端复位，并唤醒所有本地等待者。 */
   tcp_send_control_packet(tsk, TCP_RST|TCP_ACK);
   tcp_finish(tsk);
  }
  else {
   if(tsk->outstanding){ cc_reduce(tsk, 1); }
   tcp_retransmit_head(tsk);
   tsk->retries++;
   tsk->rto *= 2;
   timer->timeout = tsk->rto;
  }
  free_tcp_sock(tsk);
 }
 pthread_mutex_unlock(&tcp_lock);
}

void tcp_set_timewait_timer(struct tcp_sock *tsk){
 tsk->timewait.timeout = TCP_TIMEWAIT_TIMEOUT;
 if(!tsk->timewait.enable){
  tsk->timewait.type = 0;
  tsk->timewait.enable = 1;
  tsk->ref_cnt++;
  list_add_tail(&tsk->timewait.list, &timer_list);
 }
}

void *tcp_timer_thread(void *arg){
 while(1){
  usleep(TCP_TIMER_SCAN_INTERVAL);
  tcp_scan_timer_list();
 }
 return NULL;
}

/* 两类队列节点都以list开头；统一释放未交付副本。调用者持锁。 */
void tcp_clear_queues(struct tcp_sock *tsk){
 struct list_head *heads[] = {&tsk->send_buf, &tsk->rcv_ofo_buf};
 for(int i=0; i<2; ++i){
  while(!list_empty(heads[i])){
   struct list_head *node = heads[i]->next;
   list_delete_entry(node);
   free(node);
  }
 }
}
