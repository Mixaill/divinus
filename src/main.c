#include "app_config.h"
#include "hal/macros.h"
#include "http_post.h"
#include "media.h"
#include "network.h"
#include "night.h"
#include "rtsp/rtsp_server.h"
#include "server.h"
#include "watchdog.h"
#include "webrtc.h"

#include <getopt.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

rtsp_handle rtspHandle;
volatile char graceful = 0, keepRunning = 1;

#ifdef DIVINUS_HISI_V5
#include "hal/hisi/v5_night.h"
#include "hal/hisi/v5_profile.h"
#include <dirent.h>
#include <fcntl.h>

/* Close any lingering client and SDK descriptors at exec, after workers
 * have drained. A restarted instance must be able to bind its own ports. */
static void restart(char **argv)
{
    DIR *dir = opendir("/proc/self/fd");
    if (dir) {
        struct dirent *entry;
        while ((entry = readdir(dir))) {
            int fd = atoi(entry->d_name);
            if (fd > STDERR_FILENO) fcntl(fd, F_SETFD, FD_CLOEXEC);
        }
        closedir(dir);
    }
    execv("/proc/self/exe", argv);
    perror("Restarting Divinus");
}

static volatile sig_atomic_t stopping, reload_requested;

/* All started SDK workers must be stopped before reaching this point.
 * Re-exec the same process, never launch a second owner of the MPP. */
static void recover(char **argv, const char *why)
{
    if (stopping || getenv("DIVINUS_RECOVERED") || !v5_profile_restore()) return;
    HAL_WARNING("v5", "Restored previous Media profile after %s failure\n", why);
    if (!stopping && !setenv("DIVINUS_RECOVERED", why, 1)) restart(argv);
}

static volatile sig_atomic_t raw_requested;
static void request_raw(int signo) {
    (void)signo;
    raw_requested = 1;
}
#endif

void handle_error(int signo) {
    char msg[64];
    sprintf(msg, "Error occured (%d)! Quitting...\n", signo);
    write(STDERR_FILENO, msg, strlen(msg));
    keepRunning = 0;
    /* _exit(), not exit(): from a signal handler only async-signal-safe
       calls are allowed, and skipping the atexit handlers leaves the
       watchdog armed so a crash still ends in a reset */
    _exit(EXIT_FAILURE);
}

void handle_exit(int signo) {
#ifdef DIVINUS_HISI_V5
    if (signo == SIGHUP) {
        reload_requested = 1;
        return;
    }
    stopping = 1;
#endif
    write(STDERR_FILENO, "Graceful shutdown...\n", 21);
    keepRunning = 0;
    graceful = (signo == SIGHUP);
}

