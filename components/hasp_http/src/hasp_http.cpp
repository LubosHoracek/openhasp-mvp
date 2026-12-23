#include "hasp_http.hpp"
#include "esp_log.h"
#include "esp_idf_version.h"
#include "esp_random.h"
#include "nvs.h"

#include "esp_heap_caps.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "hasp_fs.hpp"
#include "psa/crypto.h"

#include <ArduinoJson.h>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <memory>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

static const char *TAG = "HASP_HTTP";

#define REQUIRE_AUTH(req)                      \
    do {                                       \
        auto *self = from_req(req);            \
        if (self->require_auth(req) != ESP_OK) \
            return end_rejected(req);          \
    } while (0)

// Return value for a handler that answered without reading the whole body. ESP_OK lets
// httpd drain a short body; closing right away could reset the connection before the
// client has read the answer. Long bodies are not worth waiting for.
static esp_err_t end_rejected(httpd_req_t *req)
{
    return req->content_len <= 8192 ? ESP_OK : ESP_FAIL;
}

// ---------------------------------------------------------------------------
// Session management
// ---------------------------------------------------------------------------
static constexpr size_t MAX_URI_HANDLERS = 16;
static constexpr size_t MAX_SESSIONS = 3;
static constexpr uint32_t SESSION_TIMEOUT_MS = 30 * 60 * 1000;

Session sessions_[MAX_SESSIONS]{};

// -----------------------------------------------------------------------------
// Helpers
// -----------------------------------------------------------------------------

static int hex_value(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';

    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;

    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;

    return -1;
}

static bool constant_time_equal(const uint8_t *a, const uint8_t *b, size_t len)
{
    uint8_t diff = 0;

    for (size_t i = 0; i < len; ++i) {
        diff |= a[i] ^ b[i];
    }

    return diff == 0;
}

static httpd_uri_t make_uri(
    const char *uri, httpd_method_t method, esp_err_t (*handler)(httpd_req_t *), void *user_ctx, bool websocket = false)
{
    httpd_uri_t result = {
        .uri = uri,
        .method = method,
        .handler = handler,
        .user_ctx = user_ctx,
#if CONFIG_HTTPD_WS_SUPPORT
        .is_websocket = false,
        .handle_ws_control_frames = false,
        .supported_subprotocol = nullptr,
#if CONFIG_HTTPD_WS_PRE_HANDSHAKE_CB_SUPPORT
        .ws_pre_handshake_cb = nullptr,
#endif
#if CONFIG_HTTPD_WS_POST_HANDSHAKE_CB_SUPPORT
        .ws_post_handshake_cb = nullptr,
#endif
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(6, 2, 0)
        .ws_control_handler = nullptr,
#endif
#endif
    };

    return result;
}

// -----------------------------------------------------------------------------
// Create session
// -----------------------------------------------------------------------------

esp_err_t HaspHttp::create_session(httpd_req_t *req)
{
    const uint32_t now = esp_log_timestamp();

    Session *slot = nullptr;

    // Find an unused or expired session slot.
    for (auto &session : sessions_) {
        if (!session.active || (now - session.last_activity) > SESSION_TIMEOUT_MS) {
            // Clear any expired session before reusing it.
            session.active = false;
            slot = &session;
            break;
        }
    }

    if (!slot) {
        // All slots are in use: replace the one that has been idle the longest.
        slot = &sessions_[0];
        for (auto &session : sessions_) {
            if (now - session.last_activity > now - slot->last_activity)
                slot = &session;
        }
    }

    // Generate a fresh cryptographically-random session token.
    esp_fill_random(slot->token, sizeof(slot->token));

    slot->active = true;
    slot->last_activity = now;

    // Convert binary token to hexadecimal for the cookie.
    char token_hex[SESSION_TOKEN_LEN * 2 + 1];

    static constexpr char hex[] = "0123456789abcdef";

    for (size_t i = 0; i < SESSION_TOKEN_LEN; ++i) {
        token_hex[i * 2] = hex[(slot->token[i] >> 4) & 0x0f];
        token_hex[i * 2 + 1] = hex[slot->token[i] & 0x0f];
    }

    token_hex[SESSION_TOKEN_LEN * 2] = '\0';

    // 64 hex chars + cookie attributes. No "Secure": the server only speaks plain HTTP
    // and browsers would drop the cookie.
    char cookie[128];

    snprintf(cookie, sizeof(cookie), "hasp_session=%s; HttpOnly; SameSite=Strict; Path=/", token_hex);

    httpd_resp_set_hdr(req, "Set-Cookie", cookie);
    httpd_resp_sendstr(req, "OK");

    return ESP_OK;
}

