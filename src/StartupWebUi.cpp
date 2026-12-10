#include "StartupWebUi.h"

#include "AppState.h"
#include "AvatarCropper.h"
#include "Localization.h"
#include "StartupLoadingMascotArt.h"
#include "Theme.h"
#include "WelcomeGreeting.h"
#include "platform/filesystem.h"
#include "platform/system.h"
#include "platform/text_encoding.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <cwchar>

namespace HarkenSearch::StartupWebUi {

using Platform::TextEncoding::Utf8ToWidePermissive;

static constexpr wchar_t SUB_W_T[] = L"Preparing your sound workspace...";

static ImVec4 MixStartupColor(const ImVec4& a, const ImVec4& b, float t) {
    return ImVec4(
        a.x + (b.x - a.x) * t,
        a.y + (b.y - a.y) * t,
        a.z + (b.z - a.z) * t,
        1.0f);
}

StartupThemeAccents ResolveStartupThemeAccents(const AppSettings& settings) {
    StartupThemeAccents out{
        ImVec4(0.56f, 0.83f, 0.96f, 1.0f),
        ImVec4(0.98f, 0.62f, 0.70f, 1.0f),
        32
    };

    if (settings.useCustomColors) {
        out.accentA = settings.customAccentColor;
        out.accentB = MixStartupColor(settings.customAccentColor, ImVec4(1.0f, 1.0f, 1.0f, 1.0f), 0.35f);
        out.themedParticleChance = 46;
        return out;
    }

    switch (settings.theme) {
        case AppTheme::Ocean:
            out.accentA = ImVec4(0.00f, 0.74f, 0.83f, 1.0f); // #00BCD3 — aurora teal (matches resultsSelection)
            out.accentB = ImVec4(0.17f, 0.89f, 0.95f, 1.0f); // #2BE4F1 — bright aurora cyan (resultsPlayedText)
            out.themedParticleChance = 42;
            break;
        case AppTheme::RoseCedar:
            out.accentA = ImVec4(0.84f, 0.47f, 0.59f, 1.0f);
            out.accentB = ImVec4(0.80f, 0.63f, 0.54f, 1.0f);
            out.themedParticleChance = 54;
            break;
        case AppTheme::Custom:
            out.accentA = settings.customAccentColor;
            out.accentB = MixStartupColor(settings.customAccentColor, ImVec4(1.0f, 1.0f, 1.0f, 1.0f), 0.35f);
            out.themedParticleChance = 46;
            break;
        case AppTheme::LapisBlue:
            out.accentA = ImVec4(0.41f, 0.60f, 0.78f, 1.0f); // #6898c8 — lapis steel blue
            out.accentB = ImVec4(0.54f, 0.72f, 0.88f, 1.0f); // #8ab8e0 — sky blue highlight
            out.themedParticleChance = 40;
            break;
        case AppTheme::JadeMist:
            out.accentA = ImVec4(0.14f, 0.43f, 0.41f, 1.0f); // #246e68 — jade teal
            out.accentB = ImVec4(0.79f, 0.58f, 0.52f, 1.0f); // #ca9584 — warm coral
            out.themedParticleChance = 44;
            break;
        case AppTheme::Dark:
        default:
            out.accentA = ImVec4(0.44f, 0.60f, 0.76f, 1.0f);
            out.accentB = ImVec4(0.52f, 0.68f, 0.78f, 1.0f);
            out.themedParticleChance = 54;
            break;
    }

    return out;
}

static std::wstring BuildJsRgbaPrefix(const ImVec4& c) {
    const int r = (int)std::round(std::clamp(c.x, 0.0f, 1.0f) * 255.0f);
    const int g = (int)std::round(std::clamp(c.y, 0.0f, 1.0f) * 255.0f);
    const int b = (int)std::round(std::clamp(c.z, 0.0f, 1.0f) * 255.0f);
    wchar_t buf[64] = {};
    std::swprintf(buf, sizeof(buf) / sizeof(*buf), L"rgba(%d, %d, %d, ", r, g, b);
    return std::wstring(buf);
}

static std::wstring BuildCssRgbTriplet(const ImVec4& c) {
    const int r = (int)std::round(std::clamp(c.x, 0.0f, 1.0f) * 255.0f);
    const int g = (int)std::round(std::clamp(c.y, 0.0f, 1.0f) * 255.0f);
    const int b = (int)std::round(std::clamp(c.z, 0.0f, 1.0f) * 255.0f);
    wchar_t buf[48] = {};
    std::swprintf(buf, sizeof(buf) / sizeof(*buf), L"%d, %d, %d", r, g, b);
    return std::wstring(buf);
}

static std::wstring BuildCssRgba(const ImVec4& c, float alpha) {
    const int r = (int)std::round(std::clamp(c.x, 0.0f, 1.0f) * 255.0f);
    const int g = (int)std::round(std::clamp(c.y, 0.0f, 1.0f) * 255.0f);
    const int b = (int)std::round(std::clamp(c.z, 0.0f, 1.0f) * 255.0f);
    wchar_t buf[96] = {};
    std::swprintf(buf, sizeof(buf) / sizeof(*buf), L"rgba(%d, %d, %d, %.3f)",
                 r, g, b, std::clamp(alpha, 0.0f, 1.0f));
    return std::wstring(buf);
}

static std::string Base64EncodeStartupAsset(const std::string& bytes) {
    static constexpr char kTable[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((bytes.size() + 2) / 3) * 4);
    uint32_t val = 0;
    int valb = -6;
    for (unsigned char c : bytes) {
        val = (val << 8) + c;
        valb += 8;
        while (valb >= 0) {
            out.push_back(kTable[(val >> valb) & 0x3F]);
            valb -= 6;
        }
    }
    if (valb > -6) out.push_back(kTable[((val << 8) >> (valb + 8)) & 0x3F]);
    while (out.size() % 4) out.push_back('=');
    return out;
}

static bool ReadBinaryFile(const std::string& pathUtf8, std::string& outBytes) {
    outBytes.clear();
    const auto bytes = Platform::FileSystem::ReadFileBytes(pathUtf8);
    if (bytes.empty()) return false;
    outBytes.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    return true;
}

static std::string BuildStartupBrandLogoDataUri() {
#ifdef _WIN32
    const std::string relativePath = "assets\\logos\\brand\\harken-search-menu-wordmark-orange.png";
    const std::string executableAsset = Platform::GetExeDir() + "\\" + relativePath;
#else
    const std::string relativePath = "assets/logos/brand/harken-search-menu-wordmark-orange.png";
    const std::string executableAsset = Platform::GetExeDir() + "/" + relativePath;
#endif
    const std::string candidates[] = {
        executableAsset,
        relativePath,
    };
    for (const std::string& path : candidates) {
        std::string pngBytes;
        if (ReadBinaryFile(path, pngBytes))
            return "data:image/png;base64," + Base64EncodeStartupAsset(pngBytes);
    }
    return {};
}

static void AppendStartupBrandLogoCss(std::wstring& html) {
    const std::string logoDataUri = BuildStartupBrandLogoDataUri();
    if (logoDataUri.empty()) return; // Preserve the visible Harken Search text.
    html += L".brand-word{background-image:url('" + Utf8ToWidePermissive(logoDataUri) +
        L"');background-repeat:no-repeat;background-position:left center;"
        L"background-size:290px auto;width:290px;height:44px;"
        L"color:transparent!important;font-size:0!important;text-shadow:none!important;}\n";
    html += L"@media(max-width:640px){.brand-word{background-size:220px auto;width:220px;height:36px;}}\n";
}

// Shared startup mascot: the loading page and the welcome page mount the same
// inline SVG, so slot metrics and motion live in one place.
static void AppendStartupMascotCss(std::wstring& html) {
    html += LR"HTML_MASCOT_CSS(
    .startup-loading-mascot-slot {
      position: relative; z-index: 1;
      width: 86px; height: 86px; margin: 0 0 22px;
      display: grid; place-items: center;
    }
    .startup-loading-mascot {
      display: block; width: 74px; height: 74px; overflow: visible;
    }
    .startup-loading-mascot-antenna {
      animation: startupMascotAntenna 3.2s ease-in-out infinite;
    }
    .startup-loading-mascot-antenna-warmth {
      animation: startupMascotWarmth 3.2s ease-in-out infinite;
    }
    .startup-loading-mascot-eyes {
      transform-box: view-box;
      transform-origin: 50% 47.2%;
      animation: startupMascotEyes 3.2s ease-in-out infinite;
    }
    @keyframes startupMascotAntenna {
      0%, 53.125%, 100% { transform: translateY(0); }
      4.6875% { transform: translateY(-1.2px); }
    }
    @keyframes startupMascotWarmth {
      0%, 53.125%, 100% { opacity: 0; }
      4.6875% { opacity: .93; }
    }
    @keyframes startupMascotEyes {
      0%, 53.125%, 58.125%, 65%, 100% { transform: translateX(0) scaleY(1); }
      3.75%, 28.75% { transform: translateX(-2.9px) scaleY(1); }
      38.75%, 45.9375% { transform: translateX(2.3px) scaleY(1); }
      60.625% { transform: translateX(0) scaleY(.25); }
    }
    @media (prefers-reduced-motion: reduce) {
      .startup-loading-mascot-antenna,
      .startup-loading-mascot-antenna-warmth,
      .startup-loading-mascot-eyes {
        animation: none;
      }
    }
)HTML_MASCOT_CSS";
}

// The startup pages show the shared mascot only while the user has no personal
// avatar. Once an avatar was uploaded or a built-in one was picked, that avatar
// takes the slot; "automatic" (index 0) still counts as not set.
static bool StartupHasPersonalAvatar(const AppSettings& settings) {
    if (settings.hasCustomAvatar) return true;
    return settings.diceBearAvatarIndex >= 1 && settings.diceBearAvatarIndex <= 36;
}

static int ResolveStartupAvatarIndex(const AppSettings& settings) {
    if (settings.diceBearAvatarIndex >= 1 && settings.diceBearAvatarIndex <= 36)
        return settings.diceBearAvatarIndex;
    uint32_t h = 2166136261u;
    const std::string seed = settings.userName.empty() ? std::string("Harken Search") : settings.userName;
    for (unsigned char c : seed) {
        h ^= c;
        h *= 16777619u;
    }
    return 1 + (int)(h % 36u);
}

static std::string StartupSvgRgba(float r, float g, float b, float a) {
    char buf[64] = {};
    std::snprintf(buf, sizeof(buf), "rgba(%d,%d,%d,%.3f)",
                  (int)std::lround(std::clamp(r, 0.0f, 1.0f) * 255.0f),
                  (int)std::lround(std::clamp(g, 0.0f, 1.0f) * 255.0f),
                  (int)std::lround(std::clamp(b, 0.0f, 1.0f) * 255.0f),
                  std::clamp(a, 0.0f, 1.0f));
    return std::string(buf);
}

