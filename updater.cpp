#include "internal.hpp"
#include "game.hpp"
#include <3ds.h>
#include <vector>
#include <zlib.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <sys/stat.h>

namespace Bunbunmaru
{
const Game *game = &settings;
bool cia;
string executable;
std::atomic<bool> cancelled;
std::atomic<unsigned> downloaded;

namespace
{
enum class State { Closed, Checking, Offer, Installing, Message, Complete, RestartFailed };
std::atomic<State> state{State::Closed};
Thread worker;
Release release;
const char *message;
bool exiting, standardPath;
C3D_Tex atlas{};
// The system font owns the sheet data. Only the texture descriptors live here.
std::vector<C3D_Tex> sheets;
MenuRenderer menu;

void Notify(const char *text)
{
    message = text;
    state = State::Message;
}

void Run(void *)
{
    const bool checking = state == State::Checking;
    const char *error = "Cannot connect. Check Wi-Fi";
    if (Connect())
    {
        if (checking)
        {
            string body;
            const int status = Fetch(string("https://github.com/") + game->repository +
                                     "/releases/latest/download/bunbunmaru.txt", body);
            if (status == 404)
                error = "No update package published";
            else if (status == 200)
                error = Plan(body, release);
        }
        else
            error = Install(release);
    }
    if (error && transferError)
        error = transferError;
    Disconnect();
    if (error)
        Notify(cancelled ? "Cancelled" : error);
    else
        state = checking ? State::Offer : State::Complete;
}

void Join()
{
    if (worker)
    {
        threadJoin(worker, U64_MAX);
        threadFree(worker);
        worker = nullptr;
    }
}

void Start(State next)
{
    Join();
    cancelled = false;
    downloaded = 0;
    state = next;
    worker = threadCreate(Run, nullptr, 128 * 1024, 0x31, -2, false);
    if (!worker)
        Notify("Not enough memory");
}

void Sprite(int u, int v, int w, int h, float x, float y, u32 color)
{
    if (!atlas.data)
    {
        if (!C3D_TexInit(&atlas, 256, 128, GPU_RGBA8))
            return;
        uLongf length = atlas.size;
        if (uncompress(static_cast<Bytef *>(atlas.data), &length, labels, sizeof(labels)) != Z_OK)
        {
            C3D_TexDelete(&atlas);
            atlas = {};
            return;
        }
        C3D_TexFlush(&atlas);
    }
    Tex3DS_SubTexture region{u16(w), u16(h), u / 256.f, 1 - v / 128.f,
                             (u + w) / 256.f, 1 - (v + h) / 128.f};
    menu.image(&atlas, &region, x, y, color, 1, 1);
}

constexpr u32 Color(u8 red, u8 green, u8 blue, u8 alpha)
{
    return red | (u32(green) << 8) | (u32(blue) << 16) | (u32(alpha) << 24);
}

void Line(const char *text, int y, float size, u32 color)
{
    auto *font = fontGetSystemFont();
    if (!font)
        return;
    const auto *info = fontGetGlyphInfo(font);
    if (sheets.empty())
    {
        sheets.resize(info->nSheets);
        for (unsigned i = 0; i < sheets.size(); ++i)
        {
            auto &sheet = sheets[i];
            sheet.data = fontGetGlyphSheetTex(font, i);
            sheet.fmt = GPU_TEXCOLOR(info->sheetFmt);
            sheet.size = info->sheetSize;
            sheet.width = info->sheetWidth;
            sheet.height = info->sheetHeight;
            C3D_TexSetFilter(&sheet, GPU_LINEAR, GPU_LINEAR);
            C3D_TexSetWrap(&sheet, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
        }
    }

    // All updater messages use ASCII. Fit each line to the 284-pixel panel.
    float width = 0;
    for (const char *p = text; *p; ++p)
    {
        const int glyph = fontGlyphIndexFromCodePoint(font, u8(*p));
        width += fontGetCharWidthInfo(font, glyph)->charWidth;
    }
    if (width <= 0)
        return;
    const float scale = std::min(size, 284.f / width);
    float x = 160 - width * scale * .5f;
    for (const char *p = text; *p; ++p)
    {
        const int glyph = fontGlyphIndexFromCodePoint(font, u8(*p));
        fontGlyphPos_s pos;
        fontCalcGlyphPos(&pos, font, glyph, GLYPH_POS_CALC_VTXCOORD, 1, 1);
        const auto &uv = pos.texcoord;
        const auto &v = pos.vtxcoord;
        if (pos.width > 0 && unsigned(pos.sheetIndex) < sheets.size())
        {
            Tex3DS_SubTexture region{u16(pos.width), u16(v.bottom - v.top), uv.left, uv.top, uv.right, uv.bottom};
            menu.image(&sheets[pos.sheetIndex], &region, x + v.left * scale, y + v.top * size, color, scale, size);
        }
        x += pos.xAdvance * scale;
    }
}
}

bool Initialize(const char *launchPath, MenuRenderer renderer)
{
    if (!renderer.image || !renderer.fill)
        return false;
    menu = renderer;
    u64 running = 0;
    cia = game->title && R_SUCCEEDED(APT_GetProgramID(&running)) && running == game->title;
    executable = string(game->id) + ".3dsx";
    const string expected = string("/3ds/") + game->id + "/" + executable;
    standardPath = launchPath && (expected == launchPath || "sdmc:" + expected == launchPath ||
                                  "sdmc:/" + expected == launchPath || executable == launchPath);
    return game->embedded || Recover();
}

bool InstallTitle(const char *path)
{
    u64 running = 0;
    if (!cia || R_FAILED(APT_GetProgramID(&running)) || running != game->title || R_FAILED(amInit()))
        return false;
    Handle input = 0, output = 0;
    string source = string("/3ds/") + game->id + "/" + path;
    AM_TitleInfo info{};
    bool ok = R_SUCCEEDED(FSUSER_OpenFileDirectly(&input, ARCHIVE_SDMC, fsMakePath(PATH_EMPTY, ""),
        fsMakePath(PATH_ASCII, source.c_str()), FS_OPEN_READ, 0)) &&
        R_SUCCEEDED(AM_GetCiaFileInfo(MEDIATYPE_SD, &info, input)) && info.titleID == running &&
        R_SUCCEEDED(AM_StartCiaInstall(MEDIATYPE_SD, &output));
    if (ok)
    {
        u64 position = 0;
        u8 data[16384];
        while (true)
        {
            u32 n = 0, written = 0;
            ok = R_SUCCEEDED(FSFILE_Read(input, &n, position, data, sizeof(data)));
            if (!ok || !n)
                break;
            if (R_FAILED(FSFILE_Write(output, &written, position, data, n, 0)) || written != n)
            {
                ok = false;
                break;
            }
            position += n;
        }
        if (ok)
            ok = R_SUCCEEDED(AM_FinishCiaInstall(output));
        else
            AM_CancelCIAInstall(output);
    }
    if (input)
        FSFILE_Close(input);
    amExit();
    return ok;
}

void Check()
{
    if (game->embedded)
        Notify("Embedded test build");
    else if (!cia && !standardPath)
        Notify("Launch from the install folder");
    else
        Start(State::Checking);
}

bool Active()
{
    return state != State::Closed;
}

bool ExitRequested()
{
    return exiting;
}

// Rosalina uses the same two hb:ldr requests as the Homebrew Launcher.
static bool Relaunch()
{
    Handle loader = 0;
    if (R_FAILED(svcConnectToPort(&loader, "hb:ldr")))
        return false;
    const string path = string("/3ds/") + game->id + "/" + executable;
    const string argument = "sdmc:" + path;
    struct
    {
        u32 count;
        char path[252];
    } args{1, {}};
    snprintf(args.path, sizeof(args.path), "%s", argument.c_str());
    auto request = [loader](int id, const void *data, unsigned bytes) {
        u32 *command = getThreadCommandBuffer();
        command[0] = IPC_MakeHeader(id, 0, 2);
        command[1] = IPC_Desc_StaticBuffer(bytes, id - 2);
        command[2] = reinterpret_cast<u32>(data);
        return R_SUCCEEDED(svcSendSyncRequest(loader)) && R_SUCCEEDED(command[1]);
    };
    const bool ready = request(2, path.c_str(), path.size() + 1) && request(3, &args, sizeof(args));
    svcCloseHandle(loader);
    return ready;
}

void Input()
{
    const State current = state;
    const u32 keys = hidKeysDown();
    if (current == State::Checking || current == State::Installing)
    {
        if (keys & KEY_B)
            cancelled = true;
        return;
    }
    Join();
    bool accept = keys & KEY_A;
    bool back = keys & KEY_B;
    if (keys & KEY_TOUCH)
    {
        touchPosition touch;
        hidTouchRead(&touch);
        if (touch.py >= 165 && touch.py <= 224)
        {
            accept = (current != State::Offer && current != State::Complete) || touch.px < 160;
            back = !accept;
        }
    }
    if (current == State::Complete)
    {
        if (accept || back)
        {
            if (cia)
                aptSetChainloaderToSelf();
            else if (accept && !Relaunch())
            {
                state = State::RestartFailed;
                return;
            }
            exiting = true;
        }
    }
    else if (current == State::RestartFailed)
        exiting = accept || back;
    else if (back || (current == State::Message && accept))
        state = State::Closed;
    else if (current == State::Offer && accept)
        Start(State::Installing);
}

void DrawLabel(float x, float y, bool selected, unsigned opacity)
{
    if (menu.updateLabel)
        return menu.updateLabel(x, y, selected, opacity);
    Sprite(0, 0, 224, 36, x - 5, y - 5, Color(255, 255, selected ? 128 : 255, opacity));
}

void DrawVersion(float slide, unsigned opacity)
{
    string version = game->version;
    if (version.ends_with(".0"))
        version.resize(version.size() - 2);
    if (menu.version)
        return menu.version(version.c_str(), slide, opacity);
    const auto color = Color(255, 255, 255, opacity);
    float x = 310 + slide;
    for (auto it = version.rbegin(); it != version.rend(); ++it)
    {
        const int i = *it == '.' ? 10 : *it - '0';
        const int advance = i == 10 ? 6 : 12;
        x -= advance;
        Sprite(i % 8 * 32, 64 + i / 8 * 32, 29, 27, x - 6, 211, color);
    }
    Sprite(0, 36, 116, 27, x - 118, 211, color);
}

void Draw()
{
    const State current = state;
    if (current == State::Closed)
        return;
    const u32 white = 0xffffffff, gold = Color(255, 230, 158, 255);
    menu.fill(0, 0, 320, 240, Color(10, 6, 27, 232));
    Line("Bunbunmaru", 26, .82f, gold);
    Line((string("Installed   v") + game->version).c_str(), 61, .48f, white);
    const char *action = "A   Close";
    if (current == State::Offer || current == State::Installing)
    {
        char summary[80];
        snprintf(summary, sizeof(summary), "v%s    /    %.2f MiB", release.version.c_str(),
                 release.bytes / 1048576.0);
        Line(summary, 100, .61f, white);
        if (current == State::Offer)
            action = cia && release.version == game->version
                ? "A   Reinstall          B   Cancel"
                : "A   Update          B   Cancel";
        else
        {
            const float fraction = std::min(1.f, float(downloaded.load()) / release.bytes);
            menu.fill(40, 145, 240, 4, 0xff55414d);
            menu.fill(40, 145, 240 * fraction, 4, gold);
            action = fraction < 1 ? "B   Cancel" : "Installing. Keep power on";
        }
    }
    else if (current == State::Complete)
    {
        Line("Update installed", 105, .58f, white);
        action = cia ? "A   Restart" : "A   Restart          B   Exit";
    }
    else if (current == State::RestartFailed)
    {
        Line("Update installed. Restart failed.", 101, .55f, white);
        Line("Reopen the game from the launcher.", 128, .50f, white);
        action = "A   Exit";
    }
    else if (current == State::Checking)
    {
        Line("Checking for updates...", 105, .58f, white);
        action = "B   Cancel";
    }
    else
        Line(message, 105, .57f, white);
    Line(action, 180, .56f, gold);
}

void Shutdown()
{
    cancelled = true;
    Join();
    sheets.clear();
    if (atlas.data)
        C3D_TexDelete(&atlas);
    atlas = {};
}
}
