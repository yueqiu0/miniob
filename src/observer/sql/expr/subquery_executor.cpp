/* Copyright (c) 2021 OceanBase and/or its affiliates. All rights reserved.
miniob is licensed under Mulan PSL v2.
You can use this software according to the terms and conditions of the Mulan PSL v2.
You may obtain a copy of Mulan PSL v2 at:
         http://license.coscl.org.cn/MulanPSL2
THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND,
EITHER EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT,
MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
See the Mulan PSL v2 for more details. */

#include "sql/expr/subquery_executor.h"
#include "sql/stmt/select_stmt.h"
#include "sql/optimizer/logical_plan_generator.h"
#include "sql/optimizer/physical_plan_generator.h"
#include "sql/optimizer/rewriter.h"
#include "session/session.h"

// 每次为独立语句副本生成计划，避免复用上一次的扫描和聚合状态。
RC execute_subquery(SelectStmt &stmt, Trx *trx, vector<Value> &values)
{
  LogicalPlanGenerator        logical_plan_generator;
  unique_ptr<LogicalOperator> logical_operator;
  RC rc = logical_plan_generator.create(&stmt, logical_operator);
  if (OB_FAIL(rc)) {
    LOG_WARN("failed to create subquery logical plan. rc=%s", strrc(rc));
    return rc;
  }

  Rewriter rewriter;
  bool     change_made = false;
  do {
    change_made = false;
    rc          = rewriter.rewrite(logical_operator, change_made);
    if (OB_FAIL(rc)) {
      LOG_WARN("failed to rewrite subquery logical plan. rc=%s", strrc(rc));
      return rc;
    }
  } while (change_made);

  PhysicalPlanGenerator        physical_plan_generator;
  unique_ptr<PhysicalOperator> physical_operator;
  Session                      session;
  rc = physical_plan_generator.create(*logical_operator, physical_operator, &session);
  if (OB_FAIL(rc)) {
    LOG_WARN("failed to create subquery physical plan. rc=%s", strrc(rc));
    return rc;
  }

  rc = physical_operator->open(trx);
  while (OB_SUCC(rc)) {
    rc = physical_operator->next();
    if (OB_FAIL(rc)) {
      break;
    }

    Value value;
    rc = physical_operator->current_tuple()->cell_at(0, value);
    if (OB_FAIL(rc)) {
      LOG_WARN("failed to get subquery result value. rc=%s", strrc(rc));
      break;
    }
    values.emplace_back(value);
  }
  if (rc == RC::RECORD_EOF) {
    rc = RC::SUCCESS;
  }

  RC close_rc = physical_operator->close();
  if (OB_SUCC(rc)) {
    rc = close_rc;
  }
  return rc;
}