// Mirrors RenderSettingsBuiltinAvatar with the same numbers at 1 px = 1 unit, so
// the startup page shows exactly the avatar the settings page previews.
static std::string BuildStartupBuiltinAvatarSvg(int avatarIndex) {
    const int idx = std::clamp(avatarIndex, 1, 36);
    const float hue = (float)(idx - 1) / 36.0f;
    float accentHue = hue + 0.09f;
    if (accentHue > 1.0f) accentHue -= 1.0f;
    float br = 0.0f, bg = 0.0f, bb = 0.0f;
    float ar = 0.0f, ag = 0.0f, ab = 0.0f;
    ImGui::ColorConvertHSVtoRGB(hue, 0.50f, 0.56f, br, bg, bb);
    ImGui::ColorConvertHSVtoRGB(accentHue, 0.34f, 0.86f, ar, ag, ab);

    const float cx = 37.0f, cy = 37.0f, R = 35.0f;
    const std::string bgFill = StartupSvgRgba(br, bg, bb, 1.0f);
    const std::string faceFill = StartupSvgRgba(ar, ag, ab, 1.0f);
    const std::string inkFill = StartupSvgRgba(34.0f / 255.0f, 42.0f / 255.0f, 56.0f / 255.0f, 230.0f / 255.0f);
    const std::string cheekFill = StartupSvgRgba(1.0f, 132.0f / 255.0f, 150.0f / 255.0f, 96.0f / 255.0f);
    const std::string hairFill = StartupSvgRgba(46.0f / 255.0f, 48.0f / 255.0f, 70.0f / 255.0f, 222.0f / 255.0f);
    const std::string hiStroke = StartupSvgRgba(1.0f, 1.0f, 1.0f, 58.0f / 255.0f);

    auto pt = [](float x, float y) {
        char b[40] = {};
        std::snprintf(b, sizeof(b), "%.2f %.2f", x, y);
        return std::string(b);
    };
    auto circle = [](float x, float y, float r, const std::string& fill) {
        char b[160] = {};
        std::snprintf(b, sizeof(b), "<circle cx=\"%.2f\" cy=\"%.2f\" r=\"%.2f\" fill=\"%s\"/>",
                      x, y, r, fill.c_str());
        return std::string(b);
    };

    std::string svg =
        "<svg class=\"startup-loading-avatar\" viewBox=\"0 0 74 74\" "
        "preserveAspectRatio=\"xMidYMid meet\" aria-hidden=\"true\" focusable=\"false\" "
        "xmlns=\"http://www.w3.org/2000/svg\">";
    svg += circle(cx, cy, R, bgFill);
    svg += circle(cx - R * 0.22f, cy + R * 0.04f, R * 0.62f, faceFill);
    svg += circle(cx + R * 0.18f, cy + R * 0.02f, R * 0.58f, faceFill);

    const float hairSweep = ((idx % 5) - 2) * R * 0.08f;
    const float hairCx = cx + hairSweep, hairCy = cy - R * 0.02f, hairR = R * 0.70f;
    std::string hair = "M" + pt(hairCx + std::cos(3.50f) * hairR, hairCy + std::sin(3.50f) * hairR);
    for (int i = 1; i <= 18; ++i) {
        const float a = 3.50f + (5.95f - 3.50f) * (float)i / 18.0f;
        hair += "L" + pt(hairCx + std::cos(a) * hairR, hairCy + std::sin(a) * hairR);
    }
    hair += "L" + pt(cx + R * 0.58f, cy - R * 0.08f);
    hair += "L" + pt(cx - R * 0.56f, cy + R * 0.02f);
    hair += "Z";
    svg += "<path d=\"" + hair + "\" fill=\"" + hairFill + "\"/>";

    const float eyeY = cy - R * 0.02f;
    const float eyeDx = R * (0.20f + (idx % 3) * 0.025f);
    svg += circle(cx - eyeDx, eyeY, R * 0.055f, inkFill);
    svg += circle(cx + eyeDx, eyeY, R * 0.055f, inkFill);
    svg += circle(cx - R * 0.34f, cy + R * 0.18f, R * 0.10f, cheekFill);
    svg += circle(cx + R * 0.34f, cy + R * 0.18f, R * 0.10f, cheekFill);

    if ((idx % 2) == 0) {
        svg += "<path d=\"M" + pt(cx - R * 0.16f, cy + R * 0.23f) +
               "C" + pt(cx - R * 0.06f, cy + R * 0.34f) +
               " " + pt(cx + R * 0.08f, cy + R * 0.34f) +
               " " + pt(cx + R * 0.18f, cy + R * 0.23f) +
               "\" fill=\"none\" stroke=\"" + inkFill + "\" stroke-width=\"1.7\"/>";
    } else {
        svg += "<path d=\"M" + pt(cx - R * 0.13f, cy + R * 0.25f) +
               "L" + pt(cx + R * 0.13f, cy + R * 0.25f) +
               "\" fill=\"none\" stroke=\"" + inkFill + "\" stroke-width=\"1.6\"/>";
    }
    svg += "<circle cx=\"37\" cy=\"37\" r=\"34.2\" fill=\"none\" stroke=\"" + hiStroke +
           "\" stroke-width=\"1\"/>";
    svg += "</svg>";
    return svg;
}

// Empty markup means "keep the shared mascot".
static std::string BuildStartupAvatarMarkup(const AppSettings& settings) {
    if (!StartupHasPersonalAvatar(settings)) return {};
    if (settings.hasCustomAvatar) {
        std::string pngBytes;
        if (ReadBinaryFile(GetCustomAvatarPathUtf8(), pngBytes)) {
            return "<img class=\"startup-loading-avatar\" alt=\"\" src=\"data:image/png;base64," +
                   Base64EncodeStartupAsset(pngBytes) + "\">";
        }
    }
    // An explicit pick, or a profile whose picture file is gone: show the face
    // the settings page would preview for this user.
    return BuildStartupBuiltinAvatarSvg(ResolveStartupAvatarIndex(settings));
}

static void AppendStartupAvatarCss(std::wstring& html) {
    html += LR"HTML_AVATAR_CSS(
    .startup-loading-avatar {
      display: block; width: 74px; height: 74px; border-radius: 50%; overflow: hidden;
    }
    img.startup-loading-avatar {
      object-fit: cover; background: rgba(255, 255, 255, .045);
      box-shadow: inset 0 0 0 1px rgba(255, 255, 255, .11);
    }
)HTML_AVATAR_CSS";
}

static std::string JsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 16);
    for (char c : s) {
        switch (c) {
        case '\\': out += "\\\\"; break;
        case '"':  out += "\\\""; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if ((unsigned char)c < 0x20) {
                char buf[8];
                snprintf(buf, sizeof(buf), "\\u%04x", (unsigned char)c);
                out += buf;
            } else {
                out.push_back(c);
            }
        }
    }
    return out;
}

std::wstring BuildProgressScript(int loaded, int total, const std::string& message) {
    return L"window.updateProgress(" + std::to_wstring(loaded) + L", " +
           std::to_wstring(total) + L", \"" + Utf8ToWidePermissive(JsonEscape(message)) + L"\");";
}

// Loading-page HTML: energy-vortex particles and progress updates.

