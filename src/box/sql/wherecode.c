/*
 * Copyright 2010-2017, Tarantool AUTHORS, please see AUTHORS file.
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

/*
 * This module contains C code that generates VDBE code used to process
 * the WHERE clause of SQL statements.
 *
 * This file was split off from where.c on 2015-06-06 in order to reduce the
 * size of where.c and make it easier to edit.  This file contains the routines
 * that actually generate the bulk of the WHERE loop code.  The original where.c
 * file retains the code that does query planning and analysis.
 */
#include "box/schema.h"
#include "sqlInt.h"
#include "whereInt.h"

void
sql_table_func_emit_arg_cast(struct Parse *parse, struct SrcItem *item, int reg)
{
	assert(item->fg.isTabFunc);
	const struct sql_table_func_def *func =
		sql_table_func_find(item->zName, strlen(item->zName), false);
	assert(func != NULL);
	const enum field_type *types =
		sql_table_func_param_types(func, item->u1.pFuncArg);
	if (types == NULL)
		return;
	sqlVdbeAddOp4(parse->pVdbe, OP_ApplyType, reg, item->u1.pFuncArg->nExpr,
		      0, (char *)types, P4_STATIC);
}

void
sql_table_func_emit_open(Parse *pParse, struct SrcItem *pTabItem, int iCur)
{
	assert(pTabItem->fg.isTabFunc);
	Vdbe *v = pParse->pVdbe;
	struct ExprList *args = pTabItem->u1.pFuncArg;
	int argc = args != NULL ? args->nExpr : 0;
	if (argc > 0 && !pTabItem->fg.isCorrelated)
		sql_table_func_emit_arg_init(pParse, pTabItem);
	int reg = pTabItem->table_func_arg_reg;
	if (argc > 0 && pTabItem->fg.isCorrelated) {
		reg = sqlGetTempRange(pParse, argc);
		sqlExprCachePush(pParse);
		sqlExprCodeExprList(pParse, args, reg, 0, SQL_ECEL_DUP);
		sqlExprCachePop(pParse);
		sql_table_func_emit_arg_cast(pParse, pTabItem, reg);
	}
	const struct sql_table_func_def *func =
		sql_table_func_find(pTabItem->zName, strlen(pTabItem->zName),
				    false);
	assert(func != NULL);
	uint32_t count = pTabItem->space->def->field_count;
	const struct field_def *fields = pTabItem->space->def->fields;
	size_t names_size = 0;
	for (uint32_t i = 0; i < count; i++)
		names_size += strlen(fields[i].name) + 1;
	struct sql_table_func_call *call =
		sql_xmalloc(sizeof(*call) + count * sizeof(call->fields[0]) +
			    names_size);
	call->func = func;
	call->field_count = count;
	call->has_ordinality = pTabItem->fg.hasOrdinality;
	char *name = (char *)&call->fields[count];
	for (uint32_t i = 0; i < count; i++) {
		call->fields[i] = fields[i];
		size_t name_size = strlen(fields[i].name) + 1;
		memcpy(name, fields[i].name, name_size);
		call->fields[i].name = name;
		name += name_size;
	}
	sqlVdbeAddOp4(v, OP_TFuncOpen, iCur, reg, argc, (char *)call,
		      P4_TABLE_FUNC);
	if (argc > 0 && pTabItem->fg.isCorrelated)
		sqlReleaseTempRange(pParse, reg, argc);
}

/*
 * Return the name of the i-th column of the pIdx index.
 */
static const char *
explainIndexColumnName(const struct index_def *idx_def, int i)
{
	i = idx_def->key_def->parts[i].fieldno;
	struct space *space = space_by_id(idx_def->space_id);
	assert(space != NULL);
	return space->def->fields[i].name;
}

/*
 * This routine is a helper for explainIndexRange() below
 *
 * pStr holds the text of an expression that we are building up one term
 * at a time.  This routine adds a new term to the end of the expression.
 * Terms are separated by AND so add the "AND" text for second and subsequent
 * terms only.
 */
static void
explainAppendTerm(StrAccum * pStr,	/* The text expression being built */
		  struct index_def *def,
		  int nTerm,		/* Number of terms */
		  int iTerm,		/* Zero-based index of first term. */
		  int bAnd,		/* Non-zero to append " AND " */
		  const char *zOp)	/* Name of the operator */
{
	int i;

	assert(nTerm >= 1);
	if (bAnd)
		sqlStrAccumAppend(pStr, " AND ", 5);

	if (nTerm > 1)
		sqlStrAccumAppend(pStr, "(", 1);
	for (i = 0; i < nTerm; i++) {
		if (i)
			sqlStrAccumAppend(pStr, ",", 1);
		const char *name = "";
		if (def != NULL)
			name = explainIndexColumnName(def, iTerm + i);
		sqlStrAccumAppendAll(pStr, name);
	}
	if (nTerm > 1)
		sqlStrAccumAppend(pStr, ")", 1);

	sqlStrAccumAppend(pStr, zOp, 1);

	if (nTerm > 1)
		sqlStrAccumAppend(pStr, "(", 1);
	for (i = 0; i < nTerm; i++) {
		if (i)
			sqlStrAccumAppend(pStr, ",", 1);
		sqlStrAccumAppend(pStr, "?", 1);
	}
	if (nTerm > 1)
		sqlStrAccumAppend(pStr, ")", 1);
}

/*
 * Argument pLevel describes a strategy for scanning table pTab. This
 * function appends text to pStr that describes the subset of table
 * rows scanned by the strategy in the form of an SQL expression.
 *
 * For example, if the query:
 *
 *   SELECT * FROM t1 WHERE a=1 AND b>2;
 *
 * is run and there is an index on (a, b), then this function returns a
 * string similar to:
 *
 *   "a=? AND b>?"
 */
static void
explainIndexRange(StrAccum * pStr, WhereLoop * pLoop)
{
	struct index_def *def = pLoop->index_def;
	u16 nEq = pLoop->nEq;
	int i, j;

	assert(def != NULL);

	if (nEq == 0
	    && (pLoop->wsFlags & (WHERE_BTM_LIMIT | WHERE_TOP_LIMIT)) == 0)
		return;
	sqlStrAccumAppend(pStr, " (", 2);
	for (i = 0; i < nEq; i++) {
		const char *z;
		if (def != NULL) {
			z = explainIndexColumnName(def, i);
		} else {
			struct space *space = space_cache_find(def->space_id);
			assert(space != NULL);
			uint32_t fieldno = def->key_def->parts[i].fieldno;
			z = space->def->fields[fieldno].name;
		}
		if (i)
			sqlStrAccumAppend(pStr, " AND ", 5);
		bool is_skipped = whereLoopIsSkipped(pLoop, i);
		sqlXPrintf(pStr, is_skipped ? "ANY(%s)" : "%s=?", z);
	}

	j = i;
	if (pLoop->wsFlags & WHERE_BTM_LIMIT) {
		explainAppendTerm(pStr, def, pLoop->nBtm, j, i, ">");
		i = 1;
	}
	if (pLoop->wsFlags & WHERE_TOP_LIMIT) {
		explainAppendTerm(pStr, def, pLoop->nTop, j, i, "<");
	}
	sqlStrAccumAppend(pStr, ")", 1);
}

/*
 * This function is a no-op unless currently processing an EXPLAIN QUERY PLAN
 * command, or if SQL_DEBUG was
 * defined at compile-time. If it is not a no-op, a single OP_Explain opcode
 * is added to the output to describe the table scan strategy in pLevel.
 *
 * If an OP_Explain opcode is added to the VM, its address is returned.
 * Otherwise, if no OP_Explain is coded, zero is returned.
 */
