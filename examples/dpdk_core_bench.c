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


#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <stdbool.h>
#include <stdatomic.h>
#include <pthread.h>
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
#define QUEUE_DEPTH      1
#define LOW_WATERMARK    1
#define MAX_WORKERS      32

#define POOL_OBJS_PER_LCORE 8192               // Generous headroom per lcore
#define POOL_OBJ_SIZE       2048               // Max payload per buffer
#define POOL_CACHE_SIZE     512                // Lockless per-lcore cache size

#define TARGET_BUF_SIZE  (16ULL * 1024 * 1024) // 16 MB per target lcore
#define STATS_INTERVAL_SECONDS 5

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

struct worker_stats {
    atomic_uint_fast64_t completed;
    atomic_bool done;
};

struct target_worker_ctx {
    unsigned        worker_idx;
    uint64_t        expected_msgs;
    ptl_nid_t       nid;
    ptl_pid_t       pid;
    ptl_pt_index_t  pt_index;
    atomic_bool     ready;
    struct worker_stats *stats;
};

struct init_worker_ctx {
    unsigned            worker_idx;
    uint64_t            msgs_to_send;
    size_t              msg_size;
    enum bench_mode     mode;
    ptl_process_t       target_id;
    ptl_pt_index_t      pt_index;
    struct rte_mempool *mp;
    uint8_t            *pool_base;
    size_t              pool_span;
    uint64_t            elapsed_cycles;
    struct worker_stats *stats;
};

static atomic_uint g_workers_ready = 0;
static atomic_bool g_start = false;
static pthread_mutex_t g_ni_mutex = PTHREAD_MUTEX_INITIALIZER;

static void init_worker_ni(ptl_handle_ni_t *ni_h) {
    pthread_mutex_lock(&g_ni_mutex);
    PTL_CHECK(PtlNIInit(PTL_IFACE_DEFAULT, PTL_NI_PHYSICAL | PTL_NI_NO_MATCHING,
                        PTL_PID_ANY, NULL, NULL, ni_h));
    pthread_mutex_unlock(&g_ni_mutex);
}

static void fini_worker_ni(ptl_handle_ni_t ni_h) {
    pthread_mutex_lock(&g_ni_mutex);
    PTL_CHECK(PtlNIFini(ni_h));
    pthread_mutex_unlock(&g_ni_mutex);
}

static bool parse_target(const char *arg, struct init_worker_ctx *ctx) {
    char *end;
    unsigned long pid, pt_index;

    if (*arg < '0' || *arg > '9')
        return false;
    errno = 0;
    pid = strtoul(arg, &end, 10);
    if (errno == ERANGE || pid > PTL_PID_MAX || *end != '/' ||
        end[1] < '0' || end[1] > '9')
        return false;
    errno = 0;
    pt_index = strtoul(end + 1, &end, 10);
    if (errno == ERANGE || *end != '\0' || pt_index >= (ptl_pt_index_t)PTL_PT_ANY)
        return false;

    ctx->target_id.phys.pid = (ptl_pid_t)pid;
    ctx->pt_index = (ptl_pt_index_t)pt_index;
    return true;
}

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
 * Target Worker Lcore
 * ========================================================================= */
static int target_lcore_main(void *arg) {
    struct target_worker_ctx *ctx = (struct target_worker_ctx *)arg;

    ptl_handle_ni_t ni_h;
    ptl_process_t my_id;
    init_worker_ni(&ni_h);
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
    ctx->pt_index = pt_idx;
    atomic_store(&ctx->ready, true);

    uint64_t received = 0;
    while (received < ctx->expected_msgs) {
        ptl_ct_event_t ev;
        PTL_CHECK(PtlCTGet(target_ct, &ev));
        if (ev.failure)
            rte_exit(EXIT_FAILURE, "[Lcore %u] Target receive failed (%lu failures)\n",
                     rte_lcore_id(), (unsigned long)ev.failure);
        if (received != ev.success) {
            received = ev.success;
            atomic_store_explicit(&ctx->stats->completed, received, memory_order_relaxed);
        }
    }

    PTL_CHECK(PtlLEUnlink(le_h));
    PTL_CHECK(PtlCTFree(target_ct));
    PTL_CHECK(PtlPTFree(ni_h, pt_idx));
    rte_free(rx_buf);
    fini_worker_ni(ni_h);
    atomic_store_explicit(&ctx->stats->done, true, memory_order_release);
    return 0;
}

/* =========================================================================
 * Initiator Worker Lcore (Sliding Window per Lcore)
 * ========================================================================= */
