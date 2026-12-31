// 设置存储与 JSON 的单元测试：不依赖测试框架，失败时返回非零退出码。
#include <windows.h>

#include <cstdio>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/json.h"
#include "services/account.h"
#include "services/app_index.h"
#include "services/autostart.h"
#include "services/online_library.h"
#include "services/settings.h"
#include "services/taskbar_mirror.h"
#include "services/wallpaper.h"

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
    TestAutoStartHelpers();

    if (g_failures == 0) {
        std::printf("settings_tests: all passed\n");
        return 0;
    }
    std::printf("settings_tests: %d failure(s)\n", g_failures);
    return 1;
}
