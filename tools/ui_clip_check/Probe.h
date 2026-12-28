#pragma once

#include "imgui.h"
#include <cstddef>
#include <string>

struct AppState;
struct ImRect;

// Linked only in the opt-in recorder. Rectangles are in the same coordinate
// space as the viewport, including on desktops with a nonzero origin.
namespace ui_clip {
bool MinimumWindow();
void PrepareWindow(void* window);
void Begin(AppState& state);
void StatusText(const char* id, const char* format, ...);
void Results(float pitch, std::size_t rows);
void Column(int index, const char* name, ImVec2 pos);
void FirstRow(float y, float height);
void FileName(const char* name, ImVec2 origin, float width, float height, bool wrap);
void TableBody(const ImRect& body);
void Dialog(int page);
void Navigation(int page, const char* label, ImVec2 pos, ImVec2 extent, ImVec4 clip);
void FieldLabel(const std::string& id, const char* label, float right);
void Item(const std::string& id);
void Action(const char* label);
void Combo(const char* text, ImVec2 pos, ImVec2 size, float right);
const char* DoneLabel(const char* original);
bool Presented(int width, int height);
} // namespace ui_clip
