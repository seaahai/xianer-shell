// 设置存储与 JSON 的单元测试：不依赖测试框架，失败时返回非零退出码。
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/json.h"
#include "platform/monitor.h"
#include "services/account.h"
#include "services/app_index.h"
#include "services/autostart.h"
#include "services/icon_cache.h"
#include "services/media_session.h"
#include "services/online_library.h"
#include "services/settings.h"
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

    Settings back;
    CHECK(SettingsStore::FromJson(json, back, nullptr));
    CHECK(back.dockVisible == s.dockVisible && back.dockItems.empty());
    CHECK(back.wallpaper.source == L"none" && back.wallpaper.fit == L"fill");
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
      "wallpaper": { "source": "ftp", "path": 42, "fit": "zoom" },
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
    using xs::SpectrumComputeBands;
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

    const float sr = 48000.0f;
    const int n = kSpectrumFftSize;
    std::vector<float> sig(static_cast<size_t>(n));
    float bands[kSpectrumBands];

    // 静音 → 全 0
    std::fill(sig.begin(), sig.end(), 0.0f);
    SpectrumComputeBands(sig.data(), n, sr, bands, kSpectrumBands);
    for (int b = 0; b < kSpectrumBands; ++b) CHECK(bands[b] == 0.0f);

    // 1 kHz 正弦（幅度 0.5）：能量应落在 1 kHz 所在频带，且明显高于其它频带
    for (int i = 0; i < n; ++i) {
        sig[static_cast<size_t>(i)] = 0.5f * std::sin(2.0f * 3.14159265f * 1000.0f * static_cast<float>(i) / sr);
    }
    SpectrumComputeBands(sig.data(), n, sr, bands, kSpectrumBands);
    int peakBand = 0;
    for (int b = 1; b < kSpectrumBands; ++b) {
        if (bands[b] > bands[peakBand]) peakBand = b;
    }
    const float ratio = xs::kSpectrumMaxHz / xs::kSpectrumMinHz;
    const float fPeak = xs::kSpectrumMinHz * std::pow(ratio, (static_cast<float>(peakBand) + 0.5f) / kSpectrumBands);
    CHECK(fPeak > 700.0f && fPeak < 1500.0f);
    CHECK(bands[peakBand] > 0.7f);
    int loud = 0;
    for (int b = 0; b < kSpectrumBands; ++b) {
        if (bands[b] > 0.5f) ++loud;
    }
    CHECK(loud >= 1 && loud <= 6);  // 频谱泄漏限制在相邻几个频带
    CHECK(bands[0] < 0.3f && bands[kSpectrumBands - 1] < 0.3f);

    // 4 kHz 正弦的峰值频带应高于 1 kHz 的峰值频带
    for (int i = 0; i < n; ++i) {
        sig[static_cast<size_t>(i)] = 0.5f * std::sin(2.0f * 3.14159265f * 4000.0f * static_cast<float>(i) / sr);
    }
    SpectrumComputeBands(sig.data(), n, sr, bands, kSpectrumBands);
    int peak4k = 0;
    for (int b = 1; b < kSpectrumBands; ++b) {
        if (bands[b] > bands[peak4k]) peak4k = b;
    }
    CHECK(peak4k > peakBand);
    CHECK(bands[peak4k] > 0.7f);

    // 极小幅度（-80 dB）→ 全部归零附近
    for (int i = 0; i < n; ++i) {
        sig[static_cast<size_t>(i)] = 0.0001f * std::sin(2.0f * 3.14159265f * 1000.0f * static_cast<float>(i) / sr);
    }
    SpectrumComputeBands(sig.data(), n, sr, bands, kSpectrumBands);
    bool quiet = true;
    for (int b = 0; b < kSpectrumBands; ++b) {
        if (bands[b] > 0.35f) quiet = false;
    }
    CHECK(quiet);

    // 非法输入不崩溃、输出清零
    float out[kSpectrumBands] = {1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1};
    SpectrumComputeBands(nullptr, n, sr, out, kSpectrumBands);
    for (int b = 0; b < kSpectrumBands; ++b) CHECK(out[b] == 0.0f);
    SpectrumComputeBands(sig.data(), 0, sr, out, kSpectrumBands);
    for (int b = 0; b < kSpectrumBands; ++b) CHECK(out[b] == 0.0f);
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

