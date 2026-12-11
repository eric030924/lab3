/* Lab3 step 5: lecture 11-2 TCP socket/connect/send/recv/close flow. */
#include "net.h"
#include <sys/time.h>

#define MESSAGE_LIMIT 1024

int main(int argc, char **argv)
{
    if (argc != 1 && argc != 3) {
        fprintf(stderr, "Usage: %s [port message]\n", argv[0]); return 2;
    }
    int port = argc == 3 ? parse_port(argv[1]) : 9001;
    const char *message = argc == 3 ? argv[2] : "Hello TCP";
    size_t length = strlen(message);
    if (length > MESSAGE_LIMIT || strchr(message, '\n')) {
        fprintf(stderr, "Message must be one line, at most 1024 bytes.\n"); return 2;
    }
    signal(SIGPIPE, SIG_IGN);
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) { perror("socket"); return 1; }
    struct timeval timeout = { .tv_sec = 5 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof timeout);
    struct sockaddr_in address = { .sin_family = AF_INET,
        .sin_port = htons((unsigned short)port) };
    inet_pton(AF_INET, "127.0.0.1", &address.sin_addr);
    if (connect(fd, (struct sockaddr *)&address, sizeof address) < 0) {
        perror("connect"); close(fd); return 1;
    }
    printf("SEND: %s\n", message);
    if (send_all(fd, message, length) < 0 || send_all(fd, "\n", 1) < 0) {
        perror("send"); close(fd); return 1;
    }
    shutdown(fd, SHUT_WR);
    char reply[MESSAGE_LIMIT + 1];
    size_t used = 0;
    int complete = 0;
    while (used < sizeof reply) {
        ssize_t count = recv(fd, reply + used, sizeof reply - used, 0);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) break;
        used += (size_t)count;
        if (memchr(reply, '\n', used)) { complete = 1; break; }
    }
    close(fd);
    int matches = complete && used == length + 1 &&
        !memcmp(reply, message, length) && reply[length] == '\n';
    printf("RECV: %.*s", (int)used, reply);
    if (!complete) putchar('\n');
    puts(matches ? "ECHO PASS: received bytes match sent message" : "ECHO FAIL");
    return matches ? 0 : 1;
}