std::wstring BuildFlashUiLoadingHtml(const AppSettings& settings) {
    const StartupThemeAccents themeAccents = ResolveStartupThemeAccents(settings);
    const ThemeColorScheme& startupTheme = ThemeColors::current();
    const ImVec4 welcomeBackground = kWelcomeBackgroundColor.Resolve(startupTheme);
    const ImVec4 welcomeText = kWelcomeTextColor.Resolve(startupTheme);
    const ImVec4 welcomeAccent = kWelcomeAccentColor.Resolve(startupTheme);
    const bool useLightStartupChrome = DeriveWelcomeText(startupTheme).x == 0.0f;
    const ImVec4 cardShade = ImVec4(1.0f - welcomeText.x, 1.0f - welcomeText.y, 1.0f - welcomeText.z, 1.0f);
    auto mixColor = [](const ImVec4& a, const ImVec4& b, float t) -> ImVec4 {
        return ImVec4(
            a.x + (b.x - a.x) * t,
            a.y + (b.y - a.y) * t,
            a.z + (b.z - a.z) * t,
            a.w + (b.w - a.w) * t);
    };
    const bool isRoseCedarStartup = !settings.useCustomColors && settings.theme == AppTheme::RoseCedar;
    const bool isJadeMistStartup = !settings.useCustomColors && settings.theme == AppTheme::JadeMist;
    const std::wstring themeAccent = BuildJsRgbaPrefix(startupTheme.waveformColor);
    const std::wstring themeAccentSoft = BuildJsRgbaPrefix(startupTheme.waveformSecondaryColor);
    const std::wstring themeMist = BuildJsRgbaPrefix(startupTheme.resultsSecondaryText);
    const std::wstring themeChrome = BuildJsRgbaPrefix(startupTheme.chromeBorder);
    const std::wstring themeTextGlow = BuildJsRgbaPrefix(startupTheme.interfaceText);
    const std::wstring themePrimaryRgb = BuildCssRgbTriplet(startupTheme.waveformColor);
    const std::wstring themeSecondaryRgb = BuildCssRgbTriplet(startupTheme.waveformSecondaryColor);
    const std::wstring themedParticleChance = std::to_wstring(themeAccents.themedParticleChance);
    const std::wstring tokenMainBg = BuildCssRgba(welcomeBackground, 1.0f);
    const std::wstring tokenCardBg = BuildCssRgba(startupTheme.dialogBG, 0.58f);
    const std::wstring tokenBorder = BuildCssRgba(startupTheme.chromeBorder, 0.34f);
    const std::wstring tokenBorderSoft = BuildCssRgba(startupTheme.waveformPanelBorder, 0.22f);
    const std::wstring tokenText = BuildCssRgba(welcomeText, 1.0f);
    const std::wstring tokenTextMuted = tokenText;
    const std::wstring tokenWave = BuildCssRgba(welcomeAccent, 1.0f);
    const std::wstring tokenWaveSoft = BuildCssRgba(welcomeAccent, 0.65f);
    const std::wstring tokenCardShadow = BuildCssRgba(
        useLightStartupChrome
            ? mixColor(startupTheme.chromeBorder, startupTheme.mainWindowBG, 0.34f)
            : ImVec4(0.0f, 0.0f, 0.0f, 1.0f),
        useLightStartupChrome ? 0.22f : 0.52f);
    const std::wstring tokenCardShadowSoft = BuildCssRgba(
        useLightStartupChrome
            ? mixColor(startupTheme.chromeBorder, startupTheme.dialogBG, 0.38f)
            : ImVec4(0.0f, 0.0f, 0.0f, 1.0f),
        useLightStartupChrome ? 0.14f : 0.24f);
    const std::wstring tokenCardSheen = BuildCssRgba(
        mixColor(startupTheme.interfaceText, startupTheme.dialogBG, 0.76f),
        useLightStartupChrome ? 0.10f : 0.04f);
    const std::wstring tokenStatusText = tokenText;
    const std::wstring tokenDetailText = tokenText;
    const std::wstring tokenProgressTrack = BuildCssRgba(
        isRoseCedarStartup
            ? mixColor(startupTheme.chromeBorder, startupTheme.controlAccent, 0.18f)
            : (isJadeMistStartup
                ? mixColor(startupTheme.chromeBorder, startupTheme.controlAccent, 0.30f)
                : mixColor(startupTheme.chromeBorder, startupTheme.dialogPanelBG, 0.20f)),
        useLightStartupChrome ? 0.40f : 0.22f);
    const std::wstring tokenProgressCore = tokenWave;
    const std::wstring tokenCanvasWash = BuildCssRgba(
        isRoseCedarStartup
            ? mixColor(startupTheme.mainWindowBG, startupTheme.controlAccent, 0.18f)
            : (isJadeMistStartup
                ? mixColor(startupTheme.mainWindowBG, startupTheme.controlAccent, 0.22f)
                : mixColor(startupTheme.mainWindowBG, startupTheme.dialogBG, 0.38f)),
        useLightStartupChrome ? 0.12f : 0.16f);
    const std::wstring tokenCardTop = tokenMainBg;
    const std::wstring tokenCardBottom = BuildCssRgba(mixColor(welcomeBackground, cardShade, 0.06f), 1.0f);
    const std::wstring tokenBackdropCore = BuildCssRgba(
        useLightStartupChrome
            ? (isRoseCedarStartup
                ? mixColor(startupTheme.resultsBG, startupTheme.controlAccent, 0.18f)
                : (isJadeMistStartup
                    ? mixColor(startupTheme.resultsBG, startupTheme.controlAccent, 0.22f)
                    : mixColor(startupTheme.resultsBG, startupTheme.controlAccent, 0.10f)))
            : startupTheme.resultsBG,
        useLightStartupChrome ? 0.76f : 0.56f);
    const std::wstring tokenBackdropAccentA = BuildCssRgba(
        isRoseCedarStartup
            ? mixColor(startupTheme.waveformColor, startupTheme.controlAccent, 0.58f)
            : (isJadeMistStartup
                ? mixColor(startupTheme.waveformColor, startupTheme.controlAccent, 0.70f)
                : mixColor(startupTheme.waveformColor, startupTheme.controlAccent, 0.35f)),
        useLightStartupChrome ? (isJadeMistStartup ? 0.34f : 0.30f) : 0.14f);
    const std::wstring tokenBackdropAccentB = BuildCssRgba(
        isRoseCedarStartup
            ? mixColor(startupTheme.toolbarAccent, startupTheme.controlAccent, 0.54f)
            : (isJadeMistStartup
                ? mixColor(startupTheme.resultsSecondaryText, startupTheme.controlAccent, 0.46f)
                : mixColor(startupTheme.toolbarAccent, startupTheme.resultsSecondaryText, 0.42f)),
        useLightStartupChrome ? (isJadeMistStartup ? 0.26f : 0.24f) : 0.10f);
    const std::wstring tokenBrandWord = BuildCssRgba(
        useLightStartupChrome
            ? (isRoseCedarStartup
                ? mixColor(startupTheme.interfaceText, startupTheme.controlAccent, 0.26f)
                : (isJadeMistStartup
                    ? mixColor(startupTheme.interfaceText, startupTheme.controlAccent, 0.34f)
                    : mixColor(startupTheme.interfaceText, startupTheme.controlAccent, 0.18f)))
            : startupTheme.interfaceText,
        0.96f);
    const std::wstring tokenCardBloomA = BuildCssRgba(
        isRoseCedarStartup
            ? mixColor(startupTheme.controlAccent, startupTheme.waveformColor, 0.62f)
            : (isJadeMistStartup
                ? mixColor(startupTheme.controlAccent, startupTheme.waveformColor, 0.76f)
                : mixColor(startupTheme.controlAccent, startupTheme.waveformColor, 0.40f)),
        useLightStartupChrome ? (isJadeMistStartup ? 0.22f : 0.18f) : 0.08f);
    const std::wstring tokenCardBloomB = BuildCssRgba(
        isRoseCedarStartup
            ? mixColor(startupTheme.toolbarAccent, startupTheme.controlAccent, 0.56f)
            : (isJadeMistStartup
                ? mixColor(startupTheme.resultsSecondaryText, startupTheme.controlAccent, 0.50f)
                : mixColor(startupTheme.resultsSecondaryText, startupTheme.waveformColor, 0.30f)),
        useLightStartupChrome ? (isJadeMistStartup ? 0.18f : 0.14f) : 0.06f);
    std::wstring html;

    // ---- Part 1: head + CSS ----
    html += LR"HTML_L1(
<!DOCTYPE html>
<html lang="en">
<head>
  <meta charset="UTF-8" />
  <meta name="viewport" content="width=device-width, initial-scale=1.0" />
  <title>Harken Search</title>
  <style>
    :root {
      --font-sans: "Inter", "Noto Sans SC", "Noto Sans CJK SC", "Segoe UI Variable", "Segoe UI", system-ui, sans-serif;
      --bg-dark: #070c14;
      --text-primary: #ffffff;
      --text-secondary: rgba(255, 255, 255, 0.65);
      --theme-primary-rgb: 59, 130, 246;
      --theme-secondary-rgb: 148, 163, 184;
      --primary-glow: rgb(var(--theme-primary-rgb));
      --secondary-glow: rgb(var(--theme-secondary-rgb));
    }
    html, body {
      margin: 0; padding: 0; width: 100%; height: 100%;
      background: var(--bg-dark);
      font-family: var(--font-sans);
      color: var(--text-primary);
      overflow: hidden;
      -webkit-font-smoothing: antialiased;
      user-select: none; -webkit-user-select: none;
      -webkit-user-drag: none;
      cursor: default;
    }
    .holographic-container { position: absolute; inset: 0; z-index: 0; overflow: hidden; }
    .aurora-backdrop {
      position: absolute; inset: -50%; width: 200%; height: 200%;
      background:
        radial-gradient(circle at 50% 50%, rgba(15, 23, 42, 0.4), transparent 60%),
        radial-gradient(circle at 20% 80%, rgba(var(--theme-primary-rgb), 0.12), transparent 50%),
        radial-gradient(circle at 80% 20%, rgba(var(--theme-secondary-rgb), 0.08), transparent 50%);
      animation: auroraShift 30s linear infinite;
      filter: blur(80px); z-index: 0;
    }
    @keyframes auroraShift { 0% { transform: rotate(0deg); } 100% { transform: rotate(360deg); } }
    .holographic-canvas { position: absolute; inset: 0; z-index: 1; mix-blend-mode: screen; }
    .noise-overlay {
      position: absolute; inset: 0; z-index: 2; opacity: 0.4; pointer-events: none;
      background: url("data:image/svg+xml;base64,PHN2ZyB4bWxucz0iaHR0cDovL3d3dy53My5vcmcvMjAwMC9zdmciIHdpZHRoPSIyMDAiIGhlaWdodD0iMjAwIj48ZmlsdGVyIGlkPSJub2lzZSI+PGZlVHVyYnVsZW5jZSB0eXBlPSJmcmFjdGFsTm9pc2UiIGJhc2VGcmVxdWVuY3k9IjAuNjUiIG51bU9jdGF2ZXM9IjMiIHN0aXRjaFRpbGVzPSJzdGl0Y2giLz48L2ZpbHRlcj48cmVjdCB3aWR0aD0iMTAwJSIgaGVpZ2h0PSIxMDAlIiBmaWx0ZXI9InVybCgjbm9pc2UpIiBvcGFjaXR5PSIwLjAzIi8+PC9zdmc+");
    }
    body::before {
      content: "";
      position: fixed;
      inset: 0;
      z-index: 5;
      pointer-events: none;
      background:
        radial-gradient(circle at 66% 76%, rgba(18, 30, 46, 0.42), transparent 52%),
        var(--bg-dark);
      animation: entryVeilOut 620ms cubic-bezier(.16,1,.3,1) 80ms forwards;
    }
    .loading-overlay {
      position: absolute; inset: 0; z-index: 10;
      display: flex; flex-direction: column;
      justify-content: center; align-items: center;
      transition: opacity 320ms cubic-bezier(0.22, 0.0, 0.12, 1), transform 320ms cubic-bezier(0.22, 0.0, 0.12, 1);
      will-change: opacity, transform;
    }
    .holographic-container {
      transition: opacity 460ms cubic-bezier(0.22, 0.0, 0.12, 1), transform 460ms cubic-bezier(0.22, 0.0, 0.12, 1);
      will-change: opacity, transform;
    }
    .glass-card {
      position: relative;
      width: 380px;
      background: rgba(10, 16, 24, 0.78);
      backdrop-filter: blur(24px) saturate(110%);
      -webkit-backdrop-filter: blur(24px) saturate(110%);
      border-radius: 32px;
      padding: 48px 36px;
      box-shadow: 0 25px 50px -12px rgba(0, 0, 0, 0.6), inset 0 0 0 1px rgba(255, 255, 255, 0.08);
      display: flex; flex-direction: column; align-items: center; gap: 24px;
      overflow: hidden;
      animation: cardIn 120ms ease-out;
      transition: opacity 180ms cubic-bezier(0.19, 1, 0.22, 1), transform 180ms cubic-bezier(0.19, 1, 0.22, 1);
      will-change: opacity, transform;
    }
    .glass-card::before {
      content: ""; position: absolute; inset: 0;
      border-radius: 32px; padding: 1px;
      background: linear-gradient(135deg, rgba(var(--theme-primary-rgb), 0.42), rgba(255,255,255,0.06), rgba(var(--theme-secondary-rgb), 0.28), rgba(var(--theme-primary-rgb), 0.14));
      -webkit-mask: linear-gradient(#fff 0 0) content-box, linear-gradient(#fff 0 0);
      -webkit-mask-composite: xor; mask-composite: exclude;
      pointer-events: none; opacity: 0.8;
    }
    @keyframes entryVeilOut { to { opacity: 0; } }
    @keyframes cardIn { from { opacity: .9; } to { opacity: 1; } }
    .spinner-container { width: 70px; height: 70px; position: relative; }
    .spinner-ring {
      position: absolute; inset: 0;
      border: 3px solid transparent;
      border-top-color: var(--primary-glow);
      border-right-color: var(--secondary-glow);
      border-radius: 50%;
      animation: spin 1.5s linear infinite;
      filter: drop-shadow(0 0 8px rgba(80, 120, 160, 0.32));
    }
    .spinner-ring-inner {
      position: absolute; inset: 8px;
      border: 2px solid transparent;
      border-bottom-color: rgba(82, 148, 168, 0.46);
      border-left-color: rgba(132, 148, 166, 0.24);
      border-radius: 50%;
      animation: spin 2s linear infinite reverse;
    }
    @keyframes spin { to { transform: rotate(360deg); } }
    .status-text {
      font-size: 0.95rem; font-weight: 400;
      color: rgba(255,255,255,0.85);
      text-align: center; min-height: 1.2em;
    }
    .progress-detail {
      font-size: 0.8rem; color: rgba(255,255,255,0.4);
      text-align: center;
    }
    .progress-bar-track {
      width: 240px; height: 3px;
      background: rgba(255,255,255,0.1);
      border-radius: 4px; overflow: hidden;
    }
    .progress-bar-fill {
      height: 100%; width: 0%;
      background: linear-gradient(90deg, var(--secondary-glow), var(--primary-glow), #06b6d4);
      border-radius: 4px;
      transition: width 0.3s ease-out;
      box-shadow: 0 0 10px var(--primary-glow);
    }
    .version-footer {
      position: absolute; bottom: 30px; left: 0; right: 0;
      text-align: center;
      font-size: 0.75rem; color: rgba(255,255,255,0.25);
      letter-spacing: 0.1em; z-index: 10;
      transition: opacity 220ms cubic-bezier(0.19, 1, 0.22, 1), transform 220ms cubic-bezier(0.19, 1, 0.22, 1);
      will-change: opacity, transform;
    }
    body.phase-out .loading-overlay {
      opacity: 0;
      transform: translateY(-8px) scale(0.992);
    }
    body.phase-out .glass-card {
      opacity: 0;
      transform: translateY(-18px) scale(0.978);
    }
    body.phase-out .version-footer {
      opacity: 0;
      transform: translateY(6px);
    }
    body.phase-out .holographic-container {
      opacity: 0.58;
      transform: scale(1.006);
    }
)HTML_L1";
    AppendStartupMascotCss(html);
    AppendStartupAvatarCss(html);
    html += LR"HTML(
    @media (prefers-reduced-motion: reduce) {
      *, *::before, *::after {
        animation-duration: 0.01ms !important;
        animation-iteration-count: 1 !important;
        transition-duration: 0.01ms !important;
      }
    }
  </style>
</head>
)HTML";
    html += L"<style>\n";
    html += L":root{--bg-dark:" + tokenMainBg +
            L";--startup-card:" + tokenCardBg +
            L";--startup-border:" + tokenBorder +
            L";--startup-border-soft:" + tokenBorderSoft +
            L";--startup-text:" + tokenText +
            L";--startup-muted:" + tokenTextMuted +
            L";--startup-wave:" + tokenWave +
            L";--startup-wave-soft:" + tokenWaveSoft + L";}\n";
    html += L"html,body{background:var(--bg-dark);color:var(--startup-text);}\n";
    html += L".aurora-backdrop{background:radial-gradient(circle at 50% 50%," + tokenBackdropCore + L",transparent 60%),radial-gradient(circle at 20% 80%," + tokenBackdropAccentA + L",transparent 50%),radial-gradient(circle at 80% 20%," + tokenBackdropAccentB + L",transparent 50%);}\n";
    html += L".glass-card{background:linear-gradient(180deg,var(--startup-card)," + BuildCssRgba(startupTheme.mainWindowBG, 0.50f) + L");box-shadow:0 24px 56px -18px " + tokenCardShadow + L",inset 0 0 0 1px var(--startup-border-soft);}\n";
    html += L".glass-card::before{background:linear-gradient(135deg," + BuildCssRgba(startupTheme.waveformColor, 0.42f) + L"," + tokenCardSheen + L",var(--startup-border)," + BuildCssRgba(startupTheme.controlAccent, 0.18f) + L");}\n";
    html += L".status-text{color:var(--startup-text);}.progress-detail,.version-footer{color:var(--startup-muted);}\n";
    html += L".progress-bar-track{background:" + BuildCssRgba(startupTheme.chromeBorder, 0.24f) + L";}.progress-bar-fill{background:linear-gradient(90deg,var(--startup-wave-soft),var(--startup-wave)," + BuildCssRgba(startupTheme.controlAccent, 1.0f) + L");box-shadow:0 0 10px " + BuildCssRgba(startupTheme.waveformColor, 0.38f) + L";}\n";
    html += L".spinner-ring{border-top-color:var(--startup-wave);border-right-color:var(--startup-wave-soft);filter:drop-shadow(0 0 8px " + BuildCssRgba(startupTheme.waveformColor, 0.32f) + L");}.spinner-ring-inner{border-bottom-color:" + BuildCssRgba(startupTheme.controlAccent, 0.46f) + L";border-left-color:" + BuildCssRgba(startupTheme.resultsSecondaryText, 0.24f) + L";}\n";
    html += L".brand-word{position:fixed;top:40px;left:48px;z-index:90;color:" + tokenBrandWord + L";font-family:\"Segoe UI Variable\",\"Segoe UI\",Arial,sans-serif;font-size:clamp(22px,1.8vw,32px);font-weight:700;line-height:1;letter-spacing:-0.01em;opacity:.82;isolation:isolate;mix-blend-mode:normal;filter:none;text-shadow:0 1px 0 rgba(255,255,255,.08),0 10px 26px rgba(0,0,0,.18);}\n";
    html += L".holographic-canvas{opacity:.22!important;}.aurora-backdrop{opacity:.74!important;filter:blur(92px)!important;}.noise-overlay{opacity:.18!important;}\n";
    html += L".loading-overlay{z-index:10;}.glass-card{width:min(312px,calc(100vw - 48px));min-height:300px;padding:30px 28px 28px;border-radius:20px;background:linear-gradient(180deg," + tokenCardTop + L"," + tokenCardBottom + L");border:1px solid " + BuildCssRgba(startupTheme.waveformPanelBorder, useLightStartupChrome ? 0.28f : 0.18f) + L";box-shadow:0 14px 38px " + tokenCardShadowSoft + L",inset 0 0 0 1px " + tokenCardSheen + L";backdrop-filter:blur(12px) saturate(108%);-webkit-backdrop-filter:blur(12px) saturate(108%);gap:0;justify-content:center;}\n";
    html += L".glass-card::before{border-radius:20px;padding:0;background:linear-gradient(135deg," + tokenCardSheen + L",transparent 46%);-webkit-mask:none;mask:none;opacity:1;}\n";
    html += L".glass-card::after{content:\"\";position:absolute;inset:auto -10% 42% -10%;height:54%;pointer-events:none;background:radial-gradient(circle at 24% 28%," + tokenCardBloomA + L",transparent 58%),radial-gradient(circle at 76% 6%," + tokenCardBloomB + L",transparent 54%);filter:blur(14px);opacity:.98;}\n";
    html += L".spinner-container{display:none!important;}.status-text{position:relative;z-index:1;margin:0;color:" + tokenStatusText + L";font-size:12.5px;line-height:1.45;font-weight:420;min-height:1.45em;animation:statusPulse 2.2s ease-in-out infinite;}.progress-detail{position:relative;z-index:1;margin-top:8px;font-size:11px;color:" + tokenDetailText + L";}.progress-bar-track{position:relative;z-index:1;width:104px;height:1px;margin-top:16px;background:" + tokenProgressTrack + L";border-radius:999px;}.progress-bar-fill{height:100%;background:linear-gradient(90deg," + BuildCssRgba(startupTheme.waveformColor, 0.22f) + L"," + tokenProgressCore + L"," + BuildCssRgba(startupTheme.waveformColor, 0.22f) + L");box-shadow:none;transition:width .28s ease-out;}\n";
    html += L".version-footer{display:none!important;}@keyframes statusPulse{0%,100%{opacity:.68;}50%{opacity:.92;}}\n";
    AppendStartupBrandLogoCss(html);
    html += L"</style>\n";

    // ---- Part 2: body HTML ----
    html += LR"HTML_L2(
<body>
  <div class="holographic-container">
    <div class="aurora-backdrop"></div>
    <canvas id="fx" class="holographic-canvas"></canvas>
    <div class="noise-overlay"></div>
  </div>

  <div class="brand-word">Harken Search</div>
  <div class="loading-overlay">
    <div class="glass-card">
      <div class="startup-loading-mascot-slot" aria-hidden="true">
)HTML_L2";
    const std::string loadingAvatarMarkup = BuildStartupAvatarMarkup(settings);
    html += loadingAvatarMarkup.empty() ? std::wstring(HarkenSearch::kStartupLoadingMascotArtwork)
                                        : Utf8ToWidePermissive(loadingAvatarMarkup);
    html += LR"HTML_L2(
      </div>
      <div class="status-text" id="statusText">Preparing your sound workspace...</div>
      <div class="progress-bar-track">
        <div class="progress-bar-fill" id="progressBar"></div>
      </div>
      <div class="progress-detail" id="progressDetail">&nbsp;</div>
    </div>
  </div>

  <div class="version-footer">Engine v3.4 // Cobalt Build</div>

)HTML_L2";

    // Part 3: JavaScript vortex particles and progress API.
    html += L"<style>:root{--theme-primary-rgb:" + themePrimaryRgb +
        L";--theme-secondary-rgb:" + themeSecondaryRgb +
        L";--primary-glow:rgb(var(--theme-primary-rgb));--secondary-glow:rgb(var(--theme-secondary-rgb));}</style>\n";
    html += LR"HTML_L3A(
  <script>
)HTML_L3A";
    html += L"    const themeAccent = \"" + themeAccent + L"\";\n";
    html += L"    const themeAccentSoft = \"" + themeAccentSoft + L"\";\n";
    html += L"    const themeMist = \"" + themeMist + L"\";\n";
    html += L"    const themeChrome = \"" + themeChrome + L"\";\n";
    html += L"    const themeTextGlow = \"" + themeTextGlow + L"\";\n";
    html += L"    const canvasWash = \"" + tokenCanvasWash + L"\";\n";
    html += L"    const themedParticleChance = " + themedParticleChance + L";\n";
    html += L"    const slowHint = \"" + Utf8ToWidePermissive(JsonEscape(std::string(L(Splash_StageSlowHint)))) + L"\";\n";
    html += LR"HTML_L3(
    const canvas = document.getElementById("fx");
    const ctx = canvas.getContext("2d");
    let width = canvas.width = window.innerWidth;
    let height = canvas.height = window.innerHeight;
    const cx = () => width * 0.54;
    const cy = () => height * 0.5;

    const palettes = [
      themeTextGlow,
      themeAccent,
      themeChrome,
      themeAccentSoft,
      themeMist,
      themeChrome
    ];
    let time = 0;
    let particles = [];
    let waves = [];

    // Swirl particles for loading screen energy.
    class Particle {
      constructor() {
        this.isThemeColor = Math.random() * 100 < themedParticleChance;
        const spawnX = Math.pow(Math.random(), 0.84);
        this.x = width * (0.16 + spawnX * 0.70);
        this.y = Math.random() * height;
        this.size = Math.random() * 2.5 + 0.5 + (this.isThemeColor ? 0.7 : 0.0);
        this.speedX = (Math.random() - 0.5) * 1.0;
        this.speedY = (Math.random() - 0.5) * 1.0;
        this.color = this.isThemeColor
          ? (Math.random() < 0.68 ? themeAccent : themeAccentSoft)
          : palettes[Math.floor(Math.random() * palettes.length)];
        this.alpha = Math.random();
        this.flashSpeed = (this.isThemeColor ? 0.024 : 0.03) + Math.random() * (this.isThemeColor ? 0.05 : 0.08);
        this.phase = Math.random() * Math.PI * 2;
      }
      update(t) {
        // 流体力场运动
        const angle = Math.sin(this.x * 0.002 + t * 0.5) + Math.cos(this.y * 0.002 + t * 0.5);
        this.x += Math.cos(angle) * 1.5 + this.speedX;
        this.y += Math.sin(angle) * 1.5 + this.speedY;

        // Swirl attraction toward center.
        const dx = cx() - this.x, dy = cy() - this.y;
        const dist = Math.sqrt(dx * dx + dy * dy);
        const force = Math.min(0.3, 800 / (dist * dist + 100));
        const theta = Math.atan2(dy, dx);
        // Centripetal + tangential force.
        this.x += Math.cos(theta) * force + Math.cos(theta + 1.57) * force * 1.5;
        this.y += Math.sin(theta) * force + Math.sin(theta + 1.57) * force * 1.5;

        // Faster pulse cadence.
        this.alpha = 0.3 + 0.7 * Math.abs(Math.sin(t * 8 * this.flashSpeed + this.phase));

        // Extra glow near center.
        this.glowSize = this.size + Math.max(0, (200 - dist) / 50);

        // 边界环绕
        if (this.x < 0) this.x = width;
        if (this.x > width) this.x = 0;
        if (this.y < 0) this.y = height;
        if (this.y > height) this.y = 0;
        this.draw(dist);
      }
      draw(dist) {
        const a = Math.max(0, Math.min(1, this.alpha));
        // Increase glow near center
        if (dist < 250) {
          const glowAlpha = (1 - dist / 250) * 0.3 * a;
          ctx.beginPath();
          ctx.arc(this.x, this.y, this.glowSize * 3, 0, Math.PI * 2);
          ctx.fillStyle = this.color + glowAlpha + ")";
          ctx.fill();
        }
        ctx.beginPath();
        ctx.arc(this.x, this.y, this.glowSize, 0, Math.PI * 2);
        ctx.fillStyle = this.color + a + ")";
        ctx.fill();
      }
    }

    class Wave {
      constructor(y, color, alpha = 0.15, glow = 20, lineWidth = 2) {
        this.yOffset = y;
        this.amplitude = 50 + Math.random() * 100;
        this.wavelength = 0.002 + Math.random() * 0.003;
        this.speed = 0.01 + Math.random() * 0.02;
        this.color = color;
        this.alpha = alpha;
        this.glow = glow;
        this.lineWidth = lineWidth;
        this.phase = Math.random() * Math.PI * 2;
      }
      update(t) {
        ctx.beginPath();
        ctx.moveTo(0, height / 2);
        for (let x = 0; x < width; x += 10) {
          const y = this.yOffset + Math.sin(x * this.wavelength + t * this.speed + this.phase) * this.amplitude * Math.sin(t * 0.5);
          const noise = Math.cos(x * 0.01 - t) * 20;
          ctx.lineTo(x, y + noise);
        }
        ctx.strokeStyle = this.color + this.alpha + ")";
        ctx.lineWidth = this.lineWidth;
        ctx.shadowBlur = this.glow;
        ctx.shadowColor = this.color + "1)";
        ctx.stroke();
        ctx.shadowBlur = 0;
      }
    }

    function init() {
      particles = [];
      waves = [];
      // 比登录页更多粒子(250)
      for (let i = 0; i < 250; i++) particles.push(new Particle());
      waves.push(new Wave(height * 0.46, palettes[0], 0.12, 18, 1.9));
      waves.push(new Wave(height * 0.50, themeAccent, 0.24, 32, 2.8));
      waves.push(new Wave(height * 0.56, themeAccentSoft, 0.18, 26, 2.3));
      waves.push(new Wave(height * 0.42, palettes[5], 0.10, 14, 1.7));
    }
    function animate() {
      ctx.fillStyle = canvasWash;
      ctx.fillRect(0, 0, width, height);
      time += 0.026;
      waves.forEach(w => w.update(time));
      particles.forEach(p => p.update(time));
      requestAnimationFrame(animate);
    }
    function handleResize() {
      width = canvas.width = window.innerWidth;
      height = canvas.height = window.innerHeight;
      init();
    }
    window.addEventListener("resize", handleResize);
    init();
    animate();

    let exitStarted = false;
    // 进度只允许前进：shownPct 取历史最大值，任何回调都不会把进度条往回拉。
    let shownPct = 0;
    let slowTimer = 0;
    let stageKey = "";
    const SLOW_HINT_MS = 5000;

    // 进度更新 API —— C++ 通过 ExecuteScript 调用
    // loaded/total：进度数值，message：阶段说明
    window.updateProgress = function(loaded, total, message) {
      const pct = total > 0 ? Math.min(100, Math.max(0, loaded / total * 100)) : 0;
      shownPct = Math.max(shownPct, pct);
      document.getElementById("progressBar").style.width = shownPct + "%";
      if (typeof message === "string" && message.length > 0) {
        document.getElementById("statusText").textContent = message;
      }
      // 同一阶段停留超过 5 秒时补一句「仍在进行」，阶段一变化就清除。
      const key = loaded + "/" + total + "/" + (typeof message === "string" ? message : "");
      if (key === stageKey) return;
      stageKey = key;
      if (slowTimer) { clearTimeout(slowTimer); slowTimer = 0; }
      const detail = document.getElementById("progressDetail");
      detail.textContent = loaded + " / " + total;
      const stageDetail = detail.textContent;
      slowTimer = setTimeout(function() {
        slowTimer = 0;
        if (stageKey !== key) return;
        detail.textContent = stageDetail + " · " + slowHint;
      }, SLOW_HINT_MS);
    };
    window.startExitTransition = function(message) {
      if (exitStarted) return;
      exitStarted = true;
      if (typeof message === "string" && message.length > 0) {
        document.getElementById("statusText").textContent = message;
      }
      document.body.classList.add("phase-out");
    };
  </script>
