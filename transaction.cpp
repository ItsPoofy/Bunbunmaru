#include "internal.hpp"
#include <mbedtls/sha256.h>
#include <sys/stat.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>

namespace Bunbunmaru
{
namespace
{
constexpr char journal[] = ".bunbunmaru/install";
constexpr char pending[] = ".bunbunmaru/plan";
constexpr char titlePath[] = ".bunbunmaru/title.cia";
using Stream = std::unique_ptr<FILE, decltype(&fclose)>;

bool Exists(const string &path)
{
    struct stat info{};
    return stat(path.c_str(), &info) == 0;
}

bool Allowed(const string &path)
{
    if (path == executable && !cia)
        return true;
    for (unsigned i = 0; i < game->count; ++i)
        if (path == string("assets/") + game->assets[i])
            return true;
    return false;
}

bool Matches(const string &path, const File &file)
{
    struct stat info{};
    if (stat(path.c_str(), &info) || info.st_size != file.size)
        return false;
    Stream in(fopen(path.c_str(), "rb"), fclose);
    if (!in)
        return false;
    mbedtls_sha256_context hash;
    mbedtls_sha256_init(&hash);
    mbedtls_sha256_starts(&hash, 0);
    unsigned char block[8192], digest[32];
    size_t n;
    while (!cancelled && (n = fread(block, 1, sizeof(block), in.get())))
        mbedtls_sha256_update(&hash, block, n);
    mbedtls_sha256_finish(&hash, digest);
    mbedtls_sha256_free(&hash);
    char hex[65];
    for (int i = 0; i < 32; ++i)
        snprintf(hex + 2 * i, 3, "%02x", digest[i]);
    return !cancelled && !ferror(in.get()) && file.digest == hex;
}

int Version(const string &value)
{
    unsigned major, minor, patch;
    char tail;
    if (sscanf(value.c_str(), "%3u.%3u.%3u%c", &major, &minor, &patch, &tail) != 3 ||
        major > 999 || minor > 999 || patch > 999)
        return -1;
    return int(major * 1000000 + minor * 1000 + patch);
}

string Cache(const File &file)
{
    string key = file.path;
    std::replace(key.begin(), key.end(), '/', '_');
    return ".bunbunmaru/" + key + "-" + file.digest + ".part";
}

bool Restore(const string &path, bool existed)
{
    const string old = path + ".bun-old";
    if (existed && !Exists(old))
        return true;
    if (Exists(path) && remove(path.c_str()))
        return false;
    return !existed || !rename(old.c_str(), path.c_str());
}

bool Finish(bool rollback)
{
    Stream in(fopen(journal, "rb"), fclose);
    if (!in)
        return false;
    char row[256];
    while (fgets(row, sizeof(row), in.get()))
    {
        string line(row);
        if (!line.ends_with('\n') || line.size() < 4 || line[1] != ' ' ||
            (line[0] != '0' && line[0] != '1'))
            return false;
        string path = line.substr(2, line.size() - 3);
        if (!Allowed(path))
            return false;
        if (rollback)
        {
            if (!Restore(path, line[0] == '1'))
                return false;
        }
        else
        {
            string backup = path + ".bun-old";
            if (Exists(backup) && remove(backup.c_str()))
                return false;
        }
    }
    if (ferror(in.get()))
        return false;
    in.reset();
    return remove(journal) == 0;
}

constexpr char committed[] = ".bunbunmaru/committed";
}

bool Recover()
{
    if (Exists(journal) && !Finish(!Exists(committed)))
        return false;
    if (Exists(committed) && remove(committed))
        return false;
    return true;
}

const char *Plan(const string &manifest, Release &release)
{
    constexpr auto invalid = "Invalid release manifest";
    if (!manifest.ends_with('\n') || manifest.find('\0') != string::npos)
        return invalid;
    char id[24], version[16], tail;
    unsigned format;
    if (sscanf(manifest.substr(0, manifest.find('\n')).c_str(), "BUN1 %23s %15s %u%c",
               id, version, &format, &tail) != 3 || id != string(game->id) || Version(version) < 0)
        return invalid;
    if (Version(version) < Version(game->version))
        return "Already up to date";
    if (format != game->assetVersion)
        return "New converter required";
    release = {};
    release.version = version;
    const string binary = string(game->id) + (cia ? ".cia" : ".3dsx");
    std::vector<string> seen;
    for (size_t pos = manifest.find('\n') + 1; pos < manifest.size();)
    {
        const auto end = manifest.find('\n', pos);
        const string line = manifest.substr(pos, end - pos);
        pos = end + 1;
        char digest[65], name[160];
        unsigned bytes;
        if (sscanf(line.c_str(), "%64[0-9a-f] %9u %159s%c", digest, &bytes, name, &tail) != 3 ||
            strlen(digest) != 64 || !bytes || bytes > 128 * 1024 * 1024)
            return invalid;
        string path(name);
        if (path == string(game->id) + (cia ? ".3dsx" : ".cia"))
            continue;
        if (std::find(seen.begin(), seen.end(), path) != seen.end() ||
            (path != binary && !Allowed(path)))
            return invalid;
        seen.push_back(path);
        if (cia && path == binary)
        {
            if (release.version == game->version)
                continue;
            path = titlePath;
        }
        File file{path, digest, bytes};
        if (!Matches(path, file))
        {
            if (release.bytes > 512 * 1024 * 1024 - bytes)
                return invalid;
            release.bytes += bytes;
            release.files.push_back(file);
        }
    }
    if (std::find(seen.begin(), seen.end(), binary) == seen.end())
        return invalid;
    return release.files.empty() ? "Already up to date" : nullptr;
}

const char *Install(const Release &release)
{
#ifdef _WIN32
    mkdir(".bunbunmaru");
#else
    mkdir(".bunbunmaru", 0755);
#endif
    if (!Recover())
        return "Recovery failed. Check SD card";
    const string base = string("https://github.com/") + game->repository +
                        "/releases/download/v" + release.version + "/";
    for (const File &file : release.files)
    {
        string cache = Cache(file);
        const string name = file.path == executable ? executable :
                            file.path == titlePath ? string(game->id) + ".cia" : file.digest + ".bin";
        if (Matches(cache, file))
            downloaded += file.size;
        else if (cancelled || !Download(base + name, file, cache))
            return "Download interrupted. Retry";
        if (cancelled)
            return "Cancelled";
        if (!Matches(cache, file))
        {
            if (!cancelled)
                remove(cache.c_str());
            return "File verification failed";
        }
    }
    if (cancelled)
        return "Cancelled";
    Stream out(fopen(pending, "wb"), fclose);
    if (!out)
        return "Cannot write to SD card";
    bool title = false;
    for (const File &file : release.files)
    {
        if (file.path == titlePath)
        {
            title = true;
            continue;
        }
        if (Exists(file.path + ".bun-old") ||
            fprintf(out.get(), "%d %s\n", int(Exists(file.path)), file.path.c_str()) < 0)
            return "Check SD card and retry";
    }
    if (fclose(out.release()) || rename(pending, journal))
        return "Cannot save recovery plan";
    bool ok = true;
    for (const File &file : release.files)
    {
        const auto &path = file.path;
        if (path == titlePath)
            continue;
        const string backup = path + ".bun-old";
        if ((Exists(path) && rename(path.c_str(), backup.c_str())) ||
            rename(Cache(file).c_str(), path.c_str()))
        {
            ok = false;
            break;
        }
    }
    if (ok && title)
    {
        const auto &file = *std::find_if(release.files.begin(), release.files.end(),
            [](const File &f) { return f.path == titlePath; });
        ok = InstallTitle(Cache(file).c_str());
        if (ok)
            remove(Cache(file).c_str());
    }
    if (ok)
    {
        FILE *done = fopen(committed, "wb");
        ok = done && !fclose(done);
    }
    if (!Recover())
        return "Recovery pending. Restart";
    return ok ? nullptr : "Install failed. Files restored";
}
}
