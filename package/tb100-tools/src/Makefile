CFLAGS ?= -O2 -Wall -Wextra
CFLAGS += -std=gnu99

BINS = fw_tool tb100_zap tb100_scan

all: $(BINS)

fw_tool: fw_tool.c
	$(CC) $(CFLAGS) $< -o $@ $(LDFLAGS)

tb100_zap: tb100_zap.c
	$(CC) $(CFLAGS) $< -o $@ $(LDFLAGS)

tb100_scan: tb100_scan.c
	$(CC) $(CFLAGS) $< -o $@ $(LDFLAGS)

install: all
	install -D -m 0755 fw_tool $(DESTDIR)/usr/sbin/fw_tool
	install -D -m 0755 tb100_zap $(DESTDIR)/usr/bin/tb100_zap
	install -D -m 0755 tb100_scan $(DESTDIR)/usr/bin/tb100_scan

clean:
	rm -f $(BINS)

