#include "net.h"
#include <ctype.h>
#include <fcntl.h>
#include <stdint.h>
#include <time.h>

#define CLIENTS 32
#define TRANSFERS 4
#define FILE_LIMIT (256 * 1024)
#define CHUNK_LIMIT 32768
struct transfer {
    int active, ended;
    char id[41];
    unsigned total, received, sequence;
    uint32_t recipients;
    time_t deadline;
};
#define FRAME_LIMIT (360 * 1024)
#define QUEUE_LIMIT (2 * 1024 * 1024)
struct client {
    int fd;
    char name[25], room[25];
    char *input, *output;
    size_t used, queued, sent;
    struct transfer transfers[TRANSFERS];
};
static struct client clients[CLIENTS];
static volatile sig_atomic_t running = 1;
static void stop_server(int signal_number) { (void)signal_number; running = 0; }

static void cancel_related(int index, const char *reason);

static void disconnect_client(struct client *c)
{
    int fd = c->fd;
    if (fd < 0) return;
    c->fd = -1;
    cancel_related((int)(c - clients), "A transfer participant disconnected");
    close(fd);
    free(c->input);
    free(c->output);
    memset(c, 0, sizeof *c);
    c->fd = -1;
}

/* Queue rather than blocking in send(): a slow receiver cannot stop all rooms. */
static void queue(struct client *c, const char *message)
{
    if (c->fd < 0) return;
    size_t size = strlen(message), pending = c->queued - c->sent;
    if (size + pending > QUEUE_LIMIT) { disconnect_client(c); return; }
    if (c->sent && pending) memmove(c->output, c->output + c->sent, pending);
    char *next = realloc(c->output, pending + size);
    if (!next) { disconnect_client(c); return; }
    c->output = next;
    memcpy(c->output + pending, message, size);
    c->sent = 0;
    c->queued = pending + size;
}

static int valid_identifier(const char *s)
{
    size_t length = strlen(s);
    if (!length || length > 24) return 0;
    for (size_t i = 0; i < length; ++i)
        if (!isalnum((unsigned char)s[i]) && s[i] != '_' && s[i] != '-') return 0;
    return 1;
}

static int valid_base64(const char *s, size_t limit)
{
    size_t n = strlen(s);
    if (n > limit || n % 4) return 0;
    size_t padding = 0;
    for (size_t i = 0; i < n; ++i) {
        if (s[i] == '=') { if (++padding > 2 || i < n - 2) return 0; }
        else if (padding || (!isalnum((unsigned char)s[i]) && s[i] != '+' && s[i] != '/')) return 0;
    }
    return 1;
}

static void broadcast(const char *room, const char *record)
{
    for (int i = 0; i < CLIENTS; ++i)
        if (clients[i].fd >= 0 && clients[i].name[0] && !strcmp(clients[i].room, room))
            queue(&clients[i], record);
}

static int identifier_limit(const char *text, size_t maximum)
{
    size_t n = strlen(text);
    if (!n || n > maximum) return 0;
    for (size_t i = 0; i < n; ++i)
        if (!isalnum((unsigned char)text[i]) && text[i] != '_' && text[i] != '-') return 0;
    return 1;
}

static int decimal(const char *text, unsigned maximum, unsigned *value)
{
    if (!*text) return 0;
    unsigned n = 0;
    for (; *text; ++text) {
        if (!isdigit((unsigned char)*text)) return 0;
        unsigned digit = (unsigned)(*text - '0');
        if (digit > maximum || n > (maximum - digit) / 10) return 0;
        n = n * 10 + digit;
    }
    *value = n;
    return 1;
}

static int split_fields(char *text, char **fields, int wanted)
{
    for (int i = 0; i < wanted; ++i) {
        fields[i] = text;
        char *tab = strchr(text, '\t');
        if (i == wanted - 1) return tab == NULL;
        if (!tab) return 0;
        *tab = 0;
        text = tab + 1;
    }
    return 0;
}

static size_t decoded_size(const char *text)
{
    size_t n = strlen(text), padding = 0;
    if (n && text[n - 1] == '=') ++padding;
    if (n > 1 && text[n - 2] == '=') ++padding;
    return n / 4 * 3 - padding;
}

