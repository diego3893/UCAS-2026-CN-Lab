# 网络传输机制实验二报告

张晨轩 2024K8009929011

## 1 实验题目与目的

本实验是在前一次TCP连接管理的基础上展开的，在其中实现无丢包环境下的数据发送、接收与流量控制。实验分为短消息echo与大文件传输两部分，分别检查两端都运行本实验协议栈、以及一端使用Linux系统TCP时能否正确通信。echo与文件传输共用同一套协议栈，只是应用层的处理方式有所区别。

## 2 实验原理

### 2.1 字节流与序号

TCP所提供的是字节流，因此一次write并不一定对应一次read。发送出去的数据有可能被分成多个报文，接收应用也可能要分多次才能取完。所以序号是按字节递增的，ACK所表示的是接下来期望收到的那个字节，而不是确认了第几个报文。

程序使用snd_una记录尚未确认数据的起点，用snd_nxt记录下一次发送的序号，两者之差就是已经发送、但尚未得到确认的字节数。SYN与FIN各自占用一个序号，纯ACK则不占用序号；只有当FIN之前的数据已经被连续收到之后，FIN才能作为流结束的标志交给应用。

### 2.2 滑动窗口与流量控制

发送方还能继续发送的字节数，按下面的关系来计算：

```text
未确认字节数 = snd_nxt - snd_una
可发送字节数 = 对端通告窗口 - 未确认字节数
```

在没有发送额度的时候，应用线程会把锁释放掉，并等待ACK或者窗口更新，不能持有锁去阻止收包线程处理回复。单个数据段最多携带1460字节，这个数目对应1500字节的MTU减去20字节IPv4头与20字节TCP头；收尾的那个数据段还要同时受剩余数据长度与窗口额度的限制。

### 2.3 接收缓冲与EOF

接收端使用一个可以存放65535字节的环形缓冲区，由收包线程写入、应用线程读取，共享状态由TCP锁来保护。窗口之内尚未连续的数据先按序号暂存起来，等收到缺失的部分之后，才把连续的字节放入环形缓冲区并推进rcv_nxt；重复的部分不会重复交付。

应用把数据读走之后，缓冲区腾出了空间，接收端就需要主动发送窗口更新。尤其是在窗口已经降为0的时候，如果不再去通知发送方，双方就可能一直等下去。收到FIN之后同样不能让read直接返回0，而应当先把缓冲区当中已有的数据读完，然后再返回EOF，以免文件尾部被遗漏。

## 3 程序实现

### 3.1 阻塞读取与窗口更新

下面给出的是 `tcp_sock_read` 的完整实现。应用有可能读到少于请求长度的数据；缓冲区为空的时候，调用会等待接收通知，等到流结束、并且剩余内容也读完，才返回0。数据读出之后，再根据剩余的空间更新窗口。

```c
int tcp_sock_read(struct tcp_sock *tsk, char *buf, int len){
	if(len <= 0){ return 0; }
	pthread_mutex_lock(&tcp_lock);
	while(ring_buffer_empty(tsk->rcv_buf) && !tsk->rx_eof && tsk->state!=TCP_CLOSED){
		pthread_mutex_unlock(&tcp_lock);
		sleep_on(tsk->wait_recv);
		pthread_mutex_lock(&tcp_lock);
	}
	int count = read_ring_buffer(tsk->rcv_buf, buf, len);
	if(count > 0){
		tsk->rcv_wnd = ring_buffer_free(tsk->rcv_buf);
		tcp_send_control_packet(tsk, TCP_ACK);
	}
	else if(!tsk->rx_eof){ count = -1; }
	pthread_mutex_unlock(&tcp_lock);
	return count;
}
```

### 3.2 按窗口分段发送

下面给出的是 `tcp_sock_write` 的完整实现。该函数依据未确认字节数与对端窗口算出可用额度，再把数据分成不超过1460字节的段，交给原有的IP发送路径。应用层的write_all循环负责处理短写，以保证整块数据都被交给协议栈。

