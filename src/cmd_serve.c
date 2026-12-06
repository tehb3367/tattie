#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#if defined(_WIN32) && !defined(TATTIE_PLATFORM_WEB)
#include <winsock2.h>
#include <ws2tcpip.h>
#endif

#include "cli_util.h"

#include <signal.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "fs.h"
#include "json_out.h"

#if !defined(TATTIE_PLATFORM_WEB) && !defined(_WIN32)
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#endif

#ifndef TATTIE_SOURCE_DIR
#define TATTIE_SOURCE_DIR "."
#endif

#define SERVE_USAGE "usage: tattie serve [--port <n>] [--dir <path>] [--json]"
#define SERVE_DEFAULT_PORT 8080u
#define SERVE_DEFAULT_DIR TATTIE_SOURCE_DIR "/build/web"
#define SERVE_DEFAULT_PAGE "tattie.html"

static bool parse_port(const char *text, unsigned *out) {
    if (text[0] == '\0' || strlen(text) > 5u) {
        return false;
    }
    unsigned value = 0u;
    for (const char *p = text; *p != '\0'; ++p) {
        if (*p < '0' || *p > '9') {
            return false;
        }
        value = value * 10u + (unsigned)(*p - '0');
    }
    if (value > 65535u) {
        return false;
    }
    *out = value;
    return true;
}

#if !defined(TATTIE_PLATFORM_WEB)

#define SERVE_MAX_CLIENTS 32
#define SERVE_REQUEST_CAPACITY 16384u
#define SERVE_PATH_CAPACITY 2048u
#define SERVE_IDLE_SECONDS 10.0
#define SERVE_POLL_MS 250
#define SERVE_SEND_TIMEOUT_MS 5000
#define SERVE_SEND_CHUNK 65536u

#if defined(_WIN32)
typedef SOCKET ServeSocket;
typedef WSAPOLLFD ServePollFd;
typedef int ServeSockLen;
#define SERVE_INVALID_SOCKET INVALID_SOCKET
#else
typedef int ServeSocket;
typedef struct pollfd ServePollFd;
typedef socklen_t ServeSockLen;
#define SERVE_INVALID_SOCKET (-1)
#endif

typedef struct ServeClient {
    ServeSocket sock;
    time_t last_active;
    size_t len;
    char request[SERVE_REQUEST_CAPACITY];
} ServeClient;

typedef struct ServeState {
    const char *root;
    bool json_mode;
    ServeSocket listener;
    ServeClient clients[SERVE_MAX_CLIENTS];
} ServeState;

typedef struct MimeType {
    const char *extension;
    const char *type;
} MimeType;

static const MimeType mime_types[] = {
    {".html", "text/html; charset=utf-8"},
    {".js", "text/javascript; charset=utf-8"},
    {".mjs", "text/javascript; charset=utf-8"},
    {".wasm", "application/wasm"},
    {".css", "text/css; charset=utf-8"},
    {".json", "application/json"},
    {".jsonc", "application/json"},
    {".map", "application/json"},
    {".txt", "text/plain; charset=utf-8"},
    {".wgsl", "text/plain; charset=utf-8"},
    {".png", "image/png"},
    {".jpg", "image/jpeg"},
    {".jpeg", "image/jpeg"},
    {".svg", "image/svg+xml"},
    {".ico", "image/x-icon"},
    {".data", "application/octet-stream"},
};

static volatile sig_atomic_t serve_stop_requested = 0;

static void serve_on_signal(int sig) {
    (void)sig;
    serve_stop_requested = 1;
}

static void serve_close(ServeSocket sock) {
#if defined(_WIN32)
    closesocket(sock);
#else
    close(sock);
#endif
}

static int serve_wait(ServePollFd *fds, size_t count, int timeout_ms) {
#if defined(_WIN32)
    return WSAPoll(fds, (ULONG)count, timeout_ms);
#else
    return poll(fds, (nfds_t)count, timeout_ms);
#endif
}

static bool serve_wait_interrupted(void) {
#if defined(_WIN32)
    return WSAGetLastError() == WSAEINTR;
#else
    return errno == EINTR;
#endif
}

