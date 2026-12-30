// 近义词库：读写 JSON 文件；本地没有时写入内置的一份。
// 函数体从 main.cpp 原样搬来；入口说明见 ThesaurusStore.h。

#include "ThesaurusStore.h"

#include "WindowsMain.h"
#include "platform/filesystem.h"
#include "platform/harken_user_data_layout.h"

#include <cstddef>
#include <string>
#include <vector>

std::vector<ThesaurusGroup> g_userThesaurus;
bool g_userThesaurusLoaded = false;

// Embedded JSON thesaurus lookup.
// 支持导出、导入、与同事分享灵感
// g_userThesaurus / g_userThesaurusLoaded declared near top of file.

// 1. 生成标准 JSON 格式字符串
static std::string GenerateThesaurusJson(const std::vector<ThesaurusGroup>& dict) {
    std::string out = "[\n";
    for (size_t i = 0; i < dict.size(); ++i) {
        out += "  {\n    \"triggers\": [";
        for (size_t j = 0; j < dict[i].triggers.size(); ++j) {
            out += "\"" + dict[i].triggers[j] + "\"";
            if (j < dict[i].triggers.size() - 1) out += ", ";
        }
        out += "],\n    \"related\": [";
        for (size_t j = 0; j < dict[i].related.size(); ++j) {
            out += "\"" + dict[i].related[j] + "\"";
            if (j < dict[i].related.size() - 1) out += ", ";
        }
        out += "]\n  }";
        if (i < dict.size() - 1) out += ",";
        out += "\n";
    }
    out += "]\n";
    return out;
}

// 2. 极速轻量级 JSON 解析器
void ParseThesaurusJson(const std::string& json, std::vector<ThesaurusGroup>& outData) {
    auto extractStrings = [](const std::string& arrStr) {
        std::vector<std::string> res;
        size_t pos = 0;
        while ((pos = arrStr.find('"', pos)) != std::string::npos) {
            size_t end = arrStr.find('"', pos + 1);
            if (end == std::string::npos) break;
            res.push_back(arrStr.substr(pos + 1, end - pos - 1));
            pos = end + 1;
        }
        return res;
    };

    size_t objStart = 0;
    while ((objStart = json.find('{', objStart)) != std::string::npos) {
        size_t objEnd = json.find('}', objStart);
        if (objEnd == std::string::npos) break;
        std::string objStr = json.substr(objStart, objEnd - objStart);

        ThesaurusGroup g;
        size_t trigPos = objStr.find("\"triggers\"");
        size_t relPos = objStr.find("\"related\"");

        if (trigPos != std::string::npos) {
            size_t arrStart = objStr.find('[', trigPos);
            size_t arrEnd = objStr.find(']', arrStart);
            if (arrStart != std::string::npos && arrEnd != std::string::npos) {
                g.triggers = extractStrings(objStr.substr(arrStart, arrEnd - arrStart));
            }
        }
        if (relPos != std::string::npos) {
            size_t arrStart = objStr.find('[', relPos);
            size_t arrEnd = objStr.find(']', arrStart);
            if (arrStart != std::string::npos && arrEnd != std::string::npos) {
                g.related = extractStrings(objStr.substr(arrStart, arrEnd - arrStart));
            }
        }
        if (!g.triggers.empty() && !g.related.empty()) outData.push_back(g);
        objStart = objEnd + 1;
    }
}

void SaveThesaurusJson() {
    const auto thes = Platform::HarkenUserData::EnsureThesaurusFileUtf8(GetExeDirUtf8());
    if (thes.readOnly) return;
    const std::string path = Platform::HarkenUserData::WideToUtf8Path(thes.activePath);
    Platform::FileSystem::StreamWriter writer;
    if (writer.Open(path, false, true)) {
        writer.Write(GenerateThesaurusJson(g_userThesaurus));
    }
}

