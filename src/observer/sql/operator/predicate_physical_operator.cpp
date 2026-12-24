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
// Created by WangYunlai on 2022/6/27.
//

#include "sql/operator/predicate_physical_operator.h"
#include "common/log/log.h"
#include "sql/stmt/filter_stmt.h"
#include "sql/expr/expression_iterator.h"
#include "storage/field/field.h"
#include "storage/record/record.h"

PredicatePhysicalOperator::PredicatePhysicalOperator(std::unique_ptr<Expression> expr) : expression_(std::move(expr))
{
  const AttrType type = expression_->value_type();
  ASSERT(type == AttrType::BOOLEANS || type == AttrType::NULLS, "predicate's expression should be BOOLEAN or NULL");
}

// 将当前事务传给谓词中所有子查询，包括类型转换下的子查询。
static RC bind_subquery_trx(Expression &expr, Trx *trx, bool &has_subquery)
{
  if (expr.type() == ExprType::SUBQUERY) {
    has_subquery = true;
    static_cast<SubqueryExpr &>(expr).set_trx(trx);
    return RC::SUCCESS;
  }
  return ExpressionIterator::iterate_child_expr(expr, [trx, &has_subquery](unique_ptr<Expression> &child) {
    return bind_subquery_trx(*child, trx, has_subquery);
  });
}

RC PredicatePhysicalOperator::open(Trx *trx)
{
  if (children_.size() != 1) {
    LOG_WARN("predicate operator must has one child");
    return RC::INTERNAL;
  }

  materialize_ = false;
  RC rc = bind_subquery_trx(*expression_, trx, materialize_);
  if (rc != RC::SUCCESS) {
    return rc;
  }
  rc = children_[0]->open(trx);
  if (rc != RC::SUCCESS) {
    return rc;
  }
  child_open_ = true;
  if (!materialize_) {
    return RC::SUCCESS;
  }

  // 发送表头前检查所有关联结果，避免标量子查询返回多行时中断连接。
  cursor_ = 0;
  matches_.clear();
  while ((rc = next_match()) == RC::SUCCESS) {
    auto row = make_unique<ValueListTuple>();
    rc = ValueListTuple::make(*children_[0]->current_tuple(), *row);
    if (rc != RC::SUCCESS) {
      close();
      return rc;
    }
    matches_.push_back(std::move(row));
  }
  if (rc == RC::RECORD_EOF) {
    return RC::SUCCESS;
  }
  close();
  return rc;
}

RC PredicatePhysicalOperator::next()
{
  if (!materialize_) {
    return next_match();
  }
  if (cursor_ >= matches_.size()) {
    return RC::RECORD_EOF;
  }
  ++cursor_;
  return RC::SUCCESS;
}

RC PredicatePhysicalOperator::next_match()
{
  RC                rc   = RC::SUCCESS;
  PhysicalOperator *oper = children_.front().get();

  while (RC::SUCCESS == (rc = oper->next())) {
    Tuple *tuple = oper->current_tuple();
    if (nullptr == tuple) {
      rc = RC::INTERNAL;
      LOG_WARN("failed to get tuple from operator");
      break;
    }

    Value value;
    rc = expression_->get_value(*tuple, value);
    if (rc != RC::SUCCESS) {
      return rc;
    }

    if (!value.is_null() && value.get_boolean()) {
      return rc;
    }
  }
  return rc;
}

RC PredicatePhysicalOperator::close()
{
  matches_.clear();
  cursor_ = 0;
  if (child_open_) {
    child_open_ = false;
    return children_[0]->close();
  }
  return RC::SUCCESS;
}

Tuple *PredicatePhysicalOperator::current_tuple()
{
  if (!materialize_) {
    return children_[0]->current_tuple();
  }
  return cursor_ == 0 ? nullptr : matches_[cursor_ - 1].get();
}

RC PredicatePhysicalOperator::tuple_schema(TupleSchema &schema) const
{
  return children_[0]->tuple_schema(schema);
}
