// jni/ModMenu/BotTab.cpp
#include "BotTab.h"
#include "Keyboard.h"
#include "ModMenu.h"
#include "Overlay.h"
#include "WorkspaceUI.h"
#include "json/json.hpp"
#include "imgui/imgui.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <map>
#include <mutex>
#include <random>
#include <sstream>
#include <thread>
#include <utility>
#include <vector>

namespace ModBot {
namespace {

enum class BotActionKind : int {
    Tap = 0,
    Swipe = 1,
    Hold = 2,
    Key = 3,
    Wait = 4,
    Callback = 5,
};

const char *ActionKindName(BotActionKind k) {
    switch (k) {
    case BotActionKind::Tap: return "Tap";
    case BotActionKind::Swipe: return "Swipe";
    case BotActionKind::Hold: return "Hold";
    case BotActionKind::Key: return "Key";
    case BotActionKind::Wait: return "Wait";
    case BotActionKind::Callback: return "Callback";
    }
    return "Tap";
}

struct BotRule {
    std::string id;
    std::string name = "Rule";
    bool enabled = true;
    bool isInterrupt = false;
    bool useColorTrigger = false;
    bool invertMatch = false;
    float checkX = 0.50f;
    float checkY = 0.50f;
    int targetR = 255;
    int targetG = 255;
    int targetB = 255;
    int colorTol = 24;

    BotActionKind action = BotActionKind::Tap;
    float x = 0.50f;
    float y = 0.50f;
    float x2 = 0.50f;
    float y2 = 0.30f;
    int durationMs = 60;
    int cooldownMs = 1500;
    int keyCode = 4; // KEYCODE_BACK
    std::string callbackName;
    bool countAsRun = false;

    int hits = 0;
    long long lastFireMs = 0;
};

struct BotProfile {
    std::string name = "Resource Farm";
    int tickIntervalMs = 250;
    float jitterPx = 6.0f;
    int watchdogSec = 45;
    int watchdogKeyCode = 4; // KEYCODE_BACK
    bool showFloatingHud = true;
    std::vector<BotRule> rules;
};

struct InputCmd {
    enum class Kind { Tap, Swipe, Key, Pointer } kind = Kind::Tap;
    float x1 = 0.f, y1 = 0.f, x2 = 0.f, y2 = 0.f;
    int paramA = 60; // holdMs / durationMs / keyCode / pointerId
    int paramB = 12; // steps / actionKind
    float jitterPx = 0.f;
};

enum class PickTarget { None = 0, TapPos, SwipeEnd, CheckPoint };

struct CachedFrameState {
    int viewX = 0, viewY = 0, viewW = 0, viewH = 0;
    uint32_t frameHash = 0;
    long long updatedMs = 0;
};

struct BotHost {
    std::mutex mtx;
    BotProfile profile;
    bool loaded = false;
    int nextId = 1;
    int selectedIdx = -1;
    std::string statusText = "Idle";
    std::deque<std::string> logs;

    std::atomic<bool> running{false};
    std::atomic<bool> paused{false};
    std::atomic<int> runs{0};
    std::atomic<int> actions{0};
    std::atomic<int> watchdogFires{0};
    long long startTimeMs = 0;

    std::atomic<float> cachedDispW{1600.f};
    std::atomic<float> cachedDispH{900.f};

    CachedFrameState frameCache;
    std::mutex sampleMtx;
    int lastSampleR = 0, lastSampleG = 0, lastSampleB = 0;
    bool hasLastSample = false;
    std::string sampleNote;

    std::mutex cbMtx;
    std::map<std::string, std::function<void()>> callbacks;

    PickTarget pickTarget = PickTarget::None;
    int pickRuleIdx = -1;
    bool restoreMenuAfterPick = false;

    std::mutex inputMtx;
    std::condition_variable inputCv;
    std::deque<InputCmd> inputQueue;
    bool threadsStarted = false;

