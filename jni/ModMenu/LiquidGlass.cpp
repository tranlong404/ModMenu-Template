// jni/ModMenu/LiquidGlass.cpp
// OpenGL ES 3.0 liquid glass pipeline adapted from SoyBeanMilkx/imgui-liquid-glass
// and AndroidLiquidGlassView@9cdd915 ((c) 2025 QmDeve, MIT).

#include "LiquidGlass.h"
#include "Includes/Logger.h"

#include <EGL/egl.h>
#include <GLES3/gl3.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <string>

namespace ModGlass {
namespace {

constexpr uint32_t kMaxGlassRegions = 32;
constexpr float kMaximumBlurRadius = 96.0f;
constexpr uint32_t kGaussianPairCapacity = 12;

const char *kFullscreenVert = R"GLSL(#version 300 es
precision highp float;

const vec2 positions[3] = vec2[3](
    vec2(-1.0, -1.0), vec2(3.0, -1.0), vec2(-1.0, 3.0));
const vec2 uvs[3] = vec2[3](
    vec2(0.0, 0.0), vec2(2.0, 0.0), vec2(0.0, 2.0));

out vec2 vUv;

void main() {
  gl_Position = vec4(positions[gl_VertexID], 0.0, 1.0);
  vUv = uvs[gl_VertexID];
}
)GLSL";

const char *kBlurFrag = R"GLSL(#version 300 es
precision highp float;

uniform sampler2D uSource;
uniform vec2 uInverseSourceResolution;
uniform vec2 uDirection;
uniform float uCenterWeight;
uniform float uPairCount;
uniform float uPassKind;
uniform float uPairWeights[12];
uniform float uPairOffsets[12];

in vec2 vUv;
out vec4 outColor;

const int kGaussianPairCapacity = 12;

vec4 sampleBoxDown(sampler2D image, vec2 uv, vec2 inverseSourceResolution) {
  vec2 halfTexel = inverseSourceResolution * 0.5;
  vec4 color = texture(image, uv + vec2(-halfTexel.x, -halfTexel.y));
  color += texture(image, uv + vec2( halfTexel.x, -halfTexel.y));
  color += texture(image, uv + vec2(-halfTexel.x,  halfTexel.y));
  color += texture(image, uv + vec2( halfTexel.x,  halfTexel.y));
  return color * 0.25;
}

vec4 sampleGaussian(sampler2D image, vec2 uv,
                    vec2 inverseSourceResolution, vec2 direction,
                    float centerWeight, float pairCount,
                    float pairWeights[kGaussianPairCapacity],
                    float pairOffsets[kGaussianPairCapacity]) {
  vec4 color = texture(image, uv) * centerWeight;
  int count = int(pairCount + 0.5);
  for (int pair = 0; pair < kGaussianPairCapacity; ++pair) {
    if (pair >= count)
      break;
    vec2 offset = direction * inverseSourceResolution * pairOffsets[pair];
    color += texture(image, uv + offset) * pairWeights[pair];
    color += texture(image, uv - offset) * pairWeights[pair];
  }
  return color;
}

void main() {
  if (uPassKind < 0.5) {
    outColor = sampleBoxDown(uSource, vUv, uInverseSourceResolution);
  } else {
    outColor = sampleGaussian(
        uSource, vUv, uInverseSourceResolution, uDirection,
        uCenterWeight, uPairCount, uPairWeights, uPairOffsets);
  }
}
)GLSL";

const char *kGlassVert = R"GLSL(#version 300 es
precision highp float;

uniform vec4 uBounds;
uniform vec4 uLight;
uniform vec2 uFramebufferSize;

const vec2 corners[6] = vec2[6](
    vec2(0.0, 0.0), vec2(1.0, 0.0), vec2(1.0, 1.0),
    vec2(0.0, 0.0), vec2(1.0, 1.0), vec2(0.0, 1.0));

out vec2 vPixelCoordinate;

void main() {
  vec2 local = corners[gl_VertexID];
  float drawExtent = max(uLight.z, 1.0);
  vec4 drawBounds = uBounds + vec4(vec2(-drawExtent), vec2(drawExtent));
  vec2 position = mix(drawBounds.xy, drawBounds.zw, local);
  vec2 ndc = position / uFramebufferSize * 2.0 - 1.0;
  ndc.y = -ndc.y;
  gl_Position = vec4(ndc, 0.0, 1.0);
  vPixelCoordinate = position;
}
)GLSL";

const char *kGlassFrag = R"GLSL(#version 300 es
precision highp float;

uniform sampler2D uBackdrop;
uniform sampler2D uRawBackdrop;
uniform vec4 uBounds;
uniform vec4 uRadii;
uniform vec4 uRefraction;
uniform vec4 uFilter;
uniform vec4 uTint;
uniform vec4 uFramebuffer;
uniform vec4 uDeformation;
uniform vec4 uLighting;
uniform vec4 uLight;

in vec2 vPixelCoordinate;
out vec4 outColor;

float radiusAt(vec2 point, vec4 radii) {
  if (point.x >= 0.0)
    return point.y <= 0.0 ? radii.y : radii.z;
  return point.y <= 0.0 ? radii.x : radii.w;
}

float sdRoundedRect(vec2 point, vec2 halfSize, float radius) {
  vec2 corner = abs(point) - (halfSize - vec2(radius));
  float outside = length(max(corner, vec2(0.0))) - radius;
  float inside = min(max(corner.x, corner.y), 0.0);
  return outside + inside;
}

float sdCircle(vec2 point, float radius) {
  return length(point) - radius;
}

float antialiasedCoverage(float signedDistance) {
  float edgeWidth = max(fwidth(signedDistance), 0.5);
  return 1.0 - smoothstep(-edgeWidth, edgeWidth, signedDistance);
}

