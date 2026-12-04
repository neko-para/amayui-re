// emulator-lift · 单一配置窗口（Dear ImGui + SDL_Renderer3 后端）
//
// ★ 只在 GUI 壳（`emulator-lift-gui`）里编：本文件 include ImGui / SDL，**不链 runtime、不带 -flto**。
//   纯模型 / 写回判据在 `ui/config_window.h`（不依赖 ImGui，`lift-gui-config` 可直接判）。
// ★ 一个 SDL 窗口 + 两个 ImGui tab（启动 / 设置）；插件开关在设置页里逐项复选框，
//   ⛔ 不再一项一个原生 message box。
// ★ 生命周期：`runConfigWindow` 在返回前销毁窗口 / renderer / ImGui context ⇒ 一定在 guest init
//   （`SdlWindow` / `AotHost`）之前。窗口关闭 = `outcome == Quit`（取消启动）。
// ★ 字体：config `font.face` > `<distRoot>/fonts/Amayui-CN_cnjp.ttf` > 开发构建的
//   `LIFT_GUI_FONT_PATH`（= 仓库 `corpus/assets/fonts/…`）> ImGui 内置字体（缺中文时给警告）。
//   1.93 的 font atlas 是**按需**栅格化 ⇒ 不传 glyph ranges（1.92 起 `GetGlyphRanges*` 已 obsolete）。
#include "ui/config_window.h"

#include <cstdio>
#include <string>

#include <SDL3/SDL.h>

#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_impl_sdlrenderer3.h>

namespace lift::aot {

namespace {

constexpr float kFontSize = 18.0f;

void printStderr(const std::string& text) {
    std::fprintf(stderr, "%s\n", text.c_str());
    std::fflush(stderr);
}

// ---- 字体 ----------------------------------------------------------------------------------

struct WindowFont {
    std::string path;
    std::string warning;
};

WindowFont resolveWindowFont(const ConfigWindowInput& in) {
    WindowFont out;
    if (!in.font_face.empty()) {
        const std::string resolved = resolveAgainstDistRoot(in.dist_root, in.font_face);
        if (hostFileExists(resolved)) {
            out.path = resolved;
            return out;
        }
        out.warning = "amayui.json 的 font.face 指向的字体不存在：" + resolved +
                      "\n已用内置字体；中文可能显示为方块。";
    }
    const std::string dist_candidate =
        joinHostPath(joinHostPath(in.dist_root, "fonts"), "Amayui-CN_cnjp.ttf");
    if (hostFileExists(dist_candidate)) {
        out.path = dist_candidate;
        return out;
    }
#ifdef LIFT_GUI_FONT_PATH
    // 开发构建（distRoot = out/ / out-user/，没有 fonts/）的缺省主字体：与 runtime 的
    // `LIFT_HOST_FONT_PATH` 同一个文件，但只给 GUI 壳做编译期常量，⛔ 不链 runtime。
    if (hostFileExists(LIFT_GUI_FONT_PATH)) {
        out.path = LIFT_GUI_FONT_PATH;
        return out;
    }
#endif
    if (out.warning.empty()) {
        out.warning =
            "找不到中文字体（<distRoot>/fonts/Amayui-CN_cnjp.ttf）\n已用内置字体；中文可能显示为方块。";
    }
    return out;
}

// ---- 绘制 ----------------------------------------------------------------------------------

void drawBanners(const ConfigWindowState& state) {
    if (!state.banner_error.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.98f, 0.45f, 0.42f, 1.0f));
        ImGui::TextWrapped("%s", state.banner_error.c_str());
        ImGui::PopStyleColor();
    }
    if (!state.banner_warning.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.95f, 0.78f, 0.35f, 1.0f));
        ImGui::TextWrapped("%s", state.banner_warning.c_str());
        ImGui::PopStyleColor();
    }
    if (!state.banner_info.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.55f, 0.85f, 0.55f, 1.0f));
        ImGui::TextWrapped("%s", state.banner_info.c_str());
        ImGui::PopStyleColor();
    }
    if (!state.banner_error.empty() || !state.banner_warning.empty() || !state.banner_info.empty()) {
        ImGui::Separator();
    }
}

