#if !defined(_WIN32)
#define _XOPEN_SOURCE 700
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE 1
#endif
#endif

#if defined(_WIN32) && !defined(TATTIE_PLATFORM_WEB)
#include <winsock2.h>
#include <ws2tcpip.h>
#include <afunix.h>
#include <windows.h>
#endif

#include "ipc.h"

#include <stdio.h>
#include <string.h>

#if !defined(TATTIE_PLATFORM_WEB) && !defined(_WIN32)
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#endif

#if defined(TATTIE_PLATFORM_WEB)

bool tt_ipc_supported(void) {
    return false;
}

size_t tt_ipc_max_path(void) {
    return 0u;
}

TtIpcListen tt_ipc_listen(TtIpcServer *server, const char *path, char *err, size_t err_size) {
    (void)path;
    server->listener = TT_IPC_INVALID;
    server->path[0] = '\0';
    server->removed_stale = false;
    snprintf(err, err_size, "local sockets are not available in web builds");
    return TT_IPC_LISTEN_FAILED;
}

TtIpcSocket tt_ipc_accept(TtIpcServer *server) {
    (void)server;
    return TT_IPC_INVALID;
}

void tt_ipc_server_close(TtIpcServer *server) {
    server->listener = TT_IPC_INVALID;
}

TtIpcConnect tt_ipc_connect(const char *path, TtIpcSocket *out, char *err, size_t err_size) {
    (void)path;
    *out = TT_IPC_INVALID;
    snprintf(err, err_size, "local sockets are not available in web builds");
    return TT_IPC_CONNECT_FAILED;
}

TtIpcIo tt_ipc_recv(TtIpcSocket sock, char *buf, size_t capacity, size_t *received) {
    (void)sock;
    (void)buf;
    (void)capacity;
    *received = 0u;
    return TT_IPC_IO_ERROR;
}

bool tt_ipc_wait_readable(TtIpcSocket sock, int timeout_ms) {
    (void)sock;
    (void)timeout_ms;
    return false;
}

bool tt_ipc_send_all(TtIpcSocket sock, const char *data, size_t len, int timeout_ms) {
    (void)sock;
    (void)data;
    (void)len;
    (void)timeout_ms;
    return false;
}

void tt_ipc_close(TtIpcSocket sock) {
    (void)sock;
}

#else

#if defined(_WIN32)

typedef SOCKET NativeSocket;
typedef SOCKADDR_UN UnixAddress;
typedef WSAPOLLFD PollFd;
#define NATIVE_INVALID INVALID_SOCKET

static bool startup(void) {
    static bool started = false;
    if (!started) {
        WSADATA data;
        if (WSAStartup(MAKEWORD(2, 2), &data) != 0) {
            return false;
        }
        started = true;
    }
    return true;
}

static int last_error(void) {
    return WSAGetLastError();
}

static bool error_is_would_block(int code) {
    return code == WSAEWOULDBLOCK;
}

static bool error_is_no_server(int code) {
    return code == WSAECONNREFUSED;
}

static bool set_nonblocking(NativeSocket sock) {
    u_long mode = 1u;
    return ioctlsocket(sock, FIONBIO, &mode) == 0;
}

static void close_native(NativeSocket sock) {
    closesocket(sock);
}

static int poll_native(PollFd *fd, int timeout_ms) {
    return WSAPoll(fd, 1u, timeout_ms);
}

static bool path_exists(const char *path) {
    return GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES;
}

