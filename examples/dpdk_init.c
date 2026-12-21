#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <rte_eal.h>
#include <rte_errno.h>

#include "portals4.h"
#include "portals4_ext.h"

int main(int argc, char **argv)
{
	int ret;
	int result = EXIT_SUCCESS;

	ret = rte_eal_init(argc, argv);
	if (ret < 0) {
		fprintf(stderr, "rte_eal_init failed: %s\n", rte_strerror(rte_errno));
		return EXIT_FAILURE;
	}

	ret = PtlInit();
	if (ret != PTL_OK) {
		fprintf(stderr, "PtlInit failed: %s\n", PtlToStr(ret, PTL_STR_ERROR));
		result = EXIT_FAILURE;
	} else {
		printf("DPDK EAL and Portals initialized successfully\n");
		PtlFini();
	}

	ret = rte_eal_cleanup();
	if (ret != 0) {
		fprintf(stderr, "rte_eal_cleanup failed: %s\n", strerror(-ret));
		result = EXIT_FAILURE;
	}
	return result;
}
