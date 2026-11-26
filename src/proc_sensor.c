#include <stdio.h>
#include <dirent.h>
#include <ctype.h>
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

    mqd_t mq = mq_open(PROC_QUEUE_NAME,
                   O_WRONLY | O_NONBLOCK);

    if (mq == (mqd_t)-1) {
        perror("mq_open");
        return 1;
    }

    while (running) {
        DIR *dir = opendir("/proc");

        if (dir == NULL) {
            perror("opendir");
            mq_close(mq);
            return 1;
        }

        struct dirent *entry;
        int count = 0;

        while ((entry = readdir(dir)) != NULL) {
            if (entry->d_type == DT_DIR) {
                int i = 0;

                while (entry->d_name[i] != '\0' &&
                    isdigit((unsigned char)entry->d_name[i])) {
                    i++;
                }

                if (i > 0 && entry->d_name[i] == '\0') {
                    count++;
                }
            }
        }

        closedir(dir);
        ProcData data;

        data.total_procs = count;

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