// jni/ModMenu/ModMenu.cpp
#include "ModMenu.h"
#include "Keyboard.h"
#include "LiquidGlass.h"
#include "MemoryHelper.h"
#include "Overlay.h"
#include "Includes/FloatingIcon.h"
#include "Includes/Logger.h"
#include "json/json.hpp"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"

#include <EGL/egl.h>
#include <GLES3/gl3.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <mutex>
#include <sys/stat.h>
#include <sys/system_properties.h>
#include <thread>
#include <unistd.h>
#include <unordered_map>

namespace ModMenu {
namespace {

using Json = nlohmann::json;

enum class ItemKind {
    Toggle,
    PatchToggle,
    SliderInt,
    SliderFloat,
    Button,
    Combo,
    InputInt,
    InputText,
    Info
};

struct FeatureItem {
    std::string id;
    ItemKind kind = ItemKind::Info;
    std::string label;
    std::string desc;
    std::string format;

    bool boolVal = false, boolDefault = false;
    int intVal = 0, intDefault = 0, intMin = 0, intMax = 100;
    float floatVal = 0.f, floatDefault = 0.f, floatMin = 0.f, floatMax = 10.f;
    std::string strVal, strDefault;
    std::vector<std::string> comboItems;
    bool prominent = false;

    // PatchToggle metadata
    std::string patchLib;
    uintptr_t patchOffset = 0;
    std::string patchHex;

    std::function<void(bool)> onBool;
    std::function<void(int)> onInt;
    std::function<void(float)> onFloat;
    std::function<void()> onClick;
    std::function<void(const std::string &)> onStr;
};

struct CategorySection {
    std::string title;
    std::string subtitle;
    std::vector<FeatureItem> items;
};

struct TabData {
    std::string title;
    WorkspaceUI::Icon icon = WorkspaceUI::Icon::Tools;
    std::vector<CategorySection> sections;
    std::function<void()> customDraw;
};

struct Toast {
    std::string title;
    std::string message;
    bool ok = true;
    std::chrono::steady_clock::time_point created;
    std::chrono::steady_clock::time_point expires;
};

constexpr std::array<float, 8> kScaleFactors = {0.75f, 0.85f, 0.95f, 1.0f, 1.15f, 1.3f, 1.5f, 1.75f};
constexpr const char *kScaleLabels[] = {"0.75x", "0.85x", "0.95x", "1.0x", "1.15x", "1.3x", "1.5x", "1.75x"};
constexpr const char *kThemeLabels[] = {
    "Apple Dark", "Apple Light", "Ocean Blue", "Amethyst Purple", "Classic Dark", "Classic Light", "ImGui Classic", "PZ Blue-White"
};
constexpr const char *kLayoutLabels[] = {
    "Apple Sidebar", "Floating Dock (PZ)"
};

struct EngineState {
    MenuConfig config;
    std::vector<TabData> tabs;
    std::vector<std::function<void(ImDrawList *, ImVec2)>> overlayCallbacks;
    std::vector<std::function<void(uintptr_t)>> readyCallbacks;

    std::mutex toastMutex;
    std::vector<Toast> toasts;

    std::atomic<uintptr_t> targetBase{0};
    std::atomic<bool> gameReady{false};
    std::atomic<bool> booted{false};

    // UI state
    int selectedTheme = 7;
    int selectedScale = 3;
    int selectedLayout = 1;
    int selectedAccent = -1;
    bool twoColumnCards = true;
    bool liquidGlass = true;
    float glassBlur = 24.0f;
    float glassRefraction = 36.0f;
    float glassDispersion = 0.28f;
    float glassOpacity = 0.72f;
    float cornerRadius = 16.f;
    bool applyThemePending = true;
    bool applyScalePending = true;
    bool showToggler = true;
    bool transparentToggler = false;
    bool increaseContrast = false;
    bool reduceTransparency = false;
    bool collapsed = false;
    bool resizableWindow = true;
    bool fullScreen = false;
    bool resetWindow = true;
    bool showActiveOnly = false;
    int activeTab = 0;
    std::string searchQuery;
    ImVec2 windowPos{40.f, 40.f};
    ImVec2 lastSize{0.f, 0.f};
    ImVec2 lastPos{40.f, 40.f};
    ImGuiStyle baseStyle{};
    bool hasBaseStyle = false;

    // Apple spring motion & jelly physics
    float menuOpenAnim = 1.f;
    float menuOpenVel = 0.f;
    ImVec2 menuDeform{0.f, 0.f};
    ImVec2 menuDeformVel{0.f, 0.f};
    ImVec2 pillDeform{0.f, 0.f};
    ImVec2 pillDeformVel{0.f, 0.f};
};

void StepSpring(float &val, float &vel, float target, float stiffness, float damping, float dt) {
    const float force = (target - val) * stiffness - vel * damping;
    vel += force * dt;
    val += vel * dt;
}

EngineState &S() {
    static auto *s = new EngineState;
    return *s;
}

std::string Lower(std::string t) {
    for (char &c : t) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return t;
}

CategorySection &CurrentSection(size_t tabIndex) {
    auto &tab = S().tabs[tabIndex];
    if (tab.sections.empty()) {
        tab.sections.push_back({"GENERAL", "", {}});
    }
    return tab.sections.back();
}

std::string MakeItemId(size_t tabIdx, const std::string &label) {
    return S().tabs[tabIdx].title + "::" + CurrentSection(tabIdx).title + "::" + label;
}

bool ItemMatchesFilter(const FeatureItem &it, const std::string &needle, bool activeOnly) {
    if (activeOnly) {
        bool isActive = (it.kind == ItemKind::Toggle || it.kind == ItemKind::PatchToggle) && it.boolVal;
        if (!isActive) return false;
    }
    if (needle.empty()) return true;
    if (Lower(it.label).find(needle) != std::string::npos) return true;
    if (!it.desc.empty() && Lower(it.desc).find(needle) != std::string::npos) return true;
    return false;
}

int CountActiveFeatures() {
    int n = 0;
    for (const auto &tab : S().tabs) {
        for (const auto &sec : tab.sections) {
            for (const auto &it : sec.items) {
                if ((it.kind == ItemKind::Toggle || it.kind == ItemKind::PatchToggle) && it.boolVal)
                    ++n;
            }
        }
    }
    return n;
}

void ApplyItemChange(FeatureItem &it) {
    if (it.kind == ItemKind::Toggle) {
        if (it.onBool) it.onBool(it.boolVal);
    } else if (it.kind == ItemKind::PatchToggle) {
        std::string msg;
        bool ok = ModMemory::PatchRegistry::Instance().SetHexPatch(
            it.id, it.patchLib, it.patchOffset, it.patchHex, it.boolVal, msg);
        if (!ok) it.boolVal = !it.boolVal; // revert switch if patch failed
        Notify(it.label, msg, ok, 3.0f);
    } else if (it.kind == ItemKind::SliderInt || it.kind == ItemKind::Combo || it.kind == ItemKind::InputInt) {
        if (it.onInt) it.onInt(it.intVal);
    } else if (it.kind == ItemKind::SliderFloat) {
        if (it.onFloat) it.onFloat(it.floatVal);
    } else if (it.kind == ItemKind::InputText) {
        if (it.onStr) it.onStr(it.strVal);
    }
}

void SyncGlassConfig() {
    auto &gc = ModGlass::Config();
    gc.enabled = S().liquidGlass && !S().reduceTransparency;
    gc.blurRadius = std::clamp(S().glassBlur, 0.0f, 48.0f);
    gc.refractionAmount = std::clamp(S().glassRefraction, 0.0f, 120.0f);
    gc.chromaticAberration = std::clamp(S().glassDispersion, 0.0f, 1.0f);
}

ModGlass::GlassStyle BuildGlassStyle(bool isDockOrPill = false, ImVec2 regionCenter = {-1.f, -1.f}) {
    const bool isLight = WorkspaceUI::IsLightTheme(S().selectedTheme);
    const float frost = std::clamp(S().glassOpacity, 0.0f, 1.0f);
    ModGlass::GlassStyle st;
    st.refractionHeight = isDockOrPill ? 18.0f : 24.0f;
    st.refractionAmount = -std::clamp(S().glassRefraction, 0.0f, 120.0f);
    st.depthEffect = 0.30f;
    st.chromaticAberration = std::clamp(S().glassDispersion, 0.0f, 1.0f);
    if (isLight) {
        st.tint = ImVec4(0.97f, 0.985f, 1.0f, 0.84f * frost);
        st.whitePoint = 0.24f * frost;
        st.contrast = 0.04f;
        st.chromaMultiplier = 1.15f;
        st.lighting.innerShadow = 0.08f;
        st.lighting.rimGlow = 0.38f;
        st.lighting.specular = 0.45f;
        st.lighting.outerShadow = 0.20f;
    } else {
        st.tint = isDockOrPill
            ? ImVec4(0.06f, 0.075f, 0.115f, 0.86f * frost)
            : ImVec4(0.055f, 0.070f, 0.105f, 0.84f * frost);
        st.whitePoint = -0.08f * frost;
        st.contrast = 0.12f;
        st.chromaMultiplier = 1.28f;
        st.lighting.innerShadow = 0.12f;
        st.lighting.rimGlow = 0.28f;
        st.lighting.specular = 0.44f;
        st.lighting.outerShadow = 0.30f;
    }
    if (regionCenter.x >= 0.f && regionCenter.y >= 0.f && ImGui::GetCurrentContext()) {
        const ImVec2 mp = ImGui::GetIO().MousePos;
        if (mp.x > -1e4f && mp.y > -1e4f) {
            float dx = mp.x - regionCenter.x;
            float dy = mp.y - regionCenter.y;
            float len = std::hypot(dx, dy);
            if (len > 8.f) {
                dx /= len;
                dy /= len;
                float lx = ImLerp(st.lighting.lightDirection.x, dx, 0.22f);
                float ly = ImLerp(st.lighting.lightDirection.y, dy, 0.22f);
                float llen = std::max(1e-4f, std::hypot(lx, ly));
                st.lighting.lightDirection = {lx / llen, ly / llen};
            }
        }
    }
    st.lighting.shadowExtent = isDockOrPill ? 5.0f : 7.0f;
    st.lighting.specularPower = 28.0f;
    return st;
}

void DrawToasts(ImVec2 screen) {
    std::vector<Toast> active;
    const auto now = std::chrono::steady_clock::now();
    {
        std::lock_guard<std::mutex> lock(S().toastMutex);
        auto &v = S().toasts;
        v.erase(std::remove_if(v.begin(), v.end(), [&](const Toast &t) { return now >= t.expires; }), v.end());
        active = v;
    }
    if (active.empty()) return;

    const auto &c = WorkspaceUI::Colors();
    const float margin = 18.f;
    const float width = std::min(screen.x * 0.42f, 380.f);
    float yBottom = screen.y - margin;

    for (auto it = active.rbegin(); it != active.rend(); ++it) {
        const float textW = std::max(80.f, width - 34.f);
        const ImVec2 tSz = ImGui::CalcTextSize(it->title.c_str(), nullptr, false, textW);
        const ImVec2 mSz = ImGui::CalcTextSize(it->message.c_str(), nullptr, false, textW);
        const float cardH = std::max(56.f, tSz.y + mSz.y + 26.f);
        const float yTop = yBottom - cardH;
        if (yTop < margin) break;

        char winId[48];
        std::snprintf(winId, sizeof(winId), "##ModToast_%zu", static_cast<size_t>(it - active.rbegin()));
        const bool useGlass = S().liquidGlass && !S().reduceTransparency;
        const float ageMs = std::chrono::duration<float, std::milli>(now - it->created).count();
        const float remMs = std::chrono::duration<float, std::milli>(it->expires - now).count();
        const float inRaw = std::clamp(ageMs / 220.f, 0.f, 1.f);
        const float inEase = 1.f - std::pow(1.f - inRaw, 3.f);
        const float outEase = std::clamp(remMs / 220.f, 0.f, 1.f);
        const float toastAlpha = std::clamp(inEase * outEase, 0.f, 1.f);
        const float slideY = (1.f - inEase) * 10.f;
        ImGui::SetNextWindowPos({screen.x - width - margin, yTop + slideY}, ImGuiCond_Always);
        ImGui::SetNextWindowSize({width, cardH}, ImGuiCond_Always);
        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, toastAlpha);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {14.f, 10.f});
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 12.f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, useGlass ? 0.f : 1.f);
        ImVec4 toastBg = c.childBg;
        if (useGlass) toastBg.w = 0.f;
        ImGui::PushStyleColor(ImGuiCol_WindowBg, toastBg);
        ImGui::PushStyleColor(ImGuiCol_Border, it->ok ? c.ok : c.danger);
        if (ImGui::Begin(winId, nullptr,
                         ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs |
                         ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoSavedSettings)) {
            ImVec2 wp = ImGui::GetWindowPos();
            ImVec2 ws = ImGui::GetWindowSize();
            if (useGlass) {
                ModGlass::AddRegion(ImGui::GetWindowDrawList(), wp, {wp.x + ws.x, wp.y + ws.y},
                                    ModGlass::CornerRadii::All(12.f),
                                    BuildGlassStyle(true, {wp.x + ws.x * 0.5f, wp.y + ws.y * 0.5f}),
                                    ModGlass::GlassShape::RoundedRect, toastAlpha, toastAlpha);
            }
            ImGui::GetWindowDrawList()->AddRectFilled(
                {wp.x, wp.y + 4.f}, {wp.x + 4.f, wp.y + ws.y - 4.f},
                ImGui::GetColorU32(it->ok ? c.ok : c.danger), 2.f);
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 6.f);
            ImGui::TextColored(it->ok ? c.ok : c.danger, "%s", it->title.c_str());
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 6.f);
            ImGui::PushTextWrapPos(width - 18.f);
            ImGui::TextUnformatted(it->message.c_str());
            ImGui::PopTextWrapPos();
        }
        ImGui::End();
        ImGui::PopStyleColor(2);
        ImGui::PopStyleVar(4);
        yBottom = yTop - 8.f;
    }
}