void HaspHttp::clear_session(Session &session)
{
    memset(session.token, 0, sizeof(session.token));
    session.active = false;
    session.last_activity = 0;
    // session.created_at = 0;
}

// -----------------------------------------------------------------------------
// Authenticate request
// -----------------------------------------------------------------------------

esp_err_t HaspHttp::authenticate_request(httpd_req_t *req, Session **found)
{
    char cookie[512];

    size_t len = httpd_req_get_hdr_value_len(req, "Cookie");

    if (len == 0 || len >= sizeof(cookie)) {
        return ESP_ERR_HTTPD_INVALID_REQ;
    }

    if (httpd_req_get_hdr_value_str(req, "Cookie", cookie, sizeof(cookie)) != ESP_OK) {
        return ESP_ERR_HTTPD_INVALID_REQ;
    }

    // Find the session cookie.
    const char *prefix = "hasp_session=";
    const size_t prefix_len = strlen(prefix);

    const char *p = strstr(cookie, prefix);

    if (!p) {
        return ESP_ERR_HTTPD_INVALID_REQ;
    }

    p += prefix_len;

    // The token must contain exactly SESSION_TOKEN_LEN * 2
    // hexadecimal characters.
    constexpr size_t TOKEN_HEX_LEN = SESSION_TOKEN_LEN * 2;

    if (strlen(p) < TOKEN_HEX_LEN) {
        return ESP_ERR_HTTPD_INVALID_REQ;
    }

    // Decode the hexadecimal cookie value.
    uint8_t token[SESSION_TOKEN_LEN];

    for (size_t i = 0; i < SESSION_TOKEN_LEN; ++i) {
        const int hi = hex_value(p[i * 2]);
        const int lo = hex_value(p[i * 2 + 1]);

        if (hi < 0 || lo < 0) {
            return ESP_ERR_HTTPD_INVALID_REQ;
        }

        token[i] = static_cast<uint8_t>((hi << 4) | lo);
    }

    const uint32_t now = esp_log_timestamp();

    // Search all active sessions.
    //
    // Do not return immediately on a match. This ensures that every
    // active session token gets compared before returning.
    for (auto &session : sessions_) {
        if (!session.active) {
            continue;
        }

        // Expire idle sessions.
        if ((now - session.last_activity) > SESSION_TIMEOUT_MS) {
            session.active = false;
            continue;
        }

        if (constant_time_equal(token, session.token, SESSION_TOKEN_LEN)) {
            session.last_activity = now;
            if (found)
                *found = &session;
            return ESP_OK;
        }
    }

    return ESP_ERR_HTTPD_INVALID_REQ;
}

// -----------------------------------------------------------------------------
// Require authentication
// -----------------------------------------------------------------------------

esp_err_t HaspHttp::require_auth(httpd_req_t *req)
{
    if (authenticate_request(req) == ESP_OK) {
        return ESP_OK;
    }

    httpd_resp_set_status(req, "401 Unauthorized");
    httpd_resp_set_type(req, "text/plain");

    httpd_resp_send(req, "Authentication required", HTTPD_RESP_USE_STRLEN);

    return ESP_FAIL;
}

HaspHttp::~HaspHttp()
{
    stop();
}

// ---------------------------------------------------------------------------
// Password
// ---------------------------------------------------------------------------
static constexpr size_t MIN_PASSWORD_LEN = 8;
static constexpr size_t MAX_PASSWORD_LEN = 64;
static constexpr size_t SALT_LEN = 16;
static constexpr size_t HASH_LEN = 32;
static constexpr uint32_t PBKDF2_ITERATIONS = 4000;

static constexpr int MAX_LOGIN_FAILURES = 5;
static constexpr uint32_t LOGIN_LOCK_MS = 30 * 1000;

// Handlers all run in the single httpd task, so these need no locking.
static int login_failures = 0;
static uint32_t login_locked_at = 0;

