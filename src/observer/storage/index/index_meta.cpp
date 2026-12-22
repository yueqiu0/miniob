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
// Created by Wangyunlai.wyl on 2021/5/18.
//

#include "storage/index/index_meta.h"
#include "common/lang/string.h"
#include "common/log/log.h"
#include "storage/field/field_meta.h"
#include "storage/table/table_meta.h"
#include "json/json.h"

const static Json::StaticString FIELD_NAME("name");
const static Json::StaticString FIELD_FIELD_NAME("field_name");
const static Json::StaticString FIELD_UNIQUE("unique");

RC IndexMeta::init(const char *name, const vector<FieldMeta> &fields, bool unique)
{
  if (common::is_blank(name)) {
    LOG_ERROR("Failed to init index, name is empty.");
    return RC::INVALID_ARGUMENT;
  }

  if (fields.empty()) {
    LOG_ERROR("Failed to init index, fields are empty. index name=%s", name);
    return RC::INVALID_ARGUMENT;
  }

  name_   = name;
  unique_ = unique;
  fields_.clear();
  fields_.reserve(fields.size());
  for (const FieldMeta &field : fields) {
    fields_.emplace_back(field.name());
  }
  return RC::SUCCESS;
}

void IndexMeta::to_json(Json::Value &json_value) const
{
  json_value[FIELD_NAME]   = name_;
  json_value[FIELD_UNIQUE] = unique_;

  Json::Value fields_value(Json::arrayValue);
  for (const string &field : fields_) {
    fields_value.append(field);
  }
  json_value[FIELD_FIELD_NAME] = fields_value;
}

RC IndexMeta::from_json(const TableMeta &table, const Json::Value &json_value, IndexMeta &index)
{
  const Json::Value &name_value = json_value[FIELD_NAME];
  if (!name_value.isString()) {
    LOG_ERROR("Index name is not a string. json value=%s", name_value.toStyledString().c_str());
    return RC::INTERNAL;
  }

  // unique 是新增的属性，旧元数据中没有该字段，缺省认为是非唯一索引
  bool unique = false;
  if (json_value.isMember(FIELD_UNIQUE)) {
    const Json::Value &unique_value = json_value[FIELD_UNIQUE];
    if (!unique_value.isBool()) {
      LOG_ERROR("Index unique flag is not a bool. json value=%s", unique_value.toStyledString().c_str());
      return RC::INTERNAL;
    }
    unique = unique_value.asBool();
  }

  // field_name 可能是字符串(旧格式，单字段索引)或字符串数组(新格式，支持联合索引)
  vector<FieldMeta> fields;
  const Json::Value &field_value = json_value[FIELD_FIELD_NAME];
  if (field_value.isString()) {
    // 兼容旧版元数据格式：单个字段
    const FieldMeta *field = table.field(field_value.asCString());
    if (nullptr == field) {
      LOG_ERROR("Deserialize index [%s]: no such field: %s", name_value.asCString(), field_value.asCString());
      return RC::SCHEMA_FIELD_MISSING;
    }
    fields.emplace_back(*field);
  } else if (field_value.isArray()) {
    fields.reserve(field_value.size());
    for (const Json::Value &item : field_value) {
      if (!item.isString()) {
        LOG_ERROR("Deserialize index [%s]: field name is not a string. json value=%s",
                  name_value.asCString(), item.toStyledString().c_str());
        return RC::INTERNAL;
      }
      const FieldMeta *field = table.field(item.asCString());
      if (nullptr == field) {
        LOG_ERROR("Deserialize index [%s]: no such field: %s", name_value.asCString(), item.asCString());
        return RC::SCHEMA_FIELD_MISSING;
      }
      fields.emplace_back(*field);
    }
  } else {
    LOG_ERROR("Deserialize index [%s]: invalid field name. json value=%s",
              name_value.asCString(), field_value.toStyledString().c_str());
    return RC::INTERNAL;
  }

  return index.init(name_value.asCString(), fields, unique);
}

const char *IndexMeta::name() const { return name_.c_str(); }

const char *IndexMeta::field() const { return fields_.front().c_str(); }

void IndexMeta::desc(ostream &os) const
{
  os << "index name=" << name_ << ", unique=" << (unique_ ? "true" : "false") << ", fields=(";
  for (size_t i = 0; i < fields_.size(); i++) {
    if (i > 0) {
      os << ",";
    }
    os << fields_[i];
  }
  os << ")";
}