void drawStartupTab(const ConfigWindowInput& in, ConfigWindowState* state, bool* picking,
                    ConfigWindowHost* host) {
    ImGui::SeparatorText("本次启动");
    ImGui::TextUnformatted("游戏目录");
    ImGui::SameLine();
    ImGui::TextDisabled("%s", state->game_dir.empty() ? "（未设置）" : state->game_dir.c_str());
    ImGui::TextUnformatted("AppData");
    ImGui::SameLine();
    ImGui::TextDisabled("%s", in.appdata_dir.empty() ? "（未设置）" : in.appdata_dir.c_str());
    ImGui::TextUnformatted(pluginCountsLine(state->plugins).c_str());
    ImGui::Spacing();

    if (!state->game_dir_valid) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.95f, 0.78f, 0.35f, 1.0f));
        ImGui::TextWrapped("请先选择游戏安装目录（含 AGE.EXE）才能开始。");
        ImGui::PopStyleColor();
        ImGui::BeginDisabled(*picking || host == nullptr);
        if (ImGui::Button("选择游戏目录…")) {
            *picking = true;
            host->beginChooseGameDir(state->game_dir);
        }
        ImGui::EndDisabled();
        if (*picking) {
            ImGui::SameLine();
            ImGui::TextDisabled("正在等待系统目录选择器…");
        }
        ImGui::Spacing();
    }
    ImGui::TextWrapped(
        "目录里必须有 AGE.EXE。设置项在游戏内 HUD 设置页里调整；本窗口只管启动与插件启停。");
}

