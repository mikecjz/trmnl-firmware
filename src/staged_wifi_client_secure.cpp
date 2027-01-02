#include "staged_wifi_client_secure.h"

#include <WiFi.h>

#if ESP_ARDUINO_VERSION_MAJOR >= 3
#include <esp_netif.h>
#include <lwip/api.h>
#include <lwip/sockets.h>
#include <lwip/tcp.h>
extern "C" { // this one has no C++ guard of its own
#include <lwip/priv/sockets_priv.h>
}
#endif

static FetchStep last_step = FetchStep::Connect;

FetchStep lastConnectStep(void) { return last_step; }
void setLastConnectStep(FetchStep step) { last_step = step; }

// Of the last failed handshake
static TlsProgress last_tls = {};
static uint32_t last_free_heap = 0;
static uint32_t last_largest_block = 0;

void readTlsFailure(FetchAttempt &failure) {
  if (!last_tls.known) return;
  failure.tls = last_tls;
  failure.free_heap = last_free_heap;
  failure.largest_block = last_largest_block;
}

#if ESP_ARDUINO_VERSION_MAJOR >= 3
namespace {

// Counted by the two functions below, which otherwise are what the core uses
TlsProgress counting = {};
uint32_t handshake_started_ms = 0;

int countingSend(void *socket, const unsigned char *data, size_t size) {
  const int sent = mbedtls_net_send(socket, data, size);
  if (sent > 0) counting.sent += sent;
  return sent;
}

int countingReceive(void *socket, unsigned char *data, size_t size) {
  const int received = mbedtls_net_recv(socket, data, size);
  if (received > 0) {
    counting.received += received;
    counting.last_read_ms = millis() - handshake_started_ms;
  }
  return received;
}

struct TcpQuery {
  int socket;
  TlsProgress *progress;
};

// Runs where lwIP may be read: its connections change or go away under any other task
esp_err_t readTcp(void *context) {
  const TcpQuery &query = *(const TcpQuery *)context;
  const struct lwip_sock *sock = lwip_socket_dbg_get_socket(query.socket);
  if (!sock || !sock->conn || NETCONNTYPE_GROUP(netconn_type(sock->conn)) != NETCONN_TCP) return ESP_FAIL;
  const struct tcp_pcb *pcb = sock->conn->pcb.tcp;
  if (!pcb) return ESP_FAIL; // reset, or given up on
  query.progress->unacked = pcb->snd_lbb - pcb->lastack;
  query.progress->retransmits = pcb->nrtx;
#if TCP_QUEUE_OOSEQ
  query.progress->gap = pcb->ooseq != nullptr;
#endif
  return ESP_OK;
}

} // namespace

void StagedWiFiClientSecure::recordFailure() {
  last_free_heap = ESP.getFreeHeap();
  last_largest_block = ESP.getMaxAllocHeap();
  counting.state = (uint8_t)sslclient->ssl_ctx.MBEDTLS_PRIVATE(state);
  if (sslclient->socket >= 0) {
    TcpQuery query = {sslclient->socket, &counting};
    counting.tcp_known = esp_netif_tcpip_exec(readTcp, &query) == ESP_OK;
    int unread = 0;
    if (lwip_ioctl(sslclient->socket, FIONREAD, &unread) == 0 && unread > 0) counting.unread = unread;
  }
  counting.known = true;
  last_tls = counting;
}

void StagedWiFiClientSecure::stop() {
  if (_handshaking) {
    _handshaking = false;
    recordFailure();
  }
  WiFiClientSecure::stop();
}

int StagedWiFiClientSecure::connect(IPAddress ip, uint16_t port) { return connectStaged(ip, port, nullptr); }

int StagedWiFiClientSecure::connect(const char *host, uint16_t port) {
  setLastConnectStep(FetchStep::Dns);
  IPAddress address;
  if (!WiFi.hostByName(host, address)) return 0;
  return connectStaged(address, port, host);
}

int StagedWiFiClientSecure::connectStaged(IPAddress ip, uint16_t port, const char *host) {
  setLastConnectStep(FetchStep::Tcp);
  setPlainStart(); // connect() then stops after TCP and startTLS() does the handshake
  if (!WiFiClientSecure::connect(ip, port, host, nullptr, nullptr, nullptr)) return 0;
  setLastConnectStep(FetchStep::Tls);

  last_tls = {};
  counting = {};
  handshake_started_ms = millis();
  mbedtls_ssl_set_bio(&sslclient->ssl_ctx, &sslclient->socket, countingSend, countingReceive, nullptr);
  _handshaking = true;
  const int secured = startTLS();
  _handshaking = false;
  if (!secured) return 0;
  mbedtls_ssl_set_bio(&sslclient->ssl_ctx, &sslclient->socket, mbedtls_net_send, mbedtls_net_recv, nullptr);
  setLastConnectStep(FetchStep::Connect);
  return 1;
}
#endif
