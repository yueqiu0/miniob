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

#include "common/lang/string.h"
#include "common/log/log.h"
#include "sql/stmt/stmt.h"
#include "storage/db/db.h"
#include "storage/table/table.h"

struct DropIndexSqlNode;

/**
 * @brief 删除索引的语句
 * @ingroup Statement
 */
class DropIndexStmt : public Stmt
{
public:
  DropIndexStmt(Table *table, const string &index_name) : table_(table), index_name_(index_name) {}

  virtual ~DropIndexStmt() = default;

  StmtType type() const override { return StmtType::DROP_INDEX; }

  Table        *table() const { return table_; }
  const string &index_name() const { return index_name_; }

public:
  static RC create(Db *db, const DropIndexSqlNode &drop_index, Stmt *&stmt)
  {
    stmt = nullptr;

    const char *table_name = drop_index.relation_name.c_str();
    if (common::is_blank(table_name) || common::is_blank(drop_index.index_name.c_str())) {
      LOG_WARN("invalid argument. db=%p, table_name=%s, index name=%s",
               db, table_name, drop_index.index_name.c_str());
      return RC::INVALID_ARGUMENT;
    }

    Table *table = db->find_table(table_name);
    if (nullptr == table) {
      LOG_WARN("no such table. db=%s, table_name=%s", db->name(), table_name);
      return RC::SCHEMA_TABLE_NOT_EXIST;
    }

    if (nullptr == table->find_index(drop_index.index_name.c_str())) {
      LOG_WARN("no such index. db=%s, table_name=%s, index name=%s",
               db->name(), table_name, drop_index.index_name.c_str());
      return RC::SCHEMA_INDEX_NOT_EXIST;
    }

    stmt = new DropIndexStmt(table, drop_index.index_name);
    return RC::SUCCESS;
  }

private:
  Table  *table_ = nullptr;
  string  index_name_;
};