static bool serve_port_in_use(void) {
#if defined(_WIN32)
    int code = WSAGetLastError();
    return code == WSAEADDRINUSE || code == WSAEACCES;
#else
    return errno == EADDRINUSE;
#endif
}

static long serve_recv(ServeSocket sock, char *buf, size_t len) {
#if defined(_WIN32)
    return (long)recv(sock, buf, (int)len, 0);
#else
    return (long)recv(sock, buf, len, 0);
#endif
}

static bool serve_send_all(ServeSocket sock, const char *data, size_t len) {
    while (len > 0u) {
        size_t chunk = len > SERVE_SEND_CHUNK ? SERVE_SEND_CHUNK : len;
#if defined(_WIN32)
        long sent = (long)send(sock, data, (int)chunk, 0);
#else
        long sent = (long)send(sock, data, chunk, 0);
#endif
        if (sent <= 0) {
            return false;
        }
        data += sent;
        len -= (size_t)sent;
    }
    return true;
}

static void serve_set_send_timeout(ServeSocket sock) {
#if defined(_WIN32)
    DWORD timeout = (DWORD)SERVE_SEND_TIMEOUT_MS;
    (void)setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, (const char *)&timeout,
                     (ServeSockLen)sizeof timeout);
#else
    struct timeval timeout;
    timeout.tv_sec = SERVE_SEND_TIMEOUT_MS / 1000;
    timeout.tv_usec = (SERVE_SEND_TIMEOUT_MS % 1000) * 1000;
    (void)setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &timeout, (ServeSockLen)sizeof timeout);
#endif
}

static const char *mime_type_for(const char *path) {
    for (size_t i = 0; i < sizeof mime_types / sizeof mime_types[0]; ++i) {
        if (tt_path_has_extension(path, mime_types[i].extension)) {
            return mime_types[i].type;
        }
    }
    return "application/octet-stream";
}

static const char *status_text(int status) {
    switch (status) {
    case 200:
        return "OK";
    case 400:
        return "Bad Request";
    case 403:
        return "Forbidden";
    case 404:
        return "Not Found";
    case 405:
        return "Method Not Allowed";
    case 431:
        return "Request Header Fields Too Large";
    default:
        return "Internal Server Error";
    }
}

