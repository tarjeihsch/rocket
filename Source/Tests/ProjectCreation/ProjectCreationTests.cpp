// The asserts are the test, so they must not compile away in a release build.
#undef NDEBUG

#include <algorithm>
#include <assert.h>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include <ProjectCreation.h>

static const std::filesystem::path Templates(ROCKET_TEMPLATES);
static const std::filesystem::path Directory(PROJECT_CREATION_TEST_DIRECTORY);
static const std::filesystem::path Prefix("C:/Rocket");

static std::vector<std::string> FilesUnder(const std::filesystem::path& root)
{
    std::vector<std::string> files;

    for (const std::filesystem::directory_entry& entry : std::filesystem::recursive_directory_iterator(root))
    {
        if (entry.is_regular_file())
        {
            files.push_back(std::filesystem::relative(entry.path(), root).generic_string());
        }
    }

    std::ranges::sort(files);
    return files;
}

static std::string ReadText(const std::filesystem::path& path)
{
    std::ifstream file(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
}

static void TestCopiesEachTemplateWithTheNameAndPrefix()
{
    const auto templates = ProjectCreation::AvailableTemplates(Templates);
    assert(!templates.empty());

    for (const auto& [template_name, template_root] : templates)
    {
        const std::filesystem::path output = Directory / "Copies" / template_name;
        std::string error;

        assert(ProjectCreation::CreateProject(output, "MyGame", Prefix, Templates, template_name, error));
        assert(error.empty());

        assert(FilesUnder(output) == FilesUnder(template_root));
        assert(ReadText(output / "CMakeLists.txt").contains("project(MyGame CXX)"));
        assert(ReadText(output / "CMakePresets.json").contains("\"CMAKE_PREFIX_PATH\": \"C:/Rocket\""));

        for (const std::string& file : FilesUnder(output))
        {
            assert(!ReadText(output / file).contains("{{"));
        }
    }
}

static void TestBadNameTemplateAndUsedFolderFail()
{
    const std::filesystem::path output = Directory / "Refused";
    const std::string template_name = ProjectCreation::AvailableTemplates(Templates).begin()->first;
    std::string error;

    assert(!ProjectCreation::CreateProject(output, "1Game", Prefix, Templates, template_name, error));
    assert(error.contains("1Game"));

    error.clear();
    assert(!ProjectCreation::CreateProject(output, "MyGame", Prefix, Templates, "MissingTemplate", error));
    assert(error.contains("MissingTemplate"));

    std::filesystem::create_directories(output);
    std::ofstream(output / "Kept.txt").close();

    error.clear();
    assert(!ProjectCreation::CreateProject(output, "MyGame", Prefix, Templates, template_name, error));
    assert(error.contains("not empty"));
    assert(FilesUnder(output) == std::vector<std::string>{ "Kept.txt" });
}

int main()
{
    std::filesystem::remove_all(Directory);

    TestCopiesEachTemplateWithTheNameAndPrefix();
    TestBadNameTemplateAndUsedFolderFail();

    std::filesystem::remove_all(Directory);
    std::printf("ProjectCreation tests passed\n");

    return 0;
}
