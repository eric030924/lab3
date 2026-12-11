#include "net.h"

static void base64(const unsigned char *input, size_t n, char *output)
{
    static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t j = 0;
    for (size_t i = 0; i < n; i += 3) {
        unsigned value = (unsigned)input[i] << 16;
        if (i + 1 < n) value |= (unsigned)input[i + 1] << 8;
        if (i + 2 < n) value |= input[i + 2];
        output[j++] = alphabet[(value >> 18) & 63];
        output[j++] = alphabet[(value >> 12) & 63];
        output[j++] = i + 1 < n ? alphabet[(value >> 6) & 63] : '=';
        output[j++] = i + 2 < n ? alphabet[value & 63] : '=';
    }
    output[j] = 0;
}

static void show_line(char *line)
{
    if (strncmp(line, "CHAT\t", 5)) { puts(line); return; }
    char *name = line + 5, *room = strchr(name, '\t');
    if (!room) return;
    *room++ = 0;
    char *data = strchr(room, '\t');
    if (!data) return;
    *data++ = 0;
    printf("[%s] %s: ", room, name);
    unsigned value = 0;
    int bits = 0;
    const char *alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    for (; *data && *data != '='; ++data) {
        const char *digit = strchr(alphabet, *data);
        if (!digit) break;
        value = (value << 6) | (unsigned)(digit - alphabet);
        bits += 6;
        if (bits >= 8) { bits -= 8; putchar((value >> bits) & 255); }
    }
    putchar('\n');
}

int main(int argc, char **argv)
{
    if (argc < 2 || argc > 3 || strlen(argv[1]) > 24) {
        fprintf(stderr, "usage: %s NAME [port]\n", argv[0]); return 2;
    }
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    int port = argc == 3 ? parse_port(argv[2]) : 9000;
    struct sockaddr_in server = { .sin_family = AF_INET, .sin_port = htons((unsigned short)port) };
    inet_pton(AF_INET, "127.0.0.1", &server.sin_addr);
    if (fd < 0 || connect(fd, (struct sockaddr *)&server, sizeof server) < 0) { perror("connect"); return 1; }
    signal(SIGPIPE, SIG_IGN);
    char command[12000];
    snprintf(command, sizeof command, "REGISTER\t%s\n", argv[1]);
    if (send_all(fd, command, strlen(command)) < 0) return 1;
    puts("Type text, /join ROOM, /rooms, /users, /quit. File transfers use the GUI client.");
    char incoming[360 * 1024 + 1];
    size_t used = 0;
    for (;;) {
        fd_set set;
        FD_ZERO(&set); FD_SET(fd, &set); FD_SET(STDIN_FILENO, &set);
        if (select(fd + 1, &set, NULL, NULL, NULL) < 0) { if (errno == EINTR) continue; break; }
        if (FD_ISSET(fd, &set)) {
            ssize_t n = recv(fd, incoming + used, sizeof incoming - 1 - used, 0);
            if (n <= 0) break;
            used += (size_t)n;
            incoming[used] = 0;
            char *newline;
            while ((newline = memchr(incoming, '\n', used))) {
                size_t length = (size_t)(newline - incoming) + 1;
                *newline = 0;
                if (!strncmp(incoming, "FILE\t", 5)) puts("[file] A room member sent a file; use the GUI to save it.");
                else show_line(incoming);
                memmove(incoming, incoming + length, used - length);
                used -= length;
            }
            if (used == sizeof incoming - 1) break;
        }
        if (FD_ISSET(STDIN_FILENO, &set)) {
            char text[8000];
            if (!fgets(text, sizeof text, stdin)) break;
            text[strcspn(text, "\r\n")] = 0;
            if (!strcmp(text, "/quit")) break;
            if (!strncmp(text, "/join ", 6)) snprintf(command, sizeof command, "JOIN\t%s\n", text + 6);
            else if (!strcmp(text, "/rooms")) strcpy(command, "ROOMS\n");
            else if (!strcmp(text, "/users")) strcpy(command, "USERS\n");
            else {
                char encoded[11000];
                base64((const unsigned char *)text, strlen(text), encoded);
                snprintf(command, sizeof command, "SAY\t%s\n", encoded);
            }
            if (send_all(fd, command, strlen(command)) < 0) break;
        }
    }
    close(fd);
    return 0;
}
