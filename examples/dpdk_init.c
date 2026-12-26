#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <rte_eal.h>

#include "portals4.h"
#include "portals4_ext.h"

int main(void)
{
	int ret;
	int result = EXIT_SUCCESS;

	ret = PtlInit();
	if (ret != PTL_OK) {
		fprintf(stderr, "PtlInit failed: %s\n", PtlToStr(ret, PTL_STR_ERROR));
		return EXIT_FAILURE;
	}

	printf("DPDK EAL and Portals initialized successfully\n");
	PtlFini();

	ret = rte_eal_cleanup();
	if (ret != 0) {
		fprintf(stderr, "rte_eal_cleanup failed: %s\n", strerror(-ret));
		result = EXIT_FAILURE;
	}
	return result;
}
