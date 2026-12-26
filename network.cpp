#include "internal.hpp"
#include "roots.hpp"
#include <3ds.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/ssl.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <malloc.h>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <algorithm>
#include <memory>

extern "C" int64_t mbedtls_ms_time()
{
    return osGetTime();
}

namespace Bunbunmaru
{
const char *transferError;
namespace
{
u32 *buffer;
bool sockets, randomService;
mbedtls_x509_crt roots;
mbedtls_ctr_drbg_context randomState;
mbedtls_ssl_config config;

bool WaitForWifi()
{
    // Older CIA service lists may lack ac:u. Allow SOC to try directly.
    if (R_FAILED(acInit()))
        return true;
    constexpr int pollMs = 250;
    constexpr int timeoutMs = 20000;
    bool ready = false;
    for (int elapsed = 0; !cancelled; elapsed += pollMs)
    {
        u32 status = 0;
        if (R_FAILED(ACU_GetStatus(&status)))
        {
            transferError = "Cannot query Wi-Fi status";
            break;
        }
        if (status == 3)
        {
            ready = true;
            break;
        }
        if (elapsed >= timeoutMs)
        {
            transferError = "Wi-Fi connection timed out";
            break;
        }
        svcSleepThread(pollMs * 1000000LL);
    }
    acExit();
    return ready;
}

int Entropy(void *, unsigned char *out, size_t bytes)
{
    return R_SUCCEEDED(PS_GenerateRandomBytes(out, bytes)) ? 0 : -1;
}

// The updater runs one worker. Its message must survive Disconnect().
char networkMessage[64];

bool NetworkError(const char *stage, int code)
{
    snprintf(networkMessage, sizeof(networkMessage), "GitHub %s (%d)", stage, code);
    transferError = networkMessage;
    return false;
}

bool Ready(int fd, int events, u64 deadline)
{
    pollfd p{fd, events, 0};
    while (!cancelled && svcGetSystemTick() < deadline)
    {
        const int status = poll(&p, 1, 100);
        if (status < 0 && errno == EINTR)
            continue;
        if (status < 0)
            return NetworkError("poll", errno);
        if (status > 0)
        {
            if (p.revents & events)
                return true;
            return NetworkError("socket events", p.revents);
        }
    }
    transferError = "Network request timed out";
    return false;
}

u64 Deadline()
{
    return svcGetSystemTick() + 15ULL * SYSCLOCK_ARM11;
}

bool Temporary(int code)
{
    return code == EAGAIN || code == EWOULDBLOCK || code == EINTR;
}

int Send(void *ctx, const unsigned char *data, size_t size)
{
    const int fd = *static_cast<int *>(ctx);
    const u64 deadline = Deadline();
    while (!cancelled)
    {
        const int result = send(fd, data, size, 0);
        if (result > 0)
            return result;
        if (!result || !Temporary(errno))
        {
            NetworkError("send", result ? errno : 0);
            break;
        }
        if (!Ready(fd, POLLOUT, deadline))
            break;
    }
    return -1;
}

int Receive(void *ctx, unsigned char *data, size_t size)
{
    const int fd = *static_cast<int *>(ctx);
    const u64 deadline = Deadline();
    while (!cancelled)
    {
        const int result = recv(fd, data, size, 0);
        if (result >= 0)
            return result;
        if (!Temporary(errno))
        {
            NetworkError("receive", errno);
            break;
        }
        if (!Ready(fd, POLLIN, deadline))
            break;
    }
    return -1;
}

struct Connection
{
    int fd = -1;
    mbedtls_ssl_context ssl{};
    void Close()
    {
        mbedtls_ssl_free(&ssl);
        if (fd >= 0)
            closesocket(fd);
        fd = -1;
    }

    ~Connection()
    {
        Close();
    }

    bool Open(const string &host)
    {
        for (int attempt = 0; attempt < 2 && !cancelled; ++attempt)
        {
            transferError = nullptr;
            if (TryOpen(host, attempt))
                return true;
            Close();
            if (!attempt && !cancelled)
                svcSleepThread(250000000LL);
        }
        return false;
    }

