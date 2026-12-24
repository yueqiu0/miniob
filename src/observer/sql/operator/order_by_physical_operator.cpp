/* Copyright (c) 2021 OceanBase and/or its affiliates. All rights reserved.
miniob is licensed under Mulan PSL v2.
You can use this software according to the terms and conditions of the Mulan PSL v2.
You may obtain a copy of Mulan PSL v2 at:
         http://license.coscl.org.cn/MulanPSL2
THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND,
EITHER EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT,
MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
See the Mulan PSL v2 for more details. */

#include <algorithm>
#include <cmath>

#include "common/log/log.h"
#include "sql/operator/order_by_physical_operator.h"

namespace {

int compare_sort_keys(const Value &left, const Value &right)
{
  if (left.is_null() || right.is_null()) {
    // 升序时 NULL 在前，降序时由比较器反转顺序。
    return static_cast<int>(right.is_null()) - static_cast<int>(left.is_null());
  }

  if (left.attr_type() == AttrType::FLOATS || right.attr_type() == AttrType::FLOATS) {
    // Value::compare 对浮点数采用容差比较，排序需要满足严格弱序。
    const double left_value = left.attr_type() == AttrType::INTS ? static_cast<double>(left.get_int()) : left.get_float();
    const double right_value = right.attr_type() == AttrType::INTS ? static_cast<double>(right.get_int()) : right.get_float();
    if (std::isnan(left_value) || std::isnan(right_value)) {
      return static_cast<int>(std::isnan(left_value)) - static_cast<int>(std::isnan(right_value));
    }
    return (left_value > right_value) - (left_value < right_value);
  }

  if (left.attr_type() == AttrType::BOOLEANS) {
    return static_cast<int>(left.get_boolean()) - static_cast<int>(right.get_boolean());
  }

  return left.compare(right);
}

}  // namespace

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

  for (const OrderBySqlNode &order_item : order_by_) {
    if (order_item.expression == nullptr) {
      LOG_WARN("invalid order by key expression");
      return RC::INVALID_ARGUMENT;
    }
    const AttrType type = order_item.expression->value_type();
    if (type == AttrType::VECTORS || type == AttrType::UNDEFINED) {
      LOG_WARN("unsupported order by key type: %d", static_cast<int>(type));
      return RC::UNSUPPORTED;
    }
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

  std::stable_sort(rows_.begin(), rows_.end(), [this](const SortRow &left, const SortRow &right) {
    for (size_t i = 0; i < order_by_.size(); i++) {
      const int cmp = compare_sort_keys(left.sort_keys[i], right.sort_keys[i]);
      if (cmp != 0) {
        return order_by_[i].asc ? cmp < 0 : cmp > 0;
      }
    }

    // 所有排序键相等时保留原始输入顺序。
    return false;
  });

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

    if (value.attr_type() == AttrType::VECTORS || value.attr_type() == AttrType::UNDEFINED) {
      LOG_WARN("unsupported order by key type: %d", static_cast<int>(value.attr_type()));
      return RC::UNSUPPORTED;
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
