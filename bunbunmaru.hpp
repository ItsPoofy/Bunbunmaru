#pragma once
#include <cstdint>

namespace Bunbunmaru
{
struct Game
{
    const char *id;
    const char *repository;
    const char *version;
    unsigned assetVersion;
    std::uint64_t title;
    bool embedded;
    const char *const *assets;
    unsigned count;
};

struct MenuRenderer
{
    void (*updateLabel)(float x, float y, bool selected, unsigned opacity) = nullptr;
    void (*version)(const char *number, float slide, unsigned opacity) = nullptr;
};

bool Initialize(const char *launchPath, MenuRenderer renderer = {});
void DrawLabel(float x, float y, bool selected, unsigned opacity);
void DrawVersion(float slide, unsigned opacity);
void Check();
bool Active();
void Input();
void Draw();
bool ExitRequested();
void Shutdown();
}