static bool sha256(const uint8_t *data, size_t len, uint8_t out[HASH_LEN])
{
    size_t out_len = 0;
    return psa_hash_compute(PSA_ALG_SHA_256, data, len, out, HASH_LEN, &out_len) == PSA_SUCCESS;
}

// PBKDF2-HMAC-SHA256 with one output block. Passwords are at most one SHA-256 block long.
static bool hash_password(const char *password, const uint8_t salt[SALT_LEN], uint8_t out[HASH_LEN])
{
    constexpr size_t BLOCK = 64;
    const size_t len = strlen(password);
    if (len > BLOCK || psa_crypto_init() != PSA_SUCCESS)
        return false;

    uint8_t inner[BLOCK + HASH_LEN];
    uint8_t outer[BLOCK + HASH_LEN];
    memset(inner, 0x36, BLOCK);
    memset(outer, 0x5c, BLOCK);
    for (size_t i = 0; i < len; ++i) {
        inner[i] ^= static_cast<uint8_t>(password[i]);
        outer[i] ^= static_cast<uint8_t>(password[i]);
    }

    // U1 = HMAC(password, salt || INT32_BE(1))
    static const uint8_t block_index[4] = { 0, 0, 0, 1 };
    static_assert(SALT_LEN + sizeof(block_index) <= HASH_LEN);
    memcpy(inner + BLOCK, salt, SALT_LEN);
    memcpy(inner + BLOCK + SALT_LEN, block_index, sizeof(block_index));

    uint8_t u[HASH_LEN];
    size_t inner_len = BLOCK + SALT_LEN + sizeof(block_index);
    memset(out, 0, HASH_LEN);

    for (uint32_t i = 0; i < PBKDF2_ITERATIONS; ++i) {
        if (!sha256(inner, inner_len, outer + BLOCK) || !sha256(outer, sizeof(outer), u))
            return false;
        for (size_t k = 0; k < HASH_LEN; ++k)
            out[k] ^= u[k];
        memcpy(inner + BLOCK, u, HASH_LEN);
        inner_len = sizeof(inner);
    }
    return true;
}

static std::string to_hex(const uint8_t *data, size_t len)
{
    static constexpr char hex[] = "0123456789abcdef";
    std::string out;
    for (size_t i = 0; i < len; ++i) {
        out += hex[data[i] >> 4];
        out += hex[data[i] & 0x0f];
    }
    return out;
}

static bool from_hex(const char *text, uint8_t *out, size_t len)
{
    for (size_t i = 0; i < len; ++i) {
        const int hi = hex_value(text[i * 2]);
        const int lo = hex_value(text[i * 2 + 1]);
        if (hi < 0 || lo < 0)
            return false;
        out[i] = static_cast<uint8_t>((hi << 4) | lo);
    }
    return true;
}

// Stored as hex(salt || hash)
bool HaspHttp::has_password() const
{
    std::string stored;
    // Only "not found" means "no password yet": any other error must not reopen the setup.
    return nvs_get_string("password", stored) != ESP_ERR_NVS_NOT_FOUND;
}

bool HaspHttp::check_password(const char *password) const
{
    std::string stored;
    uint8_t expected[SALT_LEN + HASH_LEN];
    uint8_t actual[HASH_LEN];

    if (!password || strlen(password) > MAX_PASSWORD_LEN || nvs_get_string("password", stored) != ESP_OK ||
        stored.size() != sizeof(expected) * 2 || !from_hex(stored.c_str(), expected, sizeof(expected)))
        return false;

    return hash_password(password, expected, actual) && constant_time_equal(actual, expected + SALT_LEN, HASH_LEN);
}

esp_err_t HaspHttp::store_password(const char *password) const
{
    uint8_t data[SALT_LEN + HASH_LEN];
    esp_fill_random(data, SALT_LEN);
    if (!hash_password(password, data, data + SALT_LEN))
        return ESP_FAIL;
    return nvs_set_string("password", to_hex(data, sizeof(data)));
}

static bool password_acceptable(const char *password)
{
    const size_t len = password ? strlen(password) : 0;
    return len >= MIN_PASSWORD_LEN && len <= MAX_PASSWORD_LEN;
}

// ---------------------------------------------------------------------------
// Request / response helpers
// ---------------------------------------------------------------------------
struct HeapFree
{
    void operator()(void *p) const
    {
        heap_caps_free(p);
    }
};
using Buffer = std::unique_ptr<char, HeapFree>;

