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
// Created by Wangyunlai on 2021/5/12.
//

#pragma once

#include "common/sys/rc.h"
#include "common/lang/string.h"
#include "common/lang/vector.h"

class TableMeta;
class FieldMeta;

namespace Json {
class Value;
}  // namespace Json

/**
 * @brief 描述一个索引
 * @ingroup Index
 * @details 一个索引包含了表的哪些字段，索引的名称等。
 * 索引可以是唯一索引(unique)，即索引键不允许重复。支持多个字段组成的联合索引。
 */
class IndexMeta
{
public:
  IndexMeta() = default;

  RC init(const char *name, const vector<FieldMeta> &fields, bool unique);

public:
  const char *name() const;

  /// 返回索引的第一个字段名（兼容单字段索引的旧接口）
  const char *field() const;

  /// 返回索引包含的所有字段名
  const vector<string> &fields() const { return fields_; }

  /// 是否为唯一索引
  bool unique() const { return unique_; }

  void desc(ostream &os) const;

public:
  void      to_json(Json::Value &json_value) const;
  static RC from_json(const TableMeta &table, const Json::Value &json_value, IndexMeta &index);

protected:
  string       name_;    // index's name
  bool         unique_;  // 是否是唯一索引
  vector<string> fields_;  // field's names, 联合索引包含多个字段
};
