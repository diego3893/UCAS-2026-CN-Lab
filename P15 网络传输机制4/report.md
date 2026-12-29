# 网络传输机制实验四报告

张晨轩 2024K8009929011

## 1 实验题目与目的

本次实验在前一次可靠传输实验的基础上实现TCP NewReno拥塞控制。在链路存在2%随机丢包的条件下，由客户端h2向服务端h1发送4MiB的文件，检查文件内容是否一致，并记录发送端拥塞窗口随时间的变化。

## 2 实验原理

### 2.1 发送窗口

接收窗口反映接收端尚可接收的数据量，拥塞窗口则反映发送端允许同时在网络中传输的数据量；即便接收端有足够的缓存，发送端也可能因网络拥塞而需要减小发送量。

本实验中，接收窗口按字节计算，拥塞窗口则按数据段计算。每次发送之前，程序先检查未确认的字节数是否达到对端通告的窗口，再检查估计的在途段数是否达到拥塞窗口；两项检查均通过之后，单次最多发送1460字节，并且不能超过接收窗口的剩余空间。

### 2.2 慢启动与拥塞避免

初始拥塞窗口为1段，慢启动门限为32段。慢启动阶段每完整确认一个数据段，窗口便增加1段；若没有丢包且发送端始终有数据，则一个RTT内确认的段数大致等于原来的窗口大小，窗口也就近似翻倍。

窗口达到门限之后进入拥塞避免阶段，此时每累计确认一个窗口的数据，窗口才增加1段；如此既能继续尝试提高发送速率，又能减缓窗口的增长。

### 2.3 快重传与快恢复

收到3个重复ACK之后，发送端重传第一个未确认的数据段，将门限设为原窗口的一半，最低为2段，并将窗口调整为新门限；与此同时，记录下一次发送新数据所用的序号，作为本轮的恢复边界。

如果累计确认号有所前进但仍小于恢复边界，说明此前发送的数据之中还存在缺口，发送端立即重传新的队首，并保持当前窗口；确认号达到或越过恢复边界之时，才退出快速恢复。若重传定时器超时，发送端则将窗口降至1段，从慢启动重新开始。

## 3 程序实现

### 3.1 在途数据段统计

程序在发送队列之中区分了携带数据的报文与只携带SYN、FIN的控制报文。首次发送数据时增加未确认段数，累计ACK完整确认一段后再减去一段；重传时沿用原有的副本，以免把同一段计算两次。

连续收到重复ACK时，一部分乱序段可能已经到达接收端，程序借助 `delivered` 估计这部分段数，并在计算在途段数时将其扣除；对于部分ACK，则需要同时调整未确认段数与已经计入 `delivered` 的段数，以免出现重复扣减。

### 3.2 窗口调整

以下为 `tcp_timer.c` 之中的减窗函数。快重传与超时重传均会更新门限，但两者恢复发送时所用的窗口并不相同。

```c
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
```

### 3.3 累计确认处理

`tcp_ack_sent` 先清理已确认的发送副本，再调用以下函数，如此在遇到部分ACK时，重传的队首正好对应下一个缺口。拥塞避免阶段以整数计数器累计已确认段数，以免直接进行整数除法时将窗口增量截断为0。

```c
static void cc_progress(struct tcp_sock *tsk, u32 ack, u32 count){
 if(tsk->cc_state == CC_RECOVERY){
  if(less_than_32b(ack, tsk->recovery_point) && tsk->outstanding){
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
```

## 4 实验流程与结果

### 4.1 实验拓扑与文件传输

实验按照课件搭建h1—s1—h2拓扑，在h1与s1之间的链路上配置10ms时延和2%随机丢包，s1与h2之间则不额外设置时延与丢包；h1的IP地址为10.0.0.1，h2的IP地址为10.0.0.2。

```bash
make -C tcp_stack
sudo python3 tests/lab_test.py --output test-results/formal
cat test-results/formal/file-cc/qdisc.txt
```

测试脚本关闭两端的网卡卸载功能，并过滤内核所产生的TCP复位报文；h1先执行 `./tcp_stack server 10001` ，h2再执行 `./tcp_stack client 10.0.0.1 10001` 。脚本自启动客户端之时开始计时，直至服务端输出文件达到预期大小，随后比较文件内容并检查连接关闭状态。

两个方向的netem队列均设置了10ms时延与2%丢包率；其中h1发往s1的方向丢弃66个报文，s1发往h1的方向丢弃47个报文。传输完成之后，双方正常关闭连接。

```text
TRANSFER file-cc: 4194304 bytes, 6.1467s, SHA256=56f0b8de4c06a80a6e9be446736040779fc24b4c3cda1a45aa12687939aef651
PASS file-cc: transfer and closure verified
1 scenarios passed
```