int
sqlWhereExplainOneScan(Parse * pParse,	/* Parse context */
			   SrcList * pTabList,	/* Table list this loop refers to */
			   WhereLevel * pLevel,	/* Scan to write OP_Explain opcode for */
			   int iLevel,		/* Value for "level" column of output */
			   int iFrom,		/* Value for "from" column of output */
			   u16 wctrlFlags)	/* Flags passed to sqlWhereBegin() */
{
	/* The controlling WhereLoop object. */
	struct WhereLoop *pLoop = pLevel->pWLoop;
	/* Flags that describe this loop. */
	uint32_t flags = pLoop->wsFlags;
	/* The access path of a table function seek. */
	static const char seek_label[] = " USING ORDINALITY (ordinality=?)";
	if ((flags & WHERE_MULTI_OR) || (wctrlFlags & WHERE_OR_SUBCLAUSE))
		return 0;
	/* True for a SEARCH. False for SCAN. */
	bool is_search = (flags & (WHERE_BTM_LIMIT | WHERE_TOP_LIMIT)) != 0 ||
			 (pLoop->nEq > 0) ||
			 ((wctrlFlags &
			   (WHERE_ORDERBY_MIN | WHERE_ORDERBY_MAX)) != 0);
	struct SrcItem *pItem = &pTabList->a[pLevel->iFrom];
	assert(pItem->zName != NULL || pItem->pSubq != NULL);
	/* EXPLAIN does not run the statement, but EXPLAIN ANALYZE does. */
	uint8_t facets = pParse->explain_opts.facets;
	bool is_run = pParse->explain == EXPLAIN_MODE_OFF ||
		      (facets & EXPLAIN_FACET_ANALYZE) != 0;
	if (is_run && !is_search && !pItem->fg.isTabFunc &&
	    pItem->fg.disallow_scan && (pParse->sql_flags & SQL_SeqScan) == 0) {
		const char *obj = pItem->zName == NULL ? "subselect" :
				  tt_sprintf("'%s'", pItem->zName);
		diag_set(ClientError, ER_SQL_SEQ_SCAN, obj);
		pParse->is_aborted = true;
		return 0;
	}

	int ret = 0;
#if !defined(SQL_DEBUG)
	if (pParse->explain == EXPLAIN_MODE_QUERY_PLAN)
#endif
	{
		Vdbe *v = pParse->pVdbe;	/* VM being constructed */
		int iId = pParse->iSelectId;	/* Select id (left-most output column) */
		char *zMsg;	/* Text to add to EQP output */
		StrAccum str;	/* EQP output string */
		char zBuf[100];	/* Initial space for EQP output string */

		sqlStrAccumInit(&str, zBuf, sizeof(zBuf), SQL_MAX_LENGTH);
		sqlStrAccumAppendAll(&str, is_search ? "SEARCH" : "SCAN");
		if (pItem->pSubq != NULL) {
			sqlXPrintf(&str, " SUBQUERY %d", pItem->iSelectId);
		} else {
			sqlXPrintf(&str, " TABLE %s", pItem->zName);
		}

		if (pItem->zAlias) {
			sqlXPrintf(&str, " AS %s", pItem->zAlias);
		}
		if ((flags & WHERE_IPK) == 0) {
			const char *zFmt = 0;
			struct index_def *idx_def = pLoop->index_def;
			if (idx_def == NULL && !pItem->fg.isTabFunc)
				return 0;

			assert(!(flags & WHERE_AUTO_INDEX)
			       || (flags & WHERE_IDX_ONLY));
			if (idx_def == NULL) {
				assert(pItem->fg.isTabFunc);
				if ((flags & WHERE_TFUNC_SEEK) != 0)
					sqlStrAccumAppendAll(&str, seek_label);
			} else if ((flags & WHERE_AUTO_INDEX) != 0) {
				zFmt = "EPHEMERAL INDEX";
			} else if (idx_def->iid == 0) {
				if (is_search)
					zFmt = "PRIMARY KEY";
			} else if (flags & WHERE_IDX_ONLY) {
				zFmt = "COVERING INDEX %s";
			} else {
				zFmt = "INDEX %s";
			}
			if (zFmt) {
				sqlStrAccumAppend(&str, " USING ", 7);
				sqlXPrintf(&str, zFmt, idx_def->name);
				explainIndexRange(&str, pLoop);
			}
		} else if ((flags & WHERE_IPK) != 0
			   && (flags & WHERE_CONSTRAINT) != 0) {
			const char *zRangeOp;
			if (flags & (WHERE_COLUMN_EQ | WHERE_COLUMN_IN)) {
				zRangeOp = "=";
			} else if ((flags & WHERE_BOTH_LIMIT) ==
				   WHERE_BOTH_LIMIT) {
				zRangeOp = ">? AND rowid<";
			} else if (flags & WHERE_BTM_LIMIT) {
				zRangeOp = ">";
			} else {
				assert(flags & WHERE_TOP_LIMIT);
				zRangeOp = "<";
			}
			sqlXPrintf(&str,
				       " USING INTEGER PRIMARY KEY (rowid%s?)",
				       zRangeOp);
		}

		if (pLoop->nOut >= 10) {
			sqlXPrintf(&str, " (~%llu rows)",
				       sqlLogEstToInt(pLoop->nOut));
		} else {
			sqlStrAccumAppend(&str, " (~1 row)", 9);
		}

		zMsg = sqlStrAccumFinish(&str);
		ret =
		    sqlVdbeAddOp4(v, OP_Explain, iId, iLevel, iFrom, zMsg,
				      P4_DYNAMIC);
	}
	return ret;
}

/*
 * Disable a term in the WHERE clause.  Except, do not disable the term
 * if it controls a LEFT OUTER JOIN and it did not originate in the ON
 * or USING clause of that join.
 *
 * Consider the term t2.z='ok' in the following queries:
 *
 *   (1)  SELECT * FROM t1 LEFT JOIN t2 ON t1.a=t2.x WHERE t2.z='ok'
 *   (2)  SELECT * FROM t1 LEFT JOIN t2 ON t1.a=t2.x AND t2.z='ok'
 *   (3)  SELECT * FROM t1, t2 WHERE t1.a=t2.x AND t2.z='ok'
 *
 * The t2.z='ok' is disabled in the in (2) because it originates
 * in the ON clause.  The term is disabled in (3) because it is not part
 * of a LEFT OUTER JOIN.  In (1), the term is not disabled.
 *
 * Disabling a term causes that term to not be tested in the inner loop
 * of the join.  Disabling is an optimization.  When terms are satisfied
 * by indices, we disable them to prevent redundant tests in the inner
 * loop.  We would get the correct results if nothing were ever disabled,
 * but joins might run a little slower.  The trick is to disable as much
 * as we can without disabling too much.  If we disabled in (1), we'd get
 * the wrong answer.  See ticket #813.
 *
 * If all the children of a term are disabled, then that term is also
 * automatically disabled.  In this way, terms get disabled if derived
 * virtual terms are tested first.  For example:
 *
 *      x LIKE 'abc%' AND x>='abc' AND x<'acd'
 *      \___________/     \______/     \_____/
 *         parent          child1       child2
 *
 * Only the parent term was in the original WHERE clause.  The child1
 * and child2 terms were added by the LIKE optimization.  If both of
 * the virtual child terms are valid, then testing of the parent can be
 * skipped.
 *
 * Usually the parent term is marked as TERM_CODED.  But if the parent
 * term was originally TERM_LIKE, then the parent gets TERM_LIKECOND instead.
 * The TERM_LIKECOND marking indicates that the term should be coded inside
 * a conditional such that is only evaluated on the second pass of a
 * LIKE-optimization loop, when scanning BLOBs instead of strings.
 */
static void
disableTerm(WhereLevel * pLevel, WhereTerm * pTerm)
{
	int nLoop = 0;
	while (ALWAYS(pTerm != 0)
	       && (pTerm->wtFlags & TERM_CODED) == 0
	       && (pLevel->iLeftJoin == 0
		   || ExprHasProperty(pTerm->pExpr, EP_FromJoin))
	       && (pLevel->notReady & pTerm->prereqAll) == 0) {
		if (nLoop && (pTerm->wtFlags & TERM_LIKE) != 0) {
			pTerm->wtFlags |= TERM_LIKECOND;
		} else {
			pTerm->wtFlags |= TERM_CODED;
		}
		if (pTerm->iParent < 0)
			break;
		pTerm = &pTerm->pWC->a[pTerm->iParent];
		pTerm->nChild--;
		if (pTerm->nChild != 0)
			break;
		nLoop++;
	}
}

/*
 * Generate code for a single equality term of the WHERE clause.  An equality
 * term can be either X=expr or X IN (...).   pTerm is the term to be
 * coded.
 *
 * The current value for the constraint is left in a register, the index
 * of which is returned.  An attempt is made store the result in iTarget but
 * this is only guaranteed for TK_ISNULL and TK_IN constraints.  If the
 * constraint is a TK_EQ, then the current value might be left in
 * some other register and it is the caller's responsibility to compensate.
 *
 * For a constraint of the form X=expr, the expression is evaluated in
 * straight-line code.  For constraints of the form X IN (...)
 * this routine sets up a loop that will iterate over all values of X.
 */