float pixelCoverage(float signedDistance, vec2 gradient) {
  float gradientLength = length(gradient);
  if (gradientLength < 1e-4)
    return signedDistance < 0.0 ? 1.0 : 0.0;
  vec2 normal = abs(gradient) / gradientLength;
  float major = max(normal.x, normal.y);
  float minor = min(normal.x, normal.y);
  float offset = -signedDistance / gradientLength;
  float extent = 0.5 * (major + minor);
  if (offset <= -extent)
    return 0.0;
  if (offset >= extent)
    return 1.0;
  if (minor < 1e-4 || abs(offset) <= 0.5 * (major - minor))
    return clamp(0.5 + offset / major, 0.0, 1.0);
  float corner = extent - abs(offset);
  float area = corner * corner / (2.0 * major * minor);
  return offset < 0.0 ? area : 1.0 - area;
}

float safeSign(float value) {
  return value < 0.0 ? -1.0 : 1.0;
}

vec2 safeNormalize(vec2 value, vec2 fallback) {
  float valueLength = length(value);
  return valueLength > 0.001 ? value / valueLength : fallback;
}

vec2 jellyHalfSize(vec2 halfSize, vec2 deformation) {
  vec2 inset = min(abs(deformation) * 0.46, vec2(0.18));
  return max(halfSize * (vec2(1.0) - inset), vec2(1.0));
}

vec2 jellyCoordinate(vec2 point, vec2 halfSize, vec2 deformation) {
  vec2 normalized = clamp(point / max(halfSize, vec2(1.0)),
                          vec2(-1.0), vec2(1.0));
  vec2 profile = vec2(1.0 - normalized.y * normalized.y,
                      1.0 - normalized.x * normalized.x);
  return point - deformation * halfSize * profile * 0.72;
}

vec2 gradSdRoundedRect(vec2 point, vec2 halfSize, float radius) {
  vec2 corner = abs(point) - (halfSize - vec2(radius));
  if (corner.x >= 0.0 || corner.y >= 0.0) {
    vec2 outside = max(corner, vec2(0.0));
    float outsideLength = length(outside);
    if (outsideLength > 0.001)
      return sign(point) * (outside / outsideLength);
    float useX = step(corner.y, corner.x);
    return vec2(useX * safeSign(point.x),
                (1.0 - useX) * safeSign(point.y));
  }
  float useX = step(corner.y, corner.x);
  return sign(point) * vec2(useX, 1.0 - useX);
}

vec2 gradSdCircle(vec2 point) {
  return safeNormalize(point, vec2(1.0, 0.0));
}

float circleMap(float value) {
  float mapped = clamp(value, -1.0, 1.0);
  return 1.0 - sqrt(max(0.0, 1.0 - mapped * mapped));
}

vec3 toLinearSrgb(vec3 color) {
  vec3 low = color / 12.92;
  vec3 high = pow(max((color + 0.055) / 1.055, vec3(0.0)), vec3(2.4));
  return mix(high, low, lessThanEqual(color, vec3(0.04045)));
}

vec3 fromLinearSrgb(vec3 color) {
  vec3 low = color * 12.92;
  vec3 high = 1.055 * pow(max(color, vec3(0.0)), vec3(1.0 / 2.4)) - 0.055;
  return mix(high, low, lessThanEqual(color, vec3(0.0031308)));
}

vec4 filterLiquidGlassColor(vec4 color, float contrast, float whitePoint,
                            float chromaMultiplier, vec4 tint) {
  const vec3 rgbToY = vec3(0.2126, 0.7152, 0.0722);
  vec3 linear = toLinearSrgb(color.rgb);
  float luminance = dot(linear, rgbToY);
  color.rgb = fromLinearSrgb(
      mix(vec3(luminance), linear, chromaMultiplier));
  vec3 target = whitePoint > 0.0 ? vec3(1.0) : vec3(0.0);
  color.rgb = mix(color.rgb, target, abs(whitePoint));
  color.rgb = (color.rgb - 0.5) * (1.0 + contrast) + 0.5;
  color.rgb = mix(color.rgb, tint.rgb, tint.a);
  return color;
}

vec2 glassLightDirection(vec4 light) {
  return safeNormalize(light.xy, vec2(-0.7071, -0.7071));
}

float rimIntegral(float t, float h) {
  float u = 1.0 - sqrt(clamp(t / h, 0.0, 1.0));
  float u6 = u * u * u * u * u * u;
  return 2.0 * h * u6 * (u / 7.0 - 1.0 / 6.0);
}

float filteredRim(float signedDistance, float edgeWidth,
                  vec2 distanceGradient) {
  float h = max(edgeWidth, 0.001);
  float halfPixelWidth =
      0.5 * max(abs(distanceGradient.x) + abs(distanceGradient.y), 1e-4);
  float t0 = max(-signedDistance - halfPixelWidth, 0.0);
  float t1 = max(-signedDistance + halfPixelWidth, 0.0);
  if (t1 <= 0.0)
    return 0.0;
  if (t1 - t0 < 1e-4) {
    float u = 1.0 - sqrt(clamp(t0 / h, 0.0, 1.0));
    return u * u * u * u * u;
  }
  return (rimIntegral(t1, h) - rimIntegral(t0, h)) / (t1 - t0);
}

vec3 applyGlassLighting(vec3 color, float signedDistance, vec2 normal,
                        float edgeWidth, vec2 distanceGradient,
                        vec4 lighting, vec4 light) {
  float rim = filteredRim(signedDistance, edgeWidth, distanceGradient);
  vec2 lightDirection = glassLightDirection(light);

  float shadowFacing = max(dot(normal, -lightDirection), 0.0);
  color *= 1.0 - lighting.x * rim * shadowFacing;
  color += lighting.y * rim * (vec3(1.0) - color);

  float specular = pow(max(dot(normal, lightDirection), 0.0),
                       max(light.w, 1.0));
  color += lighting.z * rim * specular * (vec3(1.0) - color);
  return color;
}