static int initiator_lcore_main(void *arg) {
    struct init_worker_ctx *ctx = (struct init_worker_ctx *)arg;

    ptl_handle_ni_t ni_h;
    init_worker_ni(&ni_h);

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
    atomic_fetch_add(&g_workers_ready, 1);
    while (!atomic_load(&g_start)) {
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

            if (ctx->mode == MODE_DPDK_MEMPOOL && to_post > 0) {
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
                                     ctx->target_id, ctx->pt_index, 0, remote_off, NULL, 0));
                    ring_bufs[head] = buf;
                } else {
                    uint8_t *buf = (uint8_t *)bulk_tmp[i];
                    buf[0] = (uint8_t)sent;
                    buf[msg_size - 1] = (uint8_t)(sent >> 8);

                    ptl_size_t local_off = (ptl_size_t)(buf - ctx->pool_base);
                    PTL_CHECK(PtlPut(pool_md_h, local_off, msg_size, PTL_NO_ACK_REQ,
                                     ctx->target_id, ctx->pt_index, 0, remote_off, NULL, 0));
                    ring_bufs[head] = buf;
                }

                head = (head + 1) & (QUEUE_DEPTH - 1);
                sent++;
            }
        }

        // Advance swptl progress and harvest completed sends
        ptl_ct_event_t ev;
        PTL_CHECK(PtlCTGet(send_ct, &ev));
        if (ev.failure)
            rte_exit(EXIT_FAILURE, "[Lcore %u] Initiator send failed (%lu failures)\n",
                     rte_lcore_id(), (unsigned long)ev.failure);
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
            atomic_store_explicit(&ctx->stats->completed, completed, memory_order_relaxed);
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
    fini_worker_ni(ni_h);
    atomic_store_explicit(&ctx->stats->done, true, memory_order_release);
    return 0;
}

