// 设置存储与 JSON 的单元测试：不依赖测试框架，失败时返回非零退出码。
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/atlas_packer.h"
#include "core/json.h"
#include "platform/monitor.h"
#include "services/account.h"
#include "services/app_index.h"
#include "services/autostart.h"
#include "services/asset_cache.h"
#include "services/desktop_icons.h"
#include "services/media_session.h"
#include "services/lunar.h"
#include "services/online_library.h"
#include "services/settings.h"
#include "services/taskbar_hide.h"
#include "services/spectrum.h"
#include "services/sysmonitor.h"
#include "services/taskbar_mirror.h"
#include "services/wallpaper.h"
#include "shell/island_window.h"
#include "shell/launchpad_window.h"

namespace {

int g_failures = 0;

#define CHECK(cond)                                                 \
    do {                                                            \
        if (!(cond)) {                                              \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            ++g_failures;                                           \
        }                                                           \
    } while (false)

using xs::JsonValue;
using xs::Settings;
using xs::SettingsStore;

bool FileExists(const std::wstring& path) {
    return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

bool WriteBytes(const std::wstring& path, std::string_view bytes) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const BOOL ok = WriteFile(h, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr);
    CloseHandle(h);
    return ok && written == static_cast<DWORD>(bytes.size());
}

std::string ReadBytes(const std::wstring& path) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return {};
    std::string out;
    char buf[4096];
    for (;;) {
        DWORD got = 0;
        if (!ReadFile(h, buf, sizeof(buf), &got, nullptr) || got == 0) break;
        out.append(buf, got);
    }
    CloseHandle(h);
    return out;
}

// 每个用例一个独立临时目录；析构时只清理自己创建的少量文件
struct TempDir {
    std::wstring path;

    TempDir() {
        wchar_t base[MAX_PATH]{};
        GetTempPathW(MAX_PATH, base);
        path = std::wstring(base) + L"XianerShellTests-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
               std::to_wstring(GetTickCount64());
        CreateDirectoryW(path.c_str(), nullptr);
    }

    ~TempDir() {
        WIN32_FIND_DATAW fd{};
        const std::wstring pattern = path + L"\\*";
        HANDLE h = FindFirstFileW(pattern.c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
                DeleteFileW((path + L"\\" + fd.cFileName).c_str());
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
        RemoveDirectoryW(path.c_str());
    }
};

void TestJsonParse() {
    JsonValue v;
    std::string err;
    CHECK(JsonValue::Parse(
        "{\"a\": 1, \"b\": [true, false, null, \"x\\n\\u4e2d\\u6587\\ud83d\\ude00\"], \"c\": {\"k\": -2.5e1}}", v,
        &err));
    CHECK(v.is_object());
    const JsonValue* a = v.Find("a");
    CHECK(a && a->is_number() && a->as_number() == 1.0);
    const JsonValue* b = v.Find("b");
    CHECK(b && b->is_array() && b->items().size() == 4);
    if (b && b->items().size() == 4) {
        CHECK(b->items()[0].is_bool() && b->items()[0].as_bool() == true);
        CHECK(b->items()[1].is_bool() && b->items()[1].as_bool() == false);
        CHECK(b->items()[2].is_null());
        CHECK(b->items()[3].as_string() == "x\n\xe4\xb8\xad\xe6\x96\x87\xf0\x9f\x98\x80");
    }
    const JsonValue* c = v.Find("c");
    CHECK(c && c->is_object());
    CHECK(c && c->Find("k") && c->Find("k")->as_number() == -25.0);

    // 转义、类型与序列化往返
    JsonValue root = JsonValue::MakeObject();
    root["s"] = JsonValue("quote\" slash\\ ctrl\x01 tab\t utf8 中文");
    JsonValue arr = JsonValue::MakeArray();
    arr.items().push_back(JsonValue(static_cast<double>(42)));
    arr.items().push_back(JsonValue(3.5));
    arr.items().push_back(JsonValue(true));
    arr.items().push_back(JsonValue());
    root["arr"] = std::move(arr);
    root["empty_obj"] = JsonValue::MakeObject();
    root["empty_arr"] = JsonValue::MakeArray();

    const std::string dumped = root.Dump(2);
    CHECK(dumped.find("\\u0001") != std::string::npos);
    JsonValue back;
    CHECK(JsonValue::Parse(dumped, back, &err));
    const JsonValue* s = back.Find("s");
    CHECK(s && s->as_string() == "quote\" slash\\ ctrl\x01 tab\t utf8 中文");
    const JsonValue* arrBack = back.Find("arr");
    CHECK(arrBack && arrBack->items().size() == 4);
    if (arrBack && arrBack->items().size() == 4) {
        CHECK(arrBack->items()[0].as_number() == 42.0);
        CHECK(arrBack->items()[1].as_number() == 3.5);
        CHECK(arrBack->items()[2].as_bool() == true);
        CHECK(arrBack->items()[3].is_null());
    }
    CHECK(back.Find("empty_obj") && back.Find("empty_obj")->is_object());
    CHECK(back.Find("empty_arr") && back.Find("empty_arr")->is_array());
    const std::string compact = root.Dump(0);
    CHECK(compact.find('\n') == compact.size() - 1);  // 紧凑模式只在末尾换行
    CHECK(compact.find(":") != std::string::npos);
    CHECK(compact.find(": ") == std::string::npos);

    // 重复键后者生效；对象保持插入顺序
    JsonValue dup;
    CHECK(JsonValue::Parse("{\"k\":1,\"k\":2}", dup, &err));
    CHECK(dup.Find("k") && dup.Find("k")->as_number() == 2.0);
    CHECK(JsonValue::Parse("{\"z\":1,\"a\":2}", dup, &err));
    CHECK(dup.members().size() == 2 && dup.members()[0].first == "z" && dup.members()[1].first == "a");

    CHECK(JsonValue::Parse("[]", v, &err) && v.is_array() && v.items().empty());
    CHECK(JsonValue::Parse("{}", v, &err) && v.is_object() && v.members().empty());
    CHECK(JsonValue::Parse("  \"hi\"  ", v, &err) && v.as_string() == "hi");
    CHECK(JsonValue::Parse("0.5e1", v, &err) && v.as_number() == 5.0);
    CHECK(JsonValue::Parse("null", v, &err) && v.is_null());
    // 非对象/非数组的视图访问
    CHECK(v.items().empty() && v.members().empty() && v.Find("x") == nullptr);
}

void TestJsonRejects() {
    const char* bad[] = {
        "",      "   ",         "{",          "}",            "[1,]",      "{\"a\":}",  "{\"a\" 1}",
        "01",    "+1",          ".5",         "1.",           "1e",        "-",         "tru",
        "nul",   "true false",  "\"unterminated", "\"\\x\"",  "\"\\u12\"", "\"\\ud83d\"",
        "\"\\ud83d\\u0041\"", "\"\\ude00\"", "\"a\nb\"", "{'a':1}", "[1 2]", "{\"a\":1,}",
    };
    for (const char* text : bad) {
        JsonValue v;
        std::string err;
        const bool ok = JsonValue::Parse(text, v, &err);
        if (ok) std::printf("FAIL: accepted invalid JSON: %s\n", text);
        CHECK(!ok);
        CHECK(!err.empty());
    }
    // 嵌套过深必须被拒绝，而不是爆栈
    std::string deep(70, '[');
    deep += std::string(70, ']');
    JsonValue v;
    CHECK(!JsonValue::Parse(deep, v, nullptr));
    // 解析失败不改动 out
    CHECK(JsonValue::Parse("123", v, nullptr) && v.as_number() == 123.0);
    CHECK(!JsonValue::Parse("{bad", v, nullptr) && v.as_number() == 123.0);
}

void TestSettingsDefaults() {
    Settings s;
    CHECK(s.dockVisible == true);
    CHECK(s.dockItems.empty());
    CHECK(s.wallpaper.source == L"none");
    CHECK(s.wallpaper.path.empty());
    CHECK(s.wallpaper.fit == L"fill");
    CHECK(s.wallpaper.localList.empty());
    CHECK(s.wallpaper.rotate == false);
    CHECK(s.wallpaper.rotateMinutes == 30);
    CHECK(s.taskbarHideMode == L"full");
    CHECK(s.desktopIcons == L"show");
    CHECK(xs::DefaultDockItems().size() == 5);

    const std::string json = SettingsStore::ToJson(s);
    JsonValue root;
    CHECK(JsonValue::Parse(json, root, nullptr));
    CHECK(root.Find("version") && root.Find("version")->as_number() == 1.0);
    const JsonValue* dock = root.Find("dock");
    CHECK(dock && dock->is_object());
    CHECK(dock && dock->Find("visible") && dock->Find("visible")->is_bool() && dock->Find("visible")->as_bool());
    CHECK(dock && dock->Find("items") && dock->Find("items")->is_array() && dock->Find("items")->items().empty());
    const JsonValue* wp = root.Find("wallpaper");
    CHECK(wp && wp->is_object());
    CHECK(wp && wp->Find("source") && wp->Find("source")->as_string() == "none");
    CHECK(wp && wp->Find("path") && wp->Find("path")->as_string().empty());
    CHECK(wp && wp->Find("fit") && wp->Find("fit")->as_string() == "fill");
    CHECK(wp && wp->Find("local") && wp->Find("local")->is_array() && wp->Find("local")->items().empty());
    CHECK(wp && wp->Find("rotate") && wp->Find("rotate")->is_bool() && !wp->Find("rotate")->as_bool());
    CHECK(wp && wp->Find("rotate_minutes") && wp->Find("rotate_minutes")->as_number() == 30.0);

    Settings back;
    CHECK(SettingsStore::FromJson(json, back, nullptr));
    CHECK(back.dockVisible == s.dockVisible && back.dockItems.empty());
    CHECK(back.wallpaper.source == L"none" && back.wallpaper.fit == L"fill");
    CHECK(back.wallpaper.localList.empty() && back.wallpaper.rotate == false && back.wallpaper.rotateMinutes == 30);
}

void TestAppendPinnedPaths() {
    TempDir dir;
    // 真实存在的假 exe 文件（内容无所谓，只看扩展名与路径存在性）
    const std::wstring exe = dir.path + L"\\New App.exe";
    CHECK(WriteBytes(exe, "x"));
    const std::wstring lnk = dir.path + L"\\工具快捷方式.lnk";
    CHECK(WriteBytes(lnk, "y"));
    const std::wstring missing = dir.path + L"\\not-there.exe";

    std::vector<xs::DockItem> items = xs::DefaultDockItems();
    const size_t base = items.size();

    std::wstring lastName = L"stale";
    bool hitLimit = true;
    // 新文件 + 重复（同路径、大小写不同）+ 目录（dir.path）+ 不存在路径：只应新增 1 项
    int added = xs::AppendPinnedPaths(items, {exe, lnk, exe, dir.path, missing, lnk}, &lastName, &hitLimit);
    CHECK(added == 2);
    CHECK(items.size() == base + 2);
    CHECK(!hitLimit);
    CHECK(lastName == L"工具快捷方式");
    if (items.size() == base + 2) {
        CHECK(items[base].name == L"New App");
        CHECK(items[base].target == exe);
        CHECK(items[base + 1].name == L"工具快捷方式");
        CHECK(items[base + 1].target == lnk);
    }

    // 大小写不同的同一路径视为重复
    std::wstring upper = exe;
    CharUpperBuffW(upper.data(), static_cast<DWORD>(upper.size()));
    added = xs::AppendPinnedPaths(items, {upper}, &lastName, &hitLimit);
    CHECK(added == 0);
    CHECK(lastName.empty());

    // 填到上限后再加：截断并标记 hitLimit
    int n = 0;
    while (items.size() < xs::kDockItemsMax) {
        const std::wstring p = dir.path + L"\\fill_" + std::to_wstring(n) + L".exe";
        WriteBytes(p, "z");
        ++n;
        items.push_back(xs::DockItem{L"fill", p});
    }
    const std::wstring extra = dir.path + L"\\overflow.exe";
    WriteBytes(extra, "q");
    added = xs::AppendPinnedPaths(items, {extra}, &lastName, &hitLimit);
    CHECK(added == 0);
    CHECK(hitLimit);
    CHECK(items.size() == xs::kDockItemsMax);

    // 空列表输入安全
    std::vector<xs::DockItem> empty;
    added = xs::AppendPinnedPaths(empty, {}, nullptr, nullptr);
    CHECK(added == 0 && empty.empty());
}

void TestSettingsRoundTrip() {
    Settings s;
    s.dockVisible = false;
    s.dockItems = {
        {L"记事本", L"C:\\Windows\\System32\\notepad.exe"},
        {L"中文 名称 \"引号\"", L"D:\\应用\\工具.lnk"},
    };
    s.wallpaper.source = L"local";
    s.wallpaper.path = L"D:\\壁纸\\山景 4K.jpg";
    s.wallpaper.fit = L"center";
    s.wallpaper.localList = {L"D:\\壁纸\\山景 4K.jpg", L"D:\\壁纸\\夜景 (2).png"};
    s.wallpaper.rotate = true;
    s.wallpaper.rotateMinutes = 15;

    const std::string json = SettingsStore::ToJson(s);
    Settings back;
    std::string err;
    CHECK(SettingsStore::FromJson(json, back, &err));
    CHECK(back.dockVisible == false);
    CHECK(back.dockItems.size() == 2);
    if (back.dockItems.size() == 2) {
        CHECK(back.dockItems[0].name == s.dockItems[0].name);
        CHECK(back.dockItems[0].target == s.dockItems[0].target);
        CHECK(back.dockItems[1].name == s.dockItems[1].name);
        CHECK(back.dockItems[1].target == s.dockItems[1].target);
    }
    CHECK(back.wallpaper.source == L"local");
    CHECK(back.wallpaper.path == s.wallpaper.path);
    CHECK(back.wallpaper.fit == L"center");
    CHECK(back.wallpaper.localList.size() == 2);
    if (back.wallpaper.localList.size() == 2) {
        CHECK(back.wallpaper.localList[0] == s.wallpaper.localList[0]);
        CHECK(back.wallpaper.localList[1] == s.wallpaper.localList[1]);
    }
    CHECK(back.wallpaper.rotate == true);
    CHECK(back.wallpaper.rotateMinutes == 15);

    // 任务栏隐藏方式 / 桌面图标隐藏方式
    s.taskbarHideMode = L"auto";
    s.desktopIcons = L"doubleclick";
    Settings back2;
    CHECK(SettingsStore::FromJson(SettingsStore::ToJson(s), back2, nullptr));
    CHECK(back2.taskbarHideMode == L"auto");
    CHECK(back2.desktopIcons == L"doubleclick");
    // 旧版 taskbar.transparent 字段已废弃：读取时忽略且不再写回
    {
        const std::string jsonLegacy = SettingsStore::ToJson(s);
        CHECK(jsonLegacy.find("\"transparent\"") == std::string::npos);
        Settings legacy;
        CHECK(SettingsStore::FromJson("{\"taskbar\":{\"transparent\":true,\"hide_mode\":\"auto\"}}", legacy, nullptr));
        CHECK(legacy.taskbarHideMode == L"auto");
    }
    s.desktopIcons = L"hidden";
    Settings back3;
    CHECK(SettingsStore::FromJson(SettingsStore::ToJson(s), back3, nullptr));
    CHECK(back3.desktopIcons == L"hidden");
}

void TestDesktopIconsModeNames() {
    using xs::DesktopIconsMode;
    CHECK(xs::DesktopIconsModeFromName(L"show") == DesktopIconsMode::Show);
    CHECK(xs::DesktopIconsModeFromName(L"doubleclick") == DesktopIconsMode::DoubleClick);
    CHECK(xs::DesktopIconsModeFromName(L"hidden") == DesktopIconsMode::Hidden);
    CHECK(xs::DesktopIconsModeFromName(L"bogus") == DesktopIconsMode::Show);
    CHECK(xs::DesktopIconsModeName(DesktopIconsMode::Show) == L"show");
    CHECK(xs::DesktopIconsModeName(DesktopIconsMode::DoubleClick) == L"doubleclick");
    CHECK(xs::DesktopIconsModeName(DesktopIconsMode::Hidden) == L"hidden");
}

void TestSettingsSanitize() {
    const char* text = R"({
      "version": 99,
      "dock": { "visible": "yes", "items": [
        { "target": "C:\\Windows\\System32\\notepad.exe" },
        { "name": "无目标" },
        { "name": "坏目标类型", "target": 5 },
        "junk",
        { "name": "", "target": "shell:AppsFolder\\Microsoft.WindowsCalculator_8wekyb3d8bbwe!App" },
        { "name": "计算器", "target": "C:\\Windows\\System32\\calc.exe" }
      ]},
      "wallpaper": { "source": "ftp", "path": 42, "fit": "zoom",
                     "local": ["D:\\wp\\a.jpg", 7, "", "D:\\wp\\b.png"],
                     "rotate": "yes", "rotate_minutes": 99999 },
      "unknown": { "keep": true }
    })";
    Settings s;
    CHECK(SettingsStore::FromJson(text, s, nullptr));
    CHECK(s.dockVisible == true);  // "yes" 不是布尔值 → 保持默认
    CHECK(s.dockItems.size() == 3);
    if (s.dockItems.size() == 3) {
        // 名称缺失时：普通路径派生文件名，shell: 目标原样保留
        CHECK(s.dockItems[0].name == L"notepad");
        CHECK(s.dockItems[1].name == L"shell:AppsFolder\\Microsoft.WindowsCalculator_8wekyb3d8bbwe!App");
        CHECK(s.dockItems[2].name == L"计算器");
        CHECK(s.dockItems[2].target == L"C:\\Windows\\System32\\calc.exe");
    }
    // 未知取值一律回退默认
    CHECK(s.wallpaper.source == L"none");
    CHECK(s.wallpaper.path.empty());
    CHECK(s.wallpaper.fit == L"fill");
    // 本地壁纸列表：只收非空字符串；轮播开关/间隔类型不对或越界 → 默认
    CHECK(s.wallpaper.localList.size() == 2);
    if (s.wallpaper.localList.size() == 2) {
        CHECK(s.wallpaper.localList[0] == L"D:\\wp\\a.jpg");
        CHECK(s.wallpaper.localList[1] == L"D:\\wp\\b.png");
    }
    CHECK(s.wallpaper.rotate == false);
    CHECK(s.wallpaper.rotateMinutes == 30);

    // 本地壁纸列表有上限，防止异常文件撑大设置
    std::string manyLocal = "{\"wallpaper\":{\"local\":[";
    for (int i = 0; i < 260; ++i) {
        if (i > 0) manyLocal += ",";
        manyLocal += "\"C:\\\\wp\\\\" + std::to_string(i) + ".jpg\"";
    }
    manyLocal += "]}}";
    Settings cappedLocal;
    CHECK(SettingsStore::FromJson(manyLocal, cappedLocal, nullptr));
    CHECK(cappedLocal.wallpaper.localList.size() == xs::kLocalWallpaperMax);

    // 去掉名称中的 .exe/.lnk 后缀
    Settings d;
    CHECK(SettingsStore::FromJson("{\"dock\":{\"items\":[{\"target\":\"D:\\\\Apps\\\\My Tool.lnk\"}]}}", d, nullptr));
    CHECK(d.dockItems.size() == 1 && d.dockItems[0].name == L"My Tool");

    // 条目数量有上限，防止异常文件撑大 Dock
    std::string many = "{\"dock\":{\"items\":[";
    for (int i = 0; i < 100; ++i) {
        if (i > 0) many += ",";
        many += "{\"name\":\"a\",\"target\":\"C:\\\\x.exe\"}";
    }
    many += "]}}";
    Settings capped;
    CHECK(SettingsStore::FromJson(many, capped, nullptr));
    CHECK(capped.dockItems.size() == 64);

    // 根不是对象 / 非法 JSON：拒绝并保持 out 不变
    Settings keep;
    keep.dockVisible = false;
    CHECK(!SettingsStore::FromJson("[]", keep, nullptr));
    CHECK(!SettingsStore::FromJson("{oops", keep, nullptr));
    CHECK(keep.dockVisible == false);
}

