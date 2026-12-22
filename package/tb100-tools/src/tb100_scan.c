#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <poll.h>
#include <time.h>
#include <sys/ioctl.h>
#include <linux/dvb/frontend.h>
#include <linux/dvb/dmx.h>

#define MAX_TP 256
#define MAX_CH 2048

struct transponder {
	uint32_t freq_mhz;
	char pol;
	uint32_t sr_ksps;
	int is_s2;
	int mod;
	int scanned;
};

struct channel {
	char name[128];
	uint16_t sid;
	uint16_t pmt_pid;
	char pids_str[96];
	uint32_t freq_mhz;
	char pol;
	uint32_t sr_ksps;
	int is_s2;
	int mod;
	int sat_src;
};

static struct transponder tps[MAX_TP];
static int tp_count = 0;

static struct channel chs[MAX_CH];
static int ch_count = 0;
static uint16_t last_tsid = 0xFFFF;

static void add_tp(uint32_t freq, char pol, uint32_t sr, int is_s2, int mod)
{
	if (freq < 10700 || freq > 12750 || sr < 1000 || sr > 45000)
		return;
	for (int i = 0; i < tp_count; i++) {
		if (abs((int)tps[i].freq_mhz - (int)freq) <= 3 && tps[i].pol == pol)
			return;
	}
	if (tp_count < MAX_TP) {
		tps[tp_count].freq_mhz = freq;
		tps[tp_count].pol = pol;
		tps[tp_count].sr_ksps = sr;
		tps[tp_count].is_s2 = is_s2;
		tps[tp_count].mod = mod;
		tps[tp_count].scanned = 0;
		tp_count++;
	}
}

static uint32_t bcd_to_uint(const uint8_t *b, int digits)
{
	uint32_t val = 0;
	for (int i = 0; i < digits; i++) {
		uint8_t nib = (i & 1) ? (b[i >> 1] & 0x0f) : (b[i >> 1] >> 4);
		val = val * 10 + nib;
	}
	return val;
}

static void parse_nit(const uint8_t *sec, int len)
{
	if (len < 12)
		return;
	int net_desc_len = ((sec[8] & 0x0f) << 8) | sec[9];
	int pos = 10 + net_desc_len;
	if (pos + 2 > len - 4)
		return;
	int ts_loop_len = ((sec[pos] & 0x0f) << 8) | sec[pos + 1];
	pos += 2;
	int end = pos + ts_loop_len;
	if (end > len - 4)
		end = len - 4;

	while (pos + 6 <= end) {
		int desc_len = ((sec[pos + 4] & 0x0f) << 8) | sec[pos + 5];
		int dpos = pos + 6;
		int dend = dpos + desc_len;
		if (dend > end)
			break;

		while (dpos + 2 <= dend) {
			uint8_t dtag = sec[dpos];
			uint8_t dlen = sec[dpos + 1];
			if (dtag == 0x43 && dlen >= 11 && dpos + 2 + dlen <= dend) {
				const uint8_t *p = &sec[dpos + 2];
				uint32_t freq_10khz = bcd_to_uint(p, 8);
				uint32_t freq_mhz = (freq_10khz + 50) / 100;
				uint8_t flags = p[6];
				char pol = ((flags >> 5) & 0x03) == 0 ? 'h' : 'v';
				int is_s2 = (flags >> 2) & 0x01;
				int mod = flags & 0x03;
				uint32_t sr_100sps = bcd_to_uint(p + 7, 7);
				uint32_t sr_ksps = (sr_100sps + 5) / 10;
				add_tp(freq_mhz, pol, sr_ksps, is_s2, mod);
			}
			dpos += 2 + dlen;
		}
		pos = dend;
	}
}