static int hex_value(char c) {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

static int decode_target(const char *target, size_t target_len, char *out, size_t out_size) {
    size_t n = 0u;
    for (size_t i = 0u; i < target_len; ++i) {
        char c = target[i];
        if (c == '?' || c == '#') {
            break;
        }
        if (c == '%') {
            if (i + 2u >= target_len) {
                return 400;
            }
            int hi = hex_value(target[i + 1u]);
            int lo = hex_value(target[i + 2u]);
            if (hi < 0 || lo < 0) {
                return 400;
            }
            c = (char)(hi * 16 + lo);
            i += 2u;
        }
        if (c == '\0' || c == '\\' || c == ':') {
            return 400;
        }
        if (n + 1u >= out_size) {
            return 400;
        }
        out[n++] = c;
    }
    out[n] = '\0';
    if (out[0] != '/') {
        return 400;
    }
    const char *segment = out;
    while (*segment != '\0') {
        ++segment;
        const char *end = strchr(segment, '/');
        size_t seg_len = end != NULL ? (size_t)(end - segment) : strlen(segment);
        if (seg_len == 2u && segment[0] == '.' && segment[1] == '.') {
            return 403;
        }
        segment += seg_len;
    }
    return 200;
}

static void send_simple(ServeSocket sock, int status, bool head) {
    char body[128];
    int body_len = snprintf(body, sizeof body, "%d %s\n", status, status_text(status));
    char header[512];
    int header_len = snprintf(header, sizeof header,
                              "HTTP/1.1 %d %s\r\n"
                              "Content-Type: text/plain; charset=utf-8\r\n"
                              "Content-Length: %d\r\n"
                              "Cache-Control: no-store\r\n"
                              "Connection: close\r\n"
                              "%s"
                              "\r\n",
                              status, status_text(status), body_len,
                              status == 405 ? "Allow: GET, HEAD\r\n" : "");
    if (header_len <= 0 || body_len <= 0) {
        return;
    }
    if (serve_send_all(sock, header, (size_t)header_len) && !head) {
        (void)serve_send_all(sock, body, (size_t)body_len);
    }
}

static int send_file(const ServeState *state, ServeSocket sock, const char *url_path, bool head) {
    char full[SERVE_PATH_CAPACITY];
    const char *relative = strcmp(url_path, "/") == 0 ? "/" SERVE_DEFAULT_PAGE : url_path;
    int full_len = snprintf(full, sizeof full, "%s%s", state->root, relative);
    if (full_len <= 0 || (size_t)full_len >= sizeof full) {
        send_simple(sock, 400, head);
        return 400;
    }
    if (tt_fs_path_kind(full) != TT_PATH_FILE) {
        send_simple(sock, 404, head);
        return 404;
    }
    char *data = NULL;
    size_t len = 0u;
    char err[256];
    if (!tt_fs_read_file(full, &data, &len, err, sizeof err)) {
        send_simple(sock, 500, head);
        return 500;
    }
    char header[512];
    int header_len = snprintf(header, sizeof header,
                              "HTTP/1.1 200 OK\r\n"
                              "Content-Type: %s\r\n"
                              "Content-Length: %llu\r\n"
                              "Cache-Control: no-store\r\n"
                              "X-Content-Type-Options: nosniff\r\n"
                              "Connection: close\r\n"
                              "\r\n",
                              mime_type_for(full), (unsigned long long)len);
    if (header_len > 0 && serve_send_all(sock, header, (size_t)header_len) && !head) {
        (void)serve_send_all(sock, data, len);
    }
    free(data);
    return 200;
}

static void log_request(const ServeState *state, const char *method, size_t method_len,
                        const char *target, size_t target_len, int status) {
    if (state->json_mode) {
        return;
    }
    int shown_method = method_len > 16u ? 16 : (int)method_len;
    int shown_target = target_len > 256u ? 256 : (int)target_len;
    fprintf(stderr, "tattie: serve: %.*s %.*s %d\n", shown_method, method, shown_target, target,
            status);
    fflush(stderr);
}

static void handle_request(const ServeState *state, ServeClient *client) {
    const char *req = client->request;
    const char *line_end = strstr(req, "\r\n");
    const char *method_end = strchr(req, ' ');
    if (line_end == NULL || method_end == NULL || method_end > line_end) {
        send_simple(client->sock, 400, false);
        log_request(state, "?", 1u, "?", 1u, 400);
        return;
    }
    const char *target = method_end + 1;
    const char *target_end = strchr(target, ' ');
    if (target_end == NULL || target_end > line_end) {
        target_end = line_end;
    }
    size_t method_len = (size_t)(method_end - req);
    size_t target_len = (size_t)(target_end - target);
    bool is_get = method_len == 3u && strncmp(req, "GET", 3u) == 0;
    bool is_head = method_len == 4u && strncmp(req, "HEAD", 4u) == 0;
    int status = 0;
    if (!is_get && !is_head) {
        status = 405;
        send_simple(client->sock, status, false);
    } else {
        char path[SERVE_PATH_CAPACITY];
        status = decode_target(target, target_len, path, sizeof path);
        if (status != 200) {
            send_simple(client->sock, status, is_head);
        } else {
            status = send_file(state, client->sock, path, is_head);
        }
    }
    log_request(state, req, method_len, target, target_len, status);
}

static void close_client(ServeClient *client) {
    if (client->sock != SERVE_INVALID_SOCKET) {
        serve_close(client->sock);
    }
    client->sock = SERVE_INVALID_SOCKET;
    client->len = 0u;
}

static void accept_client(ServeState *state, time_t now) {
    ServeSocket sock = accept(state->listener, NULL, NULL);
    if (sock == SERVE_INVALID_SOCKET) {
        return;
    }
    for (size_t i = 0; i < SERVE_MAX_CLIENTS; ++i) {
        ServeClient *client = &state->clients[i];
        if (client->sock == SERVE_INVALID_SOCKET) {
            client->sock = sock;
            client->len = 0u;
            client->request[0] = '\0';
            client->last_active = now;
            serve_set_send_timeout(sock);
            return;
        }
    }
    serve_close(sock);
}

static void read_client(const ServeState *state, ServeClient *client, time_t now) {
    size_t room = SERVE_REQUEST_CAPACITY - 1u - client->len;
    long got = serve_recv(client->sock, client->request + client->len, room);
    if (got <= 0) {
        close_client(client);
        return;
    }
    client->len += (size_t)got;
    client->request[client->len] = '\0';
    client->last_active = now;
    if (strstr(client->request, "\r\n\r\n") != NULL) {
        handle_request(state, client);
        close_client(client);
    } else if (client->len >= SERVE_REQUEST_CAPACITY - 1u) {
        if (strstr(client->request, "\r\n") != NULL) {
            handle_request(state, client);
        } else {
            send_simple(client->sock, 431, false);
        }
        close_client(client);
    }
}

static bool open_listener(ServeState *state, unsigned *port, char *err, size_t err_size) {
    ServeSocket sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (sock == SERVE_INVALID_SOCKET) {
        snprintf(err, err_size, "could not create a TCP socket");
        return false;
    }
#if !defined(_WIN32)
    int reuse = 1;
    (void)setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &reuse, (ServeSockLen)sizeof reuse);
#endif
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    if (inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr) != 1) {
        serve_close(sock);
        snprintf(err, err_size, "could not parse the loopback address");
        return false;
    }
    addr.sin_port = htons((unsigned short)*port);
    if (bind(sock, (const struct sockaddr *)&addr, (ServeSockLen)sizeof addr) != 0) {
        bool in_use = serve_port_in_use();
        serve_close(sock);
        if (in_use) {
            snprintf(err, err_size, "port %u is already in use (pick another with --port <n>)",
                     *port);
        } else {
            snprintf(err, err_size, "could not bind 127.0.0.1:%u", *port);
        }
        return false;
    }
    if (listen(sock, SERVE_MAX_CLIENTS) != 0) {
        serve_close(sock);
        snprintf(err, err_size, "could not listen on 127.0.0.1:%u", *port);
        return false;
    }
    struct sockaddr_in bound;
    memset(&bound, 0, sizeof bound);
    ServeSockLen bound_len = (ServeSockLen)sizeof bound;
    if (getsockname(sock, (struct sockaddr *)&bound, &bound_len) == 0) {
        *port = (unsigned)ntohs(bound.sin_port);
    }
    state->listener = sock;
    return true;
}

