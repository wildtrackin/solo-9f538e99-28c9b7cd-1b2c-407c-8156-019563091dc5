// Tiny static health-check client: connects to 127.0.0.1:$PORT, sends
// GET /health, exits 0 if the response body contains "ok". Built in the
// build stage so the slim runtime needs no shell, curl or bash.
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

int main() {
    int port = 8080;
    if (const char* p = std::getenv("PORT")) port = std::atoi(p);
    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return 1;
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<unsigned short>(port));
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        ::close(fd);
        return 1;
    }
    const char req[] = "GET /health HTTP/1.0\r\nHost: localhost\r\n\r\n";
    if (::send(fd, req, sizeof(req) - 1, 0) < 0) { ::close(fd); return 1; }
    // HTTP/1.0 with Connection: close: read until the peer shuts down.
    char buf[1024];
    std::string response;
    while (true) {
        ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n <= 0) break;
        response.append(buf, static_cast<std::size_t>(n));
        if (response.size() > 4096) break;
    }
    ::close(fd);
    return response.find("ok") != std::string::npos ? 0 : 1;
}
