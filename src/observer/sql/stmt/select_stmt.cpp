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
// Created by Wangyunlai on 2022/6/6.
//

#include "sql/stmt/select_stmt.h"
#include "common/lang/string.h"
#include "common/log/log.h"
#include "storage/db/db.h"
#include "storage/table/table.h"
#include "sql/parser/expression_binder.h"
#include "sql/stmt/stmt.h"
#include "sql/optimizer/logical_plan_generator.h"
#include "sql/optimizer/physical_plan_generator.h"
#include "sql/optimizer/rewriter.h"
#include "session/session.h"
#include "storage/trx/trx.h"

using namespace std;
using namespace common;

namespace {

/**
 * @brief 执行子查询并收集其单列结果
 * @details 简单子查询不与主查询关联，可以在resolver阶段直接执行。
 * 子查询中可以再嵌套子查询，通过SelectStmt::create递归处理。
 */
RC execute_subquery(Db *db, ParsedSqlNode *sql_node, vector<Value> &values)
{
  if (sql_node->flag != SCF_SELECT) {
    LOG_WARN("subquery is not a select statement");
    return RC::INVALID_ARGUMENT;
  }

  Stmt *stmt = nullptr;
  RC     rc = Stmt::create_stmt(db, *sql_node, stmt);
  if (OB_FAIL(rc)) {
    LOG_WARN("failed to create subquery stmt. rc=%s", strrc(rc));
    return rc;
  }
  unique_ptr<Stmt> stmt_guard(stmt);

  SelectStmt *select_stmt = static_cast<SelectStmt *>(stmt);
  if (select_stmt->query_expressions().size() != 1) {
    LOG_WARN("subquery should return only one column");
    return RC::INVALID_ARGUMENT;
  }

  LogicalPlanGenerator        logical_plan_generator;
  unique_ptr<LogicalOperator> logical_operator;
  rc = logical_plan_generator.create(stmt, logical_operator);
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

  Trx *trx = db->trx_kit().create_trx(db->log_handler());
  trx->start_if_need();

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
  db->trx_kit().destroy_trx(trx);
  if (OB_SUCC(rc)) {
    rc = close_rc;
  }
  return rc;
}

/**
 * @brief 把 IN/NOT IN 子查询改写为等值/不等值比较的OR/AND组合
 * @details 集合中值为NULL时，对应的比较结果为NULL(NOT IN时所有比较都不成立)，
 * 由ConjunctionExpr的三值逻辑自然得到IN/NOT IN对NULL的语义。
 */
RC rewrite_in_subquery(Db *db, ComparisonExpr *cmp_expr, unique_ptr<Expression> &expr)
{
  vector<Value> values;
  RC rc = execute_subquery(db, static_cast<SubqueryExpr *>(cmp_expr->right().get())->sql_node(), values);
  if (OB_FAIL(rc)) {
    return rc;
  }

  const bool is_in = cmp_expr->comp() == CompOp::IN_OP;
  if (values.empty()) {
    // IN空集合结果为false，NOT IN空集合结果为true
    expr = make_unique<ValueExpr>(Value(!is_in));
    return RC::SUCCESS;
  }

  vector<unique_ptr<Expression>> children;
  for (Value &value : values) {
    children.emplace_back(new ComparisonExpr(
        is_in ? CompOp::EQUAL_TO : CompOp::NOT_EQUAL, cmp_expr->left()->copy(), make_unique<ValueExpr>(value)));
  }
  expr = make_unique<ConjunctionExpr>(is_in ? ConjunctionExpr::Type::OR : ConjunctionExpr::Type::AND, children);
  return RC::SUCCESS;
}

/// 解析条件表达式中的子查询：执行子查询并把表达式改写为常量相关的表达式
RC resolve_subquery_expression(Db *db, unique_ptr<Expression> &expr)
{
  if (expr->type() != ExprType::COMPARISON) {
    return RC::SUCCESS;
  }

  ComparisonExpr *cmp_expr         = static_cast<ComparisonExpr *>(expr.get());
  bool            left_is_subquery = cmp_expr->left()->type() == ExprType::SUBQUERY;
  if (cmp_expr->comp() == CompOp::IN_OP || cmp_expr->comp() == CompOp::NOT_IN_OP) {
    // IN/NOT IN 右侧一定是子查询
    return rewrite_in_subquery(db, cmp_expr, expr);
  }

  bool right_is_subquery = cmp_expr->right()->type() == ExprType::SUBQUERY;
  if (!left_is_subquery && !right_is_subquery) {
    return RC::SUCCESS;
  }

  // 与子查询结果做比较运算，左右两侧都可能出现子查询
  for (unique_ptr<Expression> *side : {&cmp_expr->left(), &cmp_expr->right()}) {
    if ((*side)->type() != ExprType::SUBQUERY) {
      continue;
    }

    vector<Value> values;
    RC rc = execute_subquery(db, static_cast<SubqueryExpr *>(side->get())->sql_node(), values);
    if (OB_FAIL(rc)) {
      return rc;
    }

    if (values.size() > 1) {
      LOG_WARN("subquery returns more than 1 row");
      return RC::INVALID_ARGUMENT;
    }

    // 子查询没有结果时与NULL比较
    Value value;
    value.set_null();
    if (!values.empty()) {
      value = values[0];
    }
    *side = make_unique<ValueExpr>(value);
  }
  return RC::SUCCESS;
}

}  // namespace