</body>
</html>
)HTML_L3";
    // Fill splash template defaults from the localization ledger.
    {
        const std::wstring subW = std::wstring(Lw(Splash_Subtitle));
        size_t pos = 0;
        while ((pos = html.find(SUB_W_T, pos)) != std::wstring::npos) {
            html.replace(pos, sizeof(SUB_W_T) / sizeof(wchar_t) - 1, subW);
            pos += subW.size();
        }
        const std::wstring langW = (g_currentLanguage == AppLanguage::Japanese)   ? L"ja"
                                     : (g_currentLanguage == AppLanguage::English) ? L"en" : L"zh-CN";
        {
            size_t lq = 0;
            const std::wstring needle = L"<html lang=\"en\">";
            const std::wstring repl = L"<html lang=\"" + langW + L"\">";
            while ((lq = html.find(needle, lq)) != std::wstring::npos) {
                html.replace(lq, needle.size(), repl);
                lq += repl.size();
            }
        }
        const std::wstring ariaW = L"aria-label=\"" + Utf8ToWidePermissive(L(Splash_AriaContinue)) + L"\"";
        pos = 0;
        while ((pos = html.find(L"aria-label=\"Continue\"", pos)) != std::wstring::npos) {
            html.replace(pos, sizeof(L"aria-label=\"Continue\"") / sizeof(wchar_t) - 1, ariaW);
            pos += ariaW.size();
        }
    }
    return html;
}