static void extract_pmt_pids(const uint8_t *pmt, int len, uint16_t pmt_pid, char *out, size_t out_sz)
{
	uint16_t vpid = 0;
	uint16_t apid = 0;

	if (len >= 16) {
		int prog_info_len = ((pmt[10] & 0x0f) << 8) | pmt[11];
		int pos = 12 + prog_info_len;
		int end = len - 4;
		while (pos + 5 <= end) {
			uint8_t stype = pmt[pos];
			uint16_t epid = ((pmt[pos + 1] & 0x1f) << 8) | pmt[pos + 2];
			int es_len = ((pmt[pos + 3] & 0x0f) << 8) | pmt[pos + 4];

			/* Video: MPEG1 (0x01), MPEG2 (0x02), H.264 (0x1b), HEVC (0x24) */
			if (!vpid && (stype == 0x01 || stype == 0x02 || stype == 0x1b || stype == 0x24))
				vpid = epid;

			/* Audio: browserkompatibles MPEG1/2 Audio (0x03/0x04) oder AAC (0x0f/0x11) */
			if (!apid && (stype == 0x03 || stype == 0x04 || stype == 0x0f || stype == 0x11))
				apid = epid;

			pos += 5 + es_len;
		}
	}

	if (vpid && apid)
		snprintf(out, out_sz, "0,17,%u,%u,%u", pmt_pid, vpid, apid);
	else if (vpid)
		snprintf(out, out_sz, "0,17,%u,%u", pmt_pid, vpid);
	else if (apid)
		snprintf(out, out_sz, "0,17,%u,%u", pmt_pid, apid);
	else
		snprintf(out, out_sz, "0,17,%u", pmt_pid);
}
static void parse_sdt_section(const uint8_t *sdt, int sdt_len, uint32_t freq_mhz, char pol,
                              uint16_t target_sid, char *sname, size_t sname_sz)
{
	if (sdt_len < 15)
		return;
	int pos = 11;
	while (pos + 5 <= sdt_len - 4) {
		uint16_t s_sid = (sdt[pos] << 8) | sdt[pos + 1];
		int dlen = ((sdt[pos + 3] & 0x0f) << 8) | sdt[pos + 4];
		int dpos = pos + 5;
		int dend = dpos + dlen;
		if (dend > sdt_len - 4)
			break;
		if (s_sid == target_sid) {
			while (dpos + 2 <= dend) {
				if (sdt[dpos] == 0x48 && dpos + 5 <= dend) {
					uint8_t prov_len = sdt[dpos + 3];
					int name_off = dpos + 4 + prov_len;
					if (name_off < dend) {
						uint8_t nlen = sdt[name_off];
						const uint8_t *np = &sdt[name_off + 1];
						if (name_off + 1 + nlen <= dend && nlen > 0) {
							int skip = (np[0] < 0x20) ? 1 : 0;
							int copy = nlen - skip;
							if (copy > (int)sname_sz - 1)
								copy = (int)sname_sz - 1;
							if (copy > 0) {
								memcpy(sname, np + skip, copy);
								sname[copy] = '\0';
							}
						}
					}
				}
				dpos += 2 + sdt[dpos + 1];
			}
			return;
		}
		pos = dend;
	}
}

