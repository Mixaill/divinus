#include <assert.h>
#include "http_post.h"

struct AppConfig app_config = {.http_post_host = "127.0.0.1",
    .http_post_url = "/image.jpg", .http_post_login = "test", .http_post_password = "test"};
int http_post_send(hal_jpegdata *jpeg);

static char bytes[2048];
static size_t used;
static int offline;
static const char *status;

int __wrap_connect(int fd, const struct sockaddr *addr, socklen_t len)
{
    assert(fd >= 0 && addr && len);
    return offline ? -1 : 0;
}

ssize_t __wrap_send(int fd, const void *buf, size_t size, int flags)
{
    size_t n = size > 7 ? 7 : size;
    assert(used + n < sizeof(bytes));
    memcpy(bytes + used, buf, n);
    used += n;
    return n;
}

ssize_t __wrap_recv(int fd, void *buf, size_t size, int flags)
{
    size_t n = strlen(status) < size ? strlen(status) : size;
    memcpy(buf, status, n);
    return n;
}

int main(void)
{
    unsigned char data[] = {255,216,0,1,2,3,4,5,6,7,8,255,217};
    hal_jpegdata jpeg = {.data=data, .jpegSize=sizeof(data)};
    offline = 1;
    assert(http_post_send(&jpeg) && !used);
    offline = 0;
    status = "HTTP/1.1 201 Created\r\n";
    assert(!http_post_send(&jpeg));
    assert(strstr(bytes, "PUT /image.jpg HTTP/1.1\r\n"));
    assert(strstr(bytes, "Content-Length: 13\r\n"));
    assert(strstr(bytes, "Authorization: Basic dGVzdDp0ZXN0\r\n"));
    char *payload = strstr(bytes, "\r\n\r\n");
    assert(payload && payload+4+sizeof(data) == bytes+used);
    assert(!memcmp(payload+4, data, sizeof(data)));
    status = "HTTP/1.0 500 Internal Server Error\r\n";
    assert(http_post_send(&jpeg));
    status = "";
    assert(http_post_send(&jpeg));
}