    bool TryOpen(const string &host, int attempt)
    {
        auto *server = gethostbyname(host.c_str());
        if (!server || !server->h_addr || server->h_length != 4)
        {
            transferError = "Cannot resolve GitHub address";
            return false;
        }
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = htons(443);
        const auto *ip = server->h_addr_list[attempt];
        memcpy(&address.sin_addr, ip ? ip : server->h_addr, 4);
        fd = socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0 || fcntl(fd, F_SETFL, O_NONBLOCK) < 0)
            return NetworkError("socket", errno);
        // Leave room below the SOC service's 64 KiB socket limit.
        const int window = 48 * 1024;
        setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &window, sizeof(window));
        setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &window, sizeof(window));
        // SOC can still report a pending connect after a writable poll.
        // Repeat connect until it succeeds or confirms an existing connection.
        const u64 deadline = Deadline();
        while (connect(fd, reinterpret_cast<sockaddr *>(&address), sizeof(address)) < 0)
        {
            const int code = errno;
            if (code == EISCONN)
                break;
            if (code != EINPROGRESS && code != EALREADY && !Temporary(code))
                return NetworkError("connect", code);
            if (!Ready(fd, POLLOUT, deadline))
                return false;
        }

        mbedtls_ssl_init(&ssl);
        int result = mbedtls_ssl_setup(&ssl, &config);
        if (!result)
            result = mbedtls_ssl_set_hostname(&ssl, host.c_str());
        if (result)
            return NetworkError("TLS setup", result);
        mbedtls_ssl_set_bio(&ssl, &fd, Send, Receive, nullptr);
        result = mbedtls_ssl_handshake(&ssl);
        if (result)
        {
            if (!transferError)
                NetworkError("TLS", result);
            return false;
        }
        const auto flags = mbedtls_ssl_get_verify_result(&ssl);
        if (flags)
            return NetworkError("certificate", flags);
        return true;
    }
};

string Header(const string &headers, const char *name)
{
    size_t start = headers.find("\r\n");
    while (start != string::npos)
    {
        start += 2;
        if (!strncasecmp(headers.c_str() + start, name, strlen(name)))
        {
            start = headers.find_first_not_of(" \t", start + strlen(name));
            return headers.substr(start, headers.find("\r\n", start) - start);
        }
        start = headers.find("\r\n", start);
    }
    return {};
}