static int tune_and_scan_tp(int adapter, int fe_fd, int dvr_fd,
                            const struct transponder *tp, int sat_src)
{
	int pol_h = (tp->pol == 'h');
	int hiband = (tp->freq_mhz >= 11700);
	uint32_t if_khz = (tp->freq_mhz - (hiband ? 10600 : 9750)) * 1000;

	struct dvb_diseqc_master_cmd cmd = {
		.msg = { 0xe0, 0x10, 0x38, 0xf0, 0x00, 0x00 },
		.msg_len = 4
	};
	int sw = ((sat_src - 1) & 0x03) << 2;
	if (pol_h) sw |= 0x02;
	if (hiband) sw |= 0x01;
	cmd.msg[3] = 0xf0 | sw;

	ioctl(fe_fd, FE_SET_TONE, SEC_TONE_OFF);
	ioctl(fe_fd, FE_SET_VOLTAGE, pol_h ? SEC_VOLTAGE_18 : SEC_VOLTAGE_13);
	usleep(15000);
	ioctl(fe_fd, FE_DISEQC_SEND_MASTER_CMD, &cmd);
	usleep(15000);
	ioctl(fe_fd, FE_SET_TONE, hiband ? SEC_TONE_ON : SEC_TONE_OFF);

	struct dtv_property props[10];
	memset(props, 0, sizeof(props));
	props[0].cmd = DTV_CLEAR;
	props[1].cmd = DTV_DELIVERY_SYSTEM; props[1].u.data = tp->is_s2 ? SYS_DVBS2 : SYS_DVBS;
	props[2].cmd = DTV_FREQUENCY;       props[2].u.data = if_khz;
	props[3].cmd = DTV_MODULATION;
	if (!tp->is_s2 || tp->mod == 1)
		props[3].u.data = QPSK;
	else if (tp->mod == 2)
		props[3].u.data = PSK_8;
	else
		props[3].u.data = QAM_AUTO;
	props[4].cmd = DTV_SYMBOL_RATE;     props[4].u.data = tp->sr_ksps * 1000;
	props[5].cmd = DTV_INNER_FEC;       props[5].u.data = FEC_AUTO;
	props[6].cmd = DTV_INVERSION;       props[6].u.data = INVERSION_AUTO;
	props[7].cmd = DTV_ROLLOFF;         props[7].u.data = ROLLOFF_AUTO;
	props[8].cmd = DTV_PILOT;           props[8].u.data = PILOT_AUTO;
	props[9].cmd = DTV_TUNE;

	struct dtv_properties cmdseq = { .num = 10, .props = props };
	if (ioctl(fe_fd, FE_SET_PROPERTY, &cmdseq) < 0)
		return -1;

	/* Dem MxL584 450 ms Zeit geben, den alten Lock abzubauen und den neuen Transponder zu locken */
	usleep(450000);

	uint8_t drain[188 * 16];
	while (read(dvr_fd, drain, sizeof(drain)) > 0) {}

	uint16_t pids[3] = { 0x0000, 0x0010, 0x0011 };
	int dmx_fds[3] = { -1, -1, -1 };
	char dmx_path[128];
	snprintf(dmx_path, sizeof(dmx_path), "/dev/dvb/adapter%d/demux0", adapter);

	for (int i = 0; i < 3; i++) {
		dmx_fds[i] = open(dmx_path, O_RDWR);
		if (dmx_fds[i] >= 0) {
			struct dmx_pes_filter_params flt;
			memset(&flt, 0, sizeof(flt));
			flt.pid = pids[i];
			flt.input = DMX_IN_FRONTEND;
			flt.output = DMX_OUT_TS_TAP;
			flt.pes_type = DMX_PES_OTHER;
			flt.flags = DMX_IMMEDIATE_START;
			ioctl(dmx_fds[i], DMX_SET_PES_FILTER, &flt);
		}
	}

	int locked = 0;
	for (int i = 0; i < 25; i++) {
		fe_status_t st = 0;
		ioctl(fe_fd, FE_READ_STATUS, &st);
		if (st & FE_HAS_LOCK) {
			locked = 1;
			break;
		}
		usleep(100000);
	}

	if (!locked) {
		for (int i = 0; i < 3; i++) {
			if (dmx_fds[i] >= 0) {
				ioctl(dmx_fds[i], DMX_STOP);
				close(dmx_fds[i]);
			}
		}
		return -1;
	}

	puts("LOCK");
	fflush(stdout);

	/* 150 ms warten, damit nachlaufende DMA-Pakete des vorherigen Transponders ankommen, und dann leeren */
	usleep(150000);
	{
		uint8_t big_drain[65536];
		while (read(dvr_fd, big_drain, sizeof(big_drain)) > 0) {}
	}

	uint8_t sec_buf[3][4096];
	size_t sec_pos[3] = { 0, 0, 0 };
	size_t sec_len[3] = { 0, 0, 0 };
	int collecting[3] = { 0, 0, 0 };

	uint8_t pat[4096];
	int pat_len = 0, nit_len = 0, sdt_done = 0;
	uint32_t nit_seen_mask = 0;

	/* Mehrere SDT-Sektionen (z. B. Section 0 + 1 bei großen Paketen) vollständig speichern */
	uint8_t sdt_secs[8][4096];
	int sdt_sec_lens[8] = {0};
	uint8_t sdt_seen_mask = 0;

	/* Schritt 2A: PAT (0), NIT (16) und alle SDT-Sektionen (17) einsammeln */
	int max_wait = (tp_count < 95) ? 6 : 3;
	time_t t0 = time(NULL);
	while ((time(NULL) - t0) < max_wait && (!pat_len || !sdt_done || (!nit_len && tp_count < 95))) {
		struct pollfd pfd = { .fd = dvr_fd, .events = POLLIN };
		if (poll(&pfd, 1, 100) <= 0)
			continue;

		uint8_t ts[188 * 64];
		ssize_t n = read(dvr_fd, ts, sizeof(ts));
		if (n <= 0)
			continue;

		for (ssize_t off = 0; off + 188 <= n; off += 188) {
			const uint8_t *pkt = &ts[off];
			if (pkt[0] != 0x47)
				continue;

			uint16_t pid = ((pkt[1] & 0x1f) << 8) | pkt[2];
			int sidx = (pid == 0x0000) ? 0 : (pid == 0x0010) ? 1 : (pid == 0x0011) ? 2 : -1;
			if (sidx < 0)
				continue;
			if ((sidx == 0 && pat_len) || (sidx == 1 && nit_len) || (sidx == 2 && sdt_done))
				continue;

			uint8_t want_tid = (sidx == 0) ? 0x00 : (sidx == 1) ? 0x40 : 0x42;
			int pusi = (pkt[1] >> 6) & 1;
			int afc = (pkt[3] >> 4) & 3;
			if (!(afc & 1))
				continue;

			int idx = 4 + ((afc & 2) ? (1 + pkt[4]) : 0);
			if (idx >= 188)
				continue;

			if (pusi) {
				idx += 1 + pkt[idx];
				if (idx >= 188 || pkt[idx] != want_tid) {
					collecting[sidx] = 0;
					continue;
				}
				sec_pos[sidx] = 0;
				sec_len[sidx] = 0;
				collecting[sidx] = 1;
			}

			if (!collecting[sidx])
				continue;

			size_t copy = (size_t)(188 - idx);
			if (sec_pos[sidx] + copy > 4096)
				copy = 4096 - sec_pos[sidx];
			memcpy(sec_buf[sidx] + sec_pos[sidx], pkt + idx, copy);
			sec_pos[sidx] += copy;

			if (sec_len[sidx] == 0 && sec_pos[sidx] >= 3) {
				sec_len[sidx] = 3 + (((sec_buf[sidx][1] & 0x0f) << 8) | sec_buf[sidx][2]);
				if (sec_len[sidx] > 4096) {
					collecting[sidx] = 0;
					continue;
				}
			}

			if (sec_len[sidx] > 0 && sec_pos[sidx] >= sec_len[sidx]) {
				if (sidx == 0) {
					uint16_t tsid = (sec_buf[0][3] << 8) | sec_buf[0][4];
					if (tsid == last_tsid && (time(NULL) - t0) < 2) {
						collecting[0] = 0;
						continue;
					}
					last_tsid = tsid;
					memcpy(pat, sec_buf[0], sec_len[0]);
					pat_len = (int)sec_len[0];
				} else if (sidx == 1) {
					uint8_t sec_num = sec_buf[1][6];
					uint8_t last_sec = sec_buf[1][7];
					if (sec_num < 32 && !(nit_seen_mask & (1U << sec_num))) {
						nit_seen_mask |= (1U << sec_num);
						parse_nit(sec_buf[1], (int)sec_len[1]);
					}
					uint32_t want_mask = (last_sec < 31) ? ((1U << (last_sec + 1)) - 1U) : 0xffffffffU;
					if ((nit_seen_mask & want_mask) == want_mask)
						nit_len = (int)sec_len[1];
				} else {
					uint8_t sec_num = sec_buf[2][6];
					uint8_t last_sec = sec_buf[2][7];
					if (sec_num < 8 && !(sdt_seen_mask & (1U << sec_num))) {
						sdt_seen_mask |= (1U << sec_num);
						memcpy(sdt_secs[sec_num], sec_buf[2], sec_len[2]);
						sdt_sec_lens[sec_num] = (int)sec_len[2];
					}
					uint8_t want_sdt = (last_sec < 7) ? ((1U << (last_sec + 1)) - 1U) : 0xffU;
					if ((sdt_seen_mask & want_sdt) == want_sdt)
						sdt_done = 1;
				}
				collecting[sidx] = 0;
			}
		}
	}

	/* Schritt 2B: Die 3 SI-Filter wieder sauber freigeben */
	for (int i = 0; i < 3; i++) {
		if (dmx_fds[i] >= 0) {
			ioctl(dmx_fds[i], DMX_STOP);
			close(dmx_fds[i]);
		}
	}
	usleep(100000);
	/* Schritt 2C: Eindeutige PMT-PIDs ohne Duplikate bestimmen (max. 24) */
	uint16_t uniq_pmts[24];
	uint8_t pmt_buf[24][1024];
	size_t pmt_pos[24] = {0}, pmt_slen[24] = {0};
	int pmt_col[24] = {0}, pmt_done[24] = {0};
	int uniq_cnt = 0;

	if (pat_len >= 12) {
		for (int p = 8; p + 4 <= pat_len - 4; p += 4) {
			uint16_t sid = (pat[p] << 8) | pat[p + 1];
			uint16_t pmt = ((pat[p + 2] & 0x1f) << 8) | pat[p + 3];
			if (sid == 0)
				continue;
			int exists = 0;
			for (int j = 0; j < uniq_cnt; j++) {
				if (uniq_pmts[j] == pmt) {
					exists = 1;
					break;
				}
			}
			if (!exists && uniq_cnt < 24)
				uniq_pmts[uniq_cnt++] = pmt;
		}
	}

	/* Schritt 2D: Alle eindeutigen PMTs gemeinsam auslesen */
	if (uniq_cnt > 0) {
		int p_fds[24];
		while (read(dvr_fd, drain, sizeof(drain)) > 0) {}

		for (int i = 0; i < uniq_cnt; i++) {
			p_fds[i] = open(dmx_path, O_RDWR);
			if (p_fds[i] >= 0) {
				struct dmx_pes_filter_params flt;
				memset(&flt, 0, sizeof(flt));
				flt.pid = uniq_pmts[i];
				flt.input = DMX_IN_FRONTEND;
				flt.output = DMX_OUT_TS_TAP;
				flt.pes_type = DMX_PES_OTHER;
				flt.flags = DMX_IMMEDIATE_START;
				ioctl(p_fds[i], DMX_SET_PES_FILTER, &flt);
			}
		}

		int done_cnt = 0;
		time_t pt0 = time(NULL);
		while ((time(NULL) - pt0) < 4 && done_cnt < uniq_cnt) {
			struct pollfd pfd = { .fd = dvr_fd, .events = POLLIN };
			if (poll(&pfd, 1, 50) <= 0)
				continue;
			uint8_t ts[188 * 64];
			ssize_t n = read(dvr_fd, ts, sizeof(ts));
			if (n <= 0)
				continue;
			for (ssize_t off = 0; off + 188 <= n; off += 188) {
				const uint8_t *pkt = &ts[off];
				if (pkt[0] != 0x47)
					continue;
				uint16_t pid = ((pkt[1] & 0x1f) << 8) | pkt[2];
				int k = -1;
				for (int i = 0; i < uniq_cnt; i++) {
					if (!pmt_done[i] && uniq_pmts[i] == pid) {
						k = i;
						break;
					}
				}
				if (k < 0)
					continue;
				int pusi = (pkt[1] >> 6) & 1;
				int afc = (pkt[3] >> 4) & 3;
				if (!(afc & 1))
					continue;
				int idx = 4 + ((afc & 2) ? (1 + pkt[4]) : 0);
				if (idx >= 188)
					continue;
				if (pusi) {
					idx += 1 + pkt[idx];
					if (idx >= 188 || pkt[idx] != 0x02) {
						pmt_col[k] = 0;
						continue;
					}
					pmt_pos[k] = 0;
					pmt_slen[k] = 0;
					pmt_col[k] = 1;
				}
				if (!pmt_col[k])
					continue;
				size_t copy = (size_t)(188 - idx);
				if (pmt_pos[k] + copy > 1024)
					copy = 1024 - pmt_pos[k];
				memcpy(pmt_buf[k] + pmt_pos[k], pkt + idx, copy);
				pmt_pos[k] += copy;
				if (pmt_slen[k] == 0 && pmt_pos[k] >= 3) {
					pmt_slen[k] = 3 + (((pmt_buf[k][1] & 0x0f) << 8) | pmt_buf[k][2]);
					if (pmt_slen[k] > 1024) {
						pmt_col[k] = 0;
						continue;
					}
				}
				if (pmt_slen[k] > 0 && pmt_pos[k] >= pmt_slen[k]) {
					pmt_done[k] = 1;
					pmt_col[k] = 0;
					done_cnt++;
				}
			}
		}

		for (int i = 0; i < uniq_cnt; i++) {
			if (p_fds[i] >= 0) {
				ioctl(p_fds[i], DMX_STOP);
				close(p_fds[i]);
			}
		}
	}

	/* Schritt 3: Kanäle mit allen SDT-Sektionen und gefundenen PMT-PIDs speichern */
	int start_idx = ch_count;
	if (pat_len >= 12) {
		for (int p = 8; p + 4 <= pat_len - 4; p += 4) {
			uint16_t sid = (pat[p] << 8) | pat[p + 1];
			uint16_t pmt = ((pat[p + 2] & 0x1f) << 8) | pat[p + 3];
			if (sid == 0 || ch_count >= MAX_CH)
				continue;

			char sname[128];
			snprintf(sname, sizeof(sname), "SID_%u_%u%c", sid, tp->freq_mhz, tp->pol);

			for (int s = 0; s < 8; s++) {
				if (sdt_sec_lens[s] > 0)
					parse_sdt_section(sdt_secs[s], sdt_sec_lens[s],
					                  tp->freq_mhz, tp->pol, sid, sname, sizeof(sname));
			}

			strncpy(chs[ch_count].name, sname, sizeof(chs[ch_count].name) - 1);
			chs[ch_count].name[sizeof(chs[ch_count].name) - 1] = '\0';
			chs[ch_count].sid = sid;
			chs[ch_count].pmt_pid = pmt;

			int found_pmt = -1;
			for (int j = 0; j < uniq_cnt; j++) {
				if (pmt_done[j] && uniq_pmts[j] == pmt) {
					found_pmt = j;
					break;
				}
			}
			if (found_pmt >= 0) {
				extract_pmt_pids(pmt_buf[found_pmt], (int)pmt_slen[found_pmt],
				                 pmt, chs[ch_count].pids_str, sizeof(chs[ch_count].pids_str));
			} else {
				snprintf(chs[ch_count].pids_str, sizeof(chs[ch_count].pids_str), "0,17,%u", pmt);
			}

			chs[ch_count].freq_mhz = tp->freq_mhz;
			chs[ch_count].pol = tp->pol;
			chs[ch_count].sr_ksps = tp->sr_ksps;
			chs[ch_count].is_s2 = tp->is_s2;
			chs[ch_count].mod = tp->mod;
			chs[ch_count].sat_src = sat_src;
			ch_count++;
		}
	}

	printf(" -> %d Kanaele (gesamt: %d)\n", ch_count - start_idx, ch_count);
	fflush(stdout);
	return 0;
}