static int
codeEqualityTerm(Parse * pParse,	/* The parsing context */
		 WhereTerm * pTerm,	/* The term of the WHERE clause to be coded */
		 WhereLevel * pLevel,	/* The level of the FROM clause we are working on */
		 int iEq,		/* Index of the equality term within this level */
		 int bRev,		/* True for reverse-order IN operations */
		 int iTarget)		/* Attempt to leave results in this register */
{
	Expr *pX = pTerm->pExpr;
	Vdbe *v = pParse->pVdbe;
	int iReg;		/* Register holding results */
	int iSingleIdxCol = 0;	/* Tarantool. In case of (nExpr == 1) store column index here.  */

	assert(pLevel->pWLoop->aLTerm[iEq] == pTerm);
	assert(iTarget > 0);
	if (pX->op == TK_EQ) {
		iReg = sqlExprCodeTarget(pParse, pX->pRight, iTarget);
	} else if (pX->op == TK_ISNULL) {
		iReg = iTarget;
		sqlVdbeAddOp2(v, OP_Null, 0, iReg);
	} else {
		int eType = IN_INDEX_NOOP;
		int iTab;
		struct InLoop *pIn;
		WhereLoop *pLoop = pLevel->pWLoop;
		int i;
		int nEq = 0;
		int *aiMap = 0;

		if (pLoop->index_def != NULL &&
		    pLoop->index_def->key_def->parts[iEq].sort_order) {
			bRev = !bRev;
		}
		assert(pX->op == TK_IN);
		iReg = iTarget;

		for (i = 0; i < iEq; i++) {
			if (pLoop->aLTerm[i] && pLoop->aLTerm[i]->pExpr == pX) {
				disableTerm(pLevel, pTerm);
				return iTarget;
			}
		}
		for (i = iEq; i < pLoop->nLTerm; i++) {
			if (pLoop->aLTerm[i] != NULL &&
			    pLoop->aLTerm[i]->pExpr == pX)
				nEq++;
		}

		if ((pX->flags & EP_xIsSelect) == 0
		    || pX->x.pSelect->pEList->nExpr == 1) {
			eType =
			    sqlFindInIndex(pParse, pX, IN_INDEX_LOOP, 0, 0,
					       &iSingleIdxCol);
		} else {
			Select *pSelect = pX->x.pSelect;
			struct sql *db = sql_get();
			u16 savedDbOptFlags = db->dbOptFlags;
			ExprList *pOrigRhs = pSelect->pEList;
			ExprList *pOrigLhs = pX->pLeft->x.pList;
			ExprList *pRhs = 0;	/* New Select.pEList for RHS */
			ExprList *pLhs = 0;	/* New pX->pLeft vector */

			for (i = iEq; i < pLoop->nLTerm; i++) {
				if (pLoop->aLTerm[i] != NULL &&
				    pLoop->aLTerm[i]->pExpr == pX) {
					int iField =
					    pLoop->aLTerm[i]->iField - 1;
					Expr *pNewRhs = sqlExprDup(
						pOrigRhs->a[iField].pExpr, 0);
					Expr *pNewLhs = sqlExprDup(
						pOrigLhs->a[iField].pExpr, 0);

					pRhs = sql_expr_list_append(pRhs,
								    pNewRhs);
					pLhs = sql_expr_list_append(pLhs,
								    pNewLhs);
				}
			}

			struct Expr *pLeft = pX->pLeft;
			if (pSelect->pOrderBy != NULL) {
				/*
				 * If the SELECT statement has an ORDER BY
				 * clause, zero the iOrderByCol variables. These
				 * are set to non-zero when an ORDER BY term
				 * exactly matches one of the terms of the
				 * result-set. Since the result-set of the
				 * SELECT statement may have been modified or
				 * reordered, these variables are no longer set
				 * correctly. Since setting them is just an
				 * optimization, it's easiest just to zero them
				 * here.
				 */
				struct ExprList *pOrderBy = pSelect->pOrderBy;
				for (i = 0; i < pOrderBy->nExpr; i++)
					pOrderBy->a[i].u.x.iOrderByCol = 0;
			}

			/*
			 * Take care here not to generate a TK_VECTOR containing
			 * only a single value. Since the parser never creates
			 * such a vector, some of the subroutines do not handle
			 * this case.
			 */
			if (pLhs->nExpr == 1) {
				pX->pLeft = pLhs->a[0].pExpr;
			} else {
				pLeft->x.pList = pLhs;
				aiMap = sql_xmalloc0(sizeof(int) * nEq);
			}
			pSelect->pEList = pRhs;
			db->dbOptFlags |= SQL_QueryFlattener;
			eType = sqlFindInIndex(pParse, pX, IN_INDEX_LOOP, 0,
					       aiMap, 0);
			db->dbOptFlags = savedDbOptFlags;
			pSelect->pEList = pOrigRhs;
			pLeft->x.pList = pOrigLhs;
			pX->pLeft = pLeft;
			sql_expr_list_delete(pLhs);
			sql_expr_list_delete(pRhs);
		}

		if (eType == IN_INDEX_INDEX_DESC) {
			bRev = !bRev;
		}
		iTab = pX->iTable;
		sqlVdbeAddOp2(v, bRev ? OP_Last : OP_Rewind, iTab, 0);
		assert((pLoop->wsFlags & WHERE_MULTI_OR) == 0);

		pLoop->wsFlags |= WHERE_IN_ABLE;
		if (pLevel->addrNxt == pLevel->addrBrk) {
			pLevel->addrNxt = sqlVdbeMakeLabel(v);
		}

		i = pLevel->u.in.nIn;
		pLevel->u.in.nIn += nEq;
		pLevel->u.in.aInLoop =
			sql_xrealloc(pLevel->u.in.aInLoop,
				     sizeof(pLevel->u.in.aInLoop[0]) *
				     pLevel->u.in.nIn);
		pIn = pLevel->u.in.aInLoop;
		/* Index in aiMap[]. */
		int iMap = 0;
		pIn += i;
		for (i = iEq; i < pLoop->nLTerm; i++) {
			if (pLoop->aLTerm[i] != NULL &&
			    pLoop->aLTerm[i]->pExpr == pX) {
				int iOut = iReg + i - iEq;
				int iCol = aiMap ? aiMap[iMap++] :
					   iSingleIdxCol;
				pIn->addrInTop =
					sqlVdbeAddOp3(v, OP_Column, iTab, iCol,
						      iOut);
				sqlVdbeAddOp1(v, OP_IsNull, iOut);
				if (i == iEq) {
					pIn->iCur = iTab;
					pIn->eEndLoopOp = bRev ? OP_PrevIfOpen :
							  OP_NextIfOpen;
				} else {
					pIn->eEndLoopOp = OP_Noop;
				}
				pIn++;
			}
		}
		sql_xfree(aiMap);
	}
	disableTerm(pLevel, pTerm);
	return iReg;
}

/** Initialize a skip-scan pass before its internal IN loops. */
static void
codeSkipScanStart(Parse *pParse, WhereLevel *pLevel, int bRev, int regBase);

/** Values independent of IN combinations, without calls or fallible casts. */
static bool
skipScanSimpleValue(const Expr *expr, int cursor)
{
	while (expr->op == TK_COLLATE)
		expr = expr->pLeft;
	switch (expr->op) {
	case TK_TRUE:
	case TK_FALSE:
	case TK_INTEGER:
	case TK_FLOAT:
	case TK_DECIMAL:
	case TK_STRING:
	case TK_BLOB:
	case TK_NULL:
	case TK_VARIABLE:
		return true;
	case TK_COLUMN_REF:
		/* A search boundary may use an already selected outer row. */
		return expr->iTable != cursor;
	case TK_UMINUS:
		return expr->pLeft->op == TK_INTEGER ||
		       expr->pLeft->op == TK_FLOAT ||
		       expr->pLeft->op == TK_DECIMAL;
	default:
		return false;
	}
}

/**
 * Reset the flag of a value evaluated once per skip-scan pass. A search
 * bound cannot refer to the scanned table, so its value is the same for
 * every group and every inner-IN combination of the pass.
 */
static int
codeSkipScanSavedOpen(Parse *parse)
{
	int flag = ++parse->nMem;
	sqlVdbeAddOp2(parse->pVdbe, OP_Bool, false, flag);
	return flag;
}

/** Jump over evaluation if saved; codeSkipScanSavedPut closes the branch. */
static int
codeSkipScanSavedGet(Parse *parse, int flag)
{
	int hit = sqlVdbeAddOp2(parse->pVdbe, OP_If, flag, 0);
	sqlExprCachePush(parse);
	return hit;
}

/** Mark the value evaluated after codeSkipScanSavedGet() as saved. */
static void
codeSkipScanSavedPut(Parse *parse, int flag, int hit)
{
	sqlExprCachePop(parse);
	sqlVdbeAddOp2(parse->pVdbe, OP_Bool, true, flag);
	sqlVdbeJumpHere(parse->pVdbe, hit);
}

/*
 * Generate code that will evaluate all == and IN constraints for an
 * index scan.
 *
 * For example, consider table t1(a,b,c,d,e,f) with index i1(a,b,c).
 * Suppose the WHERE clause is this:  a==5 AND b IN (1,2,3) AND c>5 AND c<10
 * The index has as many as three equality constraints, but in this
 * example, the third "c" value is an inequality.  So only two
 * constraints are coded.  This routine will generate code to evaluate
 * a==5 and b IN (1,2,3).  The current values for a and b will be stored
 * in consecutive registers and the index of the first register is returned.
 *
 * In the example above nEq==2.  But this subroutine works for any value
 * of nEq including 0.  If nEq==0, this routine is nearly a no-op.
 * The only thing it does is allocate the pLevel->iMem memory cell and
 * compute the types array.
 *
 * The nExtraReg parameter is 0 or 1.  It is 0 if all WHERE clause constraints
 * are == or IN and are covered by the nEq.  nExtraReg is 1 if there is
 * an inequality constraint (such as the "c>=5 AND c<10" in the example) that
 * occurs after the nEq quality constraints.
 *
 * This routine allocates a range of nEq+nExtraReg memory cells and returns
 * the index of the first memory cell in that range. The code that
 * calls this routine will use that memory range to store keys for
 * start and termination conditions of the loop.
 * key value of the loop.  If one or more IN operators appear, then
 * this routine allocates an additional nEq memory cells for internal
 * use.
 *
 * Before returning, @types is set to point to a buffer containing a
 * copy of the column types array of the index allocated using
 * sql_xmalloc(). This array is passed to OP_ApplyType to provide
 * correct implicit conversions.
 */
