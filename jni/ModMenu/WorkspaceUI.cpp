#include "WorkspaceUI.h"
#include "LiquidGlass.h"
#include "imgui/imgui_internal.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <unordered_map>
#include <vector>

namespace WorkspaceUI {
namespace {
ImVec4 Color(unsigned rgb, float alpha = 1.f) {
    return {float((rgb >> 16) & 255) / 255.f, float((rgb >> 8) & 255) / 255.f,
            float(rgb & 255) / 255.f, alpha};
}

ThemeColors gThemeColors{};
bool gIncreaseContrast = false;
bool gReduceTransparency = false;
int gAccentOverride = -1;
bool gGlassMode = false;
ImFont *gRegularFont = nullptr;
ImFont *gSemiBoldFont = nullptr;
int gBoldPushDepth = 0;

constexpr const char *kAccentNames[kAccentCount] = {
    "Blue", "Indigo", "Violet", "Purple", "Fuchsia",
    "Pink", "Rose", "Red", "Orange", "Amber",
    "Yellow", "Lime", "Green", "Emerald", "Teal",
    "Cyan", "Sky", "Slate", "Brown", "Black"
};

constexpr unsigned kAccentHex[kAccentCount] = {
    0x2563EB, 0x4F46E5, 0x7C3AED, 0x9333EA, 0xC026D3,
    0xDB2777, 0xE11D48, 0xDC2626, 0xEA580C, 0xD97706,
    0xCA8A04, 0x65A30D, 0x16A34A, 0x059669, 0x0D9488,
    0x0891B2, 0x0284C7, 0x475569, 0x92400E, 0x111827
};

ImVec4 Blend(ImVec4 a, ImVec4 b, float t) {
    return {ImLerp(a.x, b.x, t), ImLerp(a.y, b.y, t), ImLerp(a.z, b.z, t), ImLerp(a.w, b.w, t)};
}

struct NavInkState {
    float x = 0.f;
    float w = 0.f;
    bool initialized = false;
    float targetX = 0.f;
    float targetW = 0.f;
    bool hasTarget = false;
};

NavInkState &InkState() {
    static NavInkState state;
    return state;
}

void StepSpring(float &val, float &vel, float target, float stiffness, float damping, float dt) {
    const float force = (target - val) * stiffness - vel * damping;
    vel += force * dt;
    val += vel * dt;
}

struct NavPillState {
    ImVec2 min{}, max{};
    ImVec2 velMin{}, velMax{};
    ImVec2 targetMin{}, targetMax{};
    float rounding = 10.f;
    bool hasTarget = false;
    bool initialized = false;
};

struct ToggleSpringState {
    float pos = 0.f;
    float vel = 0.f;
    float stretch = 0.f;
    bool initialized = false;
};

ImGuiID gActiveNavGroup = 0;
ImDrawList *gNavGroupDrawList = nullptr;

NavPillState &GetNavPill(ImGuiID id) {
    static std::unordered_map<ImGuiID, NavPillState> map;
    return map[id];
}

void DrawIcon(Icon icon, ImVec2 a, float size, ImU32 color) {
    auto *draw = ImGui::GetWindowDrawList();
    const float t = std::max(1.2f, size * .10f);
    auto point = [&](float x, float y) { return ImVec2(a.x + size * x, a.y + size * y); };
    auto line = [&](float x, float y, float xx, float yy) { draw->AddLine(point(x, y), point(xx, yy), color, t); };
    switch (icon) {
    case Icon::Tools:
        line(.18f, .22f, .82f, .86f);
        line(.22f, .86f, .52f, .56f);
        draw->AddCircle(point(.75f, .27f), size * .16f, color, 10, t);
        break;
    case Icon::Script:
        line(.34f, .25f, .10f, .50f);
        line(.10f, .50f, .34f, .75f);
        line(.66f, .25f, .90f, .50f);
        line(.90f, .50f, .66f, .75f);
        line(.56f, .18f, .44f, .82f);
        break;
    case Icon::Bot:
        line(.50f, .10f, .50f, .24f);
        draw->AddCircleFilled(point(.50f, .10f), size * .06f, color);
        draw->AddRect(point(.20f, .24f), point(.80f, .82f), color, size * .14f, 0, t);
        draw->AddCircleFilled(point(.37f, .46f), size * .065f, color);
        draw->AddCircleFilled(point(.63f, .46f), size * .065f, color);
        line(.36f, .66f, .64f, .66f);
        break;
    case Icon::Menu:
        draw->AddRect(point(.16f, .16f), point(.44f, .44f), color, size * .10f, 0, t);
        draw->AddRect(point(.56f, .16f), point(.84f, .44f), color, size * .10f, 0, t);
        draw->AddRect(point(.16f, .56f), point(.44f, .84f), color, size * .10f, 0, t);
        draw->AddRectFilled(point(.56f, .56f), point(.84f, .84f), color, size * .10f);
        break;
    case Icon::Explorer:
        draw->AddCircle(point(.50f, .20f), size * .12f, color, 10, t);
        draw->AddCircle(point(.20f, .78f), size * .12f, color, 10, t);
        draw->AddCircle(point(.80f, .78f), size * .12f, color, 10, t);
        line(.50f, .32f, .50f, .52f);
        line(.20f, .52f, .80f, .52f);
        line(.20f, .52f, .20f, .66f);
        line(.80f, .52f, .80f, .66f);
        break;
    case Icon::Patches:
        draw->AddRect(point(.20f, .20f), point(.80f, .80f), color, size * .22f, 0, t);
        line(.50f, .34f, .50f, .66f);
        line(.34f, .50f, .66f, .50f);
        break;
    case Icon::Trace:
        line(.06f, .55f, .28f, .55f);
        line(.28f, .55f, .43f, .18f);
        line(.43f, .18f, .60f, .84f);
        line(.60f, .84f, .75f, .45f);
        line(.75f, .45f, .94f, .45f);
        break;
    case Icon::Strings:
        line(.20f, .28f, .42f, .28f);
        line(.20f, .28f, .20f, .72f);
        line(.58f, .28f, .80f, .28f);
        line(.58f, .28f, .58f, .72f);
        draw->AddRectFilled(point(.20f, .52f), point(.42f, .76f), color, 1.f);
        draw->AddRectFilled(point(.58f, .52f), point(.80f, .76f), color, 1.f);
        break;
    case Icon::Dumper:
        line(.50f, .14f, .50f, .62f);
        line(.30f, .42f, .50f, .62f);
        line(.70f, .42f, .50f, .62f);
        line(.14f, .66f, .14f, .88f);
        line(.14f, .88f, .86f, .88f);
        line(.86f, .88f, .86f, .66f);
        break;
    case Icon::AI:
        line(.50f, .10f, .62f, .38f);
        line(.62f, .38f, .90f, .50f);
        line(.90f, .50f, .62f, .62f);
        line(.62f, .62f, .50f, .90f);
        line(.50f, .90f, .38f, .62f);
        line(.38f, .62f, .10f, .50f);
        line(.10f, .50f, .38f, .38f);
        line(.38f, .38f, .50f, .10f);
        break;
    case Icon::Settings:
        draw->AddCircle(point(.5f, .5f), size * .26f, color, 12, t);
        for (int i = 0; i < 8; ++i) {
            float angle = float(i) * 3.14159265f / 4.f;
            draw->AddLine(point(.5f + .30f * std::cos(angle), .5f + .30f * std::sin(angle)),
                          point(.5f + .46f * std::cos(angle), .5f + .46f * std::sin(angle)), color, t);
        }
        break;
    case Icon::Network:
        draw->AddCircle(point(.50f, .50f), size * .36f, color, 16, t);
        draw->AddCircle(point(.50f, .50f), size * .18f, color, 12, t * .85f);
        line(.14f, .50f, .86f, .50f);
        line(.50f, .14f, .50f, .86f);
        break;
    case Icon::Backup:
        draw->AddRect(point(.16f, .18f), point(.84f, .84f), color, size * .14f, 0, t);
        line(.30f, .18f, .30f, .44f);
        line(.70f, .18f, .70f, .44f);
        line(.30f, .44f, .70f, .44f);
        line(.32f, .64f, .68f, .64f);
        break;
    }
}
} // namespace

void SetAccessibility(bool increaseContrast, bool reduceTransparency) {
    gIncreaseContrast = increaseContrast;
    gReduceTransparency = reduceTransparency;
}

void SetAccentOverride(int accentIndex) {
    gAccentOverride = (accentIndex >= 0 && accentIndex < kAccentCount) ? accentIndex : -1;
}

void SetGlassMode(bool enabled) {
    gGlassMode = enabled;
}

bool IsLightTheme(int themeIndex) {
    return themeIndex == static_cast<int>(Theme::AppleLight) ||
           themeIndex == static_cast<int>(Theme::Light) ||
           themeIndex == static_cast<int>(Theme::PZLight);
}

const char *AccentName(int index) {
    if (index < 0 || index >= kAccentCount) return "Theme Default";
    return kAccentNames[index];
}

ImVec4 AccentColor(int index) {
    if (index < 0 || index >= kAccentCount) return Color(0x2563EB);
    return Color(kAccentHex[index]);
}

void SetFonts(ImFont *regular, ImFont *semiBold) {
    gRegularFont = regular;
    gSemiBoldFont = semiBold;
}

void PushBold() {
    if (gSemiBoldFont) {
        ImGui::PushFont(gSemiBoldFont);
        ++gBoldPushDepth;
    }
}

void PopBold() {
    if (gBoldPushDepth > 0) {
        ImGui::PopFont();
        --gBoldPushDepth;
    }
}

ImFont *BoldFont() {
    return gSemiBoldFont ? gSemiBoldFont : ImGui::GetFont();
}

void ApplyTheme(int themeIndex) {
    auto &s = ImGui::GetStyle();
    s = ImGuiStyle{};

    auto setCommonMetrics = [&] {
        // Apple HIG geometric harmony: continuous squircle corners, touch-safe targets, crisp hairlines
        s.WindowRounding = 18.f;
        s.ChildRounding = 14.f;
        s.FrameRounding = 10.f;
        s.PopupRounding = 14.f;
        s.TabRounding = 10.f;
        s.ScrollbarRounding = 99.f;
        s.GrabRounding = 99.f;
        s.WindowBorderSize = gIncreaseContrast ? 1.5f : 1.f;
        s.ChildBorderSize = gIncreaseContrast ? 1.5f : 1.f;
        s.PopupBorderSize = gIncreaseContrast ? 1.5f : 1.f;
        s.FrameBorderSize = gIncreaseContrast ? 1.25f : 1.f;
        s.WindowPadding = {16.f, 14.f};
        s.FramePadding = {13.f, 8.f};
        s.ItemSpacing = {10.f, 10.f};
        s.CellPadding = {9.f, 6.f};
        s.TouchExtraPadding = {5.f, 5.f};
        s.ScrollbarSize = 6.f;
        s.GrabMinSize = 24.f;
        s.WindowTitleAlign = {0.f, .5f};
    };

    const float winAlphaDark = (gReduceTransparency || gIncreaseContrast) ? 1.f : .94f;
    const float childAlphaDark = (gReduceTransparency || gIncreaseContrast) ? 1.f : .97f;
    const float winAlphaLight = (gReduceTransparency || gIncreaseContrast) ? 1.f : .97f;
    const float childAlphaLight = (gReduceTransparency || gIncreaseContrast) ? 1.f : .98f;

    auto finalizeTheme = [&] {
        const bool isLight = IsLightTheme(themeIndex);
        if (gAccentOverride >= 0 && gAccentOverride < kAccentCount) {
            ImVec4 acc = Color(kAccentHex[gAccentOverride]);
            ImVec4 accText = (!isLight && gAccentOverride == 19) ? Color(0xCBD5E1) : acc;
            if (!isLight) {
                float lum = 0.2126f * acc.x + 0.7152f * acc.y + 0.0722f * acc.z;
                if (lum < 0.28f) accText = Blend(acc, Color(0xFFFFFF), 0.45f);
            }
            ImVec4 promFill = acc;
            ImVec4 promHover = Blend(acc, Color(0xFFFFFF), 0.16f);
            ImVec4 promActive = Blend(acc, Color(0x000000), 0.16f);

            gThemeColors.brand = accText;
            gThemeColors.accentText = accText;
            gThemeColors.check = isLight ? acc : accText;
            gThemeColors.prominentBtn = promFill;
            gThemeColors.prominentBtnHover = promHover;
            gThemeColors.prominentBtnActive = promActive;

            s.Colors[ImGuiCol_CheckMark] = gThemeColors.check;
            s.Colors[ImGuiCol_SliderGrabActive] = accText;
            s.Colors[ImGuiCol_SeparatorHovered] = accText;
            s.Colors[ImGuiCol_SeparatorActive] = accText;
            s.Colors[ImGuiCol_Header] = ImVec4(acc.x, acc.y, acc.z, isLight ? 0.16f : 0.26f);
            s.Colors[ImGuiCol_HeaderHovered] = ImVec4(acc.x, acc.y, acc.z, isLight ? 0.24f : 0.38f);
            s.Colors[ImGuiCol_HeaderActive] = ImVec4(acc.x, acc.y, acc.z, isLight ? 0.32f : 0.50f);
            s.Colors[ImGuiCol_TabActive] = ImVec4(acc.x, acc.y, acc.z, isLight ? 0.16f : 0.24f);
        }

        if (gGlassMode && !gReduceTransparency) {
            s.ChildRounding = 15.f;
            s.FrameRounding = 10.f;
            s.FrameBorderSize = 0.f;
            s.ChildBorderSize = 1.f;
            s.WindowBorderSize = 0.f;

            const ImVec4 glassBorder = isLight
                ? ImVec4(0.06f, 0.10f, 0.22f, gIncreaseContrast ? 0.24f : 0.11f)
                : ImVec4(1.f, 1.f, 1.f, gIncreaseContrast ? 0.24f : 0.11f);
            const ImVec4 glassSoft = isLight
                ? ImVec4(0.06f, 0.10f, 0.22f, 0.07f)
                : ImVec4(1.f, 1.f, 1.f, 0.07f);

            s.Colors[ImGuiCol_Border] = glassBorder;
            s.Colors[ImGuiCol_Separator] = glassSoft;
            gThemeColors.border = glassBorder;
            gThemeColors.borderSoft = glassSoft;

            if (isLight) {
                s.Colors[ImGuiCol_ChildBg] = ImVec4(1.f, 1.f, 1.f, 0.56f);
                s.Colors[ImGuiCol_FrameBg] = ImVec4(0.06f, 0.10f, 0.22f, 0.07f);
                s.Colors[ImGuiCol_FrameBgHovered] = ImVec4(0.06f, 0.10f, 0.22f, 0.11f);
                s.Colors[ImGuiCol_FrameBgActive] = ImVec4(0.06f, 0.10f, 0.22f, 0.15f);
                s.Colors[ImGuiCol_Button] = ImVec4(0.06f, 0.10f, 0.22f, 0.08f);
                s.Colors[ImGuiCol_ButtonHovered] = ImVec4(0.06f, 0.10f, 0.22f, 0.13f);
                s.Colors[ImGuiCol_ButtonActive] = ImVec4(0.06f, 0.10f, 0.22f, 0.18f);
                gThemeColors.dim = ImVec4(0.08f, 0.13f, 0.24f, 0.68f);
                s.Colors[ImGuiCol_ScrollbarGrab] = ImVec4(0.06f, 0.10f, 0.22f, 0.22f);
                s.Colors[ImGuiCol_ScrollbarGrabHovered] = ImVec4(0.06f, 0.10f, 0.22f, 0.38f);
                s.Colors[ImGuiCol_ScrollbarGrabActive] = ImVec4(0.06f, 0.10f, 0.22f, 0.55f);
            } else {
                s.Colors[ImGuiCol_ChildBg] = ImVec4(0.07f, 0.09f, 0.14f, 0.38f);
                s.Colors[ImGuiCol_FrameBg] = ImVec4(1.f, 1.f, 1.f, 0.09f);
                s.Colors[ImGuiCol_FrameBgHovered] = ImVec4(1.f, 1.f, 1.f, 0.14f);
                s.Colors[ImGuiCol_FrameBgActive] = ImVec4(1.f, 1.f, 1.f, 0.19f);
                s.Colors[ImGuiCol_Button] = ImVec4(1.f, 1.f, 1.f, 0.10f);
                s.Colors[ImGuiCol_ButtonHovered] = ImVec4(1.f, 1.f, 1.f, 0.16f);
                s.Colors[ImGuiCol_ButtonActive] = ImVec4(1.f, 1.f, 1.f, 0.22f);
                gThemeColors.dim = ImVec4(0.86f, 0.89f, 0.95f, 0.78f);
                s.Colors[ImGuiCol_ScrollbarGrab] = ImVec4(1.f, 1.f, 1.f, 0.22f);
                s.Colors[ImGuiCol_ScrollbarGrabHovered] = ImVec4(1.f, 1.f, 1.f, 0.38f);
                s.Colors[ImGuiCol_ScrollbarGrabActive] = ImVec4(1.f, 1.f, 1.f, 0.55f);
            }
            s.Colors[ImGuiCol_TextDisabled] = gThemeColors.dim;
            s.Colors[ImGuiCol_ScrollbarBg] = ImVec4(0.f, 0.f, 0.f, 0.f);
            gThemeColors.childBg = s.Colors[ImGuiCol_ChildBg];
            gThemeColors.frameBg = s.Colors[ImGuiCol_FrameBg];
            gThemeColors.frameHover = s.Colors[ImGuiCol_FrameBgHovered];
            gThemeColors.button = s.Colors[ImGuiCol_Button];
        }
    };

    if (themeIndex == static_cast<int>(Theme::PZLight)) {
        // PZ Blue-White Floating Dock preset (from Android-Mod-Menu Menu.java)
        ImGui::StyleColorsLight(&s);
        setCommonMetrics();
        s.WindowRounding = 16.f;
        s.ChildRounding = 10.f;
        s.FrameRounding = 8.f;
        const ImVec4 textPrimary = Color(0x0F1B3D);
        const ImVec4 textDim = gIncreaseContrast ? Color(0x364466) : Color(0x5B6B93);
        const ImVec4 borderCol = gIncreaseContrast ? Color(0x7C8CE0) : Color(0xA5B4FC);
        const ImVec4 hairline = Color(0xDBE5FA);
        const ImVec4 accent = Color(0x2563EB);
        const ImVec4 promHover = Color(0x3B82F6);
        const ImVec4 promActive = Color(0x1D4ED8);

        s.Colors[ImGuiCol_Text] = textPrimary;
        s.Colors[ImGuiCol_TextDisabled] = textDim;
        s.Colors[ImGuiCol_WindowBg] = Color(0xFFFFFF, winAlphaLight);
        s.Colors[ImGuiCol_ChildBg] = Color(0xF3F7FF, childAlphaLight);
        s.Colors[ImGuiCol_PopupBg] = Color(0xFFFFFF, .99f);
        s.Colors[ImGuiCol_Border] = borderCol;
        s.Colors[ImGuiCol_Separator] = hairline;
        s.Colors[ImGuiCol_SeparatorHovered] = accent;
        s.Colors[ImGuiCol_SeparatorActive] = accent;
        s.Colors[ImGuiCol_TitleBg] = Color(0xFFFFFF);
        s.Colors[ImGuiCol_TitleBgActive] = Color(0xFFFFFF);
        s.Colors[ImGuiCol_TitleBgCollapsed] = Color(0xFFFFFF);
        s.Colors[ImGuiCol_FrameBg] = Color(0xEAF1FF);
        s.Colors[ImGuiCol_FrameBgHovered] = Color(0xDCE8FF);
        s.Colors[ImGuiCol_FrameBgActive] = Color(0xBFD4FF);
        s.Colors[ImGuiCol_Button] = Color(0xEAF1FF);
        s.Colors[ImGuiCol_ButtonHovered] = Color(0xDCE8FF);
        s.Colors[ImGuiCol_ButtonActive] = Color(0xBFD4FF);
        s.Colors[ImGuiCol_Header] = ImVec4(accent.x, accent.y, accent.z, 0.14f);
        s.Colors[ImGuiCol_HeaderHovered] = ImVec4(accent.x, accent.y, accent.z, 0.22f);
        s.Colors[ImGuiCol_HeaderActive] = ImVec4(accent.x, accent.y, accent.z, 0.30f);
        s.Colors[ImGuiCol_Tab] = Color(0xEEF3FF);
        s.Colors[ImGuiCol_TabActive] = ImVec4(accent.x, accent.y, accent.z, 0.14f);
        s.Colors[ImGuiCol_TabHovered] = Color(0xDCE8FF);
        s.Colors[ImGuiCol_CheckMark] = Color(0x16A34A);
        s.Colors[ImGuiCol_SliderGrab] = Color(0x5B6B93);
        s.Colors[ImGuiCol_SliderGrabActive] = accent;
        s.Colors[ImGuiCol_TableBorderLight] = hairline;
        s.Colors[ImGuiCol_TableBorderStrong] = borderCol;

        gThemeColors = {
            accent, Color(0x16A34A), Color(0x16A34A), Color(0xD97706), Color(0xDC2626),
            textDim, borderCol, hairline,
            Color(0xF3F7FF, childAlphaLight), Color(0xEAF1FF), Color(0xDCE8FF),
            Color(0xEAF1FF), Color(0xEEF3FF), ImVec4(accent.x, accent.y, accent.z, 0.14f), Color(0xDCE8FF),
            accent, promHover, promActive, promActive, Color(0xFFFFFF)
        };
        finalizeTheme();
        return;
    }

    if (themeIndex == static_cast<int>(Theme::AppleDark)) {
        // Apple macOS / iPadOS Dark Vibrancy + deep console elevation (WCAG >= 4.5:1)
        ImGui::StyleColorsDark(&s);
        setCommonMetrics();
        const ImVec4 textPrimary = Color(0xf5f7fb);
        const ImVec4 textDim = gIncreaseContrast ? Color(0xd0d6e0) : Color(0x9ea8b8);
        const ImVec4 borderCol = gIncreaseContrast ? Color(0x7c8698) : Color(0x363d4a, .92f);
        const ImVec4 promFill = Color(0x0a6ce0);
        const ImVec4 promHover = Color(0x1f82f7);
        const ImVec4 promActive = Color(0x0056bd);
        const ImVec4 accent = Color(0x52a8ff);

        s.Colors[ImGuiCol_Text] = textPrimary;
        s.Colors[ImGuiCol_TextDisabled] = textDim;
        s.Colors[ImGuiCol_WindowBg] = Color(0x0e1117, winAlphaDark);
        s.Colors[ImGuiCol_ChildBg] = Color(0x161b24, childAlphaDark);
        s.Colors[ImGuiCol_PopupBg] = Color(0x1d2330, .99f);
        s.Colors[ImGuiCol_Border] = borderCol;
        s.Colors[ImGuiCol_Separator] = gIncreaseContrast ? Color(0x7c8698) : Color(0x2d3442, .90f);
        s.Colors[ImGuiCol_SeparatorHovered] = accent;
        s.Colors[ImGuiCol_SeparatorActive] = accent;
        s.Colors[ImGuiCol_TitleBg] = Color(0x141922, 1.f);
        s.Colors[ImGuiCol_TitleBgActive] = Color(0x181e29, 1.f);
        s.Colors[ImGuiCol_TitleBgCollapsed] = Color(0x141922, .95f);
        s.Colors[ImGuiCol_FrameBg] = Color(0x212836);
        s.Colors[ImGuiCol_FrameBgHovered] = Color(0x2c3547);
        s.Colors[ImGuiCol_FrameBgActive] = Color(0x374258);
        // Secondary actions use neutral elevated fills; reserve accent for PushProminentButton
        s.Colors[ImGuiCol_Button] = Color(0x232b3a);
        s.Colors[ImGuiCol_ButtonHovered] = Color(0x2f394c);
        s.Colors[ImGuiCol_ButtonActive] = Color(0x3a465c);
        s.Colors[ImGuiCol_Header] = Color(0x1f82f7, .24f);
        s.Colors[ImGuiCol_HeaderHovered] = Color(0x1f82f7, .36f);
        s.Colors[ImGuiCol_HeaderActive] = Color(0x1f82f7, .48f);
        s.Colors[ImGuiCol_Tab] = Color(0x1b212d);
        s.Colors[ImGuiCol_TabActive] = Color(0x1f82f7, .22f);
        s.Colors[ImGuiCol_TabHovered] = Color(0x262f40);
        s.Colors[ImGuiCol_CheckMark] = Color(0x30d158);
        s.Colors[ImGuiCol_SliderGrab] = Color(0xf5f7fb);
        s.Colors[ImGuiCol_SliderGrabActive] = accent;
        s.Colors[ImGuiCol_TableBorderLight] = Color(0x252c3a);
        s.Colors[ImGuiCol_TableBorderStrong] = borderCol;
        s.Colors[ImGuiCol_TableRowBg] = Color(0x161b24, .35f);
        s.Colors[ImGuiCol_TableRowBgAlt] = Color(0x212836, .36f);

        gThemeColors = {
            accent, Color(0x30d158), Color(0x30d158), Color(0xffb340), Color(0xff6961),
            textDim, borderCol, Color(0x252c3a),
            Color(0x161b24, childAlphaDark), Color(0x212836), Color(0x2c3547),
            Color(0x232b3a), Color(0x1b212d), Color(0x1f82f7, .22f), Color(0x262f40),
            promFill, promHover, promActive, accent, Color(0x374258)
        };
        finalizeTheme();
        return;
    }

    if (themeIndex == static_cast<int>(Theme::AppleLight)) {
        // Apple macOS / iPadOS Light Paper Vibrancy (WCAG >= 4.5:1 verified)
        ImGui::StyleColorsLight(&s);
        setCommonMetrics();
        const ImVec4 textPrimary = Color(0x1c1c1e);
        const ImVec4 textDim = gIncreaseContrast ? Color(0x3a3a3c) : Color(0x5c5c60);
        const ImVec4 borderCol = gIncreaseContrast ? Color(0x636366) : Color(0xc7c7cc, .95f);
        const ImVec4 promFill = Color(0x005ec4);
        const ImVec4 promHover = Color(0x0a70dd);
        const ImVec4 promActive = Color(0x004da3);

        s.Colors[ImGuiCol_Text] = textPrimary;
        s.Colors[ImGuiCol_TextDisabled] = textDim;
        s.Colors[ImGuiCol_WindowBg] = Color(0xf2f2f7, winAlphaLight);
        s.Colors[ImGuiCol_ChildBg] = Color(0xffffff, childAlphaLight);
        s.Colors[ImGuiCol_PopupBg] = Color(0xffffff, .99f);
        s.Colors[ImGuiCol_Border] = borderCol;
        s.Colors[ImGuiCol_Separator] = gIncreaseContrast ? Color(0x8e8e93) : Color(0xd1d1d6);
        s.Colors[ImGuiCol_SeparatorHovered] = promFill;
        s.Colors[ImGuiCol_SeparatorActive] = promFill;
        s.Colors[ImGuiCol_TitleBg] = Color(0xe5e5ea);
        s.Colors[ImGuiCol_TitleBgActive] = Color(0xf5f5fa);
        s.Colors[ImGuiCol_TitleBgCollapsed] = Color(0xe5e5ea);
        s.Colors[ImGuiCol_FrameBg] = Color(0xe5e5ea);
        s.Colors[ImGuiCol_FrameBgHovered] = Color(0xd8d8df);
        s.Colors[ImGuiCol_FrameBgActive] = Color(0xc7c7cc);
        // Secondary buttons stay neutral light gray with dark text (13.55:1)
        s.Colors[ImGuiCol_Button] = Color(0xe5e5ea);
        s.Colors[ImGuiCol_ButtonHovered] = Color(0xd8d8df);
        s.Colors[ImGuiCol_ButtonActive] = Color(0xc7c7cc);
        s.Colors[ImGuiCol_Header] = Color(0x007aff, .14f);
        s.Colors[ImGuiCol_HeaderHovered] = Color(0x007aff, .22f);
        s.Colors[ImGuiCol_HeaderActive] = Color(0x007aff, .30f);
        s.Colors[ImGuiCol_Tab] = Color(0xe5e5ea);
        s.Colors[ImGuiCol_TabActive] = Color(0x007aff, .14f);
        s.Colors[ImGuiCol_TabHovered] = Color(0xd8d8df);
        s.Colors[ImGuiCol_CheckMark] = Color(0x248a3d);
        s.Colors[ImGuiCol_SliderGrab] = Color(0x3a3a3c);
        s.Colors[ImGuiCol_SliderGrabActive] = promFill;
        s.Colors[ImGuiCol_TableBorderLight] = Color(0xe5e5ea);
        s.Colors[ImGuiCol_TableBorderStrong] = borderCol;

        gThemeColors = {
            promFill, Color(0x248a3d), Color(0x1b7a34), Color(0x995200), Color(0xc41e25),
            textDim, borderCol, Color(0xe5e5ea),
            Color(0xffffff, childAlphaLight), Color(0xe5e5ea), Color(0xd8d8df),
            Color(0xe5e5ea), Color(0xe5e5ea), Color(0x007aff, .14f), Color(0xd8d8df),
            promFill, promHover, promActive, promFill, Color(0xffffff)
        };
        finalizeTheme();
        return;
    }

    if (themeIndex == static_cast<int>(Theme::Dark)) {
        ImGui::StyleColorsDark(&s);
        setCommonMetrics();
        gThemeColors = {
            Color(0x6bb8ff), Color(0x5eadff), Color(0x7dd87d), Color(0xe5c07b), Color(0xff6b6b),
            s.Colors[ImGuiCol_TextDisabled], s.Colors[ImGuiCol_Border], Color(0x2a2d34),
            s.Colors[ImGuiCol_ChildBg], s.Colors[ImGuiCol_FrameBg], s.Colors[ImGuiCol_FrameBgHovered],
            s.Colors[ImGuiCol_Button], s.Colors[ImGuiCol_Tab], s.Colors[ImGuiCol_TabActive],
            s.Colors[ImGuiCol_TabHovered],
            Color(0x0066da), Color(0x0a78f0), Color(0x0054b8), Color(0x6bb8ff), Color(0x48484a)
        };
        finalizeTheme();
        return;
    }
    if (themeIndex == static_cast<int>(Theme::Light)) {
        ImGui::StyleColorsLight(&s);
        setCommonMetrics();
        gThemeColors = {
            Color(0x005ec4), Color(0x1b7a34), Color(0x1b7a34), Color(0x995200), Color(0xc41e25),
            s.Colors[ImGuiCol_TextDisabled], s.Colors[ImGuiCol_Border], Color(0xd0d7e2),
            s.Colors[ImGuiCol_ChildBg], s.Colors[ImGuiCol_FrameBg], s.Colors[ImGuiCol_FrameBgHovered],
            s.Colors[ImGuiCol_Button], s.Colors[ImGuiCol_Tab], s.Colors[ImGuiCol_TabActive],
            s.Colors[ImGuiCol_TabHovered],
            Color(0x005ec4), Color(0x0a70dd), Color(0x004da3), Color(0x005ec4), Color(0xffffff)
        };
        finalizeTheme();
        return;
    }
    if (themeIndex == static_cast<int>(Theme::Classic)) {
        ImGui::StyleColorsClassic(&s);
        setCommonMetrics();
        gThemeColors = {
            Color(0x88b4ff), Color(0x6bb8ff), Color(0x7dd87d), Color(0xe5c07b), Color(0xff6b6b),
            s.Colors[ImGuiCol_TextDisabled], s.Colors[ImGuiCol_Border], Color(0x3a3a4a),
            s.Colors[ImGuiCol_ChildBg], s.Colors[ImGuiCol_FrameBg], s.Colors[ImGuiCol_FrameBgHovered],
            s.Colors[ImGuiCol_Button], s.Colors[ImGuiCol_Tab], s.Colors[ImGuiCol_TabActive],
            s.Colors[ImGuiCol_TabHovered],
            Color(0x2856a3), Color(0x356cc4), Color(0x1d417d), Color(0x88b4ff), Color(0x52526e)
        };
        finalizeTheme();
        return;
    }
    if (themeIndex == static_cast<int>(Theme::Purple)) {
        // Cracked v721 Default purple palette (#2B2333 / #332B41 / #746A85 / #B8A8D1 / #D6D3E2)
        ImGui::StyleColorsDark(&s);
        setCommonMetrics();
        s.Colors[ImGuiCol_Text] = Color(0xd6d3e2);
        s.Colors[ImGuiCol_TextDisabled] = Color(0xa59bb8);
        s.Colors[ImGuiCol_WindowBg] = Color(0x1e1824, gReduceTransparency ? 1.f : .97f);
        s.Colors[ImGuiCol_ChildBg] = Color(0x261f2e);
        s.Colors[ImGuiCol_PopupBg] = Color(0x221b2a, .98f);
        s.Colors[ImGuiCol_Border] = Color(0x746a85);
        s.Colors[ImGuiCol_Separator] = Color(0x473c57);
        s.Colors[ImGuiCol_SeparatorHovered] = Color(0xb8a8d1);
        s.Colors[ImGuiCol_TitleBg] = Color(0x2b2333);
        s.Colors[ImGuiCol_TitleBgActive] = Color(0x332b41);
        s.Colors[ImGuiCol_TitleBgCollapsed] = Color(0x2b2333);
        s.Colors[ImGuiCol_FrameBg] = Color(0x332b41);
        s.Colors[ImGuiCol_FrameBgHovered] = Color(0x453a57);
        s.Colors[ImGuiCol_FrameBgActive] = Color(0x56486e);
        s.Colors[ImGuiCol_Button] = Color(0x3d3152);
        s.Colors[ImGuiCol_ButtonHovered] = Color(0x4f406b);
        s.Colors[ImGuiCol_ButtonActive] = Color(0x614f82);
        s.Colors[ImGuiCol_Header] = Color(0x4e3c6b);
        s.Colors[ImGuiCol_HeaderHovered] = Color(0x634d85);
        s.Colors[ImGuiCol_HeaderActive] = Color(0x755c9e);
        s.Colors[ImGuiCol_Tab] = Color(0x2b2333);
        s.Colors[ImGuiCol_TabActive] = Color(0x5b467a);
        s.Colors[ImGuiCol_TabHovered] = Color(0x725998);
        s.Colors[ImGuiCol_CheckMark] = Color(0xb8a8d1);
        s.Colors[ImGuiCol_SliderGrab] = Color(0xb8a8d1);
        s.Colors[ImGuiCol_SliderGrabActive] = Color(0xd6d3e2);

        gThemeColors = {
            Color(0xb8a8d1), Color(0xb8a8d1), Color(0x7dd87d), Color(0xe5c07b), Color(0xff6b6b),
            Color(0xa59bb8), Color(0x746a85), Color(0x473c57),
            Color(0x261f2e), Color(0x332b41), Color(0x453a57),
            Color(0x3d3152), Color(0x2b2333), Color(0x5b467a), Color(0x725998),
            Color(0x5b467a), Color(0x725998), Color(0x473561), Color(0xd0c2e8), Color(0x5b467a)
        };
        finalizeTheme();
        return;
    }

    // Theme::Blue — WebUI Redesign (:root tokens)
    ImGui::StyleColorsDark(&s);
    setCommonMetrics();
    s.Colors[ImGuiCol_Text] = Color(0xe8ecf4);
    s.Colors[ImGuiCol_TextDisabled] = Color(0xa2acbf);
    s.Colors[ImGuiCol_WindowBg] = Color(0x0e131d, gReduceTransparency ? 1.f : .97f);
    s.Colors[ImGuiCol_ChildBg] = Color(0x131a26);
    s.Colors[ImGuiCol_PopupBg] = Color(0x121722, .99f);
    s.Colors[ImGuiCol_Border] = Color(0x334a6b);
    s.Colors[ImGuiCol_Separator] = Color(0x20304a);
    s.Colors[ImGuiCol_SeparatorHovered] = Color(0x5eadff);
    s.Colors[ImGuiCol_SeparatorActive] = Color(0x6bb8ff);
    s.Colors[ImGuiCol_TitleBg] = Color(0x14335c);
    s.Colors[ImGuiCol_TitleBgActive] = Color(0x14335c);
    s.Colors[ImGuiCol_TitleBgCollapsed] = Color(0x14335c);
    s.Colors[ImGuiCol_FrameBg] = Color(0x1f2e45);
    s.Colors[ImGuiCol_FrameBgHovered] = Color(0x2b4a75);
    s.Colors[ImGuiCol_FrameBgActive] = Color(0x2e5992);
    s.Colors[ImGuiCol_Button] = Color(0x1f2e45);
    s.Colors[ImGuiCol_ButtonHovered] = Color(0x2b4a75);
    s.Colors[ImGuiCol_ButtonActive] = Color(0x2e5992);
    s.Colors[ImGuiCol_Header] = Color(0x1f4a7d);
    s.Colors[ImGuiCol_HeaderHovered] = Color(0x2b5c98);
    s.Colors[ImGuiCol_HeaderActive] = Color(0x2663b0);
    s.Colors[ImGuiCol_Tab] = Color(0x1a3052);
    s.Colors[ImGuiCol_TabActive] = Color(0x2663b0);
    s.Colors[ImGuiCol_TabHovered] = Color(0x3075c7);
    s.Colors[ImGuiCol_CheckMark] = Color(0x5eadff);
    s.Colors[ImGuiCol_SliderGrab] = Color(0x5eadff);
    s.Colors[ImGuiCol_SliderGrabActive] = Color(0x6bb8ff);
    s.Colors[ImGuiCol_TableBorderLight] = Color(0x20304a);
    s.Colors[ImGuiCol_TableBorderStrong] = Color(0x334a6b);

    gThemeColors = {
        Color(0x6bb8ff), Color(0x5eadff), Color(0x7dd87d), Color(0xe5c07b), Color(0xff6b6b),
        Color(0xa2acbf), Color(0x334a6b), Color(0x20304a),
        Color(0x131a26), Color(0x1f2e45), Color(0x2b4a75),
        Color(0x1f2e45), Color(0x1a3052), Color(0x2663b0), Color(0x3075c7),
        Color(0x0066da), Color(0x0a78f0), Color(0x0054b8), Color(0x6bb8ff), Color(0x2663b0)
    };
    finalizeTheme();
}

const ThemeColors &Colors() {
    static bool initialized = false;
    if (!initialized && gThemeColors.brand.w == 0.f) {
        initialized = true;
        ApplyTheme(0);
    }
    return gThemeColors;
}

void PushProminentButton() {
    const auto &c = Colors();
    ImGui::PushStyleColor(ImGuiCol_Button, c.prominentBtn);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, c.prominentBtnHover);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, c.prominentBtnActive);
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.f, 1.f, 1.f, 1.f));
}

