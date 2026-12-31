// Minimal AF_UNIX socket shim for a direct Hyprland IPC client.
// Replaces repeated `hyprctl` subprocess forks with direct `.socket.sock`
// request/response and non-blocking `.socket2.sock` event streaming.

#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

static int bs_unix_connect(const uint8_t *sock, uint64_t sock_len, int nonblock) {
    if (!sock || sock_len == 0u) return -1;
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    if (sock_len >= sizeof(addr.sun_path)) return -1;
    addr.sun_family = AF_UNIX;
    memcpy(addr.sun_path, sock, (size_t)sock_len);
    addr.sun_path[sock_len] = '\0';

    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;

    if (nonblock) {
        int fl = fcntl(fd, F_GETFL, 0);
        if (fl >= 0) (void)fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    }

    int rc = connect(fd, (const struct sockaddr *)&addr, sizeof(addr));
    if (rc < 0 && !(nonblock && errno == EINPROGRESS)) {
        close(fd);
        return -1;
    }
    return fd;
}

static int bs_wait_fd(int fd, short events, int timeout_ms) {
    struct pollfd pfd = { .fd = fd, .events = events, .revents = 0 };
    for (;;) {
        int pr = poll(&pfd, 1, timeout_ms);
        if (pr < 0 && errno == EINTR) continue;
        return pr;
    }
}

uint64_t bs_hypr_query(
    const uint8_t *sock, uint64_t sock_len,
    const uint8_t *req, uint64_t req_len,
    uint8_t *out, uint64_t out_cap
) {
    if (!sock || !req || req_len == 0u || !out || out_cap == 0u) return 0u;
    int fd = bs_unix_connect(sock, sock_len, 1);
    if (fd < 0) return 0u;

    // Wait briefly for non-blocking connect completion.
    if (bs_wait_fd(fd, POLLOUT, 200) <= 0) {
        close(fd);
        return 0u;
    }
    int so_err = 0;
    socklen_t so_len = (socklen_t)sizeof(so_err);
    if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &so_len) < 0 || so_err != 0) {
        close(fd);
        return 0u;
    }

    // Send full request.
    uint64_t sent = 0u;
    while (sent < req_len) {
        ssize_t n = send(fd, req + sent, (size_t)(req_len - sent), MSG_NOSIGNAL);
        if (n > 0) {
            sent += (uint64_t)n;
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            if (bs_wait_fd(fd, POLLOUT, 200) <= 0) {
                close(fd);
                return 0u;
            }
        } else {
            close(fd);
            return 0u;
        }
    }

    // Read full response until EOF or buffer full.
    uint64_t total = 0u;
    while (total < out_cap) {
        if (bs_wait_fd(fd, POLLIN, 250) <= 0) break;
        ssize_t n = recv(fd, out + total, (size_t)(out_cap - total), 0);
        if (n > 0) {
            total += (uint64_t)n;
        } else if (n == 0) {
            break;
        } else if (errno == EINTR) {
            continue;
        } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
            continue;
        } else {
            break;
        }
    }

    close(fd);
    return total;
}

int64_t bs_hypr_events_open(const uint8_t *sock, uint64_t sock_len) {
    return (int64_t)bs_unix_connect(sock, sock_len, 1);
}

// Returns:
//   0            : no events ready right now
//   1..out_cap   : bytes read into `out`
//   UINT64_MAX   : socket closed / error (caller should close and reconnect)
uint64_t bs_hypr_events_poll(int64_t fd, uint8_t *out, uint64_t out_cap) {
    if (fd < 0 || !out || out_cap == 0u) return UINT64_MAX;
    int sfd = (int)fd;
    uint64_t total = 0u;
    while (total < out_cap) {
        ssize_t n = recv(sfd, out + total, (size_t)(out_cap - total), 0);
        if (n > 0) {
            total += (uint64_t)n;
        } else if (n == 0) {
            return total > 0u ? total : UINT64_MAX;
        } else if (errno == EINTR) {
            continue;
        } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
            return total;
        } else {
            return total > 0u ? total : UINT64_MAX;
        }
    }
    return total;
}

void bs_hypr_events_close(int64_t fd) {
    if (fd >= 0) close((int)fd);
}
