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

#include "sql/operator/physical_operator.h"
#include "sql/parser/parse_defs.h"

/**
 * @brief 排序物理算子
 * @ingroup PhysicalOperator
 */
class OrderByPhysicalOperator : public PhysicalOperator
{
public:
  OrderByPhysicalOperator(vector<OrderBySqlNode> &&order_by);
  ~OrderByPhysicalOperator() override = default;

  PhysicalOperatorType type() const override { return PhysicalOperatorType::ORDER_BY; }
  OpType               get_op_type() const override { return OpType::ORDERBY; }

  RC open(Trx *trx) override;
  RC next() override;
  RC close() override;
  Tuple *current_tuple() override;
  RC tuple_schema(TupleSchema &schema) const override;

private:
  struct SortRow
  {
    ValueListTuple tuple;      ///< 子算子的完整记录
    vector<Value>  sort_keys;  ///< 按 ORDER BY 顺序计算出的排序键
  };

  RC cache_row(const Tuple &tuple);

  vector<OrderBySqlNode> order_by_;
  vector<SortRow>        rows_;
  size_t                 next_row_index_ = 0;
  Tuple                 *current_tuple_ = nullptr;
};