void PopProminentButton() { ImGui::PopStyleColor(4); }

void PushDestructiveButton() {
    const auto &c = Colors();
    ImGui::PushStyleColor(ImGuiCol_Button, Blend(c.frameBg, c.danger, .16f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, Blend(c.frameBg, c.danger, .26f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, Blend(c.frameBg, c.danger, .36f));
    ImGui::PushStyleColor(ImGuiCol_Text, c.danger);
}

void PopDestructiveButton() { ImGui::PopStyleColor(4); }

void Heading(const char *title, const char *subtitle) {
    ImVec2 p = ImGui::GetCursorScreenPos();
    float barH = ImGui::GetTextLineHeight() * 1.12f;
    ImGui::GetWindowDrawList()->AddRectFilled({p.x, p.y + 2.f}, {p.x + 3.f, p.y + barH},
                                              ImGui::GetColorU32(Colors().brand), 2.f);
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 9.f);
    ImGui::SetWindowFontScale(1.14f);
    ImGui::TextColored(ImGui::GetStyleColorVec4(ImGuiCol_Text), "%s", title);
    ImGui::SetWindowFontScale(1.0f);
    if (subtitle && *subtitle) {
        float subW = ImGui::CalcTextSize(subtitle).x + 14.f;
        float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
        if (right - ImGui::GetItemRectMax().x >= subW) {
            ImGui::SameLine(0.f, 10.f);
            ImGui::TextColored(Colors().dim, "%s", subtitle);
        } else {
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 9.f);
            ImGui::TextColored(Colors().dim, "%s", subtitle);
        }
    }
    ImGui::Spacing();
}

