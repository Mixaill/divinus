#include "http_post.h"
#include <errno.h>

pthread_t httpPostPid = 0;

static int send_all(int fd, const void *buf, size_t size)
{
    const char *p = buf;
    while (size) {
        ssize_t sent = send(fd, p, size, MSG_NOSIGNAL);
        if (sent < 0 && errno == EINTR) continue;
        if (sent <= 0) return -1;
        p += sent;
        size -= sent;
    }
    return 0;
}

/* Each candidate needs a new socket. A failed connect must never advance
 * past the address list or send a partial JPEG to a different host. */
static int open_server(const char *host)
{
    struct addrinfo hints = {.ai_family = AF_INET, .ai_socktype = SOCK_STREAM};
    struct addrinfo *addresses;
    if (getaddrinfo(host, "80", &hints, &addresses)) return -1;
    int fd = -1;
    struct timeval limit = {.tv_sec = 3};
    for (struct addrinfo *r = addresses; r; r = r->ai_next) {
        fd = socket(r->ai_family, r->ai_socktype, r->ai_protocol);
        if (fd < 0) continue;
        if (!setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof(limit)) &&
            !setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &limit, sizeof(limit)) &&
            !connect(fd, r->ai_addr, r->ai_addrlen)) break;
        close(fd);
        fd = -1;
    }
    freeaddrinfo(addresses);
    return fd;
}

int http_post_send(hal_jpegdata *jpeg)
{
    const char *host = app_config.http_post_host;
    time_t timer = time(NULL);
    struct tm tm;
    char url[256], header[1024], auth[384] = "";
    if (!jpeg || !jpeg->data || !jpeg->jpegSize || !localtime_r(&timer, &tm) ||
        !strftime(url, sizeof(url), app_config.http_post_url, &tm) ||
        url[0] != '/' || strpbrk(url, "\r\n ") || strpbrk(host, "\r\n ")) return EXIT_FAILURE;
    if (*app_config.http_post_login && *app_config.http_post_password) {
        char login[sizeof(app_config.http_post_login) + sizeof(app_config.http_post_password)];
        char encoded[4 * ((sizeof(login) + 2) / 3) + 1];
        int n = snprintf(login, sizeof(login), "%s:%s", app_config.http_post_login,
                         app_config.http_post_password);
        if (n < 0 || (size_t)n >= sizeof(login)) return EXIT_FAILURE;
        base64_encode(encoded, login, n);
        snprintf(auth, sizeof(auth), "Authorization: Basic %s\r\n", encoded);
    }
    int len = snprintf(header, sizeof(header),
        "PUT %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: Camera openipc.org\r\n"
        "Connection: close\r\nContent-Type: image/jpeg\r\nContent-Length: %u\r\n%s\r\n",
        url, host, jpeg->jpegSize, auth);
    if (len <= 0 || (size_t)len >= sizeof(header)) return EXIT_FAILURE;

    int fd = open_server(host);
    if (fd < 0) return EXIT_FAILURE;
    int rc = EXIT_FAILURE;
    if (!send_all(fd, header, len) && !send_all(fd, jpeg->data, jpeg->jpegSize)) {
        char status[13] = {0};
        unsigned code;
        if (recv(fd, status, 12, MSG_WAITALL) == 12 &&
            sscanf(status, "HTTP/%*u.%*u %u", &code) == 1 && code >= 200 && code < 300)
            rc = EXIT_SUCCESS;
    }
    close(fd);
    return rc;
}

static void *http_post_thread(void *arg)
{
    (void)arg;
    struct timespec now;
    time_t next = 0;
    while (keepRunning) {
        clock_gettime(CLOCK_MONOTONIC, &now);
        if (now.tv_sec < next) {
            sleep(1);
            continue;
        }
        next = now.tv_sec + app_config.http_post_interval;
        hal_jpegdata jpeg = {0};
        if (jpeg_get(app_config.http_post_width, app_config.http_post_height,
                     app_config.http_post_qfactor, 0, &jpeg)) {
            HAL_WARNING("http_post", "Grabbing the JPEG image has failed!\n");
        } else if (http_post_send(&jpeg)) {
            HAL_WARNING("http_post", "Sending the picture has failed!\n");
        }
        free(jpeg.data);
    }
    return NULL;
}

void http_post_start(void)
{
    pthread_attr_t attr;
    pthread_attr_init(&attr);
#ifdef DIVINUS_HISI_V5
    size_t stack = 512 * 1024;
#else
    size_t stack = 16 * 1024;
#endif
    if (pthread_attr_setstacksize(&attr, stack) ||
        pthread_create(&httpPostPid, &attr, http_post_thread, NULL)) {
        httpPostPid = 0;
        HAL_DANGER("http_post", "Starting the sender thread failed!\n");
    }
    pthread_attr_destroy(&attr);
}

void http_post_stop(void)
{
    if (httpPostPid) pthread_join(httpPostPid, NULL);
    httpPostPid = 0;
}