void TestStoreSaveLoad() {
    TempDir dir;
    const std::wstring path = dir.path + L"\\settings.json";
    SettingsStore store(path);
    CHECK(store.path() == path);
    CHECK((store.path() == path));

    Settings s;
    s.dockVisible = false;
    s.dockItems = {{L"记事本", L"C:\\Windows\\System32\\notepad.exe"}};
    s.wallpaper.source = L"online";
    s.wallpaper.path = L"C:\\Users\\测试\\AppData\\Local\\XianerShell\\cache\\wall.jpg";
    s.wallpaper.fit = L"tile";
    CHECK(store.Save(s));
    CHECK(FileExists(path));

    // 原子写的临时文件不能残留
    const std::wstring tmp = path + L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
    CHECK(!FileExists(tmp));
    CHECK(!FileExists(path + L".tmp"));

    // 落盘内容：UTF-8 无 BOM，中文原样写入，可直接被 JSON 解析
    const std::string bytes = ReadBytes(path);
    CHECK(bytes.size() > 2);
    CHECK(!(bytes.size() >= 3 && static_cast<unsigned char>(bytes[0]) == 0xEF &&
            static_cast<unsigned char>(bytes[1]) == 0xBB));
    CHECK(bytes.find("记事本") != std::string::npos);
    CHECK(bytes.find("\\u4e2d") == std::string::npos);
    JsonValue parsed;
    CHECK(JsonValue::Parse(bytes, parsed, nullptr));

    Settings loaded;
    CHECK(store.Load(loaded) == SettingsStore::LoadResult::Loaded);
    CHECK(loaded.dockVisible == false);
    CHECK(loaded.dockItems.size() == 1 && loaded.dockItems[0].name == L"记事本" &&
          loaded.dockItems[0].target == L"C:\\Windows\\System32\\notepad.exe");
    CHECK(loaded.wallpaper.source == L"online");
    CHECK(loaded.wallpaper.path == s.wallpaper.path);
    CHECK(loaded.wallpaper.fit == L"tile");

    // 覆盖写：第二次保存整体替换旧文件
    s.dockVisible = true;
    s.dockItems.clear();
    CHECK(store.Save(s));
    CHECK(store.Load(loaded) == SettingsStore::LoadResult::Loaded);
    CHECK(loaded.dockVisible == true && loaded.dockItems.empty());
    CHECK(!FileExists(path + L".bak"));  // 正常覆盖不产生备份
}

void TestStoreMissing() {
    TempDir dir;
    SettingsStore store(dir.path + L"\\missing.json");
    Settings s;
    s.dockVisible = false;
    CHECK(store.Load(s) == SettingsStore::LoadResult::DefaultsMissing);
    CHECK(s.dockVisible == true && s.dockItems.empty());

    // 空路径：不得崩溃，按失败处理
    SettingsStore empty(L"");
    Settings e;
    CHECK(empty.Load(e) == SettingsStore::LoadResult::Failed);
    CHECK(!empty.Save(e));
}

void TestStoreCorrupt() {
    TempDir dir;
    const std::wstring path = dir.path + L"\\settings.json";
    CHECK(WriteBytes(path, "{ this is not json"));
    SettingsStore store(path);
    Settings s;
    s.dockVisible = false;
    CHECK(store.Load(s) == SettingsStore::LoadResult::CorruptBackedUp);
    CHECK(s.dockVisible == true && s.dockItems.empty());
    CHECK(!FileExists(path));
    CHECK(FileExists(path + L".bak"));
    CHECK(ReadBytes(path + L".bak") == "{ this is not json");

    // 合法 JSON 但根不是对象，同样按损坏处理并覆盖旧备份
    CHECK(WriteBytes(path, "[1,2,3]"));
    CHECK(store.Load(s) == SettingsStore::LoadResult::CorruptBackedUp);
    CHECK(ReadBytes(path + L".bak") == "[1,2,3]");

    // 恢复后可以继续正常保存/加载
    CHECK(store.Save(s));
    CHECK(FileExists(path));
    Settings again;
    CHECK(store.Load(again) == SettingsStore::LoadResult::Loaded);
}

void TestStoreOversize() {
    TempDir dir;
    const std::wstring path = dir.path + L"\\settings.json";
    const std::string big(300 * 1024, ' ');
    CHECK(WriteBytes(path, big));
    SettingsStore store(path);
    Settings s;
    CHECK(store.Load(s) == SettingsStore::LoadResult::CorruptBackedUp);
    CHECK(FileExists(path + L".bak"));
}

void TestWallpaperHelpers() {
    using xs::WallpaperFit;
    // 五种填充方式与设置文件里的字符串一一对应
    CHECK(std::wstring(xs::WallpaperFitToString(WallpaperFit::Fill)) == L"fill");
    CHECK(std::wstring(xs::WallpaperFitToString(WallpaperFit::Fit)) == L"fit");
    CHECK(std::wstring(xs::WallpaperFitToString(WallpaperFit::Stretch)) == L"stretch");
    CHECK(std::wstring(xs::WallpaperFitToString(WallpaperFit::Center)) == L"center");
    CHECK(std::wstring(xs::WallpaperFitToString(WallpaperFit::Tile)) == L"tile");
    for (const WallpaperFit fit : {WallpaperFit::Fill, WallpaperFit::Fit, WallpaperFit::Stretch, WallpaperFit::Center,
                                   WallpaperFit::Tile}) {
        CHECK(xs::WallpaperFitFromString(xs::WallpaperFitToString(fit)) == fit);
        CHECK(xs::WallpaperFitLabel(fit)[0] != 0);
    }
    CHECK(xs::WallpaperFitFromString(L"zoom") == WallpaperFit::Fill);
    CHECK(xs::WallpaperFitFromString(L"") == WallpaperFit::Fill);

    // 扩展名白名单不区分大小写
    CHECK(xs::IsSupportedWallpaperFile(L"C:\\pics\\a.jpg"));
    CHECK(xs::IsSupportedWallpaperFile(L"C:\\pics\\a.JPEG"));
    CHECK(xs::IsSupportedWallpaperFile(L"C:\\pics\\a.PNG"));
    CHECK(xs::IsSupportedWallpaperFile(L"C:\\pics\\a.bmp"));
    CHECK(xs::IsSupportedWallpaperFile(L"C:\\pics\\a.gif"));
    CHECK(xs::IsSupportedWallpaperFile(L"D:\\壁纸\\山景.tiff"));
    CHECK(!xs::IsSupportedWallpaperFile(L"C:\\pics\\a.webp"));
    CHECK(!xs::IsSupportedWallpaperFile(L"C:\\pics\\a.mp4"));
    CHECK(!xs::IsSupportedWallpaperFile(L"C:\\pics\\jpg"));
    CHECK(!xs::IsSupportedWallpaperFile(L""));
}

void TestOnlineLibraryHelpers() {
    const std::wstring url = xs::BuildLibraryUrl(L"https://xianer.vip", 2, 12, L"newest");
    CHECK(url == L"https://xianer.vip/wp-json/xianer/v1/wallpapers?page=2&per=12&sort=newest&orientation=landscape");
    const std::wstring featured = xs::BuildLibraryUrl(L"https://xianer.vip", 1, 12, L"yesterday", L"", true);
    CHECK(featured == L"https://xianer.vip/wp-json/xianer/v1/wallpapers?page=1&per=12&sort=yesterday&orientation=landscape&featured=1");
    const std::wstring searched = xs::BuildLibraryUrl(L"https://xianer.vip", 1, 12, L"yesterday", L"雪山", false);
    CHECK(searched == L"https://xianer.vip/wp-json/xianer/v1/wallpapers?page=1&per=12&sort=yesterday&orientation=landscape&q=%E9%9B%AA%E5%B1%B1");

    xs::LibraryPage page;
    std::wstring err;
    const char* good = R"({"page":2,"pages":5,"total":55,"items":[
        {"id":101,"title":"雪山 日出","thumb":"https://xianer.vip/t1.jpg","full":"https://xianer.vip/f1.jpg","width":3840,"height":2160},
        {"id":102,"title":"","thumb":"","full":"https://xianer.vip/f2.png"},
        {"id":103,"full":"https://xianer.vip/f3.jpg"},
        {"title":"没有 id","full":"https://xianer.vip/f4.jpg"},
        {"id":104,"full":""},
        "junk"
    ]})";
    CHECK(xs::ParseLibraryPage(good, page, &err));
    CHECK(page.page == 2 && page.pages == 5 && page.total == 55);
    CHECK(page.items.size() == 3);
    if (page.items.size() == 3) {
        CHECK(page.items[0].id == 101 && page.items[0].title == L"雪山 日出");
        CHECK(page.items[0].width == 3840 && page.items[0].height == 2160);
        CHECK(page.items[0].thumbUrl == L"https://xianer.vip/t1.jpg");
        CHECK(page.items[0].fullUrl == L"https://xianer.vip/f1.jpg");
        // 缺 thumb 时退回原图
        CHECK(page.items[1].id == 102 && page.items[1].thumbUrl == L"https://xianer.vip/f2.png");
        // 缺 title 时保持空串，由界面显示 #id
        CHECK(page.items[2].id == 103 && page.items[2].title.empty());
    }

    xs::LibraryPage keep;
    err.clear();
    CHECK(!xs::ParseLibraryPage("not json", keep, &err) && !err.empty());
    CHECK(!xs::ParseLibraryPage("[]", keep, &err));
    CHECK(xs::ParseLibraryPage("{\"items\":[]}", page, &err));
    CHECK(page.page == 1 && page.pages == 1 && page.items.empty());
}

