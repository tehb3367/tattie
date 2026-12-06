#ifndef TATTIE_IPC_H
#define TATTIE_IPC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef intptr_t TtIpcSocket;

#define TT_IPC_INVALID ((TtIpcSocket)-1)
#define TT_IPC_PATH_CAPACITY 1024u

typedef enum TtIpcListen {
    TT_IPC_LISTENING,
    TT_IPC_IN_USE,
    TT_IPC_LISTEN_FAILED
} TtIpcListen;

typedef enum TtIpcConnect {
    TT_IPC_CONNECTED,
    TT_IPC_NO_SERVER,
    TT_IPC_CONNECT_FAILED
} TtIpcConnect;

typedef enum TtIpcIo {
    TT_IPC_IO_DATA,
    TT_IPC_IO_WOULD_BLOCK,
    TT_IPC_IO_CLOSED,
    TT_IPC_IO_ERROR
} TtIpcIo;

typedef struct TtIpcServer {
    TtIpcSocket listener;
    char path[TT_IPC_PATH_CAPACITY];
    bool removed_stale;
} TtIpcServer;

bool tt_ipc_supported(void);
size_t tt_ipc_max_path(void);

TtIpcListen tt_ipc_listen(TtIpcServer *server, const char *path, char *err, size_t err_size);
TtIpcSocket tt_ipc_accept(TtIpcServer *server);
void tt_ipc_server_close(TtIpcServer *server);

TtIpcConnect tt_ipc_connect(const char *path, TtIpcSocket *out, char *err, size_t err_size);
TtIpcIo tt_ipc_recv(TtIpcSocket sock, char *buf, size_t capacity, size_t *received);
bool tt_ipc_wait_readable(TtIpcSocket sock, int timeout_ms);
bool tt_ipc_send_all(TtIpcSocket sock, const char *data, size_t len, int timeout_ms);
void tt_ipc_close(TtIpcSocket sock);

#endif