static void monitor_workers(const char *role, struct worker_stats *stats, unsigned num_workers,
                            struct target_worker_ctx *targets) {
    uint64_t previous_time = rte_get_timer_cycles();
    uint64_t previous_completed = 0;
    const uint64_t timer_hz = rte_get_timer_hz();
    bool started = false;

    for (;;) {
        uint64_t completed = 0;
        unsigned done = 0;
        uint64_t now;

        if (!started) {
            bool ready = true;
            if (targets) {
                for (unsigned i = 0; i < num_workers; i++)
                    ready = ready && atomic_load(&targets[i].ready);
                if (ready) {
                    printf("[Target] %u workers ready. Launch Initiator with:\n", num_workers);
                    printf("  -- 0 <msg_size> %u", targets[0].nid);
                    for (unsigned i = 0; i < num_workers; i++)
                        printf(" %u/%u", targets[i].pid, targets[i].pt_index);
                    printf("\n");
                    fflush(stdout);
                }
            } else {
                ready = atomic_load(&g_workers_ready) == num_workers;
                if (ready)
                    atomic_store(&g_start, true);
            }
            started = ready;
        }

        for (unsigned i = 0; i < num_workers; i++) {
            done += atomic_load_explicit(&stats[i].done, memory_order_acquire);
            completed += atomic_load_explicit(&stats[i].completed, memory_order_relaxed);
        }
        now = rte_get_timer_cycles();
        if (now - previous_time >= STATS_INTERVAL_SECONDS * timer_hz) {
            double elapsed = (double)(now - previous_time) / timer_hz;
            double mpps = (double)(completed - previous_completed) / elapsed / 1e6;
            printf("[%s] Completed: %llu | Rate: %.3f Mmsg/s | Workers finished: %u/%u\n",
                   role, (unsigned long long)completed, mpps, done, num_workers);
            fflush(stdout);
            previous_time = now;
            previous_completed = completed;
        }
        if (done == num_workers)
            break;
        rte_delay_us_sleep(10000);
    }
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
                "  Initiator: %s <EAL args> -- 0 <msg_size> <target_nid> <pid_0>/<pt_index_0> ...\n",
                argv[0], argv[0]);
        return 1;
    }

    int role = atoi(argv[1]);
    unsigned num_workers = rte_lcore_count() - 1; // launch core is not participating
    if (num_workers == 0 || num_workers > MAX_WORKERS)
        rte_exit(EXIT_FAILURE, "Select a main lcore and between 1 and %u worker lcores\n",
                 MAX_WORKERS);

    PTL_CHECK(PtlInit());

    struct worker_stats stats[MAX_WORKERS];
    for (unsigned i = 0; i < num_workers; i++) {
        atomic_init(&stats[i].completed, 0);
        atomic_init(&stats[i].done, false);
    }

    if (role == 1) {
        /* -----------------------------------------------------------------
         * TARGET RANK: Launch one target worker per worker lcore
         * ----------------------------------------------------------------- */
        struct target_worker_ctx t_ctx[MAX_WORKERS] = {0};
        uint64_t base_msgs = TOTAL_MESSAGES / num_workers;
        uint64_t rem_msgs  = TOTAL_MESSAGES % num_workers;

        unsigned idx = 0;
        unsigned lcore_id;
        RTE_LCORE_FOREACH_WORKER(lcore_id) {
            t_ctx[idx].worker_idx = idx;
            t_ctx[idx].expected_msgs = base_msgs + (idx < rem_msgs ? 1 : 0);
            t_ctx[idx].stats = &stats[idx];
            atomic_init(&t_ctx[idx].ready, false);
            printf("launching a target_lcore_main on lcore %u\n", lcore_id);
            if (rte_eal_remote_launch(target_lcore_main, &t_ctx[idx], lcore_id) != 0)
                rte_exit(EXIT_FAILURE, "Failed to launch target worker on lcore %u\n", lcore_id);
            idx++;
        }
        monitor_workers("Target", stats, num_workers, t_ctx);
        rte_eal_mp_wait_lcore();

        uint64_t received = 0;
        for (unsigned i = 0; i < num_workers; i++)
            received += atomic_load_explicit(&stats[i].completed, memory_order_relaxed);
        printf("[Target] All %u lcores finished receiving %llu messages.\n",
               num_workers, (unsigned long long)received);
    } else {
        /* -----------------------------------------------------------------
         * INITIATOR RANK: Launch one initiator worker per worker lcore
         * ----------------------------------------------------------------- */
        if (argc < (int)(4 + num_workers)) {
            rte_exit(EXIT_FAILURE,
                     "Initiator with %u lcores requires: 0 <msg_size> <target_nid> <pid_0>/<pt_index_0> ... <pid_%u>/<pt_index_%u>\n",
                     num_workers, num_workers - 1, num_workers - 1);
        }

        size_t msg_size = (size_t)atol(argv[2]);
        ptl_nid_t target_nid = (ptl_nid_t)strtoul(argv[3], NULL, 10);

        struct init_worker_ctx w_ctx[MAX_WORKERS] = {0};
        uint64_t base_msgs = TOTAL_MESSAGES / num_workers;
        uint64_t rem_msgs  = TOTAL_MESSAGES % num_workers;

        for (unsigned i = 0; i < num_workers; i++) {
            w_ctx[i].worker_idx = i;
            w_ctx[i].msgs_to_send = base_msgs + (i < rem_msgs ? 1 : 0);
            w_ctx[i].msg_size = msg_size;
            w_ctx[i].target_id.phys.nid = target_nid;
            w_ctx[i].stats = &stats[i];
            if (!parse_target(argv[4 + i], &w_ctx[i]))
                rte_exit(EXIT_FAILURE, "Invalid target '%s': expected <pid>/<pt_index>\n",
                         argv[4 + i]);
        }

        // Create shared multi-producer / multi-consumer DPDK mempool with per-lcore caches
        unsigned total_objs = rte_align32pow2(num_workers * POOL_OBJS_PER_LCORE);
        struct rte_mempool *mp = rte_mempool_create(
            "swptl_mpmc_pool", total_objs - 1, POOL_OBJ_SIZE, POOL_CACHE_SIZE,
            0, NULL, NULL, NULL, NULL, rte_socket_id(), 0 /* MPMC enabled */
        );
        if (!mp) rte_exit(EXIT_FAILURE, "Failed to create rte_mempool\n");

        struct mp_bounds bounds = { .start = UINTPTR_MAX, .end = 0 };
        rte_mempool_mem_iter(mp, mp_mem_cb, &bounds);

        for (unsigned i = 0; i < num_workers; i++) {
            w_ctx[i].mp           = mp;
            w_ctx[i].pool_base    = (uint8_t *)bounds.start;
            w_ctx[i].pool_span    = bounds.end - bounds.start;
        }

        printf("Benchmarking %llu PtlPut ops across %u lcores | Queue=%d | Watermark=%d | Size=%zu B\n\n",
               TOTAL_MESSAGES, num_workers, QUEUE_DEPTH, LOW_WATERMARK, msg_size);

        unsigned idx = 0;
        unsigned lcore_id;
        RTE_LCORE_FOREACH_WORKER(lcore_id) {
            w_ctx[idx].mode = MODE_DPDK_MEMPOOL;
            if (rte_eal_remote_launch(initiator_lcore_main, &w_ctx[idx], lcore_id) != 0)
                rte_exit(EXIT_FAILURE, "Failed to launch initiator worker on lcore %u\n", lcore_id);
            idx++;
        }
        monitor_workers("Initiator", stats, num_workers, NULL);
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

        printf("[DPDK rte_mempool + Single Pre-Bound MD]\n");
        printf("  Wall Time : %6.3f s | Aggregate Rate: %6.2f Mpps | Avg Core Cost: %.1f cycles/msg\n\n",
               wall_sec, agg_mpps, avg_cycles_per_msg);

        rte_mempool_free(mp);
    }

    PtlFini();
    rte_eal_cleanup();
    return 0;
}
