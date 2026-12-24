/* Copyright (c) 2021 OceanBase and/or its affiliates. All rights reserved.
miniob is licensed under Mulan PSL v2.
You can use this software according to the terms and conditions of the Mulan PSL v2.
You may obtain a copy of Mulan PSL v2 at:
         http://license.coscl.org.cn/MulanPSL2
THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND,
EITHER EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT,
MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
See the Mulan PSL v2 for more details. */

#include "sql/operator/update_physical_operator.h"
#include "storage/table/table.h"
#include "storage/trx/trx.h"

// 保存旧记录和 RID，复用插入时的字段编码构造新记录。
RC UpdatePhysicalOperator::prepare_update(RowTuple &row, Record &before, Record &after) const
{
  const TableMeta &meta = table_->table_meta();
  const Record &record = row.record();
  RC rc = before.copy_data(record.data(), meta.record_size());
  if (rc != RC::SUCCESS) {
    return rc;
  }
  before.set_rid(record.rid());

  const int first = meta.sys_field_num();
  vector<Value> values(meta.field_num() - first);
  for (int i = first; i < meta.field_num(); ++i) {
    if (meta.field(i) == field_) {
      values[i - first] = value_;
    } else {
      rc = row.cell_at(i, values[i - first]);
      if (rc != RC::SUCCESS) {
        return rc;
      }
    }
  }
  return table_->make_record(values.size(), values.data(), after);
}

// 先结束扫描再写回，避免索引变化导致重复更新。
RC UpdatePhysicalOperator::open(Trx *trx)
{
  if (children_.size() != 1 || trx == nullptr) {
    return RC::INTERNAL;
  }
  auto &child = children_.front();
  RC rc = child->open(trx);
  if (rc != RC::SUCCESS) {
    return rc;
  }

  struct Change {
    Record before;
    Record after;
  };
  vector<Change> changes;
  while ((rc = child->next()) == RC::SUCCESS) {
    auto *row = static_cast<RowTuple *>(child->current_tuple());
    if (row == nullptr) {
      rc = RC::INTERNAL;
      break;
    }
    changes.emplace_back();
    Change &change = changes.back();
    rc = prepare_update(*row, change.before, change.after);
    if (rc != RC::SUCCESS) {
      break;
    }
  }
  RC close_rc = child->close();
  if (rc != RC::RECORD_EOF) {
    return rc;
  }
  if (close_rc != RC::SUCCESS) {
    return close_rc;
  }

  for (size_t i = 0; i < changes.size(); ++i) {
    rc = trx->update_record(table_, changes[i].before, changes[i].after);
    if (rc != RC::SUCCESS) {
      // 当前行由事务层恢复，之前成功的行按逆序撤销。
      while (i > 0) {
        Change &previous = changes[--i];
        RC undo = trx->update_record(table_, previous.after, previous.before);
        if (undo != RC::SUCCESS) {
          LOG_ERROR("Failed to undo update: %s", strrc(undo));
          rc = undo;
        }
      }
      return rc;
    }
  }
  return RC::SUCCESS;
}