GLuint GetFloatingIconTexture() {
    static GLuint sTex = 0;
    static EGLContext sCtx = EGL_NO_CONTEXT;
    EGLContext cur = eglGetCurrentContext();
    if (cur == EGL_NO_CONTEXT) return 0;
    if (sTex != 0 && sCtx == cur && glIsTexture(sTex)) return sTex;

    sTex = 0;
    sCtx = cur;
    glGenTextures(1, &sTex);
    if (sTex == 0) return 0;
    glBindTexture(GL_TEXTURE_2D, sTex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, kFloatingIconWidth, kFloatingIconHeight, 0,
                 GL_RGBA, GL_UNSIGNED_BYTE, kFloatingIconRgba);
    glBindTexture(GL_TEXTURE_2D, 0);
    return sTex;
}

void DrawFloatingPill(ImVec2 screen) {
    if (!S().showToggler) return;
    static ImVec2 pillPos{16.f, 44.f};
    static bool posInit = false;
    if (!posInit) {
        pillPos = {16.f, std::max(28.f, screen.y * 0.08f)};
        posInit = true;
    }

    const bool open = ModOverlay::Flags().menuOpen.load(std::memory_order_acquire);
    const int activeCount = CountActiveFeatures();
    const float factor = kScaleFactors[std::clamp(S().selectedScale, 0, static_cast<int>(kScaleFactors.size()) - 1)];
    const float iconDim = std::clamp(54.f * factor, 44.f, 76.f);
    const ImVec2 pillSz{iconDim, iconDim};

    pillPos.x = std::clamp(pillPos.x, 4.f, std::max(4.f, screen.x - pillSz.x - 4.f));
    pillPos.y = std::clamp(pillPos.y, 4.f, std::max(4.f, screen.y - pillSz.y - 4.f));

    ImGui::SetNextWindowPos(pillPos, ImGuiCond_Always);
    ImGui::SetNextWindowSize(pillSz, ImGuiCond_Always);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0.f, 0.f});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, iconDim * 0.5f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.f, 0.f, 0.f, 0.f));

    if (ImGui::Begin("##ModMenuPill", nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoScrollbar |
                     ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoFocusOnAppearing)) {
        ImGui::InvisibleButton("##ModPillBtn", pillSz);
        static bool dragging = false;
        static ImVec2 dragStart{};
        static ImVec2 pillVel{0.f, 0.f};
        static bool snapActive = false;
        static float snapTargetX = 14.f;
        static float snapVelX = 0.f;
        const float dt = std::clamp(ImGui::GetIO().DeltaTime, 0.001f, 0.033f);
        if (ImGui::IsItemActivated()) {
            dragging = false;
            snapActive = false;
            pillVel = {0.f, 0.f};
            dragStart = ImGui::GetIO().MousePos;
        }
        if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 0.f)) {
            ImVec2 cur = ImGui::GetIO().MousePos;
            if (std::hypot(cur.x - dragStart.x, cur.y - dragStart.y) > 8.f) dragging = true;
            if (dragging) {
                const ImVec2 d = ImGui::GetIO().MouseDelta;
                pillPos.x += d.x;
                pillPos.y += d.y;
                pillVel.x = ImLerp(pillVel.x, d.x / dt, 0.45f);
                pillVel.y = ImLerp(pillVel.y, d.y / dt, 0.45f);
            }
        }
        if (ImGui::IsItemDeactivated()) {
            if (!dragging) {
                bool next = !open;
                ModOverlay::Flags().menuOpen.store(next, std::memory_order_release);
            } else {
                const float projX = pillPos.x + iconDim * 0.5f + pillVel.x * 0.14f;
                const float edgeMargin = 14.f;
                snapTargetX = (projX < screen.x * 0.5f) ? edgeMargin : std::max(edgeMargin, screen.x - iconDim - edgeMargin);
                snapVelX = pillVel.x;
                snapActive = true;
            }
        }
        if (!dragging && snapActive) {
            StepSpring(pillPos.x, snapVelX, snapTargetX, 240.f, 22.f, dt);
            pillPos.y += pillVel.y * dt;
            pillVel.y *= std::pow(0.06f, dt);
            if (std::abs(pillPos.x - snapTargetX) < 0.8f && std::abs(snapVelX) < 8.f && std::abs(pillVel.y) < 12.f) {
                pillPos.x = snapTargetX;
                snapVelX = 0.f;
                pillVel.y = 0.f;
                snapActive = false;
            }
        }
        {
            const ImVec2 dTarget = dragging
                ? ImVec2(std::clamp(-ImGui::GetIO().MouseDelta.x * 0.006f, -0.20f, 0.20f),
                         std::clamp(-ImGui::GetIO().MouseDelta.y * 0.006f, -0.20f, 0.20f))
                : ImVec2(0.f, 0.f);
            StepSpring(S().pillDeform.x, S().pillDeformVel.x, dTarget.x, 200.f, 14.f, dt);
            StepSpring(S().pillDeform.y, S().pillDeformVel.y, dTarget.y, 200.f, 14.f, dt);
        }
        if (!S().transparentToggler) {
            auto *dl = ImGui::GetWindowDrawList();
            const ImVec2 wp = ImGui::GetWindowPos();
            const ImVec2 wpMax{wp.x + iconDim, wp.y + iconDim};
            const float radius = iconDim * 0.5f;
            const GLuint tex = GetFloatingIconTexture();
            if (S().liquidGlass && !S().reduceTransparency) {
                ModGlass::AddRegion(dl, wp, wpMax, ModGlass::CornerRadii::All(radius),
                                    BuildGlassStyle(true, {wp.x + radius, wp.y + radius}),
                                    ModGlass::GlassShape::Circle, 1.f, 1.f, ImVec2{0.f, 0.f});
            }
            if (tex != 0) {
                const float inset = (S().liquidGlass && !S().reduceTransparency) ? 4.f : 1.5f;
                dl->AddImageRounded(reinterpret_cast<ImTextureID>(static_cast<intptr_t>(tex)),
                                    {wp.x + inset, wp.y + inset}, {wpMax.x - inset, wpMax.y - inset},
                                    {0.f, 0.f}, {1.f, 1.f}, IM_COL32_WHITE, radius - inset);
            } else {
                dl->AddCircleFilled({wp.x + radius, wp.y + radius}, radius - 1.5f,
                                    ImGui::GetColorU32(WorkspaceUI::Colors().childBg));
            }
            const ImVec4 ringCol = open ? WorkspaceUI::Colors().brand
                : (activeCount > 0 ? WorkspaceUI::Colors().ok : WorkspaceUI::Colors().border);
            dl->AddCircle({wp.x + radius, wp.y + radius}, radius - 1.5f,
                          ImGui::GetColorU32(ringCol), 32, open ? 2.4f : 1.6f);

            if (activeCount > 0) {
                char badge[12];
                std::snprintf(badge, sizeof(badge), "%d", activeCount);
                const ImVec2 bTxt = ImGui::CalcTextSize(badge);
                const float br = std::max(8.5f, std::max(bTxt.x, bTxt.y) * 0.5f + 3.f);
                const ImVec2 bc{wpMax.x - br, wp.y + br};
                dl->AddCircleFilled(bc, br, ImGui::GetColorU32(WorkspaceUI::Colors().ok), 20);
                dl->AddText({bc.x - bTxt.x * 0.5f, bc.y - bTxt.y * 0.5f}, IM_COL32(10, 18, 12, 255), badge);
            }
        }
    }
    ImGui::End();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(3);
}