void drawSettingsTab(const ConfigWindowInput& in, ConfigWindowState* state, bool* picking,
                     ConfigWindowHost* host) {
    ImGui::SeparatorText("游戏目录");
    ImGui::TextWrapped("%s", state->game_dir.empty() ? "（未设置）" : state->game_dir.c_str());
    ImGui::BeginDisabled(*picking || host == nullptr);
    if (ImGui::Button("修改…")) {
        *picking = true;
        host->beginChooseGameDir(state->game_dir);
    }
    ImGui::EndDisabled();
    if (*picking) {
        ImGui::SameLine();
        ImGui::TextDisabled("正在等待系统目录选择器…");
    }
    if (!state->game_dir_valid) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.95f, 0.78f, 0.35f, 1.0f));
        ImGui::TextWrapped("当前目录不可用：需要含 AGE.EXE 的游戏安装目录。");
        ImGui::PopStyleColor();
    }

    ImGui::SeparatorText("AppData（只读）");
    ImGui::TextWrapped("%s", in.appdata_dir.empty() ? "（未设置）" : in.appdata_dir.c_str());
    ImGui::TextDisabled("存档 / 环境件目录；缺省为 <发行目录>/AppData。");

    ImGui::SeparatorText("插件");
    ImGui::TextUnformatted(pluginCountsLine(state->plugins).c_str());
    ImGui::TextDisabled("命令行 --plugin 指定的插件总是装载，不受这里影响。");

    const auto apply_toggle = [&](std::size_t index) {
        const PluginTogglePlan plan = planPluginToggle(*state, index);
        if (!plan.ok()) {
            state->banner_info.clear();
            state->banner_error = "无法切换插件开关：id 形状非法（不会写入 amayui.json）：" +
                                  state->plugins[index].id;
            return;
        }
        const AppPluginEntry& entry = state->plugins[index];
        std::string why;
        if (host == nullptr || !host->writePluginState(plan.next_state, &why)) {
            state->banner_info.clear();
            state->banner_error = "无法写入配置文件：" + in.config_path +
                                  (why.empty() ? std::string() : ("\n  - " + why)) +
                                  "\n⇒ 插件开关没有保存：本次启动仍按原来的状态。\n"
                                  "发行包放在只读介质上时，请把整个目录复制到可写位置。";
            return;
        }
        commitPluginToggle(state, plan);
        state->banner_error.clear();
        state->banner_info =
            "已保存到 amayui.json：" +
            std::string((plan.enabled || entry.source != AppPluginSource::User)
                            ? "本次启动即装载。"
                            : "本次启动不装载它。");
    };

    bool any = !state->plugins.empty();
    const auto draw_group = [&](AppPluginSource source, const char* title, const char* hint) {
        ImGui::SeparatorText(title);
        ImGui::TextDisabled("%s", hint);
        bool group_any = false;
        for (std::size_t i = 0; i < state->plugins.size(); ++i) {
            const AppPluginEntry& entry = state->plugins[i];
            if (entry.source != source) continue;
            group_any = true;
            ImGui::PushID(static_cast<int>(i));
            bool enabled = entry.enabled;
            if (ImGui::Checkbox("##enabled", &enabled)) apply_toggle(i);
            ImGui::SameLine();
            ImGui::TextUnformatted(entry.name.empty() ? entry.id.c_str() : entry.name.c_str());
            ImGui::SameLine();
            ImGui::TextDisabled("· %s", entry.rel_path.c_str());
            ImGui::PopID();
        }
        if (!group_any) ImGui::TextDisabled("（无）");
    };

    ImGui::BeginChild("##plugin-list", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders);
    draw_group(AppPluginSource::Bundled, "随包插件", "清单审计；缺省启用，可逐项禁用。");
    draw_group(AppPluginSource::User, "用户脚本", "缺省禁用；启用后本次启动即装载（会执行顶层代码）。");
    if (!any) {
        ImGui::Spacing();
        ImGui::TextWrapped("没有可用的插件脚本（只认合法文件名的 .ts / .js / .mts）。");
        ImGui::TextDisabled("随包清单：resources/plugins/index.json（不存在 = 开发构建 / 空包）");
        if (!in.plugins_note.empty()) ImGui::TextDisabled("  %s", in.plugins_note.c_str());
        ImGui::TextDisabled("用户脚本目录：plugins/%s",
                            in.user_plugin_dir_exists ? "（为空）" : "（不存在）");
    }
    ImGui::EndChild();
}

}  // namespace

// ---- 入口 ----------------------------------------------------------------------------------

namespace {

// SDL / ImGui 资源的唯一释放点：任何提前 return 都走这个析构。
struct WindowResources {
    SDL_Window* window = nullptr;
    SDL_Renderer* renderer = nullptr;
    bool imgui_context = false;
    bool sdl3_backend = false;
    bool renderer_backend = false;
    bool had_video = false;
    bool had_events = false;

    ~WindowResources() {
        if (renderer_backend) ImGui_ImplSDLRenderer3_Shutdown();
        if (sdl3_backend) ImGui_ImplSDL3_Shutdown();
        if (imgui_context) ImGui::DestroyContext();
        if (renderer != nullptr) SDL_DestroyRenderer(renderer);
        if (window != nullptr) SDL_DestroyWindow(window);
        if (!had_video) SDL_QuitSubSystem(SDL_INIT_VIDEO);
        if (!had_events) SDL_QuitSubSystem(SDL_INIT_EVENTS);
    }
};

}  // namespace