    std::mutex fsmMtx;
    std::condition_variable fsmCv;
};

BotHost &Host() {
    static BotHost h;
    return h;
}

long long NowMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

void PushLogUnlocked(BotHost &h, const std::string &line) {
    if (line.empty()) return;
    h.logs.push_back(line);
    while (h.logs.size() > 160) h.logs.pop_front();
}

void PushLog(const std::string &line) {
    auto &h = Host();
    std::lock_guard<std::mutex> lock(h.mtx);
    PushLogUnlocked(h, line);
}

std::string StoragePath() {
    std::string dir = ModOverlay::PrivateDirectory();
    if (!dir.empty()) return dir + "/bot_profile.json";
    return "/sdcard/Download/modmenu_bot_profile.json";
}

nlohmann::ordered_json RuleToJson(const BotRule &r) {
    return {
        {"id", r.id},
        {"name", r.name},
        {"enabled", r.enabled},
        {"isInterrupt", r.isInterrupt},
        {"useColorTrigger", r.useColorTrigger},
        {"invertMatch", r.invertMatch},
        {"checkX", r.checkX},
        {"checkY", r.checkY},
        {"targetR", r.targetR},
        {"targetG", r.targetG},
        {"targetB", r.targetB},
        {"colorTol", r.colorTol},
        {"action", static_cast<int>(r.action)},
        {"x", r.x},
        {"y", r.y},
        {"x2", r.x2},
        {"y2", r.y2},
        {"durationMs", r.durationMs},
        {"cooldownMs", r.cooldownMs},
        {"keyCode", r.keyCode},
        {"callbackName", r.callbackName},
        {"countAsRun", r.countAsRun},
    };
}

BotRule RuleFromJson(const nlohmann::ordered_json &j, int &nextId) {
    BotRule r;
    r.id = j.value("id", "rule_" + std::to_string(nextId++));
    r.name = j.value("name", std::string("Rule"));
    r.enabled = j.value("enabled", true);
    r.isInterrupt = j.value("isInterrupt", false);
    r.useColorTrigger = j.value("useColorTrigger", false);
    r.invertMatch = j.value("invertMatch", false);
    r.checkX = j.value("checkX", 0.50f);
    r.checkY = j.value("checkY", 0.50f);
    r.targetR = std::clamp(j.value("targetR", 255), 0, 255);
    r.targetG = std::clamp(j.value("targetG", 255), 0, 255);
    r.targetB = std::clamp(j.value("targetB", 255), 0, 255);
    r.colorTol = std::clamp(j.value("colorTol", 24), 0, 255);
    int actInt = std::clamp(j.value("action", 0), 0, 5);
    r.action = static_cast<BotActionKind>(actInt);
    r.x = j.value("x", 0.50f);
    r.y = j.value("y", 0.50f);
    r.x2 = j.value("x2", 0.50f);
    r.y2 = j.value("y2", 0.30f);
    r.durationMs = std::clamp(j.value("durationMs", 60), 0, 10000);
    r.cooldownMs = std::clamp(j.value("cooldownMs", 1500), 50, 120000);
    r.keyCode = j.value("keyCode", 4);
    r.callbackName = j.value("callbackName", std::string{});
    r.countAsRun = j.value("countAsRun", false);
    return r;
}

void ApplyTemplateUnlocked(BotHost &h, int templateId) {
    h.profile.rules.clear();
    h.nextId = 1;
    if (templateId == 0) {
        h.profile.name = "Stage Farm Loop";
        BotRule r1;
        r1.id = "rule_1"; r1.name = "Close Popup / Skip";
        r1.isInterrupt = true; r1.useColorTrigger = true;
        r1.checkX = 0.88f; r1.checkY = 0.14f;
        r1.targetR = 230; r1.targetG = 230; r1.targetB = 230; r1.colorTol = 32;
        r1.x = 0.88f; r1.y = 0.14f; r1.cooldownMs = 1500;
        h.profile.rules.push_back(std::move(r1));

        BotRule r2;
        r2.id = "rule_2"; r2.name = "Claim / Confirm";
        r2.useColorTrigger = true;
        r2.checkX = 0.50f; r2.checkY = 0.78f;
        r2.targetR = 240; r2.targetG = 190; r2.targetB = 60; r2.colorTol = 36;
        r2.x = 0.50f; r2.y = 0.78f; r2.cooldownMs = 1800; r2.countAsRun = true;
        h.profile.rules.push_back(std::move(r2));

        BotRule r3;
        r3.id = "rule_3"; r3.name = "Start / Replay Stage";
        r3.useColorTrigger = true;
        r3.checkX = 0.82f; r3.checkY = 0.84f;
        r3.targetR = 70; r3.targetG = 195; r3.targetB = 95; r3.colorTol = 36;
        r3.x = 0.82f; r3.y = 0.84f; r3.cooldownMs = 2000;
        h.profile.rules.push_back(std::move(r3));
    } else if (templateId == 1) {
        h.profile.name = "Auto-Battle + Claim";
        BotRule r1;
        r1.id = "rule_1"; r1.name = "Revive / Retry";
        r1.isInterrupt = true; r1.useColorTrigger = true;
        r1.checkX = 0.50f; r1.checkY = 0.65f;
        r1.x = 0.50f; r1.y = 0.65f; r1.cooldownMs = 2000;
        h.profile.rules.push_back(std::move(r1));

        BotRule r2;
        r2.id = "rule_2"; r2.name = "Tap Auto Button";
        r2.x = 0.90f; r2.y = 0.25f; r2.cooldownMs = 4000;
        h.profile.rules.push_back(std::move(r2));

        BotRule r3;
        r3.id = "rule_3"; r3.name = "Claim Loot";
        r3.x = 0.50f; r3.y = 0.82f; r3.cooldownMs = 2500; r3.countAsRun = true;
        h.profile.rules.push_back(std::move(r3));
    } else if (templateId == 2) {
        h.profile.name = "Simple Tap Clicker";
        BotRule r1;
        r1.id = "rule_1"; r1.name = "Primary Action Tap";
        r1.x = 0.50f; r1.y = 0.50f; r1.durationMs = 55; r1.cooldownMs = 600;
        r1.countAsRun = true;
        h.profile.rules.push_back(std::move(r1));
    } else {
        h.profile.name = "Custom C++ Hook Farm";
        BotRule r1;
        r1.id = "rule_1"; r1.name = "Trigger Hook Callback";
        r1.action = BotActionKind::Callback;
        r1.callbackName = "AutoHeal";
        r1.cooldownMs = 1000;
        r1.countAsRun = true;
        h.profile.rules.push_back(std::move(r1));
    }
    h.nextId = static_cast<int>(h.profile.rules.size()) + 1;
    h.selectedIdx = h.profile.rules.empty() ? -1 : 0;
}

void SaveUnlocked(BotHost &h) {
    nlohmann::ordered_json root = {
        {"name", h.profile.name},
        {"tickIntervalMs", h.profile.tickIntervalMs},
        {"jitterPx", h.profile.jitterPx},
        {"watchdogSec", h.profile.watchdogSec},
        {"watchdogKeyCode", h.profile.watchdogKeyCode},
        {"showFloatingHud", h.profile.showFloatingHud},
        {"rules", nlohmann::ordered_json::array()},
    };
    for (const auto &r : h.profile.rules) root["rules"].push_back(RuleToJson(r));
    std::ofstream ofs(StoragePath(), std::ios::trunc);
    if (ofs.is_open()) ofs << root.dump(2);
}

void LoadUnlocked(BotHost &h) {
    if (h.loaded) return;
    h.loaded = true;
    std::ifstream ifs(StoragePath());
    if (!ifs.is_open()) {
        ApplyTemplateUnlocked(h, 0);
        return;
    }
    try {
        std::ostringstream oss;
        oss << ifs.rdbuf();
        auto root = nlohmann::ordered_json::parse(oss.str());
        if (!root.is_object()) {
            ApplyTemplateUnlocked(h, 0);
            return;
        }
        h.profile.name = root.value("name", std::string("Resource Farm"));
        h.profile.tickIntervalMs = std::clamp(root.value("tickIntervalMs", 250), 50, 5000);
        h.profile.jitterPx = std::clamp(root.value("jitterPx", 6.0f), 0.f, 40.f);
        h.profile.watchdogSec = std::clamp(root.value("watchdogSec", 45), 0, 600);
        h.profile.watchdogKeyCode = root.value("watchdogKeyCode", 4);
        h.profile.showFloatingHud = root.value("showFloatingHud", true);
        h.profile.rules.clear();
        if (root.contains("rules") && root["rules"].is_array()) {
            for (const auto &jr : root["rules"]) {
                if (jr.is_object()) h.profile.rules.push_back(RuleFromJson(jr, h.nextId));
            }
        }
        h.selectedIdx = h.profile.rules.empty() ? -1 : 0;
    } catch (...) {
        ApplyTemplateUnlocked(h, 0);
    }
}

void ResolveViewBounds(int &ox, int &oy, int &vw, int &vh) {
    int bx = 0, by = 0, bw = 0, bh = 0;
    if (ModOverlay::GetActivityViewBounds(bx, by, bw, bh) && bw > 0 && bh > 0) {
        ox = bx; oy = by; vw = bw; vh = bh;
        auto &h = Host();
        std::lock_guard<std::mutex> lock(h.mtx);
        h.frameCache.viewX = bx; h.frameCache.viewY = by;
        h.frameCache.viewW = bw; h.frameCache.viewH = bh;
        return;
    }
    auto &h = Host();
    {
        std::lock_guard<std::mutex> lock(h.mtx);
        if (h.frameCache.viewW > 0 && h.frameCache.viewH > 0) {
            ox = h.frameCache.viewX; oy = h.frameCache.viewY;
            vw = h.frameCache.viewW; vh = h.frameCache.viewH;
            return;
        }
    }
    ox = 0; oy = 0;
    vw = std::max(1, static_cast<int>(std::lround(h.cachedDispW.load())));
    vh = std::max(1, static_cast<int>(std::lround(h.cachedDispH.load())));
}

float ApplyJitterAndClamp(float px, int origin, int extent, float jitterPx, std::mt19937 &rng) {
    if (jitterPx > 0.1f) {
        std::uniform_real_distribution<float> dist(-jitterPx, jitterPx);
        px += dist(rng);
    }
    if (extent > 2) {
        float lo = static_cast<float>(origin + 1);
        float hi = static_cast<float>(origin + extent - 2);
        px = std::clamp(px, lo, hi);
    }
    return px;
}

float ResolveCoord(float val, int origin, int extent) {
    if (val >= 0.0f && val <= 1.0f && extent > 1)
        return static_cast<float>(origin) + val * static_cast<float>(extent);
    return val;
}

void ExecuteInputCmd(const InputCmd &cmd, std::mt19937 &rng) {
    if (cmd.kind == InputCmd::Kind::Key) {
        ModOverlay::DispatchActivityKey(cmd.paramA);
        return;
    }
    if (cmd.kind == InputCmd::Kind::Pointer) {
        if (cmd.paramB == 3) {
            ModOverlay::DispatchPointerEvent(cmd.paramA, 3, 0.f, 0.f);
            return;
        }
        int ox = 0, oy = 0, vw = 1600, vh = 900;
        ResolveViewBounds(ox, oy, vw, vh);
        float px = ResolveCoord(cmd.x1, ox, vw);
        float py = ResolveCoord(cmd.y1, oy, vh);
        ModOverlay::DispatchPointerEvent(cmd.paramA, cmd.paramB, px, py);
        return;
    }

    int ox = 0, oy = 0, vw = 1600, vh = 900;
    ResolveViewBounds(ox, oy, vw, vh);
    float px1 = ApplyJitterAndClamp(ResolveCoord(cmd.x1, ox, vw), ox, vw, cmd.jitterPx, rng);
    float py1 = ApplyJitterAndClamp(ResolveCoord(cmd.y1, oy, vh), oy, vh, cmd.jitterPx, rng);

    const bool isSwipe = (cmd.kind == InputCmd::Kind::Swipe);
    float px2 = isSwipe ? ApplyJitterAndClamp(ResolveCoord(cmd.x2, ox, vw), ox, vw, cmd.jitterPx, rng) : px1;
    float py2 = isSwipe ? ApplyJitterAndClamp(ResolveCoord(cmd.y2, oy, vh), oy, vh, cmd.jitterPx, rng) : py1;

    ModOverlay::DispatchActivityTouch(
        px1, py1, px2, py2,
        isSwipe ? std::clamp(cmd.paramA, 50, 3000) : std::clamp(cmd.paramA, 0, 2000),
        isSwipe ? std::max(1, std::clamp(cmd.paramB, 2, 60) - 1) : 0);
}

void InputWorkerLoop() {
    auto &h = Host();
    std::mt19937 rng(static_cast<uint32_t>(NowMs() ^ 0x5A17B07ULL));
    while (true) {
        InputCmd cmd;
        {
            std::unique_lock<std::mutex> lock(h.inputMtx);
            h.inputCv.wait(lock, [&] { return !h.inputQueue.empty(); });
            cmd = h.inputQueue.front();
            h.inputQueue.pop_front();
        }
        ExecuteInputCmd(cmd, rng);
    }
}

void ExecuteRuleAction(const BotRule &rule, float defaultJitter, BotHost &h) {
    float jitter = defaultJitter;
    switch (rule.action) {
    case BotActionKind::Tap:
        EnqueueTap(rule.x, rule.y, std::clamp(rule.durationMs, 15, 2000), jitter);
        break;
    case BotActionKind::Swipe:
        EnqueueSwipe(rule.x, rule.y, rule.x2, rule.y2, std::clamp(rule.durationMs, 50, 3000), 12, jitter);
        break;
    case BotActionKind::Hold:
        EnqueueTap(rule.x, rule.y, std::clamp(rule.durationMs, 100, 2000), jitter);
        break;
    case BotActionKind::Key:
        EnqueueKey(rule.keyCode);
        break;
    case BotActionKind::Wait: {
        int totalMs = std::clamp(rule.durationMs, 50, 10000);
        int elapsed = 0;
        while (elapsed < totalMs && h.running.load() && !h.paused.load()) {
            int chunk = std::min(50, totalMs - elapsed);
            std::this_thread::sleep_for(std::chrono::milliseconds(chunk));
            elapsed += chunk;
        }
        break;
    }
    case BotActionKind::Callback: {
        std::function<void()> fn;
        {
            std::lock_guard<std::mutex> lock(h.cbMtx);
            auto it = h.callbacks.find(rule.callbackName);
            if (it != h.callbacks.end()) fn = it->second;
        }
        if (fn) {
            fn();
            PushLog("[cb] Fired '" + rule.callbackName + "'");
        } else {
            PushLog("[cb] Missing callback '" + rule.callbackName + "'");
        }
        break;
    }
    }
}

bool ColorMatches(int r, int g, int b, const BotRule &rule) {
    bool eq = (std::abs(r - rule.targetR) <= rule.colorTol) &&
              (std::abs(g - rule.targetG) <= rule.colorTol) &&
              (std::abs(b - rule.targetB) <= rule.colorTol);
    return rule.invertMatch ? !eq : eq;
}

void FsmWorkerLoop() {
    auto &h = Host();
    uint32_t lastHash = 0;
    long long lastHashChangeMs = NowMs();

    while (true) {
        {
            std::unique_lock<std::mutex> lock(h.fsmMtx);
            h.fsmCv.wait(lock, [&] { return h.running.load(); });
        }
        lastHash = 0;
        lastHashChangeMs = NowMs();

        while (h.running.load()) {
            long long now = NowMs();
            int tickMs = 250;
            float jitterPx = 6.f;
            int watchdogSec = 45;
            int watchdogKey = 4;
            std::vector<BotRule> snapshot;
            {
                std::lock_guard<std::mutex> lock(h.mtx);
                LoadUnlocked(h);
                tickMs = std::clamp(h.profile.tickIntervalMs, 50, 5000);
                jitterPx = h.profile.jitterPx;
                watchdogSec = h.profile.watchdogSec;
                watchdogKey = h.profile.watchdogKeyCode;
                snapshot = h.profile.rules;
            }

            if (h.paused.load()) {
                lastHashChangeMs = now;
                std::unique_lock<std::mutex> lock(h.fsmMtx);
                h.fsmCv.wait_for(lock, std::chrono::milliseconds(150),
                                 [&] { return !h.running.load() || !h.paused.load(); });
                continue;
            }

            std::vector<std::pair<float, float>> samplePts;
            std::vector<size_t> ptToRuleIdx;
            for (size_t i = 0; i < snapshot.size(); ++i) {
                if (snapshot[i].enabled && snapshot[i].useColorTrigger) {
                    ptToRuleIdx.push_back(i);
                    samplePts.emplace_back(snapshot[i].checkX, snapshot[i].checkY);
                }
            }

            std::vector<uint32_t> argb;
            int vw = 0, vh = 0;
            uint32_t frameHash = 0;
            bool sampledOk = false;
            if (!samplePts.empty() || watchdogSec > 0) {
                sampledOk = ModOverlay::SampleActivityPixels(samplePts, argb, vw, vh, frameHash);
                if (sampledOk) {
                    std::lock_guard<std::mutex> lock(h.mtx);
                    if (vw > 0 && vh > 0) {
                        h.frameCache.viewW = vw;
                        h.frameCache.viewH = vh;
                    }
                    h.frameCache.frameHash = frameHash;
                    h.frameCache.updatedMs = now;
                }
            }

            std::vector<bool> ruleMatches(snapshot.size(), true);
            if (!samplePts.empty()) {
                if (!sampledOk || argb.size() < samplePts.size()) {
                    for (size_t idx : ptToRuleIdx) ruleMatches[idx] = false;
                } else {
                    for (size_t j = 0; j < ptToRuleIdx.size(); ++j) {
                        uint32_t c = argb[j];
                        int r = static_cast<int>((c >> 16) & 0xFF);
                        int g = static_cast<int>((c >> 8) & 0xFF);
                        int b = static_cast<int>(c & 0xFF);
                        ruleMatches[ptToRuleIdx[j]] = ColorMatches(r, g, b, snapshot[ptToRuleIdx[j]]);
                    }
                }
            }

            int chosenIdx = -1;
            for (int pass = 0; pass < 2 && chosenIdx < 0; ++pass) {
                const bool wantInterrupt = (pass == 0);
                for (size_t i = 0; i < snapshot.size(); ++i) {
                    const auto &r = snapshot[i];
                    if (!r.enabled || r.isInterrupt != wantInterrupt) continue;
                    if (!ruleMatches[i]) continue;
                    if (now - r.lastFireMs < r.cooldownMs) continue;
                    chosenIdx = static_cast<int>(i);
                    break;
                }
            }

            if (chosenIdx >= 0) {
                BotRule fired = snapshot[static_cast<size_t>(chosenIdx)];
                {
                    std::lock_guard<std::mutex> lock(h.mtx);
                    if (chosenIdx < static_cast<int>(h.profile.rules.size()) &&
                        h.profile.rules[chosenIdx].id == fired.id) {
                        h.profile.rules[chosenIdx].hits++;
                        h.profile.rules[chosenIdx].lastFireMs = now;
                    }
                    h.statusText = (fired.isInterrupt ? "[INT] " : "") + fired.name;
                    PushLogUnlocked(h, std::string(fired.isInterrupt ? "[int] " : "[act] ") + fired.name);
                }
                ExecuteRuleAction(fired, jitterPx, h);
                h.actions.fetch_add(1);
                if (fired.countAsRun) h.runs.fetch_add(1);
                lastHashChangeMs = NowMs();
            } else if (watchdogSec > 0 && sampledOk && frameHash != 0) {
                if (frameHash != lastHash) {
                    lastHash = frameHash;
                    lastHashChangeMs = now;
                } else if (now - lastHashChangeMs >= static_cast<long long>(watchdogSec) * 1000LL) {
                    h.watchdogFires.fetch_add(1);
                    lastHashChangeMs = now;
                    {
                        std::lock_guard<std::mutex> lock(h.mtx);
                        h.statusText = "Watchdog recovery";
                        PushLogUnlocked(h, "[watchdog] Screen static " + std::to_string(watchdogSec) + "s -> key " + std::to_string(watchdogKey));
                    }
                    EnqueueKey(watchdogKey);
                }
            }

            std::unique_lock<std::mutex> lock(h.fsmMtx);
            h.fsmCv.wait_for(lock, std::chrono::milliseconds(tickMs), [&] { return !h.running.load(); });
        }

        {
            std::lock_guard<std::mutex> lock(h.mtx);
            h.statusText = "Idle";
        }
    }
}

void EnsureThreadsStarted() {
    auto &h = Host();
    bool startNow = false;
    {
        std::lock_guard<std::mutex> lock(h.inputMtx);
        if (!h.threadsStarted) {
            h.threadsStarted = true;
            startNow = true;
        }
    }
    if (startNow) {
        std::thread(InputWorkerLoop).detach();
        std::thread(FsmWorkerLoop).detach();
    }
}

void TriggerAsyncSample(float nx, float ny, bool assignToRule, int ruleIdx, bool assignCheckPoint) {
    std::thread([nx, ny, assignToRule, ruleIdx, assignCheckPoint]() {
        uint8_t r = 0, g = 0, b = 0;
        bool ok = GetCachedPixel(nx, ny, r, g, b, true);
        auto &h = Host();
        std::lock_guard<std::mutex> sl(h.sampleMtx);
        if (ok) {
            h.lastSampleR = r;
            h.lastSampleG = g;
            h.lastSampleB = b;
            h.hasLastSample = true;
            char buf[96];
            std::snprintf(buf, sizeof(buf), "Sampled RGB(%d, %d, %d) at (%.3f, %.3f)", r, g, b, nx, ny);
            h.sampleNote = buf;
            if (assignToRule && assignCheckPoint) {
                std::lock_guard<std::mutex> lk(h.mtx);
                if (ruleIdx >= 0 && ruleIdx < static_cast<int>(h.profile.rules.size())) {
                    auto &rule = h.profile.rules[ruleIdx];
                    rule.checkX = nx;
                    rule.checkY = ny;
                    rule.targetR = r;
                    rule.targetG = g;
                    rule.targetB = b;
                    rule.useColorTrigger = true;
                    SaveUnlocked(h);
                }
            }
        } else {
            h.sampleNote = "Sample unavailable (game window unfocused or FLAG_SECURE)";
        }
    }).detach();
}

} // namespace

void RegisterTab(const std::string &tabTitle) {
    ModMenu::CustomTab(tabTitle, WorkspaceUI::Icon::Bot, Draw);
    ModMenu::OnOverlayDraw([](ImDrawList *, ImVec2) { DrawOverlay(); });
}

void RegisterCallback(const std::string &name, std::function<void()> fn) {
    auto &h = Host();
    std::lock_guard<std::mutex> lock(h.cbMtx);
    if (fn) h.callbacks[name] = std::move(fn);
    else h.callbacks.erase(name);
}

void EnqueueTap(float x, float y, int holdMs, float jitterPx) {
    EnsureThreadsStarted();
    auto &h = Host();
    {
        std::lock_guard<std::mutex> lock(h.inputMtx);
        if (h.inputQueue.size() >= 256) h.inputQueue.pop_front();
        InputCmd c;
        c.kind = InputCmd::Kind::Tap;
        c.x1 = x; c.y1 = y;
        c.paramA = std::clamp(holdMs, 0, 2000);
        c.jitterPx = std::max(0.f, jitterPx);
        h.inputQueue.push_back(c);
    }
    h.inputCv.notify_one();
}

void EnqueueSwipe(float x1, float y1, float x2, float y2, int durationMs, int steps, float jitterPx) {
    EnsureThreadsStarted();
    auto &h = Host();
    {
        std::lock_guard<std::mutex> lock(h.inputMtx);
        if (h.inputQueue.size() >= 256) h.inputQueue.pop_front();
        InputCmd c;
        c.kind = InputCmd::Kind::Swipe;
        c.x1 = x1; c.y1 = y1; c.x2 = x2; c.y2 = y2;
        c.paramA = std::clamp(durationMs, 50, 3000);
        c.paramB = std::clamp(steps, 2, 60);
        c.jitterPx = std::max(0.f, jitterPx);
        h.inputQueue.push_back(c);
    }
    h.inputCv.notify_one();
}

void EnqueueKey(int keyCode) {
    EnsureThreadsStarted();
    auto &h = Host();
    {
        std::lock_guard<std::mutex> lock(h.inputMtx);
        if (h.inputQueue.size() >= 256) h.inputQueue.pop_front();
        InputCmd c;
        c.kind = InputCmd::Kind::Key;
        c.paramA = keyCode;
        h.inputQueue.push_back(c);
    }
    h.inputCv.notify_one();
}

void EnqueuePointer(int pointerId, int actionKind, float x, float y) {
    EnsureThreadsStarted();
    auto &h = Host();
    {
        std::lock_guard<std::mutex> lock(h.inputMtx);
        if (h.inputQueue.size() >= 256) h.inputQueue.pop_front();
        InputCmd c;
        c.kind = InputCmd::Kind::Pointer;
        c.x1 = x; c.y1 = y;
        c.paramA = pointerId;
        c.paramB = actionKind;
        h.inputQueue.push_back(c);
    }
    h.inputCv.notify_one();
}

bool GetCachedPixel(float x, float y, uint8_t &r, uint8_t &g, uint8_t &b, bool allowBlockingFetch) {
    if (!allowBlockingFetch) return false;
    std::vector<uint32_t> argb;
    int vw = 0, vh = 0;
    uint32_t hash = 0;
    if (!ModOverlay::SampleActivityPixels({{x, y}}, argb, vw, vh, hash) || argb.empty())
        return false;
    auto &h = Host();
    {
        std::lock_guard<std::mutex> lock(h.mtx);
        if (vw > 0 && vh > 0) {
            h.frameCache.viewW = vw;
            h.frameCache.viewH = vh;
        }
        h.frameCache.frameHash = hash;
        h.frameCache.updatedMs = NowMs();
    }
    uint32_t c = argb[0];
    r = static_cast<uint8_t>((c >> 16) & 0xFF);
    g = static_cast<uint8_t>((c >> 8) & 0xFF);
    b = static_cast<uint8_t>(c & 0xFF);
    return true;
}

uint32_t GetLastFrameHash(bool allowBlockingFetch) {
    auto &h = Host();
    if (allowBlockingFetch) {
        std::vector<uint32_t> argb;
        int vw = 0, vh = 0;
        uint32_t hash = 0;
        if (ModOverlay::SampleActivityPixels({}, argb, vw, vh, hash)) {
            std::lock_guard<std::mutex> lock(h.mtx);
            if (vw > 0 && vh > 0) { h.frameCache.viewW = vw; h.frameCache.viewH = vh; }
            h.frameCache.frameHash = hash;
            h.frameCache.updatedMs = NowMs();
            return hash;
        }
    }
    std::lock_guard<std::mutex> lock(h.mtx);
    return h.frameCache.frameHash;
}

void GetGameViewSize(int &w, int &hOut) {
    auto &h = Host();
    {
        std::lock_guard<std::mutex> lock(h.mtx);
        if (h.frameCache.viewW > 0 && h.frameCache.viewH > 0) {
            w = h.frameCache.viewW;
            hOut = h.frameCache.viewH;
            return;
        }
    }
    w = std::max(1, static_cast<int>(std::lround(h.cachedDispW.load())));
    hOut = std::max(1, static_cast<int>(std::lround(h.cachedDispH.load())));
}

void Start() {
    EnsureThreadsStarted();
    auto &h = Host();
    {
        std::lock_guard<std::mutex> lock(h.mtx);
        LoadUnlocked(h);
        h.runs = 0;
        h.actions = 0;
        h.watchdogFires = 0;
        h.startTimeMs = NowMs();
        h.statusText = "Running";
        for (auto &r : h.profile.rules) { r.hits = 0; r.lastFireMs = 0; }
        PushLogUnlocked(h, "[bot] Started: " + h.profile.name);
    }
    h.paused = false;
    h.running = true;
    h.fsmCv.notify_all();
}

void Stop() {
    auto &h = Host();
    h.running = false;
    h.paused = false;
    h.fsmCv.notify_all();
    {
        std::lock_guard<std::mutex> lock(h.inputMtx);
        h.inputQueue.clear();
    }
    EnqueuePointer(0, 3, 0.f, 0.f);
    PushLog("[bot] Stopped.");
}

void SetPaused(bool p) {
    auto &h = Host();
    h.paused = p;
    h.fsmCv.notify_all();
    {
        std::lock_guard<std::mutex> lock(h.mtx);
        if (h.running.load()) h.statusText = p ? "Paused" : "Running";
    }
    PushLog(p ? "[bot] Paused." : "[bot] Resumed.");
}

bool IsRunning() { return Host().running.load(); }
bool IsPaused() { return Host().paused.load(); }

void DrawOverlay() {
    auto &h = Host();
    ImGuiIO &io = ImGui::GetIO();
    if (io.DisplaySize.x > 1.f && io.DisplaySize.y > 1.f) {
        h.cachedDispW = io.DisplaySize.x;
        h.cachedDispH = io.DisplaySize.y;
    }

    PickTarget pick = PickTarget::None;
    int pickIdx = -1;
    bool showHud = false;
    bool isRunning = h.running.load();
    bool isPaused = h.paused.load();
    int runs = h.runs.load();
    std::string status;
    std::string pickRuleName;

    {
        std::lock_guard<std::mutex> lock(h.mtx);
        LoadUnlocked(h);
        pick = h.pickTarget;
        pickIdx = h.pickRuleIdx;
        showHud = h.profile.showFloatingHud;
        status = h.statusText;
        if (pickIdx >= 0 && pickIdx < static_cast<int>(h.profile.rules.size()))
            pickRuleName = h.profile.rules[pickIdx].name;
    }

    if (pick != PickTarget::None) {
        const ImVec2 disp = io.DisplaySize;
        ImGui::SetNextWindowPos({0.f, 0.f});
        ImGui::SetNextWindowSize(disp);
        ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.f, 0.f, 0.f, 0.12f));
        ImGui::Begin("##ModBotPickerOverlay", nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                         ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus);