void SectionLabel(const char *title) {
    ImGui::Spacing();
    ImGui::SetWindowFontScale(0.84f);
    PushBold();
    ImGui::TextColored(Colors().dim, "%s", title);
    PopBold();
    ImGui::SetWindowFontScale(1.0f);
    ImVec2 p = ImGui::GetCursorScreenPos();
    float w = ImGui::GetContentRegionAvail().x;
    ImGui::GetWindowDrawList()->AddLine({p.x, p.y + 1.f}, {p.x + w, p.y + 1.f},
                                        ImGui::GetColorU32(Colors().borderSoft), 0.5f);
    ImGui::Dummy({0, 5.f});
}

void GroupHeader(const char *kicker, const char *subtitle) {
    ImGui::Dummy({0.f, 2.f});
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 6.f);
    ImGui::SetWindowFontScale(0.82f);
    PushBold();
    ImGui::TextColored(Colors().dim, "%s", kicker ? kicker : "");
    PopBold();
    ImGui::SetWindowFontScale(1.0f);
    if (subtitle && *subtitle) {
        const float subW = ImGui::CalcTextSize(subtitle).x * 0.86f + 12.f;
        const float availRight = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
        if (availRight - ImGui::GetItemRectMax().x >= subW) {
            ImGui::SameLine(0.f, 8.f);
            ImGui::SetWindowFontScale(0.84f);
            const ImVec4 subCol = ImVec4(Colors().dim.x, Colors().dim.y, Colors().dim.z, Colors().dim.w * 0.72f);
            ImGui::TextColored(subCol, "%s", subtitle);
            ImGui::SetWindowFontScale(1.0f);
        }
    }
    ImGui::Dummy({0.f, 2.f});
}