static Buffer alloc_buffer(size_t size)
{
    void *p = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!p)
        p = heap_caps_malloc(size, MALLOC_CAP_8BIT);
    return Buffer(static_cast<char *>(p));
}

static esp_err_t send_text(httpd_req_t *req, const char *status, const char *text)
{
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "text/plain");
    return httpd_resp_sendstr(req, text);
}

static esp_err_t send_json(httpd_req_t *req, const JsonDocument &doc)
{
    std::string body;
    serializeJson(doc, body);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, body.c_str(), body.size());
}

// recv() with a few retries on timeout; <= 0 means the connection is gone
static int recv_some(httpd_req_t *req, char *buf, size_t len)
{
    int ret = HTTPD_SOCK_ERR_TIMEOUT;
    for (int i = 0; i < 4 && ret == HTTPD_SOCK_ERR_TIMEOUT; ++i)
        ret = httpd_req_recv(req, buf, len);
    return ret;
}

// Reads a JSON body; sends the error response itself when it returns false.
bool HaspHttp::read_json(httpd_req_t *req, JsonDocument &doc)
{
    constexpr size_t MAX_BODY = 4096;

    // Insisting on this type forces a CORS preflight, so other web sites cannot post here.
    char type[64] = "";
    httpd_req_get_hdr_value_str(req, "Content-Type", type, sizeof(type));
    if (strncmp(type, "application/json", 16) != 0) {
        send_text(req, "415 Unsupported Media Type", "Expected application/json");
        return false;
    }
    if (req->content_len == 0 || req->content_len > MAX_BODY) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Body is empty or too large");
        return false;
    }

    Buffer buf = alloc_buffer(req->content_len);
    if (!buf) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Out of memory");
        return false;
    }
    size_t got = 0;
    while (got < req->content_len) {
        const int ret = recv_some(req, buf.get() + got, req->content_len - got);
        if (ret <= 0)
            return false;
        got += ret;
    }

    if (deserializeJson(doc, static_cast<const char *>(buf.get()), got) || !doc.is<JsonObject>()) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid JSON");
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// GET / and /api/status (no login needed)
// ---------------------------------------------------------------------------
esp_err_t HaspHttp::index_get_handler(httpd_req_t *req)
{
    extern const char start[] asm("_binary_index_html_start");
    extern const char end[] asm("_binary_index_html_end");

    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
    httpd_resp_set_hdr(req, "X-Frame-Options", "DENY");
    return httpd_resp_send(req, start, end - start);
}

esp_err_t HaspHttp::status_get_handler(httpd_req_t *req)
{
    JsonDocument doc;
    doc["setup"] = !from_req(req)->has_password();
    doc["auth"] = authenticate_request(req) == ESP_OK;
    return send_json(req, doc);
}

// ---------------------------------------------------------------------------
// Login
// ---------------------------------------------------------------------------
esp_err_t HaspHttp::setup_post_handler(httpd_req_t *req)
{
    HaspHttp *self = from_req(req);
    if (self->has_password()) {
        send_text(req, "409 Conflict", "Password is already set");
        return end_rejected(req);
    }

    JsonDocument doc;
    if (!read_json(req, doc))
        return end_rejected(req);

    const char *password = doc["password"] | "";
    if (!password_acceptable(password))
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Password must have 8 to 64 bytes");
    if (self->store_password(password) != ESP_OK)
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Could not store the password");

    ESP_LOGI(TAG, "Web password set");
    return create_session(req);
}

esp_err_t HaspHttp::login_post_handler(httpd_req_t *req)
{
    if (login_failures >= MAX_LOGIN_FAILURES) {
        if (esp_log_timestamp() - login_locked_at < LOGIN_LOCK_MS) {
            send_text(req, "429 Too Many Requests", "Too many attempts, wait 30 seconds");
            return end_rejected(req);
        }
        login_failures = 0;
    }

    JsonDocument doc;
    if (!read_json(req, doc))
        return end_rejected(req);

    if (!from_req(req)->check_password(doc["password"] | "")) {
        login_failures++;
        login_locked_at = esp_log_timestamp();
        ESP_LOGW(TAG, "Failed login (%d)", login_failures);
        return send_text(req, "403 Forbidden", "Wrong password");
    }

    login_failures = 0;
    return create_session(req);
}

