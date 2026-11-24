#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <signal.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sysmon_ipc.h>
#include <errno.h>
#include <pthread.h>
#include <string.h>




pid_t mem_pid, cpu_pid, proc_pid;

volatile sig_atomic_t running = 1;

MemData mem_data;
CpuData cpu_data;
ProcData proc_data;

pthread_t mem_tid;
pthread_t cpu_tid;
pthread_t proc_tid;

pthread_mutex_t mem_mutex = PTHREAD_MUTEX_INITIALIZER;
pthread_mutex_t cpu_mutex = PTHREAD_MUTEX_INITIALIZER;
pthread_mutex_t proc_mutex = PTHREAD_MUTEX_INITIALIZER;

typedef struct {
    int fd;
    void *data;
    size_t size;
    const char *name;
    pthread_mutex_t *mutex;
} SensorArgs;

typedef struct {
    int mem_pipe[2];
    int cpu_fd;
    int proc_fd;

    int mem_ret;
    int cpu_ret;
    int proc_ret;

    SensorArgs mem_args;
    SensorArgs cpu_args;
    SensorArgs proc_args;
} SysmonContext;



void stop_handler(int sig)
{
    (void)sig;
    running = 0;
}
void wait_for_child(pid_t pid)
{
    if (pid <= 0)
        return;

    while (waitpid(pid, NULL, 0) == -1) {
        if (errno == EINTR)
            continue;

        if (errno != ECHILD)
            perror("waitpid");

        break;
    }
}
int read_sensor_data(int fd, void *data, size_t size, const char *name)
{
    size_t total = 0;

    while (total < size) {
        ssize_t bytes = read(fd, (char *)data + total, size - total);

        if (bytes == -1) {
            if (errno == EINTR)
                continue;

            perror(name);
            return 0;
        }

        if (bytes == 0) {
            fprintf(stderr, "%s: pipe closed\n", name);
            return 0;
        }

        total += bytes;
    }

    return total == size;
}
void *sensor_thread(void *arg)
{
    SensorArgs *sensor = (SensorArgs *)arg;

    char buffer[sensor->size];

    while (1) {
        if (!read_sensor_data(sensor->fd, buffer,
                              sensor->size, sensor->name))
            break;

        pthread_mutex_lock(sensor->mutex);

        memcpy(sensor->data, buffer, sensor->size);

        pthread_mutex_unlock(sensor->mutex);
        
    }

    return NULL;
}
void processing(void)
{
    while (running) {

        pthread_mutex_lock(&mem_mutex);

        printf("\n=== MEMORY ===\n");
        printf("MemTotal: %ld kB\n", mem_data.mem_total);
        printf("MemFree: %ld kB\n", mem_data.mem_free);
        printf("MemAvailable: %ld kB\n", mem_data.mem_avail);
        printf("SwapTotal: %ld kB\n", mem_data.swap_total);
        printf("SwapFree: %ld kB\n", mem_data.swap_free);

        pthread_mutex_unlock(&mem_mutex);


        pthread_mutex_lock(&cpu_mutex);

        printf("\n=== CPU ===\n");
        printf("Load1: %.2f\n", cpu_data.load1);
        printf("Load5: %.2f\n", cpu_data.load5);
        printf("Load15: %.2f\n", cpu_data.load15);

        pthread_mutex_unlock(&cpu_mutex);


        pthread_mutex_lock(&proc_mutex);

        printf("\n=== PROCESSES ===\n");
        printf("Active processes: %d\n", proc_data.total_procs);

        pthread_mutex_unlock(&proc_mutex);

        printf("\n===================================\n");

        sleep(1);
    }
}
void teardown(SysmonContext *ctx)
{
    if (mem_pid > 0)
        kill(mem_pid, SIGTERM);

    if (cpu_pid > 0)
        kill(cpu_pid, SIGTERM);

    if (proc_pid > 0)
        kill(proc_pid, SIGTERM);

    wait_for_child(mem_pid);
    wait_for_child(cpu_pid);
    wait_for_child(proc_pid);

    if (ctx->mem_ret == 0)
        pthread_join(mem_tid, NULL);

    if (ctx->cpu_ret == 0)
        pthread_join(cpu_tid, NULL);

    if (ctx->proc_ret == 0)
        pthread_join(proc_tid, NULL);

    if (ctx->mem_pipe[0] >= 0)
        close(ctx->mem_pipe[0]);

    if (ctx->mem_pipe[1] >= 0)
        close(ctx->mem_pipe[1]);

    if (ctx->cpu_fd >= 0)
        close(ctx->cpu_fd);

    if (ctx->proc_fd >= 0)
        close(ctx->proc_fd);

    unlink(CPU_FIFO_PATH);
    unlink(PROC_FIFO_PATH);

    pthread_mutex_destroy(&mem_mutex);
    pthread_mutex_destroy(&cpu_mutex);
    pthread_mutex_destroy(&proc_mutex);
}
int setup_signals(void)
{
    struct sigaction sa = {0};

    sa.sa_handler = stop_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;

    if (sigaction(SIGINT, &sa, NULL) == -1) {
        perror("sigaction SIGINT");
        return 1;
    }

    if (sigaction(SIGTERM, &sa, NULL) == -1) {
        perror("sigaction SIGTERM");
        return 1;
    }

    return 0;
}
int create_ipc(SysmonContext *ctx)
{
    if (pipe(ctx->mem_pipe) == -1) {
        perror("pipe");
        return 1;
    }

    if (unlink(CPU_FIFO_PATH) == -1 && errno != ENOENT) {
        perror("unlink CPU");
        return 1;
    }

    if (mkfifo(CPU_FIFO_PATH, 0666) == -1) {
        perror("mkfifo CPU");
        return 1;
    }

    if (unlink(PROC_FIFO_PATH) == -1 && errno != ENOENT) {
        perror("unlink PROC");
        return 1;
    }

    if (mkfifo(PROC_FIFO_PATH, 0666) == -1) {
        perror("mkfifo PROC");
        return 1;
    }

    return 0;
}
int start_mem_sensor(SysmonContext *ctx)
{
    mem_pid = fork();

    if (mem_pid < 0) {
        perror("fork mem_sensor");
        return 1;
    }

    if (mem_pid == 0) {
        close(ctx->mem_pipe[0]);

        char fd_str[20];
        snprintf(fd_str, sizeof(fd_str), "%d",
                 ctx->mem_pipe[1]);

        char *args[] = {"mem_sensor", fd_str, NULL};

        extern char **environ;
        execve("./bin/mem_sensor", args, environ);

        perror("execve mem_sensor");
        _exit(1);
    }

    close(ctx->mem_pipe[1]);
    ctx->mem_pipe[1] = -1;

    return 0;
}
int start_cpu_sensor(SysmonContext *ctx)
{
    cpu_pid = fork();

    if (cpu_pid < 0) {
        perror("fork cpu_sensor");
        return 1;
    }

    if (cpu_pid == 0) {
        close(ctx->mem_pipe[0]);

        char *args[] = {"cpu_sensor", NULL};

        extern char **environ;
        execve("./bin/cpu_sensor", args, environ);

        perror("execve cpu_sensor");
        _exit(1);
    }

    return 0;
}
int start_proc_sensor(SysmonContext *ctx)
{
    proc_pid = fork();

    if (proc_pid < 0) {
        perror("fork proc_sensor");
        return 1;
    }

    if (proc_pid == 0) {
        close(ctx->mem_pipe[0]);

        char *args[] = {"proc_sensor", NULL};

        extern char **environ;
        execve("./bin/proc_sensor", args, environ);

        perror("execve proc_sensor");
        _exit(1);
    }

    return 0;
}
int open_fifos(SysmonContext *ctx)
{
    ctx->cpu_fd = open(CPU_FIFO_PATH, O_RDONLY);

    if (ctx->cpu_fd == -1) {
        perror("open CPU FIFO");
        return 1;
    }

    ctx->proc_fd = open(PROC_FIFO_PATH, O_RDONLY);

    if (ctx->proc_fd == -1) {
        perror("open PROC FIFO");
        return 1;
    }

    return 0;
}
void setup_sensor_args(SysmonContext *ctx)
{
    ctx->mem_args = (SensorArgs){
        ctx->mem_pipe[0],
        &mem_data,
        sizeof(mem_data),
        "memory",
        &mem_mutex
    };

    ctx->cpu_args = (SensorArgs){
        ctx->cpu_fd,
        &cpu_data,
        sizeof(cpu_data),
        "CPU",
        &cpu_mutex
    };

    ctx->proc_args = (SensorArgs){
        ctx->proc_fd,
        &proc_data,
        sizeof(proc_data),
        "processes",
        &proc_mutex
    };
}
int start_threads(SysmonContext *ctx)
{
    sigset_t mask, oldmask;

    sigemptyset(&mask);
    sigaddset(&mask, SIGINT);
    sigaddset(&mask, SIGTERM);

    if (pthread_sigmask(SIG_BLOCK, &mask, &oldmask) != 0) {
        fprintf(stderr, "Failed to block signals\n");
        return 1;
    }

    ctx->mem_ret = pthread_create(&mem_tid, NULL,
                                 sensor_thread, &ctx->mem_args);

    ctx->cpu_ret = pthread_create(&cpu_tid, NULL,
                                 sensor_thread, &ctx->cpu_args);

    ctx->proc_ret = pthread_create(&proc_tid, NULL,
                                  sensor_thread, &ctx->proc_args);

    if (pthread_sigmask(SIG_SETMASK, &oldmask, NULL) != 0) {
        fprintf(stderr, "Failed to restore signal mask\n");
        return 1;
    }

    if (ctx->mem_ret != 0 ||
        ctx->cpu_ret != 0 ||
        ctx->proc_ret != 0) {

        fprintf(stderr, "Failed to create sensor threads\n");
        return 1;
    }

    return 0;
}


int init(SysmonContext *ctx)
{
    if (setup_signals() != 0)
        return 1;

     if (create_ipc(ctx) != 0)
        return 1;
    if (start_mem_sensor(ctx) != 0)
        return 1;
    if (start_cpu_sensor(ctx) != 0)
        return 1;
    if (start_proc_sensor(ctx) != 0)
        return 1;
    if (open_fifos(ctx) != 0)
        return 1;
    setup_sensor_args(ctx);
    if (start_threads(ctx) != 0)
        return 1;

    return 0;
}
int main(void)
{
    SysmonContext ctx = {
        .mem_pipe = {-1, -1},
        .cpu_fd = -1,
        .proc_fd = -1,
        .mem_ret = -1,
        .cpu_ret = -1,
        .proc_ret = -1
    };

    int ret = init(&ctx);

    if (ret == 0)
        processing();

    teardown(&ctx);

    return ret;
}