static int
codeAllEqualityTerms(Parse * pParse,	/* Parsing context */
		     WhereLevel * pLevel,	/* Which nested loop of the FROM we are coding */
		     int bRev,		/* Reverse the order of IN operators */
		     int nExtraReg,	/* Extra registers to allocate */
		     int *range_saved, const int *range_values)
{
	u16 nEq;		/* The number of == or IN constraints to code */
	u16 nSkip;		/* Number of columns in the skip block */
	Vdbe *v = pParse->pVdbe;	/* The vm under construction */
	WhereTerm *pTerm;	/* A single constraint term */
	WhereLoop *pLoop;	/* The WhereLoop object */
	int j;			/* Loop counter */
	int regBase;		/* Base register */
	int nReg;		/* Number of registers to allocate */

	/* This module is only called on query plans that use an index. */
	pLoop = pLevel->pWLoop;
	nEq = pLoop->nEq;
	nSkip = pLoop->nSkip;
	assert(pLoop->index_def != NULL);
	assert(nSkip == 0 || whereLoopSkipEnd(pLoop) <= nEq);

	/* Figure out how many memory cells we will need then allocate them.
	 */
	regBase = pParse->nMem + 1;
	nReg = pLoop->nEq + nExtraReg;
	pParse->nMem += nReg;
	if (nSkip != 0) {
		assert(pLevel->regSkip == 0);
		pLevel->regSkip = ++pParse->nMem;
		pLevel->addrSkipEnd = sqlVdbeMakeLabel(v);
		sqlVdbeAddOp2(v, OP_Bool, false, pLevel->regSkip);
	}

	/*
	 * Open the skip-scan before the first suffix IN, so its sorted
	 * values are visited within each prefix. Keep vector IN loops
	 * outside: their components may straddle the skipped block.
	 * Keep suffix IN loops outside if their values are rebuilt on
	 * every evaluation: inside, that would happen for each prefix.
	 * A different set comparator also requires external loops: advancing
	 * through that set is not monotonic in the target index.
	 */
	int skip_before = whereLoopInnerInStart(pLoop);
	int *eq_saved = NULL;
	if (skip_before >= 0)
		eq_saved = sql_xmalloc0(nEq * sizeof(*eq_saved));
	for (j = 0; j < nEq; j++) {
		if (whereLoopIsSkipped(pLoop, j))
			continue;
		if (j == skip_before) {
			/*
			 * Equalities after an inner IN are coded inside the
			 * group loop. Evaluate the ones that are not simple
			 * once per pass: being classified as constant does
			 * not factor the code of a deterministic function out.
			 */
			for (int i = j + 1; i < nEq; ++i) {
				WhereTerm *term = pLoop->aLTerm[i];
				if (term->eOperator != WO_EQ ||
				    skipScanSimpleValue(term->pExpr->pRight,
							pLevel->iTabCur))
					continue;
				eq_saved[i] = codeSkipScanSavedOpen(pParse);
			}
			for (int i = 0; i < 2; ++i) {
				if (range_values[i] > 0)
					range_saved[i] =
						codeSkipScanSavedOpen(pParse);
			}
			codeSkipScanStart(pParse, pLevel, bRev, regBase);
		}
		int r1;
		pTerm = pLoop->aLTerm[j];
		assert(pTerm != 0);
		int saved_hit = 0;
		if (eq_saved != NULL && eq_saved[j] != 0)
			saved_hit = codeSkipScanSavedGet(pParse, eq_saved[j]);
		/* The following testcase is true for indices with redundant columns.
		 * Ex: CREATE INDEX i1 ON t1(a,b,a); SELECT * FROM t1 WHERE a=0 AND b=0;
		 */
		r1 = codeEqualityTerm(pParse, pTerm, pLevel, j, bRev,
				      regBase + j);
		if (r1 != regBase + j) {
			if (nReg == 1) {
				sqlReleaseTempReg(pParse, regBase);
				regBase = r1;
			} else {
				/* A saved value outlives the temporary r1. */
				sqlVdbeAddOp2(v, saved_hit != 0 ? OP_Copy :
					      OP_SCopy, r1, regBase + j);
			}
		}
		if (saved_hit != 0)
			codeSkipScanSavedPut(pParse, eq_saved[j], saved_hit);
		if ((pTerm->eOperator & (WO_IN | WO_ISNULL)) == 0 &&
		    sqlExprCanBeNull(pTerm->pExpr->pRight)) {
			if (nSkip == 0) {
				sqlVdbeAddOp2(v, OP_IsNull, regBase + j,
					      pLevel->addrBrk);
			} else {
				/* A NULL-row must not resume old IN loops. */
				int not_null = sqlVdbeAddOp2(v, OP_NotNull,
							     regBase + j, 0);
				sqlVdbeAddOp2(v, OP_Bool, false,
					      pLevel->regSkip);
				sqlVdbeGoto(v, pLevel->addrBrk);
				sqlVdbeJumpHere(v, not_null);
			}
		}
	}
	sql_xfree(eq_saved);
	if (nSkip != 0 && skip_before < 0) {
		for (int i = 0; i < 2; ++i) {
			if (range_values[i] > 0)
				range_saved[i] = codeSkipScanSavedOpen(pParse);
		}
	}
	return regBase;
}

/** Capture the skipped fields after a successful group search. */
static void
codeSkipScanCapture(Parse *parse, WhereLevel *level, int reg_base)
{
	WhereLoop *loop = level->pWLoop;
	int end = whereLoopSkipEnd(loop);
	for (int j = whereLoopSkipStart(loop); j < end; ++j) {
		uint32_t fieldno = loop->index_def->key_def->parts[j].fieldno;
		sqlVdbeAddOp3(parse->pVdbe, OP_Column, level->iIdxCur, fieldno,
			      reg_base + j);
	}
}

/** Start a pass without touching the index until its initial key is ready. */
static void
codeSkipScanStart(Parse *parse, WhereLevel *level, int reverse, int reg_base)
{
	WhereLoop *loop = level->pWLoop;
	Vdbe *v = parse->pVdbe;
	int start = whereLoopSkipStart(loop);
	int end = whereLoopSkipEnd(loop);
	level->u.in.nInBeforeSkip = level->u.in.nIn;
	level->regSkipGroup = ++parse->nMem;
	sqlVdbeAddOp2(v, OP_Null, 0, level->regSkipGroup);
	sqlVdbeAddOp2(v, OP_Bool, true, level->regSkip);
	/* Unsearched skipped fields must not contribute type errors. */
	sqlVdbeAddOp3(v, OP_Null, 0, reg_base + start, reg_base + end - 1);
	int first = sqlVdbeAddOp0(v, OP_Goto);
	level->addrSkip = sqlVdbeAddOp2(v, OP_If, level->regSkipGroup, 0);
	sqlVdbeGoto(v, level->addrSkipEnd);
	sqlVdbeJumpHere(v, level->addrSkip);
	/* The seek casts its key in place: keep the prefix registers. */
	int key = sqlGetTempRange(parse, end);
	sqlVdbeAddOp3(v, OP_Copy, reg_base, key, end - 1);
	sqlVdbeAddOp4Int(v, reverse ? OP_SeekLT : OP_SeekGT, level->iIdxCur,
			 level->addrSkipEnd, key, end);
	sqlVdbeChangeP5(v, OPFLAG_SEEK_FORWARD);
	sqlReleaseTempRange(parse, key, end);
	if (start != 0) {
		sqlVdbeAddOp4Int(v, reverse ? OP_IdxLT : OP_IdxGT,
				 level->iIdxCur, level->addrSkipEnd, reg_base,
				 start);
	}
	codeSkipScanCapture(parse, level, reg_base);
	sqlVdbeJumpHere(v, first);
	if (level->u.in.nIn == 0)
		level->addrNxt = sqlVdbeMakeLabel(v);
}

/** Find the first group only after all reached initial-key checks succeed. */
static void
codeSkipScanFirst(Parse *parse, WhereLevel *level, int reverse, int reg_base,
		  int addr_next)
{
	Vdbe *v = parse->pVdbe;
	int ready = sqlVdbeAddOp2(v, OP_If, level->regSkipGroup, 0);
	/* An empty prefix still lets later IN combinations be checked. */
	sqlVdbeAddOp2(v, OP_NotNull, level->regSkipGroup, addr_next);
	sqlVdbeAddOp2(v, OP_Bool, false, level->regSkipGroup);
	int start = whereLoopSkipStart(level->pWLoop);
	if (start == 0) {
		sqlVdbeAddOp2(v, reverse ? OP_Last : OP_Rewind, level->iIdxCur,
			      addr_next);
	} else {
		int key = sqlGetTempRange(parse, start);
		sqlVdbeAddOp3(v, OP_Copy, reg_base, key, start - 1);
		sqlVdbeAddOp4Int(v, reverse ? OP_SeekLE : OP_SeekGE,
				 level->iIdxCur, addr_next, key, start);
		sqlReleaseTempRange(parse, key, start);
		sqlVdbeAddOp4Int(v, reverse ? OP_IdxLT : OP_IdxGT,
				 level->iIdxCur, addr_next, reg_base, start);
	}
	codeSkipScanCapture(parse, level, reg_base);
	sqlVdbeAddOp2(v, OP_Bool, true, level->regSkipGroup);
	sqlVdbeJumpHere(v, ready);
}

/** Validate the reached key before any skip-scan movement or conversion. */
static void
codeSeek(Parse *parse, WhereLevel *level, int op, int addr_next,
	 int addr_inexact, int reg_base, int n_eq, int n_key, uint8_t flags)
{
	Vdbe *v = parse->pVdbe;
	int key = reg_base;
	if (level->pWLoop->nSkip != 0) {
		sqlVdbeAddOp4Int(v, OP_IfNotExact, level->iIdxCur, addr_inexact,
				 reg_base, n_key);
		sqlVdbeChangeP5(v, n_eq);
		bool reverse = op == OP_SeekLE || op == OP_SeekLT;
		codeSkipScanFirst(parse, level, reverse, reg_base,
				  addr_inexact);
		key = sqlGetTempRange(parse, n_key);
		sqlVdbeAddOp3(v, OP_Copy, reg_base, key, n_key - 1);
	}
	sqlVdbeAddOp4Int(v, op, level->iIdxCur, addr_next, key, n_key);
	sqlVdbeChangeP5(v, flags);
	if (key != reg_base)
		sqlReleaseTempRange(parse, key, n_key);
}

/*
 * If the expression passed as the second argument is a vector, generate
 * code to write the first nReg elements of the vector into an array
 * of registers starting with iReg.
 *
 * If the expression is not a vector, then nReg must be passed 1. In
 * this case, generate code to evaluate the expression and leave the
 * result in register iReg.
 */
static void
codeExprOrVector(Parse * pParse, Expr * p, int iReg, int nReg)
{
	assert(nReg > 0);
	if (sqlExprIsVector(p)) {
		if ((p->flags & EP_xIsSelect)) {
			Vdbe *v = pParse->pVdbe;
			int iSelect = sqlCodeSubselect(pParse, p, 0);
			sqlVdbeAddOp3(v, OP_Copy, iSelect, iReg, nReg - 1);
		} else {
			int i;
			ExprList *pList = p->x.pList;
			assert(nReg <= pList->nExpr);
			for (i = 0; i < nReg; i++) {
				sqlExprCode(pParse, pList->a[i].pExpr,
						iReg + i);
			}
		}
	} else {
		assert(nReg == 1);
		sqlExprCode(pParse, p, iReg);
	}
}

/**
 * Emit a seek for a vector bound that may contain NULL.
 *
 * For example, with PRIMARY KEY(a,b), this query must return rows with a < 2:
 *     SELECT * FROM t WHERE (a,b) < (2,NULL) ORDER BY a,b;
 * Checking the full key (2,NULL) fails because b cannot contain NULL.
 *
 * If a key part contains a NULL forbidden by the index, use the prefix before
 * it. Keep the original SQL comparison to filter the rows.
 */
