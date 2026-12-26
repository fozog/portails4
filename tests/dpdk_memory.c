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
	CHECK(PtlEQAlloc(ni, 1, &extra_eq), PTL_NO_SPACE);
	CHECK(PtlMDBind(ni, &md, &extra_md), PTL_NO_SPACE);

	CHECK(PtlEQFree(eqs[0]), PTL_OK);
	CHECK(PtlMDRelease(mds[0]), PTL_OK);
	CHECK(PtlEQAlloc(ni, 1, &eqs[0]), PTL_OK);
	CHECK(PtlMDBind(ni, &md, &mds[0]), PTL_OK);
	for (size_t i = 0; i < 1024; i++) {
		CHECK(PtlEQFree(eqs[i]), PTL_OK);
		CHECK(PtlMDRelease(mds[i]), PTL_OK);
	}
	CHECK(PtlNIFini(ni), PTL_OK);
	PtlFini();
	CHECK(rte_eal_cleanup(), 0);
	return EXIT_SUCCESS;
}