float glassOuterShadow(float signedDistance, vec2 normal, vec4 lighting,
                       vec4 light) {
  float extent = max(light.z, 0.001);
  float falloff = 1.0 - smoothstep(0.0, extent, signedDistance);
  float direction = max(dot(normal, -glassLightDirection(light)), 0.0);
  return lighting.w * falloff * mix(0.35, 1.0, direction);
}

vec4 sampleContent(vec2 pixelCoordinate) {
  vec2 halfTexel = 0.5 / vec2(textureSize(uBackdrop, 0));
  vec2 uv = clamp(pixelCoordinate / uFramebuffer.xy, halfTexel,
                  vec2(1.0) - halfTexel);
  uv.y = 1.0 - uv.y;
  float blurMix = clamp(uDeformation.z, 0.0, 1.0);
  if (blurMix >= 0.999)
    return texture(uBackdrop, uv);
  if (blurMix <= 0.001)
    return texture(uRawBackdrop, uv);
  return mix(texture(uRawBackdrop, uv), texture(uBackdrop, uv), blurMix);
}

vec4 applyColorFilter(vec4 color) {
  color = filterLiquidGlassColor(color, uFilter.x, uFilter.y,
                                 uFilter.z, uTint);
  color.a = uFilter.w;
  return color;
}

void main() {
  vec2 size = max(uBounds.zw - uBounds.xy, vec2(1.0));
  vec2 halfSize = size * 0.5;
  vec2 centeredCoordinate = vPixelCoordinate - (uBounds.xy + halfSize);
  bool isCircle = uFramebuffer.w > 0.5;
  vec2 shapeHalfSize = jellyHalfSize(halfSize, uDeformation.xy);
  vec2 shapeCoordinate =
      jellyCoordinate(centeredCoordinate, halfSize, uDeformation.xy);
  float radius = min(radiusAt(shapeCoordinate, uRadii),
                     min(shapeHalfSize.x, shapeHalfSize.y));
  float signedDistance = isCircle
      ? sdCircle(shapeCoordinate, min(shapeHalfSize.x, shapeHalfSize.y))
      : sdRoundedRect(shapeCoordinate, shapeHalfSize, radius);
  float smoothRadius = min(max(radius * 1.5, 30.0),
                           min(shapeHalfSize.x, shapeHalfSize.y));
  vec2 shapeGradient = isCircle
      ? gradSdCircle(shapeCoordinate)
      : gradSdRoundedRect(shapeCoordinate, shapeHalfSize, smoothRadius);

  vec2 distanceGradient =
      vec2(dFdx(signedDistance), dFdy(signedDistance));
  float coverage = min(size.x, size.y) <= 128.0
                       ? pixelCoverage(signedDistance, distanceGradient)
                       : antialiasedCoverage(signedDistance);
  float shadow = uLighting.w > 0.0 && signedDistance < uLight.z
                     ? glassOuterShadow(max(signedDistance, 0.0),
                                        shapeGradient, uLighting, uLight)
                     : 0.0;
  if (coverage <= 0.0) {
    if (shadow <= 0.001)
      discard;
    outColor = vec4(0.0, 0.0, 0.0, shadow * uFilter.w);
    return;
  }

  float shadeDistance = min(signedDistance, -0.001);
  float refractionHeight = max(uRefraction.x, 0.001);
  vec4 color;
  if (-shadeDistance >= refractionHeight) {
    color = sampleContent(vPixelCoordinate);
  } else {
    float depth = 1.0 - (-shadeDistance / refractionHeight);
    float displacement = circleMap(depth) * uRefraction.y;
    vec2 depthGradient = safeNormalize(shapeCoordinate, shapeGradient);
    vec2 gradient = safeNormalize(
        shapeGradient + uRefraction.z * depthGradient, shapeGradient);
    vec2 refractedCoordinate = vPixelCoordinate + displacement * gradient;
    float dispersionIntensity =
        uRefraction.w *
        ((shapeCoordinate.x * shapeCoordinate.y) /
         max(shapeHalfSize.x * shapeHalfSize.y, 0.001));
    vec2 dispersedCoordinate =
        displacement * gradient * dispersionIntensity;

    color = vec4(0.0);
    vec4 red = sampleContent(refractedCoordinate + dispersedCoordinate);
    color.r += red.r / 3.5;
    color.a += red.a / 7.0;
    vec4 orange = sampleContent(
        refractedCoordinate + dispersedCoordinate * (2.0 / 3.0));
    color.r += orange.r / 3.5;
    color.g += orange.g / 7.0;
    color.a += orange.a / 7.0;
    vec4 yellow = sampleContent(
        refractedCoordinate + dispersedCoordinate * (1.0 / 3.0));
    color.r += yellow.r / 3.5;
    color.g += yellow.g / 3.5;
    color.a += yellow.a / 7.0;
    vec4 green = sampleContent(refractedCoordinate);
    color.g += green.g / 3.5;
    color.a += green.a / 7.0;
    vec4 cyan = sampleContent(
        refractedCoordinate - dispersedCoordinate * (1.0 / 3.0));
    color.g += cyan.g / 3.5;
    color.b += cyan.b / 3.0;
    color.a += cyan.a / 7.0;
    vec4 blue = sampleContent(
        refractedCoordinate - dispersedCoordinate * (2.0 / 3.0));
    color.b += blue.b / 3.0;
    color.a += blue.a / 7.0;
    vec4 purple = sampleContent(refractedCoordinate - dispersedCoordinate);
    color.r += purple.r / 7.0;
    color.b += purple.b / 3.0;
    color.a += purple.a / 7.0;
  }

  color = applyColorFilter(color);
  color.rgb = applyGlassLighting(color.rgb, signedDistance, shapeGradient,
                                 refractionHeight, distanceGradient,
                                 uLighting, uLight);
  float glassAlpha = color.a * coverage;
  float alpha = glassAlpha + shadow * uFilter.w * (1.0 - coverage);
  outColor = vec4(color.rgb * (glassAlpha / max(alpha, 1e-6)), alpha);
}
)GLSL";