void DrawFeatureControl(FeatureItem &it, size_t idx) {
    ImGui::PushID(static_cast<int>(idx));
    switch (it.kind) {
    case ItemKind::Toggle:
    case ItemKind::PatchToggle: {
        if (WorkspaceUI::ToggleRow("sw", it.label.c_str(), it.desc.empty() ? nullptr : it.desc.c_str(), &it.boolVal)) {
            ApplyItemChange(it);
        }
        break;
    }
    case ItemKind::SliderInt: {
        const char *fmt = it.format.empty() ? "%d" : it.format.c_str();
        if (WorkspaceUI::AppleSliderInt("si", it.label.c_str(), &it.intVal, it.intMin, it.intMax, fmt)) {
            ApplyItemChange(it);
        }
        break;
    }
    case ItemKind::SliderFloat: {
        const char *fmt = it.format.empty() ? "%.2f" : it.format.c_str();
        if (WorkspaceUI::AppleSliderFloat("sf", it.label.c_str(), &it.floatVal, it.floatMin, it.floatMax, fmt)) {
            ApplyItemChange(it);
        }
        break;
    }
    case ItemKind::Button: {
        const float padX = 8.f;
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + padX);
        const float innerW = std::max(60.f, ImGui::GetContentRegionAvail().x - padX);
        if (it.prominent) WorkspaceUI::PushProminentButton();
        if (ImGui::Button(it.label.c_str(), {innerW, 0.f})) {
            if (it.onClick) it.onClick();
        }
        if (it.prominent) WorkspaceUI::PopProminentButton();
        if (!it.desc.empty()) {
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + padX);
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + innerW);
            ImGui::PushStyleColor(ImGuiCol_Text, WorkspaceUI::Colors().dim);
            ImGui::TextWrapped("%s", it.desc.c_str());
            ImGui::PopStyleColor();
            ImGui::PopTextWrapPos();
        }
        break;
    }
    case ItemKind::Combo: {
        if (WorkspaceUI::ApplePickerVec("cb", it.label.c_str(), &it.intVal, it.comboItems)) {
            ApplyItemChange(it);
        }
        break;
    }
    case ItemKind::InputInt: {
        const float padX = 8.f;
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + padX);
        const float innerW = std::max(80.f, ImGui::GetContentRegionAvail().x - padX);
        ImGui::TextUnformatted(it.label.c_str());
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + padX);
        const float btnW = ImGui::CalcTextSize("Apply").x + ImGui::GetStyle().FramePadding.x * 2.5f;
        ImGui::SetNextItemWidth(std::max(60.f, innerW - btnW - ImGui::GetStyle().ItemSpacing.x));
        ModKeyboard::InputInt("##ii", &it.intVal, -2147483647, 2147483647);
        ImGui::SameLine();
        WorkspaceUI::PushProminentButton();
        if (ImGui::Button("Apply##iib", {btnW, 0.f})) {
            ApplyItemChange(it);
        }
        WorkspaceUI::PopProminentButton();
        break;
    }
    case ItemKind::InputText: {
        const float padX = 8.f;
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + padX);
        const float innerW = std::max(80.f, ImGui::GetContentRegionAvail().x - padX);
        ImGui::TextUnformatted(it.label.c_str());
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + padX);
        const float btnW = ImGui::CalcTextSize("Apply").x + ImGui::GetStyle().FramePadding.x * 2.5f;
        ImGui::SetNextItemWidth(std::max(60.f, innerW - btnW - ImGui::GetStyle().ItemSpacing.x));
        ModKeyboard::InputString("##it", "Enter text...", it.strVal);
        ImGui::SameLine();
        WorkspaceUI::PushProminentButton();
        if (ImGui::Button("Apply##itb", {btnW, 0.f})) {
            ApplyItemChange(it);
        }
        WorkspaceUI::PopProminentButton();
        break;
    }
    case ItemKind::Info: {
        const float padX = 8.f;
        const float innerW = std::max(60.f, ImGui::GetContentRegionAvail().x - padX * 2.f);
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + padX);
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + innerW);
        ImGui::PushStyleColor(ImGuiCol_Text, WorkspaceUI::Colors().dim);
        ImGui::TextWrapped("%s", it.label.c_str());
        ImGui::PopStyleColor();
        ImGui::PopTextWrapPos();
        break;
    }
    }
    ImGui::PopID();
}

void DrawFeatureTab(TabData &tab) {
    static std::unordered_map<std::string, bool> sCardOpen;
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.f, 0.f, 0.f, 0.f));
    ImGui::BeginChild("FeatureTabScroll", {0.f, 0.f}, ImGuiChildFlags_None);
    const std::string needle = Lower(S().searchQuery);
    const bool activeOnly = S().showActiveOnly;
    const float availW = ImGui::GetContentRegionAvail().x;
    const bool twoCol = S().twoColumnCards && availW >= 420.f && tab.sections.size() > 1;

    std::vector<size_t> visibleSections;
    for (size_t si = 0; si < tab.sections.size(); ++si) {
        bool any = false;
        for (const auto &it : tab.sections[si].items) {
            if (ItemMatchesFilter(it, needle, activeOnly)) { any = true; break; }
        }
        if (any) visibleSections.push_back(si);
    }

    if (visibleSections.empty()) {
        WorkspaceUI::BeginCard("EmptyFilterCard", {0.f, 0.f}, 0, ImGuiChildFlags_AutoResizeY);
        ImGui::TextDisabled(activeOnly ? "No active toggles in this tab." : "No features matching your search.");
        WorkspaceUI::EndCard();
        ImGui::EndChild();
        ImGui::PopStyleColor();
        return;
    }

    auto drawSectionCard = [&](size_t si) {
        auto &sec = tab.sections[si];
        int activeInSec = 0, totalToggles = 0;
        for (const auto &it : sec.items) {
            if (it.kind == ItemKind::Toggle || it.kind == ItemKind::PatchToggle) {
                ++totalToggles;
                if (it.boolVal) ++activeInSec;
            }
        }
        const std::string key = tab.title + "::" + sec.title;
        auto [itOpen, inserted] = sCardOpen.emplace(key, true);
        (void)inserted;
        char cardId[64], hdrId[64];
        std::snprintf(cardId, sizeof(cardId), "SecCard_%zu", si);
        std::snprintf(hdrId, sizeof(hdrId), "SecHdr_%zu", si);
        WorkspaceUI::BeginCard(cardId, {0.f, 0.f}, 0, ImGuiChildFlags_AutoResizeY);
        WorkspaceUI::CollapsibleCardHeader(hdrId, sec.title.c_str(), activeInSec, totalToggles, &itOpen->second);
        if (itOpen->second) {
            WorkspaceUI::RowDivider();
            bool first = true;
            for (size_t ii = 0; ii < sec.items.size(); ++ii) {
                auto &it = sec.items[ii];
                if (!ItemMatchesFilter(it, needle, activeOnly)) continue;
                if (!first) WorkspaceUI::RowDivider();
                first = false;
                DrawFeatureControl(it, ii);
            }
        }
        WorkspaceUI::EndCard();
    };

    if (twoCol && ImGui::BeginTable("TabGrid", 2, ImGuiTableFlags_None)) {
        ImGui::TableSetupColumn("L", ImGuiTableColumnFlags_WidthStretch, 0.5f);
        ImGui::TableSetupColumn("R", ImGuiTableColumnFlags_WidthStretch, 0.5f);
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        for (size_t i = 0; i < visibleSections.size(); i += 2) {
            drawSectionCard(visibleSections[i]);
            ImGui::Spacing();
        }
        ImGui::TableNextColumn();
        for (size_t i = 1; i < visibleSections.size(); i += 2) {
            drawSectionCard(visibleSections[i]);
            ImGui::Spacing();
        }
        ImGui::EndTable();
    } else {
        for (size_t si : visibleSections) {
            drawSectionCard(si);
            ImGui::Spacing();
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();
}

void DrawPZFeatureTab(TabData &tab) {
    static std::unordered_map<std::string, bool> sPzOpen;
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {8.f, 5.f});
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.f, 0.f, 0.f, 0.f));
    ImGui::BeginChild("PZFeatureScroll", {0.f, 0.f}, ImGuiChildFlags_None);
    const float availW = ImGui::GetContentRegionAvail().x;
    const bool useTwoCol = (availW >= 340.f);

    for (size_t si = 0; si < tab.sections.size(); ++si) {
        auto &sec = tab.sections[si];
        if (sec.items.empty()) continue;
        const std::string key = tab.title + "::" + sec.title;
        auto [itOpen, inserted] = sPzOpen.emplace(key, true);
        (void)inserted;
        char hdrId[64];
        std::snprintf(hdrId, sizeof(hdrId), "PZHdr_%zu", si);
        WorkspaceUI::PZSectionHeader(hdrId, sec.title.c_str(), &itOpen->second);
        if (!itOpen->second) continue;

        size_t ii = 0;
        while (ii < sec.items.size()) {
            const auto kind = sec.items[ii].kind;
            if (kind == ItemKind::Toggle || kind == ItemKind::PatchToggle) {
                size_t runEnd = ii;
                while (runEnd < sec.items.size() &&
                       (sec.items[runEnd].kind == ItemKind::Toggle || sec.items[runEnd].kind == ItemKind::PatchToggle)) {
                    ++runEnd;
                }
                const size_t runCount = runEnd - ii;
                if (useTwoCol && runCount > 1) {
                    char tblId[64];
                    std::snprintf(tblId, sizeof(tblId), "PZChkTbl_%zu_%zu", si, ii);
                    if (ImGui::BeginTable(tblId, 2, ImGuiTableFlags_SizingStretchSame)) {
                        for (size_t k = ii; k < runEnd; ++k) {
                            ImGui::TableNextColumn();
                            auto &it = sec.items[k];
                            char cid[64];
                            std::snprintf(cid, sizeof(cid), "pzc_%zu_%zu", si, k);
                            if (WorkspaceUI::PZCheckbox(cid, it.label.c_str(), &it.boolVal)) {
                                ApplyItemChange(it);
                            }
                        }
                        ImGui::EndTable();
                    }
                } else {
                    for (size_t k = ii; k < runEnd; ++k) {
                        auto &it = sec.items[k];
                        char cid[64];
                        std::snprintf(cid, sizeof(cid), "pzc_%zu_%zu", si, k);
                        if (WorkspaceUI::PZCheckbox(cid, it.label.c_str(), &it.boolVal)) {
                            ApplyItemChange(it);
                        }
                    }
                }
                ii = runEnd;
                continue;
            }

            auto &it = sec.items[ii];
            char cid[64];
            std::snprintf(cid, sizeof(cid), "pzi_%zu_%zu", si, ii);
            if (it.kind == ItemKind::SliderInt) {
                const char *fmt = it.format.empty() ? "%d" : it.format.c_str();
                if (WorkspaceUI::PZSliderInt(cid, it.label.c_str(), &it.intVal, it.intMin, it.intMax, fmt)) {
                    ApplyItemChange(it);
                }
            } else if (it.kind == ItemKind::SliderFloat) {
                const char *fmt = it.format.empty() ? "%.2f" : it.format.c_str();
                if (WorkspaceUI::PZSliderFloat(cid, it.label.c_str(), &it.floatVal, it.floatMin, it.floatMax, fmt)) {
                    ApplyItemChange(it);
                }
            } else {
                DrawFeatureControl(it, ii);
            }
            ++ii;
        }
        ImGui::Dummy({0.f, 3.f});
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
}