static void
codeRangeKey(Parse *parse, WhereLevel *level,
	     const struct key_def *key_def, int op,
	     int addr_next, int addr_inexact, int reg_base, int n_eq,
	     int n_key, uint8_t flags)
{
	Vdbe *v = parse->pVdbe;
	assert(op == OP_SeekGE || op == OP_SeekLE);
	assert(n_key > n_eq + 1);
	int addr_done = 0;
	/*
	 * Exclude the equal prefix when shortening a seek: even (a,b) <=
	 * (2,NULL) cannot be true for a = 2, since b is compared with NULL.
	 */
	int seek_op = op == OP_SeekGE ? OP_SeekGT : OP_SeekLT;
	/* Keep equality terms; the caller handles a NULL first range part. */
	for (int i = n_eq + 1; i < n_key; ++i) {
		/* The index already accepts NULL in these parts. */
		if (key_part_is_nullable(&key_def->parts[i]))
			continue;
		if (addr_done == 0)
			addr_done = sqlVdbeMakeLabel(v);
		/*
		 * If this value is not NULL, skip the code for a shortened key.
		 * Otherwise, use only the values before it:
		 * (2,NULL,5) becomes (2).
		 */
		int addr_not_null =
			sqlVdbeAddOp2(v, OP_NotNull, reg_base + i, 0);
		codeSeek(parse, level, seek_op, addr_next, addr_inexact,
			 reg_base, n_eq, i, flags);
		/* Stop at the first forbidden NULL. */
		sqlVdbeGoto(v, addr_done);
		sqlVdbeJumpHere(v, addr_not_null);
	}
	/* No forbidden NULL was found, so use the full key. */
	codeSeek(parse, level, op, addr_next, addr_inexact, reg_base, n_eq,
		 n_key, flags);
	if (addr_done != 0)
		sqlVdbeResolveLabel(v, addr_done);
}

/*
 * Generate code for the start of the iLevel-th loop in the WHERE clause
 * implementation described by pWInfo.
 */