        float bannerW = std::min(disp.x - 32.f, ImGui::GetFontSize() * 34.f);
        ImGui::SetCursorPos({(disp.x - bannerW) * 0.5f, 18.f});
        ImGui::BeginChild("##ModBotPickerBanner", {bannerW, ImGui::GetFrameHeight() * 1.9f}, ImGuiChildFlags_Border);
        const char *modeLabel = (pick == PickTarget::TapPos) ? "Tap Point"
                              : (pick == PickTarget::SwipeEnd) ? "Swipe End Point"
                                                               : "Check Point + Color";
        ImGui::Text("Pick %s for '%s' - tap anywhere on game screen", modeLabel, pickRuleName.c_str());
        ImGui::SameLine();
        bool cancelled = ImGui::Button("Cancel");
        bool bannerHovered = ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
        ImGui::EndChild();

        if (io.MousePos.x >= 0.f && io.MousePos.y >= 0.f) {
            auto *dl = ImGui::GetWindowDrawList();
            ImU32 col = IM_COL32(80, 220, 255, 200);
            dl->AddCircle(io.MousePos, 18.f, col, 20, 2.f);
            dl->AddLine({io.MousePos.x - 26.f, io.MousePos.y}, {io.MousePos.x + 26.f, io.MousePos.y}, col, 1.5f);
            dl->AddLine({io.MousePos.x, io.MousePos.y - 26.f}, {io.MousePos.x, io.MousePos.y + 26.f}, col, 1.5f);
        }

