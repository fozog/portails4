/*
 * Copyright (C) Bull S.A.S - 2024
 *
 * This program is free software; you can redistribute it and/or modify it under the terms of the
 * GNU General Public License as published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without
 * even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along with this program; if
 * not, write to the Free Software Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA
 * 02110-1301, USA.
 *
 * BXI Low Level Team
 *
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <inttypes.h>
#include <signal.h>
#include <stdint.h>
#include <unistd.h>

#include "portals4.h"
#include "portals4_ext.h"

#include <rte_eal.h>
#include <rte_errno.h>

#include "hello.h"

/*
 * this file represent a client sendind a message to a server
 *
 * Usage: ./client [EAL options] -- <nid> <number of messages>
 *
 */

#if defined(__i386__) || defined(__x86_64__)

struct timing_stats {
	uint64_t min;
	uint64_t max;
	long double total;
};

static volatile sig_atomic_t interrupted;

static void on_sigint(int signo)
{
	(void)signo;
	interrupted = 1;
}

static uint64_t read_ticks(void)
{
	uint32_t lo, hi;

	__asm__ volatile("lfence\n\trdtsc\n\tlfence" : "=a"(lo), "=d"(hi) : : "memory");
	return ((uint64_t)hi << 32) | lo;
}

static void record_timing(struct timing_stats *stats, uint64_t ticks, uint64_t count)
{
	if (count == 0 || ticks < stats->min)
		stats->min = ticks;
	if (count == 0 || ticks > stats->max)
		stats->max = ticks;
	stats->total += ticks;
}

static void print_stats(const struct timing_stats *stats, uint64_t count)
{
	static const char *names[] = { "Send phase", "Send wait", "Ack wait", "Round trip" };
	size_t i;

	printf("\nCompleted messages: %" PRIu64 "\n", count);
	for (i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
		if (count == 0)
			printf("%s: no completed messages\n", names[i]);
		else
			printf("%s (TSC ticks): min=%" PRIu64 " max=%" PRIu64 " avg=%.2Lf\n",
			       names[i], stats[i].min, stats[i].max, stats[i].total / count);
	}
	fflush(stdout);
}

static int wait_event(ptl_handle_eq_t eqh, ptl_event_t *ev)
{
	int ret;
	unsigned int which;

	do {
		if (interrupted)
			return PTL_ABORTED;
		ret = PtlEQPoll(&eqh, 1, 10, ev, &which);
	} while (ret == PTL_EQ_EMPTY);
	return ret;
}

