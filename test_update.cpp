// Host integration test. Run only inside a disposable copy of an installation.
#include "internal.hpp"
#include <cassert>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <cstdlib>
namespace fs = std::filesystem;
using namespace Bunbunmaru;
namespace Bunbunmaru
{
const Game *game;
bool cia = false;
string executable;
std::atomic<bool> cancelled;
std::atomic<unsigned> downloaded;
fs::path package;
int requests;

bool Download(const string &url, const File &file, const string &path)
{
    const auto name = url.substr(url.rfind('/') + 1);
    assert(name == (file.path == executable ? executable : file.digest + ".bin"));
    ++requests;
    fs::copy_file(package / name, path, fs::copy_options::overwrite_existing);
    downloaded += file.size;
    return true;
}

bool InstallTitle(const char *) { std::abort(); }
}

static string Read(const fs::path &path)
{
    std::ifstream input(path, std::ios::binary);
    assert(input);
    return string(std::istreambuf_iterator<char>(input), {});
}

int main(int argc, char **argv)
{
    assert(argc == 5);
    package = fs::absolute(argv[1]);
    const auto manifest = Read(package / "bunbunmaru.txt");
    const auto old = fs::absolute(argv[2]);
    const auto assets = fs::absolute(argv[3]);
    const auto root = fs::absolute(argv[4]);
    assert(!fs::exists(root));
    fs::create_directories(root);
    fs::current_path(root);
    const bool th06 = manifest.starts_with("BUN1 th06 ");
    string id = th06 ? "th06" : "th07";
    executable = id + ".3dsx";
    fs::copy_file(old, executable);
    std::vector<string> paths;
    size_t start = 0;
    while ((start = manifest.find(" assets/", start)) != string::npos)
    {
        start += 8;
        paths.push_back(manifest.substr(start, manifest.find('\n', start) - start));
    }
    std::vector<const char *> names;
    for (auto &path : paths)
    {
        names.push_back(path.c_str());
        const auto dest = fs::path("assets") / path;
        fs::create_directories(dest.parent_path());
        fs::copy_file(assets / path, dest);
    }
    Game config{id.c_str(), "test", "0.0.1", th06 ? 3u : 9u, 0, false, names.data(), unsigned(names.size())};
    game = &config;
    const string ui = "assets/" + paths[0];
    std::ofstream(ui) << "previous";
    std::ofstream("score.dat") << "unchanged";
    fs::create_directory("replay");
    std::ofstream("replay/01.rpy") << "existing";
    Release release;
    assert(Plan(manifest + string(64, '1') + " 5 ../score.dat\n", release));
    fs::rename(ui, ui + ".saved");
    fs::create_directory(ui);
    assert(string(Plan(manifest, release)) == "Cannot read installed file");
    assert(Read(executable) == Read(old));
    fs::remove(ui);
    fs::rename(ui + ".saved", ui);
    assert(!Plan(manifest, release) && release.files.size() == 2);
    fs::create_directory(".bunbunmaru");
    std::ofstream(".bunbunmaru/install", std::ios::binary) << "1 " << executable << "\n1 " << ui << "\n";
    fs::rename(executable, executable + ".bun-old");
    fs::copy_file(package / executable, executable);
    fs::rename(ui, ui + ".bun-old");
    fs::create_directory(".bunbunmaru/committed");
    assert(!Recover());
    assert(fs::exists(".bunbunmaru/install") && fs::exists(ui + ".bun-old"));
    fs::remove(".bunbunmaru/committed");
    assert(Recover());
    assert(Read(old) == Read(executable) && Read(ui) == "previous");
    std::cout << id << " interrupted replacement rolled back\n";
    assert(!Install(release));
    assert(requests == 2);
    assert(Read(executable) == Read(package / executable));
    assert(Read(executable) != Read(old));
    assert(Read(ui) == Read(assets / paths[0]));
    assert(Read("score.dat") == "unchanged" && Read("replay/01.rpy") == "existing");
    assert(Plan(manifest, release) && release.files.empty());
    std::cout << id << " replaced executable and one UI asset, preserved data, no remaining changes\n";
}
