/*
 * Copyright 2010-2026, Tarantool AUTHORS, please see AUTHORS file.
 *
 * Redistribution and use in source and binary forms, with or
 * without modification, are permitted provided that the following
 * conditions are met:
 *
 * 1. Redistributions of source code must retain the above
 *    copyright notice, this list of conditions and the
 *    following disclaimer.
 *
 * 2. Redistributions in binary form must reproduce the above
 *    copyright notice, this list of conditions and the following
 *    disclaimer in the documentation and/or other materials
 *    provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY <COPYRIGHT HOLDER> ``AS IS'' AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED
 * TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
 * A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL
 * <COPYRIGHT HOLDER> OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT,
 * INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR
 * BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF
 * LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF
 * THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 * SUCH DAMAGE.
 */
#include "box_trigger.h"

#include "trigger.h"
#include "space.h"
#include "txn.h"

/* {{{ Generic trigger primitives */

void
box_trigger_create(struct trigger *trigger, trigger_f run,
		   void *data, trigger_f0 destroy)
{
	trigger_create(trigger, run, data, destroy);
}

void
box_trigger_add(struct rlist *list, struct trigger *trigger)
{
	trigger_add(list, trigger);
}

void
box_trigger_clear(struct trigger *trigger)
{
	trigger_clear(trigger);
}

/** A trigger that calls functions of a module with its data. */
struct box_trigger {
	/** Must be first: box_trigger_add() and box_trigger_clear() take it. */
	struct trigger base;
	/** Called with base.data as the data. */
	box_trigger_run_f run;
	/** Called with base.data. Can be NULL. */
	box_trigger_destroy_f destroy;
};

static int
box_trigger_run_adapter(struct trigger *trigger, void *event)
{
	struct box_trigger *t = (struct box_trigger *)trigger;
	return t->run(trigger->data, event);
}

/**
 * Called when the list of the trigger is destroyed, or from
 * box_trigger_delete(). Calls destroy and frees the trigger.
 */
static void
box_trigger_destroy_adapter(struct trigger *trigger)
{
	struct box_trigger *t = (struct box_trigger *)trigger;
	if (t->destroy != NULL)
		t->destroy(trigger->data);
	free(t);
}

box_trigger_t *
box_trigger_new(box_trigger_run_f run, box_trigger_destroy_f destroy,
		void *data)
{
	struct box_trigger *t = xmalloc(sizeof(*t));
	trigger_create(&t->base, box_trigger_run_adapter, data,
		       box_trigger_destroy_adapter);
	t->run = run;
	t->destroy = destroy;
	return t;
}

void
box_trigger_delete(box_trigger_t *t)
{
	trigger_clear(&t->base);
	box_trigger_destroy_adapter(&t->base);
}

/* }}} Generic trigger primitives */

/* {{{ Space trigger lists */

struct rlist *
box_space_on_replace(struct space *space)
{
	return &space->on_replace;
}

struct rlist *
box_space_before_replace(struct space *space)
{
	return &space->before_replace;
}

/* }}} Space trigger lists */

/* {{{ Transaction trigger lists */

struct rlist *
box_txn_on_commit(struct txn *txn)
{
	txn_init_triggers(txn);
	return &txn->on_commit;
}

struct rlist *
box_txn_on_rollback(struct txn *txn)
{
	txn_init_triggers(txn);
	return &txn->on_rollback;
}

struct rlist *
box_txn_on_wal_write(struct txn *txn)
{
	txn_init_triggers(txn);
	return &txn->on_wal_write;
}

struct txn *
box_check_txn(void)
{
	struct txn *txn = in_txn();
	if (txn == NULL) {
		diag_set(ClientError, ER_NO_TRANSACTION);
		return NULL;
	}
	/*
	 * An abort by a conflict, a yield or a timeout: report its
	 * reason. A plain rollback sets no flag and is reported below.
	 */
	if (txn_flags_to_error_code(txn) != ER_UNKNOWN &&
	    txn_check_can_continue(txn) != 0)
		return NULL;
	if (txn->status != TXN_INPROGRESS && txn->status != TXN_IN_READ_VIEW) {
		diag_set(ClientError, ER_ILLEGAL_PARAMS,
			 "transaction is being committed or has ended");
		return NULL;
	}
	return txn;
}

/* }}} Transaction trigger lists */

/* {{{ Replace event accessors */

struct txn_stmt *
box_txn_current_stmt(struct txn *txn)
{
	return txn_current_stmt(txn);
}

struct tuple *
box_txn_stmt_old_tuple(struct txn_stmt *stmt)
{
	return stmt->old_tuple;
}

struct tuple *
box_txn_stmt_new_tuple(struct txn_stmt *stmt)
{
	return stmt->new_tuple;
}

uint32_t
box_txn_stmt_type(struct txn_stmt *stmt)
{
	return stmt->type;
}

/* }}} Replace event accessors */

/* {{{ Statement iteration */

struct txn_stmt *
box_txn_stmt_next(struct txn_stmt *stmt)
{
	struct stailq_entry *next = stailq_next(&stmt->next);
	return next == NULL ? NULL :
	       stailq_entry(next, struct txn_stmt, next);
}

uint32_t
box_txn_stmt_space_id(struct txn_stmt *stmt)
{
	return stmt->space_id;
}

/* }}} Statement iteration */