        bool tappedScreen = !cancelled && !bannerHovered &&
                            ImGui::IsWindowHovered() && ImGui::IsMouseReleased(ImGuiMouseButton_Left);
        ImVec2 tapPos = io.MousePos;
        ImGui::End();
        ImGui::PopStyleColor();

        if (cancelled) {
            bool restore = false;
            {
                std::lock_guard<std::mutex> lock(h.mtx);
                h.pickTarget = PickTarget::None;
                h.pickRuleIdx = -1;
                restore = h.restoreMenuAfterPick;
                h.restoreMenuAfterPick = false;
            }
            if (restore) ModOverlay::Flags().menuOpen.store(true, std::memory_order_release);
        } else if (tappedScreen && disp.x > 1.f && disp.y > 1.f) {
            float nx = std::clamp(tapPos.x / disp.x, 0.f, 1.f);
            float ny = std::clamp(tapPos.y / disp.y, 0.f, 1.f);
            bool restore = false;
            {
                std::lock_guard<std::mutex> lock(h.mtx);
                if (pickIdx >= 0 && pickIdx < static_cast<int>(h.profile.rules.size())) {
                    auto &rule = h.profile.rules[pickIdx];
                    if (pick == PickTarget::TapPos) { rule.x = nx; rule.y = ny; }
                    else if (pick == PickTarget::SwipeEnd) { rule.x2 = nx; rule.y2 = ny; }
                    else if (pick == PickTarget::CheckPoint) { rule.checkX = nx; rule.checkY = ny; }
                    SaveUnlocked(h);
                }
                h.pickTarget = PickTarget::None;
                h.pickRuleIdx = -1;
                restore = h.restoreMenuAfterPick;
                h.restoreMenuAfterPick = false;
            }
            TriggerAsyncSample(nx, ny, true, pickIdx, pick == PickTarget::CheckPoint);
            if (restore) ModOverlay::Flags().menuOpen.store(true, std::memory_order_release);
        }
        return;
    }

    if (showHud && (!ModOverlay::Flags().menuOpen.load() || isRunning)) {
        ImGui::SetNextWindowPos({24.f, 92.f}, ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowBgAlpha(0.86f);
        ImGui::Begin("Bot HUD##ModBotFloatingPill", nullptr,
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoResize);
        const auto &c = WorkspaceUI::Colors();
        ImVec4 dotCol = !isRunning ? c.dim : (isPaused ? c.warn : c.ok);
        ImGui::TextColored(dotCol, "%s", !isRunning ? "BOT IDLE" : (isPaused ? "BOT PAUSED" : "BOT RUNNING"));
        ImGui::SameLine();
        ImGui::Text("| Runs %d | %s", runs, status.c_str());

        if (!isRunning) {
            WorkspaceUI::PushProminentButton();
            if (ImGui::SmallButton("Start")) Start();
            WorkspaceUI::PopProminentButton();
        } else {
            if (ImGui::SmallButton(isPaused ? "Resume" : "Pause")) SetPaused(!isPaused);
            ImGui::SameLine();
            WorkspaceUI::PushDestructiveButton();
            if (ImGui::SmallButton("Stop")) Stop();
            WorkspaceUI::PopDestructiveButton();
        }
        ImGui::End();
    }
}