int main(int argc, char **argv)
{
	int adapter = 3;
	int sat_src = 1;
	uint32_t start_freq = 11347;
	char start_pol = 'v';
	uint32_t start_sr = 22000;
	int start_s2 = 1;
	const char *host_ip = "192.168.1.60";
	const char *outfile = "/data/channels.m3u8";
	int opt;

	while ((opt = getopt(argc, argv, "a:s:f:p:r:m:i:o:")) != -1) {
		switch (opt) {
		case 'a': adapter = atoi(optarg); break;
		case 's': sat_src = atoi(optarg); break;
		case 'f': start_freq = (uint32_t)atoi(optarg); break;
		case 'p': start_pol = (optarg[0] == 'v' || optarg[0] == 'V') ? 'v' : 'h'; break;
		case 'r': start_sr = (uint32_t)atoi(optarg); break;
		case 'm': start_s2 = (strcasecmp(optarg, "dvbs2") == 0); break;
		case 'i': host_ip = optarg; break;
		case 'o': outfile = optarg; break;
		}
	}

	char fe_path[128], dvr_path[128];
	snprintf(fe_path, sizeof(fe_path), "/dev/dvb/adapter%d/frontend0", adapter);
	snprintf(dvr_path, sizeof(dvr_path), "/dev/dvb/adapter%d/dvr0", adapter);

	int fe_fd = open(fe_path, O_RDWR | O_NONBLOCK);
	if (fe_fd < 0) {
		perror(fe_path);
		return 1;
	}

	int dvr_fd = open(dvr_path, O_RDONLY | O_NONBLOCK);
	if (dvr_fd < 0) {
		perror(dvr_path);
		close(fe_fd);
		return 1;
	}

	ioctl(fe_fd, FE_SET_FRONTEND_TUNE_MODE, FE_TUNE_MODE_ONESHOT);

	/* Einmaliger Tuner-Warmup nach minisatip-Stop, damit der 1. Transponder sofort lockt */
	{
		struct transponder warm = { .freq_mhz = 10744, .pol = 'h', .sr_ksps = 22000, .is_s2 = 0, .mod = 1 };
		tune_and_scan_tp(adapter, fe_fd, dvr_fd, &warm, sat_src);
		tp_count = 0;
		ch_count = 0;
	}

	usleep(200000);
	add_tp(start_freq, start_pol, start_sr, start_s2, start_s2 ? 2 : 1);

	for (int i = 0; i < tp_count; i++) {
		if (tps[i].scanned)
			continue;

		tps[i].scanned = 1;
		printf("[%d/%d] Scanne %u MHz %c (SR %u, %s)... ",
		       i + 1, tp_count, tps[i].freq_mhz, tps[i].pol,
		       tps[i].sr_ksps, tps[i].is_s2 ? "DVB-S2" : "DVB-S");
		fflush(stdout);

		if (tune_and_scan_tp(adapter, fe_fd, dvr_fd, &tps[i], sat_src) < 0)
			puts("kein Signal");
	}

	close(dvr_fd);
	close(fe_fd);

	FILE *fp = fopen(outfile, "w");
	if (!fp) {
		perror(outfile);
		return 1;
	}
	fprintf(fp, "#EXTM3U\n");
	for (int i = 0; i < ch_count; i++) {
		fprintf(fp, "#EXTINF:-1,%s\n", chs[i].name);
		fprintf(fp, "http://%s:8080/?src=%d&freq=%u&pol=%c&sr=%u&msys=%s%s&x_pmt=%u&pids=%s\n",
		        host_ip, chs[i].sat_src, chs[i].freq_mhz, chs[i].pol,
		        chs[i].sr_ksps,
		        chs[i].is_s2 ? "dvbs2" : "dvbs",
		        chs[i].is_s2 ? (chs[i].mod == 1 ? "&mtype=qpsk" : "&mtype=8psk") : "",
		        chs[i].pmt_pid,
		        chs[i].pids_str);
	}
	fclose(fp);
	printf("Fertig: %d Kanäle in %s gespeichert.\n", ch_count, outfile);
	return 0;
}