static int serve_loop(ServeState *state) {
    ServePollFd fds[1 + SERVE_MAX_CLIENTS];
    size_t owners[1 + SERVE_MAX_CLIENTS];
    while (!serve_stop_requested) {
        size_t count = 0u;
        memset(fds, 0, sizeof fds);
        fds[count].fd = state->listener;
        fds[count].events = POLLIN;
        owners[count] = 0u;
        ++count;
        for (size_t i = 0; i < SERVE_MAX_CLIENTS; ++i) {
            if (state->clients[i].sock != SERVE_INVALID_SOCKET) {
                fds[count].fd = state->clients[i].sock;
                fds[count].events = POLLIN;
                owners[count] = i;
                ++count;
            }
        }
        int ready = serve_wait(fds, count, SERVE_POLL_MS);
        if (ready < 0) {
            if (serve_stop_requested || serve_wait_interrupted()) {
                continue;
            }
            tt_cli_error(state->json_mode, "serve", "waiting for connections failed");
            return TT_EXIT_FAILURE;
        }
        time_t now = time(NULL);
        for (size_t k = 1u; k < count; ++k) {
            if ((fds[k].revents & (POLLIN | POLLERR | POLLHUP)) != 0) {
                read_client(state, &state->clients[owners[k]], now);
            }
        }
        if ((fds[0].revents & POLLIN) != 0) {
            accept_client(state, now);
        }
        for (size_t i = 0; i < SERVE_MAX_CLIENTS; ++i) {
            ServeClient *client = &state->clients[i];
            if (client->sock != SERVE_INVALID_SOCKET &&
                difftime(now, client->last_active) > SERVE_IDLE_SECONDS) {
                close_client(client);
            }
        }
    }
    return TT_EXIT_OK;
}

static void print_listening(bool json_mode, const char *root, unsigned port) {
    char url[64];
    snprintf(url, sizeof url, "http://127.0.0.1:%u/", port);
    if (json_mode) {
        fputs("{\"ok\":true,\"command\":\"serve\",\"url\":", stdout);
        tt_json_write_string(stdout, url);
        fprintf(stdout, ",\"port\":%u,\"root\":", port);
        tt_json_write_string(stdout, root);
        fputs("}\n", stdout);
    } else {
        printf("tattie: serving %s at %s (Ctrl-C stops)\n", root, url);
    }
    fflush(stdout);
}