float clampFinite(float v, float lo, float hi, float fallback) noexcept {
    return std::isfinite(v) ? std::clamp(v, lo, hi) : fallback;
}

void restoreCap(GLenum cap, bool enabled) noexcept {
    if (enabled) glEnable(cap);
    else glDisable(cap);
}

class OpenGLStateGuard final {
public:
    OpenGLStateGuard() noexcept {
        glGetIntegerv(GL_ACTIVE_TEXTURE, &activeTexture_);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &activeTextureBinding_);
        if (activeTexture_ != GL_TEXTURE0) {
            glActiveTexture(GL_TEXTURE0);
            glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture0Binding_);
            glActiveTexture(static_cast<GLenum>(activeTexture_));
        } else {
            texture0Binding_ = activeTextureBinding_;
        }
        if (activeTexture_ != GL_TEXTURE1) {
            glActiveTexture(GL_TEXTURE1);
            glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture1Binding_);
            glActiveTexture(static_cast<GLenum>(activeTexture_));
        } else {
            texture1Binding_ = activeTextureBinding_;
        }
        glGetIntegerv(GL_CURRENT_PROGRAM, &program_);
        glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &vertexArray_);
        glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &arrayBuffer_);
        glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &elementArrayBuffer_);
        glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &drawFramebuffer_);
        glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &readFramebuffer_);
        glGetIntegerv(GL_VIEWPORT, viewport_);
        glGetIntegerv(GL_SCISSOR_BOX, scissorBox_);
        glGetIntegerv(GL_BLEND_SRC_RGB, &blendSrcRgb_);
        glGetIntegerv(GL_BLEND_DST_RGB, &blendDstRgb_);
        glGetIntegerv(GL_BLEND_SRC_ALPHA, &blendSrcAlpha_);
        glGetIntegerv(GL_BLEND_DST_ALPHA, &blendDstAlpha_);
        glGetIntegerv(GL_BLEND_EQUATION_RGB, &blendEquationRgb_);
        glGetIntegerv(GL_BLEND_EQUATION_ALPHA, &blendEquationAlpha_);
        glGetBooleanv(GL_COLOR_WRITEMASK, colorMask_);
        blend_ = glIsEnabled(GL_BLEND);
        cullFace_ = glIsEnabled(GL_CULL_FACE);
        depthTest_ = glIsEnabled(GL_DEPTH_TEST);
        stencilTest_ = glIsEnabled(GL_STENCIL_TEST);
        scissorTest_ = glIsEnabled(GL_SCISSOR_TEST);
    }

    ~OpenGLStateGuard() {
        glUseProgram(static_cast<GLuint>(program_));
        glBindVertexArray(static_cast<GLuint>(vertexArray_));
        glBindBuffer(GL_ARRAY_BUFFER, static_cast<GLuint>(arrayBuffer_));
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLuint>(elementArrayBuffer_));
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(drawFramebuffer_));
        glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(readFramebuffer_));
        glViewport(viewport_[0], viewport_[1], viewport_[2], viewport_[3]);
        glScissor(scissorBox_[0], scissorBox_[1], scissorBox_[2], scissorBox_[3]);
        glBlendEquationSeparate(static_cast<GLenum>(blendEquationRgb_), static_cast<GLenum>(blendEquationAlpha_));
        glBlendFuncSeparate(static_cast<GLenum>(blendSrcRgb_), static_cast<GLenum>(blendDstRgb_),
                            static_cast<GLenum>(blendSrcAlpha_), static_cast<GLenum>(blendDstAlpha_));
        glColorMask(colorMask_[0], colorMask_[1], colorMask_[2], colorMask_[3]);
        restoreCap(GL_BLEND, blend_);
        restoreCap(GL_CULL_FACE, cullFace_);
        restoreCap(GL_DEPTH_TEST, depthTest_);
        restoreCap(GL_STENCIL_TEST, stencilTest_);
        restoreCap(GL_SCISSOR_TEST, scissorTest_);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(texture0Binding_));
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(texture1Binding_));
        glActiveTexture(static_cast<GLenum>(activeTexture_));
        glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(activeTextureBinding_));
    }

private:
    GLint activeTexture_ = GL_TEXTURE0;
    GLint activeTextureBinding_ = 0;
    GLint texture0Binding_ = 0;
    GLint texture1Binding_ = 0;
    GLint program_ = 0;
    GLint vertexArray_ = 0;
    GLint arrayBuffer_ = 0;
    GLint elementArrayBuffer_ = 0;
    GLint drawFramebuffer_ = 0;
    GLint readFramebuffer_ = 0;
    GLint viewport_[4]{};
    GLint scissorBox_[4]{};
    GLint blendSrcRgb_ = GL_ONE;
    GLint blendDstRgb_ = GL_ZERO;
    GLint blendSrcAlpha_ = GL_ONE;
    GLint blendDstAlpha_ = GL_ZERO;
    GLint blendEquationRgb_ = GL_FUNC_ADD;
    GLint blendEquationAlpha_ = GL_FUNC_ADD;
    GLboolean colorMask_[4]{GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE};
    bool blend_ = false;
    bool cullFace_ = false;
    bool depthTest_ = false;
    bool stencilTest_ = false;
    bool scissorTest_ = false;
};

struct BlurUniforms {
    GLint source = -1;
    GLint inverseSourceResolution = -1;
    GLint direction = -1;
    GLint centerWeight = -1;
    GLint pairCount = -1;
    GLint passKind = -1;
    GLint pairWeights = -1;
    GLint pairOffsets = -1;
};

struct GlassUniforms {
    GLint backdrop = -1;
    GLint rawBackdrop = -1;
    GLint bounds = -1;
    GLint radii = -1;
    GLint refraction = -1;
    GLint filter = -1;
    GLint tint = -1;
    GLint framebuffer = -1;
    GLint deformation = -1;
    GLint lighting = -1;
    GLint light = -1;
    GLint framebufferSize = -1;
};

