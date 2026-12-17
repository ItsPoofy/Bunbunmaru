#pragma once
#include "bunbunmaru.hpp"
#include <atomic>
#include <string>
#include <vector>

namespace Bunbunmaru
{
using std::string;
struct File
{
    string path, digest;
    unsigned size;
};
struct Release
{
    string version;
    std::vector<File> files;
    unsigned bytes = 0;
};
extern const Game *game;
extern bool cia;
extern std::atomic<bool> cancelled;
extern std::atomic<unsigned> downloaded;
extern string executable;
const char *Plan(const string &manifest, Release &release);
const char *Install(const Release &release);
bool Recover();
extern const char *transferError;
bool Connect();
void Disconnect();
int Fetch(const string &url, string &body);
bool Download(const string &url, const File &file, const string &path);
bool InstallTitle(const char *path);
}
