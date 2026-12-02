// esp_http_client for the simulator: live requests through WinHTTP (TLS certificates from
// Windows), or with --fixtures the matching file from test/fixtures for each endpoint.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include <winhttp.h>
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "sim.h"

static const char *TAG = "http";

struct esp_http_client {
    esp_http_client_config_t cfg;
    char *url;
    char *post;
    int   post_len;
    char  content_type[64];
    int   status;
};

esp_err_t esp_crt_bundle_attach(void *conf)
{
    (void)conf;
    return ESP_OK;
}

esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *config)
{
    esp_http_client_handle_t c = calloc(1, sizeof(*c));
    if (c == NULL) {
        return NULL;
    }
    c->cfg = *config;
    c->url = _strdup(config->url);
    return c;
}

esp_err_t esp_http_client_set_header(esp_http_client_handle_t c, const char *key, const char *value)
{
    if (_stricmp(key, "Content-Type") == 0) {
        strlcpy(c->content_type, value, sizeof(c->content_type));
    }
    return ESP_OK;
}

esp_err_t esp_http_client_set_post_field(esp_http_client_handle_t c, const char *data, int len)
{
    free(c->post);
    c->post = malloc((size_t)len + 1);
    if (c->post == NULL) {
        return ESP_ERR_NO_MEM;
    }
    memcpy(c->post, data, (size_t)len);
    c->post[len] = '\0';
    c->post_len = len;
    return ESP_OK;
}

int esp_http_client_get_status_code(esp_http_client_handle_t c)
{
    return c->status;
}

esp_err_t esp_http_client_cleanup(esp_http_client_handle_t c)
{
    if (c) {
        free(c->url);
        free(c->post);
        free(c);
    }
    return ESP_OK;
}

// Hands a block of the body to the event handler (as esp_http_client does per received chunk).
static esp_err_t deliver(esp_http_client_handle_t c, const char *data, int len)
{
    if (c->cfg.event_handler == NULL) {
        return ESP_OK;
    }
    esp_http_client_event_t e = {
        .event_id = HTTP_EVENT_ON_DATA,
        .client = c,
        .data = (void *)data,
        .data_len = len,
        .user_data = c->cfg.user_data,
    };
    return c->cfg.event_handler(&e);
}

// ---------------------------------------------------------------------------
// Fixtures
// ---------------------------------------------------------------------------

static const char *fixture_for(const esp_http_client_handle_t c)
{
    const char *url = c->url;
    const char *body = c->post ? c->post : "";
    const bool south = strstr(url, "dirInput=8101433") || strstr(body, "L=8101433@");  // via Rennweg
    if (strstr(url, "ogd_realtime/monitor")) {
        return "wl_traffic_info.json";  // a full monitor response with an active disruption (U1)
    }
    if (strstr(url, "XML_DM_REQUEST")) {
        return "wl_efa_praterstern.json";
    }
    if (strstr(url, "mgate.exe")) {
        return south ? "oebb_mgate_south.json" : "oebb_mgate_north.json";
    }
    if (strstr(url, "stboard.exe")) {
        return south ? "oebb_praterstern_south.txt" : "oebb_praterstern_north.txt";
    }
    return NULL;
}

static esp_err_t perform_fixture(esp_http_client_handle_t c)
{
    const char *name = fixture_for(c);
    if (name == NULL) {
        c->status = 404;
        return ESP_OK;
    }
    char path[MAX_PATH];
    snprintf(path, sizeof(path), "%s/%s", g_sim.fixtures, name);
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        ESP_LOGE(TAG, "fixture missing: %s", path);
        c->status = 404;
        return ESP_OK;
    }
    if (g_sim.verbose) {
        ESP_LOGI(TAG, "fixture %s for %.80s", name, c->url);
    }
    c->status = 200;
    esp_err_t err = ESP_OK;
    char buf[4096];
    size_t n;
    while (err == ESP_OK && (n = fread(buf, 1, sizeof(buf), f)) > 0) {
        err = deliver(c, buf, (int)n);
    }
    fclose(f);
    return err;
}

// ---------------------------------------------------------------------------
// WinHTTP
// ---------------------------------------------------------------------------

static wchar_t *widen(const char *s)
{
    const int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    wchar_t *w = malloc((size_t)n * sizeof(wchar_t));
    if (w) {
        MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n);
    }
    return w;
}

