// 播放栏里的 Magic EQ 控件：频段拖动、陡度选择、模式切换和说明提示。
// 函数体从 main.cpp 原样搬来；入口说明见 MagicEqBar.h。

#include "MagicEqBar.h"

#include "AudioEngine.h"
#include "BuildConfig.h"
#include "CenterSenseDsp.h"
#include "HarkenSearchWidgets.h"
#include "Localization.h"
#include "Theme.h"
#include "ThemeInspector.h"
#include "TooltipHoverDelay.h"
#include "TransientScrollbarHost.h"
#include "WindowsMain.h"
#include "ui/MistBlueChrome.h"
#include "ui/TextInk.h"
#include "ui/TransportContrast.h"
#include "ui/TransportScale.h"
#include "ui/TransportVisualAudit.h"
#include "ui/UiScale.h"

#include "imgui.h"
#include "imgui_internal.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

static constexpr float MagicEQDefaultHalfWidthPercent = 20.0f;

#if AURA_BUILD_DIAGNOSTICS && !AURA_INTERNAL_BETA
// UI-thread observation only: the QA bridge reads the reason after the real
// DrawMagicEQBar drag path has accepted or rejected the pointer movement.
int g_magicEqQaLastRejectReason = 0;
int g_magicEqQaActiveDragPart = 0;
#endif

