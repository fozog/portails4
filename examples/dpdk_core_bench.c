#define _GNU_SOURCE

/*

#In the context of  `numactl --hardware`:
available: 2 nodes (0-1)
node 0 cpus: 0 2 4 6 8 10 12 14 16 18 20 22 24 26 28 30
node 0 size: 96329 MB
node 0 free: 66544 MB
node 1 cpus: 1 3 5 7 9 11 13 15 17 19 21 23 25 27 29 31
node 1 size: 92665 MB
node 1 free: 84829 MB

#Linux kernel boot parameters:
GRUB_CMDLINE_LINUX_DEFAULT="default_hugepagesz=1G hugepagesz=1G hugepages=0:24,1:4 isolcpus=20,22,24,26,28,30  nohz_full=20,22,24,26,28,30 rcu_nocbs=20,22,24,26,28,30 intel_iommu=on iommu=pt"

#non-root DPDK app
sudo groupadd -f dpdk
sudo usermod -aG dpdk $USER
sudo chown root:dpdk /dev/hugepages
sudo chmod 2770 /dev/hugepages

#For Portails4: that uses the Kernel stack, lets increase the maximum socket buffer sizes:
sudo sysctl -w net.core.rmem_max=67108864
sudo sysctl -w net.core.wmem_max=67108864

#Launch:
sudo nice -20 numactl --physcpubind=20,22,24,26,28,30 build/examples/dpdk_core_bench -l 20,22,24,26,28,30 -- 0 500 <nid>

*/


#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <stdbool.h>
#include <stdatomic.h>
#include <portals4.h>

#include <rte_eal.h>
#include <rte_mempool.h>
#include <rte_cycles.h>
#include <rte_lcore.h>
#include <rte_malloc.h>

/* =========================================================================
 * Benchmark Configuration
 * ========================================================================= */
#define TOTAL_MESSAGES   100000000ULL          // 100 Million total PtlPut ops
#define QUEUE_DEPTH      1024                  // Max in-flight per lcore
#define LOW_WATERMARK    200                   // Replenish when <= 200 in-flight
#define MAX_WORKERS      32

#define POOL_OBJS_PER_LCORE 8192               // Generous headroom per lcore
#define POOL_OBJ_SIZE       2048               // Max payload per buffer
#define POOL_CACHE_SIZE     512                // Lockless per-lcore cache size

#define TARGET_BUF_SIZE  (16ULL * 1024 * 1024) // 16 MB per target lcore


#define PTL_CHECK(call) do { \
    int _rc = (call); \
    if (_rc != PTL_OK) { \
        fprintf(stderr, "[Lcore %u] Portals error %d at %s:%d (%s)\n", \
                rte_lcore_id(), _rc, __FILE__, __LINE__, #call); \
        rte_exit(EXIT_FAILURE, "Portals failure\n"); \
    } \
} while (0)

/* =========================================================================
 * Shared Synchronization & Worker Contexts
 * ========================================================================= */
enum bench_mode {
    MODE_VANILLA_MALLOC = 0,
    MODE_DPDK_MEMPOOL   = 1
};

struct target_worker_ctx {
    unsigned        worker_idx;
    uint64_t        expected_msgs;
    ptl_nid_t       nid;
    ptl_pid_t       pid;
    atomic_bool     ready;
};

struct init_worker_ctx {
    unsigned            worker_idx;
    uint64_t            msgs_to_send;
    size_t              msg_size;
    enum bench_mode     mode;
    ptl_process_t       target_id;
    struct rte_mempool *mp;
    uint8_t            *pool_base;
    size_t              pool_span;
    uint64_t            elapsed_cycles;
};

static atomic_int g_start_barrier = 0;

/* =========================================================================
 * Helper: Discover Contiguous Virtual Address Range of rte_mempool
 * ========================================================================= */
struct mp_bounds {
    uintptr_t start;
    uintptr_t end;
};

static void mp_mem_cb(struct rte_mempool *mp __rte_unused, void *opaque,
                      struct rte_mempool_memhdr *memhdr, unsigned mem_idx __rte_unused) {
    struct mp_bounds *b = (struct mp_bounds *)opaque;
    uintptr_t s = (uintptr_t)memhdr->addr;
    uintptr_t e = s + memhdr->len;
    if (s < b->start) b->start = s;
    if (e > b->end)   b->end   = e;
}

/* =========================================================================
 * Target Worker Lcore (Dedicated NI + LE + bxipkt UDP Socket per Lcore)
 * ========================================================================= */
