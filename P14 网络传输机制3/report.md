# 网络传输机制实验三报告

张晨轩 2024K8009929011

## 1 实验题目与目的

本实验在前一次文件传输的基础上，实现丢包环境下的TCP可靠传输。两端分别采用C协议栈或Linux系统TCP，考察约4MiB的文件能否在2%的丢包条件下于20秒之内完整送达，同时检查连接的建立与关闭过程。

## 2 实验原理

### 2.1 累计确认与发送副本

仅有序号与窗口尚不足以保证可靠传输。数据段可能丢失，ACK也可能丢失，因此报文发出之后不能立即丢弃其副本。程序把尚未确认的数据、SYN与FIN保存在发送队列之中，收到新的累计ACK之后，再将序号区间已全部确认的节点从队列中移除；若某个ACK只确认某一段的前半部分，则裁剪掉已确认的前缀，保留尚未确认的后缀，以备后续重传。

ACK字段表示接收方下一次期望收到的序号。若后面的段先行到达，ACK仍然指向前面的缺口；接收方会把这些乱序段缓存起来，待缺口补齐之后再连续交付。重传的段沿用原来的序号，不能再次推进snd_nxt，否则接收方会将其当作新的字节。

### 2.2 超时与快速重传

每个连接维护一个重传定时器。首次发送尚未确认的报文时，启动200毫秒的定时器；新的ACK推进snd_una之后，将间隔恢复为200毫秒，若队列已经为空则关闭定时器。超时之后仅重传最早那个尚未确认的段，并把等待间隔翻倍。

经过三次重传仍未得到确认，则在下一次超时之际发送RST并清理连接。扫描线程每隔10毫秒检查一次定时器。连续收到三个符合条件的重复ACK，也可以提前触发一次队首重传，该次重传同样计入重传次数。

### 2.3 握手、挥手与窗口更新

SYN与FIN同样可能丢失，因此也需要保存副本并加以重传。被动端收到重复的SYN时，会重发原来的SYN|ACK，不重复建立子连接；主动端在连接建立之后若再次收到同一个SYN|ACK，则再次回复ACK。重复的FIN需要回复ACK，但不能重复增加rcv_nxt，也不能重复交付EOF。

如果接收方的开窗通知丢失，而发送方已经没有在途数据，此时若单纯等待新的ACK，双方可能陷入长时间的相互等待。针对这种情况，程序以旧序号发送一个窗口探测字节，促使对端回复当前的窗口大小。

## 3 程序实现

### 3.1 ACK推进与发送队列回收

实现沿用原有的send_buf链表，每个节点保存一份独立的完整报文副本，以及长度与右开区间的末端序号。下述函数在新的累计ACK到达之后回收发送队列，并同时处理部分确认的情况。

```c
void tcp_ack_sent(struct tcp_sock *tsk, u32 ack){
 struct sent_packet *entry, *next;
 list_for_each_entry_safe(entry, next, &tsk->send_buf, list){
  if(less_or_equal_32b(entry->end, ack)){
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
 if(list_empty(&tsk->send_buf)){ tcp_unset_retrans_timer(tsk); }
 else { tcp_set_retrans_timer(tsk); }
}
```

### 3.2 队首重传

首次发送会推进snd_nxt，并保存报文副本；重传时则直接复制队首报文，再交由原有的IP发送路径发出。由于连接中的ACK与接收窗口可能已经变化，重传之前需要更新这两个字段，并重新计算校验和。

```c
void tcp_retransmit_head(struct tcp_sock *tsk){
 if(list_empty(&tsk->send_buf)){ return; }
 struct sent_packet *entry = list_entry(tsk->send_buf.next, struct sent_packet, list);
 char *packet = malloc(entry->len);
 if(!packet){ return; }
 memcpy(packet, entry->data, entry->len);
 struct iphdr *ip = packet_to_ip_hdr(packet);
 struct tcphdr *tcp = (struct tcphdr *)((char *)ip+IP_BASE_HDR_SIZE);
 if(tcp->flags&TCP_ACK){ tcp->ack = htonl(tsk->rcv_nxt); }
 tcp->rwnd = htons(tsk->rcv_wnd);
 tcp->checksum = tcp_checksum(ip, tcp);
 ip->checksum = ip_checksum(ip);
 ip_send_packet(packet, entry->len);
}
```

### 3.3 重传定时器

定时器与应用线程、收包线程共用同一把TCP锁。处于活动状态的定时器持有Socket引用，扫描期间还会额外持有一个临时引用，以避免应用已经close之后，重传或清理过程访问到已被释放的对象。完整的扫描函数如下，其中也处理原有的TIME_WAIT定时器与零窗口探测。

接收端改用rcv_ofo_buf链表，按序号排列乱序段，裁掉位于窗口之外的部分，并在缺口补齐之后把连续的前缀移入环形缓冲区。对于重复或者被其他段覆盖的内容，只保留一次的交付效果。应用仍然先读取已有的数据，只有当缓冲区读空且FIN已经按序到达时，才会得到EOF。