void RowDivider() {
    ImVec2 p = ImGui::GetCursorScreenPos();
    const float w = ImGui::GetContentRegionAvail().x;
    const float inset = std::min(8.f, w * 0.04f);
    const bool isLight = (ImGui::GetStyleColorVec4(ImGuiCol_Text).x < 0.3f);
    const ImU32 col = isLight ? IM_COL32(15, 23, 42, 22) : IM_COL32(255, 255, 255, 20);
    ImGui::GetWindowDrawList()->AddLine({p.x + inset, p.y}, {p.x + w - inset, p.y}, col, 1.f);
    ImGui::Dummy({0.f, 1.f});
}

void NextControl(float width) {
    // Remaining width is relative to the current item. Never use a screen-space X offset.
    float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    if (right - ImGui::GetItemRectMax().x >= width + ImGui::GetStyle().ItemSpacing.x)
        ImGui::SameLine();
}

std::string Field(const char *label) {
    ImGui::TextWrapped("%s", label);
    ImGui::SetNextItemWidth(-1);
    return std::string("##") + label;
}

void BeginCard(const char *id, ImVec2 size, ImGuiWindowFlags flags, ImGuiChildFlags childFlags) {
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {10.f, 8.f});
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {8.f, 2.f});
    ImGui::BeginChild(id, size, ImGuiChildFlags_Border | ImGuiChildFlags_AlwaysUseWindowPadding | childFlags, flags);
    if (!gReduceTransparency && !gIncreaseContrast) {
        ImVec2 p = ImGui::GetWindowPos();
        float w = ImGui::GetWindowWidth();
        float r = ImGui::GetStyle().ChildRounding;
        const bool isLight = (ImGui::GetStyleColorVec4(ImGuiCol_Text).x < 0.3f);
        ImU32 sheen = isLight ? IM_COL32(255, 255, 255, 150) : IM_COL32(255, 255, 255, 28);
        ImGui::GetWindowDrawList()->AddLine({p.x + r * .55f, p.y + 1.f},
                                            {p.x + std::max(r * .55f, w - r * .55f), p.y + 1.f}, sheen, 1.f);
    }
}

void EndCard() {
    ImGui::EndChild();
    ImGui::PopStyleVar(2);
}

bool BeginNavTab(const char *label, Icon icon, ImGuiTabItemFlags flags) {
    std::string text = "   ";
    text += label;
    text += "###nav";
    text += std::to_string(int(icon));
    ImGui::PushStyleColor(ImGuiCol_Tab, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_TabActive, ImVec4(Colors().brand.x, Colors().brand.y, Colors().brand.z, 0.20f));
    ImGui::PushStyleColor(ImGuiCol_TabHovered, ImVec4(Colors().tabHover.x, Colors().tabHover.y, Colors().tabHover.z, 0.65f));
    bool active = ImGui::BeginTabItem(text.c_str(), nullptr, flags);
    ImGui::PopStyleColor(3);
    ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    if (b.x > a.x) {
        auto *bar = ImGui::GetCurrentTabBar();
        auto *draw = ImGui::GetWindowDrawList();
        draw->PushClipRect({bar->ScrollingRectMinX, bar->BarRect.Min.y},
                           {bar->ScrollingRectMaxX, bar->BarRect.Max.y}, true);
        float size = ImGui::GetFontSize() * .82f;
        DrawIcon(icon, {a.x + ImGui::GetStyle().FramePadding.x * .8f, a.y + (b.y - a.y - size) * .5f}, size,
                 ImGui::GetColorU32(active ? Colors().brand : Colors().dim));
        draw->PopClipRect();
        if (active) {
            auto &ink = InkState();
            ink.targetX = a.x;
            ink.targetW = b.x - a.x;
            ink.hasTarget = true;
            if (!ink.initialized) {
                ink.x = ink.targetX;
                ink.w = ink.targetW;
                ink.initialized = true;
            }
        }
    }
    return active;
}

void UpdateNavInk(const char * /*tabBarId*/) {
    auto &ink = InkState();
    if (!ink.hasTarget) return;
    if (auto *bar = ImGui::GetCurrentTabBar()) {
        float dt = std::clamp(ImGui::GetIO().DeltaTime * 18.f, 0.f, 1.f);
        ink.x = ImLerp(ink.x, ink.targetX, dt);
        ink.w = ImLerp(ink.w, ink.targetW, dt);
        auto *draw = ImGui::GetWindowDrawList();
        draw->PushClipRect({bar->ScrollingRectMinX, bar->BarRect.Min.y},
                           {bar->ScrollingRectMaxX, bar->BarRect.Max.y + 3.f}, true);
        float y = bar->BarRect.Max.y - 1.f;
        draw->AddLine({bar->ScrollingRectMinX, y}, {bar->ScrollingRectMaxX, y}, ImGui::GetColorU32(Colors().border), 1.f);
        draw->AddRectFilled({ink.x + 6.f, y - 2.5f}, {ink.x + std::max(12.f, ink.w - 6.f), y + 0.5f},
                            ImGui::GetColorU32(Colors().brand), 2.5f);
        draw->PopClipRect();
    }
    ink.hasTarget = false;
}

void BeginNavGroup(const char *id) {
    gActiveNavGroup = ImHashStr(id ? id : "NavGroup");
    gNavGroupDrawList = ImGui::GetWindowDrawList();
    if (gNavGroupDrawList) {
        gNavGroupDrawList->ChannelsSplit(2);
        gNavGroupDrawList->ChannelsSetCurrent(1);
    }
    GetNavPill(gActiveNavGroup).hasTarget = false;
}

void EndNavGroup() {
    if (gNavGroupDrawList) {
        gNavGroupDrawList->ChannelsSetCurrent(0);
        if (gActiveNavGroup != 0) {
            NavPillState &st = GetNavPill(gActiveNavGroup);
            if (st.hasTarget) {
                if (!st.initialized) {
                    st.min = st.targetMin;
                    st.max = st.targetMax;
                    st.velMin = {0.f, 0.f};
                    st.velMax = {0.f, 0.f};
                    st.initialized = true;
                } else {
                    const float dt = std::clamp(ImGui::GetIO().DeltaTime, 0.001f, 0.033f);
                    StepSpring(st.min.x, st.velMin.x, st.targetMin.x, 280.f, 23.f, dt);
                    StepSpring(st.min.y, st.velMin.y, st.targetMin.y, 280.f, 23.f, dt);
                    StepSpring(st.max.x, st.velMax.x, st.targetMax.x, 280.f, 23.f, dt);
                    StepSpring(st.max.y, st.velMax.y, st.targetMax.y, 280.f, 23.f, dt);
                }

                const bool isLight = (ImGui::GetStyleColorVec4(ImGuiCol_Text).x < 0.3f);
                const auto &c = Colors();
                const ImVec2 winPos = ImGui::GetWindowPos();
                const ImVec2 drawMin{winPos.x + st.min.x, winPos.y + st.min.y};
                const ImVec2 drawMax{winPos.x + st.max.x, winPos.y + st.max.y};
                const ImVec4 fill = isLight
                    ? ImVec4(c.brand.x, c.brand.y, c.brand.z, 0.14f)
                    : ImVec4(1.f, 1.f, 1.f, 0.14f);
                const ImVec4 border = isLight
                    ? ImVec4(c.brand.x, c.brand.y, c.brand.z, 0.32f)
                    : ImVec4(1.f, 1.f, 1.f, 0.26f);
                const ImU32 sheen = isLight ? IM_COL32(255, 255, 255, 220) : IM_COL32(255, 255, 255, 108);

                gNavGroupDrawList->AddRectFilled(drawMin, drawMax, ImGui::GetColorU32(fill), st.rounding);
                gNavGroupDrawList->AddLine({drawMin.x + st.rounding * 0.55f, drawMin.y + 1.f},
                                           {drawMax.x - st.rounding * 0.55f, drawMin.y + 1.f}, sheen, 1.f);
                gNavGroupDrawList->AddRect(drawMin, drawMax, ImGui::GetColorU32(border), st.rounding, 0, 1.f);
            }
        }
        gNavGroupDrawList->ChannelsMerge();
    }
    gActiveNavGroup = 0;
    gNavGroupDrawList = nullptr;
}

bool SideNavItem(const char *id, const char *label, Icon icon, bool active) {
    ImGui::PushID(id);
    const float availW = std::max(1.f, ImGui::GetContentRegionAvail().x);
    const float rowH = std::max(34.f, ImGui::GetFrameHeight() + 6.f);
    ImVec2 p = ImGui::GetCursorScreenPos();
    bool clicked = ImGui::InvisibleButton("##SideNavBtn", {availW, rowH});
    bool hovered = ImGui::IsItemHovered();
    bool held = ImGui::IsItemActive();

    const auto &c = Colors();
    auto *draw = ImGui::GetWindowDrawList();
    const float rounding = std::min(11.f, rowH * 0.35f);

    if (active) {
        if (gActiveNavGroup != 0) {
            NavPillState &st = GetNavPill(gActiveNavGroup);
            const ImVec2 winPos = ImGui::GetWindowPos();
            st.targetMin = {p.x - winPos.x, p.y - winPos.y};
            st.targetMax = {p.x + availW - winPos.x, p.y + rowH - winPos.y};
            st.rounding = rounding;
            st.hasTarget = true;
        } else {
            ImVec4 bg = ImVec4(c.brand.x, c.brand.y, c.brand.z, held ? 0.30f : (hovered ? 0.25f : 0.20f));
            draw->AddRectFilled(p, {p.x + availW, p.y + rowH}, ImGui::GetColorU32(bg), rounding);
            draw->AddRectFilled({p.x + 2.f, p.y + 6.f}, {p.x + 5.5f, p.y + rowH - 6.f},
                                ImGui::GetColorU32(c.brand), 2.f);
        }
    } else if (hovered || held) {
        const bool isLight = (ImGui::GetStyleColorVec4(ImGuiCol_Text).x < 0.3f);
        ImVec4 bg = isLight
            ? ImVec4(0.06f, 0.09f, 0.16f, held ? 0.10f : 0.06f)
            : ImVec4(1.f, 1.f, 1.f, held ? 0.12f : 0.07f);
        draw->AddRectFilled(p, {p.x + availW, p.y + rowH}, ImGui::GetColorU32(bg), rounding);
    }

    const float iconSize = ImGui::GetFontSize() * 0.88f;
    const float iconX = p.x + 12.f;
    const float iconY = p.y + (rowH - iconSize) * 0.5f;
    DrawIcon(icon, {iconX, iconY}, iconSize, ImGui::GetColorU32(active ? c.brand : c.dim));

    const float textX = iconX + iconSize + 9.f;
    const float textY = p.y + (rowH - ImGui::GetTextLineHeight()) * 0.5f;
    const ImVec4 textCol = active ? ImGui::GetStyleColorVec4(ImGuiCol_Text)
                                  : Blend(ImGui::GetStyleColorVec4(ImGuiCol_Text), c.dim, 0.35f);
    ImFont *txtFont = active ? BoldFont() : ImGui::GetFont();
    draw->PushClipRect({textX, p.y}, {p.x + availW - 6.f, p.y + rowH}, true);
    draw->AddText(txtFont, ImGui::GetFontSize(), {textX, textY}, ImGui::GetColorU32(textCol), label ? label : "");
    draw->PopClipRect();

    ImGui::PopID();
    return clicked;
}

bool DockNavItem(const char *id, const char *label, Icon icon, bool active) {
    ImGui::PushID(id);
    const float availW = std::max(1.f, ImGui::GetContentRegionAvail().x);
    const float rowH = std::max(46.f, ImGui::GetFontSize() * 2.45f);
    ImVec2 p = ImGui::GetCursorScreenPos();
    bool clicked = ImGui::InvisibleButton("##DockNavBtn", {availW, rowH});
    bool hovered = ImGui::IsItemHovered();
    bool held = ImGui::IsItemActive();

    const auto &c = Colors();
    auto *draw = ImGui::GetWindowDrawList();
    const float rounding = 12.f;

    if (active) {
        if (gActiveNavGroup != 0) {
            NavPillState &st = GetNavPill(gActiveNavGroup);
            const ImVec2 winPos = ImGui::GetWindowPos();
            st.targetMin = {p.x - winPos.x, p.y - winPos.y};
            st.targetMax = {p.x + availW - winPos.x, p.y + rowH - winPos.y};
            st.rounding = rounding;
            st.hasTarget = true;
        } else {
            ImVec4 bg(c.brand.x, c.brand.y, c.brand.z, held ? 0.24f : (hovered ? 0.20f : 0.16f));
            ImVec4 bd(c.brand.x, c.brand.y, c.brand.z, 0.42f);
            draw->AddRectFilled(p, {p.x + availW, p.y + rowH}, ImGui::GetColorU32(bg), rounding);
            draw->AddRect(p, {p.x + availW, p.y + rowH}, ImGui::GetColorU32(bd), rounding, 0, 1.f);
        }
    } else if (hovered || held) {
        const bool isLight = (ImGui::GetStyleColorVec4(ImGuiCol_Text).x < 0.3f);
        ImVec4 bg = isLight
            ? ImVec4(0.06f, 0.09f, 0.16f, held ? 0.10f : 0.06f)
            : ImVec4(1.f, 1.f, 1.f, held ? 0.12f : 0.07f);
        draw->AddRectFilled(p, {p.x + availW, p.y + rowH}, ImGui::GetColorU32(bg), rounding);
    }

    const float iconSize = std::clamp(ImGui::GetFontSize() * 0.98f, 16.f, 24.f);
    const float topPad = std::max(5.f, (rowH - iconSize - ImGui::GetTextLineHeight() * 0.85f) * 0.42f);
    const ImVec2 iconPos{p.x + (availW - iconSize) * 0.5f, p.y + topPad};
    const ImVec4 itemCol = active ? c.brand : c.dim;
    const ImVec4 labelCol = active ? ImGui::GetStyleColorVec4(ImGuiCol_Text) : c.dim;
    DrawIcon(icon, iconPos, iconSize, ImGui::GetColorU32(itemCol));

    if (label && *label) {
        const float fontScale = 0.78f;
        ImFont *font = active ? BoldFont() : ImGui::GetFont();
        const float fSize = ImGui::GetFontSize() * fontScale;
        ImVec2 txtSz = font->CalcTextSizeA(fSize, availW - 4.f, 0.f, label);
        const float textX = p.x + std::max(2.f, (availW - txtSz.x) * 0.5f);
        const float textY = std::min(p.y + rowH - fSize - 4.f, iconPos.y + iconSize + 3.f);
        draw->PushClipRect({p.x + 2.f, p.y}, {p.x + availW - 2.f, p.y + rowH}, true);
        draw->AddText(font, fSize, {textX, textY}, ImGui::GetColorU32(labelCol), label);
        draw->PopClipRect();
    }

    ImGui::PopID();
    return clicked;
}