void DrawSettingsTab() {
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.f, 0.f, 0.f, 0.f));
    ImGui::BeginChild("SettingsScroll", {0.f, 0.f}, ImGuiChildFlags_None);
    const bool twoCol = WorkspaceUI::UseSplit(ImGui::GetContentRegionAvail().x);

    auto drawAppearanceCard = [&]() {
        WorkspaceUI::GroupHeader("LAYOUT & APPEARANCE", "Preset, theme & scale");
        WorkspaceUI::BeginCard("AppearanceCard", {0.f, 0.f}, 0, ImGuiChildFlags_AutoResizeY);
        if (WorkspaceUI::AppleSegmented("LayoutSeg", "Sidebar", "Floating Dock", &S().selectedLayout)) {
            S().selectedLayout = std::clamp(S().selectedLayout, 0, 1);
        }
        WorkspaceUI::RowDivider();
        if (WorkspaceUI::ApplePicker("ThemePick", "Theme", &S().selectedTheme, kThemeLabels, IM_ARRAYSIZE(kThemeLabels))) {
            S().applyThemePending = true;
        }
        WorkspaceUI::RowDivider();
        if (WorkspaceUI::ApplePicker("ScalePick", "Scale", &S().selectedScale, kScaleLabels, IM_ARRAYSIZE(kScaleLabels))) {
            S().applyScalePending = true;
        }
        WorkspaceUI::RowDivider();
        WorkspaceUI::AppleSliderFloat("CornerRad", "Corner Radius", &S().cornerRadius, 6.f, 26.f, "%.0f px");
        ImGui::Spacing();
        if (ImGui::Button("Center / Reset Size", {-1.f, 0.f})) {
            S().fullScreen = false;
            S().collapsed = false;
            S().resetWindow = true;
        }
        WorkspaceUI::EndCard();

        ImGui::Spacing();
        WorkspaceUI::GroupHeader("ACCENT COLOR", WorkspaceUI::AccentName(S().selectedAccent));
        WorkspaceUI::BeginCard("AccentCard", {0.f, 0.f}, 0, ImGuiChildFlags_AutoResizeY);
        {
            const float swSz = std::max(22.f, ImGui::GetFontSize() * 1.15f);
            const float swGap = 7.f;
            const float avail = ImGui::GetContentRegionAvail().x;
            float rowX = 0.f;
            for (int i = 0; i < WorkspaceUI::kAccentCount; ++i) {
                if (i > 0 && rowX + swSz <= avail) {
                    ImGui::SameLine(0.f, swGap);
                } else if (i > 0) {
                    rowX = 0.f;
                }
                ImGui::PushID(i);
                ImVec4 col = WorkspaceUI::AccentColor(i);
                ImVec2 sp = ImGui::GetCursorScreenPos();
                if (ImGui::InvisibleButton("##Swatch", {swSz, swSz})) {
                    S().selectedAccent = i;
                    S().applyThemePending = true;
                }
                auto *dl = ImGui::GetWindowDrawList();
                const ImVec2 cc{sp.x + swSz * 0.5f, sp.y + swSz * 0.5f};
                dl->AddCircleFilled(cc, swSz * 0.46f, ImGui::GetColorU32(col), 24);
                if (S().selectedAccent == i) {
                    const ImU32 ring = WorkspaceUI::IsLightTheme(S().selectedTheme)
                        ? IM_COL32(15, 27, 61, 255) : IM_COL32(255, 255, 255, 255);
                    dl->AddCircle(cc, swSz * 0.46f + 2.f, ring, 24, 2.f);
                } else if (ImGui::IsItemHovered()) {
                    dl->AddCircle(cc, swSz * 0.46f + 1.5f, IM_COL32(255, 255, 255, 190), 24, 1.4f);
                }
                ImGui::PopID();
                rowX += swSz + swGap;
            }
            ImGui::Spacing();
            ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 99.f);
            if (ImGui::Button("Use Theme Default (Auto)", {-1.f, 0.f})) {
                S().selectedAccent = -1;
                S().applyThemePending = true;
            }
            ImGui::PopStyleVar();
        }
        WorkspaceUI::EndCard();

        ImGui::Spacing();
        WorkspaceUI::GroupHeader("LIQUID GLASS", ModGlass::IsLiveBackdropActive() ? "Live EGL" : "Stylized");
        WorkspaceUI::BeginCard("GlassCard", {0.f, 0.f}, 0, ImGuiChildFlags_AutoResizeY);
        if (WorkspaceUI::ToggleRow("swGlass", "Liquid Glass", "Multi-pass blur & specular rim", &S().liquidGlass, S().reduceTransparency)) {
            SyncGlassConfig();
            S().applyThemePending = true;
        }
        if (S().liquidGlass && !S().reduceTransparency) {
            WorkspaceUI::RowDivider();
            if (WorkspaceUI::AppleSliderFloat("GlassBlur", "Glass Blur", &S().glassBlur, 2.f, 36.f, "%.0f px"))
                SyncGlassConfig();
            WorkspaceUI::RowDivider();
            if (WorkspaceUI::AppleSliderFloat("GlassRefr", "Refraction", &S().glassRefraction, 0.f, 100.f, "%.0f"))
                SyncGlassConfig();
            WorkspaceUI::RowDivider();
            if (WorkspaceUI::AppleSliderFloat("GlassDisp", "Dispersion", &S().glassDispersion, 0.f, 1.f, "%.2f"))
                SyncGlassConfig();
            WorkspaceUI::RowDivider();
            WorkspaceUI::AppleSliderFloat("GlassOpacity", "Glass Opacity", &S().glassOpacity, 0.0f, 1.0f, "%.2f");
        }
        WorkspaceUI::EndCard();

        ImGui::Spacing();
        WorkspaceUI::GroupHeader("OVERLAY CONTROLS");
        WorkspaceUI::BeginCard("OverlayCtrlCard", {0.f, 0.f}, 0, ImGuiChildFlags_AutoResizeY);
        WorkspaceUI::ToggleRow("swShowPill", "Floating Icon Toggler", "Edge-snapping pixel-art button", &S().showToggler);
        WorkspaceUI::RowDivider();
        WorkspaceUI::ToggleRow("swTranspPill", "Transparent Toggler", "Hide icon artwork & ring", &S().transparentToggler, !S().showToggler);
        WorkspaceUI::RowDivider();
        bool pass = ModOverlay::Flags().passthrough.load();
        if (WorkspaceUI::ToggleRow("swPass", "Touch Passthrough", "Send outside taps to game", &pass))
            ModOverlay::Flags().passthrough.store(pass, std::memory_order_release);
        WorkspaceUI::RowDivider();
        if (WorkspaceUI::ToggleRow("swContrast", "Increase Contrast", "Stronger borders & text", &S().increaseContrast))
            S().applyThemePending = true;
        WorkspaceUI::RowDivider();
        if (WorkspaceUI::ToggleRow("swReduceT", "Reduce Transparency", "Solid frosted card fallback", &S().reduceTransparency)) {
            SyncGlassConfig();
            S().applyThemePending = true;
        }
        WorkspaceUI::RowDivider();
        int fps = ModOverlay::Flags().maxFps.load();
        if (WorkspaceUI::AppleSliderInt("MaxFps", "Overlay FPS", &fps, 15, 120, "%d"))
            ModOverlay::Flags().maxFps.store(fps, std::memory_order_release);
        WorkspaceUI::EndCard();
    };

    auto drawRuntimeCard = [&]() {
        WorkspaceUI::GroupHeader("CONFIG & BACKEND");
        WorkspaceUI::BeginCard("RuntimeCard", {0.f, 0.f}, 0, ImGuiChildFlags_AutoResizeY);
        WorkspaceUI::PushProminentButton();
        if (ImGui::Button("Save Config", {ImGui::GetContentRegionAvail().x * 0.5f, 0.f})) {
            SaveConfig();
            Notify("Config", "Saved feature states & theme.", true, 2.5f);
        }
        WorkspaceUI::PopProminentButton();
        ImGui::SameLine();
        WorkspaceUI::PushDestructiveButton();
        if (ImGui::Button("Reset All", {-1.f, 0.f})) {
            ResetAllFeatures();
            Notify("Config", "All toggles & patches reset.", true, 2.5f);
        }
        WorkspaceUI::PopDestructiveButton();
        WorkspaceUI::RowDivider();
        static int backendChoice = -1;
        if (backendChoice < 0) backendChoice = ModOverlay::IsSurfaceActive() ? 0 : 1;
        WorkspaceUI::AppleSegmented("BackendSeg", "Surface", "EGL Hook", &backendChoice);
        ImGui::Spacing();
        ImGui::TextColored(WorkspaceUI::Colors().dim, "EGL Hook enables live backdrop refraction for Liquid Glass.");
        ImGui::Spacing();
        if (ImGui::Button("Save Backend (Restart App)", {-1.f, 0.f})) {
            auto dir = ModOverlay::PrivateDirectory();
            if (!dir.empty()) {
                std::ofstream out(dir + "/render-backend", std::ios::trunc);
                out << (backendChoice == 1 ? "egl" : "surface");
                Notify("Backend", out ? "Saved. Reopen app to apply." : "Failed to save backend.", bool(out), 3.5f);
            }
        }
        WorkspaceUI::EndCard();

        ImGui::Spacing();
        WorkspaceUI::GroupHeader("TARGET INFO");
        WorkspaceUI::BeginCard("TargetInfoCard", {0.f, 0.f}, 0, ImGuiChildFlags_AutoResizeY);
        static std::string pkg = ModOverlay::PackageName();
        static std::string dev = []() {
            char rel[PROP_VALUE_MAX]{}, abi[PROP_VALUE_MAX]{};
            __system_property_get("ro.build.version.release", rel);
            __system_property_get("ro.product.cpu.abi", abi);
            return std::string("Android ") + (rel[0] ? rel : "?") + " / " + (abi[0] ? abi : "arm64-v8a");
        }();
        ImGui::TextColored(WorkspaceUI::Colors().dim, "Package: %s", pkg.c_str());
        WorkspaceUI::RowDivider();
        ImGui::TextColored(WorkspaceUI::Colors().dim, "Device: %s", dev.c_str());
        if (!S().config.targetLib.empty()) {
            WorkspaceUI::RowDivider();
            uintptr_t base = S().targetBase.load();
            ImGui::TextColored(WorkspaceUI::Colors().dim, "%s: 0x%llX",
                               S().config.targetLib.c_str(), static_cast<unsigned long long>(base));
        }
        WorkspaceUI::EndCard();
    };

    if (twoCol && ImGui::BeginTable("SettingsGrid", 2, ImGuiTableFlags_None)) {
        ImGui::TableSetupColumn("L", ImGuiTableColumnFlags_WidthStretch, 0.5f);
        ImGui::TableSetupColumn("R", ImGuiTableColumnFlags_WidthStretch, 0.5f);
        ImGui::TableNextRow();
        ImGui::TableNextColumn(); drawAppearanceCard();
        ImGui::TableNextColumn(); drawRuntimeCard();
        ImGui::EndTable();
    } else {
        drawAppearanceCard();
        ImGui::Spacing();
        drawRuntimeCard();
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();
}

} // namespace

// --- TabBuilder implementation ---

TabBuilder &TabBuilder::Category(const std::string &title, const std::string &subtitle) {
    S().tabs[tabIndex_].sections.push_back({title, subtitle, {}});
    return *this;
}

TabBuilder &TabBuilder::Toggle(const std::string &label, const std::string &desc, bool defaultVal,
                               std::function<void(bool)> onChange) {
    FeatureItem it;
    it.id = MakeItemId(tabIndex_, label);
    it.kind = ItemKind::Toggle;
    it.label = label;
    it.desc = desc;
    it.boolVal = it.boolDefault = defaultVal;
    it.onBool = std::move(onChange);
    CurrentSection(tabIndex_).items.push_back(std::move(it));
    return *this;
}

TabBuilder &TabBuilder::PatchToggle(const std::string &label, const std::string &libName, uintptr_t offset,
                                    const std::string &hexBytes, const std::string &desc) {
    FeatureItem it;
    it.id = MakeItemId(tabIndex_, label);
    it.kind = ItemKind::PatchToggle;
    it.label = label;
    it.desc = desc.empty() ? (libName + " + 0x" + [offset]() {
        char b[32]; std::snprintf(b, sizeof(b), "%llX", static_cast<unsigned long long>(offset)); return std::string(b);
    }() + " -> " + hexBytes) : desc;
    it.patchLib = libName;
    it.patchOffset = offset;
    it.patchHex = hexBytes;
    CurrentSection(tabIndex_).items.push_back(std::move(it));
    return *this;
}

TabBuilder &TabBuilder::SliderInt(const std::string &label, int minVal, int maxVal, int defaultVal,
                                  const std::string &format, std::function<void(int)> onChange) {
    FeatureItem it;
    it.id = MakeItemId(tabIndex_, label);
    it.kind = ItemKind::SliderInt;
    it.label = label;
    it.intMin = minVal;
    it.intMax = maxVal;
    it.intVal = it.intDefault = std::clamp(defaultVal, minVal, maxVal);
    it.format = format;
    it.onInt = std::move(onChange);
    CurrentSection(tabIndex_).items.push_back(std::move(it));
    return *this;
}

