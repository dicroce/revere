
#ifndef __r_ui_utils_context_h
#define __r_ui_utils_context_h

#include "imgui/imgui.h"

namespace r_ui_utils
{

// Makes the app's ImGui context, and makes it current. Use this instead of ImGui::CreateContext(), which keeps window
// positions in "imgui.ini" in the working directory. Our apps work in their own program's folder, so on macOS that file
// lands inside the .app, whose code signature is then no longer valid. Our code places the windows itself, so all that's
// lost is where somebody moved a dialog to: it opens in the middle again after a restart.
//
// Inline, because ImGui is a static library: each module has its own current context.
inline ImGuiContext* create_context()
{
    auto ctx = ImGui::CreateContext();
    ImGui::SetCurrentContext(ctx);  // CreateContext() leaves one that's already there current
    ImGui::GetIO().IniFilename = nullptr;
    return ctx;
}

}

#endif