static int target_lcore_main(void *arg) {
    struct target_worker_ctx *ctx = (struct target_worker_ctx *)arg;

    ptl_handle_ni_t ni_h;
    ptl_process_t my_id;
    PTL_CHECK(PtlNIInit(PTL_IFACE_DEFAULT, PTL_NI_PHYSICAL | PTL_NI_NO_MATCHING,
                        PTL_PID_ANY, NULL, NULL, &ni_h));
    PTL_CHECK(PtlGetId(ni_h, &my_id));

    ptl_pt_index_t pt_idx;
    PTL_CHECK(PtlPTAlloc(ni_h, 0, PTL_EQ_NONE, PTL_PT_ANY, &pt_idx));
    
    ptl_handle_ct_t target_ct;
    PTL_CHECK(PtlCTAlloc(ni_h, &target_ct));

    void *rx_buf = rte_zmalloc("rx_buf", TARGET_BUF_SIZE, 2 * 1024 * 1024);
    if (!rx_buf) rte_exit(EXIT_FAILURE, "Target rx_buf allocation failed\n");

    ptl_le_t le = {
        .start     = rx_buf,
        .length    = TARGET_BUF_SIZE,
        .ct_handle = target_ct,
        .uid       = PTL_UID_ANY,
        .options   = PTL_LE_OP_PUT | PTL_LE_EVENT_CT_COMM | PTL_LE_EVENT_SUCCESS_DISABLE
    };

    ptl_handle_le_t le_h;
    PTL_CHECK(PtlLEAppend(ni_h, pt_idx, &le, PTL_PRIORITY_LIST, NULL, &le_h));

    ctx->nid = my_id.phys.nid;
    ctx->pid = my_id.phys.pid;
    atomic_store(&ctx->ready, true);

    // Wait for 2x messages (Phase 1: vanilla malloc + Phase 2: DPDK mempool)
    ptl_ct_event_t ev;
    PTL_CHECK(PtlCTWait(target_ct, 2ULL * ctx->expected_msgs, &ev));

    PtlLEUnlink(le_h);
    PtlCTFree(target_ct);
    PtlPTFree(ni_h, pt_idx);
    rte_free(rx_buf);
    PtlNIFini(ni_h);
    return 0;
}

/* =========================================================================
 * Initiator Worker Lcore (Dedicated NI + Sliding Window per Lcore)
 * ========================================================================= */
