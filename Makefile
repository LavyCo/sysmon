CC = gcc
CFLAGS = -Wall -Wextra -Werror -g -Iinc
LDLIBS = -lrt

TARGETS = bin/sysmond bin/cpu_sensor bin/mem_sensor bin/proc_sensor

all: $(TARGETS)

bin/sysmond: src/sysmond.c inc/sysmon_ipc.h
	$(CC) $(CFLAGS) $< -o $@ $(LDLIBS)

bin/cpu_sensor: src/cpu_sensor.c inc/sysmon_ipc.h
	$(CC) $(CFLAGS) $< -o $@ $(LDLIBS)

bin/mem_sensor: src/mem_sensor.c inc/sysmon_ipc.h
	$(CC) $(CFLAGS) $< -o $@ $(LDLIBS)

bin/proc_sensor: src/proc_sensor.c inc/sysmon_ipc.h
	$(CC) $(CFLAGS) $< -o $@ $(LDLIBS)

clean:
	rm -f $(TARGETS)
