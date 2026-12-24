/* Copyright (c) 2021 OceanBase and/or its affiliates. All rights reserved.
miniob is licensed under Mulan PSL v2.
You can use this software according to the terms and conditions of the Mulan PSL v2.
You may obtain a copy of Mulan PSL v2 at:
         http://license.coscl.org.cn/MulanPSL2
THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND,
EITHER EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT,
MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
See the Mulan PSL v2 for more details. */

#include "sql/operator/hash_join_physical_operator.h"

HashJoinPhysicalOperator::HashJoinPhysicalOperator(
    std::vector<unique_ptr<Expression>> &&left_exprs, std::vector<unique_ptr<Expression>> &&right_exprs)
    : left_exprs_(std::move(left_exprs)), right_exprs_(std::move(right_exprs))
{}

RC HashJoinPhysicalOperator::open(Trx *trx)
{
  if (children_.size() != 2) {
    LOG_WARN("hash join operator should have 2 children");
    return RC::INTERNAL;
  }

  left_  = children_[0].get();
  right_ = children_[1].get();
  trx_   = trx;

  RC rc = left_->open(trx);
  if (OB_FAIL(rc)) {
    LOG_WARN("failed to open left child operator. rc=%s", strrc(rc));
    return rc;
  }

  // 构建阶段：把左表所有tuple按连接key物化到hash表中
  while (OB_SUCC(rc = left_->next())) {
    Tuple *left_tuple = left_->current_tuple();

    std::vector<Value> key;
    if (!get_key(left_exprs_, *left_tuple, key)) {
      continue;  // key为NULL的tuple不参与等值连接
    }

    ValueListTuple materialized_tuple;
    rc = ValueListTuple::make(*left_tuple, materialized_tuple);
    if (OB_FAIL(rc)) {
      LOG_WARN("failed to materialize left tuple. rc=%s", strrc(rc));
      left_->close();
      return rc;
    }

    hash_table_[key].emplace_back(std::move(materialized_tuple));
  }

  if (rc != RC::RECORD_EOF) {
    LOG_WARN("failed to get tuple from left child operator. rc=%s", strrc(rc));
    left_->close();
    return rc;
  }

  rc = left_->close();
  if (OB_FAIL(rc)) {
    LOG_WARN("failed to close left child operator. rc=%s", strrc(rc));
    return rc;
  }

  rc = right_->open(trx);
  if (OB_FAIL(rc)) {
    LOG_WARN("failed to open right child operator. rc=%s", strrc(rc));
    return rc;
  }
  right_closed_ = false;
  return RC::SUCCESS;
}

RC HashJoinPhysicalOperator::next()
{
  while (true) {
    // 输出当前命中的左表tuple
    if (current_left_tuples_ != nullptr && left_tuple_index_ < current_left_tuples_->size()) {
      joined_tuple_.set_left(&(*current_left_tuples_)[left_tuple_index_++]);
      joined_tuple_.set_right(right_tuple_);
      return RC::SUCCESS;
    }

    // 探测阶段：读取右表下一条tuple
    RC rc = right_->next();
    if (rc != RC::SUCCESS) {
      return rc;
    }

    right_tuple_         = right_->current_tuple();
    current_left_tuples_ = nullptr;
    left_tuple_index_    = 0;

    std::vector<Value> key;
    if (!get_key(right_exprs_, *right_tuple_, key)) {
      continue;  // key为NULL的tuple不参与等值连接
    }

    auto iter = hash_table_.find(key);
    if (iter == hash_table_.end()) {
      continue;
    }

    current_left_tuples_ = &iter->second;
  }
}

RC HashJoinPhysicalOperator::close()
{
  RC rc = RC::SUCCESS;
  if (!right_closed_) {
    rc = right_->close();
    if (OB_FAIL(rc)) {
      LOG_WARN("failed to close right child operator. rc=%s", strrc(rc));
    } else {
      right_closed_ = true;
    }
  }
  return rc;
}

bool HashJoinPhysicalOperator::get_key(
    const std::vector<unique_ptr<Expression>> &exprs, Tuple &tuple, std::vector<Value> &key)
{
  key.clear();
  key.reserve(exprs.size());
  for (const unique_ptr<Expression> &expr : exprs) {
    Value value;
    RC    rc = expr->get_value(tuple, value);
    if (OB_FAIL(rc)) {
      LOG_WARN("failed to get join key value. rc=%s", strrc(rc));
      return false;
    }
    if (value.is_null()) {
      return false;
    }
    key.emplace_back(value);
  }
  return true;
}