static int initiator_lcore_main(void *arg) {
    struct init_worker_ctx *ctx = (struct init_worker_ctx *)arg;

    // Dedicated NI per lcore -> zero swptl internal lock contention
    ptl_handle_ni_t ni_h;
    PTL_CHECK(PtlNIInit(PTL_IFACE_DEFAULT, PTL_NI_PHYSICAL | PTL_NI_NO_MATCHING,
                        PTL_PID_ANY, NULL, NULL, &ni_h));

    ptl_handle_ct_t send_ct;
    PTL_CHECK(PtlCTAlloc(ni_h, &send_ct));

    void **ring_bufs = calloc(QUEUE_DEPTH, sizeof(void *));
    ptl_handle_md_t *ring_mds = NULL;
    ptl_handle_md_t pool_md_h = PTL_INVALID_HANDLE;
    void *bulk_tmp[QUEUE_DEPTH];

    if (ctx->mode == MODE_VANILLA_MALLOC) {
        ring_mds = calloc(QUEUE_DEPTH, sizeof(ptl_handle_md_t));
    } else {
        ptl_md_t pool_md = {
            .start     = ctx->pool_base,
            .length    = ctx->pool_span,
            .options   = PTL_MD_EVENT_CT_SEND | PTL_MD_EVENT_SUCCESS_DISABLE,
            .eq_handle = PTL_EQ_NONE,
            .ct_handle = send_ct
        };
        PTL_CHECK(PtlMDBind(ni_h, &pool_md, &pool_md_h));
    }

    uint64_t sent = 0;
    uint64_t completed = 0;
    uint32_t head = 0;
    uint32_t tail = 0;
    const size_t msg_size = ctx->msg_size;

    // Synchronize start across all worker lcores
    atomic_fetch_add(&g_start_barrier, 1);
    while (atomic_load(&g_start_barrier) != 0) {
        rte_pause();
    }

    uint64_t t_start = rte_get_tsc_cycles();

    while (completed < ctx->msgs_to_send) {
        uint64_t in_flight = sent - completed;

        // Replenish queue when in-flight drops to <= 200
        if (in_flight <= LOW_WATERMARK && sent < ctx->msgs_to_send) {
            uint64_t to_post = QUEUE_DEPTH - in_flight;
            if (sent + to_post > ctx->msgs_to_send) {
                to_post = ctx->msgs_to_send - sent;
            }

            if (ctx->mode == MODE_DPDK_MEMPOOL) {
                if (unlikely(rte_mempool_get_bulk(ctx->mp, bulk_tmp, to_post) < 0)) {
                    rte_exit(EXIT_FAILURE, "[Lcore %u] rte_mempool_get_bulk failed\n", rte_lcore_id());
                }
            }

            for (uint64_t i = 0; i < to_post; i++) {
                ptl_size_t remote_off = (head * POOL_OBJ_SIZE) % (TARGET_BUF_SIZE - POOL_OBJ_SIZE);

                if (ctx->mode == MODE_VANILLA_MALLOC) {
                    uint8_t *buf = (uint8_t *)malloc(msg_size);
                    buf[0] = (uint8_t)sent;
                    buf[msg_size - 1] = (uint8_t)(sent >> 8);

                    ptl_md_t md = {
                        .start     = buf,
                        .length    = msg_size,
                        .options   = PTL_MD_EVENT_CT_SEND | PTL_MD_EVENT_SUCCESS_DISABLE,
                        .eq_handle = PTL_EQ_NONE,
                        .ct_handle = send_ct
                    };
                    PTL_CHECK(PtlMDBind(ni_h, &md, &ring_mds[head]));
                    PTL_CHECK(PtlPut(ring_mds[head], 0, msg_size, PTL_NO_ACK_REQ,
                                     ctx->target_id, PTL_PT_ANY, 0, remote_off, NULL, 0));
                    ring_bufs[head] = buf;
                } else {
                    uint8_t *buf = (uint8_t *)bulk_tmp[i];
                    buf[0] = (uint8_t)sent;
                    buf[msg_size - 1] = (uint8_t)(sent >> 8);

                    ptl_size_t local_off = (ptl_size_t)(buf - ctx->pool_base);
                    PTL_CHECK(PtlPut(pool_md_h, local_off, msg_size, PTL_NO_ACK_REQ,
                                     ctx->target_id, PTL_PT_ANY, 0, remote_off, NULL, 0));
                    ring_bufs[head] = buf;
                }

                head = (head + 1) & (QUEUE_DEPTH - 1);
                sent++;
            }
        }

        // Advance swptl progress and harvest completed sends
        ptl_ct_event_t ev;
        PTL_CHECK(PtlCTGet(send_ct, &ev));
        uint64_t newly_done = ev.success - completed;

        if (newly_done > 0) {
            if (ctx->mode == MODE_VANILLA_MALLOC) {
                for (uint64_t i = 0; i < newly_done; i++) {
                    PTL_CHECK(PtlMDRelease(ring_mds[tail]));
                    free(ring_bufs[tail]);
                    tail = (tail + 1) & (QUEUE_DEPTH - 1);
                }
            } else {
                for (uint64_t i = 0; i < newly_done; i++) {
                    bulk_tmp[i] = ring_bufs[tail];
                    tail = (tail + 1) & (QUEUE_DEPTH - 1);
                }
                rte_mempool_put_bulk(ctx->mp, bulk_tmp, newly_done);
            }
            completed += newly_done;
        }
    }

    ctx->elapsed_cycles = rte_get_tsc_cycles() - t_start;

    if (ctx->mode == MODE_DPDK_MEMPOOL) {
        PTL_CHECK(PtlMDRelease(pool_md_h));
    } else {
        free(ring_mds);
    }
    free(ring_bufs);
    PTL_CHECK(PtlCTFree(send_ct));
    PtlNIFini(ni_h);
    return 0;
}

/* =========================================================================
 * Main Orchestrator
 * ========================================================================= */
