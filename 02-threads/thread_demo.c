#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct task { int id; int result; };

static void check(int error, const char *operation)
{
    if (error) { fprintf(stderr, "%s: %s\n", operation, strerror(error)); exit(1); }
}

static void *worker(void *argument)
{
    struct task *task = argument;
    task->result = task->id * task->id;
    printf("worker %d: square=%d\n", task->id, task->result);
    return NULL;
}

int main(void)
{
    pthread_t threads[3];
    struct task tasks[3];
    for (int i = 0; i < 3; ++i) {
        tasks[i] = (struct task){ .id = i + 1 };
        check(pthread_create(&threads[i], NULL, worker, &tasks[i]), "pthread_create");
    }
    int total = 0;
    for (int i = 0; i < 3; ++i) {
        check(pthread_join(threads[i], NULL), "pthread_join");
        total += tasks[i].result;
    }
    printf("joined all workers; total=%d\n", total);
    return total == 14 ? 0 : 1;
}
