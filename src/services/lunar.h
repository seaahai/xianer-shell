#pragma once

#include <string>

namespace xs {

// 纯函数（单测覆盖）：公历日期工具、农历换算、节气/节日、ISO 周。
// 农历支持范围 1900-01-31 .. 2100-12-31（与内置历法数据表一致）。

struct LunarDate {
    int year = 0;   // 农历年（0 = 超出范围）
    int month = 0;  // 1..12
    int day = 0;    // 1..30
    bool leap = false;  // 是否闰月
    bool valid() const noexcept { return year > 0 && month >= 1 && day >= 1; }
};

int DaysInMonth(int year, int month);
// 周一=0 .. 周日=6
int MondayBasedWeekday(int year, int month, int day);
// ISO 8601 周数（1..53，含该周周四的年为周年）
int IsoWeekNumber(int year, int month, int day);

LunarDate SolarToLunar(int year, int month, int day);
// "正月".."腊月"（闰月不带前缀）
std::wstring LunarMonthName(int month);
// "初一".."三十"
std::wstring LunarDayName(int day);
// 例："冬月廿四"、"闰二月初一"
std::wstring LunarDateText(const LunarDate& date);

// 公历节日（"元旦节"、"国庆节"…），没有返回空串
std::wstring SolarFestival(int year, int month, int day);
// 农历节日（"春节"、"元宵节"、"端午节"、"七夕节"、"中秋节"、"重阳节"、"腊八节"、"小年"、"除夕"），没有返回空串
std::wstring LunarFestival(int year, int month, int day);
// 当天节日名（公历优先，其次农历），没有返回空串
std::wstring FestivalName(int year, int month, int day);
// 二十四节气名（当天恰逢节气，如 "小寒"），否则空串
std::wstring SolarTermName(int year, int month, int day);

}  // namespace xs