void TestAccountHelpers() {
    // URL 构造
    CHECK(xs::BuildDeviceCodeUrl(L"https://xianer.vip") == L"https://xianer.vip/wp-json/xianer/v1/device/code");
    CHECK(xs::BuildDeviceTokenUrl(L"https://xianer.vip") == L"https://xianer.vip/wp-json/xianer/v1/device/token");
    CHECK(xs::BuildMeUrl(L"https://xianer.vip") == L"https://xianer.vip/wp-json/xianer/v1/me");
    CHECK(xs::BuildRevokeUrl(L"https://xianer.vip") == L"https://xianer.vip/wp-json/xianer/v1/device/revoke");
    CHECK(xs::BuildBrowserUrl(L"https://xianer.vip/device", L"ABCD-EFGH") ==
          L"https://xianer.vip/device?code=ABCD-EFGH");
    CHECK(xs::BuildBrowserUrl(L"https://xianer.vip/device?x=1", L"ABCD-EFGH") ==
          L"https://xianer.vip/device?x=1&code=ABCD-EFGH");
    CHECK(xs::BuildBrowserUrl(L"https://xianer.vip/device?code=ZZZZ", L"ABCD-EFGH") ==
          L"https://xianer.vip/device?code=ZZZZ");
    CHECK(xs::BuildBrowserUrl(L"", L"ABCD-EFGH").empty());

    // 设备码响应
    xs::DeviceLogin login;
    std::wstring err;
    const char* code = R"({"device_code":"dev123","user_code":"ABCD-EFGH",
        "verification_uri":"https://xianer.vip/device","interval":5,"expires_in":600})";
    CHECK(xs::ParseDeviceLogin(code, login, &err));
    CHECK(login.deviceCode == L"dev123" && login.userCode == L"ABCD-EFGH");
    CHECK(login.browserUrl == L"https://xianer.vip/device?code=ABCD-EFGH");
    CHECK(login.intervalSec == 5 && login.expiresInSec == 600);
    // 间隔与有效期越界时被钳制，缺失时用默认值
    CHECK(xs::ParseDeviceLogin(R"({"device_code":"d","user_code":"u","verification_uri":"https://x/v","interval":0,"expires_in":99999})",
                               login, &err));
    CHECK(login.intervalSec == 1 && login.expiresInSec == 3600);
    CHECK(xs::ParseDeviceLogin(R"({"device_code":"d","user_code":"u","verification_uri":"https://x/v"})", login, &err));
    CHECK(login.intervalSec == 5 && login.expiresInSec == 600);
    xs::DeviceLogin keep;
    err.clear();
    CHECK(!xs::ParseDeviceLogin(R"({"user_code":"u","verification_uri":"https://x/v"})", keep, &err) && !err.empty());
    CHECK(!xs::ParseDeviceLogin("[]", keep, &err));
    CHECK(!xs::ParseDeviceLogin(R"({"device_code":"d","user_code":"u"})", keep, &err));  // 缺 verification_uri

    // 轮询响应
    xs::DevicePollResult poll;
    CHECK(xs::ParseDevicePoll(R"({"status":"pending"})", poll, &err));
    CHECK(poll.status == xs::DevicePollStatus::Pending && poll.token.empty());
    CHECK(xs::ParseDevicePoll(R"({"status":"approved","token":"tok_1"})", poll, &err));
    CHECK(poll.status == xs::DevicePollStatus::Approved && poll.token == L"tok_1");
    CHECK(!xs::ParseDevicePoll(R"({"status":"approved"})", poll, &err));  // 缺令牌
    CHECK(xs::ParseDevicePoll(R"({"status":"expired"})", poll, &err) && poll.status == xs::DevicePollStatus::Expired);
    CHECK(xs::ParseDevicePoll(R"({"status":"denied"})", poll, &err) && poll.status == xs::DevicePollStatus::Denied);
    CHECK(!xs::ParseDevicePoll(R"({"status":"weird"})", poll, &err) && !err.empty());
    CHECK(!xs::ParseDevicePoll("nope", poll, &err));

    // /me 响应与会员有效性
    xs::AccountInfo me;
    CHECK(xs::ParseMe(R"({"id":42,"name":"小仙","vip_level":2,"vip_expire":4102444800})", me, &err));
    CHECK(me.userId == 42 && me.name == L"小仙" && me.vipLevel == 2 && me.vipExpire == 4102444800LL && me.vip);
    CHECK(xs::ParseMe(R"({"id":7,"display_name":"阿明","vip_level":1,"vip_expire":100})", me, &err));
    CHECK(me.name == L"阿明" && !me.vip);  // 已过期
    CHECK(xs::ParseMe(R"({"id":8,"name":"永久","vip_level":1,"vip_expire":0})", me, &err) && me.vip);
    CHECK(xs::ParseMe(R"({"id":9,"name":"普通"})", me, &err) && !me.vip && me.vipLevel == 0);
    CHECK(xs::ParseMe(R"({"id":10})", me, &err) && me.name == L"用户 10");
    CHECK(!xs::ParseMe(R"({"name":"没有 id"})", me, &err));
    CHECK(!xs::ParseMe("[]", me, &err));
    CHECK(xs::IsAccountVip(1, 0, 1000));
    CHECK(xs::IsAccountVip(1, 1001, 1000));
    CHECK(!xs::IsAccountVip(1, 1000, 1000));
    CHECK(!xs::IsAccountVip(0, 0, 1000));

    // 设置里的账号缓存：往返 + 越界清洗
    xs::Settings a;
    a.account.linked = true;
    a.account.name = L"小仙";
    a.account.vipLevel = 2;
    a.account.vipExpire = 1900000000;
    a.account.vipCheckedAt = 1800000000;
    xs::Settings b;
    CHECK(xs::SettingsStore::FromJson(xs::SettingsStore::ToJson(a), b));
    CHECK(b.account.linked && b.account.name == L"小仙" && b.account.vipLevel == 2);
    CHECK(b.account.vipExpire == 1900000000 && b.account.vipCheckedAt == 1800000000);
    xs::Settings c;
    CHECK(xs::SettingsStore::FromJson(R"({"account":{"linked":"yes","name":123,"vip_level":99,"vip_expire":-5}})", c));
    CHECK(!c.account.linked && c.account.name.empty() && c.account.vipLevel == 0 && c.account.vipExpire == 0);
}

void TestAppIndex() {
    // 快捷方式名清洗
    CHECK(xs::CleanShortcutName(L"Google Chrome.lnk") == L"Google Chrome");
    CHECK(xs::CleanShortcutName(L"Calculator.LNK") == L"Calculator");
    CHECK(xs::CleanShortcutName(L"  Visual   Studio  Code .lnk") == L"Visual Studio Code");
    CHECK(xs::CleanShortcutName(L"notepad.exe.lnk") == L"notepad.exe");
    CHECK(xs::CleanShortcutName(L"no-extension") == L"no-extension");
    CHECK(xs::CleanShortcutName(L"Site.url") == L"Site");
    CHECK(xs::CleanShortcutName(L".lnk").empty());

    // 不想看到的快捷方式
    CHECK(xs::IsUnwantedShortcut(L"卸载 微信"));
    CHECK(xs::IsUnwantedShortcut(L"Uninstall Foo"));
    CHECK(xs::IsUnwantedShortcut(L"帮助文档"));
    CHECK(xs::IsUnwantedShortcut(L"Readme"));
    CHECK(xs::IsUnwantedShortcut(L"检查更新"));
    CHECK(!xs::IsUnwantedShortcut(L"Google Chrome"));
    CHECK(!xs::IsUnwantedShortcut(L"计算器"));
    CHECK(!xs::IsUnwantedShortcut(L"Visual Studio Code"));

    // 目录扫描：递归、跳过 Startup、过滤、同名去重、排序、上限
    wchar_t tmp[MAX_PATH]{};
    GetTempPathW(MAX_PATH, tmp);
    const std::wstring root = std::wstring(tmp) + L"xianer_appindex_" + std::to_wstring(GetCurrentProcessId());
    auto mkdir = [](const std::wstring& d) { CreateDirectoryW(d.c_str(), nullptr); };
    auto mkfile = [](const std::wstring& f) {
        HANDLE h = CreateFileW(f.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    };
    mkdir(root);
    mkdir(root + L"\\Sub");
    mkdir(root + L"\\Startup");
    mkdir(root + L"\\启动");
    mkfile(root + L"\\B.lnk");
    mkfile(root + L"\\A.lnk");
    mkfile(root + L"\\readme.lnk");
    mkfile(root + L"\\notes.txt");
    mkfile(root + L"\\Startup\\boot.lnk");
    mkfile(root + L"\\启动\\开机.lnk");
    mkfile(root + L"\\Sub\\a.lnk");  // 与根目录 A.lnk 同名（不区分大小写），应被去重
    mkfile(root + L"\\Sub\\C.lnk");
    mkfile(root + L"\\Sub\\卸载工具.lnk");

    std::vector<xs::AppEntry> apps = xs::ScanShortcutDirs({root}, 240);
    CHECK(apps.size() == 3);
    if (apps.size() == 3) {
        CHECK(apps[0].name == L"A" && apps[1].name == L"B" && apps[2].name == L"C");
        CHECK(apps[2].path == root + L"\\Sub\\C.lnk");
    }
    CHECK(xs::ScanShortcutDirs({root}, 2).size() == 2);
    CHECK(xs::ScanShortcutDirs({root + L"\\missing"}, 10).empty());
    CHECK(xs::ScanShortcutDirs({}, 10).empty());

    // 桌面快捷方式：只扫顶层（不递归）、含 .url、过滤不需要的
    {
        const std::wstring desk = root + L"\\Desk";
        mkdir(desk);
        mkfile(desk + L"\\Chrome.lnk");
        mkfile(desk + L"\\Site.url");
        mkfile(desk + L"\\卸载.lnk");
        mkfile(desk + L"\\skip.txt");
        SetEnvironmentVariableW(L"XIANER_DESKTOP_DIR", desk.c_str());
        const std::vector<xs::AppEntry> deskApps = xs::ScanDesktopApps(240);
        SetEnvironmentVariableW(L"XIANER_DESKTOP_DIR", nullptr);
        CHECK(deskApps.size() == 2);
        if (deskApps.size() == 2) {
            CHECK(deskApps[0].name == L"Chrome" && deskApps[1].name == L"Site");
        }
        DeleteFileW((desk + L"\\Chrome.lnk").c_str());
        DeleteFileW((desk + L"\\Site.url").c_str());
        DeleteFileW((desk + L"\\卸载.lnk").c_str());
        DeleteFileW((desk + L"\\skip.txt").c_str());
        RemoveDirectoryW(desk.c_str());
    }

    // 清理
    DeleteFileW((root + L"\\B.lnk").c_str());
    DeleteFileW((root + L"\\A.lnk").c_str());
    DeleteFileW((root + L"\\readme.lnk").c_str());
    DeleteFileW((root + L"\\notes.txt").c_str());
    DeleteFileW((root + L"\\Startup\\boot.lnk").c_str());
    DeleteFileW((root + L"\\启动\\开机.lnk").c_str());
    DeleteFileW((root + L"\\Sub\\a.lnk").c_str());
    DeleteFileW((root + L"\\Sub\\C.lnk").c_str());
    DeleteFileW((root + L"\\Sub\\卸载工具.lnk").c_str());
    RemoveDirectoryW((root + L"\\Startup").c_str());
    RemoveDirectoryW((root + L"\\启动").c_str());
    RemoveDirectoryW((root + L"\\Sub").c_str());
    RemoveDirectoryW(root.c_str());
}


void TestTaskbarMirrorHelpers() {
    using xs::MirrorAumidFromAutomationId;
    using xs::MirrorDisplayName;
    using xs::MirrorIconSourceForAumid;
    using xs::MirrorItem;
    using xs::MirrorItemsEqual;

    // 任务栏按钮名称清理：中文/英文、单窗口/多窗口、已固定后缀
    CHECK(MirrorDisplayName(L"记事本 - 1 个运行窗口") == L"记事本");
    CHECK(MirrorDisplayName(L"文件资源管理器 - 2 个运行窗口 已固定") == L"文件资源管理器");
    CHECK(MirrorDisplayName(L"Microsoft Edge - 1 个运行窗口 已固定") == L"Microsoft Edge");
    CHECK(MirrorDisplayName(L"Notepad - 2 running windows Pinned") == L"Notepad");
    CHECK(MirrorDisplayName(L"Google Chrome - 1 running window") == L"Google Chrome");
    CHECK(MirrorDisplayName(L"Google Chrome") == L"Google Chrome");
    CHECK(MirrorDisplayName(L"  终端 已固定  ") == L"终端");
    // 不含计数后缀的连字符标题保持原样
    CHECK(MirrorDisplayName(L"foo - bar") == L"foo - bar");
    CHECK(MirrorDisplayName(L"foo - 3 things") == L"foo - 3 things");
    CHECK(MirrorDisplayName(L"") == L"");

    // AUMID 提取与图标解析名
    CHECK(MirrorAumidFromAutomationId(L"Appid: MSEdge") == L"MSEdge");
    CHECK(MirrorAumidFromAutomationId(L"Appid: Microsoft.WindowsNotepad_8wekyb3d8bbwe!App") ==
          L"Microsoft.WindowsNotepad_8wekyb3d8bbwe!App");
    CHECK(MirrorAumidFromAutomationId(L"  Appid:   org.erb.vortex ") == L"org.erb.vortex");
    CHECK(MirrorAumidFromAutomationId(L"plain-id") == L"plain-id");
    CHECK(MirrorAumidFromAutomationId(L"") == L"");
    CHECK(MirrorIconSourceForAumid(L"MSEdge") == L"shell:AppsFolder\\MSEdge");
    CHECK(MirrorIconSourceForAumid(L"") == L"");

    // 快照 diff：id / 标题 / 图标来源 / 顺序 任一变化都要算变化
    std::vector<MirrorItem> a = {{L"MSEdge", L"Microsoft Edge", L"shell:AppsFolder\\MSEdge"},
                                 {L"org.erb.vortex", L"蓝海加速", L"shell:AppsFolder\\org.erb.vortex"}};
    std::vector<MirrorItem> b = a;
    CHECK(MirrorItemsEqual(a, b));
    b[1].title = L"蓝海加速 - 2";
    CHECK(!MirrorItemsEqual(a, b));
    b = a;
    std::swap(b[0], b[1]);
    CHECK(!MirrorItemsEqual(a, b));
    b = a;
    b.push_back({L"hwnd:1234", L"记事本", L"C:////Windows////System32////notepad.exe"});
    CHECK(!MirrorItemsEqual(a, b));
    b.clear();
    CHECK(!MirrorItemsEqual(a, b));
    CHECK(MirrorItemsEqual(b, {}));
}

void TestTrayMirrorHelpers() {
    using xs::MirrorTrayItemsEqual;
    using xs::TrayCleanName;
    using xs::TrayGlyphFromText;
    using xs::TrayItem;
    using xs::TrayItemId;

    // tooltip → 显示名：取第一行、去首尾空白
    CHECK(TrayCleanName(L" 网络 XSR\nInternet 访问") == L"网络 XSR");
    CHECK(TrayCleanName(L" 显示隐藏的图标") == L"显示隐藏的图标");
    CHECK(TrayCleanName(L"音量 扬声器 (X6(D3:F4)): 100%") == L"音量 扬声器 (X6(D3:F4)): 100%");
    CHECK(TrayCleanName(L" 标题 \r\n第二行") == L"标题");
    CHECK(TrayCleanName(L"") == L"");
    CHECK(TrayCleanName(L"   \n  ") == L"");

    // 图标字形：只接受单个非空白字符
    CHECK(TrayGlyphFromText(L"\uE839") == L"\uE839");
    CHECK(TrayGlyphFromText(L"\uE995") == L"\uE995");
    CHECK(TrayGlyphFromText(L"") == L"");
    CHECK(TrayGlyphFromText(L" ") == L"");
    CHECK(TrayGlyphFromText(L"ab") == L"");
    CHECK(TrayGlyphFromText(L"上午8:29") == L"");

    // 稳定 id：字形按钮用类名+字形，应用图标用名字
    CHECK(TrayItemId(L"SystemTray.AccentButton", L"\uE839", L"网络 XSR", 0) == L"tray:AccentButton:\uE839");
    CHECK(TrayItemId(L"SystemTray.OmniButtonRight", L"\uE995", L"音量", 1) == L"tray:OmniButtonRight:\uE995");
    CHECK(TrayItemId(L"SystemTray.NormalButton", L"", L"WorkBuddy", 2) == L"tray:app:WorkBuddy");
    CHECK(TrayItemId(L"SystemTray.NormalButton", L"", L"", 3) == L"tray:app:#3");

    // 快照 diff：任一字段或顺序变化都算变化
    std::vector<TrayItem> a = {
        {L"tray:app:WorkBuddy", L"WorkBuddy", L"", L"C:\\Apps\\WorkBuddy.exe", L"SystemTray.NormalButton"},
        {L"tray:AccentButton:\uE839", L"网络 XSR", L"\uE839", L"", L"SystemTray.AccentButton"},
        {L"tray:OmniButtonRight:\uE995", L"音量", L"\uE995", L"", L"SystemTray.OmniButtonRight"},
    };
    CHECK(MirrorTrayItemsEqual(a, a));
    std::vector<TrayItem> b = a;
    b[1].name = L"网络";
    CHECK(!MirrorTrayItemsEqual(a, b));
    b = a;
    b[2].glyph = L"\uE996";
    CHECK(!MirrorTrayItemsEqual(a, b));
    b = a;
    b[0].iconSource.clear();
    CHECK(!MirrorTrayItemsEqual(a, b));
    b = a;
    b[0].className = L"SystemTray.AccentButton";
    CHECK(!MirrorTrayItemsEqual(a, b));
    b = a;
    std::swap(b[0], b[1]);
    CHECK(!MirrorTrayItemsEqual(a, b));
    b = a;
    b.push_back({L"tray:NormalButton:\uE971", L"显示隐藏的图标", L"\uE971", L"", L"SystemTray.NormalButton"});
    CHECK(!MirrorTrayItemsEqual(a, b));
    b.clear();
    CHECK(MirrorTrayItemsEqual(b, {}));
}

void TestHiddenIconsEqual() {
    using xs::HiddenTrayIcon;
    using xs::MirrorHiddenIconsEqual;

    std::vector<HiddenTrayIcon> a = {
        {L"WorkBuddy", 40, 39, std::vector<uint32_t>(40 * 39, 0)},
        {L"", 40, 39, std::vector<uint32_t>(40 * 39, 0)},
    };
    CHECK(MirrorHiddenIconsEqual(a, a));
    std::vector<HiddenTrayIcon> b = a;
    b[0].name = L"Xianer";
    CHECK(!MirrorHiddenIconsEqual(a, b));
    b = a;
    b[1].w = 41;
    CHECK(!MirrorHiddenIconsEqual(a, b));
    b = a;
    b.pop_back();
    CHECK(!MirrorHiddenIconsEqual(a, b));
    b = a;
    std::swap(b[0], b[1]);
    CHECK(!MirrorHiddenIconsEqual(a, b));
    // 像素内容不同但名字/尺寸相同不算变化（避免每次抓图都触发重新发布）
    b = a;
    b[0].bgra[0] = 0x00123456;
    CHECK(MirrorHiddenIconsEqual(a, b));
    CHECK(MirrorHiddenIconsEqual({}, {}));
}

void TestSettingsDockTray() {
    Settings s;
    CHECK(s.dockTray);
    s.dockTray = false;
    const std::string json = SettingsStore::ToJson(s);
    CHECK(json.find("\"tray\": false") != std::string::npos);
    Settings back;
    std::string err;
    CHECK(SettingsStore::FromJson(json, back, &err));
    CHECK(!back.dockTray);
    // 旧文件没有 dock.tray 时默认开启
    Settings old;
    CHECK(SettingsStore::FromJson("{\"version\":1,\"dock\":{\"visible\":true,\"items\":[]}}", old, &err));
    CHECK(old.dockTray);
    // 类型不符时保留默认
    Settings bad;
    CHECK(SettingsStore::FromJson("{\"dock\":{\"tray\":\"no\"}}", bad, &err));
    CHECK(bad.dockTray);
    Settings bad2;
    CHECK(SettingsStore::FromJson("{\"dock\":{\"tray\":1}}", bad2, &err));
    CHECK(bad2.dockTray);
}

void TestSettingsHideTaskbar() {
    using xs::TaskbarOffscreenShift;
    using xs::TaskbarStateAutoHidden;

    Settings s;
    CHECK(!s.dockHideTaskbar);
    s.dockHideTaskbar = true;
    const std::string json = SettingsStore::ToJson(s);
    CHECK(json.find("\"hide_taskbar\": true") != std::string::npos);
    Settings back;
    std::string err;
    CHECK(SettingsStore::FromJson(json, back, &err));
    CHECK(back.dockHideTaskbar);
    // 旧文件没有 dock.hide_taskbar 时默认关闭
    Settings old;
    CHECK(SettingsStore::FromJson("{\"version\":1,\"dock\":{\"visible\":true,\"items\":[]}}", old, &err));
    CHECK(!old.dockHideTaskbar);
    // 类型不符时保留默认
    Settings bad;
    CHECK(SettingsStore::FromJson("{\"dock\":{\"hide_taskbar\":\"yes\"}}", bad, &err));
    CHECK(!bad.dockHideTaskbar);

    // 浮动显示（floating）：默认关闭、写盘/读盘往返、类型不符保持默认
    CHECK(!s.dockFloating);
    s.dockFloating = true;
    const std::string jsonFloat = SettingsStore::ToJson(s);
    CHECK(jsonFloat.find("\"floating\": true") != std::string::npos);
    Settings backFloat;
    CHECK(SettingsStore::FromJson(jsonFloat, backFloat, &err));
    CHECK(backFloat.dockFloating);
    Settings oldFloat;
    CHECK(SettingsStore::FromJson("{\"version\":1,\"dock\":{\"visible\":true,\"items\":[]}}", oldFloat, &err));
    CHECK(!oldFloat.dockFloating);
    Settings badFloat;
    CHECK(SettingsStore::FromJson("{\"dock\":{\"floating\":\"yes\"}}", badFloat, &err));
    CHECK(!badFloat.dockFloating);

    // 纯函数：任务栏在屏幕下半部 → 向下移出；上半部 → 向上移出；留 4px 余量
    RECT tb{0, 2060, 3840, 2160};
    RECT mon{0, 0, 3840, 2160};
    LONG dx = 0;
    LONG dy = 0;
    CHECK(TaskbarOffscreenShift(tb, mon, &dx, &dy));
    CHECK(dx == 0 && dy == 104);  // 2160 - 2060 = 100 高度 + 4 余量
    tb = {0, 0, 3840, 100};
    CHECK(TaskbarOffscreenShift(tb, mon, &dx, &dy));
    CHECK(dx == 0 && dy == -104);
    // 非法输入
    CHECK(!TaskbarOffscreenShift({0, 0, 0, 0}, mon, &dx, &dy));
    CHECK(!TaskbarOffscreenShift(tb, mon, nullptr, &dy));
    // ABM_GETSTATE 的 ABS_AUTOHIDE 位
    CHECK(TaskbarStateAutoHidden(0x1));
    CHECK(TaskbarStateAutoHidden(0x3));
    CHECK(!TaskbarStateAutoHidden(0x0));
    CHECK(!TaskbarStateAutoHidden(0x2));
}

void TestAutoStartHelpers() {
    using xs::AutoStartCommandLine;
    using xs::AutoStartMatchesExe;
    using xs::IsAutoStartEnabled;
    using xs::SetAutoStartEnabled;

    // 命令行格式与比较
    CHECK(AutoStartCommandLine(L"C:\\Apps\\Xianer Shell.exe") == L"\"C:\\Apps\\Xianer Shell.exe\"");
    CHECK(AutoStartCommandLine(L"\"C:\\Apps\\a.exe\"") == L"\"C:\\Apps\\a.exe\"");
    CHECK(AutoStartCommandLine(L"").empty());
    CHECK(AutoStartMatchesExe(L"\"C:\\Apps\\Xianer Shell.exe\"", L"C:\\Apps\\Xianer Shell.exe"));
    CHECK(AutoStartMatchesExe(L"  \"c:\\apps\\xianer shell.EXE\"  ", L"C:\\Apps\\Xianer Shell.exe"));
    CHECK(AutoStartMatchesExe(L"C:\\Apps\\Xianer.exe --tray", L"C:\\Apps\\Xianer.exe"));
    CHECK(AutoStartMatchesExe(L"C:\\Apps\\Xianer.exe", L"C:\\Apps\\Xianer.exe"));
    CHECK(!AutoStartMatchesExe(L"\"C:\\Apps\\Other.exe\"", L"C:\\Apps\\Xianer.exe"));
    CHECK(!AutoStartMatchesExe(L"", L"C:\\Apps\\Xianer.exe"));
    CHECK(!AutoStartMatchesExe(L"\"C:\\Apps\\Xianer.exe\"", L""));

    // 注册表往返：用临时值名，测试后清理，不碰真正的自启项
    const std::wstring valueName = L"XianerShellTest_" + std::to_wstring(GetCurrentProcessId());
    const std::wstring exe = L"C:\\Program Files\\Xianer Shell\\XianerShell.exe";
    CHECK(SetAutoStartEnabled(false, exe, valueName));
    CHECK(!IsAutoStartEnabled(L"", valueName));
    CHECK(!IsAutoStartEnabled(exe, valueName));
    CHECK(SetAutoStartEnabled(true, exe, valueName));
    CHECK(IsAutoStartEnabled(exe, valueName));
    CHECK(IsAutoStartEnabled(L"", valueName));
    CHECK(!IsAutoStartEnabled(L"D:\\other\\XianerShell.exe", valueName));
    CHECK(SetAutoStartEnabled(false, exe, valueName));
    CHECK(!IsAutoStartEnabled(exe, valueName));
    CHECK(!IsAutoStartEnabled(L"", valueName));
    CHECK(SetAutoStartEnabled(false, exe, valueName));  // 重复删除是 no-op
}

void TestMediaTruncate() {
    using xs::MediaTruncate;
    CHECK(MediaTruncate(L"", 5).empty());
    CHECK(MediaTruncate(L"abc", 5) == L"abc");
    CHECK(MediaTruncate(L"abcde", 5) == L"abcde");
    CHECK(MediaTruncate(L"abcdef", 5) == L"abcd…");
    CHECK(MediaTruncate(L"abcdef", 2) == L"ab");
    CHECK(MediaTruncate(L"abcdef", 1) == L"a");
    CHECK(MediaTruncate(L"abcdef", 0).empty());
}

void TestSpectrum() {
    using xs::kSpectrumBands;
    using xs::kSpectrumFftSize;
    using xs::SpectrumBandCenterHz;
    using xs::SpectrumComputeDb;
    using xs::SpectrumFft;

    // FFT 脉冲与单频旋转因子
    {
        float re[4] = {1, 0, 0, 0};
        float im[4] = {0, 0, 0, 0};
        SpectrumFft(re, im, 4);
        for (int i = 0; i < 4; ++i) CHECK(std::fabs(re[i] - 1.0f) < 1e-5f && std::fabs(im[i]) < 1e-5f);
        float re2[4] = {0, 1, 0, 0};
        float im2[4] = {0, 0, 0, 0};
        SpectrumFft(re2, im2, 4);
        CHECK(std::fabs(re2[0] - 1.0f) < 1e-5f && std::fabs(im2[0]) < 1e-5f);
        CHECK(std::fabs(re2[1]) < 1e-5f && std::fabs(im2[1] + 1.0f) < 1e-5f);
        CHECK(std::fabs(re2[2] + 1.0f) < 1e-5f && std::fabs(im2[2]) < 1e-5f);
        CHECK(std::fabs(re2[3]) < 1e-5f && std::fabs(im2[3] - 1.0f) < 1e-5f);
    }

    // 频段中心频率：对数分频、单调递增，末段受采样率 0.45 上限约束
    {
        float prev = 0.0f;
        for (int b = 0; b < kSpectrumBands; ++b) {
            const float fc = SpectrumBandCenterHz(b, kSpectrumBands, 48000.0f);
            CHECK(fc > prev);
            prev = fc;
        }
        CHECK(prev > 10000.0f && prev <= 13000.0f);
        CHECK(SpectrumBandCenterHz(0, kSpectrumBands, 48000.0f) < 120.0f);
        CHECK(SpectrumBandCenterHz(kSpectrumBands - 1, kSpectrumBands, 8000.0f) <= 3600.0f);
        CHECK(SpectrumBandCenterHz(0, 0, 48000.0f) == 0.0f);
        CHECK(SpectrumBandCenterHz(0, kSpectrumBands, 0.0f) == 0.0f);
    }

    const float sr = 48000.0f;
    const int n = kSpectrumFftSize;
    std::vector<float> sig(static_cast<size_t>(n));
    float db[kSpectrumBands];
    auto peakOf = [&]() {
        int peak = 0;
        for (int b = 1; b < kSpectrumBands; ++b) {
            if (db[b] > db[peak]) peak = b;
        }
        return peak;
    };

    // 静音 → 全部 -140 dBFS
    std::fill(sig.begin(), sig.end(), 0.0f);
    SpectrumComputeDb(sig.data(), n, sr, db, kSpectrumBands);
    for (int b = 0; b < kSpectrumBands; ++b) CHECK(db[b] < -120.0f);  // -140 + 最多 +12dB 倾斜

    // 1 kHz 正弦（幅度 0.5）：能量落在 1 kHz 所在频段，峰值约 -6 dBFS，其它频段明显更低
    for (int i = 0; i < n; ++i) {
        sig[static_cast<size_t>(i)] = 0.5f * std::sin(2.0f * 3.14159265f * 1000.0f * static_cast<float>(i) / sr);
    }
    SpectrumComputeDb(sig.data(), n, sr, db, kSpectrumBands);
    const int peak1k = peakOf();
    const float fc1k = SpectrumBandCenterHz(peak1k, kSpectrumBands, sr);
    CHECK(fc1k > 700.0f && fc1k < 1500.0f);
    CHECK(db[peak1k] > -15.0f && db[peak1k] < 0.0f);
    for (int b = 0; b < kSpectrumBands; ++b) {
        if (std::abs(b - peak1k) > 3) CHECK(db[b] < db[peak1k] - 20.0f);
    }

    // 4 kHz 正弦的峰值频段应高于 1 kHz 的峰值频段
    for (int i = 0; i < n; ++i) {
        sig[static_cast<size_t>(i)] = 0.5f * std::sin(2.0f * 3.14159265f * 4000.0f * static_cast<float>(i) / sr);
    }
    SpectrumComputeDb(sig.data(), n, sr, db, kSpectrumBands);
    const int peak4k = peakOf();
    CHECK(peak4k > peak1k);
    CHECK(db[peak4k] > -18.0f && db[peak4k] < 0.0f);

    // 极小幅度（0.0001 ≈ -80 dBFS）→ 峰值也远低于 -70 dBFS
    for (int i = 0; i < n; ++i) {
        sig[static_cast<size_t>(i)] = 0.0001f * std::sin(2.0f * 3.14159265f * 1000.0f * static_cast<float>(i) / sr);
    }
    SpectrumComputeDb(sig.data(), n, sr, db, kSpectrumBands);
    const int peakQuiet = peakOf();
    CHECK(db[peakQuiet] < -70.0f);

    // 非法输入不崩溃、输出填 -140
    float out[kSpectrumBands];
    for (int b = 0; b < kSpectrumBands; ++b) out[b] = 1.0f;
    SpectrumComputeDb(nullptr, n, sr, out, kSpectrumBands);
    for (int b = 0; b < kSpectrumBands; ++b) CHECK(out[b] <= -120.0f);
    for (int b = 0; b < kSpectrumBands; ++b) out[b] = 1.0f;
    SpectrumComputeDb(sig.data(), 0, sr, out, kSpectrumBands);
    for (int b = 0; b < kSpectrumBands; ++b) CHECK(out[b] <= -120.0f);
}

void TestSysMonitor() {
    using xs::FormatNetRate;
    using xs::SystemMonitor;
    CHECK(FormatNetRate(0.0) == L"0 B/s");
    CHECK(FormatNetRate(-5.0) == L"0 B/s");
    CHECK(FormatNetRate(512.0) == L"512 B/s");
    CHECK(FormatNetRate(1023.0) == L"1023 B/s");
    CHECK(FormatNetRate(1024.0) == L"1.0 KB/s");
    CHECK(FormatNetRate(1536.0) == L"1.5 KB/s");
    CHECK(FormatNetRate(150.0 * 1024.0) == L"150 KB/s");
    CHECK(FormatNetRate(1024.0 * 1024.0 * 2.0) == L"2.0 MB/s");
    CHECK(FormatNetRate(1024.0 * 1024.0 * 1024.0 * 1.5) == L"1.5 GB/s");

    SystemMonitor mon;
    const auto a = mon.Sample();
    CHECK(a.memTotalMB > 0);
    CHECK(a.memPercent >= 0.0f && a.memPercent <= 100.0f);
    CHECK(a.cpuPercent >= 0.0f && a.cpuPercent <= 100.0f);
    CHECK(a.memUsedMB <= a.memTotalMB);
    CHECK(a.diskReadBytesPerSec >= 0.0 && a.diskWriteBytesPerSec >= 0.0);
    ::Sleep(30);
    const auto b = mon.Sample();
    CHECK(b.memTotalMB == a.memTotalMB);
    CHECK(b.cpuPercent >= 0.0f && b.cpuPercent <= 100.0f);
    CHECK(b.netRecvBytesPerSec >= 0.0 && b.netSendBytesPerSec >= 0.0);
    CHECK(b.diskReadBytesPerSec >= 0.0 && b.diskWriteBytesPerSec >= 0.0);
    CHECK(std::isfinite(b.diskReadBytesPerSec) && std::isfinite(b.diskWriteBytesPerSec));
}

void TestIslandFormat() {
    using xs::IslandFormatClock;
    using xs::IslandFormatDate;
    using xs::IslandFormatStatsLine;
    using xs::SystemStats;

    SYSTEMTIME st{};
    st.wYear = 2026;
    st.wMonth = 12;
    st.wDay = 31;
    st.wHour = 23;
    st.wMinute = 41;
    st.wSecond = 7;
    st.wDayOfWeek = 4;  // 2026-12-31 是周四
    CHECK(IslandFormatClock(st) == L"23:41");
    CHECK(IslandFormatClock(SYSTEMTIME{}) == L"00:00");
    CHECK(IslandFormatDate(st) == L"12月31日 周四");
    st.wMonth = 1;
    st.wDay = 4;
    st.wDayOfWeek = 0;
    CHECK(IslandFormatDate(st) == L"1月4日 周日");
    st.wDayOfWeek = 6;
    CHECK(IslandFormatDate(st) == L"1月4日 周六");
    st.wDayOfWeek = 99;  // 越界回退到周日，不越界访问
    CHECK(IslandFormatDate(st) == L"1月4日 周日");

    SystemStats stats;
    stats.cpuPercent = 12.4f;
    stats.memPercent = 63.6f;
    CHECK(IslandFormatStatsLine(stats) == L"CPU 12%  内存 64%");
    stats.cpuPercent = 0.0f;
    stats.memPercent = 100.0f;
    CHECK(IslandFormatStatsLine(stats) == L"CPU 0%  内存 100%");

    // 磁盘读写速率行
    using xs::IslandFormatDiskLine;
    CHECK(IslandFormatDiskLine(SystemStats{}) == L"磁盘 读 0 B/s  写 0 B/s");
    stats.diskReadBytesPerSec = 12.3 * 1024.0 * 1024.0;
    stats.diskWriteBytesPerSec = 1536.0;
    CHECK(IslandFormatDiskLine(stats) == L"磁盘 读 12.3 MB/s  写 1.5 KB/s");
    stats.diskReadBytesPerSec = 0.0;
    stats.diskWriteBytesPerSec = 512.0;
    CHECK(IslandFormatDiskLine(stats) == L"磁盘 读 0 B/s  写 512 B/s");

    // 完整时钟、月日、星期、进度百分比
    using xs::IslandFormatFullClock;
    using xs::IslandFormatMonthDay;
    using xs::IslandTimeProgressPercent;
    using xs::IslandWeekProgressPercent;
    using xs::IslandWeekdayShort;
    CHECK(IslandFormatFullClock(st) == L"23:41:07");
    st.wMonth = 1;
    st.wDay = 1;
    CHECK(IslandFormatMonthDay(st) == L"1月1日");
    CHECK(std::wstring(IslandWeekdayShort(5)) == L"周五");
    CHECK(std::wstring(IslandWeekdayShort(-1)) == L"周日");
    CHECK(std::wstring(IslandWeekdayShort(99)) == L"周日");
    // 参考截图：19:13 周五 -> 今日 80%，本周 69%
    CHECK(IslandTimeProgressPercent(19 * 60 + 13) == 80);
    CHECK(IslandWeekProgressPercent(4, 19 * 60 + 13) == 69);
    CHECK(IslandTimeProgressPercent(0) == 0);
    CHECK(IslandTimeProgressPercent(1440) == 100);
    CHECK(IslandWeekProgressPercent(0, 0) == 0);
    CHECK(IslandWeekProgressPercent(6, 1440) == 100);
    CHECK(IslandTimeProgressPercent(-5) == 0);
    CHECK(IslandWeekProgressPercent(99, 99999) == 100);
}

void TestLunarCalendar() {
    using namespace xs;

    // ISO 周：2027-01-01 是周五，属 2026 年第 53 周
    CHECK(IsoWeekNumber(2027, 1, 1) == 53);
    CHECK(IsoWeekNumber(2026, 12, 31) == 53);
    CHECK(IsoWeekNumber(2026, 1, 1) == 1);
    CHECK(IsoWeekNumber(2024, 12, 30) == 1);  // 属 2025-W01
    CHECK(IsoWeekNumber(2027, 1, 4) == 1);
    CHECK(IsoWeekNumber(2023, 1, 1) == 52);
    // 周一=0..周日=6
    CHECK(MondayBasedWeekday(2027, 1, 1) == 4);
    CHECK(MondayBasedWeekday(2027, 1, 4) == 0);
    CHECK(MondayBasedWeekday(2027, 1, 3) == 6);
    CHECK(DaysInMonth(2024, 2) == 29);
    CHECK(DaysInMonth(2025, 2) == 28);
    CHECK(DaysInMonth(2027, 1) == 31);

    // 公历转农历：参考日期 2027-01-01 = 冬月廿四
    LunarDate ld = SolarToLunar(2027, 1, 1);
    CHECK(ld.valid() && ld.year == 2026 && ld.month == 11 && ld.day == 24 && !ld.leap);
    CHECK(LunarDateText(ld) == L"冬月廿四");
    CHECK(LunarMonthName(11) == L"冬月");
    CHECK(LunarMonthName(12) == L"腊月");
    CHECK(LunarDayName(1) == L"初一");
    CHECK(LunarDayName(10) == L"初十");
    CHECK(LunarDayName(21) == L"廿一");
    CHECK(LunarDayName(30) == L"三十");

    // 春节（正月初一）
    CHECK(LunarDateText(SolarToLunar(2024, 2, 10)) == L"正月初一");
    CHECK(LunarDateText(SolarToLunar(2025, 1, 29)) == L"正月初一");
    CHECK(LunarDateText(SolarToLunar(2026, 2, 17)) == L"正月初一");
    CHECK(LunarDateText(SolarToLunar(2027, 2, 6)) == L"正月初一");
    CHECK(LunarFestival(2024, 2, 10) == L"春节");
    CHECK(LunarDateText(SolarToLunar(2027, 2, 5)) == L"腊月廿九");
    CHECK(LunarFestival(2027, 2, 5) == L"除夕");
    // 闰月：2023 闰二月（2023-03-22 闰二月初一），2025 闰六月（2025-07-25 闰六月初一）
    ld = SolarToLunar(2023, 3, 22);
    CHECK(ld.valid() && ld.month == 2 && ld.day == 1 && ld.leap);
    CHECK(LunarDateText(ld) == L"闰二月初一");
    ld = SolarToLunar(2025, 7, 25);
    CHECK(ld.valid() && ld.month == 6 && ld.day == 1 && ld.leap);
    CHECK(LunarDateText(ld) == L"闰六月初一");
    CHECK(LunarDateText(SolarToLunar(2023, 3, 21)) == L"二月三十");
    CHECK(LunarDateText(SolarToLunar(2025, 7, 24)) == L"六月三十");

    // 农历节日
    CHECK(LunarFestival(2027, 1, 15) == L"腊八节");
    CHECK(LunarFestival(2026, 3, 3) == L"元宵节");
    CHECK(LunarFestival(2026, 6, 19) == L"端午节");
    CHECK(LunarFestival(2026, 9, 25) == L"中秋节");
    // 公历节日优先
    CHECK(SolarFestival(2027, 1, 1) == L"元旦节");
    CHECK(FestivalName(2027, 1, 1) == L"元旦节");
    CHECK(FestivalName(2027, 10, 1) == L"国庆节");
    CHECK(FestivalName(2027, 1, 6).empty());

    // 节气：2027-01-05 小寒，2027-01-20 大寒
    CHECK(SolarTermName(2027, 1, 5) == L"小寒");
    CHECK(SolarTermName(2027, 1, 20) == L"大寒");
    CHECK(SolarTermName(2027, 1, 6).empty());
    CHECK(SolarTermName(2026, 12, 22) == L"冬至");
    CHECK(SolarTermName(2027, 2, 4) == L"立春");
    CHECK(SolarTermName(2027, 3, 21) == L"春分");

    // 边界：超出历法范围返回无效
    CHECK(!SolarToLunar(1899, 12, 31).valid());
    CHECK(!SolarToLunar(1900, 1, 30).valid());
    CHECK(LunarDateText(SolarToLunar(1900, 1, 31)) == L"正月初一");
    CHECK(SolarTermName(1899, 1, 5).empty());
    CHECK(SolarTermName(2100, 1, 5).empty());
}

void TestSettingsIslandRoundTrip() {
    Settings s;
    CHECK(s.islandVisible);
    s.islandVisible = false;
    const std::string json = SettingsStore::ToJson(s);
    CHECK(json.find("\"island\"") != std::string::npos);
    Settings back;
    std::string err;
    CHECK(SettingsStore::FromJson(json, back, &err));
    CHECK(!back.islandVisible);
    // 旧文件没有 island 字段时默认显示
    Settings old;
    CHECK(SettingsStore::FromJson("{\"version\":1,\"dock\":{\"visible\":true,\"items\":[]}}", old, &err));
    CHECK(old.islandVisible);
    // 类型不符时保留默认
    Settings bad;
    CHECK(SettingsStore::FromJson("{\"island\":{\"visible\":\"no\"}}", bad, &err));
    CHECK(bad.islandVisible);

    // 桌面组件开关：widgets.spectrum 默认关闭，可往返
    Settings ws;
    CHECK(!ws.spectrumWidget);
    CHECK(SettingsStore::ToJson(ws).find("\"spectrum\"") != std::string::npos);
    ws.spectrumWidget = true;
    const std::string wjson = SettingsStore::ToJson(ws);
    CHECK(wjson.find("\"widgets\"") != std::string::npos);
    Settings wback;
    CHECK(SettingsStore::FromJson(wjson, wback, &err));
    CHECK(wback.spectrumWidget);
    // 旧文件没有 widgets 字段时默认关闭；类型不符时保留默认
    Settings wold;
    CHECK(SettingsStore::FromJson("{\"version\":1}", wold, &err));
    CHECK(!wold.spectrumWidget);
    Settings wbad;
    CHECK(SettingsStore::FromJson("{\"widgets\":{\"spectrum\":\"yes\"}}", wbad, &err));
    CHECK(!wbad.spectrumWidget);

    // 频谱组件样式（背景不透明度 / 位置偏移 / 尺寸）默认值与往返
    Settings spec;
    CHECK(spec.spectrum.opacity == 0);
    CHECK(spec.spectrum.offsetX == 0 && spec.spectrum.offsetY == 0);
    CHECK(spec.spectrum.scale == 100);
    spec.spectrum.opacity = 45;
    spec.spectrum.offsetX = -120;
    spec.spectrum.offsetY = 66;
    spec.spectrum.scale = 140;
    const std::string specJson = SettingsStore::ToJson(spec);
    CHECK(specJson.find("\"spectrum_scale\"") != std::string::npos);
    Settings specBack;
    CHECK(SettingsStore::FromJson(specJson, specBack, &err));
    CHECK(specBack.spectrum.opacity == 45);
    CHECK(specBack.spectrum.offsetX == -120);
    CHECK(specBack.spectrum.offsetY == 66);
    CHECK(specBack.spectrum.scale == 140);
    // 越界/类型不符保留默认
    Settings specBad;
    CHECK(SettingsStore::FromJson(
        "{\"widgets\":{\"spectrum_opacity\":250,\"spectrum_scale\":10,\"spectrum_offset_x\":99999,"
        "\"spectrum_offset_y\":\"far\"}}",
        specBad, &err));
    CHECK(specBad.spectrum.opacity == 0);
    CHECK(specBad.spectrum.scale == 100);
    CHECK(specBad.spectrum.offsetX == 0 && specBad.spectrum.offsetY == 0);
}

void TestLaunchpadAnim() {
    using xs::LaunchpadEaseOutCubic;
    using xs::LaunchpadSlideOffsets;

    CHECK(LaunchpadEaseOutCubic(-1.0f) == 0.0f);
    CHECK(LaunchpadEaseOutCubic(0.0f) == 0.0f);
    CHECK(LaunchpadEaseOutCubic(1.0f) == 1.0f);
    CHECK(LaunchpadEaseOutCubic(2.0f) == 1.0f);
    CHECK(std::fabs(LaunchpadEaseOutCubic(0.5f) - 0.875f) < 1e-6f);  // 1 - 0.5^3
    float prev = -1.0f;
    for (int i = 0; i <= 20; ++i) {
        const float e = LaunchpadEaseOutCubic(static_cast<float>(i) / 20.0f);
        CHECK(e >= prev && e >= 0.0f && e <= 1.0f);
        prev = e;
    }

    // 下一页（dir=+1）：旧页从 0 向左滑出，新页从 +W 滑入到 0，两页始终相邻
    float fromX = 0.0f;
    float toX = 0.0f;
    LaunchpadSlideOffsets(0.0f, 1, 1240.0f, &fromX, &toX);
    CHECK(fromX == 0.0f && toX == 1240.0f);
    LaunchpadSlideOffsets(1.0f, 1, 1240.0f, &fromX, &toX);
    CHECK(fromX == -1240.0f && toX == 0.0f);
    LaunchpadSlideOffsets(0.3f, 1, 1240.0f, &fromX, &toX);
    CHECK(std::fabs(fromX + 0.3f * 1240.0f) < 0.01f);
    CHECK(std::fabs(toX - 0.7f * 1240.0f) < 0.01f);
    CHECK(std::fabs((toX - fromX) - 1240.0f) < 0.01f);

    // 上一页（dir=-1）：方向相反，两页仍相邻
    LaunchpadSlideOffsets(0.0f, -1, 1240.0f, &fromX, &toX);
    CHECK(fromX == 0.0f && toX == -1240.0f);
    LaunchpadSlideOffsets(1.0f, -1, 1240.0f, &fromX, &toX);
    CHECK(fromX == 1240.0f && toX == 0.0f);
    LaunchpadSlideOffsets(0.5f, -1, 1240.0f, &fromX, &toX);
    CHECK(std::fabs((toX - fromX) + 1240.0f) < 0.01f);
    LaunchpadSlideOffsets(0.5f, 1, 1240.0f, nullptr, nullptr);  // 允许空输出指针
}

xs::IconPixels MakeTestPixels(int w, int h, uint8_t seed) {
    xs::IconPixels px;
    px.width = w;
    px.height = h;
    px.bgra.resize(static_cast<size_t>(w) * static_cast<size_t>(h) * 4u);
    for (size_t i = 0; i < px.bgra.size(); ++i) {
        px.bgra[i] = static_cast<uint8_t>((i * 7 + seed) & 0xFF);
    }
    return px;
}

void TestAssetCache() {
    using namespace xs;

    // 指纹：文件大小 + 修改时间；文本（URL）指纹确定且区分内容；空串/不存在返回 0
    wchar_t tmp[MAX_PATH]{};
    GetTempPathW(MAX_PATH, tmp);
    const std::wstring base = std::wstring(tmp) + L"xianer_assetcache_" + std::to_wstring(GetCurrentProcessId());
    CreateDirectoryW(base.c_str(), nullptr);
    const std::wstring src = base + L"\\Fake App.lnk";
    {
        HANDLE h = CreateFileW(src.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        CHECK(h != INVALID_HANDLE_VALUE);
        if (h != INVALID_HANDLE_VALUE) {
            DWORD w = 0;
            const char text[] = "shortcut-v1";
            WriteFile(h, text, sizeof(text) - 1, &w, nullptr);
            CloseHandle(h);
        }
    }
    const uint64_t stamp1 = AssetFileStamp(src);
    CHECK(stamp1 != 0);
    CHECK(AssetFileStamp(base + L"\\missing.lnk") == 0);
    CHECK(AssetFileStamp(L"") == 0);
    CHECK(AssetTextStamp(L"") == 0);
    CHECK(AssetTextStamp(L"https://xianer.vip/t1.jpg") != 0);
    CHECK(AssetTextStamp(L"https://xianer.vip/t1.jpg") == AssetTextStamp(L"https://xianer.vip/t1.jpg"));
    CHECK(AssetTextStamp(L"https://xianer.vip/t1.jpg") != AssetTextStamp(L"https://xianer.vip/t2.jpg"));

    // 缓存键：大小写与斜杠归一、尺寸并入键、固定 16 位十六进制
    const std::wstring k1 = AssetCacheKey(L"C:\\Apps\\Foo.lnk", 72);
    CHECK(k1.size() == 16);
    CHECK(k1 == AssetCacheKey(L"c:/apps/foo.LNK", 72));
    CHECK(k1 != AssetCacheKey(L"C:\\Apps\\Bar.lnk", 72));
    CHECK(k1 != AssetCacheKey(L"C:\\Apps\\Foo.lnk", 105));
    for (wchar_t c : k1) CHECK((c >= L'0' && c <= L'9') || (c >= L'A' && c <= L'F'));
    CHECK(AssetIconKey(L"C:\\a.exe", 72) == L"icon:C:\\a.exe|72");
    CHECK(AssetThumbKey(42) == L"thumb:42");

    // encode / decode 往返（图标 + 缩略图）
    IconPixels px = MakeTestPixels(4, 3, 3);
    std::vector<uint8_t> bytes;
    CHECK(AssetCacheEncode(AssetKind::Icon, src, 72, stamp1, px, bytes));
    CHECK(bytes.size() > px.bgra.size());
    AssetDiskRecord rec;
    CHECK(AssetCacheDecode(bytes.data(), bytes.size(), AssetKind::Icon, rec));
    CHECK(rec.kind == AssetKind::Icon && rec.width == 4 && rec.height == 3);
    CHECK(rec.sizePx == 72 && rec.stamp == stamp1 && rec.key == src && rec.bgra == px.bgra);
    CHECK(!AssetCacheDecode(bytes.data(), bytes.size(), AssetKind::Thumb, rec));
    const uint64_t urlStamp = AssetTextStamp(L"https://xianer.vip/t1.jpg");
    CHECK(AssetCacheEncode(AssetKind::Thumb, L"thumb:7", 512, urlStamp, px, bytes));
    CHECK(AssetCacheDecode(bytes.data(), bytes.size(), AssetKind::Thumb, rec));
    CHECK(rec.kind == AssetKind::Thumb && rec.key == L"thumb:7" && rec.sizePx == 512 && rec.stamp == urlStamp);

    // 非法输入（编码侧）
    CHECK(!AssetCacheEncode(AssetKind::Icon, src, 72, 0, px, bytes));
    CHECK(!AssetCacheEncode(AssetKind::Icon, L"", 72, stamp1, px, bytes));
    CHECK(!AssetCacheEncode(AssetKind::Icon, src, -1, stamp1, px, bytes));
    CHECK(!AssetCacheEncode(AssetKind::Icon, std::wstring(1100, L'x'), 72, stamp1, px, bytes));
    IconPixels bad = px;
    bad.bgra.pop_back();
    CHECK(!AssetCacheEncode(AssetKind::Icon, src, 72, stamp1, bad, bytes));
    IconPixels huge;
    huge.width = kAssetCacheMaxDim + 1;
    huge.height = 1;
    huge.bgra.assign(static_cast<size_t>(huge.width) * 4, 0);
    CHECK(!AssetCacheEncode(AssetKind::Icon, src, 72, stamp1, huge, bytes));
    IconPixels emptyPx;
    CHECK(!AssetCacheEncode(AssetKind::Icon, src, 72, stamp1, emptyPx, bytes));

    // 非法输入（解码侧）
    AssetCacheEncode(AssetKind::Icon, src, 72, stamp1, px, bytes);
    CHECK(!AssetCacheDecode(nullptr, 0, AssetKind::Icon, rec) && rec.bgra.empty());
    CHECK(!AssetCacheDecode(bytes.data(), bytes.size() - 1, AssetKind::Icon, rec));
    std::vector<uint8_t> longer = bytes;
    longer.push_back(0);
    CHECK(!AssetCacheDecode(longer.data(), longer.size(), AssetKind::Icon, rec));
    std::vector<uint8_t> corrupt = bytes;
    corrupt[0] = 'Y';
    CHECK(!AssetCacheDecode(corrupt.data(), corrupt.size(), AssetKind::Icon, rec));
    corrupt = bytes;
    corrupt[4] = static_cast<uint8_t>(kAssetCacheVersion + 1);  // version
    CHECK(!AssetCacheDecode(corrupt.data(), corrupt.size(), AssetKind::Icon, rec));
    corrupt = bytes;
    corrupt[8] = 2;  // kind -> Thumb
    CHECK(!AssetCacheDecode(corrupt.data(), corrupt.size(), AssetKind::Icon, rec));
    corrupt = bytes;
    corrupt[12] = corrupt[13] = corrupt[14] = corrupt[15] = 0;  // width = 0
    CHECK(!AssetCacheDecode(corrupt.data(), corrupt.size(), AssetKind::Icon, rec));

    // 磁盘缓存（图标，按尺寸分目录）：未写盘 miss → 写盘命中 → 指纹/键/尺寸不符 miss → 文件损坏 miss
    const std::wstring iconDir = base + L"\\cache\\icons\\72";
    AssetDiskCache icon(AssetKind::Icon, 72, iconDir);
    CHECK(icon.FileFor(src).find(L".bin") != std::wstring::npos);
    IconPixels out;
    CHECK(!icon.Load(src, stamp1, out));
    CHECK(icon.Store(src, stamp1, px));
    CHECK(FileExists(icon.FileFor(src)));
    CHECK(icon.Load(src, stamp1, out));
    CHECK(out.width == 4 && out.height == 3 && out.bgra == px.bgra);
    CHECK(!icon.Load(src, stamp1 ^ 1, out));
    CHECK(out.empty());
    CHECK(!icon.Load(base + L"\\other.lnk", stamp1, out));
    AssetDiskCache icon105(AssetKind::Icon, 105, base + L"\\cache\\icons\\105");
    CHECK(!icon105.Load(src, stamp1, out));  // 不同尺寸目录互不可见
    {
        HANDLE h = CreateFileW(src.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            DWORD w = 0;
            const char t2[] = "shortcut-v2-longer";
            WriteFile(h, t2, sizeof(t2) - 1, &w, nullptr);
            CloseHandle(h);
        }
    }
    const uint64_t stamp2 = AssetFileStamp(src);
    CHECK(stamp2 != 0 && stamp2 != stamp1);
    CHECK(!icon.Load(src, stamp2, out));
    CHECK(icon.Store(src, stamp2, px));
    CHECK(icon.Load(src, stamp2, out));
    {
        HANDLE h = CreateFileW(icon.FileFor(src).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL,
                               nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            DWORD w = 0;
            const char junk[] = "XASTbroken";
            WriteFile(h, junk, sizeof(junk) - 1, &w, nullptr);
            CloseHandle(h);
        }
    }
    CHECK(!icon.Load(src, stamp2, out));

    // Prune：保留仍在用的，删掉其它（启动台已卸载应用留下的缓存）
    const std::wstring other = base + L"\\Other.lnk";
    {
        HANDLE h = CreateFileW(other.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    }
    CHECK(icon.Store(src, AssetFileStamp(src), px));
    CHECK(icon.Store(other, AssetFileStamp(other), px));
    CHECK(FileExists(icon.FileFor(other)));
    CHECK(icon.Prune({src}) == 1);
    CHECK(FileExists(icon.FileFor(src)));
    CHECK(!FileExists(icon.FileFor(other)));
    CHECK(icon.Prune({src}) == 0);

    // 缩略图磁盘缓存：扩展名 .thumb，按 URL 指纹失效
    const std::wstring thumbDir = base + L"\\cache\\thumbs";
    AssetDiskCache thumbs(AssetKind::Thumb, 512, thumbDir);
    CHECK(thumbs.FileFor(L"thumb:7").find(L".thumb") != std::wstring::npos);
    CHECK(!thumbs.Load(L"thumb:7", urlStamp, out));
    CHECK(thumbs.Store(L"thumb:7", urlStamp, px));
    CHECK(FileExists(thumbs.FileFor(L"thumb:7")));
    CHECK(thumbs.Load(L"thumb:7", urlStamp, out) && out.bgra == px.bgra);
    CHECK(!thumbs.Load(L"thumb:7", urlStamp ^ 1, out));

    // 清理
    DeleteFileW(src.c_str());
    DeleteFileW(other.c_str());
    DeleteFileW(icon.FileFor(src).c_str());
    DeleteFileW(icon.FileFor(other).c_str());
    DeleteFileW(thumbs.FileFor(L"thumb:7").c_str());
    RemoveDirectoryW(iconDir.c_str());
    RemoveDirectoryW((base + L"\\cache\\icons").c_str());
    RemoveDirectoryW(thumbDir.c_str());
    RemoveDirectoryW((base + L"\\cache").c_str());
    RemoveDirectoryW(base.c_str());
}

void TestDownscalePixels() {
    using namespace xs;
    CHECK(DownscalePixels(IconPixels{}, 512).empty());
    IconPixels tinyPx = MakeTestPixels(3, 2, 1);
    CHECK(DownscalePixels(tinyPx, 0).empty());
    const IconPixels same = DownscalePixels(tinyPx, 3);  // 长边不超过 maxEdge：原样拷贝
    CHECK(same.width == 3 && same.height == 2 && same.bgra == tinyPx.bgra);

    // 2×2 → 1×1：四个像素取面积平均
    IconPixels sq;
    sq.width = 2;
    sq.height = 2;
    sq.bgra = {10, 20, 30, 255, 30, 40, 50, 255, 50, 60, 70, 255, 70, 80, 90, 255};
    const IconPixels one = DownscalePixels(sq, 1);
    CHECK(one.width == 1 && one.height == 1 && one.bgra.size() == 4);
    CHECK(one.bgra[0] == 40 && one.bgra[1] == 50 && one.bgra[2] == 60 && one.bgra[3] == 255);

    // 4×2 → 长边 2 → 2×1：每列 2×2 个源像素平均；保持长宽比
    IconPixels wide;
    wide.width = 4;
    wide.height = 2;
    wide.bgra.assign(4 * 2 * 4, 0);
    for (int y = 0; y < 2; ++y) {
        for (int x = 0; x < 4; ++x) {
            const size_t o = (static_cast<size_t>(y) * 4 + x) * 4;
            wide.bgra[o + 0] = static_cast<uint8_t>(x * 40);
            wide.bgra[o + 1] = static_cast<uint8_t>(x * 40 + 10);
            wide.bgra[o + 2] = static_cast<uint8_t>(x * 40 + 20);
            wide.bgra[o + 3] = 200;
        }
    }
    const IconPixels halved = DownscalePixels(wide, 2);
    CHECK(halved.width == 2 && halved.height == 1);
    CHECK(halved.bgra[0] == 20 && halved.bgra[1] == 30 && halved.bgra[2] == 40 && halved.bgra[3] == 200);
    CHECK(halved.bgra[4] == 100 && halved.bgra[5] == 110 && halved.bgra[6] == 120 && halved.bgra[7] == 200);

    // 8×4 → 长边 4 → 4×2，纯色保持
    IconPixels big;
    big.width = 8;
    big.height = 4;
    big.bgra.assign(8 * 4 * 4, 0);
    for (size_t i = 0; i < big.bgra.size(); i += 4) {
        big.bgra[i] = 33;
        big.bgra[i + 1] = 66;
        big.bgra[i + 2] = 99;
        big.bgra[i + 3] = 255;
    }
    const IconPixels half = DownscalePixels(big, 4);
    CHECK(half.width == 4 && half.height == 2 && half.bgra.size() == 4 * 2 * 4);
    bool solid = true;
    for (size_t i = 0; i < half.bgra.size(); i += 4) {
        if (half.bgra[i] != 33 || half.bgra[i + 1] != 66 || half.bgra[i + 2] != 99 || half.bgra[i + 3] != 255) {
            solid = false;
        }
    }
    CHECK(solid);
}

void TestAssetMemoryCache() {
    using namespace xs;
    IconPixels a = MakeTestPixels(4, 4, 1);
    IconPixels b = MakeTestPixels(4, 4, 2);
    IconPixels big = MakeTestPixels(64, 64, 3);
    IconPixels out;

    AssetMemoryCache mem(1024 * 1024, 4);
    CHECK(mem.Load(AssetKind::Icon, L"a", 72, 111, out) == AssetHit::Miss);
    CHECK(mem.misses() == 1 && out.empty());
    mem.Store(AssetKind::Icon, L"a", 72, 111, a);
    CHECK(mem.entryCount() == 1 && mem.bytes() > 0);
    CHECK(mem.Load(AssetKind::Icon, L"a", 72, 111, out) == AssetHit::Memory);
    CHECK(mem.memoryHits() == 1 && out.bgra == a.bgra);
    // 指纹不符 / 类别不同 / 尺寸不同都算未命中
    CHECK(mem.Load(AssetKind::Icon, L"a", 72, 112, out) == AssetHit::Miss);
    CHECK(mem.Load(AssetKind::Thumb, L"a", 72, 111, out) == AssetHit::Miss);
    CHECK(mem.Load(AssetKind::Icon, L"a", 73, 111, out) == AssetHit::Miss);
    // 指纹为 0（shell:AppsFolder 这类非文件来源）只进内存也能命中
    mem.Store(AssetKind::Icon, L"shell:AppsFolder\\X", 72, 0, b);
    CHECK(mem.Load(AssetKind::Icon, L"shell:AppsFolder\\X", 72, 0, out) == AssetHit::Memory);
    CHECK(out.bgra == b.bgra);

    // Peek：只查内存，不改命中/未命中统计，命中刷新 LRU
    const size_t hitsBefore = mem.memoryHits();
    const size_t missesBefore = mem.misses();
    CHECK(mem.Peek(AssetKind::Icon, L"a", 72, 111, out) && out.bgra == a.bgra);
    CHECK(!mem.Peek(AssetKind::Icon, L"missing", 72, 0, out));
    CHECK(!mem.Peek(AssetKind::Icon, L"a", 72, 112, out));
    CHECK(mem.memoryHits() == hitsBefore && mem.misses() == missesBefore);

    // 条目数封顶 + LRU 驱逐（Peek/Touch 过的更新）
    mem.Clear();
    CHECK(mem.entryCount() == 0 && mem.bytes() == 0 && mem.memoryHits() == 0);
    mem.SetLimits(1024 * 1024, 2);
    mem.Store(AssetKind::Icon, L"one", 72, 1, a);
    mem.Store(AssetKind::Icon, L"two", 72, 1, a);
    CHECK(mem.Load(AssetKind::Icon, L"one", 72, 1, out) == AssetHit::Memory);  // one 更新，two 最旧
    mem.Store(AssetKind::Icon, L"three", 72, 1, a);
    CHECK(mem.entryCount() == 2);
    CHECK(mem.Load(AssetKind::Icon, L"one", 72, 1, out) == AssetHit::Memory);
    CHECK(mem.Load(AssetKind::Icon, L"three", 72, 1, out) == AssetHit::Memory);
    CHECK(mem.Load(AssetKind::Icon, L"two", 72, 1, out) == AssetHit::Miss);

    // 字节预算：64×64×(4) = 16384 字节 + 键/结构开销，三条约 50KB；上限 40KB 时最旧的被淘汰
    mem.Clear();
    mem.SetLimits(40000, 100);
    mem.Store(AssetKind::Icon, L"b1", 72, 1, big);
    mem.Store(AssetKind::Icon, L"b2", 72, 1, big);
    CHECK(mem.entryCount() == 2);
    mem.Store(AssetKind::Icon, L"b3", 72, 1, big);
    CHECK(mem.entryCount() == 2 && mem.bytes() <= 40000);
    CHECK(mem.Load(AssetKind::Icon, L"b1", 72, 1, out) == AssetHit::Miss);
    CHECK(mem.Load(AssetKind::Icon, L"b2", 72, 1, out) == AssetHit::Memory);
    CHECK(mem.Load(AssetKind::Icon, L"b3", 72, 1, out) == AssetHit::Memory);

    // 单条超过总预算：拒绝缓存
    mem.Clear();
    mem.SetLimits(1024, 100);
    mem.Store(AssetKind::Icon, L"too-big", 72, 1, big);
    CHECK(mem.entryCount() == 0);
    CHECK(!mem.Peek(AssetKind::Icon, L"too-big", 72, 1, out));

    // 磁盘回源：Load 命中磁盘返回 Disk 并回填内存，下一次无盘也命中内存
    wchar_t tmp[MAX_PATH]{};
    GetTempPathW(MAX_PATH, tmp);
    const std::wstring dir = std::wstring(tmp) + L"xianer_memcache_" + std::to_wstring(GetCurrentProcessId());
    AssetDiskCache disk(AssetKind::Thumb, 512, dir);
    CHECK(disk.Store(L"thumb:9", 777, a));
    AssetMemoryCache mem2(1024 * 1024, 16);
    CHECK(mem2.Load(AssetKind::Thumb, L"thumb:9", 512, 777, out, &disk) == AssetHit::Disk);
    CHECK(out.bgra == a.bgra && mem2.diskHits() == 1 && mem2.entryCount() == 1);
    CHECK(mem2.Load(AssetKind::Thumb, L"thumb:9", 512, 777, out, nullptr) == AssetHit::Memory);
    CHECK(mem2.Load(AssetKind::Thumb, L"thumb:9", 512, 778, out, &disk) == AssetHit::Miss);
    // 指纹 0 不查磁盘也不落盘
    mem2.Store(AssetKind::Icon, L"no-disk", 72, 0, a, &disk);
    CHECK(!disk.FileFor(L"no-disk").empty() && !FileExists(disk.FileFor(L"no-disk")));
    CHECK(mem2.Load(AssetKind::Icon, L"no-disk", 72, 0, out, &disk) == AssetHit::Memory);
    DeleteFileW(disk.FileFor(L"thumb:9").c_str());
    RemoveDirectoryW(dir.c_str());
}

void TestAtlasPacker() {
    using namespace xs;

    // 构造参数兜底：页尺寸至少能放 1×1（含两侧 padding），页数至少 1
    AtlasPacker tiny(0, 0, 1);
    CHECK(tiny.pageSize() >= 3 && tiny.maxPages() == 1 && tiny.padding() == 1);

    AtlasPacker packer(64, 2, 1);
    CHECK(packer.Fits(62, 62));
    CHECK(!packer.Fits(63, 10));
    CHECK(!packer.Fits(0, 10) && !packer.Fits(10, 0) && !packer.Fits(-1, 5));
    CHECK(packer.pageSize() == 64 && packer.maxPages() == 2 && packer.padding() == 1);
    CHECK(packer.entryCount() == 0 && packer.pageCount() == 0 && packer.usedPixels(0) == 0);
    CHECK(packer.pagePixels() == 64u * 64u);

    // 首个条目位于 padding 偏移处；同 key 同尺寸复用原槽位与 id
    const AtlasSlot a = packer.Acquire(L"a", 20, 16);
    CHECK(a.valid() && a.page == 0 && a.x == 1 && a.y == 1 && a.w == 20 && a.h == 16 && a.id != 0);
    CHECK(packer.pageCount() == 1 && packer.entryCount() == 1);
    CHECK(packer.usedPixels(0) == 22u * 18u);
    CHECK(packer.Contains(L"a") && packer.EntryAlive(a));
    const AtlasSlot a2 = packer.Acquire(L"a", 20, 16);
    CHECK(a2.id == a.id && a2.x == a.x && a2.y == a.y && a2.epoch == a.epoch && packer.entryCount() == 1);
    // 同行下一个条目：两者之间隔 2 个 padding 像素（各 1px 透明边框）
    const AtlasSlot b = packer.Acquire(L"b", 16, 16);
    CHECK(b.valid() && b.page == 0 && b.id != a.id);
    CHECK(b.x == a.x + a.w + 2 && b.y == 1);

    // 超过一页的尺寸永远失败；空 key 失败
    const AtlasSlot tooBig = packer.Acquire(L"big", 63, 10);
    CHECK(!tooBig.valid() && !packer.Contains(L"big"));
    CHECK(!packer.Acquire(L"", 10, 10).valid());

    // 查找 / 刷新
    AtlasSlot found;
    CHECK(packer.Find(L"a", &found) && found.id == a.id);
    CHECK(!packer.Find(L"nope", &found));
    CHECK(packer.Touch(L"a") && !packer.Touch(L"nope"));

    // 货架式布局：一行放不下换到下一行，当前行放不下换页
    AtlasPacker p0(32, 2, 0);
    const AtlasSlot s1 = p0.Acquire(L"1", 10, 8);
    const AtlasSlot s2 = p0.Acquire(L"2", 10, 8);
    const AtlasSlot s3 = p0.Acquire(L"3", 10, 8);
    const AtlasSlot s4 = p0.Acquire(L"4", 10, 8);
    CHECK(s1.x == 0 && s1.y == 0 && s2.x == 10 && s2.y == 0 && s3.x == 20 && s3.y == 0);
    CHECK(s4.x == 0 && s4.y == 8 && s4.page == 0);
    const AtlasSlot s5 = p0.Acquire(L"5", 10, 20);  // 同行更高的条目撑高当前行
    CHECK(s5.x == 10 && s5.y == 8 && s5.page == 0);
    const AtlasSlot s6 = p0.Acquire(L"6", 10, 8);
    CHECK(s6.x == 20 && s6.y == 8 && s6.page == 0);
    const AtlasSlot s7 = p0.Acquire(L"7", 10, 8);  // 当前行底边 8+20=28，剩 4px 放不下 → 第二页
    CHECK(s7.valid() && s7.page == 1 && s7.x == 0 && s7.y == 0);
    CHECK(p0.pageCount() == 2);

    // 满页 + maxPages=1：整页 LRU 回收，返回被驱逐的 key，旧槽位失效，代次递增
    AtlasPacker p1(16, 1, 1);
    const AtlasSlot e1 = p1.Acquire(L"e1", 6, 6);
    const AtlasSlot e2 = p1.Acquire(L"e2", 6, 6);
    const AtlasSlot e3 = p1.Acquire(L"e3", 6, 6);
    const AtlasSlot e4 = p1.Acquire(L"e4", 6, 6);
    CHECK(e1.x == 1 && e1.y == 1 && e2.x == 9 && e2.y == 1 && e3.x == 1 && e3.y == 9 && e4.x == 9 && e4.y == 9);
    CHECK(p1.entryCount() == 4 && p1.pageCount() == 1);
    std::vector<std::wstring> evicted;
    const AtlasSlot e5 = p1.Acquire(L"e5", 6, 6, &evicted);
    CHECK(e5.valid() && e5.page == 0 && e5.x == 1 && e5.y == 1);
    CHECK(e5.id != e1.id && e5.epoch == e1.epoch + 1);
    CHECK(evicted.size() == 4);
    CHECK(!p1.Contains(L"e1") && !p1.Contains(L"e4") && p1.Contains(L"e5"));
    CHECK(!p1.EntryAlive(e1) && !p1.EntryAlive(e4) && p1.EntryAlive(e5));
    CHECK(p1.entryCount() == 1);

    // 移除：释放条目；页清空后归还并递增代次
    AtlasPacker p2(32, 1, 0);
    const AtlasSlot r1 = p2.Acquire(L"r1", 16, 16);
    const AtlasSlot r2 = p2.Acquire(L"r2", 16, 16);
    const AtlasSlot r3 = p2.Acquire(L"r3", 16, 16);
    CHECK(r1.x == 0 && r1.y == 0 && r2.x == 16 && r2.y == 0 && r3.x == 0 && r3.y == 16);
    CHECK(p2.Remove(L"r2"));
    CHECK(!p2.Remove(L"r2"));
    CHECK(!p2.EntryAlive(r2) && !p2.Contains(L"r2") && p2.EntryAlive(r1) && p2.EntryAlive(r3));
    CHECK(p2.Remove(L"r1") && p2.Remove(L"r3"));
    CHECK(p2.entryCount() == 0 && p2.pageCount() == 0);
    CHECK(!p2.EntryAlive(r1) && !p2.EntryAlive(r3));
    const AtlasSlot r4 = p2.Acquire(L"r4", 8, 8);
    CHECK(r4.valid() && r4.page == 0 && r4.x == 0 && r4.y == 0 && r4.id != r1.id && r4.epoch > r1.epoch);

    // 同 key 尺寸变化：旧槽位失效，重新分配新槽位
    AtlasPacker p3(64, 1, 1);
    const AtlasSlot k1s = p3.Acquire(L"k", 20, 20);
    const AtlasSlot k2s = p3.Acquire(L"k", 30, 10);
    CHECK(k2s.valid() && k2s.id != k1s.id && !p3.EntryAlive(k1s) && p3.EntryAlive(k2s));
    CHECK(p3.entryCount() == 1);

    // 多页时按整页 LRU 选牺牲页：最近被 Touch 的页保留
    AtlasPacker p4(16, 2, 0);
    for (int i = 0; i < 4; ++i) CHECK(p4.Acquire(L"a" + std::to_wstring(i), 8, 8).page == 0);
    for (int i = 0; i < 4; ++i) CHECK(p4.Acquire(L"b" + std::to_wstring(i), 8, 8).page == 1);
    CHECK(p4.pageCount() == 2 && p4.entryCount() == 8);
    CHECK(p4.Touch(L"a0"));  // 页 0 变为最近使用，页 1 成为最久未用
    std::vector<std::wstring> evicted2;
    const AtlasSlot c0 = p4.Acquire(L"c0", 8, 8, &evicted2);
    CHECK(c0.valid() && c0.page == 1);
    CHECK(evicted2.size() == 4);
    for (const std::wstring& k : evicted2) CHECK(k.size() == 2 && k[0] == L'b');
    CHECK(p4.Contains(L"a0") && p4.Contains(L"a3") && !p4.Contains(L"b0") && p4.Contains(L"c0"));

    // Clear：条目清空、页归还、旧槽位失效
    p4.Clear();
    CHECK(p4.entryCount() == 0 && p4.pageCount() == 0 && !p4.EntryAlive(c0));

    // 随机压力：不同尺寸交替写入，槽位始终落在页内且条目查询一致，触发驱逐也不出错
    AtlasPacker p5(64, 2, 1);
    bool sawEviction = false;
    for (int i = 0; i < 120; ++i) {
        const int w = 8 + (i % 5) * 4;
        const int h = 8 + (i % 3) * 5;
        const std::wstring key = L"k" + std::to_wstring(i);
        std::vector<std::wstring> ev;
        const AtlasSlot s = p5.Acquire(key, w, h, &ev);
        CHECK(s.valid());
        if (s.valid()) {
            CHECK(s.x >= 1 && s.y >= 1 && s.x + s.w + 1 <= 64 && s.y + s.h + 1 <= 64);
            CHECK(p5.EntryAlive(s));
            AtlasSlot f;
            CHECK(p5.Find(key, &f) && f.id == s.id);
        }
        if (!ev.empty()) {
            sawEviction = true;
            for (const std::wstring& k : ev) CHECK(!p5.Contains(k));
        }
        CHECK(p5.usedPixels(0) <= static_cast<size_t>(64 * 64));
        CHECK(p5.usedPixels(1) <= static_cast<size_t>(64 * 64));
    }
    CHECK(sawEviction);
    CHECK(p5.entryCount() <= 120 && p5.pageCount() <= 2);
}

void TestMonitorHelpers() {
    using namespace xs;
    CHECK(std::fabs(UiScaleForDpi(96) - 1.0f) < 1e-6f);
    CHECK(std::fabs(UiScaleForDpi(144) - 1.5f) < 1e-6f);
    CHECK(std::fabs(UiScaleForDpi(0) - 1.0f) < 1e-6f);

    // 高 DPI 大屏：取显示器 DPI 缩放
    CHECK(std::fabs(UiFitScale(144, 3840, 1926, 1240.0f, 800.0f) - 1.5f) < 1e-5f);
    CHECK(std::fabs(UiFitScale(144, 3840, 1926, 780.0f, 700.0f) - 1.5f) < 1e-5f);
    // 1080p @ 150%：启动台 1240x800 放不下，按高度收窄到 1020/800
    CHECK(std::fabs(UiFitScale(144, 1920, 1020, 1240.0f, 800.0f) - 1020.0f / 800.0f) < 1e-5f);
    // 1080p @ 200%：面板按高度适配
    CHECK(std::fabs(UiFitScale(192, 1920, 1040, 780.0f, 700.0f) - 1040.0f / 700.0f) < 1e-5f);
    // 工作区非法时不参与适配
    CHECK(std::fabs(UiFitScale(120, 0, 0, 1240.0f, 800.0f) - 1.25f) < 1e-5f);
    // 极窄工作区有下限 0.25
    CHECK(std::fabs(UiFitScale(144, 100, 100, 1240.0f, 800.0f) - 0.25f) < 1e-5f);

    RECT work{0, 0, 3840, 1926};
    RECT r = CenterRectIn(work, 660, 258);
    CHECK(r.left == 1590 && r.top == 834 && r.right == 2250 && r.bottom == 1092);
    work = RECT{100, 50, 1100, 750};
    r = CenterRectIn(work, 200, 100);
    CHECK(r.left == 500 && r.top == 350 && r.right == 700 && r.bottom == 450);
    r = CenterRectIn(work, 1200, 800);  // 比工作区大：贴左上角
    CHECK(r.left == 100 && r.top == 50 && r.right == 1300 && r.bottom == 850);

    work = RECT{0, 0, 1920, 1080};
    r = ClampRectIn(RECT{-100, -50, 500, 400}, work);
    CHECK(r.left == 0 && r.top == 0 && r.right == 600 && r.bottom == 450);
    r = ClampRectIn(RECT{1700, 900, 2500, 1400}, work);
    CHECK(r.left == 1120 && r.top == 580 && r.right == 1920 && r.bottom == 1080);
    r = ClampRectIn(RECT{200, 100, 1000, 700}, work);  // 已在工作区内：不动
    CHECK(r.left == 200 && r.top == 100 && r.right == 1000 && r.bottom == 700);
    r = ClampRectIn(RECT{-200, -200, 2200, 1300}, work);  // 比工作区大：贴左上角且保持尺寸
    CHECK(r.left == 0 && r.top == 0 && r.right == 2400 && r.bottom == 1500);

    MonitorInfo mi;
    mi.bounds = RECT{0, 0, 3840, 2160};
    mi.dpiX = 144;
    mi.primary = true;
    CHECK(MonitorLabel(mi, 0) == L"显示器 1 · 3840×2160 · 150% · 主显示器");
    mi.bounds = RECT{3840, 0, 5760, 1080};
    mi.dpiX = 120;
    mi.primary = false;
    CHECK(MonitorLabel(mi, 1) == L"显示器 2 · 1920×1080 · 125%");

    const std::vector<MonitorInfo> mons = EnumerateMonitors();
    CHECK(!mons.empty());
    bool hasPrimary = false;
    for (const MonitorInfo& m : mons) {
        CHECK(m.handle != nullptr);
        CHECK(RectWidth(m.bounds) > 0 && RectHeight(m.bounds) > 0);
        CHECK(m.work.left >= m.bounds.left && m.work.top >= m.bounds.top);
        CHECK(m.work.right <= m.bounds.right && m.work.bottom <= m.bounds.bottom);
        CHECK(m.dpiX >= 48 && !m.device.empty());
        if (m.primary) hasPrimary = true;
    }
    CHECK(hasPrimary);
    CHECK(PrimaryMonitor().primary);
    bool found = false;
    const MonitorInfo primary = FindMonitor(L"", &found);
    CHECK(found && primary.primary);
    const MonitorInfo byDevice = FindMonitor(primary.device, &found);
    CHECK(found && byDevice.device == primary.device);
    const MonitorInfo missing = FindMonitor(L"\\\\.\\DISPLAY_NOT_EXIST", &found);
    CHECK(!found && missing.primary);
    const MonitorInfo win = MonitorForWindow(nullptr);
    CHECK(win.handle != nullptr);
    const MonitorInfo pt = MonitorForPoint(POINT{0, 0});
    CHECK(pt.handle != nullptr);
    const MonitorInfo rc = MonitorForRect(RECT{0, 0, 64, 64});
    CHECK(rc.handle != nullptr);
}

void TestSettingsMonitorRoundTrip() {
    Settings s;
    CHECK(s.dockMonitor.empty() && s.islandMonitor.empty());
    s.dockMonitor = L"\\\\.\\DISPLAY2";
    s.islandMonitor = L"\\\\.\\DISPLAY1";
    const std::string json = SettingsStore::ToJson(s);
    CHECK(json.find("\"monitor\": \"\\\\\\\\.\\\\DISPLAY2\"") != std::string::npos);
    Settings back;
    std::string err;
    CHECK(SettingsStore::FromJson(json, back, &err));
    CHECK(back.dockMonitor == s.dockMonitor);
    CHECK(back.islandMonitor == s.islandMonitor);
    // 旧文件没有 monitor 字段时默认主显示器（空串）
    Settings old;
    CHECK(SettingsStore::FromJson("{\"dock\":{\"visible\":true},\"island\":{\"visible\":true}}", old, &err));
    CHECK(old.dockMonitor.empty() && old.islandMonitor.empty());
    // 类型不符时保留默认
    Settings bad;
    CHECK(SettingsStore::FromJson("{\"dock\":{\"monitor\":123},\"island\":{\"monitor\":true}}", bad, &err));
    CHECK(bad.dockMonitor.empty() && bad.islandMonitor.empty());
    // 超长字符串截断到 128 个字符
    std::string longMon = "{\"dock\":{\"monitor\":\"";
    longMon += std::string(300, 'A');
    longMon += "\"}}";
    Settings clamped;
    CHECK(SettingsStore::FromJson(longMon, clamped, &err));
    CHECK(clamped.dockMonitor.size() == 128);
}

}  // namespace

int main() {
    TestJsonParse();
    TestJsonRejects();
    TestSettingsDefaults();
    TestAppendPinnedPaths();
    TestSettingsRoundTrip();
    TestDesktopIconsModeNames();
    TestSettingsSanitize();
    TestStoreSaveLoad();
    TestStoreMissing();
    TestStoreCorrupt();
    TestStoreOversize();
    TestWallpaperHelpers();
    TestOnlineLibraryHelpers();
    TestAccountHelpers();
    TestAppIndex();
    TestTaskbarMirrorHelpers();
    TestTrayMirrorHelpers();
    TestHiddenIconsEqual();
    TestSettingsDockTray();
    TestSettingsHideTaskbar();
    TestAutoStartHelpers();
    TestMediaTruncate();
    TestSpectrum();
    TestSysMonitor();
    TestIslandFormat();
    TestLunarCalendar();
    TestSettingsIslandRoundTrip();
    TestLaunchpadAnim();
    TestAssetCache();
    TestDownscalePixels();
    TestAssetMemoryCache();
    TestAtlasPacker();
    TestMonitorHelpers();
    TestSettingsMonitorRoundTrip();

    if (g_failures == 0) {
        std::printf("settings_tests: all passed\n");
        return 0;
    }
    std::printf("settings_tests: %d failure(s)\n", g_failures);
    return 1;
}