std::wstring BuildFlashUiWelcomeHtml(const AppSettings& settings, const std::string& userNameUtf8) {
    const StartupThemeAccents themeAccents = ResolveStartupThemeAccents(settings);
    const ThemeColorScheme& startupTheme = ThemeColors::current();
    const ImVec4 welcomeBackground = kWelcomeBackgroundColor.Resolve(startupTheme);
    const ImVec4 welcomeText = kWelcomeTextColor.Resolve(startupTheme);
    const ImVec4 welcomeAccent = kWelcomeAccentColor.Resolve(startupTheme);
    const bool useLightStartupChrome = DeriveWelcomeText(startupTheme).x == 0.0f;
    const ImVec4 cardShade = ImVec4(1.0f - welcomeText.x, 1.0f - welcomeText.y, 1.0f - welcomeText.z, 1.0f);
    auto mixColor = [](const ImVec4& a, const ImVec4& b, float t) -> ImVec4 {
        return ImVec4(
            a.x + (b.x - a.x) * t,
            a.y + (b.y - a.y) * t,
            a.z + (b.z - a.z) * t,
            a.w + (b.w - a.w) * t);
    };
    const bool isRoseCedarStartup = !settings.useCustomColors && settings.theme == AppTheme::RoseCedar;
    const bool isJadeMistStartup = !settings.useCustomColors && settings.theme == AppTheme::JadeMist;
    const std::wstring themeAccent = BuildJsRgbaPrefix(startupTheme.waveformColor);
    const std::wstring themeAccentSoft = BuildJsRgbaPrefix(startupTheme.waveformSecondaryColor);
    const std::wstring themeMist = BuildJsRgbaPrefix(startupTheme.resultsSecondaryText);
    const std::wstring themeChrome = BuildJsRgbaPrefix(startupTheme.chromeBorder);
    const std::wstring themeTextGlow = BuildJsRgbaPrefix(startupTheme.interfaceText);
    const std::wstring themedParticleChance = std::to_wstring(themeAccents.themedParticleChance);
    const std::wstring tokenMainBg = BuildCssRgba(welcomeBackground, 1.0f);
    const std::wstring tokenAirBg = BuildCssRgba(startupTheme.resultsBG, 0.56f);
    const std::wstring tokenCardBg = BuildCssRgba(startupTheme.dialogBG, 0.62f);
    const std::wstring tokenBorder = BuildCssRgba(startupTheme.waveformPanelBorder, 0.26f);
    const std::wstring tokenText = BuildCssRgba(welcomeText, 1.0f);
    const std::wstring tokenMuted = BuildCssRgba(startupTheme.resultsSecondaryText, 0.74f);
    const std::wstring tokenControl = BuildCssRgba(welcomeAccent, 1.0f);
    const std::wstring tokenNameText = tokenText;
    const std::wstring tokenNameGlow = BuildCssRgba(
        isRoseCedarStartup
            ? mixColor(startupTheme.controlAccent, startupTheme.waveformColor, 0.60f)
            : (isJadeMistStartup
                ? mixColor(startupTheme.controlAccent, startupTheme.waveformColor, 0.70f)
                : mixColor(startupTheme.controlAccent, startupTheme.waveformColor, 0.46f)),
        useLightStartupChrome ? (isJadeMistStartup ? 0.24f : 0.22f) : 0.30f);
    const std::wstring tokenCardShadow = BuildCssRgba(
        useLightStartupChrome
            ? mixColor(startupTheme.chromeBorder, startupTheme.mainWindowBG, 0.34f)
            : ImVec4(0.0f, 0.0f, 0.0f, 1.0f),
        useLightStartupChrome ? 0.20f : 0.24f);
    const std::wstring tokenCardSheen = BuildCssRgba(
        mixColor(startupTheme.interfaceText, startupTheme.dialogBG, 0.76f),
        useLightStartupChrome ? 0.10f : 0.04f);
    const std::wstring tokenCanvasWash = BuildCssRgba(
        isRoseCedarStartup
            ? mixColor(startupTheme.mainWindowBG, startupTheme.controlAccent, 0.18f)
            : (isJadeMistStartup
                ? mixColor(startupTheme.mainWindowBG, startupTheme.controlAccent, 0.22f)
                : mixColor(startupTheme.mainWindowBG, startupTheme.dialogBG, 0.38f)),
        useLightStartupChrome ? 0.12f : 0.16f);
    const std::wstring tokenCardTop = tokenMainBg;
    const std::wstring tokenCardBottom = BuildCssRgba(mixColor(welcomeBackground, cardShade, 0.06f), 1.0f);
    const std::wstring tokenBackdropCore = BuildCssRgba(
        useLightStartupChrome
            ? (isRoseCedarStartup
                ? mixColor(startupTheme.resultsBG, startupTheme.controlAccent, 0.18f)
                : (isJadeMistStartup
                    ? mixColor(startupTheme.resultsBG, startupTheme.controlAccent, 0.24f)
                    : mixColor(startupTheme.resultsBG, startupTheme.controlAccent, 0.10f)))
            : startupTheme.resultsBG,
        useLightStartupChrome ? 0.76f : 0.56f);
    const std::wstring tokenBackdropAccentA = BuildCssRgba(
        isRoseCedarStartup
            ? mixColor(startupTheme.waveformColor, startupTheme.controlAccent, 0.58f)
            : (isJadeMistStartup
                ? mixColor(startupTheme.waveformColor, startupTheme.controlAccent, 0.72f)
                : mixColor(startupTheme.waveformColor, startupTheme.controlAccent, 0.35f)),
        useLightStartupChrome ? (isJadeMistStartup ? 0.36f : 0.30f) : 0.16f);
    const std::wstring tokenBackdropAccentB = BuildCssRgba(
        isRoseCedarStartup
            ? mixColor(startupTheme.toolbarAccent, startupTheme.controlAccent, 0.54f)
            : (isJadeMistStartup
                ? mixColor(startupTheme.resultsSecondaryText, startupTheme.controlAccent, 0.50f)
                : mixColor(startupTheme.toolbarAccent, startupTheme.resultsSecondaryText, 0.42f)),
        useLightStartupChrome ? (isJadeMistStartup ? 0.28f : 0.24f) : 0.10f);
    const std::wstring tokenBrandWord = BuildCssRgba(
        useLightStartupChrome
            ? (isRoseCedarStartup
                ? mixColor(startupTheme.interfaceText, startupTheme.controlAccent, 0.26f)
                : (isJadeMistStartup
                    ? mixColor(startupTheme.interfaceText, startupTheme.controlAccent, 0.34f)
                    : mixColor(startupTheme.interfaceText, startupTheme.controlAccent, 0.18f)))
            : startupTheme.interfaceText,
        0.96f);
    const std::wstring tokenLeadText = tokenText;
    const std::wstring tokenStatusText = tokenText;
    const std::wstring tokenCardBloomA = BuildCssRgba(
        isRoseCedarStartup
            ? mixColor(startupTheme.controlAccent, startupTheme.waveformColor, 0.62f)
            : (isJadeMistStartup
                ? mixColor(startupTheme.controlAccent, startupTheme.waveformColor, 0.78f)
                : mixColor(startupTheme.controlAccent, startupTheme.waveformColor, 0.42f)),
        useLightStartupChrome ? (isJadeMistStartup ? 0.24f : 0.18f) : 0.08f);
    const std::wstring tokenCardBloomB = BuildCssRgba(
        isRoseCedarStartup
            ? mixColor(startupTheme.toolbarAccent, startupTheme.controlAccent, 0.56f)
            : (isJadeMistStartup
                ? mixColor(startupTheme.resultsSecondaryText, startupTheme.controlAccent, 0.54f)
                : mixColor(startupTheme.resultsSecondaryText, startupTheme.waveformColor, 0.30f)),
        useLightStartupChrome ? (isJadeMistStartup ? 0.20f : 0.15f) : 0.06f);

    std::time_t now = std::time(nullptr);
    std::tm localTime = {};
#ifdef _WIN32
    localtime_s(&localTime, &now);
#else
    localTime = *std::localtime(&now);
#endif
    // 7-A slice-4: band-pure greeting + ledger phrase (三语随语言，
    // 旧 zh/en 二元分支从未支持日语=母病，Lead 判词入盘点)
    const WelcomeGreeting::Greeting greeting =
        WelcomeGreeting::ResolveGreeting(localTime.tm_hour, userNameUtf8);
    LStr greetKey;
    switch (greeting.band) {
        case WelcomeGreeting::Band::Morning:     greetKey = LStr::Greet_Morning; break;
        case WelcomeGreeting::Band::Noon:        greetKey = LStr::Greet_Noon; break;
        case WelcomeGreeting::Band::Afternoon:   greetKey = LStr::Greet_Afternoon; break;
        case WelcomeGreeting::Band::Evening:     greetKey = LStr::Greet_Evening; break;
        case WelcomeGreeting::Band::LateNight:   greetKey = LStr::Greet_LateNight; break;
        case WelcomeGreeting::Band::WelcomeBack: greetKey = LStr::Greet_WelcomeBack; break;
    }
    const std::string titleUtf8 = GetLocalizedString(greetKey);
    const std::string displayNameUtf8 = greeting.name.empty() ? std::string(L(Splash_DefaultUser)) : greeting.name;
    const std::string subtitleUtf8 = L(Splash_Subtitle);
    const std::string hintUtf8 = L(Splash_HintEntering);
    const std::string buttonUtf8 = L(Splash_BtnEnter);

    std::wstring html;
    html += LR"HTML_W1(
<!DOCTYPE html>
<html lang="en">
<head>
  <meta charset="UTF-8" />
  <meta name="viewport" content="width=device-width, initial-scale=1.0" />
  <title>Harken Search</title>
  <style>
    :root {
      --font-sans: "Inter", "Noto Sans SC", "Noto Sans CJK SC", "Segoe UI Variable", "Segoe UI", system-ui, sans-serif;
      --bg-dark: #09111c;
      --text-primary: #ffffff;
      --text-muted: rgba(255, 255, 255, 0.7);
      --card-border: rgba(255, 255, 255, 0.12);
      --accent: rgba(111, 152, 193, 0.92);
      --accent-soft: rgba(148, 163, 184, 0.72);
    }
    html, body {
      margin: 0; padding: 0; width: 100%; height: 100%;
      background: var(--bg-dark);
      color: var(--text-primary);
      overflow: hidden;
      font-family: var(--font-sans);
      user-select: none; -webkit-user-select: none;
      -webkit-font-smoothing: antialiased;
    }
    .backdrop, .canvas, .noise {
      position: absolute; inset: 0;
    }
    .backdrop {
      inset: -50%;
      width: 200%;
      height: 200%;
      background:
        radial-gradient(circle at 50% 48%, rgba(20, 34, 52, 0.56), transparent 62%),
        radial-gradient(circle at 18% 76%, rgba(111, 152, 193, 0.13), transparent 52%),
        radial-gradient(circle at 82% 18%, rgba(203, 213, 225, 0.08), transparent 52%);
      animation: auroraShift 30s linear infinite;
      filter: blur(80px);
    }
    @keyframes auroraShift { 0% { transform: rotate(0deg); } 100% { transform: rotate(360deg); } }
    .canvas {
      mix-blend-mode: screen;
      opacity: 0.82;
    }
    .noise {
      opacity: 0.26;
      pointer-events: none;
      background: url("data:image/svg+xml;base64,PHN2ZyB4bWxucz0iaHR0cDovL3d3dy53My5vcmcvMjAwMC9zdmciIHdpZHRoPSIyMDAiIGhlaWdodD0iMjAwIj48ZmlsdGVyIGlkPSJub2lzZSI+PGZlVHVyYnVsZW5jZSB0eXBlPSJmcmFjdGFsTm9pc2UiIGJhc2VGcmVxdWVuY3k9IjAuNjUiIG51bU9jdGF2ZXM9IjMiIHN0aXRjaFRpbGVzPSJzdGl0Y2giLz48L2ZpbHRlcj48cmVjdCB3aWR0aD0iMTAwJSIgaGVpZ2h0PSIxMDAlIiBmaWx0ZXI9InVybCgjbm9pc2UpIiBvcGFjaXR5PSIwLjAzIi8+PC9zdmc+");
    }
    .shell {
      position: relative;
      z-index: 10;
      width: 100%;
      height: 100%;
      display: flex;
      align-items: center;
      justify-content: center;
      padding: 32px;
      box-sizing: border-box;
    }
    .card {
      width: min(520px, calc(100vw - 64px));
      border-radius: 30px;
      padding: 42px 42px 34px;
      box-sizing: border-box;
      background: linear-gradient(180deg, rgba(18, 28, 41, 0.76), rgba(8, 14, 22, 0.72));
      border: 1px solid var(--card-border);
      box-shadow: 0 28px 70px rgba(0, 0, 0, 0.34), inset 0 0 0 1px rgba(255,255,255,0.04);
      backdrop-filter: blur(20px) saturate(120%);
      -webkit-backdrop-filter: blur(20px) saturate(120%);
      overflow: hidden;
      position: relative;
      animation: cardIn 360ms ease-out both;
    }
    .card::before {
      content: "";
      position: absolute;
      inset: 0;
      background:
        linear-gradient(135deg, rgba(111,152,193,0.18), transparent 45%),
        linear-gradient(225deg, rgba(148,163,184,0.12), transparent 48%);
      pointer-events: none;
    }
    @keyframes cardIn {
      from { opacity: 0; transform: translateY(18px) scale(0.98); }
      to { opacity: 1; transform: translateY(0) scale(1); }
    }
    .eyebrow {
      letter-spacing: 0.22em;
      text-transform: uppercase;
      font-size: 0.74rem;
      color: var(--accent-soft);
      margin-bottom: 18px;
    }
    .title {
      font-size: clamp(2rem, 4vw, 3.1rem);
      line-height: 1.05;
      margin: 0;
      letter-spacing: -0.04em;
    }
    .name {
      margin-top: 14px;
      font-size: clamp(1.1rem, 2.2vw, 1.45rem);
      color: rgba(255,255,255,0.9);
      min-height: 1.3em;
    }
    .subtitle {
      margin-top: 18px;
      font-size: 0.98rem;
      line-height: 1.6;
      color: var(--text-muted);
      max-width: 34ch;
    }
    .rail {
      margin-top: 30px;
      height: 4px;
      border-radius: 999px;
      overflow: hidden;
      background: rgba(255,255,255,0.08);
      position: relative;
    }
    .rail::before {
      content: "";
      position: absolute;
      inset: 0;
      width: 42%;
      background: linear-gradient(90deg, var(--accent), rgba(255,255,255,0.95), var(--accent-soft));
      filter: drop-shadow(0 0 16px rgba(111,152,193,0.38));
      animation: pulseRail 1.3s ease-in-out infinite;
      transform-origin: left center;
    }
    @keyframes pulseRail {
      0%, 100% { transform: scaleX(0.82); opacity: 0.78; }
      50% { transform: scaleX(1); opacity: 1; }
    }
    .footer {
      margin-top: 18px;
      display: flex;
      align-items: center;
      justify-content: space-between;
      gap: 12px;
      flex-wrap: wrap;
    }
    .hint {
      color: var(--text-muted);
      font-size: 0.86rem;
    }
    .enter {
      border: none;
      border-radius: 999px;
      padding: 12px 18px;
      color: var(--text-primary);
      background: linear-gradient(135deg, rgba(33, 50, 70, 0.96), rgba(16, 28, 42, 0.96));
      box-shadow: 0 8px 22px rgba(111,152,193,0.20), inset 0 0 0 1px rgba(255,255,255,0.14);
      font: inherit;
      cursor: pointer;
      transition: transform 160ms ease, box-shadow 160ms ease;
    }
    .enter:hover {
      transform: translateY(-1px);
      box-shadow: 0 12px 26px rgba(111,152,193,0.26), inset 0 0 0 1px rgba(255,255,255,0.18);
    }
    @media (max-width: 640px) {
      .card { padding: 32px 24px 26px; }
      .footer { align-items: flex-start; }
    }
  </style>
</head>
)HTML_W1";
    html += L"<style>\n";
    html += L":root{--bg-dark:" + tokenMainBg +
            L";--card-border:" + tokenBorder +
            L";--text-primary:" + tokenText +
            L";--text-muted:" + tokenMuted +
            L";--accent:" + tokenControl +
            L";--accent-soft:" + BuildCssRgba(startupTheme.waveformSecondaryColor, 0.78f) +
            L";}\n";
    // Light startup chrome reuses the splash backdrop color stack.
    // Opaque theme tokens would wash out particles across the central canvas.
    // Use the splash core color and low-alpha waveform accents for light themes.
    // Dark themes continue to use their generated theme tokens.

    if (useLightStartupChrome) {
        const std::wstring welcomePrimaryRgb   = BuildCssRgbTriplet(startupTheme.waveformColor);
        const std::wstring welcomeSecondaryRgb = BuildCssRgbTriplet(startupTheme.waveformSecondaryColor);
        html += L".backdrop{background:"
              + std::wstring(L"radial-gradient(circle at 50% 50%, rgba(15, 23, 42, 0.4), transparent 60%),")
              + L"radial-gradient(circle at 20% 80%, rgba(" + welcomePrimaryRgb + L", 0.12), transparent 50%),"
              + L"radial-gradient(circle at 80% 20%, rgba(" + welcomeSecondaryRgb + L", 0.08), transparent 50%);}\n";
    } else {
        html += L".backdrop{background:radial-gradient(circle at 50% 48%," + tokenBackdropCore + L",transparent 62%),radial-gradient(circle at 18% 76%," + tokenBackdropAccentA + L",transparent 52%),radial-gradient(circle at 82% 18%," + tokenBackdropAccentB + L",transparent 52%);}\n";
    }
    html += L".card{background:linear-gradient(180deg," + tokenCardBg + L"," + BuildCssRgba(startupTheme.mainWindowBG, 0.70f) + L");border-color:" + tokenBorder + L";}\n";
    html += L".brand-word{position:fixed;top:40px;left:48px;z-index:90;color:" + tokenBrandWord + L";font-family:\"Segoe UI Variable\",\"Segoe UI\",Arial,sans-serif;font-size:clamp(22px,1.8vw,32px);font-weight:700;line-height:1;letter-spacing:-0.01em;opacity:0;transform:translateX(-10px);animation:brandIn .7s ease-out .2s forwards;isolation:isolate;mix-blend-mode:normal;filter:none;text-shadow:0 1px 0 rgba(255,255,255,.08),0 10px 26px rgba(0,0,0,.18);}\n";
    html += L".welcome-layout{position:absolute;right:clamp(56px,8vw,150px);bottom:clamp(76px,14vh,170px);z-index:10;display:flex;flex-direction:column;align-items:flex-start;justify-content:center;width:auto;max-width:min(560px,52vw);padding:18px 8px;text-align:left;}\n";
    html += L".welcome-copy{display:flex;flex-direction:column;align-items:flex-start;min-height:84px;width:100%;margin-top:0;}\n";
    html += L".welcome-headline{margin:0 0 18px 0;display:flex;flex-direction:column;align-items:flex-start;justify-content:center;gap:9px;font-family:\"STSong\",\"Songti SC\",\"Source Han Serif SC\",\"Noto Serif SC\",\"Times New Roman\",serif;font-style:italic;font-size:clamp(30px,3.2vw,48px);line-height:1.06;letter-spacing:0;opacity:0;transform:translateX(-46px);filter:blur(5px);animation:noteIn 1.85s cubic-bezier(.16,1,.3,1) .28s forwards;}\n";
    html += L".welcome-lead{color:" + tokenLeadText + L";font-weight:300;letter-spacing:0;}\n";
    html += L".welcome-name{display:inline-block;font-family:\"Cambria\",\"Georgia\",\"Palatino Linotype\",\"Book Antiqua\",\"Times New Roman\",serif;font-style:italic;font-size:1.06em;font-weight:700;line-height:.96;color:transparent;background-image:linear-gradient(110deg," + tokenControl + L" 0%," + tokenText + L" 52%," + BuildCssRgba(startupTheme.waveformColor, 1.0f) + L" 100%);background-size:200% auto;background-clip:text;-webkit-background-clip:text;-webkit-text-fill-color:transparent;filter:drop-shadow(0 0 16px " + tokenNameGlow + L");text-shadow:0 1px 0 " + tokenCardSheen + L",0 0 2px " + BuildCssRgba(startupTheme.interfaceText, useLightStartupChrome ? 0.10f : 0.14f) + L";animation:shimmer 5s linear infinite;transform:translateY(-.025em);}\n";
    html += L".welcome-fallback{color:" + tokenText + L";font-style:normal;font-weight:600;}\n";
    html += L".accent-line{width:0;height:1px;margin-bottom:16px;background:linear-gradient(90deg," + tokenControl + L" 0%," + BuildCssRgba(startupTheme.toolbarAccent, useLightStartupChrome ? 0.56f : 0.22f) + L" 42%,transparent 100%);opacity:0;animation:lineIn .75s ease-out .95s forwards;}\n";
    html += L".continue-hitbox{position:absolute;inset:0;z-index:15;border:0;background:transparent;cursor:default;}\n";
    html += L".backdrop,.canvas,.noise{will-change:opacity,transform;transition:opacity 620ms cubic-bezier(.16,1,.3,1),transform 620ms cubic-bezier(.16,1,.3,1);}\n";
    html += L".transition-wash{display:none;}\n";
    html += L".welcome-layout{position:relative;right:auto;bottom:auto;z-index:10;display:flex;flex-direction:column;align-items:center;justify-content:center;width:min(312px,calc(100vw - 48px));min-height:300px;padding:30px 28px 28px;text-align:center;border-radius:20px;background:linear-gradient(180deg," + tokenCardTop + L"," + tokenCardBottom + L");border:1px solid " + BuildCssRgba(startupTheme.waveformPanelBorder, useLightStartupChrome ? 0.28f : 0.18f) + L";box-shadow:0 14px 38px " + tokenCardShadow + L",inset 0 0 0 1px " + tokenCardSheen + L";backdrop-filter:blur(12px) saturate(108%);-webkit-backdrop-filter:blur(12px) saturate(108%);overflow:hidden;animation:cardIn 520ms cubic-bezier(.16,1,.3,1) both;}\n";
    html += L".welcome-layout::before{content:\"\";position:absolute;inset:0;pointer-events:none;background:linear-gradient(135deg," + tokenCardSheen + L",transparent 46%);}\n";
    html += L".welcome-layout::after{content:\"\";position:absolute;inset:auto -12% 44% -12%;height:56%;pointer-events:none;background:radial-gradient(circle at 24% 28%," + tokenCardBloomA + L",transparent 58%),radial-gradient(circle at 76% 6%," + tokenCardBloomB + L",transparent 54%);filter:blur(16px);opacity:.98;}\n";
    html += L".startup-status{margin-top:18px;color:" + tokenStatusText + L";font-size:12.5px;line-height:1.45;font-weight:420;animation:statusPulse 2.2s ease-in-out infinite;}\n";
    html += L".startup-detail{display:none;}\n";
    html += L".loading-dots{display:none;}.progress-track{display:none;}\n";
    html += L".welcome-copy{position:relative;z-index:1;align-items:center;min-height:0;}.welcome-headline{margin:0;align-items:center;gap:0;font-family:var(--font-sans);font-style:normal;font-size:22px;line-height:1.16;font-weight:600;letter-spacing:-.02em;animation:none;opacity:1;transform:none;filter:none;}.welcome-lead{color:" + tokenLeadText + L";font-weight:600;}.welcome-name{display:block;margin-top:8px;max-width:100%;font-family:var(--font-sans);font-style:normal;font-size:14.5px;font-weight:480;line-height:1.35;color:" + tokenNameText + L";background:none;-webkit-text-fill-color:currentColor;filter:none;text-shadow:none;animation:none;overflow:hidden;text-overflow:ellipsis;white-space:nowrap;}.welcome-fallback{font-family:var(--font-sans);}.accent-line{display:block;width:92px;opacity:" + std::wstring(useLightStartupChrome ? L".78" : L".68") + L";}\n";
    html += L".welcome-headline{will-change:opacity,transform,filter;transition:opacity 220ms cubic-bezier(.22,1,.36,1),transform 220ms cubic-bezier(.22,1,.36,1),filter 220ms cubic-bezier(.22,1,.36,1);}\n";
    html += L"body.phase-out .welcome-layout,body.phase-out .brand-word{opacity:0;transform:translateX(18px);transition:opacity 360ms cubic-bezier(.22,1,.36,1),transform 360ms cubic-bezier(.22,1,.36,1);}\n";
    html += L"body.phase-out .welcome-headline{opacity:0;transform:translateX(18px);filter:blur(5px);}\n";
    html += L"body.phase-out .accent-line{opacity:0;transform:scaleX(.35);transform-origin:left center;transition:opacity 260ms ease,transform 360ms cubic-bezier(.22,1,.36,1);}\n";
    html += L"@keyframes brandIn{to{opacity:1;transform:translateX(0);}}\n";
    html += L"@keyframes noteIn{to{opacity:1;transform:translateX(0);filter:blur(0);}}\n";
    html += L"@keyframes shimmer{from{background-position:200% center;}to{background-position:0% center;}}\n";
    html += L"@keyframes lineIn{to{width:min(7vw,80px);opacity:.68;}}\n";
    html += L"@keyframes statusPulse{0%,100%{opacity:.68;}50%{opacity:.92;}}\n";
    html += L"@media (min-width:640px){.welcome-headline{flex-direction:row;gap:14px;}}\n";
    html += L"@media (max-width:900px){.welcome-layout{right:40px;bottom:64px;max-width:calc(100vw - 88px);}.welcome-headline{font-size:clamp(28px,4.4vw,42px);line-height:1.08;}.welcome-copy{min-height:78px;}}\n";
    html += L"@media (max-width:640px){.brand-word{top:32px;left:32px;font-size:20px;}.welcome-layout{right:28px;bottom:52px;max-width:calc(100vw - 56px);padding:16px 4px;}.welcome-headline{gap:8px;}.welcome-lead{letter-spacing:0;}}\n";
    html += L".canvas{opacity:.22!important;}.backdrop{opacity:.74!important;filter:blur(92px)!important;}.brand-word{opacity:.78!important;z-index:90!important;filter:none!important;mix-blend-mode:normal!important;}.welcome-headline{flex-direction:column!important;gap:0!important;}.welcome-layout{right:auto!important;bottom:auto!important;max-width:min(312px,calc(100vw - 48px))!important;}\n";
    AppendStartupMascotCss(html);
    AppendStartupAvatarCss(html);
    html += L"@media (prefers-reduced-motion:reduce){*,*::before,*::after{animation-duration:.01ms!important;animation-iteration-count:1!important;transition-duration:.01ms!important;}}\n";
    AppendStartupBrandLogoCss(html);
    html += L"</style>\n";
    html += LR"HTML_W2(
