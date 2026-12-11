#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <time.h>

static int child_turn; /* Single binary flag: 0=parent, 1=child. */
static int rounds = 5;
static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t turn_changed = PTHREAD_COND_INITIALIZER;

static void check(int error)
{
    if (error) { fprintf(stderr, "pthread: %s\n", strerror(error)); exit(1); }
}

static void print_turn(int is_child)
{
    for (int i = 0; i < rounds; ++i) {
        check(pthread_mutex_lock(&mutex));
        while (child_turn != is_child) check(pthread_cond_wait(&turn_changed, &mutex));
        /* Keep the flag unchanged during the delay, so the other thread waits. */
        struct timespec delay = { .tv_sec = 1, .tv_nsec = 0 };
        while (nanosleep(&delay, &delay) < 0 && errno == EINTR) {}
        puts(is_child ? "hello parent" : "hello child");
        fflush(stdout);
        child_turn = !child_turn;
        check(pthread_cond_signal(&turn_changed));
        check(pthread_mutex_unlock(&mutex));
    }
}

static void *child(void *unused)
{
    (void)unused;
    print_turn(1);
    return NULL;
}

int main(int argc, char **argv)
{
    if (argc > 1) {
        char *end;
        long n = strtol(argv[1], &end, 10);
        if (argc != 2 || !*argv[1] || *end || n < 1 || n > 100) return 2;
        rounds = (int)n;
    }
    pthread_t thread;
    check(pthread_create(&thread, NULL, child, NULL));
    print_turn(0);
    check(pthread_join(thread, NULL));
    check(pthread_cond_destroy(&turn_changed));
    check(pthread_mutex_destroy(&mutex));
    return 0;
}