bool DrawMagicEQBar(const char* strId, MagicEQSettings& settings, int sampleRate,
                           float width, float eqScale, bool& saveSettingsNow,
                           const ImVec4& transportSurface, bool navyStateContrast) {
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    if (!window || window->SkipItems) return false;
    const auto eqPx = [eqScale](float value) { return value * eqScale; };
    const MagicEQSettings originalSettings = settings;
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const ImVec2 size(width, eqPx(32.0f));
    const ImGuiID id = window->GetID(strId);
    const ImRect bounds(pos, ImVec2(pos.x + width, pos.y + size.y));
    ImGui::ItemSize(size);
    if (!ImGui::ItemAdd(bounds, id)) return false;

    enum class DragPart { None, Center, LeftEndpoint, RightEndpoint, ResizeLeft, ResizeRight };
    struct DragState {
        DragPart part = DragPart::None;
        float startX = 0.0f, startY = 0.0f;
        float startWidth = CenterSenseDsp::kDefaultMagicEQWidgetWidth;
        float startCenterPercent = 50.0f, startHalfWidthPercent = 10.0f;
        float startLowPercent = 40.0f, startHighPercent = 60.0f;
    };
    static DragState drag;
    static bool pendingSettingsSave = false;

    bool hovered = false, held = false;
    ImGui::ButtonBehavior(bounds, id, &hovered, &held);
    const ImGuiIO& io = ImGui::GetIO();
    const ImVec2 mouse = io.MousePos;
    const float statusWidth = std::min(aura::ui::dpi::ScalePx(60.0f, eqScale),
        std::max(aura::ui::dpi::ScalePx(54.0f, eqScale), width * 0.34f));
    const ImVec2 markMin(pos.x + aura::ui::dpi::ScalePx(5.0f, eqScale),
                         pos.y + aura::ui::dpi::ScalePx(4.0f, eqScale));
    const ImVec2 markMax(markMin.x + aura::ui::dpi::ScalePx(46.0f, eqScale),
                         markMin.y + aura::ui::dpi::ScalePx(24.0f, eqScale));
    const float steepnessLeft = markMax.x + aura::ui::dpi::ScalePx(3.0f, eqScale);
    const float steepnessRight = pos.x + width - statusWidth;
    // The whole equalizer is laid out in design pixels, so every constant here is
    // multiplied by the interface scale. Otherwise the rail keeps its 100% width
    // while the labels grow, and ten labels get crammed into the same run.
    const bool detailedRuler = width >= eqPx(440.0f);
    const float railInset = std::max(
        std::clamp((width - aura::ui::dpi::ScalePx(180.0f, eqScale)) *
                       (88.0f / 260.0f),
                   0.0f, aura::ui::dpi::ScalePx(88.0f, eqScale)),
        std::clamp((width - aura::ui::dpi::ScalePx(180.0f, eqScale)) *
                       (80.0f / 140.0f),
                   0.0f, aura::ui::dpi::ScalePx(80.0f, eqScale)));
    const float baseRailLeft = std::max({
        aura::ui::dpi::ScalePx(53.0f, eqScale) + railInset,
        width >= aura::ui::dpi::ScalePx(180.0f, eqScale)
            ? aura::ui::dpi::ScalePx(80.0f, eqScale) : aura::ui::dpi::ScalePx(53.0f, eqScale),
        width >= aura::ui::dpi::ScalePx(600.0f, eqScale)
            ? aura::ui::dpi::ScalePx(190.0f, eqScale) : 0.0f});
    const float railEnd = std::max(baseRailLeft + eqPx(12.0f), width - statusWidth - eqPx(5.0f));
    const float slopeTextWidth = std::max(ImGui::CalcTextSize("48 dB/oct").x,
                                         ImGui::CalcTextSize(L(MagicEQ_BrickwallApprox)).x);
    const float railLeft = pos.x + aura::ui::transport::ReserveEqualizerSlope(
        baseRailLeft, railEnd, slopeTextWidth, eqScale);
    const float railRight = pos.x + railEnd;
    const float railWidth = railRight - railLeft;
    // At 120 px the mark, mode cell and rail leave a 10 px top-row slot.
    // Keep a menu hitbox there; the rail itself occupies the lower row.
    const float steepnessMinimumHitWidth = eqPx(10.0f);
    const float steepnessRulerRight = std::min(steepnessRight, railLeft - eqPx(4.0f));
    const float steepnessVisibleRight = steepnessRulerRight > steepnessLeft
        ? steepnessRulerRight
        : std::min(steepnessRight, steepnessLeft + steepnessMinimumHitWidth);
    const float railY = pos.y + aura::ui::dpi::ScalePx(21.5f, eqScale);
    const float gripTop = pos.y + aura::ui::dpi::ScalePx(13.0f, eqScale);
    const float gripBottom = pos.y + aura::ui::dpi::ScalePx(29.0f, eqScale);
    float lowHz = 0.0f, highHz = 0.0f;
    CenterSenseDsp::magicEQEdges(settings.centerFreq, settings.halfWidthPercent, lowHz, highHz);
    float centerPercent = CenterSenseDsp::magicEQFrequencyToPercent(settings.centerFreq);
    float lowPercent = CenterSenseDsp::magicEQFrequencyToPercent(lowHz);
    float highPercent = CenterSenseDsp::magicEQFrequencyToPercent(highHz);
    float centerX = railLeft + railWidth * centerPercent * 0.01f;
    float leftX = railLeft + railWidth * lowPercent * 0.01f;
    float rightX = railLeft + railWidth * highPercent * 0.01f;
    const bool leftResizeHit = hovered && mouse.x <= pos.x + eqPx(5.0f);
    const bool rightResizeHit = hovered && mouse.x >= pos.x + width - eqPx(5.0f);
    const bool toggleHit = hovered && mouse.x >= markMin.x && mouse.x < markMax.x &&
                           mouse.y >= markMin.y && mouse.y < markMax.y;
    const bool modeHit = hovered && mouse.x >= pos.x + width - statusWidth;
    const bool steepnessHit = hovered && steepnessVisibleRight > steepnessLeft &&
                              mouse.x >= steepnessLeft && mouse.x < steepnessVisibleRight &&
                              mouse.y < gripTop;
    const float leftDistance = std::fabs(mouse.x - leftX);
    const float rightDistance = std::fabs(mouse.x - rightX);
    const bool leftEndpointHit = hovered && leftDistance <= eqPx(7.0f) && mouse.y >= gripTop && mouse.y <= gripBottom;
    const bool rightEndpointHit = hovered && rightDistance <= eqPx(7.0f) && mouse.y >= gripTop && mouse.y <= gripBottom;
    const bool widthModifier = io.KeyCtrl || io.KeySuper;
    bool changed = false;
    bool dragLimited = false;
    CenterSenseDsp::MagicEQTailReason rejectionReason = CenterSenseDsp::MagicEQTailReason::None;

    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && hovered) {
        drag.startX = mouse.x;
        drag.startY = mouse.y;
        drag.startWidth = width / eqScale;
        drag.startCenterPercent = centerPercent;
        drag.startHalfWidthPercent = std::clamp(settings.halfWidthPercent, 1.0f, 50.0f);
        drag.startLowPercent = lowPercent;
        drag.startHighPercent = highPercent;
        if (leftResizeHit) {
            drag.part = DragPart::ResizeLeft;
        } else if (rightResizeHit) {
            drag.part = DragPart::ResizeRight;
        } else if (toggleHit) {
            settings.enabled = !settings.enabled;
            changed = true;
            drag.part = DragPart::None;
        } else if (steepnessHit) {
            ImGui::OpenPopup("MagicEQSteepnessPopup");
            drag.part = DragPart::None;
        } else if (modeHit) {
            settings.mode = settings.mode == MagicEQMode::Notch ? MagicEQMode::Pass : MagicEQMode::Notch;
            settings.enabled = true;
            changed = true;
            drag.part = DragPart::None;
        } else if (leftEndpointHit || rightEndpointHit) {
            settings.enabled = true;
            drag.part = leftDistance <= rightDistance ? DragPart::LeftEndpoint : DragPart::RightEndpoint;
            changed = true;
        } else {
            drag.part = DragPart::Center;
        }
    }

    if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        settings.enabled = false;
        settings.centerFreq = 1000.0f;
        settings.halfWidthPercent = MagicEQDefaultHalfWidthPercent;
        drag.part = DragPart::None;
        changed = true;
    }
    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
        if (modeHit) {
            ImGui::OpenPopup("MagicEQSteepnessPopup");
            drag.part = DragPart::None;
        } else {
            settings.enabled = false;
            settings.centerFreq = 1000.0f;
            settings.halfWidthPercent = MagicEQDefaultHalfWidthPercent;
            drag.part = DragPart::None;
            changed = true;
        }
    }
    struct SlopeDisplay {
        char compact[64]{}, shortValue[48]{}, fallback[8]{}, menu[160]{}, detail[320]{};
    };
    // Four fixed slots; rapid dragging can never grow the cache.
    struct TailAvailabilityCache {
        float center = -1.0f, width = -1.0f;
        int sampleRate = -1;
        MagicEQMode mode = MagicEQMode::Pass;
        CenterSenseDsp::MagicEQTailEstimate entries[4]{};
    };
    static TailAvailabilityCache tailCache;
    const auto availabilityFor = [&](CenterSenseDsp::MagicEQSteepness grade) {
        if (tailCache.center != settings.centerFreq || tailCache.width != settings.halfWidthPercent ||
            tailCache.sampleRate != sampleRate || tailCache.mode != settings.mode) {
            tailCache.center = settings.centerFreq;
            tailCache.width = settings.halfWidthPercent;
            tailCache.sampleRate = sampleRate;
            tailCache.mode = settings.mode;
            for (int index = 0; index < 4; ++index) {
                CenterSenseDsp::MagicEQProcessParams params{};
                params.enabled = true;
                params.mode = settings.mode;
                params.steepness = static_cast<CenterSenseDsp::MagicEQSteepness>(index);
                params.centerFreq = settings.centerFreq;
                params.halfWidthPercent = settings.halfWidthPercent;
                tailCache.entries[index] = CenterSenseDsp::estimateMagicEQTail(params, sampleRate);
            }
        }
        return tailCache.entries[static_cast<int>(grade)];
    };
    const auto availabilityReason = [&](CenterSenseDsp::MagicEQTailReason reason) {
        return reason == CenterSenseDsp::MagicEQTailReason::TailBudget
            ? L(MagicEQ_TailTooLong) : L(MagicEQ_FrequencyUnavailable);
    };
    const auto slopeDisplay = [&](CenterSenseDsp::MagicEQSteepness grade, bool withDetail = false) {
        SlopeDisplay display{};
        const int nominal = grade == CenterSenseDsp::MagicEQSteepness::Soft ? 12
            : grade == CenterSenseDsp::MagicEQSteepness::Steep ? 24
            : grade == CenterSenseDsp::MagicEQSteepness::VerySteep ? 48 : 144;
        if (grade == CenterSenseDsp::MagicEQSteepness::Brickwall) {
            std::snprintf(display.compact, sizeof(display.compact), "%s", L(MagicEQ_BrickwallApprox));
            std::snprintf(display.shortValue, sizeof(display.shortValue), "%d", nominal);
            std::snprintf(display.menu, sizeof(display.menu), "%s (~%d dB/oct)",
                          L(MagicEQ_BrickwallApprox), nominal);
        } else {
            std::snprintf(display.compact, sizeof(display.compact), "%d dB/oct", nominal);
            std::snprintf(display.shortValue, sizeof(display.shortValue), "%d", nominal);
            std::snprintf(display.menu, sizeof(display.menu), "%d dB/oct", nominal);
        }
        std::snprintf(display.fallback, sizeof(display.fallback), "~");
        if (!withDetail) return display;
        CenterSenseDsp::MagicEQProcessParams params{};
        params.enabled = settings.enabled;
        params.mode = settings.mode;
        params.steepness = grade;
        params.centerFreq = settings.centerFreq;
        params.halfWidthPercent = settings.halfWidthPercent;
        const auto slopes = CenterSenseDsp::measureMagicEQLocalSlope(params, sampleRate);
        const auto reasonText = [](CenterSenseDsp::MagicEQSlopeUnavailable reason) {
            using Reason = CenterSenseDsp::MagicEQSlopeUnavailable;
            if (reason == Reason::Bypass) return L(MagicEQ_SlopeBypass);
            if (reason == Reason::FrequencyLimit) return L(MagicEQ_SlopeFrequencyLimit);
            if (reason == Reason::InvalidSampleRate) return L(MagicEQ_SlopeSampleRate);
            return L(MagicEQ_SlopeNarrowBand);
        };
        const auto sideText = [&](const CenterSenseDsp::MagicEQLocalSlopeSide& side,
                                  const char* sideName, char* shortText, size_t shortCapacity,
                                  char* detailText, size_t detailCapacity) {
            if (side.valid) {
                std::snprintf(shortText, shortCapacity, "%s %+.1f dB/oct", sideName, side.dbPerOctave);
                std::snprintf(detailText, detailCapacity, "%s %+.1f dB/oct (%.1f–%.1f Hz)",
                              sideName, side.dbPerOctave, side.fromHz, side.toHz);
            } else {
                std::snprintf(shortText, shortCapacity, "%s —", sideName);
                std::snprintf(detailText, detailCapacity, "%s — %s", sideName, reasonText(side.reason));
            }
        };
        char lowShort[72]{}, highShort[72]{}, lowDetail[150]{}, highDetail[150]{};
        sideText(slopes.low, L(MagicEQ_SlopeLowSide), lowShort, sizeof(lowShort),
                 lowDetail, sizeof(lowDetail));
        sideText(slopes.high, L(MagicEQ_SlopeHighSide), highShort, sizeof(highShort),
                 highDetail, sizeof(highDetail));
        std::snprintf(display.detail, sizeof(display.detail), "%s\n%s", lowDetail, highDetail);
        return display;
    };
    const auto drawSteepnessCurve = [eqPx](ImDrawList* target, ImVec2 origin, MagicEQMode mode,
                                        CenterSenseDsp::MagicEQSteepness grade, ImU32 color) {
        const float depth = eqPx(grade == CenterSenseDsp::MagicEQSteepness::Soft ? 3.0f
            : (grade == CenterSenseDsp::MagicEQSteepness::Steep ? 5.0f : 7.0f));
        const float direction = mode == MagicEQMode::Notch ? 1.0f : -1.0f;
        if (grade == CenterSenseDsp::MagicEQSteepness::VerySteep ||
            grade == CenterSenseDsp::MagicEQSteepness::Brickwall) {
            const ImVec2 sharpCurve[5] = {
                ImVec2(origin.x, origin.y), ImVec2(origin.x + eqPx(6.0f), origin.y),
                ImVec2(origin.x + eqPx(9.0f), origin.y + direction * depth),
                ImVec2(origin.x + eqPx(12.0f), origin.y), ImVec2(origin.x + eqPx(18.0f), origin.y)
            };
            target->AddPolyline(sharpCurve, 5, color, 0, eqPx(1.5f));
            return;
        }
        ImVec2 curve[7];
        for (int point = 0; point < 7; ++point) {
            const float t = static_cast<float>(point) / 6.0f;
            const float arc = 1.0f - std::pow(std::fabs(2.0f * t - 1.0f),
                grade == CenterSenseDsp::MagicEQSteepness::Soft ? 2.0f : 4.0f);
            curve[point] = ImVec2(origin.x + t * eqPx(18.0f), origin.y + direction * depth * arc);
        }
        target->AddPolyline(curve, 7, color, 0, eqPx(1.5f));
    };
    if (BeginTransientScrollbarPopup("MagicEQSteepnessPopup")) {
        ImGui::TextUnformatted(L(MagicEQ_NominalEdgeSlope));
        if (settings.mode == MagicEQMode::Notch && ImGui::IsItemHovered())
            HarkenSearch::SetTooltipUngated("%s", L(MagicEQ_NotchNominalExplanation));
        const bool soft = settings.steepness == CenterSenseDsp::MagicEQSteepness::Soft;
        const bool steep = settings.steepness == CenterSenseDsp::MagicEQSteepness::Steep;
        const bool verySteep = settings.steepness == CenterSenseDsp::MagicEQSteepness::VerySteep;
        const bool brickwall = settings.steepness == CenterSenseDsp::MagicEQSteepness::Brickwall;
        const auto menuRow = [&](CenterSenseDsp::MagicEQSteepness grade, bool selected) {
            ImGui::Indent(22.0f);
            const SlopeDisplay display = slopeDisplay(grade);
            const auto availability = availabilityFor(grade);
            // With no file loaded there is no sample rate to evaluate. Let the
            // user choose a grade; the real file's 200 ms gate applies on load.
            const bool selectable = sampleRate <= 0 || availability.available;
            const bool clicked = ImGui::MenuItem(display.menu, nullptr, selected, selectable);
            const ImVec2 itemMin = ImGui::GetItemRectMin();
            const ImVec2 itemMax = ImGui::GetItemRectMax();
#if AURA_BUILD_DIAGNOSTICS && !AURA_INTERNAL_BETA
            if (ThemeInspector::IsCollecting()) {
                const char* gradeZone = grade == CenterSenseDsp::MagicEQSteepness::Soft
                    ? "transport.magicEQ.gradeSoft"
                    : grade == CenterSenseDsp::MagicEQSteepness::Steep
                    ? "transport.magicEQ.gradeSteep"
                    : grade == CenterSenseDsp::MagicEQSteepness::VerySteep
                    ? "transport.magicEQ.gradeVerySteep"
                    : "transport.magicEQ.gradeBrickwall";
                ThemeInspector::RegisterZone(itemMin, itemMax, gradeZone, nullptr,
                                             "src/main.cpp:MagicEQSteepnessPopup");
            }
#endif
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
                if (sampleRate <= 0) HarkenSearch::SetTooltipUngated("%s", L(MagicEQ_UnloadedGradeHint));
                else if (!availability.available) HarkenSearch::SetTooltipUngated("%s", availabilityReason(availability.reason));
                else {
                    const SlopeDisplay detail = slopeDisplay(grade, true);
                    float edgeLow = 0.0f, edgeHigh = 0.0f;
                    CenterSenseDsp::magicEQEdges(settings.centerFreq, settings.halfWidthPercent,
                                                  edgeLow, edgeHigh);
                    char bandDetail[192]{};
                    std::snprintf(bandDetail, sizeof(bandDetail), L(MagicEQ_BandDetail),
                                  settings.centerFreq, edgeLow, edgeHigh,
                                  settings.centerFreq / std::max(1.0f, edgeHigh - edgeLow));
                    if (settings.mode == MagicEQMode::Notch)
                        HarkenSearch::SetTooltipUngated("%s: %s\n%s\n%s\n%s", L(MagicEQ_NominalEdgeSlope),
                                          display.menu, bandDetail, detail.detail,
                                          L(MagicEQ_NotchNominalExplanation));
                    else
                        HarkenSearch::SetTooltipUngated("%s: %s\n%s\n%s", L(MagicEQ_NominalEdgeSlope),
                                          display.menu, bandDetail, detail.detail);
                }
            }
            const auto& menuTheme = ThemeColors::current();
            drawSteepnessCurve(ImGui::GetWindowDrawList(),
                               ImVec2(itemMin.x - 20.0f, (itemMin.y + itemMax.y) * 0.5f),
                               settings.mode, grade, ImGui::GetColorU32(menuTheme.controlAccent));
            ImGui::Unindent(22.0f);
            return clicked;
        };
        if (menuRow(CenterSenseDsp::MagicEQSteepness::Soft, soft)) {
            settings.steepness = CenterSenseDsp::MagicEQSteepness::Soft;
            settings.enabled = true;
            changed = true;
        }
        if (menuRow(CenterSenseDsp::MagicEQSteepness::Steep, steep)) {
            settings.steepness = CenterSenseDsp::MagicEQSteepness::Steep;
            settings.enabled = true;
            changed = true;
        }
        if (menuRow(CenterSenseDsp::MagicEQSteepness::VerySteep, verySteep)) {
            settings.steepness = CenterSenseDsp::MagicEQSteepness::VerySteep;
            settings.enabled = true;
            changed = true;
        }
        if (menuRow(CenterSenseDsp::MagicEQSteepness::Brickwall, brickwall)) {
            settings.steepness = CenterSenseDsp::MagicEQSteepness::Brickwall;
            settings.enabled = true;
            changed = true;
        }
        ImGui::EndPopup();
    }

    if (drag.part != DragPart::None && held && ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
        const float deltaX = mouse.x - drag.startX;
        const float deltaY = mouse.y - drag.startY;
        if (drag.part == DragPart::ResizeLeft || drag.part == DragPart::ResizeRight) {
            const float direction = drag.part == DragPart::ResizeLeft ? -1.0f : 1.0f;
            settings.widgetWidth = std::clamp(drag.startWidth + deltaX / eqScale * direction, 120.0f, 1600.0f);
        } else {
            settings.enabled = true;
            if (drag.part == DragPart::LeftEndpoint) {
                const float nextLow = drag.startLowPercent + deltaX / railWidth * 100.0f;
                CenterSenseDsp::magicEQSetLowEdgePercent(nextLow, settings.centerFreq, settings.halfWidthPercent);
            } else if (drag.part == DragPart::RightEndpoint) {
                const float nextHigh = drag.startHighPercent + deltaX / railWidth * 100.0f;
                CenterSenseDsp::magicEQSetHighEdgePercent(nextHigh, settings.centerFreq, settings.halfWidthPercent);
            } else {
                float nextHalf = drag.startHalfWidthPercent;
                if (widthModifier) nextHalf = std::clamp(nextHalf - deltaY / eqScale * 0.25f, 1.0f, 50.0f);
                const float nextCenter = std::clamp(drag.startCenterPercent + deltaX / railWidth * 100.0f,
                                                   nextHalf, 100.0f - nextHalf);
                settings.centerFreq = CenterSenseDsp::magicEQPercentToFrequency(nextCenter);
                settings.halfWidthPercent = nextHalf;
            }
        }
        changed = true;
    }
    if (hovered && std::fabs(io.MouseWheel) > 0.0f) {
        settings.enabled = true;
        settings.halfWidthPercent = std::clamp(settings.halfWidthPercent + io.MouseWheel * 1.5f, 1.0f, 50.0f);
        changed = true;
    }

    // The selected grade must never silently turn into dry audio at an unsupported
    // sample rate or after a frequency/width drag. Widget resizing is independent.
    // The 40% first-use target is a visual target, not permission to exceed
    // the current sample rate and 200 ms tail limit. On first enable only,
    // choose the widest valid band no wider than that target.
    if (settings.enabled && !originalSettings.enabled && sampleRate > 0 &&
        settings.halfWidthPercent == MagicEQDefaultHalfWidthPercent &&
        !availabilityFor(settings.steepness).available) {
        for (float candidate = MagicEQDefaultHalfWidthPercent - 1.0f;
             candidate >= 1.0f; candidate -= 1.0f) {
            const auto available = CenterSenseDsp::estimateMagicEQTail(
                CenterSenseDsp::MagicEQProcessParams{true, settings.mode,
                    settings.steepness, settings.centerFreq, candidate}, sampleRate);
            if (available.available) {
                settings.halfWidthPercent = candidate;
                break;
            }
        }
    }
    const auto currentAvailability = availabilityFor(settings.steepness);
    if (settings.enabled && sampleRate > 0 && !currentAvailability.available) {
        rejectionReason = currentAvailability.reason;
        dragLimited = drag.part == DragPart::Center || drag.part == DragPart::LeftEndpoint ||
            drag.part == DragPart::RightEndpoint;
        const float resizedWidth = settings.widgetWidth;
        settings = originalSettings;
        settings.widgetWidth = resizedWidth;
        if (originalSettings.enabled &&
            !CenterSenseDsp::estimateMagicEQTail(
                CenterSenseDsp::MagicEQProcessParams{true, originalSettings.mode,
                    originalSettings.steepness, originalSettings.centerFreq,
                    originalSettings.halfWidthPercent}, sampleRate).available) {
            settings.enabled = false; // visible bypass after a file/sample-rate change
            changed = true;
        } else {
            changed = resizedWidth != originalSettings.widgetWidth;
        }
    }

    if (changed) pendingSettingsSave = true;
    if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
        drag.part = DragPart::None;
        saveSettingsNow = pendingSettingsSave;
        pendingSettingsSave = false;
    } else if (!ImGui::IsMouseDown(ImGuiMouseButton_Left) && changed) {
        saveSettingsNow = true;
        pendingSettingsSave = false;
    }
    if (!ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows)) drag.part = DragPart::None;
    CenterSenseDsp::magicEQEdges(settings.centerFreq, settings.halfWidthPercent, lowHz, highHz);
    centerPercent = CenterSenseDsp::magicEQFrequencyToPercent(settings.centerFreq);
    lowPercent = CenterSenseDsp::magicEQFrequencyToPercent(lowHz);
    highPercent = CenterSenseDsp::magicEQFrequencyToPercent(highHz);
    centerX = railLeft + railWidth * centerPercent * 0.01f;
    leftX = railLeft + railWidth * lowPercent * 0.01f;
    rightX = railLeft + railWidth * highPercent * 0.01f;

    const ThemeColorScheme& theme = ThemeColors::current();
    const ImVec4 primaryText = TransportContrast::ForSurface(theme.interfaceText, transportSurface, 4.7);
    const ImU32 baseText = ImGui::GetColorU32(primaryText);
    const ImU32 muted = ImGui::GetColorU32(TransportContrast::ForSurface(
        ImVec4(primaryText.x, primaryText.y, primaryText.z, .48f), transportSurface, 4.7));
    const auto navyEq = MistBlueChrome::EqState(theme, transportSurface, settings.enabled, toggleHit, toggleHit && held);
    const ImVec4 navyBandColor = settings.enabled && settings.mode == MagicEQMode::Notch
        ? theme.waveformPositionLine : navyEq.signal;
    const ImVec4 statusColor = navyStateContrast ? navyBandColor : TransportContrast::ForSurface(!settings.enabled ? theme.interfaceText
        : (settings.mode == MagicEQMode::Notch ? theme.waveformSelectionEdge : theme.controlAccent), transportSurface, 3.2);
    const ImU32 status = ImGui::GetColorU32(statusColor);
    ImDrawList* draw = window->DrawList;
    // The EQ shares the transport bar surface; only the switch, rail and mode
    // have their own shapes. This keeps the full player bar visually continuous.
    const bool markHover = toggleHit;
    const bool markPressed = markHover && held;
    const ImVec4 markBackground = navyStateContrast ? navyEq.button : !settings.enabled
        ? ImLerp(transportSurface, theme.chromeBorder, markHover ? 0.38f : 0.23f)
        : ImLerp(transportSurface, theme.controlAccent,
                 markPressed ? 0.06f : (markHover ? 0.17f : 0.11f));
    const ImU32 markColor = navyStateContrast ? ImGui::GetColorU32(navyEq.ink) : ImGui::GetColorU32(TransportContrast::ForSurface(settings.enabled
        ? ImLerp(theme.controlAccent, primaryText, markHover && !markPressed ? .23f : 0.f)
        : ImGui::ColorConvertU32ToFloat4(muted),
        TransportContrast::Over(markBackground, transportSurface), 4.7));
    draw->AddRectFilled(markMin, markMax, ImGui::GetColorU32(markBackground),
                        aura::ui::dpi::ScalePx(3.0f, eqScale));
    const ImVec2 magicEqStar(markMin.x + aura::ui::dpi::ScalePx(9.5f, eqScale),
                             markMin.y + aura::ui::dpi::ScalePx(12.0f, eqScale));
    const float starOuter = aura::ui::dpi::ScalePx(5.5f, eqScale);
    const float starInner = aura::ui::dpi::ScalePx(2.2f, eqScale);
    draw->PathClear();
    for (int point = 0; point < 8; ++point) {
        const float angle = -3.14159265f * 0.5f + static_cast<float>(point) * 3.14159265f / 4.0f;
        const float radius = (point % 2 == 0) ? starOuter : starInner;
        draw->PathLineTo(ImVec2(magicEqStar.x + std::cos(angle) * radius,
                                magicEqStar.y + std::sin(angle) * radius));
    }
    draw->PathFillConcave(markColor);
    ImFont* markFont = GetUIFontEmphasis();
    const float markTextPx = 14.0f * eqScale;
    draw->AddText(markFont ? markFont : ImGui::GetFont(), markTextPx,
                  ImVec2(markMin.x + aura::ui::dpi::ScalePx(18.0f, eqScale),
                         markMin.y + aura::ui::dpi::ScalePx(3.5f, eqScale)), markColor, "EQ");
    const ImU32 markLineColor = settings.enabled
        ? ImGui::GetColorU32(ImLerp(theme.controlAccent, transportSurface,
                                   markPressed ? 0.12f : (markHover ? 0.04f : 0.0f)))
        : ImGui::GetColorU32(ImVec4(theme.interfaceText.x, theme.interfaceText.y,
                                    theme.interfaceText.z, 0.22f));
    draw->AddLine(ImVec2(markMin.x + aura::ui::dpi::ScalePx(3.0f, eqScale),
                         markMax.y - aura::ui::dpi::ScalePx(1.0f, eqScale)),
                  ImVec2(markMax.x - aura::ui::dpi::ScalePx(3.0f, eqScale),
                         markMax.y - aura::ui::dpi::ScalePx(1.0f, eqScale)), markLineColor,
                  (markPressed ? 2.0f : 1.5f) * eqScale);
    TransportVisualAudit::RecordGlyphs("eq.label", markColor, ImGui::GetColorU32(markBackground),
        ImVec2(markMin.x + aura::ui::dpi::ScalePx(18.0f, eqScale),
               markMin.y + aura::ui::dpi::ScalePx(3.5f, eqScale)), "EQ", markFont, markTextPx);
    const SlopeDisplay steepnessLabel = slopeDisplay(settings.steepness);
    const float slopeAvailableWidth = std::max(0.0f, steepnessVisibleRight - steepnessLeft);
    const ImVec2 fullSlopeSize = ImGui::CalcTextSize(steepnessLabel.compact);
    const ImVec2 shortSlopeSize = ImGui::CalcTextSize(steepnessLabel.shortValue);
    if (slopeAvailableWidth >= eqPx(4.0f)) {
        const float slopeClipHeight = std::max(eqPx(13.0f), eqPx(1.0f) + std::max(fullSlopeSize.y, shortSlopeSize.y));
        draw->PushClipRect(ImVec2(steepnessLeft, pos.y),
                           ImVec2(steepnessVisibleRight, pos.y + slopeClipHeight), true);
        if (slopeAvailableWidth >= eqPx(22.0f) + fullSlopeSize.x) {
            drawSteepnessCurve(draw, ImVec2(steepnessLeft + eqPx(1.0f), pos.y + eqPx(8.0f)), settings.mode,
                               settings.steepness, settings.enabled ? status : muted);
            draw->AddText(ImVec2(steepnessLeft + eqPx(22.0f), pos.y + eqPx(1.0f)), muted,
                          steepnessLabel.compact);
            TransportVisualAudit::RecordGlyphs("eq.slope", muted, ImGui::GetColorU32(transportSurface),
                 ImVec2(steepnessLeft + eqPx(22.0f), pos.y + eqPx(1.0f)), steepnessLabel.compact);
        } else if (slopeAvailableWidth >= shortSlopeSize.x + eqPx(2.0f)) {
            draw->AddText(ImVec2(steepnessLeft + eqPx(1.0f), pos.y + eqPx(1.0f)), muted,
                          steepnessLabel.shortValue);
            TransportVisualAudit::RecordGlyphs("eq.slope", muted, ImGui::GetColorU32(transportSurface),
                 ImVec2(steepnessLeft + eqPx(1.0f), pos.y + eqPx(1.0f)), steepnessLabel.shortValue);
        } else if (slopeAvailableWidth >= eqPx(18.0f)) {
            drawSteepnessCurve(draw, ImVec2(steepnessLeft, pos.y + eqPx(8.0f)), settings.mode,
                               settings.steepness, settings.enabled ? status : muted);
            TransportVisualAudit::Record("eq.slope", false, settings.enabled ? status : muted,
                ImGui::GetColorU32(transportSurface), ImVec2(steepnessLeft, pos.y),
                 ImVec2(steepnessVisibleRight, pos.y + eqPx(13.0f)));
        } else {
            const float arrowX = steepnessLeft + slopeAvailableWidth * 0.5f;
            draw->AddTriangleFilled(ImVec2(arrowX - eqPx(3.0f), pos.y + eqPx(4.0f)),
                                    ImVec2(arrowX + eqPx(3.0f), pos.y + eqPx(4.0f)),
                                    ImVec2(arrowX, pos.y + eqPx(8.0f)), muted);
            TransportVisualAudit::Record("eq.slope", false, muted, ImGui::GetColorU32(transportSurface),
                 ImVec2(arrowX - eqPx(3.0f), pos.y + eqPx(4.0f)),
                 ImVec2(arrowX + eqPx(3.0f), pos.y + eqPx(8.0f)));
        }
        draw->PopClipRect();
    }

    const ImU32 tickColor = ImGui::GetColorU32(TransportContrast::ForSurface(
        ImVec4(primaryText.x, primaryText.y, primaryText.z, .20f), transportSurface, 3.1));
    struct RulerTick { float frequencyHz; const char* label; };
    constexpr RulerTick majorTicks[] = {
        {20.0f, "20"}, {50.0f, "50"}, {100.0f, "100"}, {200.0f, "200"},
        {500.0f, "500"}, {1000.0f, "1k"}, {2000.0f, "2k"}, {5000.0f, "5k"},
        {10000.0f, "10k"}, {20000.0f, "20k"}
    };
    const char* rangeText = GetMagicEQFrequencyLabel(lowHz, highHz);
    const ImVec2 rangeSize = ImGui::CalcTextSize(rangeText);
    char centerLabel[16] = {};
    if (settings.centerFreq >= 1000.0f)
        std::snprintf(centerLabel, sizeof(centerLabel), "%.2gk", settings.centerFreq / 1000.0f);
    else
        std::snprintf(centerLabel, sizeof(centerLabel), "%.0f", settings.centerFreq);
    const ImVec2 centerLabelSize = ImGui::CalcTextSize(centerLabel);
    const float frequencyInfoLeft = railLeft;
    const float frequencyInfoWidth = railRight - railLeft;
    const bool rangeFitsSelection = rangeSize.x + eqPx(16.0f) <= rightX - leftX;
    const bool centerFitsSelection = centerLabelSize.x + eqPx(12.0f) <= rightX - leftX;
    const bool showFrequencyFallback = !rangeFitsSelection && !centerFitsSelection;
    const char* compactFrequencyFallback = "i";
    const ImVec2 compactFrequencyFallbackSize = ImGui::CalcTextSize(compactFrequencyFallback);
    const char* frequencyInfoText = rangeSize.x + eqPx(8.0f) <= frequencyInfoWidth ? rangeText
        : (centerLabelSize.x + eqPx(8.0f) <= frequencyInfoWidth ? centerLabel
            : (compactFrequencyFallbackSize.x + eqPx(4.0f) <= frequencyInfoWidth
                ? compactFrequencyFallback : ""));
    const ImVec2 frequencyInfoSize = ImGui::CalcTextSize(frequencyInfoText);
    const float frequencyInfoX = std::clamp(centerX - frequencyInfoSize.x * 0.5f,
                                            frequencyInfoLeft + 2.0f * eqScale,
                                            railRight - frequencyInfoSize.x - 2.0f * eqScale);
    const float frequencyLabelMinX = frequencyInfoX - 2.0f * eqScale;
    const float frequencyLabelMaxX = frequencyInfoX + frequencyInfoSize.x + 2.0f * eqScale;
    if (detailedRuler) {
        for (float decade = 10.0f; decade <= 10000.0f; decade *= 10.0f) {
            for (int multiple = 2; multiple <= 9; ++multiple) {
                if (multiple == 2 || multiple == 5) continue;
                const float frequency = decade * static_cast<float>(multiple);
                if (frequency < 20.0f || frequency > 20000.0f) continue;
                const float x = railLeft + railWidth *
                    CenterSenseDsp::magicEQFrequencyToPercent(frequency) * 0.01f;
                draw->AddLine(ImVec2(x, railY - eqPx(2.5f)), ImVec2(x, railY + eqPx(2.5f)),
                              tickColor, eqPx(1.0f));
            }
        }
    }
    // Even thinning: keep a label only when it is at least one label-width plus a
    // gap away from the previous one, so the surviving ticks stay evenly spread
    // instead of clustering on the left.
    float widestLabel = 0.0f;
    for (const RulerTick& tick : majorTicks) {
        widestLabel = std::max(widestLabel, ImGui::CalcTextSize(tick.label).x);
    }
    const float labelStride = widestLabel + aura::ui::dpi::ScalePx(10.0f, eqScale);
    float lastLabelCenter = -1.0e9f;
    for (const RulerTick& tick : majorTicks) {
        const float x = railLeft + railWidth *
            CenterSenseDsp::magicEQFrequencyToPercent(tick.frequencyHz) * 0.01f;
        draw->AddLine(ImVec2(x, railY - eqPx(5.0f)), ImVec2(x, railY + eqPx(5.0f)),
                      tickColor, eqPx(1.0f));
        const ImVec2 labelSize = ImGui::CalcTextSize(tick.label);
        if (labelSize.x + eqPx(4.0f) <= railWidth &&
            (detailedRuler || tick.frequencyHz == 20.0f || tick.frequencyHz == 1000.0f ||
             tick.frequencyHz == 20000.0f)) {
            const float labelLeft = std::clamp(x - labelSize.x * 0.5f,
                                               railLeft, railRight - labelSize.x);
            const bool frequencyLabelOverlap = frequencyInfoText[0] != '\0' &&
                labelLeft < frequencyLabelMaxX + eqPx(2.0f) &&
                labelLeft + labelSize.x > frequencyLabelMinX - eqPx(2.0f);
            if (!frequencyLabelOverlap && (x - lastLabelCenter) >= labelStride) {
                draw->AddText(ImVec2(labelLeft, pos.y + 2.0f * eqScale), muted, tick.label);
                TransportVisualAudit::RecordGlyphs("eq.tick_label", muted, ImGui::GetColorU32(transportSurface),
                    ImVec2(labelLeft, pos.y + 2.0f * eqScale), tick.label);
                lastLabelCenter = x;
            }
        }
    }
    draw->AddLine(ImVec2(railLeft, railY), ImVec2(railRight, railY),
                  navyStateContrast && !settings.enabled ? status : muted,
                  eqPx(navyStateContrast && !settings.enabled ? 1.0f : 2.0f));
    TransportVisualAudit::Record("eq.rail", false, navyStateContrast && !settings.enabled ? status : muted,
        ImGui::GetColorU32(transportSurface), ImVec2(railLeft, railY - eqPx(1.0f)),
        ImVec2(railRight, railY + eqPx(1.0f)));
    const float bandAlpha = navyStateContrast && !settings.enabled ? 0.f
        : (settings.enabled ? (navyStateContrast ? .60f : .42f) : .20f);
    draw->AddRectFilled(ImVec2(leftX, railY - eqPx(4.5f)), ImVec2(rightX, railY + eqPx(4.5f)),
                        ImGui::GetColorU32(ImVec4(statusColor.x, statusColor.y, statusColor.z,
                                                   bandAlpha)), eqPx(4.5f));
    draw->AddLine(ImVec2(leftX, railY), ImVec2(rightX, railY), status,
                  eqPx(navyStateContrast ? (settings.enabled ? 3.0f : 1.0f) : 2.0f));
    const ImVec4 bandSurface = TransportContrast::Over(
        ImVec4(statusColor.x, statusColor.y, statusColor.z, bandAlpha), transportSurface);
    const ImU32 centerDotColor = ImGui::GetColorU32(TransportContrast::ForSurface(primaryText, bandSurface, 3.2));
    if (navyStateContrast && !settings.enabled)
        draw->AddCircle(ImVec2(centerX, railY), eqPx(3.2f), centerDotColor, 12, eqPx(1.0f));
    else
        draw->AddCircleFilled(ImVec2(centerX, railY), eqPx(3.2f), centerDotColor, 12);
    const auto drawVerticalGrip = [&](float x, bool highlighted, const char* auditId) {
        const ImU32 gripFill = highlighted ? ImGui::GetColorU32(TransportContrast::ForSurface(
            theme.controlAccent, transportSurface, 3.2)) : status;
        const ImVec2 gripMin(x - eqPx(3.5f), gripTop);
        const ImVec2 gripMax(x + eqPx(3.5f), gripBottom);
        draw->AddRectFilled(gripMin, gripMax, ImGui::GetColorU32(transportSurface), eqPx(2.0f));
        draw->AddRect(gripMin, gripMax, gripFill, eqPx(2.0f), 0, eqPx(1.0f));
        draw->AddLine(ImVec2(x, gripTop + eqPx(3.0f)), ImVec2(x, gripBottom - eqPx(3.0f)),
                      gripFill, eqPx(1.5f));
        TransportVisualAudit::Record(auditId, false, gripFill, ImGui::GetColorU32(transportSurface),
            gripMin, gripMax);
    };
    drawVerticalGrip(leftX, leftEndpointHit || drag.part == DragPart::LeftEndpoint, "eq.grip");
    drawVerticalGrip(rightX, rightEndpointHit || drag.part == DragPart::RightEndpoint, "eq.grip.right");
    TransportVisualAudit::Record("eq.center", false, centerDotColor, ImGui::GetColorU32(bandSurface),
        ImVec2(centerX - 3.2f * eqScale, railY - 3.2f * eqScale),
        ImVec2(centerX + 3.2f * eqScale, railY + 3.2f * eqScale));
    // Frequency detail lives above the rail so the chosen band and grips stay clear.
    if (frequencyInfoText[0] != '\0') {
        // The readout owns a real pill: tall enough for the scaled glyphs, wide
        // enough that no tick label can peek out underneath it.
        draw->AddRectFilled(ImVec2(frequencyLabelMinX, pos.y),
                            ImVec2(frequencyLabelMaxX,
                                   pos.y + ImGui::GetTextLineHeight() + 2.0f * eqScale),
                            ImGui::GetColorU32(transportSurface), 2.0f * eqScale);
        draw->AddText(ImVec2(frequencyInfoX, pos.y + eqPx(1.0f)),
                      showFrequencyFallback ? baseText : muted, frequencyInfoText);
        TransportVisualAudit::RecordGlyphs("eq.frequency", showFrequencyFallback ? baseText : muted,
            ImGui::GetColorU32(transportSurface), ImVec2(frequencyInfoX, pos.y + eqPx(1.0f)), frequencyInfoText);
    } else {
        const float indicatorX = frequencyInfoLeft + frequencyInfoWidth * 0.5f;
        draw->AddTriangleFilled(ImVec2(indicatorX - eqPx(3.0f), pos.y + eqPx(4.0f)),
                                ImVec2(indicatorX + eqPx(3.0f), pos.y + eqPx(4.0f)),
                                ImVec2(indicatorX, pos.y + eqPx(10.0f)), status);
    }
    const bool draggingFrequency = ImGui::IsMouseDown(ImGuiMouseButton_Left) &&
        ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) &&
        (drag.part == DragPart::LeftEndpoint || drag.part == DragPart::RightEndpoint ||
         drag.part == DragPart::Center);
    if (draggingFrequency) {
        const float bubbleHz = drag.part == DragPart::LeftEndpoint ? lowHz :
            (drag.part == DragPart::RightEndpoint ? highHz : settings.centerFreq);
        const float bubbleCenter = drag.part == DragPart::LeftEndpoint ? leftX :
            (drag.part == DragPart::RightEndpoint ? rightX : centerX);
        char bubbleText[48] = {};
        if (bubbleHz >= 1000.0f) {
            if (dragLimited)
                std::snprintf(bubbleText, sizeof(bubbleText), "%s %.1f kHz",
                              L(MagicEQ_LimitedPrefix), bubbleHz / 1000.0f);
            else std::snprintf(bubbleText, sizeof(bubbleText), "%.1f kHz", bubbleHz / 1000.0f);
        } else {
            if (dragLimited)
                std::snprintf(bubbleText, sizeof(bubbleText), "%s %.0f Hz",
                              L(MagicEQ_LimitedPrefix), bubbleHz);
            else std::snprintf(bubbleText, sizeof(bubbleText), "%.0f Hz", bubbleHz);
        }
        const ImVec2 bubbleSize = ImGui::CalcTextSize(bubbleText);
        const float bubbleWidth = bubbleSize.x + 10.0f;
        const float bubbleX = std::clamp(bubbleCenter - bubbleWidth * 0.5f,
                                         pos.x + 4.0f, pos.x + width - bubbleWidth - 4.0f);
        ImDrawList* bubbleDraw = ImGui::GetForegroundDrawList();
        bubbleDraw->AddRectFilled(ImVec2(bubbleX, pos.y - 19.0f),
                                  ImVec2(bubbleX + bubbleWidth, pos.y - 3.0f),
                                  ImGui::GetColorU32(transportSurface), 2.0f);
        bubbleDraw->AddRect(ImVec2(bubbleX, pos.y - 19.0f),
                            ImVec2(bubbleX + bubbleWidth, pos.y - 3.0f),
                            ImGui::GetColorU32(theme.controlAccent), 2.0f);
        bubbleDraw->AddTriangleFilled(ImVec2(bubbleCenter - 3.0f, pos.y - 3.0f),
                                      ImVec2(bubbleCenter + 3.0f, pos.y - 3.0f),
                                      ImVec2(bubbleCenter, pos.y),
                                      ImGui::GetColorU32(theme.controlAccent));
        bubbleDraw->AddText(ImVec2(bubbleX + 5.0f, pos.y - 18.0f), baseText, bubbleText);
    }

    const float modeLeft = pos.x + width - statusWidth;
    // The mode pill must hold the current reading font at any DPI; a fixed
    // 24 px capsule let the label spill out of its own background at 200%.
    const float modeScale = aura::ui::dpi::UiScale();
    const float modeCapsuleTop = pos.y + aura::ui::dpi::ScalePx(4.0f, modeScale);
    const float modeCapsuleBottom = std::max(pos.y + aura::ui::dpi::ScalePx(28.0f, modeScale),
        modeCapsuleTop + std::min(ImGui::GetTextLineHeight() + aura::ui::dpi::ScalePx(2.0f, modeScale),
                                  aura::ui::dpi::ScalePx(24.0f, modeScale)));
    const float modeTextY = modeCapsuleTop +
        std::max(0.0f, (modeCapsuleBottom - modeCapsuleTop - ImGui::GetTextLineHeight()) * 0.5f);
    const auto navyMode = MistBlueChrome::EqModeState(theme, transportSurface, settings.enabled,
        settings.mode == MagicEQMode::Notch, modeHit, modeHit && held);
    const ImVec4 modeBackground = navyStateContrast ? navyMode.button : TransportContrast::Over(
        ImVec4(statusColor.x, statusColor.y, statusColor.z, settings.enabled ? .16f : .10f), transportSurface);
    draw->AddRectFilled(ImVec2(modeLeft + eqPx(1.0f), modeCapsuleTop),
                        ImVec2(pos.x + width - eqPx(4.0f), modeCapsuleBottom),
                        navyStateContrast ? ImGui::GetColorU32(modeBackground) : ImGui::GetColorU32(ImVec4(statusColor.x, statusColor.y, statusColor.z,
                                                   settings.enabled ? 0.16f : 0.10f)), eqPx(4.0f));
    if (navyStateContrast && settings.enabled && settings.mode == MagicEQMode::Pass)
        draw->AddRect(ImVec2(modeLeft + eqPx(1.0f), modeCapsuleTop),
                      ImVec2(pos.x + width - eqPx(4.0f), modeCapsuleBottom),
                      ImGui::GetColorU32(theme.chromeBorder), eqPx(4.0f), 0, eqPx(1.0f));
    const ImU32 modeInk = navyStateContrast ? ImGui::GetColorU32(navyMode.ink) : ImGui::GetColorU32(TransportContrast::ForSurface(
        settings.enabled ? statusColor : ImGui::ColorConvertU32ToFloat4(muted), modeBackground, 4.7));
    const char* modeLabel = GetMagicEQModeLabel(settings.enabled, static_cast<int>(settings.mode));
    const float modeTextWidth = ImGui::CalcTextSize(modeLabel).x;
    if (modeTextWidth + eqPx(8.0f) > statusWidth) {
        modeLabel = !settings.enabled ? L(MagicEQ_ModeBypassCompact)
            : (settings.mode == MagicEQMode::Notch
                ? L(MagicEQ_ModeNotchCompact) : L(MagicEQ_ModePassCompact));
    }
    // The current language's compact word normally fits even at 120 px.
    // At enlarged font scales use a language-neutral shape, never an English initial.
    const bool modeIconOnly = ImGui::CalcTextSize(modeLabel).x + eqPx(8.0f) > statusWidth;
    const ImVec2 labelSize = modeIconOnly ? ImVec2(0.0f, 0.0f) : ImGui::CalcTextSize(modeLabel);
    draw->PushClipRect(ImVec2(modeLeft + eqPx(3.0f), modeCapsuleTop),
                       ImVec2(pos.x + width - eqPx(3.0f), modeCapsuleBottom), true);
    if (modeIconOnly) {
        const float iconX = modeLeft + (statusWidth - eqPx(18.0f)) * 0.5f;
        const ImU32 modeShape = navyStateContrast ? modeInk : (settings.enabled ? status : muted);
        TransportVisualAudit::Record("eq.mode", false, modeShape,
            ImGui::GetColorU32(modeBackground), ImVec2(iconX, modeTextY),
            ImVec2(iconX + eqPx(18.0f), modeTextY + eqPx(16.0f)));
        if (settings.enabled)
            drawSteepnessCurve(draw, ImVec2(iconX, (modeCapsuleTop + modeCapsuleBottom) * 0.5f), settings.mode,
                               settings.steepness, modeShape);
        else
            draw->AddLine(ImVec2(iconX, (modeCapsuleTop + modeCapsuleBottom) * 0.5f),
                          ImVec2(iconX + eqPx(18.0f), (modeCapsuleTop + modeCapsuleBottom) * 0.5f),
                          modeShape, eqPx(1.5f));
    } else {
        const float modeLabelY = aura::ui::TextInk::LabelOrigin(
            ImRect(ImVec2(modeLeft, modeCapsuleTop), ImVec2(pos.x + width, modeCapsuleBottom)),
            modeLabel, ImVec2(0.5f, 0.5f)).y;
        const ImVec2 modeLabelPos(modeLeft + std::max(eqPx(4.0f), (statusWidth - labelSize.x) * 0.5f), modeLabelY);
        draw->AddText(modeLabelPos, modeInk, modeLabel);
        TransportVisualAudit::RecordGlyphs("eq.mode", modeInk, ImGui::GetColorU32(modeBackground),
            modeLabelPos, modeLabel);
    }
    draw->PopClipRect();
    draw->AddLine(ImVec2(pos.x + 1.5f, pos.y + 9.0f), ImVec2(pos.x + 1.5f, pos.y + 23.0f), status, 1.5f);
    draw->AddLine(ImVec2(pos.x + width - 1.5f, pos.y + 9.0f),
                  ImVec2(pos.x + width - 1.5f, pos.y + 23.0f), status, 1.5f);

    if (hovered && settings.invalidInput) {
        HarkenSearch::SetTooltipUngated("%s", L(MagicEQ_InvalidParameters));
    } else if (hovered && rejectionReason != CenterSenseDsp::MagicEQTailReason::None) {
        HarkenSearch::SetTooltipUngated("%s", availabilityReason(rejectionReason));
    } else if (hovered && !settings.enabled &&
               !availabilityFor(settings.steepness).available) {
        HarkenSearch::SetTooltipUngated("%s", availabilityReason(availabilityFor(settings.steepness).reason));
    } else if (steepnessHit) {
        const SlopeDisplay detail = slopeDisplay(settings.steepness, true);
        HarkenSearch::SetTooltipUngated("%s", detail.detail);
    } else if (modeHit) {
        HarkenSearch::SetTooltipUngated("%s", GetMagicEQModeLabel(settings.enabled, static_cast<int>(settings.mode)));
    } else if (hovered) {
        HarkenSearch::SetTooltipUngated("%s", GetMagicEQFrequencyLabel(lowHz, highHz));
    }
