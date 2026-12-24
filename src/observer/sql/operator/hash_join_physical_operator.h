/* Copyright (c) 2021 OceanBase and/or its affiliates. All rights reserved.
miniob is licensed under Mulan PSL v2.
You can use this software according to the terms and conditions of the Mulan PSL v2.
You may obtain a copy of Mulan PSL v2 at:
         http://license.coscl.org.cn/MulanPSL2
THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND,
EITHER EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT,
MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
See the Mulan PSL v2 for more details. */

#pragma once

#include <unordered_map>

#include "sql/operator/physical_operator.h"
#include "sql/expr/expression.h"
#include "sql/parser/parse.h"

/**
 * @brief Hash Join 算子
 * @ingroup PhysicalOperator
 * @details 等值连接算子。open阶段把左表(构建侧)所有tuple按连接key物化到hash表中，
 * 之后逐条读取右表(探测侧)tuple，在hash表中查找匹配的左表tuple。
 * 数据量较大时比NestedLoopJoin更高效。
 */
class HashJoinPhysicalOperator : public PhysicalOperator
{
public:
  HashJoinPhysicalOperator(
      std::vector<unique_ptr<Expression>> &&left_exprs, std::vector<unique_ptr<Expression>> &&right_exprs);
  virtual ~HashJoinPhysicalOperator() = default;

  PhysicalOperatorType type() const override { return PhysicalOperatorType::HASH_JOIN; }

  OpType get_op_type() const override { return OpType::INNERHASHJOIN; }

  RC open(Trx *trx) override;
  RC next() override;
  RC close() override;

  Tuple *current_tuple() override { return &joined_tuple_; }

private:
  /// 计算连接key。计算失败或key中包含NULL时返回false（NULL不参与等值匹配）
  bool get_key(const std::vector<unique_ptr<Expression>> &exprs, Tuple &tuple, std::vector<Value> &key);

private:
  struct JoinKeyHash
  {
    size_t operator()(const std::vector<Value> &key) const
    {
      size_t hash_value = 0;
      for (const Value &value : key) {
        size_t value_hash = std::hash<int>()(static_cast<int>(value.attr_type()));
        const char *data = value.data();
        const int   len  = value.length();
        if (data != nullptr && len > 0) {
          for (int i = 0; i < len; i++) {
            value_hash = value_hash * 131 + static_cast<unsigned char>(data[i]);
          }
        }
        hash_value ^= value_hash + 0x9e3779b9 + (hash_value << 6) + (hash_value >> 2);
      }
      return hash_value;
    }
  };

  struct JoinKeyEqual
  {
    bool operator()(const std::vector<Value> &left, const std::vector<Value> &right) const
    {
      if (left.size() != right.size()) {
        return false;
      }
      for (size_t i = 0; i < left.size(); i++) {
        if (left[i].compare(right[i]) != 0) {
          return false;
        }
      }
      return true;
    }
  };

private:
  PhysicalOperator *left_  = nullptr;
  PhysicalOperator *right_ = nullptr;
  Trx              *trx_   = nullptr;

  std::vector<unique_ptr<Expression>> left_exprs_;   ///< 左表(构建侧)连接key表达式
  std::vector<unique_ptr<Expression>> right_exprs_;  ///< 右表(探测侧)连接key表达式

  using LeftTuples = std::vector<ValueListTuple>;
  std::unordered_map<std::vector<Value>, LeftTuples, JoinKeyHash, JoinKeyEqual> hash_table_;

  Tuple      *right_tuple_         = nullptr;
  LeftTuples *current_left_tuples_ = nullptr;  ///< 当前右表tuple命中的左表tuple列表
  size_t      left_tuple_index_    = 0;
  bool        right_closed_        = true;

  JoinedTuple joined_tuple_;
};
