#include "internal.hpp"
#include <mbedtls/sha256.h>
#include <sys/stat.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <cerrno>
#ifdef __3DS__
#include <3ds.h>
#endif

namespace Bunbunmaru
{
namespace
{
constexpr char journal[] = ".bunbunmaru/install";
constexpr char pending[] = ".bunbunmaru/plan";
constexpr char titlePath[] = ".bunbunmaru/title.cia";
using Stream = std::unique_ptr<FILE, decltype(&fclose)>;

enum class Presence { Missing, Present, Error };

Presence Inspect(const string &path, struct stat &info)
{
    if (stat(path.c_str(), &info))
        return errno == ENOENT ? Presence::Missing : Presence::Error;
    return S_ISREG(info.st_mode) ? Presence::Present : Presence::Error;
}

Presence Inspect(const string &path)
{
    struct stat info{};
    return Inspect(path, info);
}

bool RemoveIfPresent(const string &path)
{
    const auto state = Inspect(path);
    return state == Presence::Missing || (state == Presence::Present && !remove(path.c_str()));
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

enum class Match { Different, Equal, Error };

Match Matches(const string &path, const File &file)
{
    struct stat info{};
    const auto state = Inspect(path, info);
    if (state == Presence::Error)
        return Match::Error;
    if (state == Presence::Missing)
        return Match::Different;
    Stream in(fopen(path.c_str(), "rb"), fclose);
    if (!in)
        return Match::Error;
    if (info.st_size != file.size)
        return Match::Different;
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
    if (cancelled || ferror(in.get()))
        return Match::Error;
    return file.digest == hex ? Match::Equal : Match::Different;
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

// A standalone executable in /3ds is selectable in the Homebrew Launcher
// even if power is lost before the new executable reaches its normal path.
string Backup(const string &path, bool launchable)
{
    if (launchable)
        return string("../") + game->id + "-recovery.3dsx";
    return path + ".bun-old";
}

bool Restore(const string &path, const string &old, bool existed)
{
    if (existed)
    {
        const auto backup = Inspect(old);
        if (backup != Presence::Present)
            return backup == Presence::Missing;
    }
    if (!RemoveIfPresent(path))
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
            (line[0] != '0' && line[0] != '1' && line[0] != '2'))
            return false;
        string path = line.substr(2, line.size() - 3);
        const bool launchable = line[0] == '2';
        if (!Allowed(path) || (launchable && path != executable))
            return false;
        const string backup = Backup(path, launchable);
        if (rollback)
        {
            if (!Restore(path, backup, line[0] != '0'))
                return false;
        }
        else
        {
            if (!RemoveIfPresent(backup))
                return false;
        }
    }
    if (ferror(in.get()))
        return false;
    in.reset();
    return remove(journal) == 0;
}

constexpr char installedCia[] = ".bunbunmaru/installed-cia";

bool InstalledCiaMatches(const string &digest)
{
    Stream in(fopen(installedCia, "rb"), fclose);
    char saved[65]{};
    return in && fread(saved, 1, sizeof(saved), in.get()) == digest.size() && digest == saved;
}

constexpr char committed[] = ".bunbunmaru/committed";
}

#ifdef __3DS__
namespace
{
struct ResourceRequest
{
    File file;
    string url;
    const char *error = nullptr;

