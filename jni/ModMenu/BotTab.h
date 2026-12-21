// jni/ModMenu/BotTab.h
#pragma once

#include <cstdint>
#include <functional>
#include <string>

namespace ModBot {

void RegisterTab(const std::string &tabTitle = "Bot");
void RegisterCallback(const std::string &name, std::function<void()> fn);

void Draw();
void DrawOverlay();

void EnqueueTap(float x, float y, int holdMs = 60, float jitterPx = 0.f);
void EnqueueSwipe(float x1, float y1, float x2, float y2, int durationMs = 300, int steps = 12, float jitterPx = 0.f);
void EnqueueKey(int keyCode);
void EnqueuePointer(int pointerId, int actionKind, float x, float y);

bool GetCachedPixel(float x, float y, uint8_t &r, uint8_t &g, uint8_t &b, bool allowBlockingFetch = true);
uint32_t GetLastFrameHash(bool allowBlockingFetch = false);
void GetGameViewSize(int &w, int &h);

void Start();
void Stop();
void SetPaused(bool paused);
bool IsRunning();
bool IsPaused();

} // namespace ModBot