### 4.2 文件完整性

```bash
cd test-results/formal/file-cc
wc -c client/client-input.dat server/server-output.dat
md5sum client/client-input.dat server/server-output.dat
cmp client/client-input.dat server/server-output.dat && echo "Files are identical"
```

以下为本次运行的文件校验结果。

| 检查项目 | 本次Mininet实测结果 |
| --- | --- |
| 传输耗时 | 6.1467s |
| 输入、输出文件大小 | 均为4194304字节 |
| 输入文件MD5 | c7aaefe9044bba3fd421a14fffd24c4c |
| 输出文件MD5 | c7aaefe9044bba3fd421a14fffd24c4c |
| 逐字节比较 | 完全一致 |

### 4.3 拥塞窗口变化

计时以h2首次发送数据的时间为起点，使用单调时钟记录每次窗口调整的时间、窗口大小与慢启动门限；图中横轴为时间，单位为秒，纵轴为拥塞窗口，单位为数据段，其中红点表示快重传，紫色方块表示超时重传。

![图1 h2拥塞窗口随时间的变化](evidence/cwnd.svg)

窗口从1段开始增长，在0.102584s达到初始门限32段；0.122426s发生第一次快重传，窗口由32段降至16段。随后两次部分ACK的确认号分别为1725618713和1725641261，均小于恢复边界1725652941，因此发送端连续补发了两个缺口，窗口保持16段；直至0.183394s，确认号推进至1725674029，发送端才退出本轮快恢复。

本轮窗口峰值为36段，共记录37次快重传与10次部分ACK触发的补发，期间未发生超时重传。h2端的抓包共包含6528条TCP记录，其中47条数据记录的序号与长度均与先前报文相同，与上述两类重传次数之和一致；去重之后有效载荷覆盖4194304字节，校验和检查通过。

### 4.4 快恢复与超时测试

为了单独验证同一窗口中出现多个缺口的情形，测试程序之中构造了确定的ACK序列，每段只携带1字节，以便直接对照序号；以下结果来自协议栈单元测试。

| 测试过程 | 实际结果 |
| --- | --- |
| 初始门限设为4段，依次确认1段、2段 | 窗口由1增至2，再增至4 |
| 进入拥塞避免后先确认3段，再确认1段 | 前3段确认后窗口仍为4，随后增至5 |
| 窗口为8段，连续收到3个重复ACK，确认号为107 | 窗口降至4，重传序号107，恢复边界为115 |
| 恢复期间又发送2段，收到确认号111 | 重传序号111，窗口保持4 |
| 收到确认号115 | 退出快恢复，仍有2个新段未确认 |
| 剩余数据超时 | 窗口降为1，重传序号115 |

17项测试全部通过，以下摘录末尾4项结果，其中超时由测试程序主动触发。

```text
PASS slow start 1->2->4, congestion avoidance 4->5
PASS fast recovery 8->4, partial ACK 111, full ACK 115 with two newer segments
PASS RTO 4->1 and restart
PASS simulated 2% loss, 115 dropped, 4194304 bytes identical
```

此外，实验以内存队列连接两个已建立连接的TCP端点，对两个方向的报文按2%的概率模拟丢包；在固定种子之下共丢弃115个报文，接收端交付的4194304字节与原始数据逐字节一致。

## 5 实验分析与调试

### 5.1 为什么要保存恢复边界

在快恢复测试中，进入恢复时下一段的序号为115，恢复过程中又发送了2段，下一段的序号随之变为117。如果直接用当前的发送序号判断恢复是否结束，则在收到确认号115时仍会将该确认当作部分ACK，导致序号115被提前重传；记录进入快恢复时的边界之后，便可以把原窗口中的丢包与后来发送的数据区分开来。

### 5.2 为什么不能只统计ACK个数

调试窗口增长时，测试中令一个ACK一次确认2段，检查窗口能否由2增长到4。一个累计ACK可能确认多个数据段，也可能只确认某段的一部分；若每收到一个新ACK就固定增加1段窗口，增长速度便会受接收端确认方式的影响，因此在回收发送队列时统计完整确认的段数，部分确认的报文只裁掉已确认的前缀。

## 6 实验总结

在2%随机丢包的链路上，发送端通过快重传与快恢复完成了4MiB文件的传输，接收文件与原文件完全一致。前一次实验解决了数据丢失之后如何补发的问题，本次实验则进一步限制了发送端可以同时发送的数据量；通过构造不同的确认序列可以发现，快恢复之中最重要的是区分本轮尚未补齐的缺口和新发送的数据，如此既能在部分ACK到达时及时重传，又能避免同一轮恢复反复减窗。