struct Resources {
    EGLContext context = EGL_NO_CONTEXT;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t blurWidth = 0;
    uint32_t blurHeight = 0;
    GLuint captureTexture = 0;
    GLuint captureFramebuffer = 0;
    GLuint pingTexture = 0;
    GLuint pingFramebuffer = 0;
    GLuint pongTexture = 0;
    GLuint pongFramebuffer = 0;
    GLuint blurProgram = 0;
    GLuint glassProgram = 0;
    GLuint vertexArray = 0;
    BlurUniforms blur{};
    GlassUniforms glass{};
};

struct BlurPlan {
    float centerWeight = 1.0f;
    uint32_t pairCount = 0;
    std::array<float, kGaussianPairCapacity> pairWeights{};
    std::array<float, kGaussianPairCapacity> pairOffsets{};
};

struct GlassRequest {
    ImVec2 min{};
    ImVec2 max{};
    ImVec4 clipRect{};
    CornerRadii radii{};
    GlassStyle style{};
    GlassShape shape = GlassShape::RoundedRect;
    float opacity = 1.0f;
    float blurMix = 1.0f;
    ImVec2 deformation{0.0f, 0.0f};
};

GlassConfig gConfig{};
Resources gRes{};
bool gDisabled = false;
bool gLiveBackdrop = false;
bool gPrepared = false;
int gFbWidth = 0;
int gFbHeight = 0;
std::array<GlassRequest, kMaxGlassRegions> gRequests{};
size_t gRequestCount = 0;

GLuint compileShader(GLenum type, const char *source, const char *name) {
    GLuint sh = glCreateShader(type);
    glShaderSource(sh, 1, &source, nullptr);
    glCompileShader(sh);
    GLint ok = GL_FALSE;
    glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (ok == GL_TRUE) return sh;
    GLint len = 0;
    glGetShaderiv(sh, GL_INFO_LOG_LENGTH, &len);
    std::string msg(static_cast<size_t>(std::max(len, 1)), '\0');
    glGetShaderInfoLog(sh, len, nullptr, msg.data());
    LOGE("ModGlass shader compile failed (%s): %s", name, msg.c_str());
    glDeleteShader(sh);
    return 0;
}

GLuint linkProgram(const char *vertSrc, const char *fragSrc, const char *name) {
    GLuint vs = compileShader(GL_VERTEX_SHADER, vertSrc, name);
    GLuint fs = compileShader(GL_FRAGMENT_SHADER, fragSrc, name);
    if (!vs || !fs) {
        if (vs) glDeleteShader(vs);
        if (fs) glDeleteShader(fs);
        return 0;
    }
    GLuint prog = glCreateProgram();
    glAttachShader(prog, vs);
    glAttachShader(prog, fs);
    glLinkProgram(prog);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint ok = GL_FALSE;
    glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (ok == GL_TRUE) return prog;
    GLint len = 0;
    glGetProgramiv(prog, GL_INFO_LOG_LENGTH, &len);
    std::string msg(static_cast<size_t>(std::max(len, 1)), '\0');
    glGetProgramInfoLog(prog, len, nullptr, msg.data());
    LOGE("ModGlass program link failed (%s): %s", name, msg.c_str());
    glDeleteProgram(prog);
    return 0;
}

bool createTarget(uint32_t w, uint32_t h, GLuint &tex, GLuint &fbo) {
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, static_cast<GLsizei>(w), static_cast<GLsizei>(h));
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    return glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
}

void destroyResources(Resources &r) noexcept {
    if (r.blurProgram) glDeleteProgram(r.blurProgram);
    if (r.glassProgram) glDeleteProgram(r.glassProgram);
    if (r.vertexArray) glDeleteVertexArrays(1, &r.vertexArray);
    GLuint texs[] = {r.captureTexture, r.pingTexture, r.pongTexture};
    glDeleteTextures(3, texs);
    GLuint fbos[] = {r.captureFramebuffer, r.pingFramebuffer, r.pongFramebuffer};
    glDeleteFramebuffers(3, fbos);
    r = {};
}

