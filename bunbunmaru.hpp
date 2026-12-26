#pragma once
#include <cstdint>
#ifdef __3DS__
#include <citro3d.h>
#include <tex3ds.h>
#endif

namespace Bunbunmaru
{
#ifdef __3DS__
// Fetch a release file at startup, before the menu updater is initialized.
const char *FetchResource(const char *filename, const char *destination, unsigned size, const char *sha256,
                          bool (*progress)(unsigned, unsigned));
#endif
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
#ifdef __3DS__
    void (*image)(C3D_Tex *, const Tex3DS_SubTexture *, float, float, u32, float, float) = nullptr;
    void (*fill)(float, float, float, float, u32) = nullptr;

    template <class Batch> static MenuRenderer ForScreen()
    {
        MenuRenderer renderer;
        renderer.image = [](C3D_Tex *texture, const Tex3DS_SubTexture *region, float x, float y, u32 color,
                            float sx, float sy) { Batch::Image({texture, region}, x, y, color, sx, sy); };
        renderer.fill = [](float x, float y, float w, float h, u32 color) { Batch::Solid(x, y, 0, w, h, color); };
        return renderer;
    }
#endif
    void (*updateLabel)(float x, float y, bool selected, unsigned opacity) = nullptr;
    void (*version)(const char *number, float slide, unsigned opacity) = nullptr;
};

bool Initialize(const char *launchPath, MenuRenderer renderer);
void DrawLabel(float x, float y, bool selected, unsigned opacity);
void DrawVersion(float slide, unsigned opacity);
void Check();
bool Active();
void Input();
void Draw();
bool ExitRequested();
void Shutdown();
}
