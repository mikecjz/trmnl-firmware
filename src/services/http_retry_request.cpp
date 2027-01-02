#include <HTTPClient.h>
#include <StreamString.h>
#include <WiFi.h>
#include <app_logger.h>
#include <config.h>
#include <http_client.h>
#include <http_utils.h>
#include <inttypes.h>
#include <net_budget.h>
#include <net_budget_runtime.h>
#include <services/http_retry_request.h>
#include <stdlib.h>
#include <string.h>
#include <trmnl_log.h>
#include <utility>
#include <wifi_network.h>

#include "esp_log.h"
#include "lwip/sockets.h"

#ifdef BOARD_TRMNL_X
#include <WifiCaptive.h>
#include <globals.h>
#include <modem.h>
#endif

namespace {

  // A write-only Stream into a fixed buffer, for HTTPClient::writeToStream(). Writing past its
  // capacity fails, which writeToStream() reports as HTTPC_ERROR_STREAM_WRITE.
  class BodyBufferStream : public Stream {
  public:
    BodyBufferStream(uint8_t *buffer, size_t capacity) : _buffer(buffer), _capacity(capacity) {}

    size_t write(const uint8_t *data, size_t len) override {
      if (len > _capacity - _size) {
        _overflowed = true;
        return 0;
      }
      memcpy(_buffer + _size, data, len);
      _size += len;
      return len;
    }
    size_t write(uint8_t data) override { return write(&data, 1); }
    int available() override { return 0; }
    int read() override { return -1; }
    int peek() override { return -1; }

    size_t size() const { return _size; }
    bool overflowed() const { return _overflowed; }

  private:
    uint8_t *_buffer;
    size_t _capacity;
    size_t _size = 0;
    bool _overflowed = false;
  };

  // Whether the router is still reachable, from any reply to a TCP connect: a refusal is one too. A
  // router that drops the packet unanswered looks silent.
  bool gatewayAnswers() {
    constexpr uint16_t DNS_PORT = 53;
    constexpr long TIMEOUT_US = 700 * 1000;
    const int sock = lwip_socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (sock < 0) return false;
    lwip_fcntl(sock, F_SETFL, lwip_fcntl(sock, F_GETFL, 0) | O_NONBLOCK);

    struct sockaddr_in gateway = {};
    gateway.sin_family = AF_INET;
    gateway.sin_addr.s_addr = (uint32_t)WiFi.gatewayIP();
    gateway.sin_port = htons(DNS_PORT);

    bool answers = false;
    if (lwip_connect(sock, (struct sockaddr *)&gateway, sizeof(gateway)) == 0) {
      answers = true;
    } else if (errno == EINPROGRESS) {
      fd_set writable;
      FD_ZERO(&writable);
      FD_SET(sock, &writable);
      struct timeval timeout = {0, TIMEOUT_US};
      int error = 0;
      socklen_t size = sizeof(error);
      if (lwip_select(sock + 1, nullptr, &writable, nullptr, &timeout) > 0 &&
          lwip_getsockopt(sock, SOL_SOCKET, SO_ERROR, &error, &size) == 0)
        answers = error == 0 || error == ECONNREFUSED || error == ECONNRESET;
    }
    lwip_close(sock);
    return answers;
  }

  void logFailureDetail(const FetchTrace &trace) {
    const String detail = fetchTraceDetail(trace);
    if (detail.length() > 0) Log_error("Failed attempts: %s", detail.c_str());
  }

} // namespace

HttpRetryRequest::HttpRetryRequest(const HttpRetryRequestConfig &config) : _config(config) {
  _readTimeoutMs =
    _config.readTimeoutSeconds > 0 ? _config.readTimeoutSeconds * MS_TO_S_FACTOR : HTTP_DEFAULT_TIMEOUT_MS;
}

HttpRetryRequest::~HttpRetryRequest() { releaseBody(); }

// ---- public ---------------------------------------------------------------