TabBuilder &TabBuilder::SliderFloat(const std::string &label, float minVal, float maxVal, float defaultVal,
                                    const std::string &format, std::function<void(float)> onChange) {
    FeatureItem it;
    it.id = MakeItemId(tabIndex_, label);
    it.kind = ItemKind::SliderFloat;
    it.label = label;
    it.floatMin = minVal;
    it.floatMax = maxVal;
    it.floatVal = it.floatDefault = std::clamp(defaultVal, minVal, maxVal);
    it.format = format;
    it.onFloat = std::move(onChange);
    CurrentSection(tabIndex_).items.push_back(std::move(it));
    return *this;
}

TabBuilder &TabBuilder::Button(const std::string &label, const std::string &desc, std::function<void()> onClick,
                               bool prominent) {
    FeatureItem it;
    it.id = MakeItemId(tabIndex_, label);
    it.kind = ItemKind::Button;
    it.label = label;
    it.desc = desc;
    it.prominent = prominent;
    it.onClick = std::move(onClick);
    CurrentSection(tabIndex_).items.push_back(std::move(it));
    return *this;
}

TabBuilder &TabBuilder::Combo(const std::string &label, std::vector<std::string> items, int defaultIdx,
                              std::function<void(int)> onChange) {
    FeatureItem it;
    it.id = MakeItemId(tabIndex_, label);
    it.kind = ItemKind::Combo;
    it.label = label;
    it.comboItems = std::move(items);
    it.intVal = it.intDefault = it.comboItems.empty() ? 0
        : std::clamp(defaultIdx, 0, static_cast<int>(it.comboItems.size()) - 1);
    it.onInt = std::move(onChange);
    CurrentSection(tabIndex_).items.push_back(std::move(it));
    return *this;
}

TabBuilder &TabBuilder::InputInt(const std::string &label, int defaultVal, std::function<void(int)> onApply) {
    FeatureItem it;
    it.id = MakeItemId(tabIndex_, label);
    it.kind = ItemKind::InputInt;
    it.label = label;
    it.intVal = it.intDefault = defaultVal;
    it.onInt = std::move(onApply);
    CurrentSection(tabIndex_).items.push_back(std::move(it));
    return *this;
}

TabBuilder &TabBuilder::InputText(const std::string &label, const std::string &defaultVal,
                                  std::function<void(const std::string &)> onApply) {
    FeatureItem it;
    it.id = MakeItemId(tabIndex_, label);
    it.kind = ItemKind::InputText;
    it.label = label;
    it.strVal = it.strDefault = defaultVal;
    it.onStr = std::move(onApply);
    CurrentSection(tabIndex_).items.push_back(std::move(it));
    return *this;
}

TabBuilder &TabBuilder::Info(const std::string &text) {
    FeatureItem it;
    it.id = MakeItemId(tabIndex_, text);
    it.kind = ItemKind::Info;
    it.label = text;
    CurrentSection(tabIndex_).items.push_back(std::move(it));
    return *this;
}

// --- Public ModMenu API ---

void SetConfig(const MenuConfig &cfg) {
    S().config = cfg;
    S().selectedTheme = std::clamp(cfg.defaultTheme, 0, IM_ARRAYSIZE(kThemeLabels) - 1);
    S().selectedScale = std::clamp(cfg.defaultScaleIndex, 0, static_cast<int>(kScaleFactors.size()) - 1);
    S().selectedLayout = std::clamp(cfg.defaultLayout, 0, IM_ARRAYSIZE(kLayoutLabels) - 1);
    S().liquidGlass = cfg.liquidGlass;
    SyncGlassConfig();
    S().menuOpenAnim = cfg.startOpen ? 1.f : 0.f;
    S().menuOpenVel = 0.f;
    ModOverlay::Flags().menuOpen.store(cfg.startOpen, std::memory_order_release);
}

const MenuConfig &GetConfig() { return S().config; }

TabBuilder Tab(const std::string &title, WorkspaceUI::Icon icon) {
    for (size_t i = 0; i < S().tabs.size(); ++i) {
        if (S().tabs[i].title == title) return TabBuilder(i);
    }
    S().tabs.push_back({title, icon, {}, {}});
    return TabBuilder(S().tabs.size() - 1);
}

void CustomTab(const std::string &title, WorkspaceUI::Icon icon, std::function<void()> drawFn) {
    for (size_t i = 0; i < S().tabs.size(); ++i) {
        if (S().tabs[i].title == title) {
            S().tabs[i].icon = icon;
            S().tabs[i].customDraw = std::move(drawFn);
            return;
        }
    }
    S().tabs.push_back({title, icon, {}, std::move(drawFn)});
}

void OnOverlayDraw(std::function<void(ImDrawList *, ImVec2)> callback) {
    if (callback) S().overlayCallbacks.push_back(std::move(callback));
}

void OnGameReady(std::function<void(uintptr_t)> callback) {
    if (callback) S().readyCallbacks.push_back(std::move(callback));
}

void Notify(const std::string &title, const std::string &message, bool ok, float durationSec) {
    std::lock_guard<std::mutex> lock(S().toastMutex);
    if (S().toasts.size() >= 6) S().toasts.erase(S().toasts.begin());
    const auto created = std::chrono::steady_clock::now();
    auto dur = std::chrono::milliseconds(static_cast<int>(std::clamp(durationSec, 1.f, 15.f) * 1000.f));
    S().toasts.push_back({title, message, ok, created, created + dur});
}

void SaveConfig() {
    auto dir = ModOverlay::PrivateDirectory();
    if (dir.empty()) return;
    Json j;
    j["ui"] = {
        {"theme", S().selectedTheme},
        {"scale", S().selectedScale},
        {"layout", S().selectedLayout},
        {"accent", S().selectedAccent},
        {"liquidGlass", S().liquidGlass},
        {"glassBlur", S().glassBlur},
        {"glassRefraction", S().glassRefraction},
        {"glassDispersion", S().glassDispersion},
        {"glassOpacity", S().glassOpacity},
        {"cornerRadius", S().cornerRadius},
        {"resizableWindow", S().resizableWindow},
        {"showToggler", S().showToggler},
        {"transparentToggler", S().transparentToggler},
        {"increaseContrast", S().increaseContrast},
        {"reduceTransparency", S().reduceTransparency},
        {"passthrough", ModOverlay::Flags().passthrough.load()},
        {"maxFps", ModOverlay::Flags().maxFps.load()}
    };
    Json feats = Json::object();
    for (const auto &tab : S().tabs) {
        for (const auto &sec : tab.sections) {
            for (const auto &it : sec.items) {
                if (it.kind == ItemKind::Toggle || it.kind == ItemKind::PatchToggle) feats[it.id] = it.boolVal;
                else if (it.kind == ItemKind::SliderInt || it.kind == ItemKind::Combo || it.kind == ItemKind::InputInt)
                    feats[it.id] = it.intVal;
                else if (it.kind == ItemKind::SliderFloat) feats[it.id] = it.floatVal;
                else if (it.kind == ItemKind::InputText) feats[it.id] = it.strVal;
            }
        }
    }
    j["features"] = feats;
    std::ofstream out(dir + "/modmenu_config.json", std::ios::trunc);
    if (out) out << j.dump(2);
}

void LoadConfig() {
    auto dir = ModOverlay::PrivateDirectory();
    if (dir.empty()) return;
    std::ifstream in(dir + "/modmenu_config.json");
    if (!in) return;
    try {
        Json j;
        in >> j;
        if (j.contains("ui") && j["ui"].is_object()) {
            const auto &u = j["ui"];
            S().selectedTheme = std::clamp(u.value("theme", S().selectedTheme), 0, IM_ARRAYSIZE(kThemeLabels) - 1);
            S().selectedScale = std::clamp(u.value("scale", S().selectedScale), 0, static_cast<int>(kScaleFactors.size()) - 1);
            S().selectedLayout = std::clamp(u.value("layout", S().selectedLayout), 0, IM_ARRAYSIZE(kLayoutLabels) - 1);
            S().selectedAccent = std::clamp(u.value("accent", S().selectedAccent), -1, WorkspaceUI::kAccentCount - 1);
            S().liquidGlass = u.value("liquidGlass", S().liquidGlass);
            S().glassBlur = std::clamp(u.value("glassBlur", S().glassBlur), 2.f, 36.f);
            S().glassRefraction = std::clamp(u.value("glassRefraction", S().glassRefraction), 0.f, 100.f);
            S().glassDispersion = std::clamp(u.value("glassDispersion", S().glassDispersion), 0.f, 1.f);
            S().glassOpacity = std::clamp(u.value("glassOpacity", S().glassOpacity), 0.0f, 1.0f);
            S().cornerRadius = std::clamp(u.value("cornerRadius", S().cornerRadius), 6.f, 26.f);
            S().resizableWindow = u.value("resizableWindow", S().resizableWindow);
            S().showToggler = u.value("showToggler", S().showToggler);
            S().transparentToggler = u.value("transparentToggler", S().transparentToggler);
            S().increaseContrast = u.value("increaseContrast", S().increaseContrast);
            S().reduceTransparency = u.value("reduceTransparency", S().reduceTransparency);
            ModOverlay::Flags().passthrough.store(u.value("passthrough", true), std::memory_order_release);
            ModOverlay::Flags().maxFps.store(std::clamp(u.value("maxFps", 60), 15, 120), std::memory_order_release);
            SyncGlassConfig();
            S().applyThemePending = true;
            S().applyScalePending = true;
        }
        if (j.contains("features") && j["features"].is_object()) {
            const auto &f = j["features"];
            for (auto &tab : S().tabs) {
                for (auto &sec : tab.sections) {
                    for (auto &it : sec.items) {
                        if (!f.contains(it.id)) continue;
                        if ((it.kind == ItemKind::Toggle || it.kind == ItemKind::PatchToggle) && f[it.id].is_boolean()) {
                            it.boolVal = f[it.id].get<bool>();
                            if (it.boolVal) ApplyItemChange(it);
                        } else if ((it.kind == ItemKind::SliderInt || it.kind == ItemKind::Combo || it.kind == ItemKind::InputInt) && f[it.id].is_number_integer()) {
                            it.intVal = f[it.id].get<int>();
                            ApplyItemChange(it);
                        } else if (it.kind == ItemKind::SliderFloat && f[it.id].is_number()) {
                            it.floatVal = f[it.id].get<float>();
                            ApplyItemChange(it);
                        } else if (it.kind == ItemKind::InputText && f[it.id].is_string()) {
                            it.strVal = f[it.id].get<std::string>();
                            ApplyItemChange(it);
                        }
                    }
                }
            }
        }
    } catch (...) {}
}

void ResetAllFeatures() {
    ModMemory::PatchRegistry::Instance().RestoreAll();
    for (auto &tab : S().tabs) {
        for (auto &sec : tab.sections) {
            for (auto &it : sec.items) {
                if (it.kind == ItemKind::Toggle || it.kind == ItemKind::PatchToggle) {
                    if (it.boolVal != it.boolDefault) {
                        it.boolVal = it.boolDefault;
                        if (it.kind == ItemKind::Toggle && it.onBool) it.onBool(it.boolVal);
                    }
                } else if (it.kind == ItemKind::SliderInt || it.kind == ItemKind::Combo || it.kind == ItemKind::InputInt) {
                    it.intVal = it.intDefault;
                    if (it.onInt) it.onInt(it.intVal);
                } else if (it.kind == ItemKind::SliderFloat) {
                    it.floatVal = it.floatDefault;
                    if (it.onFloat) it.onFloat(it.floatVal);
                } else if (it.kind == ItemKind::InputText) {
                    it.strVal = it.strDefault;
                    if (it.onStr) it.onStr(it.strVal);
                }
            }
        }
    }
    SaveConfig();
}