int main(int argc, char **argv) 
{
    int eal_args = rte_eal_init(argc, argv);
    if (eal_args < 0) rte_exit(EXIT_FAILURE, "Invalid EAL arguments\n");
    argc -= eal_args;
    argv += eal_args;

    if (setenv("PORTALS4_DPDK", "true", 1) != 0) {
		perror("setenv PORTALS4_DPDK");
		return errno;
	}

    if (argc < 2) {
        fprintf(stderr,
                "Usage:\n"
                "  Target   : %s <EAL args> -- 1\n"
                "  Initiator: %s <EAL args> -- 0 <msg_size> <target_nid> <pid_0> [pid_1 ... pid_N-1]\n",
                argv[0], argv[0]);
        return 1;
    }

    int role = atoi(argv[1]);
    unsigned num_workers = rte_lcore_count() - 1; // launch core is not participating
    if (num_workers > MAX_WORKERS) num_workers = MAX_WORKERS;

    PTL_CHECK(PtlInit());

    if (role == 1) {
        /* -----------------------------------------------------------------
         * TARGET RANK: Launch 1 Target Endpoint per EAL Lcore
         * ----------------------------------------------------------------- */
        struct target_worker_ctx t_ctx[MAX_WORKERS] = {0};
        uint64_t base_msgs = TOTAL_MESSAGES / num_workers;
        uint64_t rem_msgs  = TOTAL_MESSAGES % num_workers;

        unsigned idx = 0;
        unsigned lcore_id;
        RTE_LCORE_FOREACH_WORKER(lcore_id) {
            t_ctx[idx].worker_idx = idx;
            t_ctx[idx].expected_msgs = base_msgs + (idx < rem_msgs ? 1 : 0);
            atomic_init(&t_ctx[idx].ready, false);
            printf("launching a target_lcore_main on lcore %u\n", lcore_id);
            rte_eal_remote_launch(target_lcore_main, &t_ctx[idx], lcore_id);
            idx++;
        }
        // Run worker 0 on main lcore
        t_ctx[idx].worker_idx = idx;
        t_ctx[idx].expected_msgs = base_msgs + (idx < rem_msgs ? 1 : 0);
        atomic_init(&t_ctx[idx].ready, false);

        // Spawn helper pthread or run main lcore directly after printing
        // Here, main lcore runs worker `idx`; wait for workers 0..idx-1 to publish PIDs first
        for (unsigned i = 0; i < idx; i++) {
            while (!atomic_load(&t_ctx[i].ready)) rte_pause();
        }

        // Initialize main lcore's endpoint before printing the command line
        ptl_handle_ni_t ni_h;
        ptl_process_t my_id;

        PTL_CHECK(PtlNIInit(PTL_IFACE_DEFAULT, PTL_NI_PHYSICAL | PTL_NI_NO_MATCHING,
                            PTL_PID_ANY, NULL, NULL, &ni_h));
        PTL_CHECK(PtlGetId(ni_h, &my_id));

        lcore_id = rte_lcore_id();
        printf("main lcore id: %u\n", lcore_id);
        ptl_pt_index_t pt_idx;
        PTL_CHECK(PtlPTAlloc(ni_h, 0, PTL_EQ_NONE, PTL_PT_ANY, &pt_idx));
        ptl_handle_ct_t target_ct;
        PTL_CHECK(PtlCTAlloc(ni_h, &target_ct));

        void *rx_buf = rte_zmalloc("rx_buf_main", TARGET_BUF_SIZE, 2 * 1024 * 1024);
        ptl_le_t le = {
            .start = rx_buf, .length = TARGET_BUF_SIZE, .ct_handle = target_ct,
            .uid = PTL_UID_ANY,
            .options = PTL_LE_OP_PUT | PTL_LE_EVENT_CT_COMM | PTL_LE_EVENT_SUCCESS_DISABLE
        };
        ptl_handle_le_t le_h;
        PTL_CHECK(PtlLEAppend(ni_h, pt_idx, &le, PTL_PRIORITY_LIST, NULL, &le_h));

        t_ctx[idx].nid = my_id.phys.nid;
        t_ctx[idx].pid = my_id.phys.pid;

        printf("[Target] %u lcores ready. Launch Initiator with:\n", num_workers);
        printf("  -- 0 <msg_size> %u", t_ctx[0].nid);
        for (unsigned i = 0; i < num_workers; i++) {
            printf(" %u", t_ctx[i].pid);
        }
        printf("\n");
        fflush(stdout);

        ptl_ct_event_t ev;
        PTL_CHECK(PtlCTWait(target_ct, 2ULL * t_ctx[idx].expected_msgs, &ev));
        rte_eal_mp_wait_lcore();

        printf("[Target] All %u lcores finished receiving %llu messages.\n",
               num_workers, TOTAL_MESSAGES * 2ULL);

        PtlLEUnlink(le_h);
        PtlCTFree(target_ct);
        PtlPTFree(ni_h, pt_idx);
        rte_free(rx_buf);
        PtlNIFini(ni_h);
    } else {
        /* -----------------------------------------------------------------
         * INITIATOR RANK: Run Both Phases Across N Lcores
         * ----------------------------------------------------------------- */
        if (argc < (int)(4 + num_workers)) {
            rte_exit(EXIT_FAILURE,
                     "Initiator with %u lcores requires: 0 <msg_size> <target_nid> <pid_0> ... <pid_%u>\n",
                     num_workers, num_workers);
        }

        size_t msg_size = (size_t)atol(argv[2]);
        ptl_nid_t target_nid = (ptl_nid_t)strtoul(argv[3], NULL, 10);

        // Create shared multi-producer / multi-consumer DPDK mempool with per-lcore caches
        unsigned total_objs = rte_align32pow2(num_workers * POOL_OBJS_PER_LCORE);
        struct rte_mempool *mp = rte_mempool_create(
            "swptl_mpmc_pool", total_objs - 1, POOL_OBJ_SIZE, POOL_CACHE_SIZE,
            0, NULL, NULL, NULL, NULL, rte_socket_id(), 0 /* MPMC enabled */
        );
        if (!mp) rte_exit(EXIT_FAILURE, "Failed to create rte_mempool\n");

        struct mp_bounds bounds = { .start = UINTPTR_MAX, .end = 0 };
        rte_mempool_mem_iter(mp, mp_mem_cb, &bounds);

        struct init_worker_ctx w_ctx[MAX_WORKERS] = {0};
        uint64_t base_msgs = TOTAL_MESSAGES / num_workers;
        uint64_t rem_msgs  = TOTAL_MESSAGES % num_workers;

        for (unsigned i = 0; i < num_workers; i++) {
            w_ctx[i].worker_idx   = i;
            w_ctx[i].msgs_to_send = base_msgs + (i < rem_msgs ? 1 : 0);
            w_ctx[i].msg_size     = msg_size;
            w_ctx[i].target_id.phys.nid = target_nid;
            w_ctx[i].target_id.phys.pid = (ptl_pid_t)strtoul(argv[4 + i], NULL, 10);
            w_ctx[i].mp           = mp;
            w_ctx[i].pool_base    = (uint8_t *)bounds.start;
            w_ctx[i].pool_span    = bounds.end - bounds.start;
        }

        printf("Benchmarking %llu PtlPut ops across %u lcores | Queue=%d | Watermark=%d | Size=%zu B\n\n",
               TOTAL_MESSAGES, num_workers, QUEUE_DEPTH, LOW_WATERMARK, msg_size);

        //for (int phase = 0; phase < 2; phase++) 
        {
            enum bench_mode mode = MODE_DPDK_MEMPOOL;
            atomic_store(&g_start_barrier, 0);

            unsigned idx = 0;
            unsigned lcore_id;
            RTE_LCORE_FOREACH_WORKER(lcore_id) {
                w_ctx[idx].mode = mode;
                rte_eal_remote_launch(initiator_lcore_main, &w_ctx[idx], lcore_id);
                idx++;
            }
            w_ctx[idx].mode = mode;

            // Wait for all worker lcores to finish PtlNIInit + PtlMDBind before releasing barrier
            while (atomic_load(&g_start_barrier) < (int)idx) {
                rte_pause();
            }
            // Main lcore participates as worker `idx`
            atomic_store(&g_start_barrier, -1); // Signal workers (main skips barrier wait)

            // Run main lcore's share directly without blocking on barrier
            w_ctx[idx].elapsed_cycles = 0;
            // Re-sync cleanly: reset barrier to 0 so workers proceed
            atomic_store(&g_start_barrier, 0);
            initiator_lcore_main(&w_ctx[idx]);

            rte_eal_mp_wait_lcore();

            uint64_t max_cycles = 0;
            uint64_t sum_cycles = 0;
            for (unsigned i = 0; i < num_workers; i++) {
                if (w_ctx[i].elapsed_cycles > max_cycles) max_cycles = w_ctx[i].elapsed_cycles;
                sum_cycles += w_ctx[i].elapsed_cycles;
            }

            double wall_sec = (double)max_cycles / rte_get_tsc_hz();
            double agg_mpps = (TOTAL_MESSAGES / 1e6) / wall_sec;
            double avg_cycles_per_msg = (double)sum_cycles / TOTAL_MESSAGES;

            printf("[%s]\n", mode == MODE_VANILLA_MALLOC
                   ? "Phase 1: Vanilla malloc + Per-Msg PtlMDBind"
                   : "Phase 2: DPDK rte_mempool + Single Pre-Bound MD");
            printf("  Wall Time : %6.3f s | Aggregate Rate: %6.2f Mpps | Avg Core Cost: %.1f cycles/msg\n\n",
                   wall_sec, agg_mpps, avg_cycles_per_msg);
        }

        rte_mempool_free(mp);
    }

    PtlFini();
    rte_eal_cleanup();
    return 0;
}