https_request_err_e HttpRetryRequest::execute() {
  FetchTrace trace = {};
  const FetchOutcome outcome = runFetchLadder(netBudget(), *this, trace);
  const bool failed = outcome != FetchOutcome::Ok;

  // An upload would stall the same way, so the logs wait for a fetch that works.
  const bool no_connection = failed && (_failedStep == FetchStep::Wifi || fetchStepIsConnection(_failedStep));
  holdStoredLogs(no_connection);

  if (outcome == FetchOutcome::Abandoned) {
    netBudgetMarkFetchAborted();
    // A caller reads HTTPS_NO_ERR as success: report a timeout if nothing failed yet.
    if (_error == HTTPS_NO_ERR) _error = HTTPS_TIMED_OUT;
    _errorDetail = "network budget exhausted after " + String(trace.failure_count) + " attempts";
    esp_log_write(ESP_LOG_WARN, "net-budget",
                  "net budget: exhausted after %llu ms (limit %u ms); abandoning fetch after %u attempts (%s)\n",
                  (unsigned long long)netBudgetElapsedMs(), (unsigned)NET_BUDGET_LIMIT_MS,
                  (unsigned)trace.failure_count, https_request_err_str(_error));
  }

  if (failed) {
    // Stored, and sent after the next fetch that works
    Log_error("HTTP GET failed after %u attempts: %s - %s; %s", (unsigned)trace.failure_count,
              https_request_err_str(_error), _errorDetail.c_str(), fetchTraceText(trace).c_str());
    logFailureDetail(trace);
    return _error;
  }
  if (trace.failure_count > 0) {
    Log_error("HTTP GET recovered after %u failed attempts: %s", (unsigned)trace.failure_count,
              fetchTraceText(trace).c_str());
    logFailureDetail(trace);
  }
  return HTTPS_NO_ERR;
}

// ---- what the ladder asks for ---------------------------------------------

HttpRetryRequest::Result HttpRetryRequest::attempt(FetchAttempt &failure) {
  _error = attemptOnce();
  if (_error == HTTPS_NO_ERR) return Result::Ok;

  failure.step = _failedStep;
  failure.code = _httpCode;
  failure.free_heap = ESP.getFreeHeap();
  failure.largest_block = ESP.getMaxAllocHeap();
  if (_failedStep == FetchStep::Tls) readTlsFailure(failure);
  Log_error_serial("Connection attempt failed at %s: %s", fetchStepName(_failedStep), _errorDetail.c_str());
  // Deterministic failure (e.g. 404): another identical request will not help.
  return shouldFastRetry(_httpCode, _error) ? Result::Retry : Result::GiveUp;
}

bool HttpRetryRequest::canRejoin() { return !useModem(); }

bool HttpRetryRequest::rejoinWifi(uint32_t limit_ms) { return ::rejoinWifi(limit_ms); }

void HttpRetryRequest::readLink(FetchLink &link) {
  if (WiFi.status() != WL_CONNECTED) return;
  snprintf(link.ap, sizeof(link.ap), "%s", WiFi.BSSIDstr().c_str());
  link.channel = (uint8_t)WiFi.channel();
  link.rssi = (int8_t)WiFi.RSSI();
  link.gateway_answers = gatewayAnswers();
  link.known = true;
}

void HttpRetryRequest::wait(uint32_t ms) { delay(ms); }

uint64_t HttpRetryRequest::nowMs() { return (uint64_t)millis(); }

uint8_t *HttpRetryRequest::body() const {
  if (_bodyBuffer) return _bodyBuffer;
  if (_payload.length() > 0) return (uint8_t *)_payload.c_str();
  return nullptr;
}

String HttpRetryRequest::bodyAsString() const {
  if (_bodyBuffer) {
    // The buffer is NUL-terminated past the body: Arduino 2's concat(buf, len) copies len + 1.
    String s;
    s.reserve(_bodySize);
    s.concat((const char *)_bodyBuffer, _bodySize);
    return s;
  }
  return _payload;
}

// ---- attempt plumbing -----------------------------------------------------

bool HttpRetryRequest::useModem() const {
#ifdef BOARD_TRMNL_X
  return g_modem && WifiCaptivePortal.getLastCredentials().is5GHz;
#else
  return false;
#endif
}

void HttpRetryRequest::resetAttemptState() {
  releaseBody();
  _payload = String();
  _bodySize = 0;
  _httpCode = 0;
  _contentType = "";
  _errorDetail = "";
  _failedStep = FetchStep::None;
}

void HttpRetryRequest::releaseBody() {
  if (_bodyBuffer) {
    free(_bodyBuffer);
    _bodyBuffer = nullptr;
  }
}

https_request_err_e HttpRetryRequest::attemptOnce() {
  resetAttemptState();
  https_request_err_e err;
#ifdef BOARD_TRMNL_X
  if (useModem()) {
    Log_info("GET via modem (5 GHz path): %s", _config.url.c_str());
    err = attemptModem();
  } else
#endif
  {
    err = attemptWiFi();
  }
  if (err == HTTPS_NO_ERR) err = finishBody();
  if (err != HTTPS_NO_ERR && _failedStep == FetchStep::None) _failedStep = failedStep();
  return err;
}

