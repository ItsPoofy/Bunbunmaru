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

bool Ready(int fd, int events)
{
    pollfd p{fd, events, 0};
    for (int i = 0; i < 150 && !cancelled; ++i)
    {
        const int status = poll(&p, 1, 100);
        if (status)
            return status > 0 && (p.revents & events);
    }
    transferError = "Network request timed out";
    return false;
}

int Send(void *ctx, const unsigned char *data, size_t size)
{
    int fd = *static_cast<int *>(ctx);
    if (!Ready(fd, POLLOUT))
        return -1;
    return send(fd, data, size, 0);
}

int Receive(void *ctx, unsigned char *data, size_t size)
{
    int fd = *static_cast<int *>(ctx);
    if (!Ready(fd, POLLIN))
        return -1;
    return recv(fd, data, size, 0);
}

struct Connection
{
    int fd = -1;
    mbedtls_ssl_context ssl{};
    ~Connection()
    {
        mbedtls_ssl_free(&ssl);
        if (fd >= 0)
            closesocket(fd);
    }

    bool Open(const string &host)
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
        memcpy(&address.sin_addr, server->h_addr, 4);
        fd = socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0 || fcntl(fd, F_SETFL, O_NONBLOCK) < 0)
            return false;
        if (connect(fd, reinterpret_cast<sockaddr *>(&address), sizeof(address)) < 0)
        {
            // SOC can report a pending nonblocking connection as EAGAIN.
            if (errno != EINPROGRESS && errno != EWOULDBLOCK && errno != EAGAIN)
            {
                transferError = "Cannot open GitHub connection";
                return false;
            }
            if (!Ready(fd, POLLOUT))
                return false;
        }
        int error = 0;
        socklen_t length = sizeof(error);
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &length) < 0 || error)
        {
            transferError = "GitHub connection failed";
            return false;
        }
        mbedtls_ssl_init(&ssl);
        if (mbedtls_ssl_setup(&ssl, &config) || mbedtls_ssl_set_hostname(&ssl, host.c_str()))
            return false;
        mbedtls_ssl_set_bio(&ssl, &fd, Send, Receive, nullptr);
        if (mbedtls_ssl_handshake(&ssl) || mbedtls_ssl_get_verify_result(&ssl))
        {
            if (!transferError)
                transferError = "GitHub TLS handshake failed";
            return false;
        }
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
        if (host != "github.com" && !host.ends_with(".githubusercontent.com"))
            return 0;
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
            transferError = status == 404 ? "Update file not found" : "GitHub request failed";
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
        std::unique_ptr<FILE, decltype(&fclose)> out(nullptr, fclose);
        if (!manifest)
        {
            out.reset(fopen(path.c_str(), offset ? "ab" : "wb"));
            if (!out)
            {
                transferError = "Cannot open SD download";
                return 0;
            }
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
