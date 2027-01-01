#include "test_context.h"
#include "r_ui_utils/context.h"
#include "imgui/imgui.h"
#include <filesystem>
#include <string>
#include <vector>

using namespace std;
namespace fs = std::filesystem;

REGISTER_TEST_FIXTURE(test_context);

namespace
{

// An empty folder that's the working directory while this lives.
struct empty_working_dir
{
    fs::path before = fs::current_path();
    fs::path dir;

    empty_working_dir()
    {
        for(int i = 0; dir.empty(); ++i)
        {
            auto candidate = fs::temp_directory_path() / ("r_ui_utils_context_" + to_string(i));
            if(fs::create_directory(candidate))
                dir = candidate;
        }
        fs::current_path(dir);
    }
    ~empty_working_dir()
    {
        error_code ignored;
        fs::current_path(before, ignored);
        fs::remove_all(dir, ignored);
    }

    vector<string> files() const
    {
        vector<string> names;
        for(auto& e : fs::directory_iterator(dir))
            names.push_back(e.path().filename().string());
        return names;
    }
};

// What an app does with its context: a few frames with a window that moves, more time than ImGui waits before
// it saves (5 s), and the end.
void use_and_destroy(ImGuiContext* ctx)
{
    auto& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(800.0f, 600.0f);
    io.DeltaTime = 10.0f;
    io.Fonts->Build();
    for(float x : {10.0f, 200.0f, 200.0f})
    {
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(x, 10.0f));
        ImGui::Begin("a window");
        ImGui::End();
        ImGui::EndFrame();
    }
    ImGui::DestroyContext(ctx);
}

}

void test_context::test_no_file_in_the_working_directory()
{
    empty_working_dir wd;

    use_and_destroy(r_ui_utils::create_context());
    RTF_ASSERT(wd.files().empty());

    // The same with ImGui's own function does write one: this test would notice it.
    use_and_destroy(ImGui::CreateContext());
    RTF_ASSERT(wd.files() == vector<string>{"imgui.ini"});
}

void test_context::test_the_new_context_is_current()
{
    auto first = ImGui::CreateContext();
    ImGui::SetCurrentContext(first);

    auto second = r_ui_utils::create_context();
    RTF_ASSERT(second != first);
    RTF_ASSERT(ImGui::GetCurrentContext() == second);
    RTF_ASSERT(ImGui::GetIO().IniFilename == nullptr);
    ImGui::DestroyContext(second);

    // The one before it keeps its own setting.
    ImGui::SetCurrentContext(first);
    RTF_ASSERT(string(ImGui::GetIO().IniFilename) == "imgui.ini");
    ImGui::DestroyContext(first);
}
