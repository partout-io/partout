/*
 * SPDX-FileCopyrightText: 2026 Davide De Rosa
 *
 * SPDX-License-Identifier: GPL-3.0
 */

#include "portable/socket.h"

/* Windows uses SOCKET for I/O and HANDLE for watching.  */
struct __pp_socket_struct {
    pp_socket_fd fd;
    bool unconnected;
    bool dual_stack;
    pp_fd handle;
    long event_mask;
};

typedef int os_socklen_t;

static inline int pp_socket_last_error(void) {
    return WSAGetLastError();
}

static inline void local_print_error(const char *msg) {
    const int error = WSAGetLastError();
    pp_clog_v(PPLogLevelFault, "%s failed with error %d", msg, error);
    WSASetLastError(error);
}

static inline bool local_platform_init(void) {
    const int status = pp_io_init();
    if (status != 0) {
        WSASetLastError(status);
        local_print_error("WSAStartup()");
        return false;
    }
    return true;
}

static inline pp_socket_fd local_invalid_fd(void) {
    return INVALID_SOCKET;
}

static inline pp_fd local_invalid_watch_fd(void) {
    return INVALID_HANDLE_VALUE;
}

static inline pp_fd local_socket_watch_fd(const pp_socket sock) {
    if (sock->handle == WSA_INVALID_EVENT || !pp_fd_is_valid(sock->handle)) {
        return local_invalid_watch_fd();
    }
    return sock->handle;
}

static inline void local_set_not_socket_error(void) {
    WSASetLastError(WSAENOTSOCK);
}

static inline void local_set_timeout_error(void) {
    WSASetLastError(WSAETIMEDOUT);
}

static inline void local_set_reset_error(void) {
    WSASetLastError(WSAECONNRESET);
}

static inline void local_set_error(int err) {
    WSASetLastError(err);
}

static inline bool local_is_connect_pending(void) {
    const int err = WSAGetLastError();
    return err == WSAEWOULDBLOCK || err == WSAEINPROGRESS;
}

static inline int local_close_fd(pp_socket_fd fd) {
    /* Preserve connect errors for the caller of pp_socket_open. */
    const int error = WSAGetLastError();
    const int result = closesocket(fd);
    if (!result) WSASetLastError(error);
    return result;
}

static inline int local_recv_fd(pp_socket_fd fd, void *dst, size_t dst_len) {
    return (int)recv(fd, dst, (int)dst_len, 0);
}

static inline int local_send_fd(pp_socket_fd fd, const void *src, size_t src_len) {
    return (int)send(fd, src, (int)src_len, 0);
}

static inline bool local_init_socket(pp_socket sock) {
    if (!sock || local_is_invalid_fd(sock->fd)) {
        local_set_not_socket_error();
        return false;
    }
    sock->handle = WSACreateEvent();
    if (sock->handle == WSA_INVALID_EVENT) {
        local_print_error("WSACreateEvent()");
        return false;
    }
    if (WSAEventSelect(sock->fd, sock->handle, FD_READ | FD_WRITE | FD_CLOSE) == SOCKET_ERROR) {
        local_print_error("WSAEventSelect()");
        WSACloseEvent(sock->handle);
        sock->handle = WSA_INVALID_EVENT;
        return false;
    }
    sock->event_mask = FD_READ | FD_WRITE | FD_CLOSE;
    return true;
}

static inline void local_cleanup_socket(pp_socket sock) {
    if (!sock || sock->handle == WSA_INVALID_EVENT || !pp_fd_is_valid(sock->handle)) return;
    if (!local_is_invalid_fd(sock->fd)) {
        (void)WSAEventSelect(sock->fd, WSA_INVALID_EVENT, 0);
    }
    WSACloseEvent(sock->handle);
    sock->handle = WSA_INVALID_EVENT;
}

static inline bool local_is_interrupted(void) {
    return WSAGetLastError() == WSAEINTR;
}

static inline bool local_is_wouldblock(void) {
    return WSAGetLastError() == WSAEWOULDBLOCK;
}

static inline bool local_is_nobufs(void) {
    return WSAGetLastError() == WSAENOBUFS;
}

int pp_socket_set_nonblocking(pp_socket_fd fd) {
    u_long mode = 1;
    if (ioctlsocket(fd, FIONBIO, &mode) == SOCKET_ERROR) {
        local_print_error("ioctlsocket(): set");
        return -1;
    }
    return 0;
}

bool pp_socket_set_event_mask(pp_socket sock, bool read, bool write) {
    if (!local_is_valid_socket(sock)) {
        local_set_not_socket_error();
        return false;
    }
    long events = (read || write) ? FD_CLOSE : 0;
    if (read) events |= FD_READ;
    if (write) events |= FD_WRITE;
    if (events == sock->event_mask) return true;
    if (WSAEventSelect(sock->fd, sock->handle, events) == SOCKET_ERROR) {
        local_print_error("WSAEventSelect()");
        return false;
    }
    sock->event_mask = events;
    return true;
}

bool pp_socket_reset_events(pp_socket sock) {
    if (!local_is_valid_socket(sock)) {
        local_set_not_socket_error();
        return false;
    }
    WSANETWORKEVENTS events;
    if (WSAEnumNetworkEvents(sock->fd, sock->handle, &events) == SOCKET_ERROR) {
        local_print_error("WSAEnumNetworkEvents()");
        return false;
    }
    return true;
}
