// 响度表：每声道的峰值、RMS 和峰值保持，以及声道标签。
// 函数体从 main.cpp 原样搬来；入口说明见 LoudnessMeter.h。

#include "LoudnessMeter.h"

#include "AppState.h"
#include "MainWaveformView.h"
#include "Theme.h"
#include "ThemeModuleColors.h"
#include "TooltipHoverDelay.h"
#include "WindowsMain.h"
#include "ui/UiScale.h"

#include "imgui.h"
#include "imgui_internal.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

// Channel-label lookup for the loudness meter (F-018 channel naming conventions).
// Returns a short label for (layout, numChannels, ch) or nullptr if the channel
// count has no mapping in the selected layout — caller falls back to "N" numeric.
// Universal: N==1 → "M", N==2 → "L"/"R" regardless of layout.
// Atmos 7.1.x bed labels — shared fallback for layouts that don't define
// their own 10/12-ch naming, so users always see semantic labels instead of "1..12".
static const char* AtmosBedLabel(int numChannels, int ch) {
    static const char* N6[]  = { "L","R","C","LFE","Ls","Rs" };
    static const char* N8[]  = { "L","R","C","LFE","Lss","Rss","Lrs","Rrs" };
    static const char* N10[] = { "L","R","C","LFE","Lss","Rss","Lrs","Rrs","Ltm","Rtm" };
    static const char* N12[] = { "L","R","C","LFE","Lss","Rss","Lrs","Rrs","Ltf","Rtf","Ltr","Rtr" };
    switch (numChannels) {
        case 6:  return N6[ch];
        case 8:  return N8[ch];
        case 10: return N10[ch];
        case 12: return N12[ch];
        default: return nullptr;
    }
}

static const char* GetChannelLabel(MeterChannelLayout layout, int numChannels, int ch) {
    if (ch < 0 || ch >= numChannels) return nullptr;
    if (numChannels == 1) return "M";
    if (numChannels == 2) return (ch == 0) ? "L" : "R";

    switch (layout) {
    case MeterChannelLayout::SMPTE: {
        // Music / broadcast / WAV native order (Pro Tools Music default)
        static const char* N3[] = { "L","R","C" };
        static const char* N4[] = { "L","R","Ls","Rs" };
        static const char* N5[] = { "L","R","C","Ls","Rs" };
        static const char* N6[] = { "L","R","C","LFE","Ls","Rs" };
        static const char* N7[] = { "L","R","C","LFE","Ls","Rs","Cs" };
        static const char* N8[] = { "L","R","C","LFE","Lss","Rss","Lrs","Rrs" };
        switch (numChannels) {
            case 3: return N3[ch];
            case 4: return N4[ch];
            case 5: return N5[ch];
            case 6: return N6[ch];
            case 7: return N7[ch];
            case 8: return N8[ch];
            default: return AtmosBedLabel(numChannels, ch);  // 10/12ch → Atmos bed
        }
    }
    case MeterChannelLayout::Film: {
        // DVD-A / cinema post (C between L/R, LFE last, Pro Tools Film default)
        static const char* N3[] = { "L","C","R" };
        static const char* N5[] = { "L","C","R","Ls","Rs" };
        static const char* N6[] = { "L","C","R","Ls","Rs","LFE" };
        static const char* N8[] = { "L","C","R","Lss","Rss","Lsr","Rsr","LFE" };
        switch (numChannels) {
            case 3: return N3[ch];
            case 5: return N5[ch];
            case 6: return N6[ch];
            case 8: return N8[ch];
            default: return AtmosBedLabel(numChannels, ch);  // 4/7/10/12ch → Atmos bed
        }
    }
    case MeterChannelLayout::DolbyAtmos: {
        return AtmosBedLabel(numChannels, ch);
    }
    case MeterChannelLayout::AmbiX: {
        // Spatial audio ACN + SN3D (1st = 4ch, 2nd = 9ch, 3rd = 16ch)
        static const char* N4[]  = { "W","Y","Z","X" };
        static const char* N9[]  = { "W","Y","Z","X","V","T","R","S","U" };
        static const char* N16[] = { "W","Y","Z","X","V","T","R","S","U","Q","O","M","K","L","N","P" };
        switch (numChannels) {
            case 4:  return N4[ch];
            case 9:  return N9[ch];
            case 16: return N16[ch];
            default: return AtmosBedLabel(numChannels, ch);  // non-Ambisonic channel counts
        }
    }
    case MeterChannelLayout::Numeric:
    default:
        return nullptr;  // always fall back to numeric label
    }
}