bool ensureResources(EGLContext ctx, uint32_t w, uint32_t h) {
    if (gRes.context == ctx && gRes.width == w && gRes.height == h && gRes.glassProgram != 0)
        return true;
    if (gRes.context != EGL_NO_CONTEXT && gRes.context == ctx) {
        destroyResources(gRes);
    } else {
        gRes = {};
    }
    gDisabled = false;
    if (ctx == EGL_NO_CONTEXT || w < 2 || h < 2) return false;

    // Clear stale GL error flags before creation.
    while (glGetError() != GL_NO_ERROR) {}

    gRes.context = ctx;
    gRes.width = w;
    gRes.height = h;
    gRes.blurWidth = std::max(1u, (w + 1u) / 2u);
    gRes.blurHeight = std::max(1u, (h + 1u) / 2u);

    gRes.blurProgram = linkProgram(kFullscreenVert, kBlurFrag, "glass_blur");
    gRes.glassProgram = linkProgram(kGlassVert, kGlassFrag, "liquid_glass");
    if (!gRes.blurProgram || !gRes.glassProgram ||
        !createTarget(w, h, gRes.captureTexture, gRes.captureFramebuffer) ||
        !createTarget(gRes.blurWidth, gRes.blurHeight, gRes.pingTexture, gRes.pingFramebuffer) ||
        !createTarget(gRes.blurWidth, gRes.blurHeight, gRes.pongTexture, gRes.pongFramebuffer)) {
        LOGE("ModGlass: failed to allocate OpenGL ES 3 glass resources");
        destroyResources(gRes);
        gDisabled = true;
        return false;
    }

    glGenVertexArrays(1, &gRes.vertexArray);
    gRes.blur.source = glGetUniformLocation(gRes.blurProgram, "uSource");
    gRes.blur.inverseSourceResolution = glGetUniformLocation(gRes.blurProgram, "uInverseSourceResolution");
    gRes.blur.direction = glGetUniformLocation(gRes.blurProgram, "uDirection");
    gRes.blur.centerWeight = glGetUniformLocation(gRes.blurProgram, "uCenterWeight");
    gRes.blur.pairCount = glGetUniformLocation(gRes.blurProgram, "uPairCount");
    gRes.blur.passKind = glGetUniformLocation(gRes.blurProgram, "uPassKind");
    gRes.blur.pairWeights = glGetUniformLocation(gRes.blurProgram, "uPairWeights");
    gRes.blur.pairOffsets = glGetUniformLocation(gRes.blurProgram, "uPairOffsets");

    gRes.glass.backdrop = glGetUniformLocation(gRes.glassProgram, "uBackdrop");
    gRes.glass.rawBackdrop = glGetUniformLocation(gRes.glassProgram, "uRawBackdrop");
    gRes.glass.bounds = glGetUniformLocation(gRes.glassProgram, "uBounds");
    gRes.glass.radii = glGetUniformLocation(gRes.glassProgram, "uRadii");
    gRes.glass.refraction = glGetUniformLocation(gRes.glassProgram, "uRefraction");
    gRes.glass.filter = glGetUniformLocation(gRes.glassProgram, "uFilter");
    gRes.glass.tint = glGetUniformLocation(gRes.glassProgram, "uTint");
    gRes.glass.framebuffer = glGetUniformLocation(gRes.glassProgram, "uFramebuffer");
    gRes.glass.deformation = glGetUniformLocation(gRes.glassProgram, "uDeformation");
    gRes.glass.lighting = glGetUniformLocation(gRes.glassProgram, "uLighting");
    gRes.glass.light = glGetUniformLocation(gRes.glassProgram, "uLight");
    gRes.glass.framebufferSize = glGetUniformLocation(gRes.glassProgram, "uFramebufferSize");

    LOGI("ModGlass: initialized GLES 3 liquid glass (%ux%u, blur %ux%u)", w, h, gRes.blurWidth, gRes.blurHeight);
    return glGetError() == GL_NO_ERROR;
}

BlurPlan makeBlurPlan(float physicalRadius) noexcept {
    BlurPlan plan;
    if (!std::isfinite(physicalRadius) || physicalRadius <= 0.01f)
        return plan;
    const float sigma = std::max(0.5f, physicalRadius * 0.25f);
    const uint32_t support = std::max(1u, static_cast<uint32_t>(std::ceil(sigma * 3.0f)));
    plan.pairCount = std::min((support + 1u) / 2u, kGaussianPairCapacity);
    float norm = 1.0f;
    for (uint32_t p = 0; p < plan.pairCount; ++p) {
        const uint32_t i1 = p * 2u + 1u;
        const uint32_t i2 = i1 + 1u;
        const float w1 = std::exp(-0.5f * static_cast<float>(i1 * i1) / (sigma * sigma));
        const float w2 = i2 <= support
            ? std::exp(-0.5f * static_cast<float>(i2 * i2) / (sigma * sigma))
            : 0.0f;
        const float cw = w1 + w2;
        plan.pairWeights[p] = cw;
        plan.pairOffsets[p] = (static_cast<float>(i1) * w1 + static_cast<float>(i2) * w2) / cw;
        norm += cw * 2.0f;
    }
    plan.centerWeight = 1.0f / norm;
    for (uint32_t p = 0; p < plan.pairCount; ++p)
        plan.pairWeights[p] /= norm;
    return plan;
}

void renderBlurPass(GLuint source, GLuint fbo, uint32_t srcW, uint32_t srcH,
                    float passKind, float dirX, float dirY, const BlurPlan &plan) {
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glViewport(0, 0, static_cast<GLsizei>(gRes.blurWidth), static_cast<GLsizei>(gRes.blurHeight));
    glDisable(GL_BLEND);
    glDisable(GL_CULL_FACE);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glUseProgram(gRes.blurProgram);
    glBindVertexArray(gRes.vertexArray);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, source);
    glUniform1i(gRes.blur.source, 0);
    glUniform2f(gRes.blur.inverseSourceResolution,
                1.0f / static_cast<float>(srcW), 1.0f / static_cast<float>(srcH));
    glUniform2f(gRes.blur.direction, dirX, dirY);
    glUniform1f(gRes.blur.centerWeight, plan.centerWeight);
    glUniform1f(gRes.blur.pairCount, static_cast<float>(plan.pairCount));
    glUniform1f(gRes.blur.passKind, passKind);
    glUniform1fv(gRes.blur.pairWeights, kGaussianPairCapacity, plan.pairWeights.data());
    glUniform1fv(gRes.blur.pairOffsets, kGaussianPairCapacity, plan.pairOffsets.data());
    glDrawArrays(GL_TRIANGLES, 0, 3);
}

