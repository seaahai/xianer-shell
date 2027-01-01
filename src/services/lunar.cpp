#include "services/lunar.h"

#include <cmath>
#include <cstdint>
#include <cstdio>

namespace xs {
namespace {

// 农历年大小月与闰月信息表（1900-2100，共 201 项）。
// 每项编码：bit16 闰月天数(1=30)，bit15..bit4 十二个月大小(1=30)，低 4 位闰月月份(0=无闰月)。
// 数据为公开天文历法数据，取自开源项目 solarlunar（ISC License, Copyright (c) 2015, yize）。
constexpr uint32_t kLunarInfo[201] = {
    0x04bd8, 0x04ae0, 0x0a570, 0x054d5, 0x0d260, 0x0d950, 0x16554, 0x056a0, 0x09ad0, 0x055d2,  // 1900-1909
    0x04ae0, 0x0a5b6, 0x0a4d0, 0x0d250, 0x1d255, 0x0b540, 0x0d6a0, 0x0ada2, 0x095b0, 0x14977,  // 1910-1919
    0x04970, 0x0a4b0, 0x0b4b5, 0x06a50, 0x06d40, 0x1ab54, 0x02b60, 0x09570, 0x052f2, 0x04970,  // 1920-1929
    0x06566, 0x0d4a0, 0x0ea50, 0x06e95, 0x05ad0, 0x02b60, 0x186e3, 0x092e0, 0x1c8d7, 0x0c950,  // 1930-1939
    0x0d4a0, 0x1d8a6, 0x0b550, 0x056a0, 0x1a5b4, 0x025d0, 0x092d0, 0x0d2b2, 0x0a950, 0x0b557,  // 1940-1949
    0x06ca0, 0x0b550, 0x15355, 0x04da0, 0x0a5b0, 0x14573, 0x052b0, 0x0a9a8, 0x0e950, 0x06aa0,  // 1950-1959
    0x0aea6, 0x0ab50, 0x04b60, 0x0aae4, 0x0a570, 0x05260, 0x0f263, 0x0d950, 0x05b57, 0x056a0,  // 1960-1969
    0x096d0, 0x04dd5, 0x04ad0, 0x0a4d0, 0x0d4d4, 0x0d250, 0x0d558, 0x0b540, 0x0b6a0, 0x195a6,  // 1970-1979
    0x095b0, 0x049b0, 0x0a974, 0x0a4b0, 0x0b27a, 0x06a50, 0x06d40, 0x0af46, 0x0ab60, 0x09570,  // 1980-1989
    0x04af5, 0x04970, 0x064b0, 0x074a3, 0x0ea50, 0x06b58, 0x05ac0, 0x0ab60, 0x096d5, 0x092e0,  // 1990-1999
    0x0c960, 0x0d954, 0x0d4a0, 0x0da50, 0x07552, 0x056a0, 0x0abb7, 0x025d0, 0x092d0, 0x0cab5,  // 2000-2009
    0x0a950, 0x0b4a0, 0x0baa4, 0x0ad50, 0x055d9, 0x04ba0, 0x0a5b0, 0x15176, 0x052b0, 0x0a930,  // 2010-2019
    0x07954, 0x06aa0, 0x0ad50, 0x05b52, 0x04b60, 0x0a6e6, 0x0a4e0, 0x0d260, 0x0ea65, 0x0d530,  // 2020-2029
    0x05aa0, 0x076a3, 0x096d0, 0x04afb, 0x04ad0, 0x0a4d0, 0x1d0b6, 0x0d250, 0x0d520, 0x0dd45,  // 2030-2039
    0x0b5a0, 0x056d0, 0x055b2, 0x049b0, 0x0a577, 0x0a4b0, 0x0aa50, 0x1b255, 0x06d20, 0x0ada0,  // 2040-2049
    0x14b63, 0x09370, 0x049f8, 0x04970, 0x064b0, 0x168a6, 0x0ea50, 0x06b20, 0x1a6c4, 0x0aae0,  // 2050-2059
    0x092e0, 0x0d2e3, 0x0c960, 0x0d557, 0x0d4a0, 0x0da50, 0x05d55, 0x056a0, 0x0a6d0, 0x055d4,  // 2060-2069
    0x052d0, 0x0a9b8, 0x0a950, 0x0b4a0, 0x0b6a6, 0x0ad50, 0x055a0, 0x0aba4, 0x0a5b0, 0x052b0,  // 2070-2079
    0x0b273, 0x06930, 0x07337, 0x06aa0, 0x0ad50, 0x14b55, 0x04b60, 0x0a570, 0x054e4, 0x0d160,  // 2080-2089
    0x0e968, 0x0d520, 0x0daa0, 0x16aa6, 0x056d0, 0x04ae0, 0x0a9d4, 0x0a4d0, 0x0d150, 0x0f252,  // 2090-2099
    0x0d520,                                                                                    // 2100
};

// 公历日序（1970-01-01 为 0），Howard Hinnant 的 days_from_civil。
int64_t DaysFromCivil(int y, int m, int d) {
    y -= m <= 2;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);            // [0, 399]
    const unsigned doy = (153u * (static_cast<unsigned>(m) + (m > 2 ? -3 : 9)) + 2) / 5 + static_cast<unsigned>(d) - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;           // [0, 146096]
    return era * 146097 + static_cast<int64_t>(doe) - 719468;
}

void CivilFromDays(int64_t z, int& y, int& m, int& d) {
    z += 719468;
    const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = static_cast<unsigned>(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const int64_t yr = static_cast<int64_t>(yoe) + era * 400;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    d = static_cast<int>(doy - (153 * mp + 2) / 5 + 1);
    m = static_cast<int>(mp < 10 ? mp + 3 : mp - 9);
    y = static_cast<int>(yr + (m <= 2));
}

int LunarLeapMonth(int y) { return static_cast<int>(kLunarInfo[y - 1900] & 0xf); }

int LunarLeapDays(int y) {
    if (LunarLeapMonth(y) == 0) return 0;
    return (kLunarInfo[y - 1900] & 0x10000) ? 30 : 29;
}

int LunarMonthDays(int y, int m) {
    if (m < 1 || m > 12) return 0;
    return (kLunarInfo[y - 1900] & (0x10000u >> m)) ? 30 : 29;
}

int LunarYearDays(int y) {
    int sum = 348;
    const uint32_t info = kLunarInfo[y - 1900];
    for (uint32_t bit = 0x8000; bit >= 0x10; bit >>= 1) {
        if (info & bit) sum += 1;
    }
    return sum + LunarLeapDays(y);
}

// 节气 C 值表（1900-1999 / 2000-2099），顺序：小寒 大寒 立春 雨水 惊蛰 春分 清明 谷雨 立夏 小满 芒种 夏至
// 小暑 大暑 立秋 处暑 白露 秋分 寒露 霜降 立冬 小雪 大雪 冬至
constexpr double kTermC20[24] = {6.11,  20.84, 4.6295, 19.4599, 6.3826, 21.4155, 5.59,  20.888,
                                 6.318, 21.86, 6.5,    22.2,    7.928,  23.65,   8.35,  23.95,
                                 8.44,  23.822, 9.098, 24.218,  8.218,  23.08,   7.9,   22.6};
constexpr double kTermC21[24] = {5.4055, 20.12,  3.87,  18.73,  5.63,  20.646, 4.81,  20.1,
                                 5.52,   21.04,  5.678, 21.37,  7.108, 22.83,  7.5,   23.13,
                                 7.646,  23.042, 8.318, 23.438, 7.438, 22.36,  7.18,  21.94};
const wchar_t* const kTermNames[24] = {L"小寒", L"大寒", L"立春", L"雨水", L"惊蛰", L"春分", L"清明", L"谷雨",
                                       L"立夏", L"小满", L"芒种", L"夏至", L"小暑", L"大暑", L"立秋", L"处暑",
                                       L"白露", L"秋分", L"寒露", L"霜降", L"立冬", L"小雪", L"大雪", L"冬至"};

int TermDay(int year, int index) {
    const int yy = year % 100;
    const double c = (year >= 2000) ? kTermC21[index] : kTermC20[index];
    const int sub = (year >= 2000) ? static_cast<int>(std::floor(yy / 4.0)) : static_cast<int>(std::floor((yy - 1) / 4.0));
    return static_cast<int>(std::floor(yy * 0.2422 + c)) - sub;
}

void AddDays(int y, int m, int d, int delta, int& oy, int& om, int& od) {
    CivilFromDays(DaysFromCivil(y, m, d) + delta, oy, om, od);
}

}  // namespace

int DaysInMonth(int year, int month) {
    static const int kDays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (month < 1 || month > 12) return 0;
    if (month == 2) {
        const bool leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
        return leap ? 29 : 28;
    }
    return kDays[month - 1];
}

int MondayBasedWeekday(int year, int month, int day) {
    // 1970-01-01 是周四（周一=0 时索引为 3）
    const int64_t days = DaysFromCivil(year, month, day);
    int wd = static_cast<int>((days + 3) % 7);
    if (wd < 0) wd += 7;
    return wd;
}

int IsoWeekNumber(int year, int month, int day) {
    const int wd = MondayBasedWeekday(year, month, day);
    const int64_t thursday = DaysFromCivil(year, month, day) + (3 - wd);
    int ty = 0, tm = 0, td = 0;
    CivilFromDays(thursday, ty, tm, td);
    const int64_t jan1 = DaysFromCivil(ty, 1, 1);
    return static_cast<int>((thursday - jan1) / 7) + 1;
}

LunarDate SolarToLunar(int year, int month, int day) {
    LunarDate out;
    if (year < 1900 || year > 2100 || month < 1 || month > 12) return out;
    if (year == 1900 && month == 1 && day < 31) return out;
    if (day < 1 || day > DaysInMonth(year, month)) return out;

    int64_t offset = DaysFromCivil(year, month, day) - DaysFromCivil(1900, 1, 31);
    if (offset < 0) return out;
    int ly = 1900;
    for (; ly <= 2100; ++ly) {
        const int days = LunarYearDays(ly);
        if (offset < days) break;
        offset -= days;
    }
    if (ly > 2100) return out;

    const int leap = LunarLeapMonth(ly);
    int lm = 1;
    bool isLeap = false;
    for (; lm <= 12; ++lm) {
        const int mdays = LunarMonthDays(ly, lm);
        if (offset < mdays) break;
        offset -= mdays;
        if (leap == lm) {
            const int ldays = LunarLeapDays(ly);
            if (offset < ldays) {
                isLeap = true;
                break;
            }
            offset -= ldays;
        }
    }
    if (lm > 12) return out;
    out.year = ly;
    out.month = lm;
    out.day = static_cast<int>(offset) + 1;
    out.leap = isLeap;
    return out;
}

std::wstring LunarMonthName(int month) {
    static const wchar_t* kNames[12] = {L"正月", L"二月", L"三月", L"四月", L"五月", L"六月",
                                        L"七月", L"八月", L"九月", L"十月", L"冬月", L"腊月"};
    if (month < 1 || month > 12) return {};
    return kNames[month - 1];
}

std::wstring LunarDayName(int day) {
    static const wchar_t* kTens[3] = {L"初", L"十", L"廿"};
    static const wchar_t* kOnes[10] = {L"十", L"一", L"二", L"三", L"四", L"五", L"六", L"七", L"八", L"九"};
    if (day < 1 || day > 30) return {};
    if (day == 10) return L"初十";
    if (day == 20) return L"二十";
    if (day == 30) return L"三十";
    return std::wstring(kTens[day / 10]) + kOnes[day % 10];
}

std::wstring LunarDateText(const LunarDate& date) {
    if (!date.valid()) return {};
    std::wstring text = (date.leap ? L"闰" : L"") + LunarMonthName(date.month) + LunarDayName(date.day);
    return text;
}

std::wstring SolarFestival(int /*year*/, int month, int day) {
    static const struct {
        int month;
        int day;
        const wchar_t* name;
    } kFixed[] = {
        {1, 1, L"元旦节"},   {2, 14, L"情人节"}, {3, 8, L"妇女节"},  {3, 12, L"植树节"},
        {4, 1, L"愚人节"},   {5, 1, L"劳动节"},  {5, 4, L"青年节"},  {6, 1, L"儿童节"},
        {7, 1, L"建党节"},   {8, 1, L"建军节"},  {9, 10, L"教师节"}, {10, 1, L"国庆节"},
        {12, 24, L"平安夜"}, {12, 25, L"圣诞节"},
    };
    for (const auto& f : kFixed) {
        if (f.month == month && f.day == day) return f.name;
    }
    return {};
}

std::wstring LunarFestival(int year, int month, int day) {
    const LunarDate ld = SolarToLunar(year, month, day);
    if (!ld.valid()) return {};
    if (!ld.leap) {
        if (ld.month == 1 && ld.day == 1) return L"春节";
        if (ld.month == 1 && ld.day == 15) return L"元宵节";
        if (ld.month == 5 && ld.day == 5) return L"端午节";
        if (ld.month == 7 && ld.day == 7) return L"七夕节";
        if (ld.month == 8 && ld.day == 15) return L"中秋节";
        if (ld.month == 9 && ld.day == 9) return L"重阳节";
        if (ld.month == 12 && ld.day == 8) return L"腊八节";
        if (ld.month == 12 && ld.day == 23) return L"小年";
    }
    // 除夕：次日为农历正月初一
    int ny = 0, nm = 0, nd = 0;
    AddDays(year, month, day, 1, ny, nm, nd);
    const LunarDate next = SolarToLunar(ny, nm, nd);
    if (next.valid() && next.month == 1 && next.day == 1 && !next.leap) return L"除夕";
    return {};
}

std::wstring FestivalName(int year, int month, int day) {
    std::wstring name = SolarFestival(year, month, day);
    if (!name.empty()) return name;
    return LunarFestival(year, month, day);
}

std::wstring SolarTermName(int year, int month, int day) {
    if (year < 1900 || year > 2099 || month < 1 || month > 12) return {};
    const int i0 = (month - 1) * 2;
    if (TermDay(year, i0) == day) return kTermNames[i0];
    if (TermDay(year, i0 + 1) == day) return kTermNames[i0 + 1];
    return {};
}

}  // namespace xs
