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
#include "sql/expr/subquery_executor.h"
#include "session/session.h"
#include "storage/trx/trx.h"

using namespace std;
using namespace common;

// 计划生成会移动表达式，关联查询每次执行前复制已绑定的语句。
unique_ptr<SelectStmt> SelectStmt::clone() const
{
  auto stmt = make_unique<SelectStmt>();
  stmt->tables_ = tables_;
  stmt->correlated_ = correlated_;
  auto copy_list = [](const auto &source, auto &target) {
    for (const auto &expr : source) {
      auto copy = expr->copy();
      copy->set_name(expr->name());
      target.emplace_back(std::move(copy));
    }
  };
  copy_list(query_expressions_, stmt->query_expressions_);
  copy_list(filter_expressions_, stmt->filter_expressions_);
  copy_list(group_by_, stmt->group_by_);
  for (const OrderBySqlNode &order_item : order_by_) {
    auto expression = order_item.expression->copy();
    expression->set_name(order_item.expression->name());
    stmt->order_by_.push_back({std::move(expression), order_item.asc});
  }
  return stmt;
}

namespace {
/**
 * @brief 把 IN/NOT IN 子查询改写为等值/不等值比较的OR/AND组合
 * @details 集合中值为NULL时，对应的比较结果为NULL(NOT IN时所有比较都不成立)，
 * 由ConjunctionExpr的三值逻辑自然得到IN/NOT IN对NULL的语义。
 */
RC rewrite_in_subquery(ComparisonExpr *cmp_expr, unique_ptr<Expression> &expr, const vector<Value> &values)
{
  const bool is_in = cmp_expr->comp() == CompOp::IN_OP;
  if (values.empty()) {
    // IN空集合结果为false，NOT IN空集合结果为true
    expr = make_unique<ValueExpr>(Value(!is_in));
    return RC::SUCCESS;
  }

  vector<unique_ptr<Expression>> children;
  for (const Value &value : values) {
    children.emplace_back(new ComparisonExpr(
        is_in ? CompOp::EQUAL_TO : CompOp::NOT_EQUAL, cmp_expr->left()->copy(), make_unique<ValueExpr>(value)));
  }
  expr = make_unique<ConjunctionExpr>(is_in ? ConjunctionExpr::Type::OR : ConjunctionExpr::Type::AND, children);
  return RC::SUCCESS;
}

// 递归绑定两侧子查询，仅将不依赖外层行的结果提前改写为常量。
RC resolve_subquery_expression(Db *db, BinderContext &context, unique_ptr<Expression> &expr)
{
  if (expr->type() != ExprType::COMPARISON) {
    return RC::SUCCESS;
  }
  auto *cmp_expr = static_cast<ComparisonExpr *>(expr.get());
  for (auto *side : {&cmp_expr->left(), &cmp_expr->right()}) {
    if ((*side)->type() != ExprType::SUBQUERY) {
      continue;
    }
    auto *subquery = static_cast<SubqueryExpr *>(side->get());
    Stmt *raw = nullptr;
    RC rc = SelectStmt::create(db, subquery->sql_node()->selection, raw, &context);
    if (rc != RC::SUCCESS) {
      return rc;
    }
    shared_ptr<SelectStmt> stmt(static_cast<SelectStmt *>(raw));
    if (stmt->query_expressions().size() != 1) {
      return RC::INVALID_ARGUMENT;
    }
    if (stmt->correlated()) {
      subquery->bind(std::move(stmt), context.row());
      continue;
    }

    vector<Value> values;
    Trx *trx = db->trx_kit().create_trx(db->log_handler());
    rc = trx->start_if_need();
    if (rc == RC::SUCCESS) {
      rc = execute_subquery(*stmt, trx, values);
    }
    db->trx_kit().destroy_trx(trx);
    if (rc != RC::SUCCESS) {
      return rc;
    }
    if (cmp_expr->comp() == IN_OP || cmp_expr->comp() == NOT_IN_OP) {
      return rewrite_in_subquery(cmp_expr, expr, values);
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

RC SelectStmt::create(Db *db, SelectSqlNode &select_sql, Stmt *&stmt, BinderContext *parent)
{
  if (nullptr == db) {
    LOG_WARN("invalid argument. db is null");
    return RC::INVALID_ARGUMENT;
  }

  BinderContext binder_context(parent);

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
    RC rc = resolve_subquery_expression(db, binder_context, expression);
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

  select_stmt->correlated_ = binder_context.correlated();
  select_stmt->tables_.swap(tables);
  select_stmt->query_expressions_.swap(bound_expressions);
  select_stmt->filter_expressions_.swap(filter_expressions);
  select_stmt->group_by_.swap(group_by_expressions);
  select_stmt->order_by_.swap(order_by_expressions);
  stmt                      = select_stmt;
  return RC::SUCCESS;
}