// Where a failed attempt got to, from its status code.
FetchStep HttpRetryRequest::failedStep() const {
  if (_httpCode == HTTP_CODE_OK) return FetchStep::Body;
  if (_httpCode > 0) return FetchStep::Http;
  if (_httpCode < 0 && _httpCode != HTTPC_ERROR_CONNECTION_REFUSED) return FetchStep::Response;
  return useModem() ? FetchStep::Connect : lastConnectStep();
}

https_request_err_e HttpRetryRequest::finishBody() {
  if (_bodySize == 0) {
    _errorDetail = "No data received";
    Log_error_serial("Receiving failed. No data received");
    return HTTPS_WRONG_IMAGE_SIZE;
  }
  if (_contentType.length() == 0) {
    const char *sniffed = sniffImageContentType(body(), _bodySize);
    if (sniffed) _contentType = sniffed;
  }
  return HTTPS_NO_ERR;
}

// ---- Wi-Fi transport ------------------------------------------------------

void HttpRetryRequest::applyRequestSettings(HTTPClient &https, const String &hopUrl) {
  // One attempt cannot outlive the wake's network budget, even when the
  // server's image_url_timeout (or the default) is longer than what is left.
  uint32_t read_timeout_ms = netBudgetClampTimeoutMs(_readTimeoutMs);
  if (read_timeout_ms > HTTP_MAX_TIMEOUT_MS) read_timeout_ms = HTTP_MAX_TIMEOUT_MS;
  uint32_t connect_timeout_ms = netBudgetClampTimeoutMs(HTTP_DEFAULT_TIMEOUT_MS);
  // A zero timeout means "no timeout" to HTTPClient; a spent budget must not
  // turn into a wait that never ends.
  if (read_timeout_ms == 0) read_timeout_ms = 1;
  if (connect_timeout_ms == 0) connect_timeout_ms = 1;
  https.setTimeout((uint16_t)read_timeout_ms);
  https.setConnectTimeout((int32_t)connect_timeout_ms);
  https.addHeader("Accept-Encoding", "identity"); // plain bytes for both JSON and image bodies
  if (isSameOrigin(hopUrl, _config.apiBaseUrl)) {
    applyHeaders(https, _config.headers);
    logHeaders(_config.headers);
  }
  const char *collect[] = {"Content-Type"};
  https.collectHeaders(collect, 1);
}

https_request_err_e HttpRetryRequest::attemptWiFi() {
  // A long panel refresh in light sleep can drop the connection. Reconnecting
  // is allowed once per wake: the ladder (last network, scan, up to 5 saved
  // networks at 3 x 15 s) can take minutes, and re-entering it before every
  // attempt is what could hold the device awake for most of its window.
  setLastConnectStep(FetchStep::Connect);
  if (WiFi.status() != WL_CONNECTED) {
    if (!netBudgetTakeReconnect()) {
      _errorDetail = "Wi-Fi disconnected and the wake's single reconnect is already spent";
      _failedStep = FetchStep::Wifi;
      Log_error_serial("%s", _errorDetail.c_str());
      return HTTPS_UNABLE_TO_CONNECT;
    }
    ensureWifiConnected();
  }
  return withHttp(
    _config.url,
    [this](HTTPClient *https, HttpError error) -> https_request_err_e {
      if (error == HttpError::HTTPCLIENT_WIFICLIENT_ERROR || !https) {
        _errorDetail = "Unable to create WiFiClient";
        Log_error_serial("%s", _errorDetail.c_str());
        return HTTPS_UNABLE_TO_CONNECT;
      }
      if (error != HttpError::HTTPCLIENT_SUCCESS) {
        _errorDetail = "Unable to create HTTPClient";
        Log_error_serial("%s", _errorDetail.c_str());
        return HTTPS_UNABLE_TO_CONNECT;
      }

      applyRequestSettings(*https, _config.url);
      Log_info("GET %s", _config.url.c_str());
      int code = https->GET();

      // follow one redirect
      if (code == HTTP_CODE_PERMANENT_REDIRECT || code == HTTP_CODE_TEMPORARY_REDIRECT) {
        String location = https->getLocation();
        https->end();
        String redirectUrl = resolveRedirectLocation(location, httpOriginOf(_config.url));
        Log_info("Redirected to: %s", redirectUrl.c_str());
        https->begin(redirectUrl);
        https->setReuse(false);
        applyRequestSettings(*https, redirectUrl);
        code = https->GET();
      }

      _httpCode = code;
      if (code < 0 ||
          !(code == HTTP_CODE_OK || code == HTTP_CODE_MOVED_PERMANENTLY || code == HTTP_CODE_TOO_MANY_REQUESTS)) {
        _errorDetail = "HTTP Client failed with error: " + https->errorToString(code) + "(" + String(code) + ")";
        Log_error_serial("[HTTPS] GET... failed, error: %s", _errorDetail.c_str());
        return HTTPS_RESPONSE_CODE_INVALID;
      }
      Log_info("GET... code: %d, RSSI: %d", code, WiFi.RSSI());

      _contentType = https->header("Content-Type");
      return readWiFiBody(*https, https->getSize());
    },
    /*resumable=*/true, netBudgetClampTimeoutMs(NET_HANDSHAKE_TIMEOUT_MS));
}

