#pragma once

// 近义词库：搜索时按它扩展关键字，设置页里可以编辑、导入和导出。
// 用到时才读文件，全部在 UI 线程调用。

#include "SearchQuery.h"

#include <string>
#include <vector>

// F-034: Thesaurus data for synonym-based search expansion (loaded lazily)
using ThesaurusGroup = SynonymGroup;

// 词库内容；LoadThesaurusJson 之后才有。改完要调用 SaveThesaurusJson
extern std::vector<ThesaurusGroup> g_userThesaurus;
extern bool g_userThesaurusLoaded;

// 读本地词库，已经读过就直接返回；没有文件时写入内置的一份
void LoadThesaurusJson();
void SaveThesaurusJson();

// 解析结果追加到 outData，不清空它；格式不对的条目会跳过
void ParseThesaurusJson(const std::string& json, std::vector<ThesaurusGroup>& outData);

// 按空格、制表符、中英文逗号、顿号和竖线拆词
std::vector<std::string> SplitThesaurusWords(std::string text);