esp_err_t HaspHttp::logout_post_handler(httpd_req_t *req)
{
    Session *session = nullptr;
    if (authenticate_request(req, &session) == ESP_OK)
        clear_session(*session);
    return httpd_resp_sendstr(req, "OK");
}

esp_err_t HaspHttp::password_post_handler(httpd_req_t *req)
{
    REQUIRE_AUTH(req);

    JsonDocument doc;
    if (!read_json(req, doc))
        return end_rejected(req);

    HaspHttp *self = from_req(req);
    const char *password = doc["new"] | "";
    if (!self->check_password(doc["old"] | ""))
        return send_text(req, "403 Forbidden", "Current password is wrong");
    if (!password_acceptable(password))
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Password must have 8 to 64 bytes");
    if (self->store_password(password) != ESP_OK)
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Could not store the password");

    // Log everybody else out
    for (auto &session : sessions_)
        clear_session(session);
    return create_session(req);
}

// ---------------------------------------------------------------------------
// POST /api/restart
// ---------------------------------------------------------------------------
esp_err_t HaspHttp::restart_post_handler(httpd_req_t *req)
{
    REQUIRE_AUTH(req);

    static esp_timer_handle_t timer = nullptr;
    if (!timer) {
        esp_timer_create_args_t args = {};
        args.callback = [](void *) { esp_restart(); };
        args.name = "http_restart";
        if (esp_timer_create(&args, &timer) != ESP_OK)
            return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Out of memory");
    }
    ESP_LOGW(TAG, "Restart requested");
    const esp_err_t err = httpd_resp_sendstr(req, "OK");
    esp_timer_start_once(timer, 500 * 1000);  // leave time for the response to go out
    return err;
}

// ---------------------------------------------------------------------------
// Files
// ---------------------------------------------------------------------------
static constexpr const char *FS_ROOT = "/littlefs";
static constexpr const char *UPLOAD_TMP = "/littlefs/.upload";
static constexpr size_t FILE_CHUNK = 4096;

// Gets the path from "?name=". Plain names only, so nothing outside the root can be reached.
static bool file_path(httpd_req_t *req, std::string &path)
{
    char query[128];
    char name[64];
    bool ok = httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK &&
              httpd_query_key_value(query, "name", name, sizeof(name)) == ESP_OK && name[0] != '\0' && name[0] != '.';
    for (const char *p = name; ok && *p; ++p)
        ok = isalnum(static_cast<unsigned char>(*p)) || strchr("._-", *p);

    if (!ok) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid file name (use A-Z a-z 0-9 . _ -)");
        return false;
    }
    path = std::string(FS_ROOT) + "/" + name;
    return true;
}

esp_err_t HaspHttp::files_get_handler(httpd_req_t *req)
{
    REQUIRE_AUTH(req);

    DIR *dir = opendir(FS_ROOT);
    if (!dir)
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Cannot open the file system");

    JsonDocument doc;
    JsonArray files = doc["files"].to<JsonArray>();
    while (dirent *entry = readdir(dir)) {
        struct stat st;
        const std::string path = std::string(FS_ROOT) + "/" + entry->d_name;
        if (entry->d_name[0] == '.' || stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode))
            continue;
        JsonObject file = files.add<JsonObject>();
        file["name"] = entry->d_name;
        file["size"] = static_cast<uint32_t>(st.st_size);
    }
    closedir(dir);

    uint64_t total = 0, used = 0;
    hasp_fs_get_info(FS_ROOT, &total, &used);
    doc["total"] = total;
    doc["used"] = used;
    return send_json(req, doc);
}

esp_err_t HaspHttp::file_get_handler(httpd_req_t *req)
{
    REQUIRE_AUTH(req);

    std::string path;
    if (!file_path(req, path))
        return end_rejected(req);

    Buffer buf = alloc_buffer(FILE_CHUNK);
    FILE *f = buf ? fopen(path.c_str(), "rb") : nullptr;
    if (!f)
        return httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "File not found");

    // Never let the browser render an uploaded file as a page of this site
    httpd_resp_set_type(req, "application/octet-stream");
    httpd_resp_set_hdr(req, "Content-Disposition", "attachment");
    httpd_resp_set_hdr(req, "X-Content-Type-Options", "nosniff");

    esp_err_t err = ESP_OK;
    size_t n;
    while (err == ESP_OK && (n = fread(buf.get(), 1, FILE_CHUNK, f)) > 0)
        err = httpd_resp_send_chunk(req, buf.get(), n);
    if (ferror(f))
        err = ESP_FAIL;  // drop the connection so that the client notices
    fclose(f);
    return err == ESP_OK ? httpd_resp_send_chunk(req, nullptr, 0) : err;
}

