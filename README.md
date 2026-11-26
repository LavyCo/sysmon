
# SysMon – Phase 4

## Overview
Phase 4 replaces the anonymous pipes and named FIFOs from Phase 3B with POSIX Message Queues, while preserving the existing watchdog and fault recovery mechanism.

## Key Updates
- Three dedicated message queues for memory, CPU, and process sensors.
- Communication using `mq_open()`, `mq_send()`, and `mq_receive()`.
- Normal message priority (1) and high CPU load priority (10) when Load1 exceeds 1.50.
- Dashboard displaying sensor data, PIDs, message priorities, and restart counters.
- Automatic sensor recovery without recreating message queues.
- Non-blocking communication and `EAGAIN` handling to prevent shutdown deadlocks. New samples are discarded when a queue is full.
- Graceful shutdown using `SIGTERM`, `waitpid()`, `mq_close()`, and `mq_unlink()`.

## Build and Run

```bash
git switch phase4
make clean && make
./bin/sysmond
```

Press `Ctrl+C` to stop the system.

## Validation
- Clean compilation with `-Wall -Wextra -Werror`.
- Verified sensor communication and priority values.
- Verified automatic recovery of all three sensors.
- Verified queue preservation during sensor recovery.
- Verified graceful shutdown, including when all queues are full.

## Branch
`phase4` is based on `phase3b` and is maintained separately to preserve previous implementations.