```c
void tcp_scan_timer_list(){
 pthread_mutex_lock(&tcp_lock);
 struct tcp_timer *timer, *next;
 list_for_each_entry_safe(timer, next, &timer_list, list){
  timer->timeout -= TCP_TIMER_SCAN_INTERVAL;
  if(timer->timeout > 0){ continue; }
  struct tcp_sock *tsk = timer->type ? retranstimer_to_tcp_sock(timer) : timewait_to_tcp_sock(timer);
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
   tcp_send_control_packet(tsk, TCP_RST|TCP_ACK);
   tcp_finish(tsk);
  }
  else {
   tcp_retransmit_head(tsk);
   tsk->retries++;
   tsk->rto *= 2;
   timer->timeout = tsk->rto;
  }
  free_tcp_sock(tsk);
 }
 pthread_mutex_unlock(&tcp_lock);
}
```

## 4 实验流程与结果

### 4.1 编译与环境配置

实验拓扑为h1—s1—h2，在h1—s1链路上设置delay=10ms与loss=2。h1的地址为10.0.0.1/24，监听10001端口；h2的地址为10.0.0.2/24，作为客户端。本地实验则采用h1与h2直接相连的方式，在两端出口分别设置10毫秒的延迟与2%的随机丢包，即每个方向各经过一次丢包队列。

```bash
make -C tcp_stack
sudo python3 tests/lab_test.py --output test-results/final
python3 tests/check_pcaps.py test-results/final
```

![](./evidence/1.jpg)

![](./evidence/1-2.jpg)

### 4.2 三种文件传输组合

本地以固定种子生成4194304字节的二进制文件，三组测试的输入相同。计时自启动客户端之前开始，至观察到完整的输出文件为止，其中包含握手与传输，不包含随后等待关闭以及TIME_WAIT退出的时间。

| 服务端 | 客户端 | 接收字节数 | 传输耗时/s | 逐字节比较 | 20秒要求 |
| --- | --- | --- | --- | --- | --- |
| C | C | 4194304 | 3.0799 | 完全一致 | 满足 |
| C | Python | 4194304 | 11.6217 | 完全一致 | 满足 |
| Python | C | 4194304 | 3.5217 | 完全一致 | 满足 |

三组源文件与输出文件的SHA256均为：

```text
8ce2b17106b9123ce9a6a52194eb93ad909f09fc562ccc025cd6574ee9a4bc82
```

文件传输之后的关闭状态检查均告通过，运行C协议栈的进程在检查时未出现异常退出，其标准输出为空。

![](./evidence/2.jpg)

![](./evidence/3-1.jpg)

![3-2](./evidence/3-2.jpg)

![3-3](./evidence/3-3.jpg)

### 4.3 丢包与抓包核验

在三组tc统计中，h1/h2出口的丢包计数分别为63/60、180/87与32/54，说明链路上确实发生了丢包。

三份最终抓包中分别包含6234、16621与4842条TCP记录，独立的IPv4与TCP校验和检查均通过。按客户端数据序号合并区间并排除重叠之后，三组有效载荷的覆盖范围均为4194304字节，采集端的丢包计数均为0。

![](./evidence/4-1.jpg)

![](./evidence/4-2.jpg)

### 4.4 确定性边界测试

2%的随机丢包并不能保证每一轮都会丢失SYN或FIN，因此另外用合成报文来推进状态机与定时器。共有13组测试通过，覆盖原有的关闭状态、乱序与重复交付、EOF以及校验和，此外还覆盖以下重传路径：

- SYN丢失后的重传、序号不重复推进、指数退避及三次重传后复位。
- 部分ACK裁剪队首、累计ACK清空发送队列与关闭定时器。
- 重复SYN与重复SYN|ACK的处理。
- FIN重传、最终ACK到达后的资源释放。
- 丢失窗口更新后的探测、三个重复ACK触发重传及次数计数。

![](./evidence/5.jpg)

### 4.5 OJ评测

![](./evidence/oj.jpg)

## 5 问题定位与分析

### 5.1 重传必须与首次发送分开

原有的发送函数会增加snd_nxt，若直接调用该函数重传旧报文，序号就会再次前进。因此首次发送时需要保存副本，重传时只复制副本并重新发送，不再重复入队。对应的单元测试会检查重传报文仍使用原序号，并且snd_nxt保持不变。当ACK只确认前缀时，同样不能删掉整个段，否则未确认的后缀将失去可供重传的副本。

### 5.2 缺少确认不一定代表数据没到

当数据已经到达而ACK丢失时，发送方仍可能超时重传。接收方必须识别出重复的部分并再次确认，同时不能将其重复写入文件。同样，握手过程中末次ACK丢失时，主动端可能已经进入ESTABLISHED，而被动端仍停留在SYN_RECV；此时重复的SYN|ACK应当触发再次确认，而不是重新开始握手。将数据重传与状态迁移分开处理之后，这些路径便可以复用同一套序号规则。

## 6 实验结论与体会

本实验在P13字节流传输的基础上，补充了发送队列、超时重传、指数退避与乱序段链表，并处理了握手、挥手与窗口更新丢失之后的恢复问题。

本次实验进一步表明，收到重复数据并不一定意味着程序出错，也可能是ACK丢失之后的正常恢复；真正需要保证的，是应用最终只看到一次、且顺序正确的字节流。
