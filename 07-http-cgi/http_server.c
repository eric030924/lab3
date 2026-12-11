#define _XOPEN_SOURCE 700
#include "net.h"
#include <ctype.h>
#include <limits.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>

#define HEADER_LIMIT 16384
#define BODY_LIMIT 65536
#define CGI_LIMIT (1024 * 1024)
static volatile sig_atomic_t running = 1;
static void stop_server(int number) { (void)number; running = 0; }

static void response(int fd, int status, const char *reason, const char *type,
                     const void *body, size_t size)
{
    char header[512];
    int n = snprintf(header, sizeof header,
        "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n",
        status, reason, type, size);
    if (send_all(fd, header, (size_t)n) == 0) send_all(fd, body, size);
}

static void error_response(int fd, int code, const char *reason)
{
    response(fd, code, reason, "text/plain; charset=utf-8", reason, strlen(reason));
}

static int hex_value(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int decode_path(const char *url, char *path, size_t capacity)
{
    size_t used = 0;
    while (*url) {
        int c = (unsigned char)*url++;
        if (c == '%') {
            if (!url[0] || !url[1]) return -1;
            int a = hex_value(url[0]), b = hex_value(url[1]);
            if (a < 0 || b < 0) return -1;
            c = a * 16 + b;
            url += 2;
        }
        if (c < 32 || c == 127 || c == '\\' || used + 1 >= capacity) return -1;
        path[used++] = (char)c;
    }
    path[used] = 0;
    return 0;
}

static void run_cgi(int fd, const char *path, const char *method, const char *query,
                    const char *content_type, const char *body, size_t size)
{
    FILE *input = tmpfile();
    int output[2];
    if (!input) { error_response(fd, 500, "CGI input error"); return; }
    if (fwrite(body, 1, size, input) != size || fflush(input) || fseek(input, 0, SEEK_SET) || pipe(output) < 0) {
        fclose(input); error_response(fd, 500, "CGI pipe error"); return;
    }
    pid_t child = fork();
    if (child < 0) {
        close(output[0]); close(output[1]); fclose(input); error_response(fd, 500, "CGI fork error"); return;
    }
    if (child == 0) {
        char length[32];
        snprintf(length, sizeof length, "%zu", size);
        setenv("REQUEST_METHOD", method, 1);
        setenv("QUERY_STRING", query, 1);
        setenv("CONTENT_LENGTH", length, 1);
        setenv("CONTENT_TYPE", content_type, 1);
        setenv("GATEWAY_INTERFACE", "CGI/1.1", 1);
        setenv("SERVER_PROTOCOL", "HTTP/1.1", 1);
        dup2(fileno(input), STDIN_FILENO);
        dup2(output[1], STDOUT_FILENO);
        fclose(input); close(output[0]); close(output[1]); close(fd);
        execl(path, path, (char *)NULL);
        _exit(127);
    }
    fclose(input); close(output[1]);
    char *result = malloc(CGI_LIMIT + 1);
    size_t used = 0;
    int failure = !result;
    time_t deadline = time(NULL) + 5;
    while (!failure) {
        fd_set set;
        FD_ZERO(&set); FD_SET(output[0], &set);
        time_t remaining = deadline - time(NULL);
        struct timeval timeout = { .tv_sec = remaining > 0 ? remaining : 0 };
        int ready = select(output[0] + 1, &set, NULL, NULL, &timeout);
        if (ready < 0 && errno == EINTR) continue;
        if (ready <= 0 || used == CGI_LIMIT) { failure = 1; break; }
        ssize_t n = read(output[0], result + used, CGI_LIMIT - used);
        if (!n) break;
        if (n < 0) { if (errno == EINTR) continue; failure = 1; break; }
        used += (size_t)n;
    }
    close(output[0]);
    if (failure) kill(child, SIGKILL);
    int status = 0;
    while (waitpid(child, &status, 0) < 0 && errno == EINTR) {}
    if (failure || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        free(result); error_response(fd, 502, "CGI failed or exceeded limit"); return;
    }
    result[used] = 0;
    char *separator = strstr(result, "\r\n\r\n");
    size_t separator_size = 4;
    if (!separator) { separator = strstr(result, "\n\n"); separator_size = 2; }
    if (!separator) { free(result); error_response(fd, 502, "Invalid CGI headers"); return; }
    *separator = 0;
    char type[160] = "text/plain; charset=utf-8";
    char *save, *line = strtok_r(result, "\r\n", &save);
    while (line) {
        if (!strncasecmp(line, "Content-Type:", 13)) {
            const char *value = line + 13;
            while (*value == ' ') ++value;
            snprintf(type, sizeof type, "%s", value);
        }
        line = strtok_r(NULL, "\r\n", &save);
    }
    char *payload = separator + separator_size;
    response(fd, 200, "OK", type, payload, used - (size_t)(payload - result));
    free(result);
}

static void serve(int fd, const char *root)
{
    struct timeval timeout = { .tv_sec = 5 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof timeout);
    char request[HEADER_LIMIT + BODY_LIMIT + 1];
    size_t used = 0;
    char *end = NULL;
    while (!end && used < HEADER_LIMIT) {
        ssize_t n = recv(fd, request + used, HEADER_LIMIT - used, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { error_response(fd, 400, "Incomplete request headers"); return; }
        used += (size_t)n; request[used] = 0;
        end = strstr(request, "\r\n\r\n");
        size_t text_size = end ? (size_t)(end - request) : used;
        if (memchr(request, 0, text_size)) { error_response(fd, 400, "NUL in headers"); return; }
    }
    if (!end) { error_response(fd, 431, "Headers too large"); return; }
    size_t header_size = (size_t)(end + 4 - request);
    *end = 0;
    char method[16], target[2048], version[16], extra;
    char *save, *line = strtok_r(request, "\r\n", &save);
    if (!line || sscanf(line, "%15s %2047s %15s %c", method, target, version, &extra) != 3 ||
        target[0] != '/' || (strcmp(version, "HTTP/1.1") && strcmp(version, "HTTP/1.0"))) {
        error_response(fd, 400, "Bad request line"); return;
    }
    if (strcmp(method, "GET") && strcmp(method, "POST")) { error_response(fd, 405, "Method Not Allowed"); return; }
    size_t content_length = 0;
    int seen_length = 0;
    char content_type[160] = "application/octet-stream";
    while ((line = strtok_r(NULL, "\r\n", &save))) {
        if (!strncasecmp(line, "Transfer-Encoding:", 18)) { error_response(fd, 501, "Transfer-Encoding unsupported"); return; }
        if (!strncasecmp(line, "Content-Length:", 15)) {
            const char *value = line + 15;
            while (*value == ' ' || *value == '\t') ++value;
            if (seen_length++ || !isdigit((unsigned char)*value)) { error_response(fd, 400, "Bad Content-Length"); return; }
            char *last;
            errno = 0;
            unsigned long n = strtoul(value, &last, 10);
            while (*last == ' ' || *last == '\t') ++last;
            if (*last || errno || n > BODY_LIMIT) { error_response(fd, 413, "Body too large or invalid"); return; }
            content_length = (size_t)n;
        } else if (!strncasecmp(line, "Content-Type:", 13)) {
            const char *value = line + 13;
            while (*value == ' ') ++value;
            snprintf(content_type, sizeof content_type, "%s", value);
        }
    }
    if (!strcmp(method, "POST") && !seen_length) { error_response(fd, 411, "Length Required"); return; }
    char *body = request + header_size;
    size_t received = used - header_size;
    while (received < content_length) {
        ssize_t n = recv(fd, body + received, content_length - received, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { error_response(fd, 400, "Incomplete body"); return; }
        received += (size_t)n;
    }
    char *query = strchr(target, '?');
    if (query) *query++ = 0; else query = "";
    char decoded[2048];
    if (decode_path(target, decoded, sizeof decoded) < 0) { error_response(fd, 400, "Bad URL encoding"); return; }
    printf("%s %s body=%zu\n", method, decoded, content_length);
    if (!strcmp(method, "POST") && !strcmp(decoded, "/echo")) {
        response(fd, 200, "OK", "text/plain; charset=utf-8", body, content_length); return;
    }
    char joined[PATH_MAX], resolved[PATH_MAX];
    if (!strcmp(decoded, "/")) strcpy(decoded, "/index.html");
    if (snprintf(joined, sizeof joined, "%s%s", root, decoded) >= (int)sizeof joined) {
        error_response(fd, 414, "URI Too Long"); return;
    }
    if (!realpath(joined, resolved)) { error_response(fd, 404, "Not Found"); return; }
    size_t root_length = strlen(root);
    if (strncmp(resolved, root, root_length) || resolved[root_length] != '/') { error_response(fd, 403, "Forbidden"); return; }
    struct stat st;
    if (stat(resolved, &st) || !S_ISREG(st.st_mode)) { error_response(fd, 404, "Not Found"); return; }
    char cgi_root[PATH_MAX];
    snprintf(cgi_root, sizeof cgi_root, "%s/cgi-bin/", root);
    if (!strncmp(resolved, cgi_root, strlen(cgi_root))) {
        if (access(resolved, X_OK)) { error_response(fd, 403, "CGI not executable"); return; }
        run_cgi(fd, resolved, method, query, content_type, body, content_length); return;
    }
    if (strcmp(method, "GET")) { error_response(fd, 405, "POST requires /echo or CGI"); return; }
    if (st.st_size > 8 * 1024 * 1024) { error_response(fd, 413, "Static file too large"); return; }
    FILE *file = fopen(resolved, "rb");
    if (!file) { error_response(fd, 403, "Forbidden"); return; }
    char *contents = malloc((size_t)st.st_size + 1);
    if (!contents) { fclose(file); error_response(fd, 500, "Allocation failed"); return; }
    size_t size = fread(contents, 1, (size_t)st.st_size, file);
    int read_error = ferror(file);
    fclose(file);
    const char *extension = strrchr(resolved, '.');
    const char *type = extension && !strcmp(extension, ".html") ? "text/html; charset=utf-8" : "text/plain; charset=utf-8";
    if (read_error) error_response(fd, 500, "Read error");
    else response(fd, 200, "OK", type, contents, size);
    free(contents);
}

int main(int argc, char **argv)
{
    if (argc > 3) { fprintf(stderr, "usage: %s [port] [document-root]\n", argv[0]); return 2; }
    int port = argc > 1 ? parse_port(argv[1]) : 8080;
    char root[PATH_MAX];
    const char *document_root = argc > 2 ? argv[2] :
        (access("www", F_OK) == 0 ? "www" : "07-http-cgi/www");
    if (!realpath(document_root, root)) { perror("document-root"); return 1; }
    struct stat st;
    if (stat(root, &st) || !S_ISDIR(st.st_mode) || !strcmp(root, "/")) return 2;
    int listener = listen_local(port);
    signal(SIGPIPE, SIG_IGN);
    signal(SIGCHLD, SIG_IGN);
    struct sigaction action = { .sa_handler = stop_server };
    sigemptyset(&action.sa_mask);
    sigaction(SIGINT, &action, NULL); sigaction(SIGTERM, &action, NULL);
    setvbuf(stdout, NULL, _IOLBF, 0);
    printf("Lab3 HTTP listening on http://127.0.0.1:%d root=%s\n", port, root);
    while (running) {
        fd_set set; FD_ZERO(&set); FD_SET(listener, &set);
        if (select(listener + 1, &set, NULL, NULL, NULL) < 0) { if (errno == EINTR) continue; break; }
        int fd = accept(listener, NULL, NULL);
        if (fd < 0) continue;
        pid_t child = fork();
        if (child == 0) {
            close(listener);
            signal(SIGCHLD, SIG_DFL); signal(SIGINT, SIG_DFL); signal(SIGTERM, SIG_DFL);
            serve(fd, root); close(fd); _exit(0);
        }
        if (child < 0) perror("fork");
        close(fd);
    }
    close(listener);
    return 0;
}
