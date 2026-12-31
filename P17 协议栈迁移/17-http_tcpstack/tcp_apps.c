/* P17沿用P2的HTTP解析、文件读取和Range响应，传输层改用用户态TCP。 */
#include "stack_fd.h"
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>

/* 限制请求头最大为 64 KiB，防止异常客户端无限占用内存。 */
#define REQUEST_LIMIT (64 * 1024)
/* 文件按 16 KiB 分块读取，避免把整个文件一次性装入内存。 */
#define IO_BUFFER_SIZE 16384
#define LISTEN_BACKLOG 128
/* 每条连接单独缓存一小批输出，不能跨连接或跨请求复用。 */
struct connection {
    int fd;
    unsigned char output[IO_BUFFER_SIZE];
    size_t used;
};

struct byte_range {
    off_t start;
    off_t end;
};

/*
 * 保存同一 TCP 连接中尚未处理的数据。
 * TCP 没有消息边界，一次读取可能只有半个请求，也可能包含多个请求。
 */
struct request_buffer {
    char data[REQUEST_LIMIT + 1];
    size_t used;
};

/* TCP提供字节流，短读由上层缓冲区继续拼接。 */
static ssize_t connection_read(struct connection *conn, void *buffer, size_t length){
    int n = stack_read(conn->fd, buffer, length);
    if(n < 0){ errno = EIO; }
    return n;
}

/* 文件块可包含零字节，始终按实际字节数推进。 */
static int flush_response(struct connection *conn){
    size_t sent = 0;
    while(sent < conn->used){
        int n = stack_write(conn->fd, (char *)conn->output+sent, conn->used-sent);
        if(n <= 0){ return -1; }
        sent += n;
    }
    conn->used = 0;
    return 0;
}

/* 合并响应头和首批正文，减少交错小请求产生的短报文。大文件分批发送。 */
static int connection_write_all(struct connection *conn, const void *data, size_t length){
    const unsigned char *src = data;
    while(length){
        size_t space = sizeof(conn->output)-conn->used;
        size_t n = length<space ? length : space;
        memcpy(conn->output+conn->used, src, n);
        conn->used += n;
        src += n;
        length -= n;
        if(conn->used==sizeof(conn->output) && flush_response(conn)<0){ return -1; }
    }
    return 0;
}