static int serve_run(const char *root, unsigned port, bool json_mode) {
    ServeState *state = calloc(1u, sizeof *state);
    if (state == NULL) {
        tt_cli_error(json_mode, "serve", "out of memory");
        return TT_EXIT_FAILURE;
    }
    state->root = root;
    state->json_mode = json_mode;
    state->listener = SERVE_INVALID_SOCKET;
    for (size_t i = 0; i < SERVE_MAX_CLIENTS; ++i) {
        state->clients[i].sock = SERVE_INVALID_SOCKET;
    }

#if defined(_WIN32)
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        free(state);
        tt_cli_error(json_mode, "serve", "could not initialise Winsock");
        return TT_EXIT_FAILURE;
    }
#else
    signal(SIGPIPE, SIG_IGN);
#endif

    char err[256];
    int rc = TT_EXIT_OK;
    if (!open_listener(state, &port, err, sizeof err)) {
        tt_cli_error(json_mode, "serve", "%s", err);
        rc = TT_EXIT_FAILURE;
    } else {
        signal(SIGINT, serve_on_signal);
        signal(SIGTERM, serve_on_signal);
        print_listening(json_mode, root, port);
        rc = serve_loop(state);
        for (size_t i = 0; i < SERVE_MAX_CLIENTS; ++i) {
            close_client(&state->clients[i]);
        }
        serve_close(state->listener);
    }

#if defined(_WIN32)
    WSACleanup();
#endif
    free(state);
    return rc;
}

#endif

int tt_cmd_serve(int argc, char **argv, bool json_mode) {
    unsigned port = SERVE_DEFAULT_PORT;
    const char *dir = NULL;
    bool has_port = false;
    for (int i = 0; i < argc; ++i) {
        const char *arg = argv[i];
        if (tt_cli_is_json_flag(arg)) {
            continue;
        }
        if (strcmp(arg, "--port") == 0 || strcmp(arg, "--dir") == 0) {
            bool is_port = strcmp(arg, "--port") == 0;
            if (is_port ? has_port : dir != NULL) {
                return tt_cli_usage_error(json_mode, "serve", "option %s given more than once",
                                          arg);
            }
            if (i + 1 >= argc) {
                return tt_cli_usage_error(json_mode, "serve", "missing value for %s (%s)", arg,
                                          SERVE_USAGE);
            }
            const char *value = argv[++i];
            if (is_port) {
                if (!parse_port(value, &port)) {
                    return tt_cli_usage_error(json_mode, "serve",
                                              "--port expects a whole number from 0 to 65535, "
                                              "got '%s'",
                                              value);
                }
                has_port = true;
            } else {
                dir = value;
            }
            continue;
        }
        return tt_cli_usage_error(json_mode, "serve", "unexpected argument for serve: '%s' (%s)",
                                  arg, SERVE_USAGE);
    }

#if defined(TATTIE_PLATFORM_WEB)
    (void)port;
    (void)dir;
    tt_cli_error(json_mode, "serve", "tattie serve is only available on native desktop builds");
    return TT_EXIT_FAILURE;
#else
    const char *root = dir != NULL ? dir : SERVE_DEFAULT_DIR;
    if (tt_fs_path_kind(root) != TT_PATH_DIRECTORY) {
        tt_cli_error(json_mode, "serve", "'%s' is not a directory%s", root,
                     dir == NULL ? " (run 'tattie build --web' first)" : "");
        return TT_EXIT_FAILURE;
    }
    if (dir == NULL) {
        char page[SERVE_PATH_CAPACITY];
        snprintf(page, sizeof page, "%s/%s", root, SERVE_DEFAULT_PAGE);
        if (tt_fs_path_kind(page) != TT_PATH_FILE) {
            tt_cli_error(json_mode, "serve", "'%s' not found (run 'tattie build --web' first)",
                         page);
            return TT_EXIT_FAILURE;
        }
    }
    return serve_run(root, port, json_mode);
#endif
}
