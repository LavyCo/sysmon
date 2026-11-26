#include <stdio.h>
#include <mqueue.h>
#include <fcntl.h>
#include <signal.h>
#include <errno.h>
#include <unistd.h>
#include <sysmon_ipc.h>

volatile sig_atomic_t running = 1;

void stop_handler(int sig)
{
    (void)sig;
    running = 0;
}

int main(void)
{
    signal(SIGTERM, stop_handler);

    mqd_t mq = mq_open(MEM_QUEUE_NAME,
                   O_WRONLY | O_NONBLOCK);

    if (mq == (mqd_t)-1) {
        perror("mq_open");
        return 1;
    }

    while (running) {
        FILE *file = fopen("/proc/meminfo", "r");

        if (file == NULL) {
         perror("fopen");
            return 1;
        }

        char line[256];
        long memTotal = 0;
        long memFree = 0;
        long memAvailable = 0;
        long swapTotal = 0;
        long swapFree = 0;

        while (fgets(line, sizeof(line), file) != NULL) {
            if (sscanf(line, "MemTotal: %ld", &memTotal) == 1)
            continue;

            if (sscanf(line, "MemFree: %ld", &memFree) == 1)
                continue;

            if (sscanf(line, "MemAvailable: %ld", &memAvailable) == 1)
                continue;

            if (sscanf(line, "SwapTotal: %ld", &swapTotal) == 1)
                continue;

            if (sscanf(line, "SwapFree: %ld", &swapFree) == 1)
                continue;
        }

        fclose(file);
        MemData data;

        data.mem_total = memTotal;
        data.mem_free = memFree;
        data.mem_avail = memAvailable;
        data.swap_total = swapTotal;
        data.swap_free = swapFree;

        if (mq_send(mq, (const char *)&data, sizeof(data), 1) == -1) {
            if (errno == EINTR && !running)
                break;

            if (errno != EAGAIN) {
                perror("mq_send");
                mq_close(mq);
                return 1;
            }
        }
    


        sleep(1);
    }
    mq_close(mq);
    return 0;
}
