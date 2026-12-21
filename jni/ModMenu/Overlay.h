// jni/ModMenu/Overlay.h
#pragma once

#include <atomic>
#include <cstdint>
#include <jni.h>
#include <string>
#include <utility>
#include <vector>

namespace ModOverlay {

struct RuntimeFlags {
    std::atomic<bool> menuOpen{false};
    std::atomic<bool> passthrough{true};
    std::atomic<int> maxFps{60};
};

RuntimeFlags &Flags();

using FrameCallback = void (*)();
using InitCallback = void (*)();

// Installs SurfaceView overlay via InMemoryDexClassLoader (returns false to fall back to EGL hook).
bool InstallSurface(JNIEnv *env, FrameCallback drawFn, InitCallback initFn = nullptr);

// Installs EGL eglSwapBuffers fallback hook when SurfaceView is disabled or unavailable.
void InstallEglHook(FrameCallback drawFn, InitCallback initFn = nullptr);

bool IsSurfaceActive();
bool DispatchActivityTouch(float x, float y, float endX, float endY, int durationMs, int moveCount);
bool DispatchActivityKey(int keyCode);
bool DispatchPointerEvent(int pointerId, int actionKind, float x, float y);
bool SampleActivityPixels(const std::vector<std::pair<float, float>> &pts,
                          std::vector<uint32_t> &outArgb, int &outW, int &outH, uint32_t &outFrameHash);
bool GetActivityViewBounds(int &x, int &y, int &w, int &h);
bool ShowTextInput(uint64_t request, const std::string &initial, bool multiline, bool secret);
bool CopyClipboard(const std::string &text);
std::string PrivateDirectory();
std::string PackageName();
void UpdatePointerGestures();

} // namespace ModOverlay
