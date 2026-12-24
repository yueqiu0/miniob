/* Copyright (c) 2021 OceanBase and/or its affiliates. All rights reserved.
miniob is licensed under Mulan PSL v2.
You can use this software according to the terms and conditions of the Mulan PSL v2.
You may obtain a copy of Mulan PSL v2 at:
         http://license.coscl.org.cn/MulanPSL2
THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND,
EITHER EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT,
MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
See the Mulan PSL v2 for more details. */

#include "common/type/date_type.h"
#include "common/value.h"
#include "storage/common/column.h"
#include <cstdio>

namespace {
bool read_number(const string &text, size_t &pos, int min_digits, int max_digits, int &number)
{
  const size_t start = pos;
  number = 0;
  while (pos < text.size() && pos - start < static_cast<size_t>(max_digits) && text[pos] >= '0' && text[pos] <= '9') {
    number = number * 10 + (text[pos++] - '0');
  }
  return pos - start >= static_cast<size_t>(min_digits);
}

bool valid_date(int year, int month, int day)
{
  static constexpr int days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  if (year == 0 || month < 1 || month > 12 || day < 1) {
    return false;
  }
  const bool leap = year % 400 == 0 || (year % 4 == 0 && year % 100 != 0);
  return day <= days[month - 1] + (month == 2 && leap);
}
}  // namespace

RC DateType::set_value_from_str(Value &val, const string &data) const
{
  size_t pos = 0;
  int year, month, day;
  if (!read_number(data, pos, 4, 4, year) || pos == data.size() || data[pos++] != '-' ||
      !read_number(data, pos, 1, 2, month) || pos == data.size() || data[pos++] != '-' ||
      !read_number(data, pos, 1, 2, day) || pos != data.size() || !valid_date(year, month, day)) {
    return RC::INVALID_ARGUMENT;
  }
  val.set_date(year * 10000 + month * 100 + day);
  return RC::SUCCESS;
}

int DateType::compare(const Value &left, const Value &right) const
{
  const int32_t a = left.get_date();
  const int32_t b = right.get_date();
  return (a > b) - (a < b);
}

int DateType::compare(const Column &left, const Column &right, int left_idx, int right_idx) const
{
  return compare(left.get_value(left_idx), right.get_value(right_idx));
}

RC DateType::to_string(const Value &val, string &result) const
{
  const int date = val.get_date();
  char buffer[24];
  std::snprintf(buffer, sizeof(buffer), "%04d-%02d-%02d", date / 10000, date / 100 % 100, date % 100);
  result = buffer;
  return RC::SUCCESS;
}
