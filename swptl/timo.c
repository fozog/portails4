/*
 * Copyright (c) 2003-2010 Alexandre Ratchov <alex@caoua.org>
 *
 * Permission to use, copy, modify, and distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */

/*
 * trivial timeouts implementation.
 *
 * A timeout is used to schedule the call of a routine (the callback)
 * there is a global list of timeouts that is processed inside the
 * event loop ie mux_run(). Timeouts work as follows:
 *
 *	first the timo structure must be initialized with timo_set()
 *
 *	then the timeout is scheduled (only once) with timo_add()
 *
 *	if the timeout expires, the call-back is called; then it can
 *	be scheduled again if needed. It's OK to reschedule it again
 *	from the callback
 *
 *	the timeout can be aborted with timo_del(), it is OK to try to
 *	abort a timout that has expired
 *
 */
#include <string.h>
#include <time.h>
#include "utils.h"
#include "timo.h"
#include "ptl_log.h"

/*
 * Retrieve the current time in microseconds.
 */
unsigned long long timo_gettime(void)
{
	unsigned long long date;
	struct timespec ts;

	if (clock_gettime(CLOCK_MONOTONIC, &ts) < 0)
		ptl_panic("timo_gettime: clock_gettime failed\n");

	date = ts.tv_sec * 1000000L + ts.tv_nsec / 1000;

	return date;
}

/*
 * initialise a timeout structure, arguments are callback and argument
 * that will be passed to the callback
 */
void timo_set(struct timo_ctx *ctx, struct timo *o, void (*cb)(void *), void *arg)
{
	o->cb = cb;
	o->arg = arg;
	o->set = 0;
	o->ctx = ctx;
}

/*
 * schedule the callback in 'delta' 24-th of microseconds. The timeout
 * must not be already scheduled
 */
void timo_add(struct timo *o, unsigned delta)
{
	struct timo **i;
	unsigned long long expire;
	struct timo_ctx *ctx = o->ctx;

	ctx_queuelock_lock(ctx);

#ifdef TIMO_DEBUG
	if (o->set)
		ptl_panic("timo_add: already set\n");

	if (delta == 0)
		ptl_panic("timo_add: zero timeout is evil\n");
#endif
	expire = timo_gettime() + delta;
	for (i = &ctx->queue; *i != NULL; i = &(*i)->next) {
		if ((*i)->expire > expire)
			break;
	}
	o->set = 1;
	o->expire = expire;
	o->next = *i;
	*i = o;

	ctx_queuelock_unlock(ctx);
}

/*
 * abort a scheduled timeout
 */
void timo_del(struct timo *o)
{
	struct timo **i;
	struct timo_ctx *ctx = o->ctx;

	ctx_queuelock_lock(ctx);

	for (i = &ctx->queue; *i != NULL; i = &(*i)->next) {
		if (*i == o) {
			*i = o->next;
			o->set = 0;
			ctx_queuelock_unlock(ctx);
			return;
		}
	}

	ctx_queuelock_unlock(ctx);

	if (ctx->debug)
		ptl_log("timo_del: not found\n");
}

/*
 * routine to be called by the timer when 'delta' 24-th of microsecond
 * elapsed. This routine updates time referece used by timeouts and
 * calls expired timeouts
 */
void timo_update(struct timo_ctx *ctx)
{
	struct timo *to;
	unsigned long long now;

	now = timo_gettime();

	ctx_queuelock_lock(ctx);

	/*
	 * remove from the queue and run expired timeouts
	 */
	while (ctx->queue != NULL) {
		if (now < ctx->queue->expire)
			break;
		to = ctx->queue;
		ctx->queue = to->next;
		to->set = 0;
		ctx_queuelock_unlock(ctx);
		to->cb(to->arg);
		ctx_queuelock_lock(ctx);
	}

	ctx_queuelock_unlock(ctx);
}

/*
 * initialize timeout queue
 */
int ctx_queuelock_init(struct timo_ctx *ctx)
{
	return pthread_mutex_init(&ctx->queue_mutex, NULL);
}

void ctx_queuelock_destroy(struct timo_ctx *ctx)
{
	int err = pthread_mutex_destroy(&ctx->queue_mutex);

	if (err)
		ptl_panic("%s: pthread_mutex_destroy: %s\n", __func__, strerror(err));
}

void ctx_queuelock_lock(struct timo_ctx *ctx)
{
	ptl_mutex_lock(&ctx->queue_mutex, __func__);
}

void ctx_queuelock_unlock(struct timo_ctx *ctx)
{
	ptl_mutex_unlock(&ctx->queue_mutex, __func__);
}

int timo_init(struct timo_ctx *ctx)
{
	ctx->queue = NULL;
	ctx->debug = 0;
	return ctx_queuelock_init(ctx);
}

/*
 * destroy timeout queue
 */
void timo_done(struct timo_ctx *ctx)
{
	if (ctx->queue != NULL)
		ptl_panic("timo_done: timo_queue not empty!\n");

	ctx->queue = (struct timo *)0xdeadbeef;
	ctx_queuelock_destroy(ctx);
}