static bool path_is_socket(const char *path) {
    DWORD attributes = GetFileAttributesA(path);
    return attributes != INVALID_FILE_ATTRIBUTES &&
           (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0u &&
           (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0u;
}

static bool remove_path(const char *path) {
    return DeleteFileA(path) != 0;
}

static int send_native(NativeSocket sock, const char *data, size_t len) {
    int chunk = len > 65536u ? 65536 : (int)len;
    return send(sock, data, chunk, 0);
}

static int recv_native(NativeSocket sock, char *buf, size_t capacity) {
    int chunk = capacity > 65536u ? 65536 : (int)capacity;
    return recv(sock, buf, chunk, 0);
}

static const char *error_text(int code, char *buf, size_t size) {
    snprintf(buf, size, "winsock error %d", code);
    return buf;
}

#else

typedef int NativeSocket;
typedef struct sockaddr_un UnixAddress;
typedef struct pollfd PollFd;
#define NATIVE_INVALID (-1)

static bool startup(void) {
    return true;
}

static int last_error(void) {
    return errno;
}

static bool error_is_would_block(int code) {
    return code == EAGAIN || code == EWOULDBLOCK || code == EINTR;
}

static bool error_is_no_server(int code) {
    return code == ECONNREFUSED || code == ENOENT;
}

static bool set_nonblocking(NativeSocket sock) {
    int flags = fcntl(sock, F_GETFL, 0);
    return flags >= 0 && fcntl(sock, F_SETFL, flags | O_NONBLOCK) == 0;
}

static void close_native(NativeSocket sock) {
    close(sock);
}

static int poll_native(PollFd *fd, int timeout_ms) {
    return poll(fd, 1u, timeout_ms);
}

static bool path_exists(const char *path) {
    struct stat info;
    return lstat(path, &info) == 0;
}

static bool path_is_socket(const char *path) {
    struct stat info;
    return lstat(path, &info) == 0 && S_ISSOCK(info.st_mode);
}

static bool remove_path(const char *path) {
    return unlink(path) == 0;
}

static void no_sigpipe(NativeSocket sock) {
#if defined(SO_NOSIGPIPE)
    int one = 1;
    setsockopt(sock, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#else
    (void)sock;
#endif
}

static int send_native(NativeSocket sock, const char *data, size_t len) {
#if defined(MSG_NOSIGNAL)
    return (int)send(sock, data, len > 65536u ? 65536u : len, MSG_NOSIGNAL);
#else
    return (int)send(sock, data, len > 65536u ? 65536u : len, 0);
#endif
}

static int recv_native(NativeSocket sock, char *buf, size_t capacity) {
    return (int)recv(sock, buf, capacity > 65536u ? 65536u : capacity, 0);
}

static const char *error_text(int code, char *buf, size_t size) {
    snprintf(buf, size, "%s", strerror(code));
    return buf;
}

#endif

static NativeSocket to_native(TtIpcSocket sock) {
    return (NativeSocket)sock;
}

static TtIpcSocket from_native(NativeSocket sock) {
    return sock == NATIVE_INVALID ? TT_IPC_INVALID : (TtIpcSocket)sock;
}

bool tt_ipc_supported(void) {
    return true;
}

size_t tt_ipc_max_path(void) {
    UnixAddress address;
    return sizeof address.sun_path - 1u;
}

static bool make_address(const char *path, UnixAddress *address, char *err, size_t err_size) {
    memset(address, 0, sizeof *address);
    address->sun_family = AF_UNIX;
    size_t len = strlen(path);
    if (len == 0u || len >= sizeof address->sun_path) {
        snprintf(err, err_size,
                 "socket path '%s' is %zu bytes; local sockets allow at most %zu", path, len,
                 sizeof address->sun_path - 1u);
        return false;
    }
    memcpy(address->sun_path, path, len);
    return true;
}

static NativeSocket open_socket(void) {
    NativeSocket sock = socket(AF_UNIX, SOCK_STREAM, 0);
#if !defined(_WIN32)
    if (sock != NATIVE_INVALID) {
        no_sigpipe(sock);
        int flags = fcntl(sock, F_GETFD, 0);
        if (flags >= 0) {
            fcntl(sock, F_SETFD, flags | FD_CLOEXEC);
        }
    }
#endif
    return sock;
}

static TtIpcConnect connect_path(const char *path, NativeSocket *out, char *err,
                                 size_t err_size) {
    *out = NATIVE_INVALID;
    UnixAddress address;
    if (!make_address(path, &address, err, err_size)) {
        return TT_IPC_CONNECT_FAILED;
    }
    if (!startup()) {
        snprintf(err, err_size, "could not initialise sockets");
        return TT_IPC_CONNECT_FAILED;
    }
    if (!path_exists(path)) {
        snprintf(err, err_size, "no socket at '%s'", path);
        return TT_IPC_NO_SERVER;
    }
    NativeSocket sock = open_socket();
    if (sock == NATIVE_INVALID) {
        char text[128];
        snprintf(err, err_size, "could not create a local socket: %s",
                 error_text(last_error(), text, sizeof text));
        return TT_IPC_CONNECT_FAILED;
    }
    if (connect(sock, (const struct sockaddr *)&address, (int)sizeof address) != 0) {
        int code = last_error();
        char text[128];
        error_text(code, text, sizeof text);
        close_native(sock);
        snprintf(err, err_size, "could not connect to '%s': %s", path, text);
        return error_is_no_server(code) ? TT_IPC_NO_SERVER : TT_IPC_CONNECT_FAILED;
    }
    *out = sock;
    return TT_IPC_CONNECTED;
}

TtIpcListen tt_ipc_listen(TtIpcServer *server, const char *path, char *err, size_t err_size) {
    server->listener = TT_IPC_INVALID;
    server->path[0] = '\0';
    server->removed_stale = false;
    UnixAddress address;
    if (!make_address(path, &address, err, err_size)) {
        return TT_IPC_LISTEN_FAILED;
    }
    if (strlen(path) >= sizeof server->path) {
        snprintf(err, err_size, "socket path '%s' is too long", path);
        return TT_IPC_LISTEN_FAILED;
    }
    if (!startup()) {
        snprintf(err, err_size, "could not initialise sockets");
        return TT_IPC_LISTEN_FAILED;
    }
    if (path_exists(path)) {
        NativeSocket probe = NATIVE_INVALID;
        char probe_err[256];
        TtIpcConnect state = connect_path(path, &probe, probe_err, sizeof probe_err);
        if (state == TT_IPC_CONNECTED) {
            close_native(probe);
            snprintf(err, err_size, "another viewer is already listening on '%s'", path);
            return TT_IPC_IN_USE;
        }
        if (!path_is_socket(path)) {
            snprintf(err, err_size, "'%s' exists and is not a socket; remove it or pass --socket",
                     path);
            return TT_IPC_LISTEN_FAILED;
        }
        if (state != TT_IPC_NO_SERVER || !remove_path(path)) {
            snprintf(err, err_size, "could not remove the stale socket '%s'", path);
            return TT_IPC_LISTEN_FAILED;
        }
        server->removed_stale = true;
    }
    NativeSocket sock = open_socket();
    if (sock == NATIVE_INVALID) {
        char text[128];
        snprintf(err, err_size, "could not create a local socket: %s",
                 error_text(last_error(), text, sizeof text));
        return TT_IPC_LISTEN_FAILED;
    }
    if (bind(sock, (const struct sockaddr *)&address, (int)sizeof address) != 0) {
        char text[128];
        error_text(last_error(), text, sizeof text);
        close_native(sock);
        snprintf(err, err_size, "could not bind '%s': %s", path, text);
        return TT_IPC_LISTEN_FAILED;
    }
    if (listen(sock, 8) != 0 || !set_nonblocking(sock)) {
        char text[128];
        error_text(last_error(), text, sizeof text);
        close_native(sock);
        remove_path(path);
        snprintf(err, err_size, "could not listen on '%s': %s", path, text);
        return TT_IPC_LISTEN_FAILED;
    }
    memcpy(server->path, path, strlen(path) + 1u);
    server->listener = from_native(sock);
    return TT_IPC_LISTENING;
}

TtIpcSocket tt_ipc_accept(TtIpcServer *server) {
    if (server->listener == TT_IPC_INVALID) {
        return TT_IPC_INVALID;
    }
    NativeSocket sock = accept(to_native(server->listener), NULL, NULL);
    if (sock == NATIVE_INVALID) {
        return TT_IPC_INVALID;
    }
#if !defined(_WIN32)
    no_sigpipe(sock);
#endif
    if (!set_nonblocking(sock)) {
        close_native(sock);
        return TT_IPC_INVALID;
    }
    return from_native(sock);
}

void tt_ipc_server_close(TtIpcServer *server) {
    if (server->listener != TT_IPC_INVALID) {
        close_native(to_native(server->listener));
        server->listener = TT_IPC_INVALID;
        if (server->path[0] != '\0') {
            remove_path(server->path);
        }
    }
    server->path[0] = '\0';
}

TtIpcConnect tt_ipc_connect(const char *path, TtIpcSocket *out, char *err, size_t err_size) {
    NativeSocket sock = NATIVE_INVALID;
    TtIpcConnect state = connect_path(path, &sock, err, err_size);
    *out = state == TT_IPC_CONNECTED ? from_native(sock) : TT_IPC_INVALID;
    return state;
}

TtIpcIo tt_ipc_recv(TtIpcSocket sock, char *buf, size_t capacity, size_t *received) {
    *received = 0u;
    if (capacity == 0u) {
        return TT_IPC_IO_WOULD_BLOCK;
    }
    int n = recv_native(to_native(sock), buf, capacity);
    if (n > 0) {
        *received = (size_t)n;
        return TT_IPC_IO_DATA;
    }
    if (n == 0) {
        return TT_IPC_IO_CLOSED;
    }
    return error_is_would_block(last_error()) ? TT_IPC_IO_WOULD_BLOCK : TT_IPC_IO_ERROR;
}

bool tt_ipc_wait_readable(TtIpcSocket sock, int timeout_ms) {
    PollFd fd;
    memset(&fd, 0, sizeof fd);
    fd.fd = to_native(sock);
    fd.events = POLLIN;
    return poll_native(&fd, timeout_ms) > 0;
}

bool tt_ipc_send_all(TtIpcSocket sock, const char *data, size_t len, int timeout_ms) {
    size_t sent = 0u;
    while (sent < len) {
        int n = send_native(to_native(sock), data + sent, len - sent);
        if (n > 0) {
            sent += (size_t)n;
            continue;
        }
        if (n < 0 && error_is_would_block(last_error())) {
            PollFd fd;
            memset(&fd, 0, sizeof fd);
            fd.fd = to_native(sock);
            fd.events = POLLOUT;
            if (poll_native(&fd, timeout_ms) <= 0) {
                return false;
            }
            continue;
        }
        return false;
    }
    return true;
}

void tt_ipc_close(TtIpcSocket sock) {
    if (sock != TT_IPC_INVALID) {
        close_native(to_native(sock));
    }
}

#endif
