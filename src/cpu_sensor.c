#include <stdio.h>
#include <unistd.h>
#include <fcntl.h>
#include <sysmon_ipc.h>
#include <mqueue.h>
#include <signal.h>
#include <errno.h>

volatile sig_atomic_t running = 1;

void stop_handler(int sig)
{
    (void)sig;
    running = 0;
}

int main(void)
{
    signal(SIGTERM, stop_handler);

    mqd_t mq = mq_open(CPU_QUEUE_NAME,
                   O_WRONLY | O_NONBLOCK);

    if (mq == (mqd_t)-1) {
        perror("mq_open");
        return 1;
    }

    while (running) {
        FILE *file = fopen("/proc/loadavg", "r");

        if (file == NULL) {
            perror("fopen");
            mq_close(mq);
            return 1;
        }

        double load1 = 0;
        double load5 = 0;
        double load15 = 0;

        if (fscanf(file, "%lf %lf %lf", &load1, &load5, &load15) != 3) {
            printf("Error reading CPU load\n");
            fclose(file);
            mq_close(mq);
            return 1;
        }

        fclose(file);

        CpuData data;

        data.load1 = load1;
        data.load5 = load5;
        data.load15 = load15;

        unsigned int priority = 1;

        if (data.load1 > 1.50)
            priority = 10;

        if (mq_send(mq, (const char *)&data,
            sizeof(data), priority) == -1) {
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