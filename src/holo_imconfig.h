#pragma once
// ImGui user config (passed via -DIMGUI_USER_CONFIG). Must be identical for every file
// that includes imgui.h, so the ImGui objects and dllmain.cpp are built with the same define.

// Failed ImGui asserts are logged instead of calling abort() (which kills the game).
void HoloImAssert(const char* expr, const char* file, int line);
#define IM_ASSERT(_EXPR) ((_EXPR) ? (void)0 : HoloImAssert(#_EXPR, __FILE__, __LINE__))
