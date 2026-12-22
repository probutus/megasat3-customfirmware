#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <linux/dvb/frontend.h>
#include <linux/dvb/dmx.h>

static volatile int running = 1;

static void sig_handler(int sig)
{
	(void)sig;
	running = 0;
}

static void usage(const char *prog)
{
	printf("Usage: %s -a <adapter> -f <freq_MHz> -p <h|v> -s <sr_kSps> [-m <dvbs|dvbs2>] [-d <sat 1..4>] [-P <pid>]\n", prog);
	printf("Example (Das Erste HD): %s -a 3 -f 11494 -p h -s 22000 -m dvbs2 -d 1 -P 5101\n", prog);
}

static int send_diseqc(int fe_fd, int sat_pos, int pol_h, int hiband)
{
	struct dvb_diseqc_master_cmd cmd = {
		.msg = { 0xe0, 0x10, 0x38, 0xf0, 0x00, 0x00 },
		.msg_len = 4
	};
	int sw = ((sat_pos - 1) & 0x03) << 2;
	if (pol_h)
		sw |= 0x02;
	if (hiband)
		sw |= 0x01;
	cmd.msg[3] = 0xf0 | sw;

	if (ioctl(fe_fd, FE_SET_TONE, SEC_TONE_OFF) < 0)
		perror("FE_SET_TONE(OFF)");
	if (ioctl(fe_fd, FE_SET_VOLTAGE, pol_h ? SEC_VOLTAGE_18 : SEC_VOLTAGE_13) < 0)
		perror("FE_SET_VOLTAGE");
	usleep(15000);
	if (ioctl(fe_fd, FE_DISEQC_SEND_MASTER_CMD, &cmd) < 0)
		perror("FE_DISEQC_SEND_MASTER_CMD");
	usleep(15000);
	if (ioctl(fe_fd, FE_DISEQC_SEND_BURST, ((sat_pos - 1) & 1) ? SEC_MINI_B : SEC_MINI_A) < 0)
		perror("FE_DISEQC_SEND_BURST");
	usleep(15000);
	if (ioctl(fe_fd, FE_SET_TONE, hiband ? SEC_TONE_ON : SEC_TONE_OFF) < 0)
		perror("FE_SET_TONE");
	return 0;
}

int main(int argc, char **argv)
{
	int adapter = 3;
	int freq_mhz = 0;
	int pol_h = 1;
	int sr_ksps = 0;
	int is_s2 = 1;
	int sat_pos = 1;
	int pid = -1;
	int opt;

	while ((opt = getopt(argc, argv, "a:f:p:s:m:d:P:h")) != -1) {
		switch (opt) {
		case 'a': adapter = atoi(optarg); break;
		case 'f': freq_mhz = atoi(optarg); break;
		case 'p': pol_h = (optarg[0] == 'h' || optarg[0] == 'H'); break;
		case 's': sr_ksps = atoi(optarg); break;
		case 'm': is_s2 = (strcasecmp(optarg, "dvbs2") == 0); break;
		case 'd': sat_pos = atoi(optarg); break;
		case 'P': pid = atoi(optarg); break;
		default: usage(argv[0]); return 1;
		}
	}

	if (freq_mhz <= 0 || sr_ksps <= 0) {
		usage(argv[0]);
		return 1;
	}

	int hiband = (freq_mhz >= 11700);
	uint32_t if_khz = (uint32_t)(freq_mhz - (hiband ? 10600 : 9750)) * 1000;

	char path[128];
	snprintf(path, sizeof(path), "/dev/dvb/adapter%d/frontend0", adapter);
	int fe_fd = open(path, O_RDWR | O_NONBLOCK);
	if (fe_fd < 0) {
		perror(path);
		return 1;
	}

	int dmx_fd = -1;
	if (pid >= 0) {
		snprintf(path, sizeof(path), "/dev/dvb/adapter%d/demux0", adapter);
		dmx_fd = open(path, O_RDWR);
		if (dmx_fd >= 0) {
			struct dmx_pes_filter_params flt;
			memset(&flt, 0, sizeof(flt));
			flt.pid = (uint16_t)pid;
			flt.input = DMX_IN_FRONTEND;
			flt.output = DMX_OUT_TS_TAP;
			flt.pes_type = DMX_PES_OTHER;
			flt.flags = DMX_IMMEDIATE_START;
			if (ioctl(dmx_fd, DMX_SET_PES_FILTER, &flt) < 0)
				perror("DMX_SET_PES_FILTER");
		}
	}

	signal(SIGINT, sig_handler);
	signal(SIGTERM, sig_handler);

	send_diseqc(fe_fd, sat_pos, pol_h, hiband);

	struct dtv_property props[8];
	memset(props, 0, sizeof(props));
	props[0].cmd = DTV_CLEAR;
	props[1].cmd = DTV_DELIVERY_SYSTEM; props[1].u.data = is_s2 ? SYS_DVBS2 : SYS_DVBS;
	props[2].cmd = DTV_FREQUENCY;       props[2].u.data = if_khz;
	props[3].cmd = DTV_MODULATION;      props[3].u.data = is_s2 ? PSK_8 : QPSK;
	props[4].cmd = DTV_SYMBOL_RATE;     props[4].u.data = (uint32_t)sr_ksps * 1000;
	props[5].cmd = DTV_INNER_FEC;       props[5].u.data = FEC_AUTO;
	props[6].cmd = DTV_INVERSION;       props[6].u.data = INVERSION_AUTO;
	props[7].cmd = DTV_TUNE;

	struct dtv_properties cmdseq = { .num = 8, .props = props };
	if (ioctl(fe_fd, FE_SET_PROPERTY, &cmdseq) < 0) {
		perror("FE_SET_PROPERTY");
		close(fe_fd);
		return 1;
	}

	printf("Tuning adapter%d: %d MHz %c (IF %u kHz), SR %d, %s, Sat %d\n",
	       adapter, freq_mhz, pol_h ? 'H' : 'V', if_khz, sr_ksps,
	       is_s2 ? "DVB-S2" : "DVB-S", sat_pos);

	while (running) {
		fe_status_t st = 0;
		uint16_t sig = 0, snr = 0;
		uint32_t ber = 0, ucb = 0;

		ioctl(fe_fd, FE_READ_STATUS, &st);
		ioctl(fe_fd, FE_READ_SIGNAL_STRENGTH, &sig);
		ioctl(fe_fd, FE_READ_SNR, &snr);
		ioctl(fe_fd, FE_READ_BER, &ber);
		ioctl(fe_fd, FE_READ_UNCORRECTED_BLOCKS, &ucb);

		printf("status 0x%02x [%c%c%c%c%c] | signal %5u | snr %5u | ber %u | ucb %u\n",
		       st,
		       (st & FE_HAS_SIGNAL)  ? 'S' : '-',
		       (st & FE_HAS_CARRIER) ? 'C' : '-',
		       (st & FE_HAS_VITERBI) ? 'V' : '-',
		       (st & FE_HAS_SYNC)    ? 'Y' : '-',
		       (st & FE_HAS_LOCK)    ? 'L' : '-',
		       sig, snr, ber, ucb);
		fflush(stdout);
		sleep(1);
	}

	if (dmx_fd >= 0)
		close(dmx_fd);
	close(fe_fd);
	return 0;
}