static int hash_text(const char *text)
{
    if (strlen(text) != 64) return 0;
    for (int i = 0; i < 64; ++i)
        if (!isdigit((unsigned char)text[i]) && (text[i] < 'a' || text[i] > 'f')) return 0;
    return 1;
}

static void transfer_error(struct client *c, const char *id, const char *reason)
{
    char message[256];
    snprintf(message, sizeof message, "FERROR\t%s\t%s\n",
             identifier_limit(id, 40) ? id : "-", reason);
    queue(c, message);
}

static struct transfer *find_transfer(struct client *c, const char *id)
{
    for (int i = 0; i < TRANSFERS; ++i)
        if (c->transfers[i].active && !strcmp(c->transfers[i].id, id)) return &c->transfers[i];
    return NULL;
}

static void relay_transfer(const struct transfer *t, const char *record)
{
    /* Copy the snapshot because queue() may disconnect a slow peer and clear t. */
    uint32_t recipients = t->recipients;
    for (int i = 0; i < CLIENTS && t->active; ++i)
        if ((recipients & ((uint32_t)1u << i)) && clients[i].fd >= 0) queue(&clients[i], record);
}

static void abort_transfer(struct client *owner, struct transfer *t, const char *reason, int notify)
{
    char record[180], id[41];
    uint32_t recipients = t->recipients;
    strcpy(id, t->id);
    snprintf(record, sizeof record, "FCANCEL\t%s\t%s\t%s\n", owner->name, owner->room, id);
    memset(t, 0, sizeof *t); /* Clear before any queue callback can recurse. */
    for (int i = 0; i < CLIENTS; ++i)
        if ((recipients & ((uint32_t)1u << i)) && clients[i].fd >= 0) queue(&clients[i], record);
    if (notify && owner->fd >= 0) transfer_error(owner, id, reason);
}

static void cancel_related(int index, const char *reason)
{
    for (int i = 0; i < CLIENTS; ++i) {
        struct client *owner = &clients[i];
        for (int j = 0; j < TRANSFERS; ++j) {
            struct transfer *t = &owner->transfers[j];
            if (t->active && (i == index || (t->recipients & ((uint32_t)1u << index))))
                abort_transfer(owner, t, reason, 1);
        }
    }
}

static void expire_transfers(void)
{
    time_t now = time(NULL);
    for (int i = 0; i < CLIENTS; ++i)
        for (int j = 0; j < TRANSFERS; ++j) {
            struct transfer *t = &clients[i].transfers[j];
            if (t->active && t->deadline <= now) abort_transfer(&clients[i], t, "Transfer timed out", 1);
        }
}

static void reject_owned_transfer(struct client *c, const char *id, const char *reason)
{
    struct transfer *t = find_transfer(c, id);
    if (t) abort_transfer(c, t, reason, 1);
    else transfer_error(c, id, reason);
}

static void begin_transfer(struct client *c, char *argument)
{
    char *f[4];
    if (!split_fields(argument, f, 4)) { reject_owned_transfer(c, f[0], "FBEGIN fields invalid"); return; }
    struct transfer *duplicate = find_transfer(c, f[0]);
    if (duplicate) { abort_transfer(c, duplicate, "Duplicate transfer id", 1); return; }
    unsigned total;
    if (!identifier_limit(f[0], 40) || !*f[1] || !valid_base64(f[1], 344) ||
        decoded_size(f[1]) > 255 || !decimal(f[2], FILE_LIMIT, &total) || !hash_text(f[3])) {
        transfer_error(c, f[0], "Invalid transfer metadata"); return;
    }
    struct transfer *t = NULL;
    for (int i = 0; i < TRANSFERS; ++i) if (!c->transfers[i].active) { t = &c->transfers[i]; break; }
    if (!t) { transfer_error(c, f[0], "Too many active transfers"); return; }
    uint32_t recipients = 0;
    unsigned number = 0;
    for (int i = 0; i < CLIENTS; ++i) {
        struct client *peer = &clients[i];
        if (peer != c && peer->fd >= 0 && peer->name[0] && !strcmp(peer->room, c->room)) {
            recipients |= (uint32_t)1u << i;
            ++number;
        }
    }
    if (!number) { transfer_error(c, f[0], "No other user in this room"); return; }
    memset(t, 0, sizeof *t);
    t->active = 1;
    strcpy(t->id, f[0]);
    t->total = total;
    t->recipients = recipients;
    t->deadline = time(NULL) + 30;
    char record[700], ready[100];
    snprintf(record, sizeof record, "FBEGIN\t%s\t%s\t%s\t%s\t%u\t%s\n",
             c->name, c->room, f[0], f[1], total, f[3]);
    snprintf(ready, sizeof ready, "FREADY\t%s\t%u\n", f[0], number);
    queue(c, ready);
    if (c->fd >= 0 && t->active) relay_transfer(t, record);
}

