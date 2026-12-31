#pragma once
int stack_socket(void);
int stack_bind(int fd, unsigned short port);
int stack_listen(int fd, int backlog);
int stack_accept(int fd);
int stack_read(int fd, char *buf, int len);
int stack_write(int fd, const char *buf, int len);
void stack_close(int fd);