// The body is the raw file. It replaces the old one only after it arrived completely.
esp_err_t HaspHttp::file_put_handler(httpd_req_t *req)
{
    REQUIRE_AUTH(req);

    std::string path;
    if (!file_path(req, path))
        return end_rejected(req);

    unlink(UPLOAD_TMP);  // left over from an interrupted upload

    constexpr uint64_t RESERVE = 64 * 1024;  // LittleFS needs spare blocks for metadata
    uint64_t total = 0, used = 0;
    if (hasp_fs_get_info(FS_ROOT, &total, &used) == ESP_OK && used + req->content_len + RESERVE > total) {
        send_text(req, "507 Insufficient Storage", "Not enough free space");
        return end_rejected(req);
    }

    Buffer buf = alloc_buffer(FILE_CHUNK);
    FILE *f = buf ? fopen(UPLOAD_TMP, "wb") : nullptr;
    if (!f) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Cannot create the file");
        return ESP_FAIL;
    }

    size_t left = req->content_len;
    bool connected = true, written = true;
    while (left > 0 && connected && written) {
        const int n = recv_some(req, buf.get(), left < FILE_CHUNK ? left : FILE_CHUNK);
        connected = n > 0;
        if (connected) {
            written = fwrite(buf.get(), 1, n, f) == static_cast<size_t>(n);
            left -= n;
        }
    }
    written = fclose(f) == 0 && written;

    if (!connected || !written || rename(UPLOAD_TMP, path.c_str()) != 0) {
        unlink(UPLOAD_TMP);
        ESP_LOGE(TAG, "Upload of %s failed", path.c_str());
        if (connected)
            httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Writing the file failed");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "Uploaded %s (%u bytes)", path.c_str(), static_cast<unsigned>(req->content_len));
    return httpd_resp_sendstr(req, "OK");
}

esp_err_t HaspHttp::file_delete_handler(httpd_req_t *req)
{
    REQUIRE_AUTH(req);

    std::string path;
    if (!file_path(req, path))
        return end_rejected(req);
    if (unlink(path.c_str()) != 0)
        return httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "File not found");

    ESP_LOGI(TAG, "Deleted %s", path.c_str());
    return httpd_resp_sendstr(req, "OK");
}

// ---------------------------------------------------------------------------
// Settings validation: returns a message, or nullptr when everything is fine
// ---------------------------------------------------------------------------
static const char *config_problem(JsonObjectConst obj)
{
    JsonObjectConst wifi = obj["wifi"];
    if (!wifi["ssid"].isNull()) {
        const size_t len = strlen(wifi["ssid"] | "");
        if (len < 1 || len > 31)
            return "WiFi name must have 1 to 31 bytes";
    }
    if (!wifi["password"].isNull()) {
        const char *password = wifi["password"] | "";
        const size_t len = strlen(password);
        if (strcmp(password, "******") != 0 && (len < 8 || len > 63))
            return "WiFi password must have 8 to 63 bytes";
    }
    if (!wifi["hostname"].isNull()) {
        const char *host = wifi["hostname"] | "";
        const size_t len = strlen(host);
        bool ok = len >= 1 && len <= 32 && host[0] != '-' && host[len - 1] != '-';
        for (const char *p = host; ok && *p; ++p)
            ok = isalnum(static_cast<unsigned char>(*p)) || *p == '-';
        if (!ok)
            return "Host name: 1 to 32 letters, digits or dashes";
    }

    JsonVariantConst ftp_enabled = obj["ftp"]["enabled"];
    if (!ftp_enabled.isNull() && !ftp_enabled.is<bool>())
        return "ftp.enabled must be true or false";

    JsonObjectConst mqtt = obj["mqtt"];
    if (!mqtt["port"].isNull()) {
        const int port = mqtt["port"] | 0;
        if (port < 1 || port > 65535)
            return "MQTT port must be 1 to 65535";
    }
    if (!mqtt["client_id"].isNull()) {
        const char *id = mqtt["client_id"] | "";
        if (!*id || strlen(id) > 64 || strpbrk(id, "/+#"))
            return "MQTT client ID: 1 to 64 bytes, without / + #";
    }
    for (const char *key : { "host", "user", "password" }) {
        if (strlen(mqtt[key] | "") > 128)
            return "MQTT host, user and password can have at most 128 bytes";
    }
    return nullptr;
}