uintptr_t TargetLibBase() { return S().targetBase.load(std::memory_order_acquire); }

void BootInit() {
    bool expected = false;
    if (!S().booted.compare_exchange_strong(expected, true)) return;
    RegisterFeatures();
    std::thread([]() {
        uintptr_t base = 0;
        if (!S().config.targetLib.empty()) {
            base = ModMemory::WaitForLibrary(S().config.targetLib.c_str(), 120);
        }
        S().targetBase.store(base, std::memory_order_release);
        S().gameReady.store(true, std::memory_order_release);
        LoadConfig();
        for (auto &cb : S().readyCallbacks) {
            if (cb) cb(base);
        }
        Notify(S().config.title,
               S().config.targetLib.empty() ? "Mod menu ready." : (S().config.targetLib + " attached."),
               true, 3.0f);
    }).detach();
}

void OnImGuiSetup() {
    SyncGlassConfig();
    WorkspaceUI::SetAccessibility(S().increaseContrast, S().reduceTransparency);
    WorkspaceUI::SetAccentOverride(S().selectedAccent);
    WorkspaceUI::SetGlassMode(S().liquidGlass && !S().reduceTransparency);
    WorkspaceUI::ApplyTheme(S().selectedTheme);
    S().baseStyle = ImGui::GetStyle();
    S().hasBaseStyle = true;
    S().applyThemePending = false;
    S().applyScalePending = true;
}

