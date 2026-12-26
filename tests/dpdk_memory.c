#include <stdio.h>
#include <stdlib.h>

#include <rte_eal.h>
#include "portals4.h"

#define CHECK(call, expected) do { \
	int rc = (call); \
	if (rc != (expected)) { \
		fprintf(stderr, "%s returned %d, expected %d\n", #call, rc, expected); \
		return EXIT_FAILURE; \
	} \
} while (0)

static int test_device_polling(void)
{
	enum { DEVICE_COUNT = 9 };
	ptl_handle_ni_t nis[DEVICE_COUNT];
	ptl_handle_eq_t eqs[DEVICE_COUNT];
	ptl_handle_ct_t cts[DEVICE_COUNT];
	ptl_size_t thresholds[DEVICE_COUNT];
	ptl_event_t event;
	ptl_ct_event_t ct_event;
	unsigned int which;
	ptl_ni_limits_t limits = {
		.max_entries = 1,
		.max_unexpected_headers = 1,
		.max_pt_index = 1,
		.max_triggered_ops = 1,
	};

	for (unsigned int i = 0; i < DEVICE_COUNT; i++) {
		CHECK(PtlNIInit(i, PTL_NI_PHYSICAL | PTL_NI_NO_MATCHING,
				PTL_PID_ANY, &limits, NULL, &nis[i]), PTL_OK);
		CHECK(PtlEQAlloc(nis[i], 1, &eqs[i]), PTL_OK);
		CHECK(PtlCTAlloc(nis[i], &cts[i]), PTL_OK);
		thresholds[i] = 1;
	}
	CHECK(PtlEQPoll(eqs, DEVICE_COUNT, 0, &event, &which), PTL_EQ_EMPTY);
	CHECK(PtlCTPoll(cts, thresholds, DEVICE_COUNT, 0, &ct_event, &which),
	      PTL_CT_NONE_REACHED);
	CHECK(PtlCTInc(cts[DEVICE_COUNT - 1], (ptl_ct_event_t){ .success = 1 }), PTL_OK);
	CHECK(PtlCTPoll(cts, thresholds, DEVICE_COUNT, 0, &ct_event, &which), PTL_OK);
	if (which != DEVICE_COUNT - 1 || ct_event.success != 1) {
		fprintf(stderr, "Polling lost the last device's counting event\n");
		return EXIT_FAILURE;
	}
	for (unsigned int i = 0; i < DEVICE_COUNT; i++) {
		CHECK(PtlEQFree(eqs[i]), PTL_OK);
		CHECK(PtlCTFree(cts[i]), PTL_OK);
		CHECK(PtlNIFini(nis[i]), PTL_OK);
	}
	return EXIT_SUCCESS;
}

int main(void)
{
	ptl_handle_ni_t ni;
	ptl_handle_eq_t eqs[1024], extra_eq;
	ptl_handle_md_t mds[1024], extra_md;
	char data = 0;
	ptl_md_t md = {
		.start = &data,
		.length = sizeof(data),
		.eq_handle = PTL_EQ_NONE,
		.ct_handle = PTL_CT_NONE,
	};

	CHECK(PtlInit(), PTL_OK);
	CHECK(PtlNIInit(PTL_IFACE_DEFAULT, PTL_NI_PHYSICAL | PTL_NI_NO_MATCHING,
			PTL_PID_ANY, NULL, NULL, &ni), PTL_OK);
	for (size_t i = 0; i < 1024; i++) {
		CHECK(PtlEQAlloc(ni, 1, &eqs[i]), PTL_OK);
		CHECK(PtlMDBind(ni, &md, &mds[i]), PTL_OK);
	}
	extra_eq = eqs[0];
	extra_md = mds[0];
	CHECK(PtlEQAlloc(ni, 1, &extra_eq), PTL_NO_SPACE);
	CHECK(PtlMDBind(ni, &md, &extra_md), PTL_NO_SPACE);
	if (extra_eq.handle != NULL || extra_md.handle != NULL) {
		fprintf(stderr, "Failed EQ/MD allocations did not clear output handles\n");
		return EXIT_FAILURE;
	}

	CHECK(PtlEQFree(eqs[0]), PTL_OK);
	CHECK(PtlMDRelease(mds[0]), PTL_OK);
	CHECK(PtlEQAlloc(ni, 1, &eqs[0]), PTL_OK);
	CHECK(PtlMDBind(ni, &md, &mds[0]), PTL_OK);
	for (size_t i = 0; i < 1024; i++) {
		CHECK(PtlEQFree(eqs[i]), PTL_OK);
		CHECK(PtlMDRelease(mds[i]), PTL_OK);
	}
	CHECK(PtlNIFini(ni), PTL_OK);
	CHECK(test_device_polling(), EXIT_SUCCESS);
	PtlFini();
	CHECK(rte_eal_cleanup(), 0);
	return EXIT_SUCCESS;
}