void TestIconCache() {
    using xs::IconCacheDecode;
    using xs::IconCacheEncode;
    using xs::IconCacheKey;
    using xs::IconCacheRecord;
    using xs::IconCacheStamp;
    using xs::IconDiskCache;
    using xs::IconPixels;

    // key：大小写与斜杠归一，固定 16 位十六进制，不同路径不同
    const std::wstring k1 = IconCacheKey(L"C:\\Apps\\Foo.lnk");
    const std::wstring k2 = IconCacheKey(L"c:/apps/foo.LNK");
    CHECK(k1.size() == 16);
    CHECK(k1 == k2);
    CHECK(k1 != IconCacheKey(L"C:\\Apps\\Bar.lnk"));
    for (wchar_t c : k1) CHECK((c >= L'0' && c <= L'9') || (c >= L'A' && c <= L'F'));

    wchar_t tmp[MAX_PATH]{};
    GetTempPathW(MAX_PATH, tmp);
    const std::wstring base = std::wstring(tmp) + L"xianer_iconcache_" + std::to_wstring(GetCurrentProcessId());
    const std::wstring srcDir = base + L"\\src";
    const std::wstring cacheDir = base + L"\\cache\\icons";
    CreateDirectoryW(base.c_str(), nullptr);
    CreateDirectoryW(srcDir.c_str(), nullptr);
    const std::wstring src = srcDir + L"\\Fake App.lnk";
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
    const uint64_t stamp1 = IconCacheStamp(src);
    CHECK(stamp1 != 0);
    CHECK(IconCacheStamp(srcDir + L"\\missing.lnk") == 0);
    CHECK(IconCacheStamp(L"") == 0);

    // encode / decode 往返
    IconPixels px;
    px.width = 4;
    px.height = 3;
    px.bgra.assign(static_cast<size_t>(4 * 3 * 4), 0);
    for (size_t i = 0; i < px.bgra.size(); ++i) px.bgra[i] = static_cast<uint8_t>((i * 7 + 3) & 0xFF);
    std::vector<uint8_t> bytes;
    CHECK(IconCacheEncode(src, stamp1, px, bytes));
    CHECK(bytes.size() > px.bgra.size());
    IconCacheRecord rec;
    CHECK(IconCacheDecode(bytes.data(), bytes.size(), rec));
    CHECK(rec.width == 4 && rec.height == 3 && rec.stamp == stamp1);
    CHECK(rec.sourcePath == src);
    CHECK(rec.bgra == px.bgra);

    // 非法输入（编码侧）
    CHECK(!IconCacheEncode(src, 0, px, bytes));
    CHECK(!IconCacheEncode(L"", stamp1, px, bytes));
    IconPixels bad = px;
    bad.bgra.pop_back();
    CHECK(!IconCacheEncode(src, stamp1, bad, bytes));
    IconPixels huge;
    huge.width = 600;
    huge.height = 600;
    huge.bgra.assign(static_cast<size_t>(600 * 600 * 4), 0);
    CHECK(!IconCacheEncode(src, stamp1, huge, bytes));
    IconPixels emptyPx;
    CHECK(!IconCacheEncode(src, stamp1, emptyPx, bytes));

    // 非法输入（解码侧）
    IconCacheEncode(src, stamp1, px, bytes);
    CHECK(!IconCacheDecode(nullptr, 0, rec) && rec.bgra.empty());
    CHECK(!IconCacheDecode(bytes.data(), bytes.size() - 1, rec));
    std::vector<uint8_t> longer = bytes;
    longer.push_back(0);
    CHECK(!IconCacheDecode(longer.data(), longer.size(), rec));
    std::vector<uint8_t> corrupt = bytes;
    corrupt[0] = 'Y';
    CHECK(!IconCacheDecode(corrupt.data(), corrupt.size(), rec));
    corrupt = bytes;
    corrupt[4] = 2;  // version
    CHECK(!IconCacheDecode(corrupt.data(), corrupt.size(), rec));
    corrupt = bytes;
    corrupt[8] = corrupt[9] = corrupt[10] = corrupt[11] = 0;  // width = 0
    CHECK(!IconCacheDecode(corrupt.data(), corrupt.size(), rec));

    // 磁盘缓存：未写盘 → miss；写盘 → 命中；指纹/路径/文件内容异常 → miss
    IconDiskCache cache(cacheDir);
    IconPixels out;
    CHECK(!cache.Load(src, stamp1, out));
    CHECK(cache.Store(src, stamp1, px));
    CHECK(FileExists(cache.FileFor(src)));
    CHECK(cache.Load(src, stamp1, out));
    CHECK(out.width == 4 && out.height == 3 && out.bgra == px.bgra);
    CHECK(!cache.Load(src, stamp1 ^ 1, out));
    CHECK(out.empty());
    CHECK(!cache.Load(srcDir + L"\\other.lnk", stamp1, out));
    {
        HANDLE h = CreateFileW(src.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            DWORD w = 0;
            const char t2[] = "shortcut-v2-longer";
            WriteFile(h, t2, sizeof(t2) - 1, &w, nullptr);
            CloseHandle(h);
        }
    }
    const uint64_t stamp2 = IconCacheStamp(src);
    CHECK(stamp2 != 0 && stamp2 != stamp1);
    CHECK(!cache.Load(src, stamp2, out));
    CHECK(cache.Store(src, stamp2, px));
    CHECK(cache.Load(src, stamp2, out));
    {
        HANDLE h =
            CreateFileW(cache.FileFor(src).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            DWORD w = 0;
            const char junk[] = "XLICbroken";
            WriteFile(h, junk, sizeof(junk) - 1, &w, nullptr);
            CloseHandle(h);
        }
    }
    CHECK(!cache.Load(src, stamp2, out));

    // Prune：保留仍在用的，删掉其它 *.bin
    const std::wstring other = srcDir + L"\\Other.lnk";
    {
        HANDLE h = CreateFileW(other.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    }
    CHECK(cache.Store(other, IconCacheStamp(other), px));
    CHECK(FileExists(cache.FileFor(other)));
    CHECK(cache.Prune({src}) == 1);
    CHECK(FileExists(cache.FileFor(src)));
    CHECK(!FileExists(cache.FileFor(other)));
    CHECK(cache.Prune({src}) == 0);

    IconDiskCache none(L"");
    CHECK(!none.Load(src, stamp1, out));
    CHECK(!none.Store(src, stamp1, px));
    CHECK(none.Prune({src}) == 0);

    // 清理
    DeleteFileW(src.c_str());
    DeleteFileW(other.c_str());
    DeleteFileW(cache.FileFor(src).c_str());
    DeleteFileW(cache.FileFor(other).c_str());
    RemoveDirectoryW(cacheDir.c_str());
    RemoveDirectoryW((base + L"\\cache").c_str());
    RemoveDirectoryW(srcDir.c_str());
    RemoveDirectoryW(base.c_str());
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
    TestSettingsRoundTrip();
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
    TestSettingsDockTray();
    TestAutoStartHelpers();
    TestMediaTruncate();
    TestSpectrum();
    TestSysMonitor();
    TestIslandFormat();
    TestSettingsIslandRoundTrip();
    TestLaunchpadAnim();
    TestIconCache();
    TestMonitorHelpers();
    TestSettingsMonitorRoundTrip();

    if (g_failures == 0) {
        std::printf("settings_tests: all passed\n");
        return 0;
    }
    std::printf("settings_tests: %d failure(s)\n", g_failures);
    return 1;
}
