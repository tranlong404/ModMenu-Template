// jni/ModMenu/LiquidGlass.h
#pragma once

#include "imgui/imgui.h"
#include <cstdint>

namespace ModGlass {

enum class GlassShape : uint8_t {
    RoundedRect,
    Capsule,
    Circle,
};

struct CornerRadii {
    float topLeft = 18.0f;
    float topRight = 18.0f;
    float bottomRight = 18.0f;
    float bottomLeft = 18.0f;

    static constexpr CornerRadii All(float r) noexcept {
        return CornerRadii{r, r, r, r};
    }
};

struct GlassLighting {
    float innerShadow = 0.12f;
    float rimGlow = 0.22f;
    float specular = 0.38f;
    float outerShadow = 0.18f;
    float shadowExtent = 6.0f;
    float specularPower = 28.0f;
    ImVec2 lightDirection{-0.7071f, -0.7071f};
};

struct GlassStyle {
    float refractionHeight = 20.0f;
    float refractionAmount = -55.0f;
    float depthEffect = 0.30f;
    float chromaticAberration = 0.45f;
    float contrast = 0.0f;
    float whitePoint = 0.0f;
    float chromaMultiplier = 1.05f;
    ImVec4 tint{1.0f, 1.0f, 1.0f, 0.08f};
    GlassLighting lighting{};
};

struct GlassConfig {
    bool enabled = true;
    float blurRadius = 14.0f;
    float refractionAmount = 55.0f;
    float chromaticAberration = 0.45f;
};

GlassConfig &Config();

void BeginFrame(int fbWidth, int fbHeight, bool liveBackdrop);
bool IsLiveBackdropActive();
bool HasRequests();

void AddRegion(ImDrawList *drawList, ImVec2 min, ImVec2 max, CornerRadii radii,
               const GlassStyle &style, GlassShape shape = GlassShape::RoundedRect,
               float opacity = 1.0f, float blurMix = 1.0f,
               ImVec2 deformation = ImVec2(0.0f, 0.0f));

void PrepareBackdrop(int fbWidth, int fbHeight);
void EndFrame();
void Shutdown();

} // namespace ModGlass