static HINTERNET session(const char *user_agent)
{
    static HINTERNET s;
    static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
    BOOL pending;
    InitOnceBeginInitialize(&once, 0, &pending, NULL);
    if (pending) {
        wchar_t *ua = widen(user_agent ? user_agent : "esp-intercom-sim");
        s = WinHttpOpen(ua, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        free(ua);
        InitOnceComplete(&once, 0, NULL);
    }
    return s;
}

static esp_err_t perform_live(esp_http_client_handle_t c)
{
    HINTERNET ses = session(c->cfg.user_agent);
    if (ses == NULL) {
        return ESP_FAIL;
    }
    esp_err_t err = ESP_FAIL;
    HINTERNET con = NULL, req = NULL;
    wchar_t *wurl = widen(c->url);
    // Without buffers WinHttpCrackUrl returns pointers into wurl; the path pointer runs to the
    // end of the string, so it includes the query.
    URL_COMPONENTS u = { .dwStructSize = sizeof(u) };
    u.dwHostNameLength = (DWORD)-1;
    u.dwUrlPathLength = (DWORD)-1;
    wchar_t host[256];
    if (wurl == NULL || !WinHttpCrackUrl(wurl, 0, 0, &u) || u.dwHostNameLength >= sizeof(host) / sizeof(host[0])) {
        ESP_LOGE(TAG, "bad URL %s", c->url);
        goto out;
    }
    memcpy(host, u.lpszHostName, u.dwHostNameLength * sizeof(wchar_t));
    host[u.dwHostNameLength] = 0;
    const wchar_t *path = u.dwUrlPathLength ? u.lpszUrlPath : L"/";
    const int timeout = c->cfg.timeout_ms > 0 ? c->cfg.timeout_ms : 10000;
    WinHttpSetTimeouts(ses, timeout, timeout, timeout, timeout);
    con = WinHttpConnect(ses, host, u.nPort, 0);
    if (con == NULL) {
        goto out;
    }
    const bool post = c->cfg.method == HTTP_METHOD_POST;
    req = WinHttpOpenRequest(con, post ? L"POST" : L"GET", path, NULL, WINHTTP_NO_REFERER,
                             WINHTTP_DEFAULT_ACCEPT_TYPES, u.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0);
    if (req == NULL) {
        goto out;
    }
    wchar_t headers[96] = L"";
    if (c->content_type[0]) {
        swprintf(headers, sizeof(headers) / sizeof(headers[0]), L"Content-Type: %hs\r\n", c->content_type);
    }
    if (!WinHttpSendRequest(req, headers[0] ? headers : WINHTTP_NO_ADDITIONAL_HEADERS, (DWORD)-1L,
                            post ? c->post : WINHTTP_NO_REQUEST_DATA, post ? (DWORD)c->post_len : 0,
                            post ? (DWORD)c->post_len : 0, 0) ||
        !WinHttpReceiveResponse(req, NULL)) {
        ESP_LOGW(TAG, "WinHTTP error %lu: %.80s", GetLastError(), c->url);
        goto out;
    }
    DWORD status = 0, size = sizeof(status);
    WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                        &status, &size, WINHTTP_NO_HEADER_INDEX);
    c->status = (int)status;
    err = ESP_OK;
    char buf[8192];
    DWORD got = 0;
    while (err == ESP_OK && WinHttpReadData(req, buf, sizeof(buf), &got) && got > 0) {
        err = deliver(c, buf, (int)got);
    }
    if (g_sim.verbose) {
        ESP_LOGI(TAG, "%s %d: %.100s", post ? "POST" : "GET", c->status, c->url);
    }
out:
    if (req) {
        WinHttpCloseHandle(req);
    }
    if (con) {
        WinHttpCloseHandle(con);
    }
    free(wurl);
    return err;
}

esp_err_t esp_http_client_perform(esp_http_client_handle_t c)
{
    c->status = 0;
    // "offline" switches of the control window: the request fails like a dead connection.
    if ((g_sim.wl_offline && strstr(c->url, "wienerlinien.at")) || (g_sim.oebb_offline && strstr(c->url, "oebb.at"))) {
        return ESP_ERR_TIMEOUT;
    }
    return g_sim.fixtures ? perform_fixture(c) : perform_live(c);
}