Bitmask
sqlWhereCodeOneLoopStart(WhereInfo * pWInfo,	/* Complete information about the WHERE clause */
			     int iLevel,	/* Which level of pWInfo->a[] should be coded */
			     Bitmask notReady)	/* Which tables are currently available */
{
	int j, k;		/* Loop counters */
	int iCur;		/* The VDBE cursor for the table */
	int addrNxt;		/* Where to jump to continue with the next IN case */
	int omitTable;		/* True if we use the index only */
	int bRev;		/* True if we need to scan in reverse order */
	WhereLevel *pLevel;	/* The where level to be coded */
	WhereLoop *pLoop;	/* The WhereLoop object being coded */
	WhereClause *pWC;	/* Decomposition of the entire WHERE clause */
	WhereTerm *pTerm;	/* A WHERE clause term */
	Parse *pParse;		/* Parsing context */
	Vdbe *v;		/* The prepared stmt under constructions */
	struct SrcItem *pTabItem;	/* FROM clause term being coded */
	int addrBrk;		/* Jump here to break out of the loop */
	int addrCont;		/* Jump here to continue with next cycle */

	pParse = pWInfo->pParse;
	v = pParse->pVdbe;
	pWC = &pWInfo->sWC;
	pLevel = &pWInfo->a[iLevel];
	pLoop = pLevel->pWLoop;
	pTabItem = &pWInfo->pTabList->a[pLevel->iFrom];
	iCur = pTabItem->iCursor;
	pLevel->notReady =
	    notReady & ~sqlWhereGetMask(&pWInfo->sMaskSet, iCur);
	bRev = (pWInfo->revMask >> iLevel) & 1;
	omitTable = (pLoop->wsFlags & WHERE_IDX_ONLY) != 0
	    && ((pWInfo->wctrlFlags & WHERE_OR_SUBCLAUSE) == 0 ||
		(pLoop->wsFlags & WHERE_AUTO_INDEX) != 0);

	/* Create labels for the "break" and "continue" instructions
	 * for the current loop.  Jump to addrBrk to break out of a loop.
	 * Jump to cont to go immediately to the next iteration of the
	 * loop.
	 *
	 * When there is an IN operator, we also have a "addrNxt" label that
	 * means to continue with the next IN value combination.  When
	 * there are no IN operators in the constraints, the "addrNxt" label
	 * is the same as "addrBrk".
	 */
	addrBrk = pLevel->addrBrk = pLevel->addrNxt = sqlVdbeMakeLabel(v);
	addrCont = pLevel->addrCont = sqlVdbeMakeLabel(v);

	/* If this is the right table of a LEFT OUTER JOIN, allocate and
	 * initialize a memory cell that records if this table matches any
	 * row of the left table of the join.
	 */
	if (pLevel->iFrom > 0 && (pTabItem[0].fg.jointype & JT_LEFT) != 0) {
		pLevel->iLeftJoin = ++pParse->nMem;
		sqlVdbeAddOp2(v, OP_Integer, 0, pLevel->iLeftJoin);
		VdbeComment((v, "init LEFT JOIN no-match flag"));
	}

	/* Rebuild a dependent parenthesized join for the current left row. */
	if (pTabItem->pSubq != NULL && pTabItem->pSubq->is_from_dependent &&
	    !pTabItem->fg.viaCoroutine) {
		sqlVdbeAddOp2(v, OP_Gosub, pTabItem->pSubq->regReturn,
			      pTabItem->pSubq->addrFillSub);
	}

	/* Special case of a FROM clause subquery implemented as a co-routine */
	if (pTabItem->fg.viaCoroutine) {
		assert(pTabItem->pSubq != NULL);
		int regYield = pTabItem->pSubq->regReturn;
		sqlVdbeAddOp3(v, OP_InitCoroutine, regYield, 0,
			      pTabItem->pSubq->addrFillSub);
		pLevel->p2 = sqlVdbeAddOp2(v, OP_Yield, regYield, addrBrk);
		VdbeComment((v, "next row of %s", pTabItem->space->def->name));
		pLevel->op = OP_Goto;
	} else if (pLoop->wsFlags & WHERE_INDEXED) {
		/* Case 4: A scan using an index.
		 *
		 *         The WHERE clause may contain zero or more equality
		 *         terms ("==" or "IN" operators) that refer to the N
		 *         left-most columns of the index. It may also contain
		 *         inequality constraints (>, <, >= or <=) on the indexed
		 *         column that immediately follows the N equalities. Only
		 *         the right-most column can be an inequality - the rest must
		 *         use the "==" and "IN" operators. For example, if the
		 *         index is on (x,y,z), then the following clauses are all
		 *         optimized:
		 *
		 *            x=5
		 *            x=5 AND y=10
		 *            x=5 AND y<10
		 *            x=5 AND y>5 AND y<10
		 *            x=5 AND y=5 AND z<=10
		 *
		 *         The z<10 term of the following cannot be used, only
		 *         the x=5 term:
		 *
		 *            x=5 AND z<10
		 *
		 *         N may be zero if there are inequality constraints.
		 *         If there are no inequality constraints, then N is at
		 *         least one.
		 *
		 *         This case is also used when there are no WHERE clause
		 *         constraints but an index is selected anyway, in order
		 *         to force the output order to conform to an ORDER BY.
		 */
		static const u8 aStartOp[] = {
			0,
			0,
			OP_Rewind,	/* 2: (!start_constraints && startEq &&  !bRev) */
			OP_Last,	/* 3: (!start_constraints && startEq &&   bRev) */
			OP_SeekGT,	/* 4: (start_constraints  && !startEq && !bRev) */
			OP_SeekLT,	/* 5: (start_constraints  && !startEq &&  bRev) */
			OP_SeekGE,	/* 6: (start_constraints  &&  startEq && !bRev) */
			OP_SeekLE	/* 7: (start_constraints  &&  startEq &&  bRev) */
		};
		static const u8 aEndOp[] = {
			OP_IdxGE,	/* 0: (end_constraints && !bRev && !endEq) */
			OP_IdxGT,	/* 1: (end_constraints && !bRev &&  endEq) */
			OP_IdxLE,	/* 2: (end_constraints &&  bRev && !endEq) */
			OP_IdxLT,	/* 3: (end_constraints &&  bRev &&  endEq) */
		};
		u16 nEq = pLoop->nEq;	/* Number of == or IN terms */
		u16 nBtm = pLoop->nBtm;	/* Length of BTM vector */
		u16 nTop = pLoop->nTop;	/* Length of TOP vector */
		u16 nSkipEnd = whereLoopSkipEnd(pLoop);
		int regBase;	/* Base register holding constraint values */
		WhereTerm *pRangeStart = 0;	/* Inequality constraint at range start */
		WhereTerm *pRangeEnd = 0;	/* Inequality constraint at range end */
		int startEq;	/* True if range start uses ==, >= or <= */
		int endEq;	/* True if range end uses ==, >= or <= */
		int start_constraints;	/* Start of range is constrained */
		int nConstraint;	/* Number of constraint terms */
		int iIdxCur;	/* The VDBE cursor for the index */
		int nExtraReg = 0;	/* Number of extra registers needed */
		int regRangeStart = 0;	/* Saved range-start value */
		int regRangeEnd = 0;	/* Saved range-end value */
		int range_saved[2] = {0, 0};	/* Flags of saved bounds */
		int op;		/* Instruction opcode */
		u8 bSeekPastNull = 0;	/* True to seek past initial nulls */
		u8 bStopAtNull = 0;	/* Add condition to terminate at NULLs */

		struct index_def *idx_def = pLoop->index_def;
		assert(idx_def != NULL);
		struct space *space = space_by_id(idx_def->space_id);
		assert(space != NULL);
		assert(space->def->field_count != 0);
		iIdxCur = pLevel->iIdxCur;
		assert(nEq >= nSkipEnd);

		/* If this loop satisfies a sort order (pOrderBy) request that
		 * was passed to this function to implement a "SELECT min(x) ..."
		 * query, then the caller will only allow the loop to run for
		 * a single iteration. This means that the first row returned
		 * should not have a NULL value stored in 'x'. If column 'x' is
		 * the first one after the nEq equality constraints in the index,
		 * this requires some special handling.
		 */
		assert(pWInfo->pOrderBy == 0
		       || pWInfo->pOrderBy->nExpr == 1
		       || (pWInfo->wctrlFlags & WHERE_ORDERBY_MIN) == 0);
		uint32_t part_count = idx_def->key_def->part_count;
		if ((pWInfo->wctrlFlags & WHERE_ORDERBY_MIN) != 0 &&
		    pWInfo->nOBSat > 0 && part_count > nEq &&
		    pLoop->nSkip == 0) {
			j = idx_def->key_def->parts[nEq].fieldno;
			/* Allow seek for column with `NOT NULL` == false attribute.
			 * If a column may contain NULL-s, the comparator installed
			 * by Tarantool is prepared to seek using a NULL value.
			 * Otherwise, the seek will ultimately fail. Fortunately,
			 * if the column MUST NOT contain NULL-s, it suffices to
			 * fetch the very first/last value to obtain min/max.
			 *
			 * FYI: entries in an index are ordered as follows:
			 *      NULL, ... NULL, min_value, ...
			 */
			if (space->def->fields[j].is_nullable) {
				bSeekPastNull = 1;
				nExtraReg = 1;
			}
		}

		/* Find any inequality constraint terms for the start and end
		 * of the range.
		 */
		j = nEq;
		if (pLoop->wsFlags & WHERE_BTM_LIMIT) {
			pRangeStart = pLoop->aLTerm[j++];
			nExtraReg = MAX(nExtraReg, pLoop->nBtm);
			/* Like optimization range constraints always occur in pairs */
			assert((pRangeStart->wtFlags & TERM_LIKEOPT) == 0 ||
			       (pLoop->wsFlags & WHERE_TOP_LIMIT) != 0);
		}
		if (pLoop->wsFlags & WHERE_TOP_LIMIT) {
			pRangeEnd = pLoop->aLTerm[j++];
			nExtraReg = MAX(nExtraReg, pLoop->nTop);
			if (pRangeStart == 0) {
				j = idx_def->key_def->parts[nEq].fieldno;
				if (space->def->fields[j].is_nullable)
					bSeekPastNull = 1;
			}
		}
		assert(pRangeEnd == 0
		       || (pRangeEnd->wtFlags & TERM_VNULL) == 0);

		/* If we are doing a reverse order scan on an ascending index, or
		 * a forward order scan on a descending index, interchange the
		 * start and end terms (pRangeStart and pRangeEnd).
		 */
		if ((nEq < part_count &&
		     bRev == (idx_def->key_def->parts[nEq].sort_order ==
			      SORT_ORDER_ASC)) || (bRev && part_count == nEq)) {
			SWAP(pRangeEnd, pRangeStart);
			SWAP(bSeekPastNull, bStopAtNull);
			SWAP(nBtm, nTop);
		}

		/* Save each bound once per pass, when it is first reached. */
		int range_values[2] = {0, 0};
		if (pLoop->nSkip != 0 && pRangeStart != NULL &&
		    !skipScanSimpleValue(pRangeStart->pExpr->pRight,
					 pLevel->iTabCur)) {
			regRangeStart = pParse->nMem + 1;
			pParse->nMem += nBtm;
			range_values[0] = nBtm;
		}
		if (pLoop->nSkip != 0 && pRangeEnd != NULL &&
		    !skipScanSimpleValue(pRangeEnd->pExpr->pRight,
					 pLevel->iTabCur)) {
			regRangeEnd = pParse->nMem + 1;
			pParse->nMem += nTop;
			range_values[1] = nTop;
		}

		/* Generate code to evaluate all constraint terms using == or IN
		 * and store the values of those terms in an array of registers
		 * starting at regBase.
		 */
		regBase = codeAllEqualityTerms(pParse, pLevel, bRev, nExtraReg,
					       range_saved, range_values);
		if (pLoop->nSkip != 0 && pLevel->addrSkip == 0)
			codeSkipScanStart(pParse, pLevel, bRev, regBase);
		addrNxt = pLevel->addrNxt;
		bool inner_in = pLoop->nSkip != 0 &&
			pLevel->u.in.nIn > pLevel->u.in.nInBeforeSkip;
		int addrRangeNull = pLoop->nSkip != 0 && !inner_in ?
			pLevel->addrSkipEnd : addrNxt;
		/* A bound is the same for the whole pass, so is its NULL. */
		int addrBoundNull = pLoop->nSkip != 0 ? pLevel->addrSkipEnd :
			addrNxt;

		startEq = !pRangeStart
		    || pRangeStart->eOperator & (WO_LE | WO_GE);
		endEq = !pRangeEnd || pRangeEnd->eOperator & (WO_LE | WO_GE);
		start_constraints = pRangeStart || nEq > 0;

		/* Seek the index cursor to the start of the range. */
		nConstraint = nEq;
		if (pRangeStart) {
			Expr *pRight = pRangeStart->pExpr->pRight;
			if (regRangeStart != 0) {
				int flag = range_saved[0];
				int hit = codeSkipScanSavedGet(pParse, flag);
				codeExprOrVector(pParse, pRight, regRangeStart,
						 nBtm);
				codeSkipScanSavedPut(pParse, flag, hit);
				sqlVdbeAddOp3(v, OP_Copy, regRangeStart,
					      regBase + nEq, nBtm - 1);
			} else {
				codeExprOrVector(pParse, pRight, regBase + nEq,
						 nBtm);
			}

			if ((pRangeStart->wtFlags & TERM_VNULL) == 0
			    && sqlExprCanBeNull(pRight)) {
				sqlVdbeAddOp2(v, OP_IsNull, regBase + nEq,
					      addrBoundNull);
			}

			nConstraint += nBtm;
			if (sqlExprIsVector(pRight) == 0) {
				disableTerm(pLevel, pRangeStart);
			} else {
				startEq = 1;
			}
			bSeekPastNull = 0;
		} else if (bSeekPastNull) {
			sqlVdbeAddOp2(v, OP_Null, 0, regBase + nEq);
			nConstraint++;
			startEq = 0;
			start_constraints = 1;
		}
		if (pLoop->nSkip > 0 && nConstraint == nSkipEnd) {
			sqlVdbeAddOp4Int(v, OP_IfNotExact, iIdxCur,
					 addrRangeNull, regBase, nEq);
			sqlVdbeChangeP5(v, nEq);
			codeSkipScanFirst(pParse, pLevel, bRev, regBase,
					  addrRangeNull);
		} else {
			op = aStartOp[(start_constraints << 2) +
				      (startEq << 1) + bRev];
			assert(op != 0);
			int seek_end = inner_in ? pLevel->addrSkipEnd : addrNxt;
			uint8_t flags = pLoop->nSkip > 0 ?
				OPFLAG_SEEK_FORWARD | OPFLAG_SEEK_SITE : 0;
			/*
			 * The seek casts numeric key parts to the index part
			 * types in place, and a key register may be shared: a
			 * cached column, a bound of an outer loop, a subquery
			 * result. Seek and check the range with a private copy.
			 * A skip-scan seek copies its key itself.
			 */
			if (pLoop->nSkip == 0) {
				int key = pParse->nMem + 1;
				pParse->nMem += nEq + nExtraReg;
				for (int i = 0; i < nConstraint; i++) {
					sqlVdbeAddOp2(v, OP_SCopy, regBase + i,
						      key + i);
				}
				regBase = key;
			}
			if (pRangeStart != NULL && nBtm > 1) {
				codeRangeKey(pParse, pLevel, idx_def->key_def,
					     op, seek_end, addrRangeNull,
					     regBase, nEq, nConstraint, flags);
			} else {
				codeSeek(pParse, pLevel, op, seek_end,
					 addrRangeNull, regBase, nEq,
					 nConstraint, flags);
			}
		}
		if (pLoop->nSkip > 0 && pRangeEnd != NULL) {
			/* The next group has not reached this bound yet. */
			sqlVdbeAddOp4Int(v, bRev ? OP_IdxLT : OP_IdxGT, iIdxCur,
					 inner_in ? pLevel->addrSkip : addrNxt,
					 regBase, nSkipEnd);
		}

		/* Load the value for the inequality constraint at the end of the
		 * range (if any).
		 */
		nConstraint = nEq;
		if (pRangeEnd) {
			Expr *pRight = pRangeEnd->pExpr->pRight;
			sqlExprCacheRemove(pParse, regBase + nEq, 1);
			if (regRangeEnd != 0) {
				int flag = range_saved[1];
				int hit = codeSkipScanSavedGet(pParse, flag);
				codeExprOrVector(pParse, pRight, regRangeEnd,
						 nTop);
				codeSkipScanSavedPut(pParse, flag, hit);
				sqlVdbeAddOp3(v, OP_Copy, regRangeEnd,
					      regBase + nEq, nTop - 1);
			} else {
				codeExprOrVector(pParse, pRight, regBase + nEq,
						 nTop);
			}
			if ((pRangeEnd->wtFlags & TERM_VNULL) == 0
			    && sqlExprCanBeNull(pRight)) {
				sqlVdbeAddOp2(v, OP_IsNull, regBase + nEq,
					      addrBoundNull);
			}
			nConstraint += nTop;

			if (sqlExprIsVector(pRight) == 0) {
				disableTerm(pLevel, pRangeEnd);
			} else {
				endEq = 1;
			}
		} else if (bStopAtNull) {
			sqlExprCacheRemove(pParse, regBase + nEq, 1);
			sqlVdbeAddOp2(v, OP_Null, 0, regBase + nEq);
			endEq = 0;
			nConstraint++;
		}

		/*
		 * If the seek has left the group, no later IN value can match
		 * in it, so go to the next group. Only a seek can leave the
		 * group: a row reached by Next fails the end check below first
		 * and comes back here through the next IN value's seek. So keep
		 * this before the loop top, out of the per-row path.
		 */
		if (inner_in) {
			sqlVdbeAddOp4Int(v, bRev ? OP_IdxLT : OP_IdxGT,
					 iIdxCur, pLevel->addrSkip, regBase,
					 nSkipEnd);
		}

		/* Top of the loop body */
		pLevel->p2 = sqlVdbeCurrentAddr(v);

		/* Check if the index cursor is past the end of the range. */
		if (nConstraint) {
			op = aEndOp[bRev * 2 + endEq];
			sqlVdbeAddOp4Int(v, op, iIdxCur, addrNxt, regBase,
					     nConstraint);
		}

		/* Seek the table cursor, if required */
		if (omitTable) {
			/* pIdx is a covering index.  No need to access the main table. */
		}  else if (iCur != iIdxCur) {
			struct index_def *idx_pk = space->index[0]->def;
			uint32_t pk_part_count = idx_pk->key_def->part_count;
			int iKeyReg = sqlGetTempRange(pParse, pk_part_count);
			for (j = 0; j < (int) pk_part_count; j++) {
				k = idx_pk->key_def->parts[j].fieldno;
				sqlVdbeAddOp3(v, OP_Column, iIdxCur, k,
						  iKeyReg + j);
			}
			sqlVdbeAddOp4Int(v, OP_NotFound, iCur, addrCont,
					     iKeyReg, pk_part_count);
			sqlReleaseTempRange(pParse, iKeyReg, pk_part_count);
		}

		/* Record the instruction used to terminate the loop. */
		if (pLoop->wsFlags & WHERE_ONEROW) {
			pLevel->op = OP_Noop;
		} else if (bRev) {
			pLevel->op = OP_Prev;
		} else {
			pLevel->op = OP_Next;
		}
		pLevel->p1 = iIdxCur;
		pLevel->p3 = (pLoop->wsFlags & WHERE_UNQ_WANTED) != 0 ? 1 : 0;
		if ((pLoop->wsFlags & WHERE_CONSTRAINT) == 0) {
			pLevel->p5 = SQL_STMTSTATUS_FULLSCAN_STEP;
		} else {
			assert(pLevel->p5 == 0);
		}
	} else if (pLoop->wsFlags & WHERE_MULTI_OR) {
		/* Case 5:  Two or more separately indexed terms connected by OR
		 *
		 * Example:
		 *
		 *   CREATE TABLE t1(a,b,c,d);
		 *   CREATE INDEX i1 ON t1(a);
		 *   CREATE INDEX i2 ON t1(b);
		 *   CREATE INDEX i3 ON t1(c);
		 *
		 *   SELECT * FROM t1 WHERE a=5 OR b=7 OR (c=11 AND d=13)
		 *
		 * In the example, there are three indexed terms connected by OR.
		 * In this case, use an ephemeral index to record the primary
		 * keys of the rows we have already seen.
		 */
		WhereClause *pOrWc;	/* The OR-clause broken out into subterms */
		SrcList *pOrTab;	/* Shortened table list or OR-clause generation */
		struct index_def *cov = NULL;	/* Potential covering index (or NULL) */
		int iCovCur = pParse->nTab++;	/* Cursor used for index scans (if any) */

		int regReturn = ++pParse->nMem;	/* Register used with OP_Gosub */
		int cur_row_set = 0;
		int reg_row_set = 0;
		int regPk = 0;	/* Register holding PK */
		int iLoopBody = sqlVdbeMakeLabel(v);	/* Start of loop body */
		int iRetInit;	/* Address of regReturn init */
		int untestedTerms = 0;	/* Some terms not completely tested */
		int ii;		/* Loop counter */
		u16 wctrlFlags;	/* Flags for sub-WHERE clause */
		Expr *pAndExpr = 0;	/* An ".. AND (...)" expression */
		struct space *space = pTabItem->space;
		struct key_def *pk_key_def =
			space_index(space, 0)->def->key_def;
		uint32_t pk_part_count = pk_key_def->part_count;

		pTerm = pLoop->aLTerm[0];
		assert(pTerm != 0);
		assert(pTerm->eOperator & WO_OR);
		assert((pTerm->wtFlags & TERM_ORINFO) != 0);
		pOrWc = &pTerm->u.pOrInfo->wc;
		pLevel->op = OP_Return;
		pLevel->p1 = regReturn;

		/* Set up a new SrcList in pOrTab containing the table being scanned
		 * by this loop in the a[0] slot and all notReady tables in a[1..] slots.
		 * This becomes the SrcList in the recursive call to sqlWhereBegin().
		 */
		if (pWInfo->nLevel > 1) {
			int nNotReady;	/* The number of notReady tables */
			/* Original list of tables */
			struct SrcItem *origSrc;
			nNotReady = pWInfo->nLevel - iLevel - 1;
			pOrTab = sqlStackAllocRaw(sizeof(*pOrTab) + nNotReady *
							 sizeof(pOrTab->a[0]));
			if (pOrTab == 0)
				return notReady;
			pOrTab->nAlloc = (u8) (nNotReady + 1);
			pOrTab->nSrc = pOrTab->nAlloc;
			memcpy(pOrTab->a, pTabItem, sizeof(*pTabItem));
			origSrc = pWInfo->pTabList->a;
			for (k = 1; k <= nNotReady; k++) {
				memcpy(&pOrTab->a[k], &origSrc[pLevel[k].iFrom],
				       sizeof(pOrTab->a[k]));
			}
		} else {
			pOrTab = pWInfo->pTabList;
		}

		/* Create an ephemeral index capable of holding primary keys.
		 *
		 * Also initialize regReturn to contain the address of the instruction
		 * immediately following the OP_Return at the bottom of the loop. This
		 * is required in a few obscure LEFT JOIN cases where control jumps
		 * over the top of the loop into the body of it. In this case the
		 * correct response for the end-of-loop code (the OP_Return) is to
		 * fall through to the next instruction, just as an OP_Next does if
		 * called on an uninitialized cursor.
		 */
		if ((pWInfo->wctrlFlags & WHERE_DUPLICATES_OK) == 0) {
			cur_row_set = pParse->nTab++;
			reg_row_set = ++pParse->nMem;
			struct index_def *index_def = space->index[0]->def;
			struct sql_space_info *info =
				sql_space_info_new_from_index_def(index_def,
								  false);
			if (info == NULL) {
				pParse->is_aborted = true;
				return notReady;
			}
			sqlVdbeAddOp4(v, OP_OpenTEphemeral, reg_row_set,
				      pk_part_count, 0, (char *)info,
				      P4_DYNAMIC);
			sqlVdbeAddOp3(v, OP_IteratorOpen, cur_row_set, 0,
					  reg_row_set);
			regPk = ++pParse->nMem;
		}
		iRetInit = sqlVdbeAddOp2(v, OP_Integer, 0, regReturn);

		/* If the original WHERE clause is z of the form:  (x1 OR x2 OR ...) AND y
		 * Then for every term xN, evaluate as the subexpression: xN AND z
		 * That way, terms in y that are factored into the disjunction will
		 * be picked up by the recursive calls to sqlWhereBegin() below.
		 *
		 * Actually, each subexpression is converted to "xN AND w" where w is
		 * the "interesting" terms of z - terms that did not originate in the
		 * ON or USING clause of a LEFT JOIN, and terms that are usable as
		 * indices.
		 *
		 * This optimization also only applies if the (x1 OR x2 OR ...) term
		 * is not contained in the ON clause of a LEFT JOIN.
		 */
		if (pWC->nTerm > 1) {
			int iTerm;
			for (iTerm = 0; iTerm < pWC->nTerm; iTerm++) {
				Expr *pExpr = pWC->a[iTerm].pExpr;
				if (&pWC->a[iTerm] == pTerm)
					continue;
				if (ExprHasProperty(pExpr, EP_FromJoin))
					continue;
				if ((pWC->a[iTerm].
				     wtFlags & (TERM_VIRTUAL | TERM_CODED)) !=
				    0)
					continue;
				if ((pWC->a[iTerm].eOperator & WO_ALL) == 0)
					continue;
				pExpr = sqlExprDup(pExpr, 0);
				pAndExpr = sql_and_expr_new(pAndExpr, pExpr);
			}
			if (pAndExpr) {
				pAndExpr =
				    sqlPExpr(pParse,
						 TK_AND | TKFLG_DONTFOLD, 0,
						 pAndExpr);
			}
		}

		/* Run a separate WHERE clause for each term of the OR clause.  After
		 * eliminating duplicates from other WHERE clauses, the action for each
		 * sub-WHERE clause is to to invoke the main loop body as a subroutine.
		 */
		wctrlFlags =
		    WHERE_OR_SUBCLAUSE | (pWInfo->
					  wctrlFlags & WHERE_SEEK_TABLE);
		for (ii = 0; ii < pOrWc->nTerm; ii++) {
			WhereTerm *pOrTerm = &pOrWc->a[ii];
			if (pOrTerm->leftCursor == iCur
			    || (pOrTerm->eOperator & WO_AND) != 0) {
				WhereInfo *pSubWInfo;	/* Info for single OR-term scan */
				Expr *pOrExpr = pOrTerm->pExpr;	/* Current OR clause term */
				int jmp1 = 0;	/* Address of jump operation */
				if (pAndExpr
				    && !ExprHasProperty(pOrExpr, EP_FromJoin)) {
					pAndExpr->pLeft = pOrExpr;
					pOrExpr = pAndExpr;
				}
				/* Loop through table entries that match term pOrTerm. */
				WHERETRACE(0xffff,
					   ("Subplan for OR-clause:\n"));
				pSubWInfo =
				    sqlWhereBegin(pParse, pOrTab, pOrExpr,
						      0, 0, wctrlFlags,
						      iCovCur);
				assert(pSubWInfo || pParse->is_aborted);
				if (pSubWInfo) {
					WhereLoop *pSubLoop;
				    	sqlWhereExplainOneScan(pParse,
							       pOrTab,
							       &pSubWInfo->a[0],
							       iLevel,
							       pLevel->iFrom,
							       0);

					/* This is the sub-WHERE clause body.  First skip over
					 * duplicate rows from prior sub-WHERE clauses, and record the
					 * PRIMARY KEY for the current row so that the same
					 * row will be skipped in subsequent sub-WHERE clauses.
					 */
					if ((pWInfo->
					     wctrlFlags & WHERE_DUPLICATES_OK)
					    == 0) {
						int r;
						int iSet =
						    ((ii == pOrWc->nTerm - 1) ? -1 : ii);

						/* Read the PK into an array of temp registers. */
						r = sqlGetTempRange(pParse,
									pk_part_count);
						for (uint32_t iPk = 0;
						     iPk < pk_part_count;
						     iPk++) {
							uint32_t fieldno =
								pk_key_def->parts[iPk].
								fieldno;
							sqlExprCodeGetColumnToReg
								(pParse,
								 space->def,
								 fieldno,
								 iCur,
								 r + iPk);
						}

						/* Check if the temp table already contains this key. If so,
						 * the row has already been included in the result set and
						 * can be ignored (by jumping past the Gosub below). Otherwise,
						 * insert the key into the temp table and proceed with processing
						 * the row.
						 *
						 * Use optimizations: If iSet
						 * is zero, assume that the key cannot already be present in
						 * the temp table. And if iSet is -1, assume that there is no
						 * need to insert the key into the temp table, as it will never
						 * be tested for.
						 */
						if (iSet) {
							jmp1 = sqlVdbeAddOp4Int
								(v, OP_Found,
								 cur_row_set, 0,
								 r,
								 pk_part_count);
						}
						if (iSet >= 0) {
							sqlVdbeAddOp3
								(v, OP_MakeRecord,
								 r, pk_part_count, regPk);
							sqlVdbeAddOp2
								(v, OP_IdxInsert,
								 regPk, reg_row_set);
						}

						/* Release the array of temp registers */
						sqlReleaseTempRange(pParse, r, pk_part_count);
					}

					/* Invoke the main loop body as a subroutine */
					sqlVdbeAddOp2(v, OP_Gosub,
							  regReturn, iLoopBody);

					/* Jump here (skipping the main loop body subroutine) if the
					 * current sub-WHERE row is a duplicate from prior sub-WHEREs.
					 */
					if (jmp1)
						sqlVdbeJumpHere(v, jmp1);

					/* The pSubWInfo->untestedTerms flag means that this OR term
					 * contained one or more AND term from a notReady table.  The
					 * terms from the notReady table could not be tested and will
					 * need to be tested later.
					 */
					if (pSubWInfo->untestedTerms)
						untestedTerms = 1;

					/* If all of the OR-connected terms are optimized using the same
					 * index, and the index is opened using the same cursor number
					 * by each call to sqlWhereBegin() made by this loop, it may
					 * be possible to use that index as a covering index.
					 *
					 * If the call to sqlWhereBegin() above resulted in a scan that
					 * uses an index, and this is either the first OR-connected term
					 * processed or the index is the same as that used by all previous
					 * terms, set cov to the candidate covering index. Otherwise, set
					 * cov to NULL to indicate that no candidate covering index will
					 * be available.
					 */
					pSubLoop = pSubWInfo->a[0].pWLoop;
					assert((pSubLoop->wsFlags & WHERE_AUTO_INDEX) == 0);
					if ((pSubLoop->wsFlags & WHERE_INDEXED) != 0
					    && (ii == 0 || (cov != NULL &&
						pSubLoop->index_def->iid == cov->iid))
					    && (pSubLoop->index_def->iid != 0)) {
						assert(pSubWInfo->a[0].
						       iIdxCur == iCovCur);
						cov = pSubLoop->index_def;
					} else {
						cov = 0;
					}

					/* Finish the loop through table entries that match term pOrTerm. */
					sqlWhereEnd(pSubWInfo);
				}
			}
		}
		pLevel->u.pCovidx = cov;
		if (cov)
			pLevel->iIdxCur = iCovCur;
		if (pAndExpr) {
			pAndExpr->pLeft = 0;
			sql_expr_delete(pAndExpr);
		}
		sqlVdbeChangeP1(v, iRetInit, sqlVdbeCurrentAddr(v));
		sqlVdbeGoto(v, pLevel->addrBrk);
		sqlVdbeResolveLabel(v, iLoopBody);

		if (pWInfo->nLevel > 1)
			sqlStackFree(pOrTab);
		if (!untestedTerms)
			disableTerm(pLevel, pTerm);
	} else

	{
		/* Case 6:  There is no usable index.  We must do a complete
		 *          scan of the entire table.
		 */
		static const u8 aStep[] = { OP_Next, OP_Prev };
		static const u8 aStart[] = { OP_Rewind, OP_Last };
		assert(bRev == 0 || bRev == 1);
		if (pTabItem->fg.isRecursive) {
			/* Tables marked isRecursive have only a single row that is stored in
			 * a pseudo-cursor.  No need to Rewind or Next such cursors.
			 */
			pLevel->op = OP_Noop;
		} else if (pTabItem->fg.isTabFunc &&
			   (pLoop->wsFlags & WHERE_TFUNC_SEEK) != 0) {
			/* One row: the one with the ordinality of the term. */
			if (pTabItem->fg.isCorrelated)
				sql_table_func_emit_open(pParse, pTabItem,
							 iCur);
			WhereTerm *pTerm = pLoop->aLTerm[0];
			int iReg = codeEqualityTerm(pParse, pTerm, pLevel, 0,
						    bRev, ++pParse->nMem);
			sqlVdbeAddOp3(v, OP_TFuncSeek, iCur, addrBrk, iReg);
			pLevel->op = OP_Noop;
			disableTerm(pLevel, pTerm);
		} else if (pTabItem->fg.isTabFunc) {
			if (pTabItem->fg.isCorrelated)
				sql_table_func_emit_open(pParse, pTabItem,
							 iCur);
			pLevel->op = OP_TFuncNext;
			pLevel->p1 = iCur;
			int rewind = sqlVdbeAddOp2(v, OP_TFuncRewind, iCur,
						   addrBrk);
			pLevel->p2 = 1 + rewind;
			pLevel->p5 = SQL_STMTSTATUS_FULLSCAN_STEP;
		} else {
			pLevel->op = aStep[bRev];
			pLevel->p1 = iCur;
			pLevel->p2 =
			    1 + sqlVdbeAddOp2(v, aStart[bRev], iCur,
						  addrBrk);
			pLevel->p5 = SQL_STMTSTATUS_FULLSCAN_STEP;
		}
	}

	/* Insert code to test every subexpression that can be completely
	 * computed using the current set of tables.
	 */
	for (pTerm = pWC->a, j = pWC->nTerm; j > 0; j--, pTerm++) {
		Expr *pE;
		int skipLikeAddr = 0;
		if (pTerm->wtFlags & (TERM_VIRTUAL | TERM_CODED))
			continue;
		if ((pTerm->prereqAll & pLevel->notReady) != 0) {
			pWInfo->untestedTerms = 1;
			continue;
		}
		pE = pTerm->pExpr;
		assert(pE != 0);
		if (pLevel->iLeftJoin && !ExprHasProperty(pE, EP_FromJoin)) {
			continue;
		}
		if (pTerm->wtFlags & TERM_LIKECOND) {
			/* If the TERM_LIKECOND flag is set, that means that the range search
			 * is sufficient to guarantee that the LIKE operator is true, so we
			 * can skip the call to the like(A,B) function.  But this only works
			 * for strings.  So do not skip the call to the function on the pass
			 * that compares BLOBs.
			 */
			continue;
		}
		sqlExprIfFalse(pParse, pE, addrCont, SQL_JUMPIFNULL);
		if (skipLikeAddr)
			sqlVdbeJumpHere(v, skipLikeAddr);
		pTerm->wtFlags |= TERM_CODED;
	}

	/* Insert code to test for implied constraints based on transitivity
	 * of the "==" operator.
	 *
	 * Example: If the WHERE clause contains "t1.a=t2.b" and "t2.b=123"
	 * and we are coding the t1 loop and the t2 loop has not yet coded,
	 * then we cannot use the "t1.a=t2.b" constraint, but we can code
	 * the implied "t1.a=123" constraint.
	 */
	for (pTerm = pWC->a, j = pWC->nTerm; j > 0; j--, pTerm++) {
		Expr *pE, sEAlt;
		WhereTerm *pAlt;
		if (pTerm->wtFlags & (TERM_VIRTUAL | TERM_CODED))
			continue;
		if ((pTerm->eOperator & WO_EQ) == 0)
			continue;
		if ((pTerm->eOperator & WO_EQUIV) == 0)
			continue;
		if (pTerm->leftCursor != iCur)
			continue;
		if (pLevel->iLeftJoin)
			continue;
		pE = pTerm->pExpr;
		assert(!ExprHasProperty(pE, EP_FromJoin));
		assert((pTerm->prereqRight & pLevel->notReady) != 0);
		pAlt =
		    sqlWhereFindTerm(pWC, iCur, pTerm->u.leftColumn,
					 notReady, WO_EQ | WO_IN, 0);
		if (pAlt == 0)
			continue;
		if (pAlt->wtFlags & (TERM_CODED))
			continue;
		sEAlt = *pAlt->pExpr;
		sEAlt.pLeft = pE->pLeft;
		sqlExprIfFalse(pParse, &sEAlt, addrCont, SQL_JUMPIFNULL);
	}

	/* For a LEFT OUTER JOIN, generate code that will record the fact that
	 * at least one row of the right table has matched the left table.
	 */
	if (pLevel->iLeftJoin) {
		pLevel->addrFirst = sqlVdbeCurrentAddr(v);
		sqlVdbeAddOp2(v, OP_Integer, 1, pLevel->iLeftJoin);
		VdbeComment((v, "record LEFT JOIN hit"));
		sqlExprCacheClear(pParse);
		for (pTerm = pWC->a, j = 0; j < pWC->nTerm; j++, pTerm++) {
			if (pTerm->wtFlags & (TERM_VIRTUAL | TERM_CODED))
				continue;
			if ((pTerm->prereqAll & pLevel->notReady) != 0) {
				assert(pWInfo->untestedTerms);
				continue;
			}
			assert(pTerm->pExpr);
			sqlExprIfFalse(pParse, pTerm->pExpr, addrCont,
					   SQL_JUMPIFNULL);
			pTerm->wtFlags |= TERM_CODED;
		}
	}

	return pLevel->notReady;
}