bool ToggleSwitch(const char *id, const char *label, bool *v, bool disabled) {
    static std::unordered_map<ImGuiID, ToggleSpringState> animMap;
    ImGui::PushID(id);
    if (disabled) ImGui::BeginDisabled();

    float fontH = ImGui::GetFontSize();
    float h = std::max(22.f, fontH * 1.28f);
    float w = h * 1.82f;
    ImVec2 p = ImGui::GetCursorScreenPos();
    bool hasLabel = (label && *label);
    float avail = ImGui::GetContentRegionAvail().x;

    bool pressed = false;
    ImGui::BeginGroup();
    if (hasLabel) {
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + std::max(1.f, avail - w - ImGui::GetStyle().ItemSpacing.x));
        ImGui::AlignTextToFramePadding();
        ImGui::TextWrapped("%s", label);
        ImGui::PopTextWrapPos();
        float switchX = p.x + std::max(0.f, avail - w);
        ImGui::SameLine(0.f, 0.f);
        ImGui::SetCursorScreenPos({switchX, p.y + std::max(0.f, (ImGui::GetFrameHeight() - h) * .5f)});
    }

    ImVec2 sp = ImGui::GetCursorScreenPos();
    if (ImGui::InvisibleButton("##sw", {w, h}) && !disabled) {
        *v = !*v;
        pressed = true;
    }
    const bool held = ImGui::IsItemActive() && !disabled;
    ImGuiID animId = ImGui::GetItemID();
    ToggleSpringState &st = animMap[animId];
    float target = *v ? 1.f : 0.f;
    const float dt = std::clamp(ImGui::GetIO().DeltaTime, 0.001f, 0.033f);
    if (!st.initialized) {
        st.pos = target;
        st.vel = 0.f;
        st.stretch = 0.f;
        st.initialized = true;
    } else {
        StepSpring(st.pos, st.vel, target, 340.f, 24.f, dt);
        st.pos = std::clamp(st.pos, -0.06f, 1.06f);
        st.stretch = ImLerp(st.stretch, held ? 1.f : 0.f, std::clamp(dt * 20.f, 0.f, 1.f));
    }
    const float t = std::clamp(st.pos, 0.f, 1.f);

    auto *draw = ImGui::GetWindowDrawList();
    // iOS-style switch track + spring-animated squashed white capsule thumb
    ImU32 bgCol = ImGui::GetColorU32(Blend(Colors().frameBg, Colors().check, t));
    ImU32 borderCol = ImGui::GetColorU32(Blend(Colors().border, Colors().check, t));
    if (disabled) {
        bgCol = ImGui::GetColorU32(ImVec4(Colors().frameBg.x, Colors().frameBg.y, Colors().frameBg.z, 0.45f));
    }
    float r = h * .5f;
    draw->AddRectFilled(sp, {sp.x + w, sp.y + h}, bgCol, r);
    draw->AddRect(sp, {sp.x + w, sp.y + h}, borderCol, r, 0, 1.f);
    float pad = std::max(2.f, h * .13f);
    float knobD = h - pad * 2.f;
    float velSquash = std::min(0.18f, std::abs(st.vel) * 0.035f);
    float knobW = knobD * (1.f + std::max(st.stretch * 0.24f, velSquash));
    float travel = w - pad * 2.f - knobW;
    float knobLeft = sp.x + pad + travel * st.pos;
    float knobTop = sp.y + pad;
    draw->AddRectFilled({knobLeft, knobTop + 1.5f}, {knobLeft + knobW, knobTop + knobD + 1.5f},
                        IM_COL32(0, 0, 0, 52), knobD * 0.5f);
    draw->AddRectFilled({knobLeft, knobTop}, {knobLeft + knobW, knobTop + knobD},
                        IM_COL32(255, 255, 255, disabled ? 140 : 255), knobD * 0.5f);

    ImGui::EndGroup();
    if (disabled) ImGui::EndDisabled();
    ImGui::PopID();
    return pressed;
}

bool ToggleRow(const char *id, const char *label, const char *desc, bool *v, bool disabled) {
    static std::unordered_map<ImGuiID, ToggleSpringState> rowAnim;
    ImGui::PushID(id);
    if (disabled) ImGui::BeginDisabled();

    const float availW = std::max(80.f, ImGui::GetContentRegionAvail().x);
    const float fSize = ImGui::GetFontSize();
    const float swH = std::max(24.f, fSize * 1.24f);
    const float swW = swH * 1.76f;
    const float padX = 8.f;
    const float textAvailW = std::max(40.f, availW - swW - padX * 2.f - 10.f);
    const bool hasDesc = (desc && *desc);

    ImFont *titleFont = BoldFont();
    ImFont *descFont = ImGui::GetFont();
    const float descSize = fSize * 0.84f;
    const ImVec2 titleSz = titleFont->CalcTextSizeA(fSize, textAvailW, textAvailW, label ? label : "");
    const ImVec2 descSz = hasDesc ? descFont->CalcTextSizeA(descSize, textAvailW, textAvailW, desc) : ImVec2(0.f, 0.f);
    const float contentH = titleSz.y + (hasDesc ? descSz.y + 3.f : 0.f);
    const float rowH = std::max(42.f, std::max(contentH, swH) + 10.f);

    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool pressed = ImGui::InvisibleButton("##trow", {availW, rowH}) && !disabled;
    if (pressed && v) *v = !*v;
    const bool hovered = ImGui::IsItemHovered() && !disabled;
    const bool held = ImGui::IsItemActive() && !disabled;

    ImGuiID animId = ImGui::GetItemID();
    ToggleSpringState &st = rowAnim[animId];
    const float target = (v && *v) ? 1.f : 0.f;
    const float dt = std::clamp(ImGui::GetIO().DeltaTime, 0.001f, 0.033f);
    if (!st.initialized) {
        st.pos = target;
        st.vel = 0.f;
        st.stretch = 0.f;
        st.initialized = true;
    } else {
        StepSpring(st.pos, st.vel, target, 340.f, 24.f, dt);
        st.pos = std::clamp(st.pos, -0.06f, 1.06f);
        st.stretch = ImLerp(st.stretch, held ? 1.f : 0.f, std::clamp(dt * 20.f, 0.f, 1.f));
    }
    const float t = std::clamp(st.pos, 0.f, 1.f);
    const bool isLight = (ImGui::GetStyleColorVec4(ImGuiCol_Text).x < 0.3f);
    auto *dl = ImGui::GetWindowDrawList();

    if (hovered || held) {
        const ImVec4 hi = isLight
            ? ImVec4(0.06f, 0.09f, 0.16f, held ? 0.08f : 0.045f)
            : ImVec4(1.f, 1.f, 1.f, held ? 0.09f : 0.05f);
        dl->AddRectFilled(p, {p.x + availW, p.y + rowH}, ImGui::GetColorU32(hi), 10.f);
    }

    const float textY = p.y + (rowH - contentH) * 0.5f;
    dl->PushClipRect({p.x + padX, p.y}, {p.x + padX + textAvailW, p.y + rowH}, true);
    dl->AddText(titleFont, fSize, {p.x + padX, textY},
                ImGui::GetColorU32(ImGui::GetStyleColorVec4(ImGuiCol_Text)),
                label ? label : "", nullptr, textAvailW);
    if (hasDesc) {
        dl->AddText(descFont, descSize, {p.x + padX, textY + titleSz.y + 3.f},
                    ImGui::GetColorU32(Colors().dim), desc, nullptr, textAvailW);
    }
    dl->PopClipRect();

    const ImVec2 sp{p.x + availW - swW - padX, p.y + (rowH - swH) * 0.5f};
    const ImVec4 trackOff = isLight ? ImVec4(0.06f, 0.10f, 0.22f, 0.16f) : ImVec4(1.f, 1.f, 1.f, 0.18f);
    ImU32 bgCol = ImGui::GetColorU32(Blend(trackOff, Colors().check, t));
    if (disabled) {
        bgCol = ImGui::GetColorU32(ImVec4(trackOff.x, trackOff.y, trackOff.z, 0.30f));
    }
    const float r = swH * 0.5f;
    dl->AddRectFilled(sp, {sp.x + swW, sp.y + swH}, bgCol, r);
    const float pad = std::max(2.f, swH * 0.12f);
    const float knobD = swH - pad * 2.f;
    const float velSquash = std::min(0.18f, std::abs(st.vel) * 0.035f);
    const float knobW = knobD * (1.f + std::max(st.stretch * 0.24f, velSquash));
    const float travel = swW - pad * 2.f - knobW;
    const float knobLeft = sp.x + pad + travel * st.pos;
    const float knobTop = sp.y + pad;
    dl->AddRectFilled({knobLeft, knobTop + 1.5f}, {knobLeft + knobW, knobTop + knobD + 1.5f},
                        IM_COL32(0, 0, 0, 52), knobD * 0.5f);
    dl->AddRectFilled({knobLeft, knobTop}, {knobLeft + knobW, knobTop + knobD},
                        IM_COL32(255, 255, 255, disabled ? 150 : 255), knobD * 0.5f);

    if (disabled) ImGui::EndDisabled();
    ImGui::PopID();
    return pressed;
}

bool ToggleChip(const char *label, bool *v, bool locked) {
    static std::unordered_map<ImGuiID, float> chipAnim;
    bool dummy = true;
    bool *ptr = v ? v : &dummy;
    const float h = std::max(28.f, ImGui::GetFrameHeight());
    const float w = std::max(80.f, ImGui::GetContentRegionAvail().x);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool pressed = !locked && ImGui::InvisibleButton(label, {w, h});
    if (pressed) *ptr = !*ptr;
    const bool hovered = ImGui::IsItemHovered();
    const ImGuiID id = ImGui::GetItemID();
    float &t = chipAnim[id];
    const float dt = std::clamp(ImGui::GetIO().DeltaTime, 0.001f, 0.033f);
    t = ImLerp(t, *ptr ? 1.f : 0.f, std::clamp(dt * 18.f, 0.f, 1.f));

    const auto &c = Colors();
    auto *dl = ImGui::GetWindowDrawList();
    const float r = 10.f;
    const ImVec4 fillOff = hovered ? c.frameHover : c.frameBg;
    const ImVec4 fillOn(c.brand.x, c.brand.y, c.brand.z, 0.22f);
    const ImVec4 bdOn(c.brand.x, c.brand.y, c.brand.z, 0.48f);
    dl->AddRectFilled(p, {p.x + w, p.y + h}, ImGui::GetColorU32(Blend(fillOff, fillOn, t)), r);
    dl->AddRect(p, {p.x + w, p.y + h}, ImGui::GetColorU32(Blend(c.border, bdOn, t)), r, 0, 1.f);

    const float swH = std::max(14.f, h * 0.56f);
    const float swW = swH * 1.78f;
    const float padX = 10.f;
    const ImVec2 swMin{p.x + w - swW - padX, p.y + (h - swH) * 0.5f};
    const ImVec2 swMax{swMin.x + swW, swMin.y + swH};
    const float swR = swH * 0.5f;
    const bool isLight = (ImGui::GetStyleColorVec4(ImGuiCol_Text).x < 0.3f);
    const ImVec4 trackOff = isLight ? ImVec4(0.06f, 0.10f, 0.22f, 0.18f) : ImVec4(1.f, 1.f, 1.f, 0.20f);
    dl->AddRectFilled(swMin, swMax, ImGui::GetColorU32(Blend(trackOff, c.brand, t)), swR);
    const float kPad = std::max(1.8f, swH * 0.12f);
    const float kR = swR - kPad;
    const float kX = ImLerp(swMin.x + swR, swMax.x - swR, t);
    dl->AddCircleFilled({kX, swMin.y + swR + 0.8f}, kR, IM_COL32(0, 0, 0, 42), 16);
    dl->AddCircleFilled({kX, swMin.y + swR}, kR, IM_COL32(255, 255, 255, locked ? 150 : 255), 16);

    const float ty = p.y + (h - ImGui::GetTextLineHeight()) * 0.5f;
    const ImVec4 txtCol = *ptr ? c.accentText : ImGui::GetStyleColorVec4(ImGuiCol_Text);
    dl->PushClipRect({p.x + padX, p.y}, {swMin.x - 6.f, p.y + h}, true);
    dl->AddText({p.x + padX, ty}, ImGui::GetColorU32(txtCol), label);
    dl->PopClipRect();
    return pressed;
}