static void data_transfer(struct client *c, char *argument)
{
    char *f[3];
    if (!split_fields(argument, f, 3)) { reject_owned_transfer(c, f[0], "FDATA fields invalid"); return; }
    struct transfer *t = find_transfer(c, f[0]);
    if (!t) { transfer_error(c, f[0], "Unknown transfer id"); return; }
    unsigned sequence;
    if (t->ended || !decimal(f[1], FILE_LIMIT, &sequence) || sequence != t->sequence ||
        !*f[2] || !valid_base64(f[2], 43692) || decoded_size(f[2]) > CHUNK_LIMIT ||
        decoded_size(f[2]) > t->total - t->received) {
        abort_transfer(c, t, "Invalid chunk sequence or size", 1); return;
    }
    t->received += (unsigned)decoded_size(f[2]);
    ++t->sequence;
    t->deadline = time(NULL) + 30;
    size_t size = strlen(f[2]) + 180;
    char *record = malloc(size);
    if (!record) { abort_transfer(c, t, "Out of memory", 1); return; }
    snprintf(record, size, "FDATA\t%s\t%s\t%s\t%u\t%s\n", c->name, c->room, t->id, sequence, f[2]);
    relay_transfer(t, record);
    free(record);
}

static void end_transfer(struct client *c, char *argument)
{
    char *extra = strchr(argument, '\t');
    if (extra) { *extra = 0; reject_owned_transfer(c, argument, "FEND fields invalid"); return; }
    struct transfer *t = find_transfer(c, argument);
    if (!t) { transfer_error(c, argument, "Unknown transfer id"); return; }
    if (t->ended || t->received != t->total) { abort_transfer(c, t, "Incomplete transfer", 1); return; }
    t->ended = 1;
    t->deadline = time(NULL) + 30;
    char record[180];
    snprintf(record, sizeof record, "FEND\t%s\t%s\t%s\n", c->name, c->room, t->id);
    relay_transfer(t, record);
}

static void acknowledge_transfer(struct client *receiver, char *argument)
{
    char *f[4];
    if (!split_fields(argument, f, 4)) { transfer_error(receiver, "-", "FACK fields invalid"); return; }
    struct client *owner = NULL;
    for (int i = 0; i < CLIENTS; ++i)
        if (clients[i].fd >= 0 && !strcmp(clients[i].name, f[0])) { owner = &clients[i]; break; }
    struct transfer *t = owner ? find_transfer(owner, f[1]) : NULL;
    uint32_t bit = (uint32_t)1u << (receiver - clients);
    int success = !strcmp(f[2], "OK"), failure = !strcmp(f[2], "ERROR");
    if (!t || !(t->recipients & bit) || strcmp(owner->room, receiver->room) ||
        (!success && !failure) || !valid_base64(f[3], 2048) || (success && !t->ended)) {
        transfer_error(receiver, f[1], "Receipt not allowed"); return;
    }
    char record[2300], id[41];
    strcpy(id, t->id);
    snprintf(record, sizeof record, "FACK\t%s\t%s\t%s\t%s\t%s\n",
             receiver->name, receiver->room, id, f[2], f[3]);
    if (failure) {
        queue(owner, record);
        if (t->active) abort_transfer(owner, t, "Receiver could not save file", 1);
        return;
    }
    t->recipients &= ~bit;
    int done = t->recipients == 0;
    if (done) memset(t, 0, sizeof *t);
    queue(owner, record);
    if (done) {
        char complete[80];
        snprintf(complete, sizeof complete, "FDONE\t%s\n", id);
        queue(owner, complete);
    }
}

