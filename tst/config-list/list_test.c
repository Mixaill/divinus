#include "app_config.h"
#include <assert.h>

int main(void)
{
    struct IniConfig ini = {.str =
        "system:\r\n  web_whitelist:\r\n    - 192.0.2.1/32\r\n"
        "    # comment\n    - 192.0.2.2\n    - 192.0.2.3\n    - 192.0.2.4\n"
        "  next: true\nstream:\n  dest:\n    - udp://127.0.0.1:5600\n"
        "  empty:\n  enable: true\n"};
    struct AppConfig cfg = {0};
    unsigned count;
    assert(find_sections(&ini) == CONFIG_OK);
    assert(!parse_list(&ini, "system", "web_whitelist", 4, &count, cfg.web_whitelist));
    assert(count == 4 && !cfg.web_whitelist[count][0]);
    assert(!strcmp(cfg.web_whitelist[0], "192.0.2.1/32"));
    assert(!strcmp(cfg.web_whitelist[3], "192.0.2.4"));
    assert(parse_list(&ini, "system", "web_whitelist", 3, &count, cfg.web_whitelist)
           == CONFIG_PARAM_INVALID_FORMAT);
    assert(!parse_list(&ini, "stream", "dest", 4, &count, cfg.stream_dests));
    assert(count == 1 && !strcmp(cfg.stream_dests[0], "udp://127.0.0.1:5600"));
    assert(!parse_list(&ini, "stream", "empty", 4, &count, cfg.stream_dests) && !count);
    assert(parse_list(&ini, "system", "dest", 4, &count, cfg.stream_dests)
           == CONFIG_PARAM_NOT_FOUND);
}