bool AppleSliderFloat(const char *id, const char *label, float *v, float minV, float maxV, const char *fmt) {
    ImGui::PushID(id);
    const float availW = std::max(60.f, ImGui::GetContentRegionAvail().x);
    const float padX = 8.f;
    char valBuf[64];
    std::snprintf(valBuf, sizeof(valBuf), fmt ? fmt : "%.2f", *v);
    const auto &c = Colors();
    const float fSize = ImGui::GetFontSize();
    const float topH = fSize + 4.f;
    const float trackH = 20.f;
    const float totalH = topH + trackH;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton("##asl", {availW, totalH});
    const bool active = ImGui::IsItemActive();
    const bool hovered = ImGui::IsItemHovered();
    (void)clicked;

    const float thumbR = active ? 9.5f : 8.f;
    const float trackMinX = p.x + padX + 8.5f;
    const float trackMaxX = p.x + std::max(padX + 12.f, availW - padX - 8.5f);
    const float trackW = std::max(1.f, trackMaxX - trackMinX);
    bool changed = false;
    if (active) {
        const float frac = std::clamp((ImGui::GetIO().MousePos.x - trackMinX) / trackW, 0.f, 1.f);
        const float nv = minV + frac * (maxV - minV);
        if (std::abs(nv - *v) > 1e-5f) {
            *v = nv;
            changed = true;
        }
    }
    const float frac = (maxV > minV) ? std::clamp((*v - minV) / (maxV - minV), 0.f, 1.f) : 0.f;
    const float cy = p.y + topH + trackH * 0.5f;
    const float trackHalfH = 3.f;
    const bool isLight = (ImGui::GetStyleColorVec4(ImGuiCol_Text).x < 0.3f);
    const ImU32 trackBg = isLight ? IM_COL32(15, 23, 42, 38) : IM_COL32(255, 255, 255, 42);
    const ImU32 fillCol = ImGui::GetColorU32(c.brand);
    const float thumbX = trackMinX + frac * trackW;

    auto *dl = ImGui::GetWindowDrawList();
    // Header line (label left, ZEUS-style rounded value badge pill right)
    ImFont *titleFont = BoldFont();
    ImFont *valFont = ImGui::GetFont();
    const float textY = p.y + 3.f;
    const float valFs = fSize * 0.90f;
    const ImVec2 valSz = valFont->CalcTextSizeA(valFs, availW * 0.4f, 0.f, valBuf);
    const float bPadX = 8.f, bPadY = 2.f;
    const ImVec2 bMax{p.x + availW - padX, textY + fSize + bPadY - 1.f};
    const ImVec2 bMin{bMax.x - valSz.x - bPadX * 2.f, textY - bPadY};
    dl->PushClipRect({p.x + padX, p.y}, {std::max(p.x + padX + 1.f, bMin.x - 8.f), p.y + topH + 2.f}, true);
    dl->AddText(titleFont, fSize, {p.x + padX, textY},
                ImGui::GetColorU32(ImGui::GetStyleColorVec4(ImGuiCol_Text)), label ? label : "");
    dl->PopClipRect();
    const ImU32 bFill = isLight ? IM_COL32(15, 23, 42, 20) : IM_COL32(0, 0, 0, 88);
    const ImU32 bRim = isLight ? IM_COL32(37, 99, 235, 58) : IM_COL32(255, 255, 255, 42);
    dl->AddRectFilled(bMin, bMax, bFill, 6.f);
    dl->AddRect(bMin, bMax, bRim, 6.f, 0, 0.7f);
    dl->AddText(valFont, valFs, {bMin.x + bPadX, bMin.y + (bMax.y - bMin.y - valSz.y) * 0.5f},
                ImGui::GetColorU32(c.accentText), valBuf);

    // Track + thumb
    dl->AddRectFilled({trackMinX, cy - trackHalfH}, {trackMaxX, cy + trackHalfH}, trackBg, trackHalfH);
    if (frac > 0.002f) {
        dl->AddRectFilled({trackMinX, cy - trackHalfH}, {thumbX, cy + trackHalfH}, fillCol, trackHalfH);
    }
    if (hovered || active) {
        dl->AddCircleFilled({thumbX, cy}, thumbR + 4.f,
                            ImGui::GetColorU32(ImVec4(c.brand.x, c.brand.y, c.brand.z, active ? 0.28f : 0.16f)), 24);
    }
    dl->AddCircleFilled({thumbX, cy + 1.5f}, thumbR, IM_COL32(0, 0, 0, 58), 24);
    dl->AddCircleFilled({thumbX, cy}, thumbR, IM_COL32(255, 255, 255, 255), 24);

    ImGui::PopID();
    return changed;
}

bool AppleSliderInt(const char *id, const char *label, int *v, int minV, int maxV, const char *fmt) {
    float fv = static_cast<float>(*v);
    char valBuf[64];
    std::snprintf(valBuf, sizeof(valBuf), fmt ? fmt : "%d", *v);
    const bool isChanged = AppleSliderFloat(id, label, &fv, static_cast<float>(minV), static_cast<float>(maxV), valBuf);
    const int ni = std::clamp(static_cast<int>(std::lround(fv)), minV, maxV);
    if (ni != *v) {
        *v = ni;
        return true;
    }
    return isChanged && false;
}

bool AppleSegmented(const char *id, const char *optA, const char *optB, int *selected) {
    static std::unordered_map<ImGuiID, ToggleSpringState> segAnim;
    if (!selected) return false;
    ImGui::PushID(id);
    const float availW = std::max(100.f, ImGui::GetContentRegionAvail().x);
    const float totalH = std::max(32.f, ImGui::GetFrameHeight() + 2.f);
    const float pad = 3.f;
    const float segW = (availW - pad * 2.f) * 0.5f;
    const float segH = totalH - pad * 2.f;
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const bool isLight = (ImGui::GetStyleColorVec4(ImGuiCol_Text).x < 0.3f);
    const auto &c = Colors();
    auto *dl = ImGui::GetWindowDrawList();

    const ImVec4 trough = isLight ? ImVec4(0.06f, 0.10f, 0.22f, 0.08f) : ImVec4(1.f, 1.f, 1.f, 0.10f);
    dl->AddRectFilled(origin, {origin.x + availW, origin.y + totalH}, ImGui::GetColorU32(trough), 10.f);

    bool changed = false;
    ImGui::SetCursorScreenPos({origin.x + pad, origin.y + pad});
    if (ImGui::InvisibleButton("##segA", {segW, segH}) && *selected != 0) {
        *selected = 0;
        changed = true;
    }
    ImGui::SetCursorScreenPos({origin.x + pad + segW, origin.y + pad});
    if (ImGui::InvisibleButton("##segB", {segW, segH}) && *selected != 1) {
        *selected = 1;
        changed = true;
    }

    ImGuiID animId = ImGui::GetID("##segAnim");
    ToggleSpringState &st = segAnim[animId];
    const float target = (*selected == 1) ? 1.f : 0.f;
    const float dt = std::clamp(ImGui::GetIO().DeltaTime, 0.001f, 0.033f);
    if (!st.initialized) {
        st.pos = target;
        st.vel = 0.f;
        st.initialized = true;
    } else {
        StepSpring(st.pos, st.vel, target, 320.f, 24.f, dt);
    }

    const ImVec2 thMin{origin.x + pad + segW * st.pos, origin.y + pad};
    const ImVec2 thMax{thMin.x + segW, thMin.y + segH};
    const ImVec4 thumbCol = isLight ? ImVec4(1.f, 1.f, 1.f, 0.96f) : ImVec4(1.f, 1.f, 1.f, 0.20f);
    dl->AddRectFilled({thMin.x, thMin.y + 1.5f}, {thMax.x, thMax.y + 1.5f}, IM_COL32(0, 0, 0, isLight ? 28 : 48), 8.f);
    dl->AddRectFilled(thMin, thMax, ImGui::GetColorU32(thumbCol), 8.f);
    dl->AddLine({thMin.x + 6.f, thMin.y + 1.f}, {thMax.x - 6.f, thMin.y + 1.f},
                isLight ? IM_COL32(255, 255, 255, 255) : IM_COL32(255, 255, 255, 95), 1.f);

    auto drawLbl = [&](const char *lbl, bool active, float ox) {
        ImFont *f = active ? BoldFont() : ImGui::GetFont();
        const float fs = ImGui::GetFontSize() * 0.94f;
        const ImVec2 ts = f->CalcTextSizeA(fs, segW - 6.f, 0.f, lbl);
        const ImVec2 tp{origin.x + pad + ox + (segW - ts.x) * 0.5f, origin.y + (totalH - ts.y) * 0.5f};
        dl->AddText(f, fs, tp, ImGui::GetColorU32(active ? ImGui::GetStyleColorVec4(ImGuiCol_Text) : c.dim), lbl);
    };
    drawLbl(optA, *selected == 0, 0.f);
    drawLbl(optB, *selected == 1, segW);

    ImGui::SetCursorScreenPos(origin);
    ImGui::Dummy({availW, totalH});
    ImGui::PopID();
    return changed;
}

static bool DrawApplePickerImpl(const char *id, const char *label, int *selected,
                                const char *const *items, int count) {
    if (!selected || !items || count <= 0) return false;
    *selected = std::clamp(*selected, 0, count - 1);
    ImGui::PushID(id);
    const float availW = std::max(80.f, ImGui::GetContentRegionAvail().x);
    const float rowH = std::max(42.f, ImGui::GetFrameHeight() + 6.f);
    const float padX = 8.f;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton("##pickerRow", {availW, rowH});
    const bool hovered = ImGui::IsItemHovered();
    const bool held = ImGui::IsItemActive();
    const bool isLight = (ImGui::GetStyleColorVec4(ImGuiCol_Text).x < 0.3f);
    const auto &c = Colors();
    auto *dl = ImGui::GetWindowDrawList();

    if (hovered || held) {
        const ImVec4 hi = isLight
            ? ImVec4(0.06f, 0.09f, 0.16f, held ? 0.08f : 0.045f)
            : ImVec4(1.f, 1.f, 1.f, held ? 0.09f : 0.05f);
        dl->AddRectFilled(p, {p.x + availW, p.y + rowH}, ImGui::GetColorU32(hi), 10.f);
    }

    ImFont *titleFont = BoldFont();
    const float fs = ImGui::GetFontSize();
    const float ty = p.y + (rowH - fs) * 0.5f;

    // Right-aligned current value + crisp up/down chevrons
    const float chevW = 12.f;
    const char *cur = items[*selected] ? items[*selected] : "";
    ImFont *valFont = ImGui::GetFont();
    const ImVec2 vs = valFont->CalcTextSizeA(fs, availW * 0.50f, 0.f, cur);
    const float chevX = p.x + availW - padX - chevW * 0.5f;
    const float valX = chevX - chevW * 0.5f - 6.f - vs.x;
    dl->PushClipRect({p.x + padX, p.y}, {std::max(p.x + padX + 1.f, valX - 8.f), p.y + rowH}, true);
    dl->AddText(titleFont, fs, {p.x + padX, ty},
                ImGui::GetColorU32(ImGui::GetStyleColorVec4(ImGuiCol_Text)), label ? label : "");
    dl->PopClipRect();
    dl->AddText(valFont, fs, {valX, ty}, ImGui::GetColorU32(c.dim), cur);
    const ImU32 chevCol = ImGui::GetColorU32(c.dim);
    const float cy = p.y + rowH * 0.5f;
    dl->AddLine({chevX - 3.5f, cy - 2.5f}, {chevX, cy - 6.f}, chevCol, 1.5f);
    dl->AddLine({chevX, cy - 6.f}, {chevX + 3.5f, cy - 2.5f}, chevCol, 1.5f);
    dl->AddLine({chevX - 3.5f, cy + 2.5f}, {chevX, cy + 6.f}, chevCol, 1.5f);
    dl->AddLine({chevX, cy + 6.f}, {chevX + 3.5f, cy + 2.5f}, chevCol, 1.5f);

    if (clicked) ImGui::OpenPopup("##pickerPop");

    bool changed = false;
    const float popW = std::clamp(availW * 0.72f, 170.f, 290.f);
    ImGui::SetNextWindowPos({p.x + availW - popW, p.y + rowH + 4.f}, ImGuiCond_Appearing);
    ImGui::SetNextWindowSize({popW, 0.f}, ImGuiCond_Always);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 14.f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {6.f, 6.f});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.f);
    const bool useGlassPop = gGlassMode && !gReduceTransparency;
    ImGui::PushStyleColor(ImGuiCol_PopupBg, useGlassPop
        ? ImVec4(isLight ? 0.96f : 0.11f, isLight ? 0.97f : 0.13f, isLight ? 1.f : 0.18f, isLight ? 0.92f : 0.88f)
        : ImGui::GetStyleColorVec4(ImGuiCol_PopupBg));
    if (ImGui::BeginPopup("##pickerPop")) {
        if (useGlassPop && ModGlass::IsLiveBackdropActive()) {
            const ImVec2 wp = ImGui::GetWindowPos();
            const ImVec2 ws = ImGui::GetWindowSize();
            ModGlass::GlassStyle gs;
            gs.refractionHeight = 14.f;
            gs.refractionAmount = -24.f;
            gs.chromaticAberration = 0.2f;
            gs.tint = isLight ? ImVec4(0.96f, 0.98f, 1.f, 0.74f) : ImVec4(0.07f, 0.09f, 0.13f, 0.76f);
            gs.lighting.rimGlow = 0.36f;
            gs.lighting.specular = 0.52f;
            gs.lighting.outerShadow = 0.32f;
            ModGlass::AddRegion(ImGui::GetWindowDrawList(), wp, {wp.x + ws.x, wp.y + ws.y},
                                ModGlass::CornerRadii::All(14.f), gs);
        }
        for (int i = 0; i < count; ++i) {
            const bool isSel = (i == *selected);
            const float ih = std::max(34.f, fs + 14.f);
            const ImVec2 ip = ImGui::GetCursorScreenPos();
            const float iw = ImGui::GetContentRegionAvail().x;
            ImGui::PushID(i);
            const bool hit = ImGui::InvisibleButton("##opt", {iw, ih});
            const bool ihov = ImGui::IsItemHovered();
            ImGui::PopID();
            auto *pdl = ImGui::GetWindowDrawList();
            if (ihov) {
                pdl->AddRectFilled(ip, {ip.x + iw, ip.y + ih},
                                   ImGui::GetColorU32(isLight ? ImVec4(0.06f, 0.10f, 0.22f, 0.08f)
                                                              : ImVec4(1.f, 1.f, 1.f, 0.11f)), 9.f);
            }
            if (isSel) {
                const ImU32 ck = ImGui::GetColorU32(c.brand);
                const float cx = ip.x + 12.f, ccy = ip.y + ih * 0.5f;
                pdl->AddLine({cx - 4.5f, ccy + 0.5f}, {cx - 1.f, ccy + 4.f}, ck, 2.f);
                pdl->AddLine({cx - 1.f, ccy + 4.f}, {cx + 5.f, ccy - 4.f}, ck, 2.f);
            }
            ImFont *of = isSel ? BoldFont() : ImGui::GetFont();
            pdl->AddText(of, fs, {ip.x + 26.f, ip.y + (ih - fs) * 0.5f},
                         ImGui::GetColorU32(isSel ? c.accentText : ImGui::GetStyleColorVec4(ImGuiCol_Text)),
                         items[i] ? items[i] : "");
            if (hit) {
                if (*selected != i) {
                    *selected = i;
                    changed = true;
                }
                ImGui::CloseCurrentPopup();
            }
        }
        ImGui::EndPopup();
    }
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(3);
    ImGui::PopID();
    return changed;
}

