/* Copyright (c) 2021 OceanBase and/or its affiliates. All rights reserved.
miniob is licensed under Mulan PSL v2.
You can use this software according to the terms and conditions of the Mulan PSL v2.
You may obtain a copy of Mulan PSL v2 at:
         http://license.coscl.org.cn/MulanPSL2
THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND,
EITHER EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT,
MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
See the Mulan PSL v2 for more details. */

//
// Created by Longda on 2021/4/13.
//

#include <string.h>

#include "optimize_stage.h"

#include "common/conf/ini.h"
#include "common/io/io.h"
#include "common/lang/string.h"
#include "common/log/log.h"
#include "event/session_event.h"
#include "event/sql_event.h"
#include "sql/operator/logical_operator.h"
#include "sql/operator/table_get_logical_operator.h"
#include "sql/expr/expression.h"
#include "sql/expr/expression_iterator.h"
#include "sql/stmt/stmt.h"
#include "sql/optimizer/cascade/optimizer.h"
#include "sql/optimizer/optimizer_utils.h"

using namespace std;
using namespace common;

static bool contains_order_by(LogicalOperator &oper)
{
  if (oper.type() == LogicalOperatorType::ORDER_BY) {
    return true;
  }
  for (const auto &child : oper.children()) {
    if (contains_order_by(*child)) {
      return true;
    }
  }
  return false;
}

static bool reads_null_bitmap(LogicalOperator &oper)
{
  if (oper.type() == LogicalOperatorType::TABLE_GET) {
    return static_cast<TableGetLogicalOperator &>(oper).table()->table_meta().has_null_bitmap();
  }
  for (const auto &child : oper.children()) {
    if (reads_null_bitmap(*child)) {
      return true;
    }
  }
  return false;
}

static bool expression_contains_null(Expression *expr)
{
  if (nullptr == expr) {
    return false;
  }
  if (expr->type() == ExprType::VALUE) {
    return static_cast<ValueExpr *>(expr)->get_value().is_null();
  }

  bool contains_null = false;
  function<RC(unique_ptr<Expression> &)> checker = [&contains_null](unique_ptr<Expression> &child) -> RC {
    if (expression_contains_null(child.get())) {
      contains_null = true;
    }
    return RC::SUCCESS;
  };
  ExpressionIterator::iterate_child_expr(*expr, checker);
  return contains_null;
}

RC OptimizeStage::handle_request(SQLStageEvent *sql_event)
{
  unique_ptr<LogicalOperator> logical_operator;

  RC rc = create_logical_plan(sql_event, logical_operator);
  if (rc != RC::SUCCESS) {
    if (rc != RC::UNIMPLEMENTED) {
      LOG_WARN("failed to create logical plan. rc=%s", strrc(rc));
    }
    return rc;
  }

  ASSERT(logical_operator, "logical operator is null");

  // TODO: unify the RBO and CBO
  rc = rewrite(logical_operator);
  if (rc != RC::SUCCESS) {
    LOG_WARN("failed to rewrite plan. rc=%s", strrc(rc));
    return rc;
  }

  // TODO: better way
  logical_operator->generate_general_child();
  Optimizer optimizer;
  // TODO: error handle
  unique_ptr<PhysicalOperator> physical_operator;
  if (sql_event->session_event()->session()->use_cascade() && !contains_order_by(*logical_operator)) {
    physical_operator = optimizer.optimize(logical_operator.get());
    if (!physical_operator) {
      rc = RC::INTERNAL;
      LOG_WARN("failed to optimize logical plan. rc=%s", strrc(rc));
      return rc;
    }
    string phys_plan_str = OptimizerUtils::dump_physical_plan(physical_operator);

    LOG_INFO("cascade physical plan:\n%s", phys_plan_str.c_str());
  } else {
    rc = generate_physical_plan(logical_operator, physical_operator, *sql_event);
    if (rc != RC::SUCCESS) {
      LOG_WARN("failed to generate physical plan. rc=%s", strrc(rc));
      return rc;
    }
  }

  sql_event->set_operator(std::move(physical_operator));

  return rc;
}

RC OptimizeStage::optimize(unique_ptr<LogicalOperator> &oper)
{
  // do nothing
  return RC::SUCCESS;
}

RC OptimizeStage::generate_physical_plan(
    unique_ptr<LogicalOperator> &logical_operator, unique_ptr<PhysicalOperator> &physical_operator, SQLStageEvent &event)
{
  RC rc = RC::SUCCESS;
  Session *session = event.session_event()->session();
  bool uses_null_predicate = false;
  if (event.sql_node()->flag == SCF_SELECT) {
    for (unique_ptr<Expression> &expr : event.sql_node()->selection.conditions) {
      uses_null_predicate |= expression_contains_null(expr.get());
    }
  }
  if (session->get_execution_mode() == ExecutionMode::CHUNK_ITERATOR &&
      LogicalOperator::can_generate_vectorized_operator(logical_operator->type()) &&
      !contains_order_by(*logical_operator) && !uses_null_predicate && !reads_null_bitmap(*logical_operator)) {
    LOG_TRACE("use chunk iterator");
    session->set_used_chunk_mode(true);
    rc    = physical_plan_generator_.create_vec(*logical_operator, physical_operator, session);
  } else {
    LOG_TRACE("use tuple iterator");
    session->set_used_chunk_mode(false);
    rc = physical_plan_generator_.create(*logical_operator, physical_operator, session);
  }
  if (rc != RC::SUCCESS) {
    LOG_WARN("failed to create physical operator. rc=%s", strrc(rc));
  }
  return rc;
}

RC OptimizeStage::rewrite(unique_ptr<LogicalOperator> &logical_operator)
{
  RC rc = RC::SUCCESS;

  bool change_made = false;
  do {
    change_made = false;
    rc          = rewriter_.rewrite(logical_operator, change_made);
    if (rc != RC::SUCCESS) {
      LOG_WARN("failed to do expression rewrite on logical plan. rc=%s", strrc(rc));
      return rc;
    }
  } while (change_made);

  return rc;
}

RC OptimizeStage::create_logical_plan(SQLStageEvent *sql_event, unique_ptr<LogicalOperator> &logical_operator)
{
  Stmt *stmt = sql_event->stmt();
  if (nullptr == stmt) {
    return RC::UNIMPLEMENTED;
  }

  return logical_plan_generator_.create(stmt, logical_operator);
}