```c
int tcp_sock_write(struct tcp_sock *tsk, char *buf, int len){
	if(len <= 0){ return 0; }
	int sent = 0;
	pthread_mutex_lock(&tcp_lock);
	while(sent < len){
		while((tsk->state==TCP_ESTABLISHED || tsk->state==TCP_CLOSE_WAIT) &&
			tsk->snd_nxt-tsk->snd_una>=tsk->snd_wnd){
			pthread_mutex_unlock(&tcp_lock);
			sleep_on(tsk->wait_send);
			pthread_mutex_lock(&tcp_lock);
		}
		if(tsk->state!=TCP_ESTABLISHED && tsk->state!=TCP_CLOSE_WAIT){ break; }
		u32 credit = tsk->snd_wnd-(tsk->snd_nxt-tsk->snd_una);
		int count = len-sent;
		if(count > 1460){ count = 1460; }
		if((u32)count > credit){ count = credit; }
		int size = ETHER_HDR_SIZE+IP_BASE_HDR_SIZE+TCP_BASE_HDR_SIZE+count;
		char *packet = malloc(size);
		if(!packet){ break; }
		memcpy(packet+ETHER_HDR_SIZE+IP_BASE_HDR_SIZE+TCP_BASE_HDR_SIZE, buf+sent, count);
		tcp_send_packet(tsk, packet, size);
		sent += count;
	}
	pthread_mutex_unlock(&tcp_lock);
	return sent ? sent : -1;
}
```

### 3.3 两种应用

| 版本 | 客户端 | 服务端 |
| --- | --- | --- |
| echo | 发送10轮字符串，每轮累计读取完整回复并核对 | 每次读取后添加精确前缀 `server echoes: ` 再返回，冒号后有空格 |
| 文件 | 按块读取client-input.dat，发送完毕后关闭连接 | 循环读取并写入server-output.dat，读到EOF后关闭文件与连接 |

两个版本都保留了 `void *tcp_client(void *arg)` 与 `void *tcp_server(void *arg)` 的函数签名，命令行的格式也保持为server加端口、client加服务器IP及端口。

## 4 实验流程与结果

### 4.1 编译与测试拓扑

本地环境使用WSL Ubuntu-24.04、GCC与Mininet。两台主机直接相连，h1的地址为10.0.0.1/24，h2的地址为10.0.0.2/24；链路的单向延迟为10毫秒，没有设置随机丢包。由h1监听10001端口，h2则主动发起连接。

```bash
make -C echo
make -C file
sudo python3 tests/lab_test.py --output test-results/verified-final
```

脚本会依次检查两个应用的三种组合。下文当中，cc表示C服务端与C客户端，cp表示C服务端与Python客户端，pc则表示Python服务端与C客户端。

![](./evidence/1.jpg)

### 4.2 短消息echo

C客户端每一轮发出63字节的字符串，然后等待由15字节前缀加上原文所组成的78字节回复。十轮结果逐条比对。

| 服务端 | 客户端 | 正确回复次数 | 结果 |
| --- | --- | --- | --- |
| C | C | 10 | 与预期字符串逐条一致 |
| C | Python | 10 | 与预期字符串逐条一致 |
| Python | C | 10 | 与预期字符串逐条一致 |

![](./evidence/2-1.jpg)

![](./evidence/2-2.jpg)

![](./evidence/2-3.jpg)

### 4.3 大文件传输

本地用固定的种子生成一个4194304字节的伪随机二进制文件，其中包含0字节。三组测试使用相同的输入，接收之后既做逐字节比较，也核对文件的长度与SHA256。计时从启动客户端之前开始，到观察到完整的输出文件为止；其中包含握手与文件的收发，但不包含等待TIME_WAIT退出的额外时间。

| 服务端 | 客户端 | 接收字节数 | 本轮耗时/s | 字节比较 | 10秒要求 |
| --- | --- | --- | --- | --- | --- |
| C | C | 4194304 | 1.5356 | 完全一致 | 满足 |
| C | Python | 4194304 | 1.6726 | 完全一致 | 满足 |
| Python | C | 4194304 | 1.5381 | 完全一致 | 满足 |

三组源文件与接收文件的SHA256均如下：

```text
f1ad811f2cd37fcf64877af0c68b32f46a80bbe271f9e931f76fca02a1a49d26
```

![](./evidence/3-1.jpg)

![](./evidence/3-2.jpg)

![](./evidence/3-3.jpg)

![](./evidence/3-4.jpg)

### 4.4 抓包与边界检查