bool ApplePicker(const char *id, const char *label, int *selected, const char *const *items, int count) {
    return DrawApplePickerImpl(id, label, selected, items, count);
}

bool ApplePickerVec(const char *id, const char *label, int *selected, const std::vector<std::string> &items) {
    if (items.empty()) return false;
    std::vector<const char *> ptrs;
    ptrs.reserve(items.size());
    for (const auto &s : items) ptrs.push_back(s.c_str());
    return DrawApplePickerImpl(id, label, selected, ptrs.data(), static_cast<int>(ptrs.size()));
}

bool AppleCircleIconButton(const char *id, int iconKind, float size) {
    ImGui::PushID(id);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton("##cbtn", {size, size});
    const bool hovered = ImGui::IsItemHovered();
    const bool held = ImGui::IsItemActive();
    const bool isLight = (ImGui::GetStyleColorVec4(ImGuiCol_Text).x < 0.3f);
    auto *dl = ImGui::GetWindowDrawList();

    const float r = size * 0.5f;
    const ImVec2 c{p.x + r, p.y + r};
    const float drawR = held ? (r - 1.2f) : r;
    const ImVec4 bg = isLight
        ? ImVec4(0.06f, 0.10f, 0.22f, held ? 0.16f : (hovered ? 0.11f : 0.075f))
        : ImVec4(1.f, 1.f, 1.f, held ? 0.22f : (hovered ? 0.16f : 0.10f));
    const ImU32 fg = ImGui::GetColorU32(ImGui::GetStyleColorVec4(ImGuiCol_Text));
    dl->AddCircleFilled(c, drawR, ImGui::GetColorU32(bg), 24);
    dl->AddCircle(c, drawR, isLight ? IM_COL32(15, 23, 42, 24) : IM_COL32(255, 255, 255, 34), 24, 0.8f);

    const float k = drawR * 0.40f;
    if (iconKind == 0) {
        // Close X
        dl->AddLine({c.x - k, c.y - k}, {c.x + k, c.y + k}, fg, 1.8f);
        dl->AddLine({c.x + k, c.y - k}, {c.x - k, c.y + k}, fg, 1.8f);
    } else if (iconKind == 1) {
        // Resize diagonal expand arrows
        dl->AddLine({c.x - k, c.y + k}, {c.x + k, c.y - k}, fg, 1.6f);
        dl->AddLine({c.x + k - 4.f, c.y - k}, {c.x + k, c.y - k}, fg, 1.6f);
        dl->AddLine({c.x + k, c.y - k}, {c.x + k, c.y - k + 4.f}, fg, 1.6f);
        dl->AddLine({c.x - k, c.y + k}, {c.x - k + 4.f, c.y + k}, fg, 1.6f);
        dl->AddLine({c.x - k, c.y + k}, {c.x - k, c.y + k - 4.f}, fg, 1.6f);
    } else if (iconKind == 2) {
        // Fullscreen / restore box
        dl->AddRect({c.x - k * 0.85f, c.y - k * 0.85f}, {c.x + k * 0.85f, c.y + k * 0.85f}, fg, 2.f, 0, 1.6f);
    } else {
        // Fixed (rounded dot/lock square)
        dl->AddRectFilled({c.x - k * 0.55f, c.y - k * 0.55f}, {c.x + k * 0.55f, c.y + k * 0.55f}, fg, 2.f);
    }
    ImGui::PopID();
    return clicked;
}

bool PZSectionHeader(const char *id, const char *title, bool *open) {
    ImGui::PushID(id);
    const float availW = std::max(60.f, ImGui::GetContentRegionAvail().x);
    const float h = 30.f;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton("##pzsh", {availW, h});
    if (clicked && open) *open = !*open;
    const bool hovered = ImGui::IsItemHovered();
    const bool isOpen = open ? *open : true;
    const bool isLight = (ImGui::GetStyleColorVec4(ImGuiCol_Text).x < 0.3f);
    const auto &c = Colors();
    auto *dl = ImGui::GetWindowDrawList();

    const ImVec4 fill = isLight
        ? Color(hovered ? 0xDCE8FF : 0xEAF1FF, 0.92f)
        : ImVec4(c.brand.x, c.brand.y, c.brand.z, hovered ? 0.22f : 0.16f);
    const ImVec4 border = isLight
        ? Color(0xC7D7FA, 0.95f)
        : ImVec4(c.brand.x, c.brand.y, c.brand.z, 0.32f);
    dl->AddRectFilled(p, {p.x + availW, p.y + h}, ImGui::GetColorU32(fill), 8.f);
    dl->AddRect(p, {p.x + availW, p.y + h}, ImGui::GetColorU32(border), 8.f, 0, 1.f);

    const float tx = p.x + 12.f, ty = p.y + h * 0.5f;
    const ImU32 triCol = ImGui::GetColorU32(c.brand);
    if (isOpen) {
        dl->AddTriangleFilled({tx - 4.f, ty - 2.5f}, {tx + 4.f, ty - 2.5f}, {tx, ty + 3.f}, triCol);
    } else {
        dl->AddTriangleFilled({tx - 2.5f, ty - 4.f}, {tx + 3.f, ty}, {tx - 2.5f, ty + 4.f}, triCol);
    }

    ImFont *bf = BoldFont();
    const float fs = ImGui::GetFontSize() * 0.94f;
    dl->AddText(bf, fs, {p.x + 26.f, p.y + (h - fs) * 0.5f},
                ImGui::GetColorU32(ImGui::GetStyleColorVec4(ImGuiCol_Text)), title ? title : "");
    ImGui::PopID();
    return clicked;
}

bool PZCheckbox(const char *id, const char *label, bool *v, bool disabled) {
    ImGui::PushID(id);
    if (disabled) ImGui::BeginDisabled();
    const float availW = std::max(60.f, ImGui::GetContentRegionAvail().x);
    const float rowH = 34.f;
    const float boxSz = 20.f;
    const float padX = 4.f;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton("##pzcb", {availW, rowH}) && !disabled;
    if (clicked && v) *v = !*v;
    const bool hovered = ImGui::IsItemHovered() && !disabled;
    const bool checked = v && *v;
    const bool isLight = (ImGui::GetStyleColorVec4(ImGuiCol_Text).x < 0.3f);
    const auto &c = Colors();
    auto *dl = ImGui::GetWindowDrawList();

    if (hovered) {
        const ImVec4 hi = isLight ? ImVec4(0.06f, 0.12f, 0.28f, 0.055f) : ImVec4(1.f, 1.f, 1.f, 0.06f);
        dl->AddRectFilled(p, {p.x + availW, p.y + rowH}, ImGui::GetColorU32(hi), 8.f);
    }

    const ImVec2 bMin{p.x + padX, p.y + (rowH - boxSz) * 0.5f};
    const ImVec2 bMax{bMin.x + boxSz, bMin.y + boxSz};
    if (checked) {
        dl->AddRectFilled(bMin, bMax, ImGui::GetColorU32(c.brand), 6.f);
        const float cx = bMin.x + boxSz * 0.5f, cy = bMin.y + boxSz * 0.5f;
        dl->AddLine({cx - 4.5f, cy + 0.5f}, {cx - 1.3f, cy + 3.8f}, IM_COL32(255, 255, 255, 255), 2.0f);
        dl->AddLine({cx - 1.3f, cy + 3.8f}, {cx + 5.f, cy - 3.8f}, IM_COL32(255, 255, 255, 255), 2.0f);
    } else {
        const ImVec4 bg = isLight
            ? Color(hovered ? 0xE6EEFF : 0xF1F5FF, 0.96f)
            : ImVec4(1.f, 1.f, 1.f, hovered ? 0.14f : 0.08f);
        const ImVec4 bd = isLight ? Color(0xC7D7FA) : ImVec4(1.f, 1.f, 1.f, 0.22f);
        dl->AddRectFilled(bMin, bMax, ImGui::GetColorU32(bg), 6.f);
        dl->AddRect(bMin, bMax, ImGui::GetColorU32(bd), 6.f, 0, 1.f);
    }

    if (label && *label) {
        const float fs = ImGui::GetFontSize() * 0.92f;
        ImFont *rf = ImGui::GetFont();
        const float textX = bMax.x + 9.f;
        const float textY = p.y + (rowH - fs) * 0.5f;
        dl->PushClipRect({textX, p.y}, {p.x + availW - padX, p.y + rowH}, true);
        dl->AddText(rf, fs, {textX, textY},
                    ImGui::GetColorU32(ImGui::GetStyleColorVec4(ImGuiCol_Text)), label);
        dl->PopClipRect();
    }
    if (disabled) ImGui::EndDisabled();
    ImGui::PopID();
    return clicked;
}

bool PZSliderFloat(const char *id, const char *label, float *v, float minV, float maxV, const char *fmt) {
    ImGui::PushID(id);
    const float availW = std::max(140.f, ImGui::GetContentRegionAvail().x);
    const float rowH = 34.f;
    const float padX = 4.f;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool isLight = (ImGui::GetStyleColorVec4(ImGuiCol_Text).x < 0.3f);
    const auto &c = Colors();
    ImFont *f = ImGui::GetFont();
    const float fs = ImGui::GetFontSize() * 0.90f;

    char valBuf[64];
    std::snprintf(valBuf, sizeof(valBuf), fmt ? fmt : "%.2f", *v);
    const float valFs = ImGui::GetFontSize() * 0.86f;
    const ImVec2 valSz = f->CalcTextSizeA(valFs, availW * 0.30f, 0.f, valBuf);
    const float valBadgeW = std::max(46.f, valSz.x + 14.f);
    const float valBadgeH = 22.f;

    const float labelW = (label && *label) ? std::clamp(availW * 0.34f, 70.f, 150.f) : 0.f;
    const float gap = 8.f;
    const float trackMinX = p.x + padX + (labelW > 0.f ? labelW + gap : 0.f);
    const float trackMaxX = p.x + availW - padX - valBadgeW - gap;
    const float trackW = std::max(40.f, trackMaxX - trackMinX);

    const bool clicked = ImGui::InvisibleButton("##pzsl", {availW, rowH});
    const bool active = ImGui::IsItemActive();
    const bool hovered = ImGui::IsItemHovered();
    (void)clicked;

    const float grabR = active ? 8.f : 7.f;
    const float innerMinX = trackMinX + grabR;
    const float innerMaxX = std::max(innerMinX + 1.f, trackMaxX - grabR);
    bool changed = false;
    if (active) {
        const float frac = std::clamp((ImGui::GetIO().MousePos.x - innerMinX) / std::max(1.f, innerMaxX - innerMinX), 0.f, 1.f);
        const float nv = minV + frac * (maxV - minV);
        if (std::abs(nv - *v) > 1e-5f) {
            *v = nv;
            changed = true;
        }
    }
    const float frac = (maxV > minV) ? std::clamp((*v - minV) / (maxV - minV), 0.f, 1.f) : 0.f;
    const float cy = p.y + rowH * 0.5f;
    auto *dl = ImGui::GetWindowDrawList();

    if (hovered || active) {
        const ImVec4 hi = isLight ? ImVec4(0.06f, 0.12f, 0.28f, 0.045f) : ImVec4(1.f, 1.f, 1.f, 0.05f);
        dl->AddRectFilled(p, {p.x + availW, p.y + rowH}, ImGui::GetColorU32(hi), 8.f);
    }

    // Left clipped label
    if (label && *label && labelW > 0.f) {
        dl->PushClipRect({p.x + padX, p.y}, {p.x + padX + labelW, p.y + rowH}, true);
        dl->AddText(f, fs, {p.x + padX, p.y + (rowH - fs) * 0.5f},
                    ImGui::GetColorU32(ImGui::GetStyleColorVec4(ImGuiCol_Text)), label);
        dl->PopClipRect();
    }

    // Middle track (6px rounded trough + active fill + circular thumb)
    const ImVec4 trough = isLight ? Color(0xDCE6FA, 0.95f) : ImVec4(1.f, 1.f, 1.f, 0.14f);
    const float gx = innerMinX + frac * (innerMaxX - innerMinX);
    dl->AddRectFilled({trackMinX, cy - 3.f}, {trackMaxX, cy + 3.f}, ImGui::GetColorU32(trough), 3.f);
    if (frac > 0.002f) {
        dl->AddRectFilled({trackMinX, cy - 3.f}, {gx, cy + 3.f}, ImGui::GetColorU32(c.brand), 3.f);
    }
    if (hovered || active) {
        dl->AddCircleFilled({gx, cy}, grabR + 3.5f,
                            ImGui::GetColorU32(ImVec4(c.brand.x, c.brand.y, c.brand.z, active ? 0.28f : 0.16f)), 20);
    }
    dl->AddCircleFilled({gx, cy + 1.f}, grabR, IM_COL32(0, 0, 0, isLight ? 38 : 64), 20);
    dl->AddCircleFilled({gx, cy}, grabR, isLight ? IM_COL32(255, 255, 255, 255) : IM_COL32(248, 250, 252, 255), 20);
    dl->AddCircle({gx, cy}, grabR, ImGui::GetColorU32(c.brand), 20, 1.4f);

    // Right rounded value badge (never overlaps track/thumb)
    const ImVec2 bMax{p.x + availW - padX, cy + valBadgeH * 0.5f};
    const ImVec2 bMin{bMax.x - valBadgeW, cy - valBadgeH * 0.5f};
    const ImU32 bFill = isLight ? IM_COL32(234, 241, 255, 240) : IM_COL32(0, 0, 0, 88);
    const ImU32 bRim = isLight ? IM_COL32(199, 215, 250, 255) : IM_COL32(255, 255, 255, 36);
    dl->AddRectFilled(bMin, bMax, bFill, 6.f);
    dl->AddRect(bMin, bMax, bRim, 6.f, 0, 0.8f);
    dl->AddText(f, valFs, {bMin.x + (valBadgeW - valSz.x) * 0.5f, bMin.y + (valBadgeH - valSz.y) * 0.5f},
                ImGui::GetColorU32(c.accentText), valBuf);

    (void)trackW;
    ImGui::PopID();
    return changed;
}

