/* Copyright (c) 2021 OceanBase and/or its affiliates. All rights reserved.
miniob is licensed under Mulan PSL v2.
You can use this software according to the terms and conditions of the Mulan PSL v2.
You may obtain a copy of Mulan PSL v2 at:
         http://license.coscl.org.cn/MulanPSL2
THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND,
EITHER EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT,
MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
See the Mulan PSL v2 for more details. */

#include "common/log/log.h"
#include "sql/operator/order_by_physical_operator.h"

OrderByPhysicalOperator::OrderByPhysicalOperator(vector<OrderBySqlNode> &&order_by)
    : order_by_(std::move(order_by))
{}

RC OrderByPhysicalOperator::open(Trx *trx)
{
  rows_.clear();
  next_row_index_ = 0;
  current_tuple_ = nullptr;

  if (children_.size() != 1) {
    LOG_WARN("order by operator requires one child");
    return RC::INTERNAL;
  }

  PhysicalOperator &child = *children_[0];
  RC rc = child.open(trx);
  if (OB_FAIL(rc)) {
    LOG_WARN("failed to open child operator. rc=%s", strrc(rc));
    return rc;
  }

  while (true) {
    rc = child.next();
    if (rc == RC::RECORD_EOF) {
      rc = RC::SUCCESS;
      break;
    }
    if (OB_FAIL(rc)) {
      break;
    }

    Tuple *tuple = child.current_tuple();
    if (tuple == nullptr) {
      rc = RC::INTERNAL;
      break;
    }

    rc = cache_row(*tuple);
    if (OB_FAIL(rc)) {
      break;
    }
  }

  // 所有记录已经物化到缓存，可以关闭子算子。
  RC close_rc = child.close();
  if (OB_SUCC(rc)) {
    rc = close_rc;
  }

  if (OB_FAIL(rc)) {
    LOG_WARN("failed to cache order by rows. rc=%s", strrc(rc));
    rows_.clear();
    return rc;
  }

  return RC::SUCCESS;
}

RC OrderByPhysicalOperator::cache_row(const Tuple &tuple)
{
  SortRow row;
  RC rc = ValueListTuple::make(tuple, row.tuple);
  if (OB_FAIL(rc)) {
    return rc;
  }

  row.sort_keys.reserve(order_by_.size());
  for (const OrderBySqlNode &order_item : order_by_) {
    Value value;
    rc = order_item.expression->get_value(tuple, value);
    if (OB_FAIL(rc)) {
      return rc;
    }

    row.sort_keys.emplace_back(std::move(value));
  }

  rows_.emplace_back(std::move(row));
  return RC::SUCCESS;
}

RC OrderByPhysicalOperator::next()
{
  if (next_row_index_ >= rows_.size()) {
    current_tuple_ = nullptr;
    return RC::RECORD_EOF;
  }

  current_tuple_ = &rows_[next_row_index_++].tuple;
  return RC::SUCCESS;
}

RC OrderByPhysicalOperator::close()
{
  current_tuple_ = nullptr;
  next_row_index_ = 0;
  rows_.clear();
  return RC::SUCCESS;
}

Tuple *OrderByPhysicalOperator::current_tuple()
{
  return current_tuple_;
}

RC OrderByPhysicalOperator::tuple_schema(TupleSchema &schema) const
{
  if (children_.size() != 1) {
    return RC::INTERNAL;
  }
  return children_[0]->tuple_schema(schema);
}