六份抓包都用独立的网络字节序算法检查了IPv4与TCP校验和，结果全部通过。三组文件抓包中TCP载荷的总数均为4194304字节；C/C以及C服务端、Python客户端这两种场景各观察到一次零窗口通告，Python服务端、C客户端的场景则没有观察到零窗口通告。tcpdump的六份日志都显示，采集端的丢包数为0。

在窗口变化的截图当中，第95号报文由接收方10.0.0.1通告Win=0，第96、97号报文分别把窗口更新为32768与65535字节，第98号及其后的报文则显示发送方10.0.0.2在继续发送数据。这说明接收端在读取缓冲区之后能够重新开放窗口，发送端也能随之恢复发送，最终文件完整到达。

此外还用合成报文验证了关闭状态与引用释放、乱序缓存、重复数据、部分读取、接收缓冲区填满之后重新开窗、数据与FIN同包、读完剩余数据再返回EOF，以及奇数尾字节所引入的校验和进位。补充测试的退出码为0，六组测试都显示为PASS。

![](./evidence/4-1.jpg)

![](./evidence/4-2.jpg)

![](./evidence/5.jpg)

### 4.5 OJ评测

echo与文件传输这两个OJ实验都显示为通过，各自的三个测试项目均为Pass，合计通过六项测试。

![](./evidence/oj_echo.jpg)

![](./evidence/oj_file.jpg)

## 5 问题定位与分析

### 5.1 C端自洽不等于能够与Linux互通

在初次进行的文件测试当中，C/C以及Python发送给C都能完成，但C发送给Linux时却在约1.3MiB处停住了。抓包显示Linux在反复确认同一个序号，而对应的645字节数据段校验和不正确，这说明问题并不在文件名或者服务端未启动，而是接收端不接受这一段数据。

检查原始的校验和函数时发现，该函数先回卷进位，直到末尾才把奇数长度报文的尾字节加入求和；如果这一步又产生了进位，就不会再继续回卷。两端使用同一个错误算法的时候，错误有可能被共同接受，因此短消息与C/C测试都没有暴露问题。改为先累加全部字节、再统一回卷之后，三组文件测试均通过。核心实现如下：

```c
static inline u16 checksum(u16 *buf, int nbytes, u32 sum)
{
	const unsigned char *bytes = (const unsigned char *)buf;
	for(int i=0; i<nbytes/2; ++i){
		u16 word;
		memcpy(&word, bytes+2*i, sizeof(word));
		sum += word;
	}
	if(nbytes%2){
		u16 tail = 0;
		memcpy(&tail, bytes+nbytes-1, 1);
		sum += tail;
	}
	while(sum >> 16){ sum = (sum&0xffff)+(sum>>16); }
	return (u16)~sum;
}
```

补充测试还加入了由0xff、0xff、0x01这三个字节构成的例子，独立预期的网络序校验和值为0xfeff，专门用来检查尾字节所引入的进位。

### 5.2 窗口恢复与文件结束需要分开处理

发送窗口不能直接理解为“还能发这么多”，必须先把在途未确认的数据扣除掉。接收端读走数据之后同样需要主动更新窗口，否则窗口降到0之后，发送方没有新的数据可发，接收方也没有新的报文可以确认，双方就可能形成等待。

文件尾部则是另一个问题。FIN只能说明后面不会再有新的字节，已经放入接收缓冲的数据不能因此丢弃。所以read会先把缓冲的内容返回，等缓冲为空、并且FIN已经按序到达，才返回0。补充测试把尾字节与FIN放在同一段之中，再分多次读取，以检查收尾的那个字节是否被保留。

## 6 实验结论与体会

本实验在连接管理之上完成了TCP字节流的收发、按对端窗口控制发送，以及应用读取之后的窗口更新。echo的三种组合都得到了10次正确回复，三种4194304字节的文件传输均在本轮10秒的限制之内完成，源文件与接收文件完全一致。

前一实验主要关心的是SYN、ACK与FIN所带来的状态迁移，而这次则需要把同一套序号规则落实到每一个数据字节上。经过与Linux的互通验证，本实验对一点有了更为明确的认识：两份程序能够互相通信仍然不够，还需要用独立的实现去验证报文的格式与校验算法。
