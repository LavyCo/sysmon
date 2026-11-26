#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <signal.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <sysmon_ipc.h>
#include <errno.h>
#include <string.h>
#include <mqueue.h>

volatile sig_atomic_t running = 1;

MemData mem_data;
CpuData cpu_data;
ProcData proc_data;


typedef struct {
    mqd_t mq;
    void *data;
    size_t size;
    const char *name;
    pid_t pid;
    unsigned int restart_count;
    unsigned int priority;
} SensorArgs;

typedef struct {
    mqd_t mem_mq;
    mqd_t cpu_mq;
    mqd_t proc_mq;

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

void read_sensor(SensorArgs *sensor)
{
    char buffer[sensor->size];

    ssize_t bytes = mq_receive(sensor->mq,
                               buffer,
                               sensor->size,
                               &sensor->priority);

    if (bytes == (ssize_t)sensor->size) {
        memcpy(sensor->data, buffer, sensor->size);
        return;
    }

    if (bytes == -1) {
        if (errno == EAGAIN || errno == EINTR)
            return;

        perror(sensor->name);
        return;
    }

    fprintf(stderr, "%s: unexpected message size\n",
            sensor->name);
}

void check_sensor_failure(SensorArgs *sensor)
{
    int status;
    pid_t result;

    if (!running || sensor->pid <= 0)
        return;

    result = waitpid(sensor->pid, &status, WNOHANG);

    if (result == 0)
        return;

    if (result == -1) {
        if (errno != EINTR)
            perror("waitpid");

        return;
    }

    if (WIFSIGNALED(status)) {
        printf("[WATCHDOG] %s terminated by signal %d\n",
               sensor->name, WTERMSIG(status));
    }
    else if (WIFEXITED(status)) {
        printf("[WATCHDOG] %s exited with code %d\n",
               sensor->name, WEXITSTATUS(status));
    }
    sensor->pid = -1;
}
int restart_mem_sensor(SysmonContext *ctx);
int restart_cpu_sensor(SysmonContext *ctx);
int restart_proc_sensor(SysmonContext *ctx);
void watchdog(SysmonContext *ctx)
{
    if (!running)
        return;
    check_sensor_failure(&ctx->mem_args);
    check_sensor_failure(&ctx->cpu_args);
    check_sensor_failure(&ctx->proc_args);

    if (running && ctx->mem_args.pid == -1) {
        if (restart_mem_sensor(ctx) != 0) {
            fprintf(stderr, "Memory recovery failed\n");
            running = 0;
            return;
        }
    }

    if (running && ctx->cpu_args.pid == -1) {
        if (restart_cpu_sensor(ctx) != 0) {
            fprintf(stderr, "CPU recovery failed\n");
            running = 0;
            return;
        }
    }

    if (running && ctx->proc_args.pid == -1) {
        if (restart_proc_sensor(ctx) != 0) {
            fprintf(stderr, "Processes recovery failed\n");
            running = 0;
            return;
        }
    }
}
void processing(SysmonContext *ctx)
{
    while (running) {
        read_sensor(&ctx->mem_args);
        read_sensor(&ctx->cpu_args);
        read_sensor(&ctx->proc_args);

        watchdog(ctx);

        if (!running)
            break;

        printf("\n=== MEMORY (PID: %d | Priority: %u | Restarts: %u) ===\n",
       ctx->mem_args.pid,
       ctx->mem_args.priority,
       ctx->mem_args.restart_count);
        printf("MemTotal: %ld kB\n", mem_data.mem_total);
        printf("MemFree: %ld kB\n", mem_data.mem_free);
        printf("MemAvailable: %ld kB\n", mem_data.mem_avail);
        printf("SwapTotal: %ld kB\n", mem_data.swap_total);
        printf("SwapFree: %ld kB\n", mem_data.swap_free);


        printf("\n=== CPU (PID: %d | Priority: %u | Restarts: %u) ===\n",
       ctx->cpu_args.pid,
       ctx->cpu_args.priority,
       ctx->cpu_args.restart_count);
        printf("Load1: %.2f\n", cpu_data.load1);
        printf("Load5: %.2f\n", cpu_data.load5);
        printf("Load15: %.2f\n", cpu_data.load15);



        printf("\n=== PROCESSES (PID: %d | Priority: %u | Restarts: %u) ===\n",
       ctx->proc_args.pid,
       ctx->proc_args.priority,
       ctx->proc_args.restart_count);
        printf("Active processes: %d\n", proc_data.total_procs);

        printf("\n===================================\n");

        sleep(1);
    }
}
void teardown(SysmonContext *ctx)
{
    running = 0;

    if (ctx->mem_args.pid > 0)
        kill(ctx->mem_args.pid, SIGTERM);

    if (ctx->cpu_args.pid > 0)
        kill(ctx->cpu_args.pid, SIGTERM);

    if (ctx->proc_args.pid > 0)
        kill(ctx->proc_args.pid, SIGTERM);

    wait_for_child(ctx->mem_args.pid);
    wait_for_child(ctx->cpu_args.pid);
    wait_for_child(ctx->proc_args.pid);

    if (ctx->mem_mq != (mqd_t)-1) {
        mq_close(ctx->mem_mq);
        mq_unlink(MEM_QUEUE_NAME);
    }

    if (ctx->cpu_mq != (mqd_t)-1) {
        mq_close(ctx->cpu_mq);
        mq_unlink(CPU_QUEUE_NAME);
    }

    if (ctx->proc_mq != (mqd_t)-1) {
        mq_close(ctx->proc_mq);
        mq_unlink(PROC_QUEUE_NAME);
    }
}
int setup_signals(void)
{
    if (signal(SIGINT, stop_handler) == SIG_ERR) {
        perror("signal SIGINT");
        return 1;
    }

    if (signal(SIGTERM, stop_handler) == SIG_ERR) {
        perror("signal SIGTERM");
        return 1;
    }

    return 0;
}
mqd_t create_queue(const char *name, size_t size)
{
    struct mq_attr attr = {
        .mq_flags = 0,
        .mq_maxmsg = MAX_MESSAGES,
        .mq_msgsize = size,
        .mq_curmsgs = 0
    };

    if (mq_unlink(name) == -1 && errno != ENOENT) {
        perror("mq_unlink");
        return (mqd_t)-1;
    }

    mqd_t mq = mq_open(name,
                       O_CREAT | O_RDONLY | O_NONBLOCK,
                       0666, &attr);

    if (mq == (mqd_t)-1)
        perror("mq_open");

    return mq;
}

int create_ipc(SysmonContext *ctx)
{
    ctx->mem_mq = create_queue(MEM_QUEUE_NAME,
                               sizeof(MemData));

    if (ctx->mem_mq == (mqd_t)-1)
        return 1;

    ctx->cpu_mq = create_queue(CPU_QUEUE_NAME,
                               sizeof(CpuData));

    if (ctx->cpu_mq == (mqd_t)-1)
        return 1;

    ctx->proc_mq = create_queue(PROC_QUEUE_NAME,
                                sizeof(ProcData));

    if (ctx->proc_mq == (mqd_t)-1)
        return 1;

    return 0;
}
void close_unused_fds(SysmonContext *ctx)
{
    if (ctx->mem_mq != (mqd_t)-1)
        mq_close(ctx->mem_mq);

    if (ctx->cpu_mq != (mqd_t)-1)
        mq_close(ctx->cpu_mq);

    if (ctx->proc_mq != (mqd_t)-1)
        mq_close(ctx->proc_mq);
}
int start_mem_sensor(SysmonContext *ctx)
{
    char *args[] = {"mem_sensor", NULL};
    extern char **environ;

    ctx->mem_args.pid = fork();

    if (ctx->mem_args.pid < 0) {
        perror("fork mem_sensor");
        return 1;
    }

    if (ctx->mem_args.pid == 0) {
        close_unused_fds(ctx);

        execve("./bin/mem_sensor", args, environ);

        const char msg[] = "execve mem_sensor failed\n";
        write(STDERR_FILENO, msg, sizeof(msg) - 1);
        _exit(1);
    }

    return 0;
}
int start_cpu_sensor(SysmonContext *ctx)
{
    char *args[] = {"cpu_sensor", NULL};
    extern char **environ;

    ctx->cpu_args.pid = fork();

    if (ctx->cpu_args.pid < 0) {
        perror("fork cpu_sensor");
        return 1;
    }

    if (ctx->cpu_args.pid == 0) {
        close_unused_fds(ctx);

        execve("./bin/cpu_sensor", args, environ);

        const char msg[] = "execve cpu_sensor failed\n";
        write(STDERR_FILENO, msg, sizeof(msg) - 1);
        _exit(1);
    }

    return 0;
}
int start_proc_sensor(SysmonContext *ctx)
{
    char *args[] = {"proc_sensor", NULL};
    extern char **environ;

    ctx->proc_args.pid = fork();

    if (ctx->proc_args.pid < 0) {
        perror("fork proc_sensor");
        return 1;
    }

    if (ctx->proc_args.pid == 0) {
        close_unused_fds(ctx);


        execve("./bin/proc_sensor", args, environ);

        const char msg[] = "execve proc_sensor failed\n";
        write(STDERR_FILENO, msg, sizeof(msg) - 1);
        _exit(1);
    }

    return 0;
}

void setup_sensor_args(SysmonContext *ctx)
{
    ctx->mem_args = (SensorArgs){
        ctx->mem_mq, &mem_data,
        sizeof(mem_data), "memory",
        ctx->mem_args.pid, 0, 0
    };

    ctx->cpu_args = (SensorArgs){
        ctx->cpu_mq, &cpu_data,
        sizeof(cpu_data), "CPU",
        ctx->cpu_args.pid, 0, 0
    };

    ctx->proc_args = (SensorArgs){
        ctx->proc_mq, &proc_data,
        sizeof(proc_data), "processes",
        ctx->proc_args.pid, 0, 0
    };
}

int restart_mem_sensor(SysmonContext *ctx)
{
    if (!running)
        return 1;

    if (start_mem_sensor(ctx) != 0)
        return 1;

    ctx->mem_args.restart_count++;

    printf("[WATCHDOG] Memory restarted. PID: %d, Restarts: %u\n",
           ctx->mem_args.pid,
           ctx->mem_args.restart_count);

    return 0;
}
int restart_cpu_sensor(SysmonContext *ctx)
{
    if (!running)
        return 1;

    if (start_cpu_sensor(ctx) != 0)
        return 1;

    ctx->cpu_args.restart_count++;

    printf("[WATCHDOG] CPU restarted. PID: %d, Restarts: %u\n",
           ctx->cpu_args.pid,
           ctx->cpu_args.restart_count);

    return 0;
}
int restart_proc_sensor(SysmonContext *ctx)
{
    if (!running)
        return 1;

    if (start_proc_sensor(ctx) != 0)
        return 1;

    ctx->proc_args.restart_count++;

    printf("[WATCHDOG] Processes restarted. PID: %d, Restarts: %u\n",
           ctx->proc_args.pid,
           ctx->proc_args.restart_count);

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

    setup_sensor_args(ctx);

    return 0;
}
int main(void)
{
    SysmonContext ctx = {
        .mem_mq = (mqd_t)-1,
        .cpu_mq = (mqd_t)-1,
        .proc_mq = (mqd_t)-1,
    };

    int ret = init(&ctx);

    if (ret == 0)
        processing(&ctx);

    teardown(&ctx);

    return ret;
}