void RenderGlassCallback(const ImDrawList *, const ImDrawCmd *cmd) {
    if (!gPrepared || !gRes.glassProgram || !cmd || !cmd->UserCallbackData)
        return;
    const auto &req = *static_cast<const GlassRequest *>(cmd->UserCallbackData);
    const float width = req.max.x - req.min.x;
    const float height = req.max.y - req.min.y;
    if (!std::isfinite(width) || !std::isfinite(height) || width <= 0.0f || height <= 0.0f)
        return;

    const float shadowExtent = req.style.lighting.outerShadow > 0.0f
        ? clampFinite(req.style.lighting.shadowExtent, 0.0f, 32.0f, 6.0f)
        : 0.0f;
    const float drawExtent = std::max(shadowExtent, 1.0f);
    const float clipMinX = std::max({0.0f, req.min.x - drawExtent, req.clipRect.x});
    const float clipMinY = std::max({0.0f, req.min.y - drawExtent, req.clipRect.y});
    const float clipMaxX = std::min({static_cast<float>(gRes.width), req.max.x + drawExtent, req.clipRect.z});
    const float clipMaxY = std::min({static_cast<float>(gRes.height), req.max.y + drawExtent, req.clipRect.w});
    if (clipMaxX <= clipMinX || clipMaxY <= clipMinY)
        return;

    OpenGLStateGuard guard;
    glViewport(0, 0, static_cast<GLsizei>(gRes.width), static_cast<GLsizei>(gRes.height));
    glEnable(GL_SCISSOR_TEST);
    glScissor(static_cast<GLint>(std::floor(clipMinX)),
              static_cast<GLint>(std::floor(gRes.height - clipMaxY)),
              static_cast<GLsizei>(std::ceil(clipMaxX) - std::floor(clipMinX)),
              static_cast<GLsizei>(std::ceil(clipMaxY) - std::floor(clipMinY)));
    glEnable(GL_BLEND);
    glBlendEquation(GL_FUNC_ADD);
    glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glDisable(GL_CULL_FACE);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);

    glUseProgram(gRes.glassProgram);
    glBindVertexArray(gRes.vertexArray);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, gRes.pingTexture);
    glUniform1i(gRes.glass.backdrop, 0);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, gRes.captureTexture);
    glUniform1i(gRes.glass.rawBackdrop, 1);
    glUniform4f(gRes.glass.bounds, req.min.x, req.min.y, req.max.x, req.max.y);

    const float maxR = std::min(width, height) * 0.5f;
    float radii[4] = {
        clampFinite(req.radii.topLeft, 0.0f, maxR, 0.0f),
        clampFinite(req.radii.topRight, 0.0f, maxR, 0.0f),
        clampFinite(req.radii.bottomRight, 0.0f, maxR, 0.0f),
        clampFinite(req.radii.bottomLeft, 0.0f, maxR, 0.0f),
    };
    if (req.shape == GlassShape::Capsule)
        std::fill(std::begin(radii), std::end(radii), maxR);
    glUniform4fv(gRes.glass.radii, 1, radii);

    glUniform4f(gRes.glass.refraction,
                clampFinite(req.style.refractionHeight, 0.001f, std::max(0.001f, maxR), 20.0f),
                clampFinite(req.style.refractionAmount, -960.0f, 960.0f, -55.0f),
                clampFinite(req.style.depthEffect, -2.0f, 2.0f, 0.3f),
                clampFinite(req.style.chromaticAberration, 0.0f, 1.0f, 0.45f));
    glUniform4f(gRes.glass.filter,
                clampFinite(req.style.contrast, -1.0f, 1.0f, 0.0f),
                clampFinite(req.style.whitePoint, -1.0f, 1.0f, 0.0f),
                clampFinite(req.style.chromaMultiplier, 0.0f, 2.0f, 1.0f),
                clampFinite(req.opacity, 0.0f, 1.0f, 1.0f));
    glUniform4f(gRes.glass.tint,
                clampFinite(req.style.tint.x, 0.0f, 1.0f, 1.0f),
                clampFinite(req.style.tint.y, 0.0f, 1.0f, 1.0f),
                clampFinite(req.style.tint.z, 0.0f, 1.0f, 1.0f),
                clampFinite(req.style.tint.w, 0.0f, 1.0f, 0.0f));
    glUniform4f(gRes.glass.framebuffer,
                static_cast<float>(gRes.width), static_cast<float>(gRes.height),
                0.0f, req.shape == GlassShape::Circle ? 1.0f : 0.0f);
    glUniform4f(gRes.glass.deformation,
                clampFinite(req.deformation.x, -0.30f, 0.30f, 0.0f),
                clampFinite(req.deformation.y, -0.30f, 0.30f, 0.0f),
                clampFinite(req.blurMix, 0.0f, 1.0f, 1.0f), 0.0f);

    const GlassLighting &l = req.style.lighting;
    glUniform4f(gRes.glass.lighting,
                clampFinite(l.innerShadow, 0.0f, 1.0f, 0.12f),
                clampFinite(l.rimGlow, 0.0f, 1.0f, 0.22f),
                clampFinite(l.specular, 0.0f, 2.0f, 0.38f),
                clampFinite(l.outerShadow, 0.0f, 1.0f, 0.18f));
    glUniform4f(gRes.glass.light,
                clampFinite(l.lightDirection.x, -1.0f, 1.0f, -0.7071f),
                clampFinite(l.lightDirection.y, -1.0f, 1.0f, -0.7071f),
                shadowExtent,
                clampFinite(l.specularPower, 1.0f, 128.0f, 28.0f));
    glUniform2f(gRes.glass.framebufferSize,
                static_cast<float>(gRes.width), static_cast<float>(gRes.height));
    glDrawArrays(GL_TRIANGLES, 0, 6);
}