int main(int argc, char **argv)
{
	int res = 0;
	int ret;
	ptl_handle_ni_t nih;
	ptl_handle_eq_t eqh;
	ptl_handle_md_t mdh;
	ptl_event_t ev;
	ptl_md_t md;
	ptl_hdr_data_t header_data = 1234;
	ptl_process_t id_server = { .phys = { .pid = SERVER_PID, .nid = 0 } };
	struct timing_stats stats[4] = { 0 };
	struct sigaction sa = { 0 };
	uint64_t count = 0;
	uint64_t start, sent, send_event, ack_event;
	long nid;
	long num_messages, n;
	char *p;

	ret = rte_eal_init(argc, argv);
	if (ret < 0) {
		fprintf(stderr, "rte_eal_init failed: %s\n", rte_strerror(rte_errno));
		return EXIT_FAILURE;
	}
	argc -= ret;
	argv += ret;

	if (argc < 3) {
		fprintf(stderr, "Usage: client [EAL options] -- <nid> <number of messages>\n");
		res = EXIT_FAILURE;
		goto eal_cleanup;
	}

	errno = 0;
	num_messages = strtol(argv[2], &p, 10);
	if (errno || p == argv[2] || *p != '\0' || num_messages < 0) {
		fprintf(stderr, "Invalid number of messages: %s\n", argv[2]);
		res = EXIT_FAILURE;
		goto eal_cleanup;
	}

	errno = 0;
	nid = strtol(argv[1], &p, 10);
	if (errno || p == argv[1] || *p != '\0') {
		fprintf(stderr, "An invalid character was found before the end of the string\n");
		res = EXIT_FAILURE;
		goto eal_cleanup;
	}
	id_server.phys.nid = nid;

	sa.sa_handler = on_sigint;
	sigemptyset(&sa.sa_mask);
	if (sigaction(SIGINT, &sa, NULL) != 0) {
		perror("sigaction");
		res = EXIT_FAILURE;
		goto eal_cleanup;
	}

	printf("\n--- client interface --- \n \n");

	ret = PtlInit();
	if (ret != PTL_OK) {
		fprintf(stderr, "PtlInit failed : %s \n", PtlToStr(ret, PTL_STR_ERROR));
		res = EXIT_FAILURE;
		goto eal_cleanup;
	}

	ret = PtlNIInit(PTL_IFACE_DEFAULT, PTL_NI_NO_MATCHING | PTL_NI_PHYSICAL, PTL_PID_ANY, NULL,
			NULL, &nih);
	if (ret != PTL_OK) {
		fprintf(stderr, "PtlNIInit failed : %s \n", PtlToStr(ret, PTL_STR_ERROR));
		res = 1;
		goto fini;
	}

	char message[100] = "Let's check this message that should be around 100 characters long for testing purposes";
	size_t message_len = strlen(message) + 1;
	for (n = num_messages; n > 0 && !interrupted; n--) {
		start = read_ticks();
		if (n == 1) {
			message[0] = '\0';
			message_len = 1;
		}
		ret = PtlEQAlloc(nih, 10, &eqh);
		if (ret != PTL_OK) {
			fprintf(stderr, "PtlEQAlloc failed : %s \n", PtlToStr(ret, PTL_STR_ERROR));
			res = 1;
			goto ni_fini;
		}

		/* describe the memory used to send the message */
		md = (ptl_md_t){ .start = message,
				.length = message_len,
				.options = 0,
				.eq_handle = eqh,
				.ct_handle = PTL_CT_NONE };

		ret = PtlMDBind(nih, &md, &mdh);
		if (ret != PTL_OK) {
			fprintf(stderr, "PtlMDBind failed : %s \n", PtlToStr(ret, PTL_STR_ERROR));
			res = 1;
			goto eq_free;
		}

		if (interrupted)
			goto md_release;

		/* send the message to the server specified by id_server */
		ret = PtlPut(mdh, 0, message_len, PTL_ACK_REQ, id_server, 0, 0, 0, NULL,
				header_data);
		if (ret != PTL_OK) {
			fprintf(stderr, "PtlPut failed : %s \n", PtlToStr(ret, PTL_STR_ERROR));
			res = 1;
			goto md_release;
		}
		sent = read_ticks();

		/* wait to receive the send event message */
		ret = wait_event(eqh, &ev);
		send_event = read_ticks();
		if (interrupted)
			goto interrupted_inflight;
		if (ret != PTL_OK) {
			fprintf(stderr, "PtlEQPoll failed : %s \n", PtlToStr(ret, PTL_STR_ERROR));
			res = 1;
			goto md_release;
		}
		if (ev.type != PTL_EVENT_SEND || ev.ni_fail_type != PTL_NI_OK) {
			fprintf(stderr, "Unexpected or failed send event: type=%d, failure=%d\n",
				ev.type, ev.ni_fail_type);
			res = 1;
			goto md_release;
		}

		/* wait to receive the ack from our recipient */
		ret = wait_event(eqh, &ev);
		ack_event = read_ticks();
		if (interrupted && ret != PTL_OK)
			goto interrupted_inflight;
		if (ret != PTL_OK) {
			fprintf(stderr, "PtlEQPoll failed : %s \n", PtlToStr(ret, PTL_STR_ERROR));
			res = 1;
			goto md_release;
		}
		if (ev.type != PTL_EVENT_ACK || ev.ni_fail_type != PTL_NI_OK) {
			fprintf(stderr, "Unexpected or failed ack event: type=%d, failure=%d\n",
				ev.type, ev.ni_fail_type);
			res = 1;
			goto md_release;
		}
		record_timing(&stats[0], sent - start, count);
		record_timing(&stats[1], send_event - sent, count);
		record_timing(&stats[2], ack_event - send_event, count);
		record_timing(&stats[3], ack_event - start, count);
		count++;

		ret = PtlMDRelease(mdh);
		if (ret != PTL_OK) {
			fprintf(stderr, "PtlMDRelease failed : %s \n", PtlToStr(ret, PTL_STR_ERROR));
			res = 1;
			goto ni_fini;
		}
		ret = PtlEQFree(eqh);
		if (ret != PTL_OK) {
			fprintf(stderr, "PtlEQFree failed : %s \n", PtlToStr(ret, PTL_STR_ERROR));
			res = 1;
			goto ni_fini;
		}
	}
	goto ni_fini;

md_release:
	ret = PtlMDRelease(mdh);
	if (ret != PTL_OK) {
		fprintf(stderr, "PtlMDRelease failed : %s \n", PtlToStr(ret, PTL_STR_ERROR));
		res = 1;
		goto ni_fini;
	}
eq_free:
	ret = PtlEQFree(eqh);
	if (ret != PTL_OK) {
		fprintf(stderr, "PtlEQFree failed : %s \n", PtlToStr(ret, PTL_STR_ERROR));
		res = 1;
	}
ni_fini:
	PtlNIFini(nih);
fini:
	PtlFini();
	print_stats(stats, count);

eal_cleanup:
	ret = rte_eal_cleanup();
	if (ret != 0) {
		fprintf(stderr, "rte_eal_cleanup failed: %s\n", strerror(-ret));
		res = EXIT_FAILURE;
	}

	return interrupted ? 128 + SIGINT : res;

interrupted_inflight:
	print_stats(stats, count);
	/* Releasing an in-flight MD can wait indefinitely for an unreachable peer. */
	_exit(128 + SIGINT);
}

#else
int main(void)
{
	fprintf(stderr, "The hello client requires x86 RDTSC support\n");
	return 1;
}
#endif