void Draw() {
    auto &h = Host();
    EnsureThreadsStarted();
    ImGuiIO &io = ImGui::GetIO();
    if (io.DisplaySize.x > 1.f && io.DisplaySize.y > 1.f) {
        h.cachedDispW = io.DisplaySize.x;
        h.cachedDispH = io.DisplaySize.y;
    }

    {
        std::lock_guard<std::mutex> lock(h.mtx);
        LoadUnlocked(h);
    }

    const bool running = h.running.load();
    const bool paused = h.paused.load();
    const int runs = h.runs.load();
    const int actions = h.actions.load();
    const int wdFires = h.watchdogFires.load();

    double runsPerHr = 0.0;
    std::string profileName;
    int tickMs = 250;
    float jitterPx = 6.f;
    int wdSec = 45;
    bool showHud = true;
    int selectedIdx = -1;
    std::string statusText;
    uint32_t frameHash = 0;
    int viewW = 0, viewH = 0;

    {
        std::lock_guard<std::mutex> lock(h.mtx);
        profileName = h.profile.name;
        tickMs = h.profile.tickIntervalMs;
        jitterPx = h.profile.jitterPx;
        wdSec = h.profile.watchdogSec;
        showHud = h.profile.showFloatingHud;
        selectedIdx = h.selectedIdx;
        statusText = h.statusText;
        frameHash = h.frameCache.frameHash;
        viewW = h.frameCache.viewW;
        viewH = h.frameCache.viewH;
        if (running && h.startTimeMs > 0) {
            double hrs = static_cast<double>(std::max<long long>(1000, NowMs() - h.startTimeMs)) / 3600000.0;
            runsPerHr = static_cast<double>(runs) / hrs;
        }
    }

    WorkspaceUI::BeginCard("BotHeader", {0, 0}, 0, ImGuiChildFlags_AutoResizeY);
    WorkspaceUI::Heading("BOT AUTOMATION", "Universal resource-farming FSM across all Android engines");
    WorkspaceUI::StatusChip(
        !running ? "IDLE" : (paused ? "PAUSED" : statusText.c_str()),
        !running ? WorkspaceUI::ChipTone::Neutral : (paused ? WorkspaceUI::ChipTone::Warn : WorkspaceUI::ChipTone::Ok));
    ImGui::SameLine();

    if (!running) {
        WorkspaceUI::PushProminentButton();
        if (ImGui::Button("Start Bot")) Start();
        WorkspaceUI::PopProminentButton();
    } else {
        if (ImGui::Button(paused ? "Resume" : "Pause")) SetPaused(!paused);
        ImGui::SameLine();
        WorkspaceUI::PushDestructiveButton();
        if (ImGui::Button("Stop Bot")) Stop();
        WorkspaceUI::PopDestructiveButton();
    }

    ImGui::SameLine();
    static int tmplIdx = 0;
    static const char *kTemplates[] = {"Stage Farm Loop", "Auto-Battle + Claim", "Simple Tap Clicker", "Custom C++ Hook Farm"};
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 11.f);
    ImGui::Combo("##ModBotTemplates", &tmplIdx, kTemplates, 4);
    ImGui::SameLine();
    if (ImGui::Button("Load Template") && !running) {
        std::lock_guard<std::mutex> lock(h.mtx);
        ApplyTemplateUnlocked(h, tmplIdx);
        SaveUnlocked(h);
        PushLogUnlocked(h, std::string("[bot] Loaded template: ") + kTemplates[tmplIdx]);
    }
    ImGui::SameLine();
    if (ImGui::Button("Save")) {
        std::lock_guard<std::mutex> lock(h.mtx);
        SaveUnlocked(h);
        PushLogUnlocked(h, "[bot] Profile saved.");
    }

    char bufRuns[32], bufRate[32], bufActs[32], bufView[48];
    std::snprintf(bufRuns, sizeof(bufRuns), "%d", runs);
    std::snprintf(bufRate, sizeof(bufRate), "%.1f", runsPerHr);
    std::snprintf(bufActs, sizeof(bufActs), "%d (%d wd)", actions, wdFires);
    std::snprintf(bufView, sizeof(bufView), "%dx%d", viewW > 0 ? viewW : static_cast<int>(h.cachedDispW.load()),
                  viewH > 0 ? viewH : static_cast<int>(h.cachedDispH.load()));
    if (ImGui::BeginTable("ModBotStats", 4, ImGuiTableFlags_SizingStretchSame)) {
        ImGui::TableNextColumn(); WorkspaceUI::StatTile("stRuns", bufRuns, "Runs");
        ImGui::TableNextColumn(); WorkspaceUI::StatTile("stRate", bufRate, "Runs / hr");
        ImGui::TableNextColumn(); WorkspaceUI::StatTile("stActs", bufActs, "Actions");
        ImGui::TableNextColumn(); WorkspaceUI::StatTile("stView", bufView, "View px");
        ImGui::EndTable();
    }
    WorkspaceUI::EndCard();

    const float availW = ImGui::GetContentRegionAvail().x;
    const bool split = WorkspaceUI::UseSplit(availW);
    const float leftW = split ? availW * 0.40f : availW;
    const float listH = split ? std::max(ImGui::GetFontSize() * 12.f, ImGui::GetContentRegionAvail().y - ImGui::GetFontSize() * 11.f)
                              : ImGui::GetFontSize() * 11.f;

    WorkspaceUI::BeginCard("BotLeftPane", {leftW, split ? ImGui::GetContentRegionAvail().y : 0.f}, 0,
                           split ? 0 : ImGuiChildFlags_AutoResizeY);
    WorkspaceUI::SectionLabel("BOT SETTINGS");
    bool cfgChanged = false;
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12.f);
    if (ModKeyboard::InputString("Profile", "Resource Farm", profileName)) {
        std::lock_guard<std::mutex> lock(h.mtx);
        h.profile.name = profileName;
        cfgChanged = true;
    }
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 6.5f);
    if (ModKeyboard::InputInt("Tick (ms)", &tickMs, 50, 5000)) {
        std::lock_guard<std::mutex> lock(h.mtx);
        h.profile.tickIntervalMs = tickMs;
        cfgChanged = true;
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 5.5f);
    if (ImGui::SliderFloat("Jitter px", &jitterPx, 0.f, 30.f, "%.0f")) {
        std::lock_guard<std::mutex> lock(h.mtx);
        h.profile.jitterPx = jitterPx;
        cfgChanged = true;
    }
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 6.5f);
    if (ModKeyboard::InputInt("Watchdog (s)", &wdSec, 0, 600)) {
        std::lock_guard<std::mutex> lock(h.mtx);
        h.profile.watchdogSec = wdSec;
        cfgChanged = true;
    }
    ImGui::SameLine();
    if (WorkspaceUI::ToggleSwitch("swModBotHud", "Floating HUD", &showHud)) {
        std::lock_guard<std::mutex> lock(h.mtx);
        h.profile.showFloatingHud = showHud;
        cfgChanged = true;
    }
    if (cfgChanged) {
        std::lock_guard<std::mutex> lock(h.mtx);
        SaveUnlocked(h);
    }

    ImGui::Separator();
    WorkspaceUI::SectionLabel("RULES (INTERRUPTS FIRST)");
    if (ImGui::SmallButton("+ Add Rule")) {
        std::lock_guard<std::mutex> lock(h.mtx);
        BotRule nr;
        nr.id = "rule_" + std::to_string(h.nextId++);
        nr.name = "Step " + std::to_string(h.profile.rules.size() + 1);
        h.profile.rules.push_back(std::move(nr));
        h.selectedIdx = static_cast<int>(h.profile.rules.size()) - 1;
        SaveUnlocked(h);
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Up") && selectedIdx > 0) {
        std::lock_guard<std::mutex> lock(h.mtx);
        if (selectedIdx < static_cast<int>(h.profile.rules.size())) {
            std::swap(h.profile.rules[selectedIdx], h.profile.rules[selectedIdx - 1]);
            h.selectedIdx = selectedIdx - 1;
            SaveUnlocked(h);
        }
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Down")) {
        std::lock_guard<std::mutex> lock(h.mtx);
        if (selectedIdx >= 0 && selectedIdx + 1 < static_cast<int>(h.profile.rules.size())) {
            std::swap(h.profile.rules[selectedIdx], h.profile.rules[selectedIdx + 1]);
            h.selectedIdx = selectedIdx + 1;
            SaveUnlocked(h);
        }
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Delete")) {
        std::lock_guard<std::mutex> lock(h.mtx);
        if (selectedIdx >= 0 && selectedIdx < static_cast<int>(h.profile.rules.size())) {
            h.profile.rules.erase(h.profile.rules.begin() + selectedIdx);
            if (h.profile.rules.empty()) h.selectedIdx = -1;
            else h.selectedIdx = std::min(selectedIdx, static_cast<int>(h.profile.rules.size()) - 1);
            SaveUnlocked(h);
        }
    }

    ImGui::BeginChild("##ModBotRuleList", {0, split ? std::max(120.f, listH) : 140.f}, ImGuiChildFlags_Border);
    {
        std::lock_guard<std::mutex> lock(h.mtx);
        for (int i = 0; i < static_cast<int>(h.profile.rules.size()); ++i) {
            const auto &r = h.profile.rules[i];
            ImGui::PushID(i);
            char rowLbl[192];
            std::snprintf(rowLbl, sizeof(rowLbl), "%s%s[%s] %s (%dx)",
                          r.enabled ? "" : "[OFF] ",
                          r.isInterrupt ? "! " : "",
                          ActionKindName(r.action),
                          r.name.c_str(),
                          r.hits);
            if (ImGui::Selectable(rowLbl, h.selectedIdx == i))
                h.selectedIdx = i;
            ImGui::PopID();
        }
    }
    ImGui::EndChild();
    WorkspaceUI::EndCard();

    if (split) ImGui::SameLine();

    WorkspaceUI::BeginCard("BotRightPane", {0, split ? ImGui::GetContentRegionAvail().y : 0.f}, 0,
                           split ? 0 : ImGuiChildFlags_AutoResizeY);
    BotRule ed;
    bool hasEd = false;
    {
        std::lock_guard<std::mutex> lock(h.mtx);
        if (h.selectedIdx >= 0 && h.selectedIdx < static_cast<int>(h.profile.rules.size())) {
            ed = h.profile.rules[h.selectedIdx];
            selectedIdx = h.selectedIdx;
            hasEd = true;
        }
    }

    if (hasEd) {
        WorkspaceUI::SectionLabel("RULE INSPECTOR");
        bool ruleChanged = false;
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14.f);
        if (ModKeyboard::InputString("Rule Name", "Step", ed.name)) ruleChanged = true;
        ImGui::SameLine();
        if (ImGui::Button("Test Rule")) {
            PushLog("[test] Running '" + ed.name + "'");
            ExecuteRuleAction(ed, jitterPx, h);
        }

        if (ImGui::Checkbox("Enabled", &ed.enabled)) ruleChanged = true;
        ImGui::SameLine();
        if (ImGui::Checkbox("Interrupt (top priority)", &ed.isInterrupt)) ruleChanged = true;
        ImGui::SameLine();
        if (ImGui::Checkbox("Count as Run", &ed.countAsRun)) ruleChanged = true;

        int actIdx = static_cast<int>(ed.action);
        static const char *kActions[] = {"Tap", "Swipe", "Hold", "Key", "Wait", "Callback"};
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 9.f);
        if (ImGui::Combo("Action", &actIdx, kActions, 6)) {
            ed.action = static_cast<BotActionKind>(actIdx);
            ruleChanged = true;
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 6.5f);
        if (ModKeyboard::InputInt("Cooldown ms", &ed.cooldownMs, 50, 120000)) ruleChanged = true;

        if (ed.action == BotActionKind::Tap || ed.action == BotActionKind::Swipe || ed.action == BotActionKind::Hold) {
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 5.5f);
            if (ImGui::InputFloat("X", &ed.x, 0.f, 0.f, "%.3f")) ruleChanged = true;
            ImGui::SameLine();
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 5.5f);
            if (ImGui::InputFloat("Y", &ed.y, 0.f, 0.f, "%.3f")) ruleChanged = true;
            ImGui::SameLine();
            if (ImGui::Button("Pick Tap")) {
                std::lock_guard<std::mutex> lock(h.mtx);
                h.pickTarget = PickTarget::TapPos;
                h.pickRuleIdx = selectedIdx;
                h.restoreMenuAfterPick = ModOverlay::Flags().menuOpen.load();
                ModOverlay::Flags().menuOpen.store(false, std::memory_order_release);
            }
            if (ed.action == BotActionKind::Swipe) {
                ImGui::SetNextItemWidth(ImGui::GetFontSize() * 5.5f);
                if (ImGui::InputFloat("X2", &ed.x2, 0.f, 0.f, "%.3f")) ruleChanged = true;
                ImGui::SameLine();
                ImGui::SetNextItemWidth(ImGui::GetFontSize() * 5.5f);
                if (ImGui::InputFloat("Y2", &ed.y2, 0.f, 0.f, "%.3f")) ruleChanged = true;
                ImGui::SameLine();
                if (ImGui::Button("Pick End")) {
                    std::lock_guard<std::mutex> lock(h.mtx);
                    h.pickTarget = PickTarget::SwipeEnd;
                    h.pickRuleIdx = selectedIdx;
                    h.restoreMenuAfterPick = ModOverlay::Flags().menuOpen.load();
                    ModOverlay::Flags().menuOpen.store(false, std::memory_order_release);
                }
            }
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 6.5f);
            if (ModKeyboard::InputInt(ed.action == BotActionKind::Swipe ? "Duration ms" : "Hold ms",
                                      &ed.durationMs, 15, 10000))
                ruleChanged = true;
        } else if (ed.action == BotActionKind::Key) {
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 6.5f);
            if (ModKeyboard::InputInt("Android KeyCode", &ed.keyCode, 1, 300)) ruleChanged = true;
            ImGui::SameLine();
            ImGui::TextDisabled("(4=BACK, 66=ENTER)");
        } else if (ed.action == BotActionKind::Wait) {
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 6.5f);
            if (ModKeyboard::InputInt("Wait ms", &ed.durationMs, 50, 10000)) ruleChanged = true;
        } else if (ed.action == BotActionKind::Callback) {
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14.f);
            if (ModKeyboard::InputString("Callback Name", "AutoHeal", ed.callbackName)) ruleChanged = true;
        }

        ImGui::Separator();
        WorkspaceUI::SectionLabel("PIXEL / COLOR TRIGGER (OPTIONAL)");
        if (ImGui::Checkbox("Require pixel match", &ed.useColorTrigger)) ruleChanged = true;
        ImGui::SameLine();
        if (ImGui::Checkbox("Invert (fire when different)", &ed.invertMatch)) ruleChanged = true;

        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 5.2f);
        if (ImGui::InputFloat("Check X", &ed.checkX, 0.f, 0.f, "%.3f")) ruleChanged = true;
        ImGui::SameLine();
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 5.2f);
        if (ImGui::InputFloat("Check Y", &ed.checkY, 0.f, 0.f, "%.3f")) ruleChanged = true;
        ImGui::SameLine();
        if (ImGui::Button("Pick Check + RGB")) {
            std::lock_guard<std::mutex> lock(h.mtx);
            h.pickTarget = PickTarget::CheckPoint;
            h.pickRuleIdx = selectedIdx;
            h.restoreMenuAfterPick = ModOverlay::Flags().menuOpen.load();
            ModOverlay::Flags().menuOpen.store(false, std::memory_order_release);
        }
        ImGui::SameLine();
        if (ImGui::Button("Sample Now")) {
            TriggerAsyncSample(ed.checkX, ed.checkY, false, selectedIdx, false);
        }

        float col3[3] = {ed.targetR / 255.f, ed.targetG / 255.f, ed.targetB / 255.f};
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 9.f);
        if (ImGui::ColorEdit3("Target RGB", col3, ImGuiColorEditFlags_NoInputs)) {
            ed.targetR = std::clamp(static_cast<int>(std::lround(col3[0] * 255.f)), 0, 255);
            ed.targetG = std::clamp(static_cast<int>(std::lround(col3[1] * 255.f)), 0, 255);
            ed.targetB = std::clamp(static_cast<int>(std::lround(col3[2] * 255.f)), 0, 255);
            ruleChanged = true;
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 6.f);
        if (ModKeyboard::InputInt("Tol", &ed.colorTol, 0, 255)) ruleChanged = true;

        {
            std::lock_guard<std::mutex> sl(h.sampleMtx);
            if (h.hasLastSample) {
                bool m = ColorMatches(h.lastSampleR, h.lastSampleG, h.lastSampleB, ed);
                ImGui::TextColored(m ? WorkspaceUI::Colors().ok : WorkspaceUI::Colors().warn,
                                   "%s | %s (hash 0x%08x)",
                                   h.sampleNote.c_str(), m ? "MATCH" : "NO MATCH", frameHash);
            } else if (!h.sampleNote.empty()) {
                ImGui::TextDisabled("%s", h.sampleNote.c_str());
            }
        }

        if (ruleChanged) {
            std::lock_guard<std::mutex> lock(h.mtx);
            if (selectedIdx >= 0 && selectedIdx < static_cast<int>(h.profile.rules.size())) {
                h.profile.rules[selectedIdx] = ed;
                SaveUnlocked(h);
            }
        }
    } else {
        ImGui::TextDisabled("Select a rule on the left or click '+ Add Rule' / 'Load Template'.");
    }

    ImGui::Separator();
    WorkspaceUI::SectionLabel("BOT LOG");
    ImGui::SameLine();
    if (ImGui::SmallButton("Clear")) {
        std::lock_guard<std::mutex> lock(h.mtx);
        h.logs.clear();
    }
    ImGui::BeginChild("##ModBotLogs", {0, split ? std::max(80.f, ImGui::GetContentRegionAvail().y) : 110.f}, ImGuiChildFlags_Border);
    {
        std::lock_guard<std::mutex> lock(h.mtx);
        for (const auto &line : h.logs) ImGui::TextUnformatted(line.c_str());
        if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY()) ImGui::SetScrollHereY(1.0f);
    }
    ImGui::EndChild();
    WorkspaceUI::EndCard();
}

} // namespace ModBot