static int handle_transfer(struct client *c, const char *command, char *argument)
{
    if (!strcmp(command, "FBEGIN")) begin_transfer(c, argument);
    else if (!strcmp(command, "FDATA")) data_transfer(c, argument);
    else if (!strcmp(command, "FEND")) end_transfer(c, argument);
    else if (!strcmp(command, "FACK")) acknowledge_transfer(c, argument);
    else if (!strcmp(command, "FCANCEL")) {
        char *extra = strchr(argument, '\t');
        if (extra) { *extra = 0; reject_owned_transfer(c, argument, "FCANCEL fields invalid"); return 1; }
        struct transfer *t = find_transfer(c, argument);
        if (!t) transfer_error(c, argument, "Unknown transfer id");
        else {
            char reply[80];
            snprintf(reply, sizeof reply, "FCANCELLED\t%s\n", t->id);
            abort_transfer(c, t, "Sender cancelled", 0);
            queue(c, reply);
        }
    } else return 0;
    return 1;
}

static void handle_line(struct client *c, char *line)
{
    char *argument = strchr(line, '\t');
    if (argument) *argument++ = 0;
    else argument = line + strlen(line);
    if (!strcmp(line, "REGISTER")) {
        if (c->name[0]) { queue(c, "ERROR\tAlready registered\n"); return; }
        if (!valid_identifier(argument)) { queue(c, "ERROR\tUse 1..24 letters, digits, _ or -\n"); return; }
        for (int i = 0; i < CLIENTS; ++i) {
            if (clients[i].fd >= 0 && !strcmp(clients[i].name, argument)) {
                queue(c, "ERROR\tName already in use\n"); return;
            }
        }
        strcpy(c->name, argument);
        strcpy(c->room, "lobby");
        queue(c, "OK\tRegistered; joined lobby\n");
        printf("REGISTER %s\n", c->name);
        return;
    }
    if (!c->name[0]) { queue(c, "ERROR\tRegister first\n"); return; }
    if (handle_transfer(c, line, argument)) return;
    if (!strcmp(line, "JOIN")) {
        if (!valid_identifier(argument)) { queue(c, "ERROR\tInvalid room name\n"); return; }
        if (strcmp(c->room, argument)) cancel_related((int)(c - clients), "A transfer participant changed room");
        if (c->fd < 0) return;
        strcpy(c->room, argument);
        char response[80];
        snprintf(response, sizeof response, "OK\tJoined %s\n", c->room);
        queue(c, response);
        printf("JOIN %s %s\n", c->name, c->room);
    } else if (!strcmp(line, "ROOMS") || !strcmp(line, "USERS")) {
        int rooms = !strcmp(line, "ROOMS");
        char response[1800] = "INFO\t";
        for (int i = 0; i < CLIENTS; ++i) {
            struct client *other = &clients[i];
            if (other->fd < 0 || !other->name[0]) continue;
            if (!rooms && strcmp(other->room, c->room)) continue;
            if (rooms) {
                int duplicate = 0;
                for (int j = 0; j < i; ++j)
                    if (clients[j].fd >= 0 && clients[j].name[0] && !strcmp(clients[j].room, other->room)) duplicate = 1;
                if (duplicate) continue;
            }
            strcat(response, rooms ? other->room : other->name);
            strcat(response, " ");
        }
        strcat(response, "\n");
        queue(c, response);
    } else if (!strcmp(line, "SAY") || !strcmp(line, "FILE")) {
        int file = !strcmp(line, "FILE");
        char *data = file ? strchr(argument, '\t') : NULL;
        if (file && !data) { queue(c, "ERROR\tFILE needs name and data\n"); return; }
        if (data) *data++ = 0;
        if (!valid_base64(argument, file ? 344 : 22000) ||
            (file && (!*argument || !valid_base64(data, 349528)))) {
            queue(c, "ERROR\tInvalid or oversized base64 payload\n"); return;
        }
        size_t size = strlen(argument) + (file ? strlen(data) : 0) + 128;
        char *record = malloc(size);
        if (!record) { disconnect_client(c); return; }
        if (file) snprintf(record, size, "FILE\t%s\t%s\t%s\t%s\n", c->name, c->room, argument, data);
        else snprintf(record, size, "CHAT\t%s\t%s\t%s\n", c->name, c->room, argument);
        char room[25];
        strcpy(room, c->room);
        broadcast(room, record);
        free(record);
    } else if (!strcmp(line, "QUIT")) disconnect_client(c);
    else queue(c, "ERROR\tUnknown command\n");
}