void LoadThesaurusJson() {
    if (g_userThesaurusLoaded) return;
    const auto thes = Platform::HarkenUserData::EnsureThesaurusFileUtf8(GetExeDirUtf8());
    const std::string path = Platform::HarkenUserData::WideToUtf8Path(thes.activePath);
    std::string json;
    bool loaded = Platform::FileSystem::ReadFileText(path, json);
    if (loaded) {
        g_userThesaurus.clear();
        ParseThesaurusJson(json, g_userThesaurus);
    } else {
        // 若本地没有 JSON，自动用你的心血库生成一份标准的 JSON
        g_userThesaurus = {
            { {"火", "燃烧", "炎", "fire", "flame", "burn", "ignite"}, {"Fire", "Flame", "Burn", "Ignite", "Blaze", "Inferno", "Whoosh", "Crackling", "火", "燃烧", "灰烬"} },
            { {"光", "魔法", "闪烁", "能量", "激光", "magic", "light", "glow", "spell"}, {"Magic", "Spell", "Glow", "Sparkle", "Laser", "Energy", "Shine", "Aura", "Cast", "光", "魔法", "神圣"} },
            { {"打", "击", "碰", "撞", "hit", "impact", "punch", "smash", "crash"}, {"Hit", "Impact", "Punch", "Smash", "Crash", "Thud", "Slam", "Strike", "打击", "碰撞", "重击", "碎裂"} },
            { {"风", "气流", "挥", "wind", "air", "whoosh", "swoosh", "swish"}, {"Wind", "Air", "Whoosh", "Swoosh", "Swish", "Flyby", "Gust", "Breeze", "风", "气流", "挥舞"} },
            { {"水", "液", "流", "滴", "water", "liquid", "splash", "stream", "drop"}, {"Water", "Liquid", "Splash", "Stream", "Drop", "Underwater", "Bubble", "水", "飞溅", "滴落"} },
            { {"冰", "雪", "冻", "ice", "snow", "freeze", "frost", "cold"}, {"Ice", "Snow", "Freeze", "Frost", "Cold", "Shatter", "冰", "冰霜", "碎冰", "冻结"} },
            { {"雷", "电", "lightning", "electric", "thunder", "shock", "zap", "spark"}, {"Lightning", "Electric", "Thunder", "Shock", "Zap", "Spark", "雷", "闪电", "电击", "电流"} },
            { {"界面", "系统", "按键", "ui", "button", "click", "pop", "hud"}, {"UI", "Button", "Click", "Confirm", "Cancel", "Pop", "Notification", "Select", "界面", "按键"} },
            { {"科幻", "机甲", "机械", "sci-fi", "scifi", "mech", "robot", "cyber"}, {"Sci-Fi", "Mech", "Robot", "Cybernetic", "Tech", "Servo", "Hydraulic", "科幻", "机械", "伺服"} },
            { {"血", "肉", "骨", "撕", "blood", "gore", "flesh", "bone", "rip", "tear"}, {"Gore", "Blood", "Flesh", "Bone", "Rip", "Tear", "Splatter", "血肉", "骨折", "撕裂", "喷溅"} },
            { {"枪", "弹", "射", "gun", "weapon", "shoot", "firearm", "bullet", "reload"}, {"Gun", "Weapon", "Shoot", "Bullet", "Reload", "Shell", "Mag", "Rifle", "枪械", "射击", "换弹"} },
            { {"科幻武器", "激光枪", "镭射", "blaster", "laser gun", "plasma"}, {"Blaster", "Plasma", "Laser", "Pew", "Sci-Fi Gun", "Charge", "镭射", "等离子", "充能"} },
            { {"怪物", "兽", "吼", "monster", "creature", "beast", "roar", "growl"}, {"Monster", "Creature", "Beast", "Roar", "Growl", "Snarl", "Bite", "怪物", "咆哮", "嘶吼", "野兽"} }
        };
        SaveThesaurusJson();
    }
    g_userThesaurusLoaded = true;
}

std::vector<std::string> SplitThesaurusWords(std::string text) {
    size_t pos;
    while ((pos = text.find("，")) != std::string::npos) text.replace(pos, 3, " ");
    while ((pos = text.find("、")) != std::string::npos) text.replace(pos, 3, " ");
    std::vector<std::string> words;
    std::string current;
    for (char c : text) {
        if (c == ' ' || c == ',' || c == '|' || c == '\t') {
            if (!current.empty()) { words.push_back(current); current.clear(); }
        } else { current += c; }
    }
    if (!current.empty()) words.push_back(current);
    return words;
}
