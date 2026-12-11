#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CAPACITY 5
#define MAX_THREADS 32
static int buffer[CAPACITY], head, tail, count;
static int producer_count, consumer_count, items_per_producer;
static int next_item = 1, produced, consumed, failed;
static long long produced_sum, consumed_sum;
static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t not_empty = PTHREAD_COND_INITIALIZER;
static pthread_cond_t not_full = PTHREAD_COND_INITIALIZER;

static void check(int error, const char *operation)
{
    if (error) { fprintf(stderr, "%s: %s\n", operation, strerror(error)); exit(1); }
}

/* The same mutex protects the circular queue, counters and termination flag. */
static void put(int item, int id)
{
    check(pthread_mutex_lock(&mutex), "lock");
    while (count == CAPACITY) check(pthread_cond_wait(&not_full, &mutex), "wait");
    buffer[tail] = item;
    tail = (tail + 1) % CAPACITY;
    ++count;
    if (item != -1) {
        ++produced;
        produced_sum += item;
        printf("producer %d -> %d (count=%d)\n", id, item, count);
    }
    check(pthread_cond_signal(&not_empty), "signal");
    check(pthread_mutex_unlock(&mutex), "unlock");
}

static void *producer(void *argument)
{
    int id = *(int *)argument;
    for (int i = 0; i < items_per_producer; ++i) {
        check(pthread_mutex_lock(&mutex), "lock");
        int item = next_item++;
        check(pthread_mutex_unlock(&mutex), "unlock");
        put(item, id);
    }
    return NULL;
}

static void *consumer(void *argument)
{
    int id = *(int *)argument;
    for (;;) {
        check(pthread_mutex_lock(&mutex), "lock");
        while (count == 0) check(pthread_cond_wait(&not_empty, &mutex), "wait");
        int item = buffer[head];
        head = (head + 1) % CAPACITY;
        --count;
        if (item != -1) {
            ++consumed;
            consumed_sum += item;
            printf("consumer %d <- %d (count=%d)\n", id, item, count);
        }
        check(pthread_cond_signal(&not_full), "signal");
        check(pthread_mutex_unlock(&mutex), "unlock");
        if (item == -1) break;
    }
    return NULL;
}

static int number(const char *text, int limit)
{
    char *end;
    long n = strtol(text, &end, 10);
    return *text && !*end && n >= 1 && n <= limit ? (int)n : 0;
}

int main(int argc, char **argv)
{
    producer_count = argc > 1 ? number(argv[1], MAX_THREADS) : 2;
    consumer_count = argc > 2 ? number(argv[2], MAX_THREADS) : 2;
    items_per_producer = argc > 3 ? number(argv[3], 10000) : 10;
    if (argc > 4 || !producer_count || !consumer_count || !items_per_producer) {
        fprintf(stderr, "usage: %s [producers 1..32] [consumers 1..32] [items 1..10000]\n", argv[0]);
        return 2;
    }
    pthread_t producers[MAX_THREADS], consumers[MAX_THREADS];
    int pids[MAX_THREADS], cids[MAX_THREADS];
    for (int i = 0; i < consumer_count; ++i) {
        cids[i] = i + 1;
        check(pthread_create(&consumers[i], NULL, consumer, &cids[i]), "create consumer");
    }
    for (int i = 0; i < producer_count; ++i) {
        pids[i] = i + 1;
        check(pthread_create(&producers[i], NULL, producer, &pids[i]), "create producer");
    }
    for (int i = 0; i < producer_count; ++i) check(pthread_join(producers[i], NULL), "join producer");
    /* One sentinel per consumer, inserted only after all normal items. */
    for (int i = 0; i < consumer_count; ++i) put(-1, 0);
    for (int i = 0; i < consumer_count; ++i) check(pthread_join(consumers[i], NULL), "join consumer");
    failed = produced != producer_count * items_per_producer || consumed != produced ||
             produced_sum != consumed_sum || count != 0;
    printf("SUMMARY produced=%d consumed=%d sums=%lld/%lld count=%d %s\n",
           produced, consumed, produced_sum, consumed_sum, count, failed ? "FAIL" : "PASS");
    check(pthread_cond_destroy(&not_empty), "destroy");
    check(pthread_cond_destroy(&not_full), "destroy");
    check(pthread_mutex_destroy(&mutex), "destroy");
    return failed;
}
