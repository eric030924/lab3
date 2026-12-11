/* Lab3 step 5: lecture 11-2 TCP socket/bind/listen/accept/recv/send flow. */
#include "net.h"
#include <sys/time.h>

#define MESSAGE_LIMIT 1024
static volatile sig_atomic_t running = 1;
static void stop_server(int number) { (void)number; running = 0; }

static void echo_connection(int fd)
{
    char buffer[MESSAGE_LIMIT + 1];
    size_t used = 0;
    struct timeval timeout = { .tv_sec = 5 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof timeout);
    while (running && used < sizeof buffer) {
        ssize_t count = recv(fd, buffer + used, sizeof buffer - used, 0);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) break;
        used += (size_t)count;
        char *newline = memchr(buffer, '\n', used);
        if (newline) {
            size_t size = (size_t)(newline - buffer) + 1;
            if (send_all(fd, buffer, size) == 0) {
                printf("ECHO %zu bytes: %.*s", size, (int)size, buffer);
                fflush(stdout);
            }
            return;
        }
    }
    fprintf(stderr, "Rejected: expected one newline-terminated message, maximum 1024 bytes.\n");
}

int main(int argc, char **argv)
{
    if (argc > 2) { fprintf(stderr, "Usage: %s [port]\n", argv[0]); return 2; }
    int port = argc == 2 ? parse_port(argv[1]) : 9001;
    struct sigaction action = {0};
    action.sa_handler = stop_server;
    sigemptyset(&action.sa_mask);
    sigaction(SIGINT, &action, NULL);
    sigaction(SIGTERM, &action, NULL);
    signal(SIGPIPE, SIG_IGN);

    int server = socket(AF_INET, SOCK_STREAM, 0);
    if (server < 0) { perror("socket"); return 1; }
    int yes = 1;
    setsockopt(server, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);
    struct sockaddr_in address = { .sin_family = AF_INET,
        .sin_port = htons((unsigned short)port) };
    inet_pton(AF_INET, "127.0.0.1", &address.sin_addr);
    if (bind(server, (struct sockaddr *)&address, sizeof address) < 0 ||
        listen(server, 5) < 0) {
        perror("bind/listen"); close(server); return 1;
    }
    printf("TCP echo server listening on 127.0.0.1:%d\n", port);
    fflush(stdout);
    while (running) {
        struct sockaddr_in peer;
        socklen_t length = sizeof peer;
        int client = accept(server, (struct sockaddr *)&peer, &length);
        if (client < 0) {
            if (errno == EINTR) continue;
            perror("accept"); break;
        }
        printf("ACCEPT %s\n", inet_ntoa(peer.sin_addr));
        echo_connection(client);
        close(client);
    }
    close(server);
    puts("TCP echo server stopped");
    return 0;
}