static void receive_client(struct client *c)
{
    ssize_t n = recv(c->fd, c->input + c->used, FRAME_LIMIT - c->used, 0);
    if (n < 0 && (errno == EAGAIN || errno == EINTR)) return;
    if (n <= 0) { disconnect_client(c); return; }
    /* Protocol records are UTF-8/base64 text; reject embedded NUL. */
    if (memchr(c->input + c->used, 0, (size_t)n)) { disconnect_client(c); return; }
    c->used += (size_t)n;
    for (;;) {
        char *newline = memchr(c->input, '\n', c->used);
        if (!newline) break;
        size_t size = (size_t)(newline - c->input) + 1;
        *newline = 0;
        if (size >= 2 && newline[-1] == '\r') newline[-1] = 0;
        handle_line(c, c->input);
        if (c->fd < 0) return;
        memmove(c->input, c->input + size, c->used - size);
        c->used -= size;
    }
    if (c->used == FRAME_LIMIT) disconnect_client(c);
}

int main(int argc, char **argv)
{
    if (argc > 2) { fprintf(stderr, "usage: %s [port]\n", argv[0]); return 2; }
    int port = argc == 2 ? parse_port(argv[1]) : 9000;
    int listener = listen_local(port);
    fcntl(listener, F_SETFL, O_NONBLOCK);
    signal(SIGPIPE, SIG_IGN);
    struct sigaction action = { .sa_handler = stop_server };
    sigemptyset(&action.sa_mask);
    sigaction(SIGINT, &action, NULL);
    sigaction(SIGTERM, &action, NULL);
    setvbuf(stdout, NULL, _IOLBF, 0);
    for (int i = 0; i < CLIENTS; ++i) clients[i].fd = -1;
    printf("Lab3 chat listening on 127.0.0.1:%d (select, %d clients)\n", port, CLIENTS);
    while (running) {
        fd_set read_set, write_set;
        FD_ZERO(&read_set); FD_ZERO(&write_set); FD_SET(listener, &read_set);
        int maxfd = listener;
        for (int i = 0; i < CLIENTS; ++i) {
            struct client *c = &clients[i];
            if (c->fd < 0) continue;
            FD_SET(c->fd, &read_set);
            if (c->queued > c->sent) FD_SET(c->fd, &write_set);
            if (c->fd > maxfd) maxfd = c->fd;
        }
        struct timeval timeout = { .tv_sec = 1 };
        int ready = select(maxfd + 1, &read_set, &write_set, NULL, &timeout);
        if (ready < 0) {
            if (errno == EINTR) continue;
            perror("select"); break;
        }
        expire_transfers();
        if (!ready) continue;
        /* Process existing sockets before accepting, avoiding stale readiness bits. */
        for (int i = 0; i < CLIENTS; ++i) {
            struct client *c = &clients[i];
            if (c->fd < 0) continue;
            if (FD_ISSET(c->fd, &read_set)) receive_client(c);
            if (c->fd >= 0 && FD_ISSET(c->fd, &write_set) && c->queued > c->sent) {
                ssize_t n = send(c->fd, c->output + c->sent, c->queued - c->sent, 0);
                if (n > 0) { c->sent += (size_t)n; if (c->sent == c->queued) c->sent = c->queued = 0; }
                else if (n == 0 || (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK)) disconnect_client(c);
            }
        }
        if (FD_ISSET(listener, &read_set)) {
            int fd = accept(listener, NULL, NULL);
            if (fd >= 0) {
                int slot = 0;
                while (slot < CLIENTS && clients[slot].fd >= 0) ++slot;
                if (slot == CLIENTS || fd >= FD_SETSIZE) close(fd);
                else {
                    struct client *c = &clients[slot];
                    c->input = malloc(FRAME_LIMIT + 1);
                    if (!c->input) close(fd);
                    else {
                        c->fd = fd;
                        fcntl(fd, F_SETFL, O_NONBLOCK);
                        queue(c, "INFO\tLab3 messenger: REGISTER first\n");
                    }
                }
            }
        }
    }
    for (int i = 0; i < CLIENTS; ++i) disconnect_client(&clients[i]);
    close(listener);
    return 0;
}