https_request_err_e HttpRetryRequest::readWiFiBody(HTTPClient &https, int contentLength) {
  unsigned long start = millis();

  if (contentLength <= 0) return readBodyMissingContentLength(https, start);

  uint32_t expected = (uint32_t)contentLength;
  Log_info("Content size: %" PRIu32, expected);
  if (expected > MAX_IMAGE_SIZE) {
    _errorDetail = "file size too big: " + String(expected);
    Log_error_serial("Receiving failed; %s", _errorDetail.c_str());
    return HTTPS_IMAGE_FILE_TOO_BIG;
  }

  _bodyBuffer = (uint8_t *)malloc(expected + 1); // + a NUL, see bodyAsString()
  if (!_bodyBuffer) {
    _errorDetail = "Failed to allocate " + String(expected) + " bytes for body";
    Log_error_serial("%s", _errorDetail.c_str());
    return HTTPS_OUT_OF_MEMORY;
  }

  WiFiClient *stream = https.getStreamPtr();
  uint32_t received = 0;
  bool closedEarly = false;
  bool budgetExhausted = false;
  unsigned long lastActivity = millis();
  while (received < expected && millis() < lastActivity + IMAGE_STREAM_INACTIVITY_TIMEOUT_MS) {
    if (netBudgetExpired()) {
      budgetExhausted = true;
      break;
    }
    int available = stream->available();
    if (available > 0) {
      size_t want = expected - received;
      if ((size_t)available < want) want = available;
      int got = stream->read(_bodyBuffer + received, want);
      if (got > 0) {
        received += got;
        lastActivity = millis();
      }
    } else if (!stream->connected()) {
      // server closed the connection before sending the whole body; no more data can arrive
      closedEarly = true;
      break;
    } else {
      vTaskDelay(1); // yield to allow time for the data to arrive
    }
  }
  stream->stop(); // Important! If you don't do this, WiFi will have a memory exception later

  if (received < expected) {
    const char *why = "timed out";
    if (budgetExhausted)
      why = "network budget exhausted";
    else if (closedEarly)
      why = "connection closed early";
    _errorDetail = String("incomplete download (") + why + "): " + String(received) + "/" + String(expected) +
                   " bytes";
    Log_error_serial("Receiving failed; %s, RSSI %d", _errorDetail.c_str(), WiFi.RSSI());
    releaseBody();
    return HTTPS_TIMED_OUT;
  }

  _bodyBuffer[received] = '\0';
  _bodySize = received;
  Log_info("%" PRIu32 " bytes received in %lu ms", _bodySize, millis() - start);
  return HTTPS_NO_ERR;
}

https_request_err_e HttpRetryRequest::readBodyMissingContentLength(HTTPClient &https, unsigned long start) {
  Log_info("Content-Length not provided, using writeToStream()");

  // Attempt to read into a single max-size buffer first, to save on allocations.
  _bodyBuffer = (uint8_t *)malloc(MAX_IMAGE_SIZE + 1); // + a NUL, see bodyAsString()
  if (_bodyBuffer) return readBodyIntoBuffer(https, start);

  // No room for the max-size buffer; a small body may still fit as it grows.
  return readBodyIntoStreamString(https, start);
}

