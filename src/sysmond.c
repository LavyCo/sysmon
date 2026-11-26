#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <signal.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sysmon_ipc.h>
#include <errno.h>
#include <string.h>

volatile sig_atomic_t running = 1;

MemData mem_data;
CpuData cpu_data;
ProcData proc_data;


typedef struct {
    int fd;
    void *data;
    size_t size;
    const char *name;
    pid_t pid;
    unsigned int restart_count;
    int eof_detected;
} SensorArgs;

typedef struct {
    int mem_pipe[2];
    int cpu_fd;
    int proc_fd;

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

    ssize_t bytes = read(sensor->fd, buffer, sensor->size);

    if (bytes == (ssize_t)sensor->size) {
        memcpy(sensor->data, buffer, sensor->size);
        sensor->eof_detected = 0;
        return;
    }

    if (bytes == 0) {
        sensor->eof_detected = 1;
        return;
    }

    if (bytes == -1) {
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            sensor->eof_detected = 0;
            return;
        }

        if (errno == EINTR)
            return;

        perror(sensor->name);
        return;
    }

    fprintf(stderr, "%s: incomplete data\n", sensor->name);
}

void check_sensor_failure(SensorArgs *sensor)
{
    int status;
    pid_t result;

    if (!running || sensor->pid <= 0 ||
    !sensor->eof_detected)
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
    sensor->eof_detected = 0;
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

        printf("\n=== MEMORY (Restarts: %u) ===\n",
       ctx->mem_args.restart_count);
        printf("MemTotal: %ld kB\n", mem_data.mem_total);
        printf("MemFree: %ld kB\n", mem_data.mem_free);
        printf("MemAvailable: %ld kB\n", mem_data.mem_avail);
        printf("SwapTotal: %ld kB\n", mem_data.swap_total);
        printf("SwapFree: %ld kB\n", mem_data.swap_free);


        printf("\n=== CPU (Restarts: %u) ===\n",
       ctx->cpu_args.restart_count);
        printf("Load1: %.2f\n", cpu_data.load1);
        printf("Load5: %.2f\n", cpu_data.load5);
        printf("Load15: %.2f\n", cpu_data.load15);



        printf("\n=== PROCESSES (Restarts: %u) ===\n",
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
int create_mem_pipe(SysmonContext *ctx)
{
    char path[64];
    int fd;

    if (pipe(ctx->mem_pipe) == -1) {
        perror("pipe");
        return 1;
    }

    snprintf(path, sizeof(path),
             "/proc/self/fd/%d", ctx->mem_pipe[0]);

    fd = open(path, O_RDONLY | O_NONBLOCK);

    if (fd == -1) {
        perror("open memory pipe");

        close(ctx->mem_pipe[0]);
        close(ctx->mem_pipe[1]);

        ctx->mem_pipe[0] = -1;
        ctx->mem_pipe[1] = -1;

        return 1;
    }

    close(ctx->mem_pipe[0]);
    ctx->mem_pipe[0] = fd;

    return 0;
}

int create_ipc(SysmonContext *ctx)
{
    if (create_mem_pipe(ctx) != 0)
        return 1;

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
void close_unused_fds(SysmonContext *ctx)
{
    if (ctx->mem_pipe[0] >= 0)
        close(ctx->mem_pipe[0]);

    if (ctx->cpu_fd >= 0)
        close(ctx->cpu_fd);

    if (ctx->proc_fd >= 0)
        close(ctx->proc_fd);
}
int start_mem_sensor(SysmonContext *ctx)
{
    char fd_str[20];
    snprintf(fd_str, sizeof(fd_str), "%d",
             ctx->mem_pipe[1]);

    char *args[] = {"mem_sensor", fd_str, NULL};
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

    close(ctx->mem_pipe[1]);
    ctx->mem_pipe[1] = -1;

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

        if (ctx->mem_pipe[1] >= 0)
            close(ctx->mem_pipe[1]);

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

        if (ctx->mem_pipe[1] >= 0)
            close(ctx->mem_pipe[1]);

        execve("./bin/proc_sensor", args, environ);

        const char msg[] = "execve proc_sensor failed\n";
        write(STDERR_FILENO, msg, sizeof(msg) - 1);
        _exit(1);
    }

    return 0;
}
int open_fifos(SysmonContext *ctx)
{
    ctx->cpu_fd = open(CPU_FIFO_PATH, O_RDONLY | O_NONBLOCK);

    if (ctx->cpu_fd == -1) {
        perror("open CPU FIFO");
        return 1;
    }

    ctx->proc_fd = open(PROC_FIFO_PATH, O_RDONLY | O_NONBLOCK);

    if (ctx->proc_fd == -1) {
        perror("open PROC FIFO");
        return 1;
    }

    return 0;
}
void setup_sensor_args(SysmonContext *ctx)
{
    ctx->mem_args = (SensorArgs){
        ctx->mem_pipe[0], &mem_data,
        sizeof(mem_data), "memory",
        ctx->mem_args.pid, 0, 0
    };

    ctx->cpu_args = (SensorArgs){
        ctx->cpu_fd, &cpu_data,
        sizeof(cpu_data), "CPU",
        ctx->cpu_args.pid, 0, 0
    };

    ctx->proc_args = (SensorArgs){
        ctx->proc_fd, &proc_data,
        sizeof(proc_data), "processes",
        ctx->proc_args.pid, 0, 0
    };
}

void cleanup_mem_sensor(SysmonContext *ctx)
{
    if (ctx->mem_pipe[0] >= 0) {
        close(ctx->mem_pipe[0]);
        ctx->mem_pipe[0] = -1;
    }

    ctx->mem_args.fd = -1;
}


int restart_mem_sensor(SysmonContext *ctx)
{
    cleanup_mem_sensor(ctx);

    if (!running)
        return 1;

    if (create_mem_pipe(ctx) != 0)
        return 1;

    if (start_mem_sensor(ctx) != 0)
        return 1;

    ctx->mem_args.fd = ctx->mem_pipe[0];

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
    if (open_fifos(ctx) != 0)
        return 1;
    setup_sensor_args(ctx);


    return 0;
}
int main(void)
{
    SysmonContext ctx = {
        .mem_pipe = {-1, -1},
        .cpu_fd = -1,
        .proc_fd = -1,
    };

    int ret = init(&ctx);

    if (ret == 0)
        processing(&ctx);

    teardown(&ctx);

    return ret;
}