// ---------------------------------------------------------------------------
// GET /api/config
// ---------------------------------------------------------------------------
esp_err_t HaspHttp::config_get_handler(httpd_req_t *req)
{
    REQUIRE_AUTH(req);

    HaspHttp *self = from_req(req);

    JsonDocument doc;
    JsonObject obj = doc.to<JsonObject>();

    // Collect config from the services we know about
    self->mgr_.get_config(obj);
    // later: self->mqtt_.get_config(obj); etc.

    std::string body;
    serializeJson(doc, body);

    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, body.c_str(), body.size());
    return ESP_OK;
}

esp_err_t HaspHttp::console_get_handler(httpd_req_t *req)
{
    REQUIRE_AUTH(req);

    httpd_resp_set_type(req, "text/html");

    FILE *f = fopen("/littlefs/webui/console.html", "r");
    if (!f) {
        ESP_LOGE(TAG, "Failed to open /littlefs/webui/console.html");
        httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "console.html not found");
        return ESP_FAIL;
    }

    char buf[1024];

    while (true) {
        size_t n = fread(buf, 1, sizeof(buf), f);

        if (n > 0) {
            esp_err_t err = httpd_resp_send_chunk(req, buf, n);
            if (err != ESP_OK) {
                fclose(f);
                return err;
            }
        }

        if (n < sizeof(buf)) {
            if (ferror(f)) {
                ESP_LOGE(TAG, "Error reading console.html");
                fclose(f);
                return ESP_FAIL;
            }
            break;  // EOF
        }
    }

    fclose(f);

    // Terminate chunked response.
    return httpd_resp_send_chunk(req, nullptr, 0);
}

// ---------------------------------------------------------------------------
// POST /api/config
// ---------------------------------------------------------------------------
esp_err_t HaspHttp::config_post_handler(httpd_req_t *req)
{
    REQUIRE_AUTH(req);

    HaspHttp *self = from_req(req);

    JsonDocument doc;
    if (!read_json(req, doc))
        return end_rejected(req);

    JsonObjectConst obj = doc.as<JsonObjectConst>();

    if (const char *problem = config_problem(obj)) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, problem);
        return end_rejected(req);
    }

    // Apply to the services that are present in the payload
    self->mgr_.set_config(obj);
    // later: mqtt, etc.

    // Return the new full config
    JsonDocument out;
    JsonObject outObj = out.to<JsonObject>();
    self->mgr_.get_config(outObj);

    std::string body;
    serializeJson(out, body);

    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, body.c_str(), body.size());
    return ESP_OK;
}

// ---------------------------------------------------------------------------
// WenSocket /ws
// ---------------------------------------------------------------------------
esp_err_t HaspHttp::ws_auth_handler(httpd_req_t *req)
{
    REQUIRE_AUTH(req);
    return ESP_OK;
}

esp_err_t HaspHttp::ws_handler(httpd_req_t *req)
{
    if (req->method == HTTP_GET) {
        ESP_LOGI("WS", "WebSocket handshake complete");
        return ESP_OK;
    }

    ESP_LOGI("WS", "WebSocket frame received");
    httpd_ws_frame_t frame = {};
    frame.type = HTTPD_WS_TYPE_TEXT;

    // First find payload length
    esp_err_t err = httpd_ws_recv_frame(req, &frame, 0);
    if (err != ESP_OK) {
        return err;
    }

    if (frame.len == 0) {
        return ESP_OK;
    }

    frame.payload = static_cast<uint8_t *>(malloc(frame.len + 1));
    if (!frame.payload) {
        return ESP_ERR_NO_MEM;
    }

    err = httpd_ws_recv_frame(req, &frame, frame.len);
    if (err == ESP_OK) {
        ((char *)frame.payload)[frame.len] = '\0';

        ESP_LOGI("WS", "RX: %s", (char *)frame.payload);

        // console_execute((char *)frame.payload);
        ESP_LOGI("WS", "type=%d len=%u payload='%.*s'", frame.type, frame.len, frame.len, frame.payload);

        // Echo back the same frame
        frame.type = HTTPD_WS_TYPE_TEXT;
        err = httpd_ws_send_frame(req, &frame);
    }

    free(frame.payload);
    return err;
}