// Fills _bodyBuffer, already allocated at MAX_IMAGE_SIZE + 1, then shrinks it to fit.
https_request_err_e HttpRetryRequest::readBodyIntoBuffer(HTTPClient &https, unsigned long start) {
  BodyBufferStream sink(_bodyBuffer, MAX_IMAGE_SIZE);
  int written = https.writeToStream(&sink);
  if (written < 0) {
    releaseBody();
    if (sink.overflowed()) {
      _errorDetail = "file size too big: over " + String(MAX_IMAGE_SIZE);
      Log_error_serial("Receiving failed; %s", _errorDetail.c_str());
      return HTTPS_IMAGE_FILE_TOO_BIG;
    }
    _errorDetail =
      "connection closed mid-download, error: " + String(written) + " (" + https.errorToString(written) + ")";
    Log_error_serial("Receiving failed; %s, RSSI %d", _errorDetail.c_str(), WiFi.RSSI());
    return HTTPS_TIMED_OUT;
  }
  _bodySize = sink.size();
  _bodyBuffer[_bodySize] = '\0';
  uint8_t *fitted = (uint8_t *)realloc(_bodyBuffer, _bodySize + 1); // give back the rest
  if (fitted) _bodyBuffer = fitted;
  Log_info("%" PRIu32 " bytes received in %lu ms", _bodySize, millis() - start);
  return HTTPS_NO_ERR;
}

https_request_err_e HttpRetryRequest::readBodyIntoStreamString(HTTPClient &https, unsigned long start) {
  StreamString sstream;
  int written = https.writeToStream(&sstream);
  if (written < 0) {
    _errorDetail =
      "connection closed mid-download, error: " + String(written) + " (" + https.errorToString(written) + ")";
    Log_error_serial("Receiving failed; %s, RSSI %d", _errorDetail.c_str(), WiFi.RSSI());
    return HTTPS_TIMED_OUT;
  }
  _payload = std::move(static_cast<String &>(sstream));
  _bodySize = _payload.length();
  Log_info("%" PRIu32 " bytes received in %lu ms", _bodySize, millis() - start);
  return HTTPS_NO_ERR;
}

// ---- modem transport (TRMNL X, 5 GHz) --------------------------------------

#ifdef BOARD_TRMNL_X
https_request_err_e HttpRetryRequest::attemptModem() {
  if (!g_modem) {
    _errorDetail = "modem not available";
    return HTTPS_UNABLE_TO_CONNECT;
  }

  String reqHeaders;
  if (isSameOrigin(_config.url, _config.apiBaseUrl)) reqHeaders = formatHeaders(_config.headers);

  uint32_t capacity = 0;
  bool tooBig = false;
  bool outOfMemory = false;
  unsigned long timeoutMs = _readTimeoutMs > HTTP_MODEM_TIMEOUT_MS ? _readTimeoutMs : HTTP_MODEM_TIMEOUT_MS;
  // The modem call blocks too: keep it inside the wake's network budget.
  const uint32_t budget_timeout_ms = netBudgetClampTimeoutMs((uint32_t)timeoutMs);
  timeoutMs = budget_timeout_ms > 0 ? budget_timeout_ms : 1;

  auto res = g_modem->httpGet(
    _config.url,
    [&](const uint8_t *data, size_t len) -> bool {
      if (_bodySize + len > MAX_IMAGE_SIZE) {
        tooBig = true;
        return false;
      }
      // one byte more than the body for its NUL, see bodyAsString()
      if (_bodySize + len + 1 > capacity) {
        uint32_t next = capacity ? capacity * 2 : 16384;
        while (next < _bodySize + len + 1)
          next *= 2;
        if (next > MAX_IMAGE_SIZE + 1) next = MAX_IMAGE_SIZE + 1;
        uint8_t *grown = (uint8_t *)realloc(_bodyBuffer, next);
        if (!grown) {
          outOfMemory = true;
          return false;
        }
        _bodyBuffer = grown;
        capacity = next;
      }
      memcpy(_bodyBuffer + _bodySize, data, len);
      _bodySize += len;
      _bodyBuffer[_bodySize] = '\0';
      return true;
    },
    0, reqHeaders, timeoutMs);

  _httpCode = res.statusCode;
  if (tooBig) {
    _errorDetail = "file size too big: more than " + String(MAX_IMAGE_SIZE) + " bytes";
    Log_error_serial("Receiving failed; %s", _errorDetail.c_str());
    return HTTPS_IMAGE_FILE_TOO_BIG;
  }
  if (outOfMemory) {
    _errorDetail = "Failed to grow body buffer past " + String(_bodySize) + " bytes";
    Log_error_serial("%s", _errorDetail.c_str());
    return HTTPS_OUT_OF_MEMORY;
  }
  if (!res.ok) {
    _errorDetail = "modem HTTP status " + String(res.statusCode) + ", " + String(res.bytesReceived) + " bytes received";
    Log_error_serial("Modem GET failed: %s", _errorDetail.c_str());
    return HTTPS_RESPONSE_CODE_INVALID;
  }
  Log_info("Modem GET ok: %" PRIu32 " bytes", _bodySize);
  return HTTPS_NO_ERR;
}
#endif // BOARD_TRMNL_X
