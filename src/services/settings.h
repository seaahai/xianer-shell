#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace xs {

// Dock 上的一个固定项。target 可以是 exe 绝对路径、.lnk 路径或 shell: 路径。
struct DockItem {
    std::wstring name;
    std::wstring target;
};

struct WallpaperSettings {
    std::wstring source = L"none";  // none | local | online
    std::wstring path;              // local：图片路径（导入后是壁纸库副本）；online：已校验的本地缓存文件
    std::wstring fit = L"fill";     // fill | fit | stretch | center | tile
    std::vector<std::wstring> localList;  // 本地壁纸库：导入时复制到 %LOCALAPPDATA%\XianerShell\wallpapers\local 的副本
    bool rotate = false;            // 本地壁纸轮播开关
    int rotateMinutes = 30;         // 轮播间隔（分钟）
};

// 本地壁纸库与轮播的边界
constexpr size_t kLocalWallpaperMax = 200;
constexpr int kWallpaperRotateMinMinutes = 1;
constexpr int kWallpaperRotateMaxMinutes = 1440;

// 账号信息的本地缓存（令牌本身只存在 Windows 凭据管理器里，不写进设置文件）。
struct AccountSettings {
    bool linked = false;          // 凭据管理器里是否有令牌
    std::wstring name;            // 站点显示名
    int vipLevel = 0;             // 0 普通用户 / 1 VIP / 2 SVIP
    long long vipExpire = 0;      // 到期 Unix 秒；0 = 非会员或永久（配合 vipLevel 判断）
    long long vipCheckedAt = 0;   // 最近一次向站点确认的时间（Unix 秒）
};

// 桌面元素（Dock / 灵动岛）各自的外观设置：
// opacity  背景不透明度 0..100（0 完全透明只显示内容，100 不透明；旧设置里的 opaque/semi/clear 读取时换算）
// offsetX/offsetY  相对默认位置的逻辑像素偏移（各窗口自己 clamp 到所在显示器内）
struct SurfaceSettings {
    int opacity = 100;
    int offsetX = 0;
    int offsetY = 0;
};

// 背景不透明度系数：percent / 100（clamp 到 0..1）
float SurfaceOpacityFactor(int percent);

// 桌面组件：音频频谱的样式与位置
// opacity       背景不透明度 0..100（0 = 完全透明，只显示频谱与倒影；100 = 深色背景完全不透明）
// offsetX/Y     相对默认位置（灵动岛下方居中）的偏移，逻辑像素
// scale         尺寸百分比 kSpectrumScaleMin..kSpectrumScaleMax（100 = 640x128 逻辑像素）
struct SpectrumWidgetSettings {
    int opacity = 0;
    int offsetX = 0;
    int offsetY = 0;
    int scale = 100;
};

inline constexpr int kSpectrumScaleMin = 40;
inline constexpr int kSpectrumScaleMax = 300;

struct Settings {
    bool dockVisible = true;
    bool dockTray = true;             // 是否在 Dock 右侧镜像系统托盘区按钮
    bool dockHideTaskbar = false;     // Dock 代替任务栏：自动隐藏并把系统任务栏移出屏幕（Dock 隐藏时自动还原）
    bool dockFloating = false;        // 浮动显示：不注册 AppBar、不占用屏幕空间，最大化窗口可延伸到屏幕底部
    bool islandVisible = true;        // 顶部灵动岛是否显示
    bool spectrumWidget = false;      // 桌面组件：音频频谱（独立桌面小部件，默认关闭）
    SpectrumWidgetSettings spectrum;  // 频谱组件的背景/位置/尺寸
    std::wstring dockMonitor;         // Dock 所在显示器设备名（空 = 主显示器）
    std::wstring islandMonitor;       // 灵动岛所在显示器设备名（空 = 主显示器）
    SurfaceSettings dockSurface;      // Dock 透明度与位置偏移
    SurfaceSettings islandSurface;    // 灵动岛透明度与位置偏移
    // 隐藏任务栏方式（dockHideTaskbar 开启时生效）：auto 自动隐藏 | full 完全隐藏（Dock 代替）
    std::wstring taskbarHideMode = L"full";
    // 桌面图标：show 显示 | doubleclick 双击隐藏（双击桌面空白处切换）| hidden 完全隐藏
    std::wstring desktopIcons = L"show";
    std::vector<DockItem> dockItems;  // 空 = 使用内置默认项（DefaultDockItems）
    WallpaperSettings wallpaper;
    AccountSettings account;
};

// 内置默认 Dock 项：只在 settings.json 的 dock.items 为空时使用。
std::vector<DockItem> DefaultDockItems();

// Dock 固定项数量上限（拖放固定与设置读取共用）
constexpr size_t kDockItemsMax = 64;

// 从 target 推出显示名："C:\Windows\System32\notepad.exe" → "notepad"；shell:/ms- 目标原样返回。
std::wstring DockDisplayNameFromTarget(const std::wstring& target);

// 「拖到 Dock 固定」的纯逻辑：把 paths 中真实存在的文件（目录/不存在的路径忽略）追加进 items，
// 按目标路径不区分大小写去重，总数封顶 kDockItemsMax。返回新增条数；
// lastName 收到最后一个新增项的显示名（无新增时清空），hitLimit 标记是否因达到上限而截断。
int AppendPinnedPaths(std::vector<DockItem>& items, const std::vector<std::wstring>& paths,
                      std::wstring* lastName = nullptr, bool* hitLimit = nullptr);

// 设置存储：%LOCALAPPDATA%\XianerShell\settings.json（UTF-8、无 BOM）。
// - Load 只读：文件缺失 → 默认值；内容损坏/超限 → 原文件改名为 settings.json.bak 后回退默认值
// - Save 原子写：同目录临时文件 → FlushFileBuffers → MoveFileEx 替换
// 约定只在 UI 线程调用；文件很小，但也不要放进高频路径（由 App 负责防抖落盘）。
class SettingsStore {
public:
    enum class LoadResult {
        Loaded,            // 读取并解析成功
        DefaultsMissing,   // 文件不存在，返回默认值（调用方应保存一次以生成文件）
        CorruptBackedUp,   // 文件损坏，已备份为 .bak 并返回默认值（调用方应保存一次）
        Failed,            // 读写失败，返回默认值
    };

    explicit SettingsStore(std::wstring path);

    // 默认路径；拿不到 %LOCALAPPDATA% 时返回空串。
    static std::wstring DefaultPath();

    const std::wstring& path() const noexcept { return path_; }

    LoadResult Load(Settings& out) const;
    bool Save(const Settings& settings) const;

    // 纯函数，便于单测：Settings <-> JSON 文本。
    static std::string ToJson(const Settings& settings);
    static bool FromJson(std::string_view text, Settings& out, std::string* error = nullptr);

private:
    std::wstring path_;
};

}  // namespace xs