RC SelectStmt::create(Db *db, SelectSqlNode &select_sql, Stmt *&stmt)
{
  if (nullptr == db) {
    LOG_WARN("invalid argument. db is null");
    return RC::INVALID_ARGUMENT;
  }

  BinderContext binder_context;

  // collect tables in `from` statement
  vector<Table *> tables;
  for (size_t i = 0; i < select_sql.relations.size(); i++) {
    const char *table_name = select_sql.relations[i].c_str();
    if (nullptr == table_name) {
      LOG_WARN("invalid argument. relation name is null. index=%d", i);
      return RC::INVALID_ARGUMENT;
    }

    Table *table = db->find_table(table_name);
    if (nullptr == table) {
      LOG_WARN("no such table. db=%s, table_name=%s", db->name(), table_name);
      return RC::SCHEMA_TABLE_NOT_EXIST;
    }

    binder_context.add_table(table);
    tables.push_back(table);
  }

  // collect query fields in `select` statement
  vector<unique_ptr<Expression>> bound_expressions;
  ExpressionBinder expression_binder(binder_context);
  
  for (unique_ptr<Expression> &expression : select_sql.expressions) {
    RC rc = expression_binder.bind_expression(expression, bound_expressions);
    if (OB_FAIL(rc)) {
      LOG_INFO("bind expression failed. rc=%s", strrc(rc));
      return rc;
    }
  }

  vector<unique_ptr<Expression>> group_by_expressions;
  for (unique_ptr<Expression> &expression : select_sql.group_by) {
    RC rc = expression_binder.bind_expression(expression, group_by_expressions);
    if (OB_FAIL(rc)) {
      LOG_INFO("bind expression failed. rc=%s", strrc(rc));
      return rc;
    }
  }

  // bind expressions in `order by` statement
  vector<OrderBySqlNode> order_by_expressions;
  for (OrderBySqlNode &order_item : select_sql.order_by) {
    if (order_item.expression == nullptr || order_item.expression->type() == ExprType::STAR) {
      LOG_WARN("invalid order by expression");
      return RC::INVALID_ARGUMENT;
    }

    vector<unique_ptr<Expression>> bound_order_expressions;
    RC rc = expression_binder.bind_expression(order_item.expression, bound_order_expressions);
    if (OB_FAIL(rc)) {
      LOG_INFO("bind order by expression failed. rc=%s", strrc(rc));
      return rc;
    }

    if (bound_order_expressions.size() != 1) {
      LOG_WARN("order by item must bind to exactly one expression");
      return RC::INVALID_ARGUMENT;
    }

    order_by_expressions.push_back({std::move(bound_order_expressions.front()), order_item.asc});
  }

  // bind expressions in `where` statement
  // 先解析子查询：执行子查询并把IN/比较运算改写为常量相关的表达式
  vector<unique_ptr<Expression>> filter_expressions;
  for (unique_ptr<Expression> &expression : select_sql.conditions) {
    RC rc = resolve_subquery_expression(db, expression);
    if (OB_FAIL(rc)) {
      LOG_WARN("failed to resolve subquery expression. rc=%s", strrc(rc));
      return rc;
    }
  }

  for (unique_ptr<Expression> &expression : select_sql.conditions) {
    RC rc = expression_binder.bind_expression(expression, filter_expressions);
    if (OB_FAIL(rc)) {
      LOG_INFO("bind expression failed. rc=%s", strrc(rc));
      return rc;
    }
  }

  // everything alright
  SelectStmt *select_stmt = new SelectStmt();

  select_stmt->tables_.swap(tables);
  select_stmt->query_expressions_.swap(bound_expressions);
  select_stmt->filter_expressions_.swap(filter_expressions);
  select_stmt->group_by_.swap(group_by_expressions);
  select_stmt->order_by_.swap(order_by_expressions);
  stmt                      = select_stmt;
  return RC::SUCCESS;
}