#if AURA_BUILD_DIAGNOSTICS && !AURA_INTERNAL_BETA
    g_magicEqQaLastRejectReason = static_cast<int>(rejectionReason);
    g_magicEqQaActiveDragPart = ImGui::IsMouseDown(ImGuiMouseButton_Left)
        ? static_cast<int>(drag.part) : 0;
    if (ThemeInspector::IsCollecting()) {
        const auto zone = [&](const char* key, float x1, float y1, float x2, float y2) {
            ThemeInspector::RegisterZone(ImVec2(x1, y1), ImVec2(x2, y2),
                                         key, nullptr, "src/main.cpp:DrawMagicEQBar");
        };
        zone("transport.magicEQ.leftGrip", leftX - 7.0f, gripTop,
             leftX + 7.0f, gripBottom);
        zone("transport.magicEQ.rightGrip", rightX - 7.0f, gripTop,
             rightX + 7.0f, gripBottom);
        zone("transport.magicEQ.centerGrip", centerX - 7.0f, gripTop,
             centerX + 7.0f, gripBottom);
        zone("transport.magicEQ.mode", pos.x + width - statusWidth, pos.y,
             pos.x + width, pos.y + 32.0f);
        zone("transport.magicEQ.grade", steepnessLeft, pos.y,
             steepnessVisibleRight, gripTop);
        zone("transport.magicEQ.power", markMin.x, markMin.y,
             markMax.x, markMax.y);
    }
#endif
    return changed;
}