    static void Run(void *context)
    {
        auto &request = *static_cast<ResourceRequest *>(context);
        const File &file = request.file;
        if (Matches(file.path, file) == Match::Equal)
            return;
        const string partial = file.path + ".part";
        if (Matches(partial, file) != Match::Equal)
        {
            if (cancelled)
                return;
            const bool ok = Connect();
            const bool complete = ok && Download(request.url, file, partial);
            Disconnect();
            if (!complete)
            {
                request.error = transferError ? transferError : "Download interrupted";
                return;
            }
            if (Matches(partial, file) != Match::Equal)
            {
                if (!cancelled)
                    remove(partial.c_str());
                request.error = "Resource verification failed";
                return;
            }
        }
        if (!RemoveIfPresent(file.path) || rename(partial.c_str(), file.path.c_str()))
            request.error = "Cannot save converter resources";
    }
};
}

const char *FetchResource(const char *filename, const char *destination, unsigned size, const char *sha256,
                          bool (*progress)(unsigned, unsigned))
{
    ResourceRequest request{{destination, sha256, size},
        string("https://github.com/") + game->repository + "/releases/download/v" + game->version + "/" + filename};
    cancelled = false;
    downloaded = 0;
    transferError = nullptr;
    Thread thread = threadCreate(ResourceRequest::Run, &request, 128 * 1024, 0x31, -2, false);
    if (!thread)
        return "Cannot start download";
    while (threadJoin(thread, 50000000LL) != 0)
        if (!cancelled && !progress(downloaded.load(), size))
            cancelled = true;
    threadFree(thread);
    return cancelled ? "Cancelled" : request.error;
}
#endif

bool Recover()
{
    const auto plan = Inspect(journal);
    const auto marker = Inspect(committed);
    if (plan == Presence::Error || marker == Presence::Error)
        return false;
    if (plan == Presence::Present && !Finish(marker == Presence::Missing))
        return false;
    return marker == Presence::Missing || !remove(committed);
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
            if (release.version == game->version && InstalledCiaMatches(digest))
                continue;
            path = titlePath;
        }
        File file{path, digest, bytes};
        const auto match = Matches(path, file);
        if (match == Match::Error)
            return "Cannot read installed file";
        if (match == Match::Different)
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
    const int created = mkdir(".bunbunmaru");
#else
    const int created = mkdir(".bunbunmaru", 0755);
#endif
    if (created && errno != EEXIST)
        return "Cannot create update folder";
    if (!Recover())
        return "Recovery failed. Check SD card";
#ifdef __3DS__
    FS_ArchiveResource sd{};
    if (R_FAILED(FSUSER_GetSdmcArchiveResource(&sd)) || !sd.clusterSize)
        return "Cannot check SD free space";
    // Reserve clusters for the journal and commit marker. Existing staged
    // data can be resumed or overwritten without allocating it twice.
    uint64_t clusters = 2;
    for (const File &file : release.files)
    {
        struct stat info{};
        const auto state = Inspect(Cache(file), info);
        if (state == Presence::Error)
            return "Cannot read update cache";
        const auto count = [&](uint64_t bytes) {
            return (bytes + sd.clusterSize - 1) / sd.clusterSize;
        };
        const auto needed = count(file.size);
        const auto staged = state == Presence::Present ? count(info.st_size) : 0;
        if (needed > staged)
            clusters += needed - staged;
        if (file.path == titlePath)
            clusters += needed;
    }
    if (clusters > sd.freeClusters)
        return "Not enough free SD space";
#endif
    const string base = string("https://github.com/") + game->repository +
                        "/releases/download/v" + release.version + "/";
    for (const File &file : release.files)
    {
        string cache = Cache(file);
        const string name = file.path == executable ? executable :
                            file.path == titlePath ? string(game->id) + ".cia" : file.digest + ".bin";
        const auto cached = Matches(cache, file);
        if (cached == Match::Error)
            return "Cannot read update cache";
        if (cached == Match::Equal)
        {
            downloaded += file.size;
            continue;
        }
        if (cancelled || !Download(base + name, file, cache))
            return "Download interrupted. Retry";
        if (cancelled)
            return "Cancelled";
        const auto verified = Matches(cache, file);
        if (verified == Match::Error)
            return "Cannot read downloaded file";
        if (verified == Match::Different)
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
        const auto original = Inspect(file.path);
        const bool launchable = file.path == executable && original == Presence::Present;
        const int kind = launchable ? 2 : int(original == Presence::Present);
        if (original == Presence::Error || Inspect(Backup(file.path, launchable)) != Presence::Missing ||
            fprintf(out.get(), "%d %s\n", kind, file.path.c_str()) < 0)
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
        const auto original = Inspect(path);
        const string backup = Backup(path, path == executable && original == Presence::Present);
        if (original == Presence::Error ||
            (original == Presence::Present && rename(path.c_str(), backup.c_str())) ||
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
        ok = RemoveIfPresent(installedCia) && InstallTitle(Cache(file).c_str());
        if (ok)
        {
            remove(Cache(file).c_str());
            // A missing or incomplete receipt only causes another offer.
            Stream receipt(fopen(installedCia, "wb"), fclose);
            if (receipt)
                fwrite(file.digest.data(), 1, file.digest.size(), receipt.get());
        }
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
