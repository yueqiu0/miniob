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

#include <string>
#include <unordered_set>

#include "common/lang/vector.h"
#include "sql/optimizer/rewrite_rule.h"

class Expression;

/**
 * @brief 将一些谓词表达式下推到join中
 * @ingroup Rewriter
 * @details 将谓词算子中形如 field = field 的等值连接条件，复制到其引用的两张表
 * 所在的join算子上(join_predicates_)，供 hash join 等物理算子使用。
 * 谓词算子本身保持不变，因此不影响已有的执行结果。
 */
class PredicateToJoinRewriter : public RewriteRule
{
public:
  PredicateToJoinRewriter()          = default;
  virtual ~PredicateToJoinRewriter() = default;

  RC rewrite(unique_ptr<LogicalOperator> &oper, bool &change_made) override;

private:
  /// 把等值连接条件下推到join树中合适的join算子上
  void pushdown_to_join(Expression *expr, LogicalOperator *join_oper, bool &change_made);
  /// 收集逻辑算子子树中涉及的表名
  void collect_tables(LogicalOperator *oper, std::unordered_set<std::string> &tables);
  /// 获取表达式引用的字段所在的表。仅支持字段表达式(含CAST包裹的字段)
  bool get_expr_table(Expression *expr, std::string &table_name);
};