void DrawFrame() {
    auto &io = ImGui::GetIO();
    const ImVec2 screen = io.DisplaySize;

    ModKeyboard::Update();

    if (S().applyThemePending) {
        S().applyThemePending = false;
        SyncGlassConfig();
        WorkspaceUI::SetAccessibility(S().increaseContrast, S().reduceTransparency);
        WorkspaceUI::SetAccentOverride(S().selectedAccent);
        WorkspaceUI::SetGlassMode(S().liquidGlass && !S().reduceTransparency);
        WorkspaceUI::ApplyTheme(S().selectedTheme);
        S().baseStyle = ImGui::GetStyle();
        S().hasBaseStyle = true;
        S().applyScalePending = true;
    }
    if (S().applyScalePending && S().hasBaseStyle) {
        S().applyScalePending = false;
        const float factor = kScaleFactors[std::clamp(S().selectedScale, 0, static_cast<int>(kScaleFactors.size()) - 1)];
        ImGui::GetStyle() = S().baseStyle;
        ImGui::GetStyle().ScaleAllSizes(factor);
        io.FontGlobalScale = factor * 0.84f;
    }

    // 1. Always-visible ESP / HUD overlay callbacks (drawn even when menu is hidden!)
    if (!S().overlayCallbacks.empty()) {
        ImDrawList *bg = ImGui::GetBackgroundDrawList();
        for (auto &cb : S().overlayCallbacks) {
            if (cb) cb(bg, screen);
        }
    }

    // 2. Floating capsule toggler pill
    DrawFloatingPill(screen);

    // 3. Main Apple HIG Mod Menu window (spring open/close + jelly drag physics)
    const bool wantOpen = ModOverlay::Flags().menuOpen.load(std::memory_order_acquire);
    const float animDt = std::clamp(io.DeltaTime, 0.001f, 0.033f);
    StepSpring(S().menuOpenAnim, S().menuOpenVel, wantOpen ? 1.f : 0.f, 260.f, 23.f, animDt);
    const float openT = std::clamp(S().menuOpenAnim, 0.f, 1.f);

    static bool draggingWindow = false;
    static bool resizingWindow = false;
    if (!wantOpen || ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
        draggingWindow = false;
        resizingWindow = false;
    }
    const ImVec2 combinedDeform{0.f, 0.f};

    if (wantOpen || S().menuOpenAnim > 0.02f) {
        const float minW = std::min(screen.x * 0.92f, 340.f);
        const float defaultW = std::clamp(screen.x * (screen.x > screen.y ? 0.54f : 0.90f), minW, 760.f);
        const float defaultH = std::clamp(screen.y * (screen.x > screen.y ? 0.72f : 0.62f), 280.f, 640.f);
        const float barH = ImGui::GetFrameHeight() + 18.f;
        ImVec2 targetSz = S().collapsed ? ImVec2{defaultW, barH + 14.f}
            : (S().fullScreen ? ImVec2{screen.x - 16.f, screen.y - 16.f} : ImVec2{defaultW, defaultH});

        if (S().resetWindow) {
            S().resetWindow = false;
            S().windowPos = S().fullScreen ? ImVec2{8.f, 8.f}
                : ImVec2{(screen.x - targetSz.x) * 0.5f, (screen.y - targetSz.y) * 0.5f};
            WorkspaceUI::FitWindow(screen, S().windowPos, targetSz);
            ImGui::SetNextWindowPos(S().windowPos, ImGuiCond_Always);
            ImGui::SetNextWindowSize(targetSz, ImGuiCond_Always);
        } else if (S().collapsed) {
            ImGui::SetNextWindowSize(targetSz, ImGuiCond_Always);
        }

        ImGuiWindowFlags wflags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse |
                                  ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar |
                                  ImGuiWindowFlags_NoScrollWithMouse;
        if (!S().resizableWindow || S().collapsed || S().fullScreen)
            wflags |= ImGuiWindowFlags_NoResize;
        if (!wantOpen)
            wflags |= ImGuiWindowFlags_NoInputs;

        const bool useGlass = S().liquidGlass && !S().reduceTransparency;
        const bool isPzDock = (S().selectedLayout == static_cast<int>(LayoutPreset::FloatingDockPZ));
        const bool transparentOuter = useGlass || isPzDock;

        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, std::max(0.01f, openT));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0.f, 0.f});
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, S().cornerRadius);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, transparentOuter ? 0.f : ImGui::GetStyle().WindowBorderSize);
        if (transparentOuter) {
            ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.f, 0.f, 0.f, 0.f));
        }
        if (ImGui::Begin("##ModMenuMain", nullptr, wflags)) {
            S().windowPos = ImGui::GetWindowPos();
            ImVec2 curSz = ImGui::GetWindowSize();
            const int settingsIdx = static_cast<int>(S().tabs.size());
            S().activeTab = std::clamp(S().activeTab, 0, settingsIdx);

            if (S().resizableWindow && !S().fullScreen && !S().collapsed &&
                ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                const float mx = io.MousePos.x;
                const float my = io.MousePos.y;
                if (mx >= S().windowPos.x + curSz.x - 28.f && mx <= S().windowPos.x + curSz.x &&
                    my >= S().windowPos.y + curSz.y - 28.f && my <= S().windowPos.y + curSz.y) {
                    resizingWindow = true;
                }
            }

            auto armDrag = [&]() {
                if (!S().fullScreen && !resizingWindow &&
                    ImGui::IsWindowHovered() && !ImGui::IsAnyItemHovered() &&
                    ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                    draggingWindow = true;
                }
            };

            auto drawWindowControls = [&]() {
                const float btnSz = 28.f;
                const float gap = 6.f;
                const float rightBtnsW = btnSz * 2.f + gap + 12.f;
                ImGui::SameLine(std::max(ImGui::GetCursorPosX() + 8.f, ImGui::GetWindowWidth() - rightBtnsW));
                const int iconKind = S().fullScreen ? 2 : (S().resizableWindow ? 1 : 3);
                if (WorkspaceUI::AppleCircleIconButton("##WinModeBtn", iconKind, btnSz)) {
                    if (S().fullScreen) {
                        S().fullScreen = false;
                        S().resizableWindow = false;
                        S().resetWindow = true;
                    } else if (S().resizableWindow) {
                        S().fullScreen = true;
                        S().resetWindow = true;
                    } else {
                        S().resizableWindow = true;
                    }
                }
                ImGui::SameLine(0.f, gap);
                if (WorkspaceUI::AppleCircleIconButton("##HideMenuBtn", 0, btnSz)) {
                    ModOverlay::Flags().menuOpen.store(false, std::memory_order_release);
                }
            };

            auto drawSearchRow = [&]() {
                const float activeBtnW = ImGui::CalcTextSize("Active Only").x + ImGui::GetFrameHeight() * 1.9f + 24.f;
                const float searchW = std::max(100.f, ImGui::GetContentRegionAvail().x - activeBtnW - 10.f);
                const float pillH = std::max(30.f, ImGui::GetFrameHeight());
                const ImVec2 sp = ImGui::GetCursorScreenPos();
                const auto &c = WorkspaceUI::Colors();
                auto *dl = ImGui::GetWindowDrawList();
                dl->AddRectFilled(sp, {sp.x + searchW, sp.y + pillH}, ImGui::GetColorU32(c.frameBg), pillH * 0.5f);
                // Vector magnifying glass icon
                const ImU32 icCol = ImGui::GetColorU32(c.dim);
                const ImVec2 mg{sp.x + 15.f, sp.y + pillH * 0.5f - 1.f};
                dl->AddCircle(mg, 5.f, icCol, 16, 1.5f);
                dl->AddLine({mg.x + 3.6f, mg.y + 3.6f}, {mg.x + 7.2f, mg.y + 7.2f}, icCol, 1.6f);

                const float clearReserve = S().searchQuery.empty() ? 10.f : 32.f;
                ImGui::SetCursorScreenPos({sp.x + 28.f, sp.y});
                ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.f, 0.f, 0.f, 0.f));
                ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0.f, 0.f, 0.f, 0.f));
                ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(0.f, 0.f, 0.f, 0.f));
                ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.f);
                ImGui::SetNextItemWidth(std::max(40.f, searchW - 28.f - clearReserve));
                ModKeyboard::InputString("##ModSearch", "Search features...", S().searchQuery);
                ImGui::PopStyleVar();
                ImGui::PopStyleColor(3);

                if (!S().searchQuery.empty()) {
                    const ImVec2 cp{sp.x + searchW - 24.f, sp.y + (pillH - 18.f) * 0.5f};
                    ImGui::SetCursorScreenPos(cp);
                    if (WorkspaceUI::AppleCircleIconButton("##ClrSearchPill", 0, 18.f)) {
                        S().searchQuery.clear();
                    }
                }
                ImGui::SetCursorScreenPos({sp.x + searchW + 10.f, sp.y});
                WorkspaceUI::ToggleChip("Active Only", &S().showActiveOnly, false);
            };

            auto drawActiveTabBody = [&]() {
                if (S().activeTab < settingsIdx) {
                    auto &tab = S().tabs[S().activeTab];
                    if (tab.customDraw) tab.customDraw();
                    else DrawFeatureTab(tab);
                } else {
                    DrawSettingsTab();
                }
            };

            if (!isPzDock) {
                // ---- LAYOUT 0: Compact ZEUS-style 2-column Sidebar ----
                if (useGlass) {
                    ModGlass::AddRegion(ImGui::GetWindowDrawList(), S().windowPos,
                                        {S().windowPos.x + curSz.x, S().windowPos.y + curSz.y},
                                        ModGlass::CornerRadii::All(S().cornerRadius),
                                        BuildGlassStyle(false, {S().windowPos.x + curSz.x * 0.5f, S().windowPos.y + curSz.y * 0.5f}),
                                        ModGlass::GlassShape::RoundedRect,
                                        openT, openT, combinedDeform);
                }

                const auto &c = WorkspaceUI::Colors();
                const bool isLight = WorkspaceUI::IsLightTheme(S().selectedTheme);
                const int activeCount = CountActiveFeatures();
                const float sideW = std::clamp(curSz.x * 0.22f, 132.f, 176.f);
                const float topBarH = 42.f;

                // Full-height left sidebar: brand header + nav tabs + active count footer
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {10.f, 10.f});
                ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {0.f, 4.f});
                if (useGlass) {
                    ImGui::PushStyleColor(ImGuiCol_ChildBg, isLight
                        ? ImVec4(1.f, 1.f, 1.f, 0.16f)
                        : ImVec4(0.03f, 0.04f, 0.07f, 0.28f));
                }
                ImGui::BeginChild("ModSidebar", {sideW, curSz.y},
                                  ImGuiChildFlags_AlwaysUseWindowPadding,
                                  ImGuiWindowFlags_NoScrollWithMouse);
                {
                    WorkspaceUI::PushBold();
                    ImGui::SetWindowFontScale(1.12f);
                    ImGui::TextColored(c.accentText, "%s", S().config.title.c_str());
                    ImGui::SetWindowFontScale(1.0f);
                    WorkspaceUI::PopBold();
                    if (!S().config.subtitle.empty()) {
                        ImGui::SetWindowFontScale(0.78f);
                        ImGui::TextColored(c.dim, "%s", S().config.subtitle.c_str());
                        ImGui::SetWindowFontScale(1.0f);
                    }
                    ImGui::Dummy({0.f, 6.f});
                    ImGui::Separator();
                    ImGui::Dummy({0.f, 4.f});

                    WorkspaceUI::BeginNavGroup("L0SideNav");
                    for (int i = 0; i < static_cast<int>(S().tabs.size()); ++i) {
                        char sid[32];
                        std::snprintf(sid, sizeof(sid), "SideTab_%d", i);
                        if (WorkspaceUI::SideNavItem(sid, S().tabs[i].title.c_str(), S().tabs[i].icon,
                                                     S().activeTab == i)) {
                            S().activeTab = i;
                        }
                    }
                    ImGui::Dummy({0.f, 3.f});
                    ImGui::Separator();
                    ImGui::Dummy({0.f, 3.f});
                    if (WorkspaceUI::SideNavItem("SideTab_Settings", "Settings", WorkspaceUI::Icon::Settings,
                                                 S().activeTab == settingsIdx)) {
                        S().activeTab = settingsIdx;
                    }
                    WorkspaceUI::EndNavGroup();

                    // Pinned bottom active count pill
                    const float footH = 30.f;
                    const float curAvailY = ImGui::GetContentRegionAvail().y;
                    if (curAvailY > footH + 4.f) {
                        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + curAvailY - footH);
                        ImVec2 fp = ImGui::GetCursorScreenPos();
                        const float fw = ImGui::GetContentRegionAvail().x;
                        auto *fdl = ImGui::GetWindowDrawList();
                        fdl->AddRectFilled(fp, {fp.x + fw, fp.y + footH},
                                           ImGui::GetColorU32(c.frameBg), 8.f);
                        fdl->AddCircleFilled({fp.x + 12.f, fp.y + footH * 0.5f}, 3.5f,
                                             ImGui::GetColorU32(activeCount > 0 ? c.ok : c.dim), 12);
                        char ab[32];
                        std::snprintf(ab, sizeof(ab), "%d ON", activeCount);
                        ImFont *bf = WorkspaceUI::BoldFont();
                        const float fs = ImGui::GetFontSize() * 0.86f;
                        fdl->AddText(bf, fs, {fp.x + 22.f, fp.y + (footH - fs) * 0.5f},
                                     ImGui::GetColorU32(activeCount > 0 ? c.ok : c.dim), ab);
                    }

                    ImVec2 sp = ImGui::GetWindowPos(), ss = ImGui::GetWindowSize();
                    ImGui::GetWindowDrawList()->AddLine(
                        {sp.x + ss.x - 1.f, sp.y + 8.f}, {sp.x + ss.x - 1.f, sp.y + ss.y - 8.f},
                        ImGui::GetColorU32(c.borderSoft), 1.f);
                }
                armDrag();
                ImGui::EndChild();
                if (useGlass) ImGui::PopStyleColor();
                ImGui::PopStyleVar(2);

                // Right column: single compact top bar + content area
                const float rightW = std::max(120.f, curSz.x - sideW);
                ImGui::SetCursorPos({sideW, 0.f});
                if (useGlass) ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.f, 0.f, 0.f, 0.f));
                ImGui::BeginChild("ModRightCol", {rightW, curSz.y}, ImGuiChildFlags_None,
                                  ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);

                // Single compact 42px ZEUS top bar
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0.f, 0.f});
                if (useGlass) ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.f, 0.f, 0.f, 0.f));
                ImGui::BeginChild("ModTitleBar", {rightW, topBarH}, ImGuiChildFlags_None,
                                  ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
                {
                    const char *tabLbl = (S().activeTab < settingsIdx)
                        ? S().tabs[S().activeTab].title.c_str()
                        : "Settings";
                    const float btnSz = 26.f;
                    const float pillH = 26.f;
                    const float gap = 6.f;
                    const float onW = 40.f;
                    const float colW = 54.f;
                    const float padR = 12.f;
                    const float topY = (topBarH - pillH) * 0.5f;
                    const float controlsW = btnSz * 2.f + gap + onW + gap + colW + gap + padR;
                    const float textH = ImGui::GetTextLineHeight();
                    ImGui::SetCursorPos({12.f, (topBarH - textH) * 0.5f});
                    WorkspaceUI::PushBold();
                    ImGui::TextUnformatted(tabLbl);
                    WorkspaceUI::PopBold();

                    const float titleEnd = 12.f + ImGui::CalcTextSize(tabLbl).x;
                    const float searchMax = rightW - titleEnd - controlsW - 18.f;
                    const float searchW = std::clamp(searchMax, 70.f, 190.f);
                    const float barX = ImGui::GetWindowWidth() - controlsW - searchW - gap;
                    if (barX > titleEnd + 8.f) {
                        ImGui::SetCursorPos({barX, topY});
                        const ImVec2 sp = ImGui::GetCursorScreenPos();
                        auto *dl = ImGui::GetWindowDrawList();
                        dl->AddRectFilled(sp, {sp.x + searchW, sp.y + pillH}, ImGui::GetColorU32(c.frameBg), pillH * 0.5f);
                        const ImU32 icCol = ImGui::GetColorU32(c.dim);
                        const ImVec2 mg{sp.x + 12.f, sp.y + pillH * 0.5f - 1.f};
                        dl->AddCircle(mg, 4.2f, icCol, 14, 1.4f);
                        dl->AddLine({mg.x + 3.0f, mg.y + 3.0f}, {mg.x + 6.0f, mg.y + 6.0f}, icCol, 1.5f);
                        const float inputPadY = std::max(0.f, (pillH - ImGui::GetTextLineHeight()) * 0.5f);
                        ImGui::SetCursorScreenPos({sp.x + 22.f, sp.y});
                        ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.f, 0.f, 0.f, 0.f));
                        ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0.f, 0.f, 0.f, 0.f));
                        ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(0.f, 0.f, 0.f, 0.f));
                        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {4.f, inputPadY});
                        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.f);
                        ImGui::SetNextItemWidth(std::max(36.f, searchW - 28.f));
                        ModKeyboard::InputString("##ZeusSearch", "Search...", S().searchQuery);
                        ImGui::PopStyleVar(2);
                        ImGui::PopStyleColor(3);
                        ImGui::SetCursorScreenPos({sp.x + searchW + gap, sp.y});
                    } else {
                        ImGui::SetCursorPos({std::max(titleEnd + 8.f, ImGui::GetWindowWidth() - controlsW), topY});
                    }

                    auto drawMiniPill = [&](const char *lbl, float w, bool active) -> bool {
                        const ImVec2 pp = ImGui::GetCursorScreenPos();
                        const bool hit = ImGui::InvisibleButton(lbl, {w, pillH});
                        auto *pdl = ImGui::GetWindowDrawList();
                        const ImVec4 bg = active
                            ? ImVec4(c.brand.x, c.brand.y, c.brand.z, 0.28f)
                            : c.frameBg;
                        pdl->AddRectFilled(pp, {pp.x + w, pp.y + pillH}, ImGui::GetColorU32(bg), pillH * 0.5f);
                        if (active) {
                            pdl->AddRect(pp, {pp.x + w, pp.y + pillH},
                                         ImGui::GetColorU32(ImVec4(c.brand.x, c.brand.y, c.brand.z, 0.55f)),
                                         pillH * 0.5f, 0, 1.f);
                        }
                        ImFont *bf = WorkspaceUI::BoldFont();
                        const float fs = ImGui::GetFontSize() * 0.80f;
                        const ImVec2 ts = bf->CalcTextSizeA(fs, w, 0.f, lbl);
                        pdl->AddText(bf, fs, {pp.x + (w - ts.x) * 0.5f, pp.y + (pillH - ts.y) * 0.5f},
                                     ImGui::GetColorU32(active ? c.accentText : c.dim), lbl);
                        return hit;
                    };
                    if (drawMiniPill("ON", onW, S().showActiveOnly)) S().showActiveOnly = !S().showActiveOnly;
                    ImGui::SameLine(0.f, gap);
                    if (drawMiniPill(S().twoColumnCards ? "2 COL" : "1 COL", colW, S().twoColumnCards))
                        S().twoColumnCards = !S().twoColumnCards;
                    ImGui::SameLine(0.f, gap);
                    const int iconKind = S().fullScreen ? 2 : (S().resizableWindow ? 1 : 3);
                    if (WorkspaceUI::AppleCircleIconButton("##WinModeBtn", iconKind, btnSz)) {
                        if (S().fullScreen) {
                            S().fullScreen = false;
                            S().resizableWindow = false;
                            S().resetWindow = true;
                        } else if (S().resizableWindow) {
                            S().fullScreen = true;
                            S().resetWindow = true;
                        } else {
                            S().resizableWindow = true;
                        }
                    }
                    ImGui::SameLine(0.f, gap);
                    if (WorkspaceUI::AppleCircleIconButton("##HideMenuBtn", 0, btnSz)) {
                        ModOverlay::Flags().menuOpen.store(false, std::memory_order_release);
                    }

                    ImVec2 wp = ImGui::GetWindowPos(), ws = ImGui::GetWindowSize();
                    ImGui::GetWindowDrawList()->AddLine(
                        {wp.x + 8.f, wp.y + ws.y - 1.f}, {wp.x + ws.x - 8.f, wp.y + ws.y - 1.f},
                        ImGui::GetColorU32(c.borderSoft), 1.f);
                }
                armDrag();
                ImGui::EndChild();
                if (useGlass) ImGui::PopStyleColor();
                ImGui::PopStyleVar();

                if (!S().collapsed) {
                    const ImVec4 wellBg = isLight
                        ? ImVec4(0.98f, 0.99f, 1.0f, 0.62f)
                        : ImVec4(0.06f, 0.08f, 0.12f, 0.48f);
                    ImGui::SetCursorPos({10.f, topBarH + 6.f});
                    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 12.f);
                    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {10.f, 8.f});
                    ImGui::PushStyleColor(ImGuiCol_ChildBg, wellBg);
                    ImGui::PushStyleColor(ImGuiCol_Border, c.border);
                    ImGui::BeginChild("ModContent", {rightW - 20.f, std::max(40.f, curSz.y - topBarH - 16.f)},
                                      ImGuiChildFlags_Border | ImGuiChildFlags_AlwaysUseWindowPadding,
                                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
                    drawActiveTabBody();
                    ImGui::EndChild();
                    ImGui::PopStyleColor(2);
                    ImGui::PopStyleVar(2);
                }
                ImGui::EndChild(); // ModRightCol
                if (useGlass) ImGui::PopStyleColor();

                if (S().resizableWindow && !S().fullScreen) {
                    WorkspaceUI::DrawResizeGrip(S().windowPos, curSz);
                }
            } else {
                // ---- LAYOUT 1: Faithful dotch panel (PZ Blue-White Floating Dock) ----
                const float dockW = std::clamp(curSz.x * 0.135f, 70.f, 86.f);
                const float dockGap = 8.f;
                const float panelW = std::max(120.f, curSz.x - dockW - dockGap);
                const float cardRadius = S().cornerRadius;
                const auto &c = WorkspaceUI::Colors();
                const bool isLight = WorkspaceUI::IsLightTheme(S().selectedTheme);
                const ImVec4 solidCardBg = isLight
                    ? ImVec4(1.f, 1.f, 1.f, S().reduceTransparency ? 1.f : 0.96f)
                    : ImVec4(0.08f, 0.10f, 0.14f, S().reduceTransparency ? 1.f : 0.94f);
                const float pzHeaderH = 40.f;
                const float footerH = 28.f;

                // 1) Left Detached Floating Dock
                if (useGlass) {
                    ModGlass::AddRegion(ImGui::GetWindowDrawList(), S().windowPos,
                                        {S().windowPos.x + dockW, S().windowPos.y + curSz.y},
                                        ModGlass::CornerRadii::All(cardRadius),
                                        BuildGlassStyle(true, {S().windowPos.x + dockW * 0.5f, S().windowPos.y + curSz.y * 0.5f}),
                                        ModGlass::GlassShape::RoundedRect,
                                        openT, openT, combinedDeform);
                } else {
                    ImGui::GetWindowDrawList()->AddRectFilled(
                        S().windowPos, {S().windowPos.x + dockW, S().windowPos.y + curSz.y},
                        ImGui::GetColorU32(solidCardBg), cardRadius);
                    ImGui::GetWindowDrawList()->AddRect(
                        S().windowPos, {S().windowPos.x + dockW, S().windowPos.y + curSz.y},
                        ImGui::GetColorU32(c.border), cardRadius, 0, 1.f);
                }

                ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, cardRadius);
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {6.f, 8.f});
                ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {0.f, 4.f});
                ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.f, 0.f, 0.f, 0.f));
                ImGui::BeginChild("ModPzDock", {dockW, curSz.y},
                                  ImGuiChildFlags_AlwaysUseWindowPadding,
                                  ImGuiWindowFlags_NoScrollWithMouse);
                WorkspaceUI::BeginNavGroup("L1DockNav");
                for (int i = 0; i < static_cast<int>(S().tabs.size()); ++i) {
                    char sid[32];
                    std::snprintf(sid, sizeof(sid), "DockTab_%d", i);
                    if (WorkspaceUI::DockNavItem(sid, S().tabs[i].title.c_str(), S().tabs[i].icon,
                                                 S().activeTab == i)) {
                        S().activeTab = i;
                    }
                }
                ImGui::Separator();
                if (WorkspaceUI::DockNavItem("DockTab_Settings", "Settings", WorkspaceUI::Icon::Settings,
                                             S().activeTab == settingsIdx)) {
                    S().activeTab = settingsIdx;
                }
                WorkspaceUI::EndNavGroup();
                armDrag();
                ImGui::EndChild();
                ImGui::PopStyleColor();
                ImGui::PopStyleVar(3);

                // 2) Right Detached Main Panel
                const ImVec2 panelPos{S().windowPos.x + dockW + dockGap, S().windowPos.y};
                if (useGlass) {
                    ModGlass::AddRegion(ImGui::GetWindowDrawList(), panelPos,
                                        {panelPos.x + panelW, panelPos.y + curSz.y},
                                        ModGlass::CornerRadii::All(cardRadius),
                                        BuildGlassStyle(false, {panelPos.x + panelW * 0.5f, panelPos.y + curSz.y * 0.5f}),
                                        ModGlass::GlassShape::RoundedRect,
                                        openT, openT, combinedDeform);
                } else {
                    ImGui::GetWindowDrawList()->AddRectFilled(
                        panelPos, {panelPos.x + panelW, panelPos.y + curSz.y},
                        ImGui::GetColorU32(solidCardBg), cardRadius);
                    ImGui::GetWindowDrawList()->AddRect(
                        panelPos, {panelPos.x + panelW, panelPos.y + curSz.y},
                        ImGui::GetColorU32(c.border), cardRadius, 0, 1.f);
                }

                ImGui::SetCursorPos({dockW + dockGap, 0.f});
                ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, cardRadius);
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0.f, 0.f});
                ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.f, 0.f, 0.f, 0.f));
                ImGui::BeginChild("ModPzPanel", {panelW, curSz.y}, ImGuiChildFlags_None,
                                  ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);

                // Slim PZ Header Bar (40px, draggable)
                const int activeCount = CountActiveFeatures();
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0.f, 0.f});
                ImGui::BeginChild("ModPzHeader", {panelW, pzHeaderH}, ImGuiChildFlags_None,
                                  ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
                {
                    const float btnSz = 28.f;
                    const float topY = (pzHeaderH - btnSz) * 0.5f;
                    const float em = 11.f;
                    const ImVec2 winP = ImGui::GetWindowPos();
                    const float midY = winP.y + pzHeaderH * 0.5f;
                    ImGui::GetWindowDrawList()->AddRectFilled(
                        {winP.x + 12.f, midY - em * 0.5f},
                        {winP.x + 12.f + em, midY + em * 0.5f},
                        ImGui::GetColorU32(c.brand), 3.f);

                    const float titleX = 12.f + em + 8.f;
                    ImGui::SetCursorPos({titleX, (pzHeaderH - ImGui::GetTextLineHeight()) * 0.5f});
                    WorkspaceUI::PushBold();
                    ImGui::TextUnformatted(S().config.title.c_str());
                    WorkspaceUI::PopBold();

                    if (activeCount > 0) {
                        char ab[32];
                        std::snprintf(ab, sizeof(ab), "%d ON", activeCount);
                        const float chipH = ImGui::GetTextLineHeight() + 8.f;
                        ImGui::SameLine(0.f, 8.f);
                        ImGui::SetCursorPosY((pzHeaderH - chipH) * 0.5f);
                        WorkspaceUI::StatusChip(ab, WorkspaceUI::ChipTone::Ok);
                    }

                    const float gap = 6.f;
                    const float rightBtnsW = btnSz * 2.f + gap + 12.f;
                    ImGui::SetCursorPos({std::max(titleX + 8.f, panelW - rightBtnsW), topY});
                    const int iconKind = S().fullScreen ? 2 : (S().resizableWindow ? 1 : 3);
                    if (WorkspaceUI::AppleCircleIconButton("##PzWinModeBtn", iconKind, btnSz)) {
                        if (S().fullScreen) {
                            S().fullScreen = false;
                            S().resizableWindow = false;
                            S().resetWindow = true;
                        } else if (S().resizableWindow) {
                            S().fullScreen = true;
                            S().resetWindow = true;
                        } else {
                            S().resizableWindow = true;
                        }
                    }
                    ImGui::SameLine(0.f, gap);
                    if (WorkspaceUI::AppleCircleIconButton("##PzHideMenuBtn", 0, btnSz)) {
                        ModOverlay::Flags().menuOpen.store(false, std::memory_order_release);
                    }
                }
                armDrag();
                ImGui::EndChild();
                ImGui::PopStyleVar();

                // Single clean rounded inner frame (faithful dotch panel well — no search clutter)
                const float wellH = std::max(60.f, curSz.y - pzHeaderH - footerH - 4.f);
                const ImVec4 wellBg = isLight
                    ? ImVec4(0.98f, 0.99f, 1.0f, 0.62f)
                    : ImVec4(0.06f, 0.08f, 0.12f, 0.48f);
                ImGui::SetCursorPos({10.f, pzHeaderH});
                ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 12.f);
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {10.f, 8.f});
                ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {8.f, 5.f});
                ImGui::PushStyleColor(ImGuiCol_ChildBg, wellBg);
                ImGui::PushStyleColor(ImGuiCol_Border, c.border);
                ImGui::BeginChild("ModPzContentWell", {panelW - 20.f, wellH},
                                  ImGuiChildFlags_Border | ImGuiChildFlags_AlwaysUseWindowPadding,
                                  ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
                if (S().activeTab < settingsIdx) {
                    auto &tab = S().tabs[S().activeTab];
                    if (tab.customDraw) tab.customDraw();
                    else DrawPZFeatureTab(tab);
                } else {
                    DrawSettingsTab();
                }
                ImGui::EndChild();
                ImGui::PopStyleColor(2);
                ImGui::PopStyleVar(3);

                // Slim PZ Bottom Status Footer Bar (28px)
                ImGui::SetCursorPos({0.f, curSz.y - footerH});
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {12.f, 2.f});
                ImGui::BeginChild("ModPzFooter", {panelW, footerH}, ImGuiChildFlags_None,
                                  ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
                {
                    ImVec2 fp = ImGui::GetWindowPos(), fs = ImGui::GetWindowSize();
                    auto *dl = ImGui::GetWindowDrawList();
                    const float dotR = 3.2f;
                    const ImVec2 dc{fp.x + 14.f, fp.y + fs.y * 0.5f};
                    dl->AddCircleFilled(dc, dotR, IM_COL32(22, 163, 74, 255), 12);
                    const std::string leftTxt = S().config.subtitle.empty() ? S().config.title : S().config.subtitle;
                    const float ty = fp.y + (fs.y - ImGui::GetTextLineHeight()) * 0.5f;
                    dl->AddText({dc.x + dotR + 7.f, ty}, ImGui::GetColorU32(c.dim), leftTxt.c_str());

                    char rightTxt[48];
                    if (activeCount > 0)
                        std::snprintf(rightTxt, sizeof(rightTxt), "%d active  ·  Online", activeCount);
                    else
                        std::snprintf(rightTxt, sizeof(rightTxt), "Online");
                    const float rw = ImGui::CalcTextSize(rightTxt).x;
                    const float rightPad = (S().resizableWindow && !S().fullScreen) ? 26.f : 14.f;
                    dl->AddText({fp.x + fs.x - rw - rightPad, ty}, ImGui::GetColorU32(c.dim), rightTxt);
                }
                armDrag();
                ImGui::EndChild();
                ImGui::PopStyleVar();

                ImGui::EndChild(); // ModPzPanel
                ImGui::PopStyleColor();
                ImGui::PopStyleVar(2);

                if (S().resizableWindow && !S().fullScreen) {
                    WorkspaceUI::DrawResizeGrip(S().windowPos, curSz);
                }
            }

            if (resizingWindow && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 0.f)) {
                ImVec2 nextSz = {
                    std::clamp(curSz.x + io.MouseDelta.x, minW, screen.x - 16.f),
                    std::clamp(curSz.y + io.MouseDelta.y, 280.f, screen.y - 16.f)
                };
                ImGui::SetWindowSize("##ModMenuMain", nextSz);
            } else if (draggingWindow && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 0.f)) {
                ImVec2 nextPos = {S().windowPos.x + io.MouseDelta.x, S().windowPos.y + io.MouseDelta.y};
                WorkspaceUI::FitWindow(screen, nextPos, curSz);
                ImGui::SetWindowPos("##ModMenuMain", nextPos);
                S().windowPos = nextPos;
            }
        }
        ImGui::End();
        if (transparentOuter) {
            ImGui::PopStyleColor();
        }
        ImGui::PopStyleVar(4);
    }

    // 4. Toast notifications
    DrawToasts(screen);
}

} // namespace ModMenu