static int receive_request_headers(struct connection *conn,
                                   struct request_buffer *buffer,
                                   char **request_out)
{
    for (;;) {
        char *header_end;

        buffer->data[buffer->used] = '\0';
        /* HTTP 头部以空行结束，即连续的两个 CRLF。 */
        header_end = strstr(buffer->data, "\r\n\r\n");
        if (header_end != NULL) {
            size_t request_length = (size_t)(header_end - buffer->data) + 4;
            size_t remaining = buffer->used - request_length;
            char *request = malloc(request_length + 1);

            if (request == NULL) {
                return -1;
            }
            memcpy(request, buffer->data, request_length);
            request[request_length] = '\0';
            /* 只取第一条请求，其余字节可能已经包含后续请求。 */
            memmove(buffer->data, buffer->data + request_length, remaining);
            buffer->used = remaining;
            *request_out = request;
            return 0;
        }

        if (buffer->used == REQUEST_LIMIT) {
            return 1;
        }

        ssize_t received = connection_read(conn, buffer->data + buffer->used,
                                           REQUEST_LIMIT - buffer->used);

        if (received < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (received == 0) {
            return buffer->used == 0 ? 2 : -1;
        }

        buffer->used += (size_t)received;
    }
}

/*
 * 在 HTTP 请求头中查找指定字段。
 * 字段名不区分大小写，返回值会去除冒号后的前后空白。
 */
static int get_header_value(const char *request, const char *name,
                            char *value, size_t value_size)
{
    const char *line = strstr(request, "\r\n");
    size_t name_length = strlen(name);

    if (line == NULL || value_size == 0) {
        return 0;
    }
    line += 2;

    while (*line != '\0' && strncmp(line, "\r\n", 2) != 0) {
        const char *line_end = strstr(line, "\r\n");
        const char *colon;
        const char *begin;
        const char *end;
        size_t copy_length;

        if (line_end == NULL) {
            break;
        }

        /* 只在当前行内寻找冒号，避免误读下一行。 */
        colon = memchr(line, ':', (size_t)(line_end - line));
        if (colon != NULL && (size_t)(colon - line) == name_length &&
            strncasecmp(line, name, name_length) == 0) {
            begin = colon + 1;
            while (begin < line_end && isspace((unsigned char)*begin)) {
                begin++;
            }

            end = line_end;
            while (end > begin && isspace((unsigned char)end[-1])) {
                end--;
            }

            copy_length = (size_t)(end - begin);
            if (copy_length >= value_size) {
                copy_length = value_size - 1;
            }
            memcpy(value, begin, copy_length);
            value[copy_length] = '\0';
            return 1;
        }

        line = line_end + 2;
    }

    return 0;
}

/* 检查 Connection 等逗号分隔字段中是否包含指定标记。 */
static int header_has_token(const char *value, const char *token)
{
    size_t token_length = strlen(token);

    while (*value != '\0') {
        const char *begin;
        const char *end;

        while (*value == ',' || isspace((unsigned char)*value)) {
            value++;
        }
        begin = value;
        while (*value != '\0' && *value != ',') {
            value++;
        }
        end = value;
        while (end > begin && isspace((unsigned char)end[-1])) {
            end--;
        }

        if ((size_t)(end - begin) == token_length &&
            strncasecmp(begin, token, token_length) == 0) {
            return 1;
        }
    }

    return 0;
}

/*
 * 判断处理完当前请求后是否保留连接。
 * HTTP/1.1 默认保持连接；HTTP/1.0 只有显式 keep-alive 才保持连接。
 */
static int request_should_keep_alive(const char *request, const char *version)
{
    char connection_value[256];
    int has_connection = get_header_value(request, "Connection",
                                          connection_value,
                                          sizeof(connection_value));

    if (has_connection && header_has_token(connection_value, "close")) {
        return 0;
    }
    if (strcmp(version, "HTTP/1.1") == 0) {
        return 1;
    }
    return has_connection && header_has_token(connection_value, "keep-alive");
}

/* 将 URL 百分号编码中的单个十六进制字符转换为数值。 */
static int hex_value(char ch)
{
    if (ch >= '0' && ch <= '9') {
        return ch - '0';
    }
    if (ch >= 'a' && ch <= 'f') {
        return ch - 'a' + 10;
    }
    if (ch >= 'A' && ch <= 'F') {
        return ch - 'A' + 10;
    }
    return -1;
}

/*
 * 将请求目标转换为当前目录下的文件路径。
 * 处理 %xx 解码、查询字符串、根路径和目录路径，并拒绝控制字符、
 * 反斜杠和 ".." 路径段，防止读取服务器工作目录以外的文件。
 */
static int target_to_file_path(const char *target, char *path, size_t path_size)
{
    char decoded[PATH_MAX];
    size_t source = 0;
    size_t destination = 0;
    const char *segment;

    if (target == NULL || target[0] != '/' || path_size < 4) {
        return -1;
    }

    /* 查询参数和片段标识不属于本地文件名。 */
    while (target[source] != '\0' && target[source] != '?' && target[source] != '#') {
        unsigned char ch = (unsigned char)target[source];

        if (ch == '%') {
            int high;
            int low;

            if (target[source + 1] == '\0' || target[source + 2] == '\0') {
                return -1;
            }
            high = hex_value(target[source + 1]);
            low = hex_value(target[source + 2]);
            if (high < 0 || low < 0) {
                return -1;
            }
            ch = (unsigned char)((high << 4) | low);
            source += 3;
        } else {
            source++;
        }

        if (ch == '\0' || ch == '\\' || ch < 0x20 || destination + 1 >= sizeof(decoded)) {
            return -1;
        }
        decoded[destination++] = (char)ch;
    }
    decoded[destination] = '\0';

    /* 百分号解码后再次逐段检查，防止使用 %2e%2e 绕过检查。 */
    segment = decoded + 1;
    while (*segment != '\0') {
        const char *slash = strchr(segment, '/');
        size_t segment_length = slash == NULL ? strlen(segment) : (size_t)(slash - segment);

        if (segment_length == 2 && segment[0] == '.' && segment[1] == '.') {
            return -1;
        }
        if (slash == NULL) {
            break;
        }
        segment = slash + 1;
    }

    /* 根目录和以斜杠结尾的目录默认返回其中的 index.html。 */
    if (strcmp(decoded, "/") == 0) {
        if (snprintf(path, path_size, "./index.html") >= (int)path_size) {
            return -1;
        }
    } else if (destination > 0 && decoded[destination - 1] == '/') {
        if (snprintf(path, path_size, ".%sindex.html", decoded) >= (int)path_size) {
            return -1;
        }
    } else {
        if (snprintf(path, path_size, ".%s", decoded) >= (int)path_size) {
            return -1;
        }
    }

    return 0;
}

/* 根据文件扩展名生成常用 Content-Type，未知类型按二进制文件处理。 */
static const char *content_type_for_path(const char *path)
{
    const char *extension = strrchr(path, '.');

    if (extension == NULL) {
        return "application/octet-stream";
    }
    if (strcasecmp(extension, ".html") == 0 || strcasecmp(extension, ".htm") == 0) {
        return "text/html; charset=utf-8";
    }
    if (strcasecmp(extension, ".txt") == 0) {
        return "text/plain; charset=utf-8";
    }
    if (strcasecmp(extension, ".css") == 0) {
        return "text/css; charset=utf-8";
    }
    if (strcasecmp(extension, ".js") == 0) {
        return "application/javascript";
    }
    if (strcasecmp(extension, ".png") == 0) {
        return "image/png";
    }
    if (strcasecmp(extension, ".jpg") == 0 || strcasecmp(extension, ".jpeg") == 0) {
        return "image/jpeg";
    }
    if (strcasecmp(extension, ".gif") == 0) {
        return "image/gif";
    }
    if (strcasecmp(extension, ".svg") == 0) {
        return "image/svg+xml";
    }

    return "application/octet-stream";
}

/* 构造并发送带纯文本正文的短响应，主要用于 4xx 错误。 */
static int send_text_response(struct connection *conn, int status_code,
                              const char *reason, const char *body,
                              int keep_alive)
{
    char header[1024];
    size_t body_length = strlen(body);
    int header_length = snprintf(header, sizeof(header),
                                 "HTTP/1.1 %d %s\r\n"
                                 "Content-Type: text/plain; charset=utf-8\r\n"
                                 "Content-Length: %zu\r\n"
                                 "Connection: %s\r\n"
                                 "\r\n",
                                 status_code, reason, body_length,
                                 keep_alive ? "keep-alive" : "close");

    if (header_length < 0 || (size_t)header_length >= sizeof(header)) {
        return -1;
    }
    /* 响应头必须先于响应体完整发出。 */
    if (connection_write_all(conn, header, (size_t)header_length) < 0) {
        return -1;
    }
    return connection_write_all(conn, body, body_length);
}

/*
 * 解析单个 Range 字段。
 * 支持 bytes=a-b、bytes=a- 和 bytes=-n；返回 0 表示没有 Range，
 * 1 表示解析成功，-1 表示格式或范围非法。
 */
static int parse_range_header(const char *range_value, off_t file_size,
                              struct byte_range *range)
{
    const char *value;
    const char *dash;
    char *end_pointer;
    unsigned long long first;
    unsigned long long last;

    if (range_value == NULL || range_value[0] == '\0') {
        return 0;
    }
    if (file_size <= 0 || strncasecmp(range_value, "bytes=", 6) != 0) {
        return -1;
    }

    value = range_value + 6;
    while (isspace((unsigned char)*value)) {
        value++;
    }
    if (strchr(value, ',') != NULL) {
        return -1;
    }

    dash = strchr(value, '-');
    if (dash == NULL) {
        return -1;
    }

    if (dash == value) {
        /* bytes=-n 表示文件末尾的 n 个字节。 */
        errno = 0;
        last = strtoull(dash + 1, &end_pointer, 10);
        while (isspace((unsigned char)*end_pointer)) {
            end_pointer++;
        }
        if (errno != 0 || end_pointer == dash + 1 || *end_pointer != '\0' || last == 0) {
            return -1;
        }
        if (last >= (unsigned long long)file_size) {
            range->start = 0;
        } else {
            range->start = file_size - (off_t)last;
        }
        range->end = file_size - 1;
        return 1;
    }

    errno = 0;
    first = strtoull(value, &end_pointer, 10);
    if (errno != 0 || end_pointer != dash || first >= (unsigned long long)file_size) {
        return -1;
    }

    if (dash[1] == '\0') {
        /* bytes=a- 的结束位置为文件最后一个字节。 */
        last = (unsigned long long)file_size - 1;
    } else {
        errno = 0;
        last = strtoull(dash + 1, &end_pointer, 10);
        while (isspace((unsigned char)*end_pointer)) {
            end_pointer++;
        }
        if (errno != 0 || end_pointer == dash + 1 || *end_pointer != '\0' || last < first) {
            return -1;
        }
        if (last >= (unsigned long long)file_size) {
            last = (unsigned long long)file_size - 1;
        }
    }

    range->start = (off_t)first;
    range->end = (off_t)last;
    return 1;
}

/*
 * 返回完整文件或指定字节范围。
 * 普通请求返回 200；合法 Range 返回 206；非法 Range 返回 416；
 * 文件不存在或不是普通文件时返回 404。
 */
static int send_file_response(struct connection *conn, const char *path,
                              const char *range_value, int keep_alive)
{
    int file_fd;
    struct stat file_stat;
    struct byte_range range;
    int range_result;
    off_t start;
    off_t end;
    off_t remaining;
    char header[2048];
    int header_length;
    unsigned char buffer[IO_BUFFER_SIZE];

    file_fd = open(path, O_RDONLY);
    if (file_fd < 0) {
        return send_text_response(conn, 404, "Not Found", "404 Not Found\n",
                                  keep_alive);
    }

    if (fstat(file_fd, &file_stat) < 0 || !S_ISREG(file_stat.st_mode)) {
        close(file_fd);
        return send_text_response(conn, 404, "Not Found", "404 Not Found\n",
                                  keep_alive);
    }

    range_result = parse_range_header(range_value, file_stat.st_size, &range);
    if (range_result < 0) {
        const char *body = "416 Range Not Satisfiable\n";
        size_t body_length = strlen(body);

        header_length = snprintf(header, sizeof(header),
                                 "HTTP/1.1 416 Range Not Satisfiable\r\n"
                                 "Content-Range: bytes */%lld\r\n"
                                 "Content-Type: text/plain; charset=utf-8\r\n"
                                 "Content-Length: %zu\r\n"
                                 "Connection: %s\r\n"
                                 "\r\n",
                                 (long long)file_stat.st_size, body_length,
                                 keep_alive ? "keep-alive" : "close");
        close(file_fd);
        if (header_length < 0 || (size_t)header_length >= sizeof(header)) {
            return -1;
        }
        if (connection_write_all(conn, header, (size_t)header_length) < 0) {
            return -1;
        }
        return connection_write_all(conn, body, body_length);
    }

    if (range_result == 1) {
        /* Range 的结束下标是包含式，因此长度需要加 1。 */
        start = range.start;
        end = range.end;
        header_length = snprintf(header, sizeof(header),
                                 "HTTP/1.1 206 Partial Content\r\n"
                                 "Content-Type: %s\r\n"
                                 "Content-Length: %lld\r\n"
                                 "Content-Range: bytes %lld-%lld/%lld\r\n"
                                 "Accept-Ranges: bytes\r\n"
                                 "Connection: %s\r\n"
                                 "\r\n",
                                 content_type_for_path(path),
                                 (long long)(end - start + 1),
                                 (long long)start, (long long)end,
                                 (long long)file_stat.st_size,
                                 keep_alive ? "keep-alive" : "close");
    } else {
        start = 0;
        end = file_stat.st_size - 1;
        header_length = snprintf(header, sizeof(header),
                                 "HTTP/1.1 200 OK\r\n"
                                 "Content-Type: %s\r\n"
                                 "Content-Length: %lld\r\n"
                                 "Accept-Ranges: bytes\r\n"
                                 "Connection: %s\r\n"
                                 "\r\n",
                                 content_type_for_path(path),
                                 (long long)file_stat.st_size,
                                 keep_alive ? "keep-alive" : "close");
    }

    if (header_length < 0 || (size_t)header_length >= sizeof(header)) {
        close(file_fd);
        return -1;
    }
    if (connection_write_all(conn, header, (size_t)header_length) < 0) {
        close(file_fd);
        return -1;
    }

    /* 定位到范围起点后，按块读取并通过统一接口发送。 */
    if (lseek(file_fd, start, SEEK_SET) < 0) {
        close(file_fd);
        return -1;
    }

    remaining = end >= start ? end - start + 1 : 0;
    while (remaining > 0) {
        size_t wanted = remaining > (off_t)sizeof(buffer) ? sizeof(buffer) : (size_t)remaining;
        ssize_t read_length = read(file_fd, buffer, wanted);

        if (read_length < 0 && errno == EINTR) {
            continue;
        }
        if (read_length <= 0) {
            close(file_fd);
            return -1;
        }
        if (connection_write_all(conn, buffer, (size_t)read_length) < 0) {
            close(file_fd);
            return -1;
        }
        remaining -= read_length;
    }

    close(file_fd);
    return 0;
}

static int process_http_request(struct connection *conn, 
                                const char *request, int *keep_alive_out)
{
    char method[16];
    char target[PATH_MAX];
    char version[32];
    char path[PATH_MAX];
    char range_value[256];
    const char *range = NULL;
    int keep_alive;

    /* 请求行格式为：方法 空格 请求目标 空格 HTTP版本。 */
    if (sscanf(request, "%15s %4095s %31s", method, target, version) != 3) {
        *keep_alive_out = 0;
        return send_text_response(conn, 400, "Bad Request", "400 Bad Request\n", 0);
    }

    if (strcmp(method, "GET") != 0) {
        *keep_alive_out = 0;
        return send_text_response(conn, 405, "Method Not Allowed",
                                  "405 Method Not Allowed\n", 0);
    }

    if (strncmp(version, "HTTP/", 5) != 0) {
        *keep_alive_out = 0;
        return send_text_response(conn, 400, "Bad Request", "400 Bad Request\n", 0);
    }

    keep_alive = request_should_keep_alive(request, version);
    *keep_alive_out = keep_alive;

    if (target_to_file_path(target, path, sizeof(path)) < 0) {
        return send_text_response(conn, 404, "Not Found", "404 Not Found\n",
                                  keep_alive);
    }

    if (get_header_value(request, "Range", range_value, sizeof(range_value))) {
        range = range_value;
    }
    return send_file_response(conn, path, range, keep_alive);
}

/* 每条连接独占请求缓冲区，流水线请求按到达顺序处理。 */
static void *client_worker(void *argument){
    struct connection conn = {.fd = (int)(intptr_t)argument};
    struct request_buffer request_buffer = {0};
    for (;;) {
        char *request = NULL;
        int receive_result = receive_request_headers(&conn, &request_buffer, &request);

        if (receive_result == 0) {
            int keep_alive = 0;
            int process_result = process_http_request(&conn, request, &keep_alive);
            free(request);
            /* 等待下一条请求之前必须发完当前响应，包括短正文和空文件。 */
            if(process_result<0 || flush_response(&conn)<0 || !keep_alive){
                break;
            }
            continue;
        }

        if (receive_result == 1) {
            send_text_response(&conn, 431, "Request Header Fields Too Large",
                               "431 Request Header Fields Too Large\n", 0);
            flush_response(&conn);
        }
        break;
    }

    stack_close(conn.fd);
    return NULL;
}

/* 无参数启动时固定监听80端口，独立处理每个连接。 */
void *tcp_server(void *arg){
    int listener = stack_socket();
    if(listener<0 || stack_bind(listener, 80)<0 || stack_listen(listener, LISTEN_BACKLOG)<0){
        exit(EXIT_FAILURE);
    }
    for(;;){
        int fd = stack_accept(listener);
        if(fd < 0){ continue; }
        pthread_t thread;
        if(pthread_create(&thread, NULL, client_worker, (void *)(intptr_t)fd) != 0){
            stack_close(fd);
        } else {
            pthread_detach(thread);
        }
    }
}
