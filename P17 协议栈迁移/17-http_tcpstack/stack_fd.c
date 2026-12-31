#include "tcp_sock.h"
#include "stack_fd.h"

/* 用户态描述符与内核文件描述符分开管理。监听线程独占监听描述符，
 * accept后将子描述符移交唯一工作线程，只有所有者可以关闭。 */
#define FD_LIMIT 1024
static struct tcp_sock *slots[FD_LIMIT];
static pthread_mutex_t guard = PTHREAD_MUTEX_INITIALIZER;

/* 表锁仅保护槽位，不能跨越可能阻塞的协议栈调用。 */
static int install(struct tcp_sock *sock){
    if(!sock){ return -1; }
    pthread_mutex_lock(&guard);
    for(int i=3; i<FD_LIMIT; ++i){
        if(!slots[i]){
            slots[i] = sock;
            pthread_mutex_unlock(&guard);
            return i;
        }
    }
    pthread_mutex_unlock(&guard);
    tcp_sock_close(sock);
    return -1;
}

static struct tcp_sock *lookup(int fd){
    if(fd<3 || fd>=FD_LIMIT){ return NULL; }
    pthread_mutex_lock(&guard);
    struct tcp_sock *sock = slots[fd];
    pthread_mutex_unlock(&guard);
    return sock;
}

int stack_socket(void){
    return install(alloc_tcp_sock());
}

/* HTTP层传入主机序端口，底层bind接口要求网络序。 */
int stack_bind(int fd, unsigned short port){
    struct tcp_sock *sock = lookup(fd);
    struct sock_addr addr = {.ip = 0, .port = htons(port)};
    return sock ? tcp_sock_bind(sock, &addr) : -1;
}

int stack_listen(int fd, int backlog){
    struct tcp_sock *sock = lookup(fd);
    return sock ? tcp_sock_listen(sock, backlog) : -1;
}

int stack_accept(int fd){
    struct tcp_sock *sock = lookup(fd);
    return sock ? install(tcp_sock_accept(sock)) : -1;
}

int stack_read(int fd, char *buf, int len){
    struct tcp_sock *sock = lookup(fd);
    return sock ? tcp_sock_read(sock, buf, len) : -1;
}

int stack_write(int fd, const char *buf, int len){
    struct tcp_sock *sock = lookup(fd);
    return sock ? tcp_sock_write(sock, (char *)buf, len) : -1;
}

/* 先释放槽位，再由协议栈完成FIN和引用回收。 */
void stack_close(int fd){
    if(fd<3 || fd>=FD_LIMIT){ return; }
    pthread_mutex_lock(&guard);
    struct tcp_sock *sock = slots[fd];
    slots[fd] = NULL;
    pthread_mutex_unlock(&guard);
    if(sock){ tcp_sock_close(sock); }
}