<body>
  <div class="backdrop"></div>
  <canvas id="fx" class="canvas"></canvas>
  <div class="noise"></div>
  <div class="shell">
    <div class="brand-word">Harken Search</div>
    <div class="welcome-layout">
      <div class="startup-loading-mascot-slot" aria-hidden="true">
)HTML_W2";
    const std::string welcomeAvatarMarkup = BuildStartupAvatarMarkup(settings);
    html += welcomeAvatarMarkup.empty() ? std::wstring(HarkenSearch::kStartupLoadingMascotArtwork)
                                        : Utf8ToWidePermissive(welcomeAvatarMarkup);
    html += LR"HTML_W2(
      </div>
      <div class="welcome-copy">
        <h1 class="welcome-headline">
          <span class="welcome-lead" id="title"></span>
          <span class="welcome-name" id="nameLine"></span>
          <span class="welcome-fallback" id="fallbackLine"></span>
        </h1>
        <div class="accent-line"></div>
      </div>
      <div class="startup-status"><span id="statusText">Preparing your sound workspace...</span></div>
    </div>
    <button class="continue-hitbox" id="continueBtn" type="button" aria-label="Continue"></button>
    <div class="transition-wash"></div>
  </div>
  <script>
)HTML_W2";
    html += L"    const themeAccent = \"" + themeAccent + L"\";\n";
    html += L"    const themeAccentSoft = \"" + themeAccentSoft + L"\";\n";
    html += L"    const themeMist = \"" + themeMist + L"\";\n";
    html += L"    const themeChrome = \"" + themeChrome + L"\";\n";
    html += L"    const themeTextGlow = \"" + themeTextGlow + L"\";\n";
    html += L"    const canvasWash = \"" + tokenCanvasWash + L"\";\n";
    html += L"    const themedParticleChance = " + themedParticleChance + L";\n";
    html += L"    const welcomeTitle = \"" + Utf8ToWidePermissive(JsonEscape(titleUtf8)) + L"\";\n";
    html += L"    const welcomeName = \"" + Utf8ToWidePermissive(JsonEscape(displayNameUtf8)) + L"\";\n";
    html += L"    const welcomeSubtitle = \"" + Utf8ToWidePermissive(JsonEscape(subtitleUtf8)) + L"\";\n";
    html += L"    const welcomeHint = \"" + Utf8ToWidePermissive(JsonEscape(hintUtf8)) + L"\";\n";
    html += L"    const welcomeButton = \"" + Utf8ToWidePermissive(JsonEscape(buttonUtf8)) + L"\";\n";
    html += LR"HTML_W3(
    const canvas = document.getElementById("fx");
    const ctx = canvas.getContext("2d");
    const readViewport = () => {
      const vv = window.visualViewport;
      const nextW = Math.max(1, Math.round(vv ? vv.width : (window.innerWidth || document.documentElement.clientWidth || 1)));
      const nextH = Math.max(1, Math.round(vv ? vv.height : (window.innerHeight || document.documentElement.clientHeight || 1)));
      return { nextW, nextH };
    };
    let { nextW: width, nextH: height } = readViewport();
    canvas.width = width;
    canvas.height = height;
    const stageCx = () => {
      const note = document.querySelector(".welcome-layout");
      if (note) {
        const rect = note.getBoundingClientRect();
        if (rect.width > 1) return rect.left + rect.width * 0.5;
      }
      return width * 0.62;
    };
    const stageCy = () => height * 0.52;
    const palettes = [
      themeTextGlow,
      themeAccent,
      themeChrome,
      themeAccentSoft,
      themeMist,
      themeChrome
    ];
    let time = 0;
    let particles = [];
    let waves = [];

    class Particle {
      constructor() {
        this.isThemeColor = Math.random() * 100 < themedParticleChance;
        const spawnX = Math.pow(Math.random(), 0.72);
        this.x = width * (0.24 + spawnX * 0.64);
        this.y = Math.random() * height;
        this.size = Math.random() * 2 + 0.5 + (this.isThemeColor ? 0.6 : 0.0);
        this.speedX = (Math.random() - 0.5) * 0.5;
        this.speedY = (Math.random() - 0.5) * 0.5;
        this.color = this.isThemeColor
          ? (Math.random() < 0.68 ? themeAccent : themeAccentSoft)
          : palettes[Math.floor(Math.random() * palettes.length)];
        this.alpha = 0.16 + Math.random() * 0.72;
        this.flashSpeed = (this.isThemeColor ? 0.016 : 0.02) + Math.random() * (this.isThemeColor ? 0.035 : 0.05);
        this.phase = Math.random() * Math.PI * 2;
      }
      update(t) {
        const angle = Math.sin(this.x * 0.002 + t * 0.5) + Math.cos(this.y * 0.002 + t * 0.5);
        this.x += Math.cos(angle) * 1 + this.speedX;
        this.y += Math.sin(angle) * 1 + this.speedY;
        const dx = stageCx() - this.x;
        const dy = stageCy() - this.y;
        const dist = Math.sqrt(dx * dx + dy * dy);
        const pull = Math.min(0.18, 560 / (dist * dist + 220));
        const theta = Math.atan2(dy, dx);
        this.x += Math.cos(theta) * pull + Math.cos(theta + 1.57) * pull * 0.85;
        this.y += Math.sin(theta) * pull + Math.sin(theta + 1.57) * pull * 0.85;
        this.alpha = 0.18 + 0.72 * Math.abs(Math.sin(t * 8 * this.flashSpeed + this.phase));
        this.glowSize = this.size + Math.max(0, (200 - dist) / 64);
        if (this.x < 0) this.x = width;
        if (this.x > width) this.x = 0;
        if (this.y < 0) this.y = height;
        if (this.y > height) this.y = 0;
        if (dist < 250) {
          const glowAlpha = (1 - dist / 250) * 0.24 * this.alpha;
          ctx.beginPath();
          ctx.arc(this.x, this.y, this.glowSize * 3, 0, Math.PI * 2);
          ctx.fillStyle = this.color + glowAlpha + ")";
          ctx.fill();
        }
        ctx.beginPath();
        ctx.arc(this.x, this.y, this.glowSize, 0, Math.PI * 2);
        ctx.fillStyle = this.color + Math.max(0, Math.min(0.9, this.alpha)) + ")";
        ctx.fill();
      }
    }

    class Wave {
      constructor(y, color, alpha = 0.15, glow = 20, lineWidth = 2) {
        this.yOffset = y;
        this.amplitude = 50 + Math.random() * 100;
        this.wavelength = 0.002 + Math.random() * 0.003;
        this.speed = 0.01 + Math.random() * 0.02;
        this.color = color;
        this.alpha = alpha;
        this.glow = glow;
        this.lineWidth = lineWidth;
        this.phase = Math.random() * Math.PI * 2;
      }
      update(t) {
        ctx.beginPath();
        ctx.moveTo(0, height / 2);
        for (let x = 0; x < width; x += 10) {
          const y = this.yOffset + Math.sin(x * this.wavelength + t * this.speed + this.phase) * this.amplitude * Math.sin(t * 0.5);
          const noise = Math.cos(x * 0.01 - t) * 20;
          ctx.lineTo(x, y + noise);
        }
        ctx.strokeStyle = this.color + this.alpha + ")";
        ctx.lineWidth = this.lineWidth;
        ctx.shadowBlur = this.glow;
        ctx.shadowColor = this.color + "1)";
        ctx.stroke();
        ctx.shadowBlur = 0;
      }
    }

    function init() {
      particles = [];
      waves = [];
      for (let i = 0; i < 250; i++) particles.push(new Particle());
      waves.push(new Wave(height * 0.46, palettes[0], 0.12, 18, 1.9));
      waves.push(new Wave(height * 0.50, themeAccent, 0.24, 32, 2.8));
      waves.push(new Wave(height * 0.56, themeAccentSoft, 0.18, 26, 2.3));
      waves.push(new Wave(height * 0.42, palettes[5], 0.10, 14, 1.7));
    }

    function handleResize() {
      const viewport = readViewport();
      width = viewport.nextW;
      height = viewport.nextH;
      canvas.width = width;
      canvas.height = height;
      init();
    }

    function animate() {
      ctx.fillStyle = canvasWash;
      ctx.fillRect(0, 0, width, height);
      time += 0.012;
      waves.forEach((wave) => wave.update(time));
      particles.forEach((particle) => particle.update(time));
      requestAnimationFrame(animate);
    }

    window.addEventListener("resize", handleResize);
    if (window.visualViewport) {
      window.visualViewport.addEventListener("resize", handleResize);
    }
    init();
    animate();

    const titleEl = document.getElementById("title");
    const nameLine = document.getElementById("nameLine");
    const fallbackLine = document.getElementById("fallbackLine");
    const displayName = (welcomeName || "Harken Search User").trim() || "Harken Search User";
    titleEl.textContent = welcomeTitle;
    nameLine.textContent = displayName;
    fallbackLine.style.display = "none";
    document.getElementById("statusText").textContent = welcomeSubtitle;

    let sent = false;
    function continueIntoLibrary() {
      if (sent) return;
      sent = true;
      document.body.classList.add("phase-out");
      setTimeout(() => {
        if (window.chrome && window.chrome.webview) {
          window.chrome.webview.postMessage("welcome_continue");
        }
      }, 420);
    }
    document.getElementById("continueBtn").addEventListener("click", continueIntoLibrary);
    document.body.addEventListener("keydown", (event) => {
      if (event.key === "Enter" || event.key === " " || event.key === "Spacebar") {
        continueIntoLibrary();
      }
    });
    setTimeout(continueIntoLibrary, 2300);
  </script>