// ---------------------------------------------------------------------------
// Start / Stop
// ---------------------------------------------------------------------------
esp_err_t HaspHttp::start_backend()
{
    if (server_)
        return ESP_OK;
    log_memory();

    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = 80;
    config.lru_purge_enable = true;
    config.max_uri_handlers = MAX_URI_HANDLERS;
    // Must stay in internal RAM: the handlers write to flash (NVS, LittleFS)
    config.stack_size = 6144;

    esp_err_t err = httpd_start(&server_, &config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "httpd_start failed: %s", esp_err_to_name(err));
        return err;
    }

    const httpd_uri_t uris[] = {
        make_uri("/", HTTP_GET, index_get_handler, this),
        make_uri("/api/status", HTTP_GET, status_get_handler, this),
        make_uri("/api/setup", HTTP_POST, setup_post_handler, this),
        make_uri("/api/login", HTTP_POST, login_post_handler, this),
        make_uri("/api/logout", HTTP_POST, logout_post_handler, this),
        make_uri("/api/password", HTTP_POST, password_post_handler, this),
        make_uri("/api/config", HTTP_GET, config_get_handler, this),
        make_uri("/api/config", HTTP_POST, config_post_handler, this),
        make_uri("/api/restart", HTTP_POST, restart_post_handler, this),
        make_uri("/api/files", HTTP_GET, files_get_handler, this),
        make_uri("/api/file", HTTP_GET, file_get_handler, this),
        make_uri("/api/file", HTTP_PUT, file_put_handler, this),
        make_uri("/api/file", HTTP_DELETE, file_delete_handler, this),
        make_uri("/console.html", HTTP_GET, console_get_handler, this),
        make_uri("/ws", HTTP_GET, ws_handler, this, true),
    };
    static_assert(sizeof(uris) / sizeof(uris[0]) <= MAX_URI_HANDLERS);

    for (const auto &uri : uris) {
        err = httpd_register_uri_handler(server_, &uri);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Failed to register %s: %s", uri.uri, esp_err_to_name(err));
            stop_backend();
            return err;
        }
    }

    ESP_LOGI(TAG, "HTTP server started on port 80");
    log_memory();
    return ESP_OK;
}

esp_err_t HaspHttp::stop_backend()
{
    if (!server_)
        return ESP_OK;

    httpd_stop(server_);
    server_ = nullptr;
    ESP_LOGI(TAG, "HTTP server stopped");
    return ESP_OK;
}

bool HaspHttp::isRunning() const
{
    return server_ != nullptr;
}

void HaspHttp::hasp_event_handler(void *arg, esp_event_base_t base, int32_t id, void *event_data)
{
    auto *self = static_cast<HaspHttp *>(arg);

    if (id == HASP_EVENT_CONNECTED) {
        self->on_network_up();
    } else if (id == HASP_EVENT_DISCONNECTED) {
        self->on_network_down();
    }
}

void HaspHttp::on_network_up()
{
    switch (mode_) {
        case ServiceMode::Never:
        case ServiceMode::Manual:
            return;

        case ServiceMode::Once:
            if (ran_once_)
                return;
            if (start_backend() == ESP_OK)
                ran_once_ = true;
            break;

        case ServiceMode::KeepAlive:
            start_backend();
            break;

        case ServiceMode::OnBoot:
            // already started at boot; optional no-op or ensure running
            if (!isRunning())
                start_backend();
            break;
    }
}

void HaspHttp::on_network_down()
{
    switch (mode_) {
        case ServiceMode::KeepAlive:
            stop_backend();
            break;

        case ServiceMode::Once:
        case ServiceMode::OnBoot:
        case ServiceMode::Manual:
        case ServiceMode::Never:
            // leave running (or already stopped)
            break;
    }
}