bool PZSliderInt(const char *id, const char *label, int *v, int minV, int maxV, const char *fmt) {
    float fv = static_cast<float>(*v);
    char valBuf[64];
    std::snprintf(valBuf, sizeof(valBuf), fmt ? fmt : "%d", *v);
    PZSliderFloat(id, label, &fv, static_cast<float>(minV), static_cast<float>(maxV), valBuf);
    const int ni = std::clamp(static_cast<int>(std::lround(fv)), minV, maxV);
    if (ni != *v) {
        *v = ni;
        return true;
    }
    return false;
}

bool CollapsibleCardHeader(const char *id, const char *title, int activeCount, int totalCount, bool *open) {
    ImGui::PushID(id);
    const float availW = std::max(60.f, ImGui::GetContentRegionAvail().x);
    const float h = 30.f;
    const float padX = 8.f;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton("##cch", {availW, h});
    if (clicked && open) *open = !*open;
    const bool isOpen = open ? *open : true;
    const bool isLight = (ImGui::GetStyleColorVec4(ImGuiCol_Text).x < 0.3f);
    const auto &c = Colors();
    auto *dl = ImGui::GetWindowDrawList();

    const float cy = p.y + h * 0.5f;
    dl->AddCircleFilled({p.x + padX + 3.5f, cy}, 3.5f, ImGui::GetColorU32(c.brand), 12);

    ImFont *bf = BoldFont();
    const float fs = ImGui::GetFontSize() * 0.86f;
    const float rightReserve = (totalCount > 0 ? 64.f : 24.f);
    dl->PushClipRect({p.x + padX + 12.f, p.y}, {p.x + availW - rightReserve, p.y + h}, true);
    dl->AddText(bf, fs, {p.x + padX + 12.f, p.y + (h - fs) * 0.5f},
                ImGui::GetColorU32(ImGui::GetStyleColorVec4(ImGuiCol_Text)), title ? title : "");
    dl->PopClipRect();

    // Right chevron
    const float chX = p.x + availW - padX - 3.5f;
    const ImU32 chCol = ImGui::GetColorU32(c.dim);
    if (isOpen) {
        dl->AddTriangleFilled({chX - 3.5f, cy - 2.f}, {chX + 3.5f, cy - 2.f}, {chX, cy + 2.5f}, chCol);
    } else {
        dl->AddTriangleFilled({chX - 2.f, cy - 3.5f}, {chX + 2.5f, cy}, {chX - 2.f, cy + 3.5f}, chCol);
    }

    // Active count pill (e.g. "0/5")
    if (totalCount > 0) {
        char cb[24];
        std::snprintf(cb, sizeof(cb), "%d/%d", activeCount, totalCount);
        const float cfs = ImGui::GetFontSize() * 0.78f;
        const ImVec2 cs = bf->CalcTextSizeA(cfs, 60.f, 0.f, cb);
        const float bPadX = 6.f;
        const ImVec2 bMax{chX - 10.f, cy + cfs * 0.5f + 3.f};
        const ImVec2 bMin{bMax.x - cs.x - bPadX * 2.f, cy - cfs * 0.5f - 3.f};
        const ImU32 bFill = activeCount > 0
            ? ImGui::GetColorU32(ImVec4(c.brand.x, c.brand.y, c.brand.z, 0.25f))
            : (isLight ? IM_COL32(15, 23, 42, 18) : IM_COL32(0, 0, 0, 76));
        dl->AddRectFilled(bMin, bMax, bFill, 6.f);
        dl->AddText(bf, cfs, {bMin.x + bPadX, bMin.y + (bMax.y - bMin.y - cs.y) * 0.5f},
                    ImGui::GetColorU32(activeCount > 0 ? c.accentText : c.dim), cb);
    }
    ImGui::PopID();
    return clicked;
}

void StatusChip(const char *text, ChipTone tone) {
    ImVec4 dotCol = Colors().dim;
    if (tone == ChipTone::Ok) dotCol = Colors().ok;
    else if (tone == ChipTone::Warn) dotCol = Colors().warn;
    else if (tone == ChipTone::Danger) dotCol = Colors().danger;

    const bool hasTone = (tone != ChipTone::Neutral);
    ImVec4 pillBg = hasTone ? Blend(Colors().frameBg, dotCol, .14f) : Colors().frameBg;
    ImVec4 pillBorder = hasTone ? Blend(Colors().border, dotCol, .45f) : Colors().border;
    ImVec4 textCol = hasTone ? ImGui::GetStyleColorVec4(ImGuiCol_Text) : Colors().dim;

    float h = ImGui::GetTextLineHeight() + 8.f;
    float dotR = std::max(3.f, ImGui::GetFontSize() * .20f);
    float padX = 10.f;
    float w = padX * 2.f + dotR * 2.f + 6.f + ImGui::CalcTextSize(text).x;
    ImVec2 p = ImGui::GetCursorScreenPos();
    auto *draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(p, {p.x + w, p.y + h}, ImGui::GetColorU32(pillBg), h * .5f);
    draw->AddRect(p, {p.x + w, p.y + h}, ImGui::GetColorU32(pillBorder), h * .5f, 0, 1.f);
    draw->AddCircleFilled({p.x + padX + dotR, p.y + h * .5f}, dotR, ImGui::GetColorU32(dotCol), 12);
    float textY = p.y + (h - ImGui::GetTextLineHeight()) * .5f;
    draw->AddText({p.x + padX + dotR * 2.f + 6.f, textY}, ImGui::GetColorU32(textCol), text);
    ImGui::Dummy({w, h});
}

void StatTile(const char *id, const char *value, const char *label) {
    ImGui::PushStyleColor(ImGuiCol_ChildBg, Colors().frameBg);
    ImGui::BeginChild(id, {0, ImGui::GetFontSize() * 4.3f}, ImGuiChildFlags_Border,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleColor();
    ImVec2 p = ImGui::GetWindowPos();
    float w = ImGui::GetWindowWidth();
    ImGui::GetWindowDrawList()->AddRectFilled({p.x + 12.f, p.y + 1.f}, {p.x + std::max(14.f, w - 12.f), p.y + 3.f},
                                              ImGui::GetColorU32(Colors().brand), 1.5f);
    float availW = ImGui::GetContentRegionAvail().x;
    ImGui::SetWindowFontScale(1.36f);
    float valW = ImGui::CalcTextSize(value).x;
    ImGui::SetCursorPosX(std::max(4.f, (availW - valW) * .5f));
    ImGui::TextUnformatted(value);
    ImGui::SetWindowFontScale(1.0f);
    float lblW = ImGui::CalcTextSize(label).x;
    ImGui::SetCursorPosX(std::max(4.f, (availW - lblW) * .5f));
    ImGui::TextColored(Colors().dim, "%s", label);
    ImGui::EndChild();
}

void ProgressBarPill(float fraction, const char *caption) {
    float f = std::clamp(fraction, 0.f, 1.f);
    float w = std::max(40.f, ImGui::GetContentRegionAvail().x);
    float h = std::max(7.f, ImGui::GetFontSize() * .42f);
    ImVec2 p = ImGui::GetCursorScreenPos();
    auto *draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(p, {p.x + w, p.y + h}, ImGui::GetColorU32(Colors().frameBg), h * .5f);
    if (f > 0.f) {
        draw->AddRectFilled(p, {p.x + std::max(h, w * f), p.y + h},
                            ImGui::GetColorU32(Colors().prominentBtn), h * .5f);
    }
    draw->AddRect(p, {p.x + w, p.y + h}, ImGui::GetColorU32(Colors().border), h * .5f, 0, 1.f);
    ImGui::Dummy({w, h});
    if (caption && *caption) {
        ImGui::TextColored(Colors().dim, "%s", caption);
    }
}

bool RectSwitch(const char *id, const char *optA, const char *optB, int *selected) {
    // Apple HIG UISegmentedControl: single rounded trough with elevated contrasting thumb
    bool changed = false;
    ImGui::PushID(id);
    const float segW = std::max(ImGui::GetFontSize() * 6.2f,
                                std::max(ImGui::CalcTextSize(optA).x, ImGui::CalcTextSize(optB).x) + 24.f);
    const float segH = ImGui::GetFrameHeight();
    const float pad = 2.5f;
    const float totalW = segW * 2.f + pad * 2.f;
    const float totalH = segH + pad * 2.f;
    ImVec2 origin = ImGui::GetCursorScreenPos();
    auto *draw = ImGui::GetWindowDrawList();
    const float outerR = 10.f;
    const float innerR = 8.f;
    draw->AddRectFilled(origin, {origin.x + totalW, origin.y + totalH}, ImGui::GetColorU32(Colors().frameBg), outerR);
    draw->AddRect(origin, {origin.x + totalW, origin.y + totalH}, ImGui::GetColorU32(Colors().border), outerR, 0, 1.f);

    auto drawSeg = [&](const char *lbl, int val, float offsetX) {
        const bool active = (*selected == val);
        ImVec2 sMin{origin.x + pad + offsetX, origin.y + pad};
        ImVec2 sMax{sMin.x + segW, sMin.y + segH};
        if (active) {
            draw->AddRectFilled(sMin, sMax, ImGui::GetColorU32(Colors().segmentedThumb), innerR);
            draw->AddRect(sMin, sMax, ImGui::GetColorU32(Colors().border), innerR, 0, 1.f);
        }
        ImGui::SetCursorScreenPos(sMin);
        if (ImGui::InvisibleButton(lbl, {segW, segH})) {
            if (*selected != val) {
                *selected = val;
                changed = true;
            }
        }
        ImVec2 ts = ImGui::CalcTextSize(lbl);
        ImVec2 tp{sMin.x + (segW - ts.x) * .5f, sMin.y + (segH - ts.y) * .5f};
        draw->AddText(tp, ImGui::GetColorU32(active ? ImGui::GetStyleColorVec4(ImGuiCol_Text) : Colors().dim), lbl);
    };
    drawSeg(optA, 0, 0.f);
    drawSeg(optB, 1, segW);
    ImGui::SetCursorScreenPos(origin);
    ImGui::Dummy({totalW, totalH});
    ImGui::PopID();
    return changed;
}

void DrawResizeGrip(ImVec2 winPos, ImVec2 winSize) {
    auto *draw = ImGui::GetForegroundDrawList();
    float pad = 9.f;
    float s = 13.f;
    ImVec2 br{winPos.x + winSize.x - pad, winPos.y + winSize.y - pad};
    ImU32 col = ImGui::GetColorU32(Colors().brand);
    ImU32 colSoft = ImGui::GetColorU32(Blend(Colors().brand, Colors().dim, .45f));
    draw->AddLine({br.x - s, br.y}, {br.x, br.y - s}, colSoft, 1.8f);
    draw->AddLine({br.x - s * .62f, br.y}, {br.x, br.y - s * .62f}, col, 1.8f);
    draw->AddLine({br.x - s * .26f, br.y}, {br.x, br.y - s * .26f}, col, 1.6f);
}

bool UseSplit(float width) { return width >= ImGui::GetFontSize() * 42.f; }

void FitWindow(ImVec2 viewport, ImVec2 &position, ImVec2 &size) {
    const float margin = std::min(12.f, std::min(viewport.x, viewport.y) * .03f);
    const float maxX = std::max(1.f, viewport.x - 2 * margin), maxY = std::max(1.f, viewport.y - 2 * margin);
    size.x = std::clamp(size.x, std::min(480.f, maxX), maxX);
    size.y = std::clamp(size.y, std::min(320.f, maxY), maxY);
    position.x = std::clamp(position.x, margin, std::max(margin, viewport.x - size.x - margin));
    position.y = std::clamp(position.y, margin, std::max(margin, viewport.y - size.y - margin));
}

namespace {
bool gBubbleUser = false;
}

void BeginBubble(const char *id, const char *role, bool user) {
    gBubbleUser = user;
    float width = ImGui::GetContentRegionAvail().x;
    float bubble = width * (user ? .80f : .88f);
    if (user) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + width - bubble);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 14.f);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, user ? Colors().prominentBtn : Colors().frameBg);
    ImGui::PushStyleColor(ImGuiCol_Border, user ? Colors().prominentBtnHover : Blend(Colors().border, Colors().brand, .22f));
    if (user) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.f, 1.f, 1.f, 1.f));
    ImGui::BeginChild(id, {bubble, 0},
                      ImGuiChildFlags_Border | ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysUseWindowPadding,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::SetWindowFontScale(0.90f);
    ImGui::TextColored(user ? ImVec4(.88f, .94f, 1.f, .92f) : Colors().accentText, "%s", role);
    ImGui::SetWindowFontScale(1.0f);
    ImGui::Dummy({0.f, 2.f});
}

void EndBubble() {
    ImGui::EndChild();
    ImGui::PopStyleColor(gBubbleUser ? 3 : 2);
    ImGui::PopStyleVar();
    gBubbleUser = false;
    ImGui::Spacing();
}

void ToolCallPill(const char *label) {
    float avail = ImGui::GetContentRegionAvail().x;
    float dotR = std::max(3.f, ImGui::GetFontSize() * .18f);
    float padX = 11.f;
    float w = std::min(avail, padX * 2.f + dotR * 2.f + 7.f + ImGui::CalcTextSize(label).x);
    float h = ImGui::GetTextLineHeight() + 8.f;
    float x = ImGui::GetCursorPosX() + std::max(0.f, (avail - w) * .5f);
    ImGui::SetCursorPosX(x);
    ImVec2 p = ImGui::GetCursorScreenPos();
    auto *draw = ImGui::GetWindowDrawList();
    ImVec4 bg = Blend(Colors().childBg, Colors().brand, .08f);
    ImVec4 bd = Blend(Colors().border, Colors().brand, .32f);
    draw->AddRectFilled(p, {p.x + w, p.y + h}, ImGui::GetColorU32(bg), h * .5f);
    draw->AddRect(p, {p.x + w, p.y + h}, ImGui::GetColorU32(bd), h * .5f, 0, 1.f);
    draw->AddCircleFilled({p.x + padX + dotR, p.y + h * .5f}, dotR, ImGui::GetColorU32(Colors().brand), 12);
    float textY = p.y + (h - ImGui::GetTextLineHeight()) * .5f;
    draw->AddText({p.x + padX + dotR * 2.f + 7.f, textY}, ImGui::GetColorU32(Colors().dim), label);
    ImGui::Dummy({w, h + 4.f});
}
} // namespace WorkspaceUI
