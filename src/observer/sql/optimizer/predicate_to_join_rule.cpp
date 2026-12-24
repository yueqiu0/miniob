/* Copyright (c) 2021 OceanBase and/or its affiliates. All rights reserved.
miniob is licensed under Mulan PSL v2.
You can use this software according to the terms and conditions of the Mulan PSL v2.
You may obtain a copy of Mulan PSL v2 at:
         http://license.coscl.org.cn/MulanPSL2
THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND,
EITHER EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT,
MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
See the Mulan PSL v2 for more details. */

#include "sql/optimizer/predicate_to_join_rule.h"

#include "common/log/log.h"
#include "sql/expr/expression.h"
#include "sql/operator/join_logical_operator.h"
#include "sql/operator/logical_operator.h"
#include "sql/operator/table_get_logical_operator.h"
#include "storage/table/table.h"

namespace {

/// 判断两个表达式结构是否相同。ComparisonExpr没有实现equal()，这里单独实现，
/// 用于避免rewrite反复执行时重复添加join谓词
bool join_expr_equals(Expression *left, Expression *right)
{
  if (left->type() != right->type()) {
    return false;
  }

  switch (left->type()) {
    case ExprType::FIELD: {
      FieldExpr *left_field  = static_cast<FieldExpr *>(left);
      FieldExpr *right_field = static_cast<FieldExpr *>(right);
      return 0 == strcmp(left_field->table_name(), right_field->table_name()) &&
             0 == strcmp(left_field->field_name(), right_field->field_name());
    }
    case ExprType::CAST: {
      CastExpr *left_cast  = static_cast<CastExpr *>(left);
      CastExpr *right_cast = static_cast<CastExpr *>(right);
      return left_cast->value_type() == right_cast->value_type() &&
             join_expr_equals(left_cast->child().get(), right_cast->child().get());
    }
    case ExprType::COMPARISON: {
      ComparisonExpr *left_cmp  = static_cast<ComparisonExpr *>(left);
      ComparisonExpr *right_cmp = static_cast<ComparisonExpr *>(right);
      return left_cmp->comp() == right_cmp->comp() &&
             join_expr_equals(left_cmp->left().get(), right_cmp->left().get()) &&
             join_expr_equals(left_cmp->right().get(), right_cmp->right().get());
    }
    default:
      return false;
  }
}

}  // namespace

RC PredicateToJoinRewriter::rewrite(unique_ptr<LogicalOperator> &oper, bool &change_made)
{
  RC rc = RC::SUCCESS;
  if (oper->type() != LogicalOperatorType::PREDICATE) {
    return rc;
  }

  if (oper->children().size() != 1) {
    return rc;
  }

  unique_ptr<LogicalOperator> &child_oper = oper->children().front();
  if (child_oper->type() != LogicalOperatorType::JOIN) {
    return rc;
  }

  // 展开谓词中AND连接的叶子表达式
  vector<Expression *> leaf_exprs;
  for (unique_ptr<Expression> &expr : oper->expressions()) {
    if (expr->type() == ExprType::CONJUNCTION) {
      ConjunctionExpr *conjunction_expr = static_cast<ConjunctionExpr *>(expr.get());
      if (conjunction_expr->conjunction_type() != ConjunctionExpr::Type::AND) {
        continue;
      }
      for (unique_ptr<Expression> &child_expr : conjunction_expr->children()) {
        leaf_exprs.emplace_back(child_expr.get());
      }
    } else {
      leaf_exprs.emplace_back(expr.get());
    }
  }

  for (Expression *expr : leaf_exprs) {
    if (expr->type() != ExprType::COMPARISON) {
      continue;
    }

    ComparisonExpr *cmp_expr = static_cast<ComparisonExpr *>(expr);
    if (cmp_expr->comp() != CompOp::EQUAL_TO) {
      continue;
    }

    string left_table;
    string right_table;
    if (!get_expr_table(cmp_expr->left().get(), left_table) || !get_expr_table(cmp_expr->right().get(), right_table)) {
      continue;
    }

    pushdown_to_join(expr, child_oper.get(), change_made);
  }
  return rc;
}

void PredicateToJoinRewriter::pushdown_to_join(Expression *expr, LogicalOperator *join_oper, bool &change_made)
{
  JoinLogicalOperator *join   = static_cast<JoinLogicalOperator *>(join_oper);
  ComparisonExpr      *cmp    = static_cast<ComparisonExpr *>(expr);
  string               left_table;
  string               right_table;
  if (!get_expr_table(cmp->left().get(), left_table) || !get_expr_table(cmp->right().get(), right_table)) {
    return;
  }

  std::unordered_set<std::string> left_tables;
  std::unordered_set<std::string> right_tables;
  collect_tables(join->children()[0].get(), left_tables);
  collect_tables(join->children()[1].get(), right_tables);

  bool left_in_left   = left_tables.count(left_table) > 0;
  bool right_in_left  = left_tables.count(right_table) > 0;
  bool left_in_right  = right_tables.count(left_table) > 0;
  bool right_in_right = right_tables.count(right_table) > 0;

  if ((left_in_left && right_in_right) || (left_in_right && right_in_left)) {
    // 条件属于当前join。rewrite会反复执行到不动点，避免重复添加
    for (unique_ptr<Expression> &predicate : join->get_join_predicates()) {
      if (join_expr_equals(predicate.get(), expr)) {
        return;
      }
    }
    join->add_join_predicate(expr->copy());
    change_made = true;
  } else if (left_in_left && right_in_left && join->children()[0]->type() == LogicalOperatorType::JOIN) {
    pushdown_to_join(expr, join->children()[0].get(), change_made);
  } else if (left_in_right && right_in_right && join->children()[1]->type() == LogicalOperatorType::JOIN) {
    pushdown_to_join(expr, join->children()[1].get(), change_made);
  }
}

void PredicateToJoinRewriter::collect_tables(LogicalOperator *oper, std::unordered_set<std::string> &tables)
{
  if (oper->type() == LogicalOperatorType::TABLE_GET) {
    tables.insert(static_cast<TableGetLogicalOperator *>(oper)->table()->name());
    return;
  }

  for (unique_ptr<LogicalOperator> &child_oper : oper->children()) {
    collect_tables(child_oper.get(), tables);
  }
}

bool PredicateToJoinRewriter::get_expr_table(Expression *expr, std::string &table_name)
{
  if (expr->type() == ExprType::FIELD) {
    table_name = static_cast<FieldExpr *>(expr)->table_name();
    return true;
  }

  if (expr->type() == ExprType::CAST) {
    return get_expr_table(static_cast<CastExpr *>(expr)->child().get(), table_name);
  }

  return false;
}
