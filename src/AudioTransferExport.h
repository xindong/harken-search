#pragma once

// 拖出或发送到 DAW 之前，把选中的音频整理成可以直接交付的文件：
// 有区间、变调、音量等处理时导出临时副本并写回元数据，没有处理时直接用原文件。
// 列表拖出、波形拖出和「发送到 DAW」共用；只在 UI 线程调用，不保存传入的对象。

#include <memory>
#include <string>
#include <vector>

class AudioEngine;
class Database;
struct AppState;
struct DawTarget;
struct FileEntry;

// 登记拖出用的临时文件，超过 30 个时从最早的开始删；带 owner 的由 owner 管，不删
void TrackTempDragFile(const std::string& pathUtf8, std::shared_ptr<const std::string> owner = {});

std::string TransferHarkenMetaForPath(AppState& state, const std::string& path);

// 当前加载的音频：听到什么就交付什么
bool PrepareCurrentAudioForTransfer(AudioEngine& engine,
                                    std::vector<std::string>& outFiles,
                                    std::string& outError,
                                    float regionFadeInNorm,
                                    float regionFadeOutNorm,
                                    bool keepHarkenSearchProcessingSuffix = true,
                                    const std::string& harkenMetaJson = std::string());

// 一组文件路径；outFiles 为空时返回 false，原因写进 outError
bool BuildTransferPayloadForPaths(AudioEngine& engine,
                                  const std::vector<std::string>& sourcePaths,
                                  bool allowRegion,
                                  float regionFadeInNorm,
                                  float regionFadeOutNorm,
                                  bool keepHarkenSearchProcessingSuffix,
                                  std::vector<std::string>& outFiles,
                                  std::string& outError,
                                  Database* database = nullptr);

std::vector<std::string> BuildBrowserTransferSourcePaths(const AppState& state,
                                                         const std::vector<FileEntry>& entries,
                                                         int anchorEntryIndex);

// 当前选中的搜索结果；没有选中时用正在加载的音频
bool BuildTransferPayload(AppState& state,
                          std::vector<std::string>& outFiles,
                          std::string& outError);

bool BuildTransferPayloadForSourcePaths(AppState& state,
                                        const DawTarget& target,
                                        const std::vector<std::string>& sourcePaths,
                                        std::vector<std::string>& outFiles,
                                        std::string& outError);