bool runConfigWindow(const ConfigWindowInput& in, ConfigWindowState* state, ConfigWindowHost* host) {
    if (state == nullptr) return false;
    *state = initialConfigWindowState(in);
    const bool fatal = !in.fatal_error.empty();

    WindowResources res;
    res.had_video = (SDL_WasInit(SDL_INIT_VIDEO) & SDL_INIT_VIDEO) != 0;
    res.had_events = (SDL_WasInit(SDL_INIT_EVENTS) & SDL_INIT_EVENTS) != 0;
    if (!res.had_video && !SDL_InitSubSystem(SDL_INIT_VIDEO)) {
        printStderr(std::string("emulator-lift-gui: SDL_Init(VIDEO) 失败（无法显示配置窗口）：") +
                    SDL_GetError());
        return false;
    }
    if (!res.had_events && (SDL_WasInit(SDL_INIT_EVENTS) & SDL_INIT_EVENTS) == 0 &&
        !SDL_InitSubSystem(SDL_INIT_EVENTS)) {
        printStderr(std::string("emulator-lift-gui: SDL_Init(EVENTS) 失败（无法显示配置窗口）：") +
                    SDL_GetError());
        return false;
    }

    float scale = SDL_GetDisplayContentScale(SDL_GetPrimaryDisplay());
    if (!(scale > 0.0f)) scale = 1.0f;
    const int window_w = static_cast<int>(980.0f * scale);
    const int window_h = static_cast<int>(640.0f * scale);
    const SDL_WindowFlags window_flags =
        SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY | SDL_WINDOW_HIDDEN;
    if (!SDL_CreateWindowAndRenderer("AmayuiCN", window_w, window_h, window_flags, &res.window,
                                     &res.renderer) ||
        res.window == nullptr || res.renderer == nullptr) {
        printStderr(std::string("emulator-lift-gui: 创建配置窗口失败：") + SDL_GetError());
        return false;
    }
    SDL_SetWindowPosition(res.window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
    SDL_SetRenderVSync(res.renderer, 1);
    SDL_ShowWindow(res.window);

    IMGUI_CHECKVERSION();
    if (ImGui::CreateContext() == nullptr) {
        printStderr("emulator-lift-gui: ImGui::CreateContext 失败（内存不足）");
        return false;
    }
    res.imgui_context = true;

    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;  // ⛔ 不往 cwd / 发行根写 imgui.ini
    io.LogFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    ImGui::StyleColorsDark();
    ImGuiStyle& style = ImGui::GetStyle();
    style.ScaleAllSizes(scale);
    style.FontScaleDpi = scale;
    style.FontSizeBase = kFontSize;
    style.WindowRounding = 6.0f;
    style.FrameRounding = 3.0f;
    style.WindowBorderSize = 0.0f;

    const WindowFont window_font = resolveWindowFont(in);
    if (!window_font.path.empty()) {
        ImFont* font = io.Fonts->AddFontFromFileTTF(window_font.path.c_str(), kFontSize);
        if (font == nullptr) io.Fonts->AddFontDefault();
    } else {
        io.Fonts->AddFontDefault();
    }
    if (!window_font.warning.empty()) state->banner_warning = window_font.warning;

    if (!ImGui_ImplSDL3_InitForSDLRenderer(res.window, res.renderer)) {
        printStderr("emulator-lift-gui: ImGui SDL3 后端初始化失败");
        return false;
    }
    res.sdl3_backend = true;
    if (!ImGui_ImplSDLRenderer3_Init(res.renderer)) {
        printStderr("emulator-lift-gui: ImGui SDL_Renderer3 后端初始化失败");
        return false;
    }
    res.renderer_backend = true;

    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const SDL_WindowID window_id = SDL_GetWindowID(res.window);
    // 系统目录选择器的父窗口：macOS 上是非阻塞 sheet（主循环继续跑），Windows 上挂到本窗口。
    if (host != nullptr) host->setNativeWindow(res.window);
    bool picking = false;
    bool done = false;
    while (!done) {
        SDL_Event event;
        while (SDL_PollEvent(&event)) {
            ImGui_ImplSDL3_ProcessEvent(&event);
            if (event.type == SDL_EVENT_QUIT) done = true;
            if (event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED &&
                event.window.windowID == window_id) {
                done = true;
            }
        }

        if (picking && host != nullptr) {
            std::string picked;
            if (host->pollChooseGameDir(&picked)) {
                picking = false;
                if (!picked.empty()) {
                    std::string why;
                    if (validateGameDir(picked, &why)) {
                        state->game_dir = picked;
                        state->game_dir_valid = true;
                        state->game_dir_picked = true;
                        state->banner_error.clear();
                        state->banner_info = "游戏目录已更新：启动时会写回 amayui.json。";
                    } else {
                        state->banner_info.clear();
                        state->banner_error =
                            "所选目录不可用：" + why + "；期望：游戏安装目录（含 AGE.EXE）。";
                    }
                }
            }
        }

        if ((SDL_GetWindowFlags(res.window) & SDL_WINDOW_MINIMIZED) != 0) {
            SDL_Delay(10);
            continue;
        }

        ImGui_ImplSDLRenderer3_NewFrame();
        ImGui_ImplSDL3_NewFrame();
        ImGui::NewFrame();

        ImGui::SetNextWindowPos(viewport->WorkPos);
        ImGui::SetNextWindowSize(viewport->WorkSize);
        const ImGuiWindowFlags window_flags_imgui =
            ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
            ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings;
        ImGui::Begin(fatal ? "AmayuiCN##fatal" : "AmayuiCN##config", nullptr, window_flags_imgui);

        if (fatal) {
            ImGui::SeparatorText("无法继续启动");
            ImGui::TextWrapped("%s", in.fatal_error.c_str());
            ImGui::Spacing();
            ImGui::TextDisabled("关闭窗口或点「退出」结束（exit 2）。");
        } else {
            drawBanners(*state);
            const float footer_height = ImGui::GetFrameHeightWithSpacing();
            ImGui::BeginChild("##body", ImVec2(0.0f, -footer_height), ImGuiChildFlags_None);
            if (ImGui::BeginTabBar("##config-tabs", ImGuiTabBarFlags_None)) {
                if (ImGui::BeginTabItem("启动")) {
                    state->tab = ConfigTab::Startup;
                    drawStartupTab(in, state, &picking, host);
                    ImGui::EndTabItem();
                }
                if (ImGui::BeginTabItem("设置")) {
                    state->tab = ConfigTab::Settings;
                    drawSettingsTab(in, state, &picking, host);
                    ImGui::EndTabItem();
                }
                ImGui::EndTabBar();
            }
            ImGui::EndChild();
        }

        ImGui::Separator();
        if (!fatal) {
            ImGui::BeginDisabled(!state->game_dir_valid || picking);
            if (ImGui::Button("开始游戏")) {
                std::string why;
                if (host == nullptr ||
                    !host->commitStart(state->game_dir, state->game_dir_picked, &why)) {
                    state->banner_info.clear();
                    state->banner_error =
                        "无法写入配置文件：" + in.config_path +
                        (why.empty() ? std::string() : ("\n  - " + why)) +
                        "\n⇒ 配置没有保存；修正后重试，或关闭窗口取消启动。";
                } else {
                    state->outcome = ConfigWindowOutcome::Start;
                    done = true;
                }
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::TextDisabled("%s", state->game_dir_valid
                                          ? "写回配置后进入游戏。"
                                          : "先选择含 AGE.EXE 的游戏目录才能开始。");
            ImGui::SameLine();
        }
        if (ImGui::Button("退出")) done = true;

        ImGui::End();

        ImGui::Render();
        SDL_SetRenderScale(res.renderer, io.DisplayFramebufferScale.x, io.DisplayFramebufferScale.y);
        SDL_SetRenderDrawColorFloat(res.renderer, 0.09f, 0.10f, 0.11f, 1.0f);
        SDL_RenderClear(res.renderer);
        ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), res.renderer);
        SDL_RenderPresent(res.renderer);
    }

    // ★ 窗口马上要被 `WindowResources` 销毁 ⇒ 先清掉 host 里的父窗口指针（防悬空）。
    if (host != nullptr) host->setNativeWindow(nullptr);
    return true;
}

}  // namespace lift::aot