</body>
</html>
)HTML_W3";
    // Fill welcome template defaults from the localization ledger.
    {
        const std::wstring subW = Utf8ToWidePermissive(subtitleUtf8);
        size_t pos = 0;
        while ((pos = html.find(SUB_W_T, pos)) != std::wstring::npos) {
            html.replace(pos, sizeof(SUB_W_T) / sizeof(wchar_t) - 1, subW);
            pos += subW.size();
        }
        const std::wstring langW = (g_currentLanguage == AppLanguage::Japanese)   ? L"ja"
                                     : (g_currentLanguage == AppLanguage::English) ? L"en" : L"zh-CN";
        {
            size_t lq = 0;
            const std::wstring needle = L"<html lang=\"en\">";
            const std::wstring repl = L"<html lang=\"" + langW + L"\">";
            while ((lq = html.find(needle, lq)) != std::wstring::npos) {
                html.replace(lq, needle.size(), repl);
                lq += repl.size();
            }
        }
        const std::wstring ariaW = L"aria-label=\"" + Utf8ToWidePermissive(L(Splash_AriaContinue)) + L"\"";
        pos = 0;
        while ((pos = html.find(L"aria-label=\"Continue\"", pos)) != std::wstring::npos) {
            html.replace(pos, sizeof(L"aria-label=\"Continue\"") / sizeof(wchar_t) - 1, ariaW);
            pos += ariaW.size();
        }
    }
    return html;
}

}
