/*
 * proxy.c - Concurrent caching HTTP/1.0 Web Proxy
 *
 * name: <REDACTED>
 * student-id: <REDACTED>
 */
#include "csapp.h"
#include "cache.h"

#include <ctype.h>
#include <errno.h>
#include <pthread.h>
#include <semaphore.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

/* Bound active worker threads to stay well within Autolab 100-process limit */
#define MAX_CONCURRENT_CONNS 32
#define MAX_HEADER_BYTES     65536
#define MAX_HEADER_LINES     512
#define CLIENT_TIMEOUT_SEC   30
#define SERVER_TIMEOUT_SEC   60

/* You won't lose style points for including this long line in your code */
static const char *user_agent_hdr =
    "User-Agent: Mozilla/5.0 (X11; Linux x86_64; rv:10.0.3) Gecko/20120305 Firefox/10.0.3\r\n";

static sem_t g_conn_sem;

/* Simple dynamically growing byte buffer for HTTP request assembly */
typedef struct {
    char *data;
    size_t len;
    size_t cap;
} dynbuf_t;

static void dynbuf_init(dynbuf_t *b) {
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

static void dynbuf_free(dynbuf_t *b) {
    free(b->data);
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

static int dynbuf_append(dynbuf_t *b, const char *src, size_t n) {
    if (n == 0) {
        return 0;
    }
    if (b->len + n + 1 > MAX_HEADER_BYTES) {
        return -1;
    }
    if (b->len + n + 1 > b->cap) {
        size_t new_cap = b->cap ? b->cap * 2 : 1024;
        while (new_cap < b->len + n + 1) {
            new_cap *= 2;
        }
        if (new_cap > MAX_HEADER_BYTES) {
            new_cap = MAX_HEADER_BYTES;
        }
        char *new_data = (char *)realloc(b->data, new_cap);
        if (!new_data) {
            return -1;
        }
        b->data = new_data;
        b->cap = new_cap;
    }
    memcpy(b->data + b->len, src, n);
    b->len += n;
    b->data[b->len] = '\0';
    return 0;
}

static int dynbuf_append_str(dynbuf_t *b, const char *s) {
    return dynbuf_append(b, s, strlen(s));
}

static void sem_wait_retry(sem_t *sem) {
    while (sem_wait(sem) < 0) {
        if (errno != EINTR) {
            break;
        }
    }
}

static void set_socket_timeouts(int fd, int rcv_sec, int snd_sec) {
    struct timeval tv;
    if (rcv_sec > 0) {
        tv.tv_sec = rcv_sec;
        tv.tv_usec = 0;
        (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    }
    if (snd_sec > 0) {
        tv.tv_sec = snd_sec;
        tv.tv_usec = 0;
        (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    }
}

/* Send an HTTP/1.0 error response cleanly; ignore write errors (e.g., EPIPE) */
static void send_http_error(int fd, const char *errnum, const char *shortmsg,
                            const char *longmsg, int send_body) {
    char body[1024];
    char header[1024];
    int body_len = 0;

    if (send_body) {
        body_len = snprintf(body, sizeof(body),
                            "<html><head><title>%s %s</title></head>"
                            "<body><h1>%s %s</h1><p>%s</p></body></html>\r\n",
                            errnum, shortmsg, errnum, shortmsg, longmsg);
        if (body_len < 0) {
            body_len = 0;
        } else if ((size_t)body_len >= sizeof(body)) {
            body_len = (int)(sizeof(body) - 1);
        }
    }

    int hdr_len = snprintf(header, sizeof(header),
                           "HTTP/1.0 %s %s\r\n"
                           "Connection: close\r\n"
                           "Content-Type: text/html\r\n"
                           "Content-Length: %d\r\n\r\n",
                           errnum, shortmsg, body_len);
    if (hdr_len > 0 && (size_t)hdr_len < sizeof(header)) {
        (void)rio_writen(fd, header, (size_t)hdr_len);
    }
    if (send_body && body_len > 0) {
        (void)rio_writen(fd, body, (size_t)body_len);
    }
}

/* Validate a TCP port string (numeric, 1..65535) */
static int is_valid_port(const char *port_str) {
    if (!port_str || *port_str == '\0') {
        return 0;
    }
    unsigned long val = 0;
    for (const char *p = port_str; *p; p++) {
        if (!isdigit((unsigned char)*p)) {
            return 0;
        }
        val = val * 10 + (unsigned long)(*p - '0');
        if (val > 65535) {
            return 0;
        }
    }
    return val >= 1 && val <= 65535;
}

/* Parse host[:port] from an authority or Host header value */
static int parse_host_port(const char *authority, size_t auth_len,
                           char *host, size_t host_cap,
                           char *port, size_t port_cap) {
    if (auth_len == 0) {
        return -1;
    }

    const char *host_start = authority;
    size_t host_len = 0;
    const char *port_start = NULL;
    size_t port_len = 0;

    if (authority[0] == '[') {
        /* IPv6 literal: [addr] or [addr]:port */
        const char *rb = (const char *)memchr(authority, ']', auth_len);
        if (!rb || rb == authority + 1) {
            return -1;
        }
        host_start = authority + 1;
        host_len = (size_t)(rb - host_start);
        const char *after = rb + 1;
        const char *end = authority + auth_len;
        if (after < end) {
            if (*after != ':') {
                return -1;
            }
            port_start = after + 1;
            port_len = (size_t)(end - port_start);
        }
    } else {
        const char *colon = (const char *)memchr(authority, ':', auth_len);
        if (colon) {
            host_len = (size_t)(colon - authority);
            port_start = colon + 1;
            port_len = auth_len - host_len - 1;
        } else {
            host_len = auth_len;
        }
    }

    if (host_len == 0 || host_len >= host_cap) {
        return -1;
    }

    for (size_t i = 0; i < host_len; i++) {
        unsigned char c = (unsigned char)host_start[i];
        if (c <= 0x20 || c >= 0x7f) {
            return -1;
        }
        host[i] = (char)host_start[i];
    }
    host[host_len] = '\0';

    if (port_start && port_len > 0) {
        if (port_len >= port_cap) {
            return -1;
        }
        memcpy(port, port_start, port_len);
        port[port_len] = '\0';
        if (!is_valid_port(port)) {
            return -1;
        }
    } else {
        snprintf(port, port_cap, "80");
    }

    return 0;
}

/*
 * Parse request URI into host, port, and path.
 * Supports full HTTP URIs (http://host[:port][/path[?query]]) as well as
 * origin-form URIs (/path) when a Host header is available.
 */
static int parse_uri(const char *uri, const char *host_hdr_val,
                     char *host, size_t host_cap,
                     char *port, size_t port_cap,
                     char *path, size_t path_cap) {
    if (!uri || *uri == '\0') {
        return -1;
    }

    const char *path_start = NULL;

    if (strncasecmp(uri, "http://", 7) == 0) {
        const char *auth_start = uri + 7;
        /* Authority ends at '/', '?', '#', or '\0' */
        const char *p = auth_start;
        while (*p && *p != '/' && *p != '?' && *p != '#') {
            p++;
        }
        if (parse_host_port(auth_start, (size_t)(p - auth_start),
                            host, host_cap, port, port_cap) < 0) {
            return -1;
        }
        path_start = p;
    } else if (uri[0] == '/') {
        if (!host_hdr_val || *host_hdr_val == '\0') {
            return -1;
        }
        /* Trim leading/trailing whitespace from Host header value */
        while (*host_hdr_val == ' ' || *host_hdr_val == '\t') {
            host_hdr_val++;
        }
        size_t hlen = strlen(host_hdr_val);
        while (hlen > 0 && (host_hdr_val[hlen - 1] == ' ' ||
                            host_hdr_val[hlen - 1] == '\t' ||
                            host_hdr_val[hlen - 1] == '\r' ||
                            host_hdr_val[hlen - 1] == '\n')) {
            hlen--;
        }
        if (parse_host_port(host_hdr_val, hlen, host, host_cap, port, port_cap) < 0) {
            return -1;
        }
        path_start = uri;
    } else {
        return -1;
    }

    /* Strip any #fragment from path */
    size_t raw_path_len = 0;
    while (path_start[raw_path_len] && path_start[raw_path_len] != '#') {
        raw_path_len++;
    }

    if (raw_path_len == 0) {
        if (path_cap < 2) {
            return -1;
        }
        strcpy(path, "/");
    } else if (path_start[0] == '?') {
        if (raw_path_len + 2 > path_cap) {
            return -1;
        }
        path[0] = '/';
        memcpy(path + 1, path_start, raw_path_len);
        path[raw_path_len + 1] = '\0';
    } else {
        if (raw_path_len + 1 > path_cap) {
            return -1;
        }
        memcpy(path, path_start, raw_path_len);
        path[raw_path_len] = '\0';
    }

    return 0;
}

/* Check if a header line matches a given header name (case-insensitive) */
static int header_name_equals(const char *line, const char *name) {
    size_t nlen = strlen(name);
    if (strncasecmp(line, name, nlen) != 0) {
        return 0;
    }
    const char *p = line + nlen;
    while (*p == ' ' || *p == '\t') {
        p++;
    }
    return *p == ':';
}

/* Validate HTTP version token (HTTP/d.d) */
static int is_valid_http_version(const char *version) {
    if (strncmp(version, "HTTP/", 5) != 0) {
        return 0;
    }
    const char *p = version + 5;
    if (!isdigit((unsigned char)*p)) {
        return 0;
    }
    while (isdigit((unsigned char)*p)) {
        p++;
    }
    if (*p != '.') {
        return 0;
    }
    p++;
    if (!isdigit((unsigned char)*p)) {
        return 0;
    }
    while (isdigit((unsigned char)*p)) {
        p++;
    }
    return *p == '\0';
}

/* Parse request line into method, uri, version. Returns 0 on success, -1 on error. */
static int parse_request_line(char *line, char *method, size_t method_cap,
                              char *uri, size_t uri_cap,
                              char *version, size_t version_cap) {
    size_t len = strlen(line);
    while (len > 0 && (line[len - 1] == '\r' || line[len - 1] == '\n')) {
        line[--len] = '\0';
    }
    if (len == 0) {
        return -1;
    }

    char *p = line;
    /* Method */
    char *m_start = p;
    while (*p && *p != ' ' && *p != '\t') {
        p++;
    }
    size_t m_len = (size_t)(p - m_start);
    if (m_len == 0 || m_len >= method_cap || *p == '\0') {
        return -1;
    }
    memcpy(method, m_start, m_len);
    method[m_len] = '\0';

    while (*p == ' ' || *p == '\t') {
        p++;
    }
    /* URI */
    char *u_start = p;
    while (*p && *p != ' ' && *p != '\t') {
        p++;
    }
    size_t u_len = (size_t)(p - u_start);
    if (u_len == 0 || u_len >= uri_cap || *p == '\0') {
        return -1;
    }
    memcpy(uri, u_start, u_len);
    uri[u_len] = '\0';

    while (*p == ' ' || *p == '\t') {
        p++;
    }
    /* Version */
    char *v_start = p;
    while (*p && *p != ' ' && *p != '\t') {
        p++;
    }
    size_t v_len = (size_t)(p - v_start);
    if (v_len == 0 || v_len >= version_cap) {
        return -1;
    }
    memcpy(version, v_start, v_len);
    version[v_len] = '\0';

    while (*p == ' ' || *p == '\t') {
        p++;
    }
    if (*p != '\0') {
        return -1;
    }

    if (!is_valid_http_version(version)) {
        return -1;
    }
    return 0;
}

/*
 * Thread-safe, non-exiting TCP client connect helper using getaddrinfo.
 */
static int connect_to_origin(const char *hostname, const char *port) {
    struct addrinfo hints, *listp = NULL, *p;
    int clientfd = -1;

    memset(&hints, 0, sizeof(hints));
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_NUMERICSERV | AI_ADDRCONFIG;

    if (getaddrinfo(hostname, port, &hints, &listp) != 0) {
        return -1;
    }

    for (p = listp; p != NULL; p = p->ai_next) {
        clientfd = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (clientfd < 0) {
            continue;
        }
        set_socket_timeouts(clientfd, SERVER_TIMEOUT_SEC, CLIENT_TIMEOUT_SEC);
        if (connect(clientfd, p->ai_addr, p->ai_addrlen) == 0) {
            break;
        }
        close(clientfd);
        clientfd = -1;
    }

    freeaddrinfo(listp);
    return clientfd;
}

/*
 * Build canonical cache key "<lowercase_host>:<port><path>".
 */
static int build_cache_key(const char *host, const char *port, const char *path,
                           char *key, size_t key_cap) {
    size_t hlen = strlen(host);
    size_t plen = strlen(port);
    size_t pathlen = strlen(path);
    if (hlen + 1 + plen + pathlen + 1 > key_cap) {
        return -1;
    }

    size_t pos = 0;
    for (size_t i = 0; i < hlen; i++) {
        key[pos++] = (char)tolower((unsigned char)host[i]);
    }
    key[pos++] = ':';
    memcpy(key + pos, port, plen);
    pos += plen;
    memcpy(key + pos, path, pathlen);
    pos += pathlen;
    key[pos] = '\0';
    return 0;
}

static void handle_client(int connfd) {
    rio_t client_rio;
    char line[MAXLINE];
    char method[64];
    char uri[MAXLINE];
    char version[64];
    char host[512];
    char port[16];
    char path[MAXLINE];
    char client_host_line[MAXLINE + 4];
    char client_host_val[MAXLINE];
    int has_host_hdr = 0;
    dynbuf_t extra_hdrs;
    dynbuf_t out_req;
    char *obj_buf = NULL;
    int serverfd = -1;

    dynbuf_init(&extra_hdrs);
    dynbuf_init(&out_req);
    client_host_line[0] = '\0';
    client_host_val[0] = '\0';

    set_socket_timeouts(connfd, CLIENT_TIMEOUT_SEC, CLIENT_TIMEOUT_SEC);
    rio_readinitb(&client_rio, connfd);

    /* Read request line */
    ssize_t n = rio_readlineb(&client_rio, line, sizeof(line));
    if (n <= 0) {
        goto cleanup;
    }
    /* Reject overly long request line that didn't fit in buffer */
    if ((size_t)n == sizeof(line) - 1 && line[n - 1] != '\n') {
        send_http_error(connfd, "414", "Request-URI Too Long",
                        "Request line exceeds proxy buffer limit.", 1);
        goto cleanup;
    }

    if (parse_request_line(line, method, sizeof(method),
                           uri, sizeof(uri), version, sizeof(version)) < 0) {
        send_http_error(connfd, "400", "Bad Request",
                        "Malformed HTTP request line.", 1);
        goto cleanup;
    }

    /* Read request headers */
    int hdr_lines = 0;
    for (;;) {
        n = rio_readlineb(&client_rio, line, sizeof(line));
        if (n < 0) {
            goto cleanup;
        }
        if (n == 0 || strcmp(line, "\r\n") == 0 || strcmp(line, "\n") == 0) {
            break;
        }
        if ((size_t)n == sizeof(line) - 1 && line[n - 1] != '\n') {
            send_http_error(connfd, "400", "Bad Request",
                            "HTTP header line exceeds proxy buffer limit.", 1);
            goto cleanup;
        }
        if (++hdr_lines > MAX_HEADER_LINES) {
            send_http_error(connfd, "400", "Bad Request",
                            "Too many HTTP request headers.", 1);
            goto cleanup;
        }

        /* Strip trailing CR/LF and re-append canonical CRLF */
        size_t llen = (size_t)n;
        while (llen > 0 && (line[llen - 1] == '\r' || line[llen - 1] == '\n')) {
            line[--llen] = '\0';
        }
        if (llen == 0) {
            break;
        }

        /* Ignore lines without ':' (malformed header lines) */
        const char *colon = strchr(line, ':');
        if (!colon) {
            continue;
        }

        if (header_name_equals(line, "Host")) {
            if (!has_host_hdr) {
                has_host_hdr = 1;
                snprintf(client_host_line, sizeof(client_host_line), "%s\r\n", line);
                snprintf(client_host_val, sizeof(client_host_val), "%s", colon + 1);
            }
        } else if (header_name_equals(line, "User-Agent") ||
                   header_name_equals(line, "Connection") ||
                   header_name_equals(line, "Proxy-Connection")) {
            /* Replaced with mandatory proxy headers per specification */
            continue;
        } else {
            if (dynbuf_append(&extra_hdrs, line, llen) < 0 ||
                dynbuf_append(&extra_hdrs, "\r\n", 2) < 0) {
                send_http_error(connfd, "400", "Bad Request",
                                "Request headers too large.", 1);
                goto cleanup;
            }
        }
    }

    /* Only GET is implemented per lab specification */
    if (strcmp(method, "GET") != 0) {
        int send_body = (strcmp(method, "HEAD") != 0);
        send_http_error(connfd, "501", "Not Implemented",
                        "Proxy only implements the GET method.", send_body);
        goto cleanup;
    }

    /* Parse URI into host, port, and path */
    if (parse_uri(uri, has_host_hdr ? client_host_val : NULL,
                  host, sizeof(host), port, sizeof(port),
                  path, sizeof(path)) < 0) {
        send_http_error(connfd, "400", "Bad Request",
                        "Invalid HTTP request URI.", 1);
        goto cleanup;
    }

    /* Check in-memory cache first */
    char cache_key[MAXLINE + 600];
    int has_cache_key = (build_cache_key(host, port, path,
                                         cache_key, sizeof(cache_key)) == 0);

    obj_buf = (char *)malloc(MAX_OBJECT_SIZE);
    if (!obj_buf) {
        send_http_error(connfd, "500", "Internal Server Error",
                        "Proxy failed to allocate memory.", 1);
        goto cleanup;
    }

    if (has_cache_key) {
        size_t cached_size = 0;
        if (cache_get(cache_key, obj_buf, MAX_OBJECT_SIZE, &cached_size)) {
            (void)rio_writen(connfd, obj_buf, cached_size);
            goto cleanup;
        }
    }

    /* Build outgoing HTTP/1.0 request */
    if (dynbuf_append_str(&out_req, "GET ") < 0 ||
        dynbuf_append_str(&out_req, path) < 0 ||
        dynbuf_append_str(&out_req, " HTTP/1.0\r\n") < 0) {
        send_http_error(connfd, "400", "Bad Request",
                        "Request too large.", 1);
        goto cleanup;
    }

    if (has_host_hdr) {
        if (dynbuf_append_str(&out_req, client_host_line) < 0) {
            send_http_error(connfd, "400", "Bad Request",
                            "Request too large.", 1);
            goto cleanup;
        }
    } else {
        char gen_host[600];
        if (strcmp(port, "80") == 0) {
            snprintf(gen_host, sizeof(gen_host), "Host: %s\r\n", host);
        } else {
            snprintf(gen_host, sizeof(gen_host), "Host: %s:%s\r\n", host, port);
        }
        if (dynbuf_append_str(&out_req, gen_host) < 0) {
            send_http_error(connfd, "400", "Bad Request",
                            "Request too large.", 1);
            goto cleanup;
        }
    }

    if (dynbuf_append_str(&out_req, user_agent_hdr) < 0 ||
        dynbuf_append_str(&out_req, "Connection: close\r\n") < 0 ||
        dynbuf_append_str(&out_req, "Proxy-Connection: close\r\n") < 0 ||
        (extra_hdrs.len > 0 && dynbuf_append(&out_req, extra_hdrs.data, extra_hdrs.len) < 0) ||
        dynbuf_append_str(&out_req, "\r\n") < 0) {
        send_http_error(connfd, "400", "Bad Request",
                        "Request too large.", 1);
        goto cleanup;
    }

    /* Connect to origin server and forward request */
    serverfd = connect_to_origin(host, port);
    if (serverfd < 0) {
        send_http_error(connfd, "502", "Bad Gateway",
                        "Proxy could not connect to origin server.", 1);
        goto cleanup;
    }

    if (rio_writen(serverfd, out_req.data, out_req.len) < 0) {
        send_http_error(connfd, "502", "Bad Gateway",
                        "Proxy failed to send request to origin server.", 1);
        goto cleanup;
    }

    /* Stream response from server to client while accumulating for cache */
    char io_buf[MAXBUF];
    size_t total_bytes = 0;
    int cacheable = has_cache_key;
    int server_err = 0;
    int client_err = 0;

    for (;;) {
        ssize_t nread = read(serverfd, io_buf, sizeof(io_buf));
        if (nread < 0) {
            if (errno == EINTR) {
                continue;
            }
            server_err = 1;
            break;
        }
        if (nread == 0) {
            break; /* Clean EOF */
        }

        if (cacheable) {
            if (total_bytes + (size_t)nread <= MAX_OBJECT_SIZE) {
                memcpy(obj_buf + total_bytes, io_buf, (size_t)nread);
            } else {
                cacheable = 0;
            }
        }
        total_bytes += (size_t)nread;

        if (rio_writen(connfd, io_buf, (size_t)nread) < 0) {
            client_err = 1;
            break;
        }
    }

    if (!server_err && !client_err && cacheable &&
        total_bytes > 0 && total_bytes <= MAX_OBJECT_SIZE) {
        cache_put(cache_key, obj_buf, total_bytes);
    }

cleanup:
    if (serverfd >= 0) {
        close(serverfd);
    }
    free(obj_buf);
    dynbuf_free(&out_req);
    dynbuf_free(&extra_hdrs);
}

static void *worker_thread(void *arg) {
    pthread_detach(pthread_self());
    int connfd = *(int *)arg;
    free(arg);

    handle_client(connfd);

    close(connfd);
    sem_post(&g_conn_sem);
    return NULL;
}

int main(int argc, char **argv) {
    if (argc != 2 || !is_valid_port(argv[1])) {
        fprintf(stderr, "Usage: %s <port>\n", argv[0]);
        exit(1);
    }

    /* Ignore SIGPIPE so broken client/server sockets do not terminate proxy */
    signal(SIGPIPE, SIG_IGN);

    cache_init();
    if (sem_init(&g_conn_sem, 0, MAX_CONCURRENT_CONNS) < 0) {
        perror("sem_init");
        exit(1);
    }

    int listenfd = open_listenfd(argv[1]);
    if (listenfd < 0) {
        fprintf(stderr, "Failed to listen on port %s\n", argv[1]);
        exit(1);
    }

    for (;;) {
        sem_wait_retry(&g_conn_sem);

        struct sockaddr_storage clientaddr;
        socklen_t clientlen = sizeof(clientaddr);
        int connfd = accept(listenfd, (SA *)&clientaddr, &clientlen);
        if (connfd < 0) {
            sem_post(&g_conn_sem);
            if (errno == EINTR) {
                continue;
            }
            if (errno == EMFILE || errno == ENFILE || errno == ECONNABORTED) {
                usleep(10000);
                continue;
            }
            continue;
        }

        int *connfdp = (int *)malloc(sizeof(int));
        if (!connfdp) {
            close(connfd);
            sem_post(&g_conn_sem);
            continue;
        }
        *connfdp = connfd;

        pthread_t tid;
        if (pthread_create(&tid, NULL, worker_thread, connfdp) != 0) {
            free(connfdp);
            close(connfd);
            sem_post(&g_conn_sem);
            continue;
        }
    }

    return 0;
}