int main(int argc, char *argv[]) {
    {
        struct sigaction sa;
        memset(&sa, 0, sizeof(sa));
        sa.sa_handler = handle_error;
        sigaction(SIGABRT, &sa, NULL);
        sigaction(SIGBUS, &sa, NULL);
        sigaction(SIGFPE, &sa, NULL);
        sigaction(SIGILL, &sa, NULL);
        sigaction(SIGSEGV, &sa, NULL);

        sa.sa_handler = handle_exit;
        sigaction(SIGHUP, &sa, NULL);
        sigaction(SIGINT, &sa, NULL);
        sigaction(SIGQUIT, &sa, NULL);
        sigaction(SIGTERM, &sa, NULL);

#ifdef DIVINUS_HISI_V5
        if (argc != 1 && (argc != 3 || strcmp(argv[1], "--raw-dir")))
            HAL_ERROR("v5", "Usage: divinus [--raw-dir EXISTING_DIRECTORY]\n");
        if (argc == 3 && v5_raw_open(argv[2])) return EXIT_FAILURE;
        sa.sa_handler = argc == 3 ? request_raw : SIG_IGN;
        sa.sa_flags = SA_RESTART;
        if (sigaction(SIGUSR1, &sa, NULL)) return EXIT_FAILURE;
#endif
        sa.sa_handler = SIG_IGN;
        sigaction(SIGPIPE, &sa, NULL);
    }

    hal_identify();

    if (!*family)
        HAL_ERROR("hal", "Unsupported chip family! Quitting...\n");

    fprintf(stderr, "%s Divinus (rev %s) for %s %s\n",
        HAL_COLOR("\033[0m\033[7m"), GIT_REV, family, HAL_COLOR("\033[0m"));
    fprintf(stderr, "Chip ID: %s\n", chip);

    if (app_config_parse() != CONFIG_OK) {
#ifdef DIVINUS_HISI_V5
        recover(argv, "config");
#endif
        HAL_ERROR("hal", "Can't load app config 'divinus.yaml'\n");
    }

    if (app_config.watchdog)
        watchdog_start(app_config.watchdog);

#ifdef DIVINUS_HISI_V5
    /* The NAND service requires authenticated listeners. Diagnostic
       launches retain their own policy, including RTSP-only operation. */
    if (getenv("DIVINUS_REQUIRE_AUTH") &&
        (!app_config.web_port || !app_config.web_enable_auth || app_config.web_auth_skiplocal ||
         !*app_config.web_auth_user || !*app_config.web_auth_pass ||
         (app_config.rtsp_enable && (!app_config.rtsp_enable_auth || !app_config.rtsp_port)) ||
         (app_config.onvif_enable && (!app_config.onvif_enable_auth ||
          !*app_config.onvif_auth_user || !*app_config.onvif_auth_pass))))
        HAL_ERROR("v5", "Required service authentication is missing\n");
#endif
    int network_error = network_start();
    if (network_error && plat == HAL_PLATFORM_V5)
        HAL_ERROR("network", "Network services failed to start\n");

    if (app_config.web_port && server_start())
        HAL_ERROR("server", "Cannot start HTTP server\n");

    if (app_config.rtsp_enable) {
        const char *user = NULL, *pass = NULL;
        if (app_config.rtsp_enable_auth) {
            user = app_config.rtsp_auth_user;
            pass = app_config.rtsp_auth_pass;
            if (EMPTY(user) || EMPTY(pass))
                HAL_ERROR("rtsp", "One or both credential fields have been left empty!\n");
        }
        rtspHandle = rtsp_create_configured(RTSP_MAXIMUM_CONNECTIONS,
            app_config.rtsp_port, 1, user, pass, app_config.mp4_fps,
            plat != HAL_PLATFORM_V5 ? RTSP_ANY_NAL :
            app_config.mp4_codecH265 ? RTSP_HEVC_VPS : RTSP_AVC_SPS);
        if (!rtspHandle)
            HAL_ERROR("rtsp", "Cannot start listener!\n");
        rtsp_latch_audio_codec();
        HAL_INFO("rtsp", "Started listening for clients...\n");
        if (user) HAL_INFO("rtsp", "Authentication enabled!\n");
    }

    if (app_config.stream_enable && media_start())
        HAL_ERROR("media", "Cannot start configured stream output!\n");

    int sdk_error = sdk_start();
    if (sdk_error) {
#ifdef DIVINUS_HISI_V5
        keepRunning = 0;
        goto stop_services;
#else
        HAL_ERROR("hal", "Failed to start SDK!\n");
#endif
    }

    if (app_config.night_mode_enable)
#ifdef DIVINUS_HISI_V5
        v5_night_start();
#else
        night_enable();
#endif

    if (app_config.http_post_enable)
        http_post_start();

    if (app_config.osd_enable)
        region_start();

    if (app_config.record_enable && app_config.record_continuous) {
        if (!record_start() && plat == HAL_PLATFORM_V5) {
            HAL_DANGER("record", "Cannot start continuous recording\n");
            keepRunning = 0;
        }
    }

#ifdef DIVINUS_HISI_V5
    bool confirmed = keepRunning && v5_profile_confirm();
    if (!confirmed) {
        HAL_DANGER("v5", "Cannot confirm Media startup\n");
        keepRunning = 0;
        goto stop_outputs;
    }
    fprintf(stderr, "[v5] READY pid=%ld codec=%s http=%s rtsp=%s\n",
        (long)getpid(), app_config.mp4_codecH265 ? "H265" : "H264",
        !app_config.web_port ? "off" : app_config.web_enable_auth ? "auth" : "open",
        !app_config.rtsp_enable ? "off" : app_config.rtsp_enable_auth ? "auth" : "open");
#endif
    while (keepRunning) {
        if (app_config.rtsp_enable) rtsp_tick(rtspHandle);
#ifdef DIVINUS_HISI_V5
        if (reload_requested) {
            reload_requested = 0;
            if (record_reserve_restart()) {
                graceful = 1;
                keepRunning = 0;
                break;
            }
            fprintf(stderr, "[v5] RESTART_BLOCKED pid=%ld\n", (long)getpid());
        }
        if (app_config.night_mode_enable) v5_night_tick();
        if (raw_requested) {
            raw_requested = 0;
            v5_raw_capture();
        }
#endif
        watchdog_reset();
        sleep(1);
    }

#ifdef DIVINUS_HISI_V5
stop_outputs:
#endif
    if (app_config.record_enable) record_stop();

    if (app_config.http_post_enable)
        http_post_stop();

    if (app_config.osd_enable)
        region_stop();

    if (app_config.night_mode_enable)
#ifdef DIVINUS_HISI_V5
        v5_night_stop();
#else
        night_disable();
#endif

    sdk_stop();
#ifdef DIVINUS_HISI_V5
stop_services:
    /* sdk_start already unwound a partial pipeline on error. */
#endif

    if (app_config.stream_enable)
        media_stop();

    if (app_config.rtsp_enable) {
        rtsp_finish(rtspHandle);
        HAL_INFO("rtsp", "Server has closed!\n");
    }

    if (app_config.web_port) server_stop();
#ifdef DIVINUS_WEBRTC
    webrtc_stop();
#endif

    network_stop();

    if (app_config.watchdog)
        watchdog_stop();

#ifdef DIVINUS_HISI_V5
    if (sdk_error) {
        recover(argv, v5_start_failure());
        HAL_ERROR("hal", "Failed to start SDK!\n");
    }
    if (!confirmed) return EXIT_FAILURE;
#endif

    /* V5 saves are committed atomically. A generic .bak may be stale. */
    if (!graceful && plat != HAL_PLATFORM_V5)
        app_config_restore();

    if (graceful) {
        fprintf(stderr, "Restarting...\n");
#ifdef DIVINUS_HISI_V5
        restart(argv);
        return EXIT_FAILURE;
#else
        execvp(argv[0], argv);
#endif
    }

    fprintf(stderr, "Main thread is shutting down...\n");
    return EXIT_SUCCESS;
}
