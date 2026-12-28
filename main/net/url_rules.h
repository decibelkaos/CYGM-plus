/*
 * Which Nightscout addresses may use plain http. A typed http:// is the escape hatch for a server on
 * the user's own network; anywhere else the token would cross the internet in clear, so it is
 * refused. Pure (no IDF), shared by the core (nightscout_api.c, the sign-in path), the console and
 * the source form's validation, and host-tested.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    URL_SCHEME_OK = 0,     /* https://, no scheme (https is added), or http:// to a local host */
    URL_HTTP_NOT_LOCAL,    /* http:// to any other host, or one that does not parse cleanly */
} url_scheme_check_t;

/* True when the host part [host, host + len) is on the user's own network: a strict dotted-quad in
 * 10/8, 172.16/12, 192.168/16, 169.254/16 or 127/8; [::1], [fe80::/10] or [fc00::/7]; "localhost";
 * a name ending ".local" or ".lan"; or a name of one label. Numbers in any other form (a single
 * decimal or hex number, octal-looking zero-padded octets, fewer or more than four parts) are
 * refused, because the network stack would read them as some address the check cannot see. */
bool url_host_is_local(const char *host, size_t len);

/* The scheme rule for a Nightscout address as typed. An http:// authority with userinfo ("@") is
 * refused; a port is allowed. */
url_scheme_check_t url_check_nightscout(const char *url);

#ifdef __cplusplus
}
#endif