int Request(string url, string *manifest, const string &path, unsigned size, unsigned offset)
{
    if (!WaitForWifi())
        return 0;
    for (unsigned redirect = 0; redirect < 5; ++redirect)
    {
        const auto slash = url.find('/', 8);
        if (!url.starts_with("https://") || slash == string::npos ||
            url.find_first_of("\r\n ") != string::npos)
            return 0;
        const string host = url.substr(8, slash - 8);
        if (host != "github.com" && host != "release-assets.githubusercontent.com" &&
            host != "objects.githubusercontent.com")
        {
            transferError = "Unsupported GitHub redirect";
            return 0;
        }
        Connection connection;
        if (!connection.Open(host))
            return 0;
        string request = "GET " + url.substr(slash) + " HTTP/1.1\r\nHost: " + host +
                         "\r\nUser-Agent: Bunbunmaru-3DS\r\nConnection: close\r\n";
        if (offset)
            request += "Range: bytes=" + std::to_string(offset) + "-\r\n";
        request += "\r\n";
        for (size_t sent = 0; sent < request.size();)
        {
            const int n = mbedtls_ssl_write(&connection.ssl,
                reinterpret_cast<const u8 *>(request.data() + sent), request.size() - sent);
            if (n <= 0)
                return 0;
            sent += n;
        }
        string headers;
        while (!headers.ends_with("\r\n\r\n"))
        {
            u8 ch;
            if (headers.size() >= 16384 || mbedtls_ssl_read(&connection.ssl, &ch, 1) != 1)
                return 0;
            headers += char(ch);
        }
        int status = 0;
        if (sscanf(headers.c_str(), "HTTP/1.%*d %d", &status) != 1)
            return 0;
        if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308)
        {
            url = Header(headers, "Location:");
            continue;
        }
        if (status != 200 && status != 206)
        {
            NetworkError("HTTP", status);
            return status;
        }
        if (status == 200)
            offset = 0;
        else if (!offset || !Header(headers, "Content-Range:").starts_with("bytes " + std::to_string(offset) + "-"))
            return 0;
        const string length = Header(headers, "Content-Length:");
        if (length.empty() || length.size() > 9 || !Header(headers, "Transfer-Encoding:").empty())
            return 0;
        unsigned remaining = strtoul(length.c_str(), nullptr, 10);
        if (!remaining || (manifest ? remaining > 65536 : remaining != size - offset))
            return 0;
        // Keep the buffer alive through fclose, including an interrupted transfer.
        std::unique_ptr<char[]> sdBuffer;
        std::unique_ptr<FILE, decltype(&fclose)> out(nullptr, fclose);
        if (!manifest)
        {
            out.reset(fopen(path.c_str(), offset ? "ab" : "wb"));
            if (!out)
            {
                transferError = "Cannot open SD download";
                return 0;
            }
            constexpr unsigned writeSize = 256 * 1024;
            sdBuffer.reset(new (std::nothrow) char[writeSize]);
            if (sdBuffer)
                setvbuf(out.get(), sdBuffer.get(), _IOFBF, writeSize);
            downloaded += offset;
        }
        u8 block[8192];
        while (remaining && !cancelled)
        {
            int n = mbedtls_ssl_read(&connection.ssl, block, std::min<unsigned>(remaining, sizeof(block)));
            if (n <= 0)
                return 0;
            if (manifest)
                manifest->append(reinterpret_cast<char *>(block), n);
            else
            {
                if (fwrite(block, 1, n, out.get()) != unsigned(n))
                {
                    transferError = "SD card write failed";
                    return 0;
                }
                downloaded += n;
            }
            remaining -= n;
        }
        if (remaining)
            return 0;
        if (out && fclose(out.release()) != 0)
        {
            transferError = "SD card flush failed";
            return 0;
        }
        return 200;
    }
    return 0;
}
}

bool Connect()
{
    transferError = nullptr;
    mbedtls_x509_crt_init(&roots);
    mbedtls_ctr_drbg_init(&randomState);
    mbedtls_ssl_config_init(&config);
    buffer = static_cast<u32 *>(memalign(4096, 0x100000));
    sockets = buffer && R_SUCCEEDED(socInit(buffer, 0x100000));
    randomService = sockets && R_SUCCEEDED(psInit());
    if (!randomService)
    {
        transferError = "Network service unavailable";
        return false;
    }
    if (mbedtls_ctr_drbg_seed(&randomState, Entropy, nullptr, nullptr, 0) ||
        mbedtls_x509_crt_parse(&roots, reinterpret_cast<const u8 *>(anchors), sizeof(anchors)) ||
        mbedtls_ssl_config_defaults(&config, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM,
                                    MBEDTLS_SSL_PRESET_DEFAULT))
    {
        transferError = "TLS initialization failed";
        return false;
    }
    mbedtls_ssl_conf_authmode(&config, MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_ca_chain(&config, &roots, nullptr);
    mbedtls_ssl_conf_rng(&config, mbedtls_ctr_drbg_random, &randomState);
    return true;
}

void Disconnect()
{
    mbedtls_ssl_config_free(&config);
    mbedtls_ctr_drbg_free(&randomState);
    mbedtls_x509_crt_free(&roots);
    if (randomService)
        psExit();
    if (sockets)
        socExit();
    free(buffer);
    buffer = nullptr;
    sockets = randomService = false;
}

int Fetch(const string &url, string &body)
{
    return Request(url, &body, {}, 0, 0);
}

bool Download(const string &url, const File &file, const string &path)
{
    struct stat info{};
    unsigned offset = 0;
    if (stat(path.c_str(), &info) == 0 && info.st_size > 0 && info.st_size < file.size)
        offset = info.st_size;
    return Request(url, nullptr, path, file.size, offset) == 200;
}
}