void DrawFallbackGlass(ImDrawList *dl, ImVec2 min, ImVec2 max, float radius,
                       const GlassStyle &style, GlassShape shape, float opacity) {
    const float w = max.x - min.x;
    const float h = max.y - min.y;
    const float maxR = std::min(w, h) * 0.5f;
    const float r = (shape == GlassShape::Circle || shape == GlassShape::Capsule)
        ? maxR
        : std::clamp(radius, 0.0f, maxR);
    const bool isLight = (style.whitePoint > 0.0f) || ((style.tint.x + style.tint.y + style.tint.z) > 1.8f);

    // 1. Soft outer drop shadow
    if (style.lighting.outerShadow > 0.0f) {
        const float sa = std::clamp(style.lighting.outerShadow * 0.7f * opacity, 0.0f, 0.35f);
        dl->AddRectFilled({min.x - 2.f, min.y + 1.f}, {max.x + 2.f, max.y + 4.f},
                          ImGui::GetColorU32(ImVec4(0.f, 0.f, 0.f, sa)), r + 2.f);
    }

    // 2. Translucent frosted backdrop fill
    const float fillA = std::clamp(style.tint.w * opacity, 0.0f, 0.94f);
    const ImVec4 fill = isLight
        ? ImVec4(style.tint.x * 0.98f, style.tint.y * 0.98f, style.tint.z * 0.99f, fillA)
        : ImVec4(style.tint.x * 0.85f + 0.04f, style.tint.y * 0.85f + 0.05f, style.tint.z * 0.85f + 0.07f, fillA);
    dl->AddRectFilled(min, max, ImGui::GetColorU32(fill), r);

    // 3. Top specular glass sheen (inner gradient)
    const float sheenH = std::max(8.f, h * 0.35f);
    const float sheenInset = std::min(r * 0.45f, 8.f);
    const ImU32 sheenTop = ImGui::GetColorU32(ImVec4(1.f, 1.f, 1.f, (isLight ? 0.28f : 0.14f) * opacity));
    const ImU32 sheenBot = ImGui::GetColorU32(ImVec4(1.f, 1.f, 1.f, 0.0f));
    dl->PushClipRect(min, max, true);
    dl->AddRectFilledMultiColor({min.x + sheenInset, min.y + 1.f}, {max.x - sheenInset, min.y + sheenH},
                                sheenTop, sheenTop, sheenBot, sheenBot);
    dl->PopClipRect();

    // 4. Crisp rim highlight border
    const ImVec4 rimCol = isLight
        ? ImVec4(1.f, 1.f, 1.f, 0.78f * opacity)
        : ImVec4(0.88f, 0.94f, 1.f, std::clamp((0.20f + style.lighting.rimGlow * 0.45f) * opacity, 0.15f, 0.55f));
    dl->AddRect(min, max, ImGui::GetColorU32(rimCol), r, 0, 1.25f);
}

} // namespace

GlassConfig &Config() { return gConfig; }

void BeginFrame(int fbWidth, int fbHeight, bool liveBackdrop) {
    gFbWidth = fbWidth;
    gFbHeight = fbHeight;
    gLiveBackdrop = liveBackdrop;
    gPrepared = false;
    gRequestCount = 0;
}

bool IsLiveBackdropActive() {
    return gLiveBackdrop && !gDisabled && gConfig.enabled;
}

bool HasRequests() {
    return gRequestCount > 0;
}

void AddRegion(ImDrawList *drawList, ImVec2 min, ImVec2 max, CornerRadii radii,
               const GlassStyle &style, GlassShape shape, float opacity, float blurMix,
               ImVec2 deformation) {
    if (!drawList || !gConfig.enabled || opacity <= 0.0f || max.x <= min.x || max.y <= min.y)
        return;

    if (!gLiveBackdrop || gDisabled || gRequestCount >= kMaxGlassRegions) {
        DrawFallbackGlass(drawList, min, max, radii.topLeft, style, shape, opacity);
        return;
    }

    ImVec2 cMin = drawList->GetClipRectMin();
    ImVec2 cMax = drawList->GetClipRectMax();
    if (cMax.x <= cMin.x || cMax.y <= cMin.y) {
        cMin = {0.0f, 0.0f};
        cMax = {static_cast<float>(std::max(gFbWidth, 1)), static_cast<float>(std::max(gFbHeight, 1))};
    }

    GlassRequest &req = gRequests[gRequestCount];
    req.min = min;
    req.max = max;
    req.clipRect = {cMin.x, cMin.y, cMax.x, cMax.y};
    req.radii = radii;
    req.style = style;
    req.shape = shape;
    req.opacity = opacity;
    req.blurMix = blurMix;
    req.deformation = deformation;

    drawList->AddCallback(RenderGlassCallback, &gRequests[gRequestCount]);
    drawList->AddCallback(ImDrawCallback_ResetRenderState, nullptr);
    ++gRequestCount;
}

void PrepareBackdrop(int fbWidth, int fbHeight) {
    if (!gLiveBackdrop || gDisabled || !gConfig.enabled || gRequestCount == 0)
        return;
    EGLContext ctx = eglGetCurrentContext();
    if (ctx == EGL_NO_CONTEXT || fbWidth < 2 || fbHeight < 2)
        return;

    OpenGLStateGuard guard;
    if (!ensureResources(ctx, static_cast<uint32_t>(fbWidth), static_cast<uint32_t>(fbHeight)))
        return;

    GLint srcFbo = 0;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &srcFbo);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(srcFbo));
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, gRes.captureFramebuffer);
    glBlitFramebuffer(0, 0, fbWidth, fbHeight, 0, 0, fbWidth, fbHeight, GL_COLOR_BUFFER_BIT, GL_NEAREST);

    const float radius = clampFinite(gConfig.blurRadius, 0.0f, kMaximumBlurRadius, 14.0f);
    const BlurPlan plan = makeBlurPlan(radius);
    renderBlurPass(gRes.captureTexture, gRes.pingFramebuffer, gRes.width, gRes.height, 0.0f, 0.0f, 0.0f, plan);
    renderBlurPass(gRes.pingTexture, gRes.pongFramebuffer, gRes.blurWidth, gRes.blurHeight, 1.0f, 1.0f, 0.0f, plan);
    renderBlurPass(gRes.pongTexture, gRes.pingFramebuffer, gRes.blurWidth, gRes.blurHeight, 1.0f, 0.0f, 1.0f, plan);
    gPrepared = (glGetError() == GL_NO_ERROR);
}

void EndFrame() {
    gPrepared = false;
    gRequestCount = 0;
}

void Shutdown() {
    if (gRes.context != EGL_NO_CONTEXT && gRes.context == eglGetCurrentContext()) {
        destroyResources(gRes);
    } else {
        gRes = {};
    }
    gPrepared = false;
    gDisabled = false;
    gRequestCount = 0;
}

} // namespace ModGlass