// SECTION 11 - Loudness Meter

// Draw loudness meter — theme-driven editorial meter
// Supports mono (1 bar), stereo (L/R), and N-channel (Atmos / Ambisonic / 12-ch)
// Bar count auto-follows numChannels; LED segments + dB digits auto-compress on narrow bars
void DrawLoudnessMeter(const float* peaks, const float* rms, const float* holds,
                       int numChannels, float width, float height, float volume,
                       MeterChannelLayout layout) {
    if (numChannels < 1) numChannels = 1;
    if (numChannels > 64) numChannels = 64; // hard safety cap
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 pos = ImGui::GetCursorScreenPos();
    const bool light = IsLightWaveThemeActive();

    // Post-fader per-channel levels (copied into local buffers)
    float adjPeaks[64], adjRms[64], adjHolds[64];
    for (int ch = 0; ch < numChannels; ++ch) {
        adjPeaks[ch] = peaks[ch] * volume;
        adjRms[ch]   = rms[ch]   * volume;
        adjHolds[ch] = holds[ch] * volume;
    }

    // dB helpers — range -70..0 dB
    auto linToDb = [](float v) -> float {
        if (v <= 0.00001f) return -70.0f;
        return (std::max)(20.0f * log10f(v), -70.0f);
    };
    // Non-linear dB→pixel: expand -20..0 range for pro-audio readability
    auto dbToY = [](float db, float mH) -> float {
        float t;
        if (db >= -20.0f)      t = 0.6f  + (db + 20.0f) / 20.0f * 0.4f;
        else if (db >= -40.0f) t = 0.25f + (db + 40.0f) / 20.0f * 0.35f;
        else                   t = (db + 70.0f) / 30.0f * 0.25f;
        return mH * (1.0f - std::clamp(t, 0.0f, 1.0f));
    };

// OUTER HOUSING (dark recessed panel)
    const auto& meterTheme = ThemeColors::current();
    const auto mixMeterColor = [](const ImVec4& a, const ImVec4& b, float t) -> ImVec4 {
        return ImVec4(
            a.x + (b.x - a.x) * t,
            a.y + (b.y - a.y) * t,
            a.z + (b.z - a.z) * t,
            a.w + (b.w - a.w) * t);
    };
    const auto withMeterAlpha = [](ImVec4 c, float alpha) -> ImVec4 {
        c.w = alpha;
        return c;
    };
    const auto meterU32 = [&](ImVec4 c, float alpha = 1.0f) -> ImU32 {
        return ImGui::GetColorU32(withMeterAlpha(c, alpha));
    };
    const ImVec4 housingBg = light
        ? mixMeterColor(meterTheme.meterBg, ImVec4(1.0f, 1.0f, 1.0f, 1.0f), 0.12f)
        : meterTheme.meterBg;
    const ImVec4 housingBorder = mixMeterColor(meterTheme.chromeBorder, meterTheme.meterBg, 0.35f);
    ImU32 bgCol     = meterU32(housingBg, 1.0f);
    ImU32 borderCol = meterU32(housingBorder, light ? 0.76f : 0.84f);
    dl->AddRectFilled(ImVec2(pos.x, pos.y), ImVec2(pos.x + width, pos.y + height), bgCol, 2.0f);
    dl->AddRect(ImVec2(pos.x, pos.y), ImVec2(pos.x + width, pos.y + height), borderCol, 2.0f, 0, 1.0f);
    // Subtle top bevel
    dl->AddLine(ImVec2(pos.x + 1, pos.y + 1), ImVec2(pos.x + width - 1, pos.y + 1),
                meterU32(mixMeterColor(meterTheme.meterScaleText, ImVec4(1.0f, 1.0f, 1.0f, 1.0f), light ? 0.45f : 0.08f),
                         light ? 0.26f : 0.20f));

// LAYOUT
    float peakTextH  = 14.0f;   // peak hold dB (stable, integer)
    float topH       = peakTextH + 4.0f;  // just one number row
    float bottomH    = 2.0f;    // let meter bars visually run almost to the bottom
    float scaleW     = 0.0f;    // right dB scale labels are intentionally hidden
    float padX = 3.0f;

    float barAreaX = pos.x + padX;
    float barAreaY = pos.y + topH;
    float barAreaW = width - padX * 2 - scaleW;
    float barAreaH = height - topH - bottomH;

    if (barAreaH < 30.0f || barAreaW < 10.0f) {
        ImGui::Dummy(ImVec2(width, height));
        return;
    }

// BAR TRACK BACKGROUNDS (per-channel recessed wells)
    // Gap shrinks as channel count grows so bars stay visible in fixed housing width
    float gap;
    if (numChannels == 1)      gap = 0.0f;
    else if (numChannels == 2) gap = 3.0f;
    else if (numChannels <= 4) gap = 2.0f;
    else if (numChannels <= 8) gap = 1.0f;
    else                       gap = 0.0f;
    float totalGap = gap * (numChannels - 1);
    float barW = (barAreaW - totalGap) / (float)numChannels;
    if (barW < 1.0f) { barW = std::max(1.0f, barAreaW / (float)numChannels); gap = 0.0f; }

    float xArr[64];
    for (int ch = 0; ch < numChannels; ++ch)
        xArr[ch] = barAreaX + ch * (barW + gap);

    ImU32 wellBg = meterU32(mixMeterColor(meterTheme.meterBg, meterTheme.mainWindowBG, light ? 0.10f : 0.16f), 1.0f);
    ImU32 wellBorder = meterU32(mixMeterColor(meterTheme.chromeBorder, meterTheme.meterBg, 0.22f), light ? 0.54f : 0.68f);

    auto drawWell = [&](float x, float w) {
        dl->AddRectFilled(ImVec2(x, barAreaY), ImVec2(x + w, barAreaY + barAreaH), wellBg, 1.0f);
        dl->AddRect(ImVec2(x, barAreaY), ImVec2(x + w, barAreaY + barAreaH), wellBorder, 1.0f);
        // Inner shadow only if bar wide enough to see depth (≥3px)
        if (w >= 3.0f) {
            dl->AddLine(ImVec2(x + 1, barAreaY + 1), ImVec2(x + w - 1, barAreaY + 1),
                        meterU32(mixMeterColor(meterTheme.mainWindowBG, meterTheme.meterBg, 0.42f), light ? 0.10f : 0.34f));
            dl->AddLine(ImVec2(x + 1, barAreaY + 1), ImVec2(x + 1, barAreaY + barAreaH - 1),
                        meterU32(mixMeterColor(meterTheme.mainWindowBG, meterTheme.meterBg, 0.48f), light ? 0.08f : 0.26f));
        }
    };
    for (int ch = 0; ch < numChannels; ++ch) drawWell(xArr[ch], barW);

// SCALE MARKINGS
    static const float kDbMarksFull[]    = {0, -6, -12, -18, -24, -30, -40, -50, -70};
    static const float kDbMarksCompact[] = {0, -6, -18, -30, -50, -70};
    static const float kDbMarksTight[]   = {0, -12, -24, -40, -70};
    const float* dbMarks = kDbMarksFull;
    int dbMarkCount = (int)(sizeof(kDbMarksFull) / sizeof(kDbMarksFull[0]));
    if (barAreaH < 58.0f) {
        dbMarks = kDbMarksTight;
        dbMarkCount = (int)(sizeof(kDbMarksTight) / sizeof(kDbMarksTight[0]));
    } else if (barAreaH < 86.0f) {
        dbMarks = kDbMarksCompact;
        dbMarkCount = (int)(sizeof(kDbMarksCompact) / sizeof(kDbMarksCompact[0]));
    }
    ImU32 scaleLineCol = meterU32(mixMeterColor(meterTheme.meterBg, meterTheme.meterScaleText, 0.24f), light ? 0.42f : 0.34f);
    ImU32 clipLineCol  = meterU32(mixMeterColor(meterTheme.meterClip, meterTheme.meterWarning, 0.28f), light ? 0.82f : 0.70f);

    for (int markIdx = 0; markIdx < dbMarkCount; ++markIdx) {
        float db = dbMarks[markIdx];
        float y = barAreaY + dbToY(db, barAreaH);
        bool isClip = (db == 0.0f);

        // Tick across bars
        dl->AddLine(ImVec2(barAreaX, y), ImVec2(barAreaX + barAreaW, y),
                    isClip ? clipLineCol : scaleLineCol, isClip ? 1.0f : 0.5f);

    }

// SEGMENT COLORS (theme-driven, restrained progression)
    auto segmentColor = [&](float db) -> ImU32 {
        struct Stop { float db; ImVec4 color; };
        const Stop stops[] = {
            {   0.0f, meterTheme.meterClip },
            {  -6.0f, mixMeterColor(meterTheme.meterWarning, meterTheme.meterClip, 0.32f) },
            { -18.0f, meterTheme.meterWarning },
            { -32.0f, meterTheme.meterMid },
            { -70.0f, meterTheme.meterBase },
        };
        constexpr int kStopCount = (int)(sizeof(stops) / sizeof(stops[0]));
        if (db >= stops[0].db) return meterU32(stops[0].color);
        if (db <= stops[kStopCount - 1].db) return meterU32(stops[kStopCount - 1].color);
        for (int i = 0; i < kStopCount - 1; ++i) {
            if (db <= stops[i].db && db >= stops[i + 1].db) {
                float t = (db - stops[i + 1].db) / (stops[i].db - stops[i + 1].db);
                return meterU32(mixMeterColor(stops[i + 1].color, stops[i].color, t));
            }
        }
        return meterU32(meterTheme.meterBase);
    };

// DRAW ONE METER BAR
    const int totalSegments = 56;
    const float segGap = 1.0f;
    const float barInset = 2.0f;

    auto drawBar = [&](float wellX, float wellW, float peak, float rms, float hold,
                       float& outPeakDb, float& outRmsDb) {
        float peakDb = linToDb(peak);
        float rmsDb  = linToDb(rms);
        float holdDb = linToDb(hold);
        outPeakDb = peakDb;
        outRmsDb  = rmsDb;

        float bx = wellX + barInset;
        float bw = wellW - barInset * 2;
        if (bw < 4.0f) { bx = wellX + 1; bw = wellW - 2; }

        const ImU32 inactiveSegCol = meterU32(
            mixMeterColor(meterTheme.meterBg, meterTheme.meterBase, light ? 0.08f : 0.12f),
            light ? 0.28f : 0.20f);

        // RMS bar — segmented with restrained idle track
        for (int i = 0; i < totalSegments; i++) {
            float segDbLo = -70.0f + (70.0f * i / totalSegments);
            float segDbHi = -70.0f + (70.0f * (i + 1) / totalSegments);

            float y0 = barAreaY + dbToY(segDbHi, barAreaH);
            float y1 = barAreaY + dbToY(segDbLo, barAreaH);
            if (y1 - y0 < 1.5f) y1 = y0 + 1.5f;

            dl->AddRectFilled(ImVec2(bx, y0 + segGap), ImVec2(bx + bw, y1), inactiveSegCol, 1.0f);
            if (rmsDb >= segDbLo) {
                ImU32 col = segmentColor((segDbLo + segDbHi) * 0.5f);
                dl->AddRectFilled(ImVec2(bx, y0 + segGap), ImVec2(bx + bw, y1), col, 1.0f);
                dl->AddLine(ImVec2(bx, y0 + segGap), ImVec2(bx, y1), meterU32(mixMeterColor(meterTheme.meterScaleText, meterTheme.meterBg, 0.28f), 0.18f));
            }
        }

        // Peak transient overlay (dimmed above RMS)
        if (peakDb > rmsDb + 0.5f) {
            for (int i = 0; i < totalSegments; i++) {
                float segDbLo = -70.0f + (70.0f * i / totalSegments);
                float segDbHi = -70.0f + (70.0f * (i + 1) / totalSegments);
                if (segDbHi < rmsDb || segDbLo > peakDb) continue;
                float y0 = barAreaY + dbToY(segDbHi, barAreaH);
                float y1 = barAreaY + dbToY(segDbLo, barAreaH);
                if (y1 - y0 < 1.5f) y1 = y0 + 1.5f;
                ImU32 col = segmentColor((segDbLo + segDbHi) * 0.5f);
                dl->AddRectFilled(ImVec2(bx, y0 + segGap), ImVec2(bx + bw, y1), (col & 0x00FFFFFF) | (light ? (82u << 24) : (58u << 24)), 1.0f);
            }
        }

        // Peak hold line (2px, bright)
        if (holdDb > -69.0f) {
            float holdY = barAreaY + dbToY(holdDb, barAreaH);
            ImU32 holdCol = (holdDb >= -1.0f)
                ? meterU32(meterTheme.meterClip, light ? 0.98f : 0.92f)
                : meterU32(meterTheme.meterWarning, light ? 0.96f : 0.90f);
            dl->AddRectFilled(ImVec2(bx, holdY - 1.0f), ImVec2(bx + bw, holdY + 1.0f), holdCol);
        }
    };

// RUN METER BARS
    float peakDbs[64], rmsDbs[64];
    for (int ch = 0; ch < numChannels; ++ch) {
        drawBar(xArr[ch], barW, adjPeaks[ch], adjRms[ch], adjHolds[ch],
                peakDbs[ch], rmsDbs[ch]);
    }

// NUMERIC READOUT (peak hold dB — stable, integer, one row)
    // 3-tier adaptive font per F-018 Plan C:
    //   barW >= 24px → 13px default font, full "%.0f"  ("-70")
    //   barW 14-24px → 10px small font, full "%.0f"    ("-70")
    //   barW  8-14px → 10px small font, 2-char stripped (drop sign: "70", "18", "9")
    //   barW  < 8px  → hide per-channel; show single max-peak centered above all bars
    {
        ImU32 numCol     = meterU32(mixMeterColor(meterTheme.meterScaleText, meterTheme.interfaceText, 0.18f), light ? 0.96f : 0.92f);
        ImU32 numClipCol = meterU32(meterTheme.meterClip, light ? 0.98f : 0.94f);
        float rowY = pos.y + 3.0f;

        ImFont* smallFont = GetUIMeterFont();
        const float smallSize = 10.0f;
        const bool useSmall = (barW < 24.0f) && smallFont && smallFont != GetUIFontRegular();

        if (barW >= 8.0f) {
            char buf[8];
            for (int ch = 0; ch < numChannels; ++ch) {
                float holdDb = linToDb(adjHolds[ch]);
                // Stripped 2-char form when very narrow — drop sign (dB is always <= 0 in meters)
                if (barW < 14.0f) {
                    snprintf(buf, sizeof(buf), "%.0f", std::abs(holdDb));
                } else {
                    snprintf(buf, sizeof(buf), "%.0f", holdDb);
                }
                ImU32 col = (holdDb >= -0.3f) ? numClipCol : numCol;
                if (useSmall) {
                    ImVec2 sz = smallFont->CalcTextSizeA(smallSize, FLT_MAX, 0.0f, buf);
                    if (sz.x > barW + 1.0f) continue;  // still doesn't fit — skip
                    dl->AddText(smallFont, smallSize,
                                ImVec2(xArr[ch] + (barW - sz.x) * 0.5f, rowY), col, buf);
                } else {
                    ImVec2 sz = ImGui::CalcTextSize(buf);
                    if (sz.x > barW + 1.0f) continue;
                    dl->AddText(ImVec2(xArr[ch] + (barW - sz.x) * 0.5f, rowY), col, buf);
                }
            }
        } else {
            // barW < 8 — hide per-channel; show single max-peak readout centered above all bars
            float maxHold = 0.0f;
            for (int ch = 0; ch < numChannels; ++ch)
                if (adjHolds[ch] > maxHold) maxHold = adjHolds[ch];
            float holdDb = linToDb(maxHold);
            char buf[16];
            snprintf(buf, sizeof(buf), "%.0f", holdDb);
            ImU32 col = (holdDb >= -0.3f) ? numClipCol : numCol;
            if (useSmall) {
                ImVec2 s = smallFont->CalcTextSizeA(smallSize, FLT_MAX, 0.0f, buf);
                float cx = pos.x + (width - scaleW) * 0.5f;
                dl->AddText(smallFont, smallSize, ImVec2(cx - s.x * 0.5f, rowY), col, buf);
            } else {
                ImVec2 s = ImGui::CalcTextSize(buf);
                float cx = pos.x + (width - scaleW) * 0.5f;
                dl->AddText(ImVec2(cx - s.x * 0.5f, rowY), col, buf);
            }
        }
    }

// CHANNEL LABELS (bottom)
    // Adaptive font: barW >= 24 → 13px default; barW < 24 → 10px small font.
    // Small font lets 3-char labels ("LFE","Lss","Rrs","Ltf") fit in ~6-7px bars.
    {
        ImU32 labelCol = meterU32(mixMeterColor(meterTheme.meterScaleText, meterTheme.interfaceText, 0.12f), light ? 0.90f : 0.84f);

        ImFont* smallFont = GetUIMeterFont();
        const float smallSize = 10.0f;
        const bool useSmall = (barW < 24.0f) && smallFont && smallFont != GetUIFontRegular();
        const float labelTextH = useSmall ? smallSize : ImGui::GetFontSize();
        const float labelY = pos.y + height - labelTextH - 1.0f;

        auto measureLabel = [&](const char* s) -> ImVec2 {
            if (useSmall) return smallFont->CalcTextSizeA(smallSize, FLT_MAX, 0.0f, s);
            return ImGui::CalcTextSize(s);
        };
        // Resolve label: layout preset (L/R/C/LFE/Ls/Rs/Ltf/...); numeric only if layout == Numeric
        auto labelFor = [&](int ch) -> std::string {
            const char* preset = GetChannelLabel(layout, numChannels, ch);
            if (preset) return preset;
            return std::to_string(ch + 1);
        };
        // Abbreviate: "LFE" → "L", "Lss" → "L", "Rrs" → "R", "Ltf" → "L".
        // Used when full label doesn't fit in current bar width.
        auto abbrevLabel = [](const std::string& s) -> std::string {
            if (s.empty()) return s;
            return std::string(1, s[0]);
        };
        // Tolerance: allow label to spill into half the gap on each side (full gap overlap ok).
        const float labelFitWidth = barW + gap;
        auto drawLabel = [&](int ch, const char* s) {
            ImVec2 sz = measureLabel(s);
            if (sz.x > labelFitWidth) return;
            ImVec2 p(xArr[ch] + (barW - sz.x) * 0.5f, labelY);
            if (useSmall) dl->AddText(smallFont, smallSize, p, labelCol, s);
            else          dl->AddText(p, labelCol, s);
        };

        // Always attempt per-channel semantic labels. For each channel:
        //   1. Try the full layout label ("LFE", "Lss", "Rrs" etc.)
        //   2. If it doesn't fit, try the single-char abbreviation ("L", "R")
        //   3. If still doesn't fit, skip (too narrow even for 1 char)
        for (int ch = 0; ch < numChannels; ++ch) {
            std::string full = labelFor(ch);
            ImVec2 fullSz = measureLabel(full.c_str());
            if (fullSz.x <= labelFitWidth) {
                drawLabel(ch, full.c_str());
                continue;
            }
            // Full too wide — try single-char abbreviation (preserves semantic vs "1")
            if (full.size() > 1) {
                std::string abbrev = abbrevLabel(full);
                drawLabel(ch, abbrev.c_str());
            }
        }
    }

    ImGui::Dummy(ImVec2(width, height));
    if (HoveredForHelp()) {
        if (numChannels == 1) {
            HarkenSearch::SetTooltip(L(Main_PeakRmsTip), peakDbs[0], rmsDbs[0]);
        } else if (numChannels == 2) {
            HarkenSearch::SetTooltip(L(Main_PeakRmsLRTip),
                              peakDbs[0], rmsDbs[0], peakDbs[1], rmsDbs[1]);
        } else {
            // Multi-channel: list all channels
            char tip[2048];
            int off = 0;
            for (int ch = 0; ch < numChannels && off < (int)sizeof(tip) - 1; ++ch) {
                off += snprintf(tip + off, sizeof(tip) - off,
                                "Ch%d: Peak %.1f / RMS %.1f dB%s",
                                ch + 1, peakDbs[ch], rmsDbs[ch],
                                (ch + 1 < numChannels) ? "\n" : "");
            }
            HarkenSearch::SetTooltip("%s", tip);
        }
    }
}
