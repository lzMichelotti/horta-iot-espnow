// A6: coordenador experimental com servidor HTTPS (esp_https_server, ESP-IDF
// v5.5) na porta 443 e HTTP (WebServer do Arduino) na 80, no SoftAP, com a
// recepção ESP-NOW e a confirmação assinada da produção (rev.h). Mede a
// memória livre (heap) antes/depois de cada parte e o mínimo durante os testes.
//   CERT_RSA: certificado RSA 2048 (padrão: ECDSA P-256)
//   SO_HTTP: sem o servidor HTTPS (linha de base de memória)
//   REDE_WPA3=1: SoftAP só WPA3-SAE; REDE_WPA3=2: transição WPA2/WPA3
// Certificados de teste: gerar_certificados.sh (rascunho/, fora do Git).
// NÃO é firmware de produção.
#include <Arduino.h>
#include <WebServer.h>
#include <WiFi.h>
#include <esp_https_server.h>
#include <esp_now.h>
#include <esp_timer.h>
#include <esp_wifi.h>
#include <freertos/queue.h>

#include "rev.h"

#ifdef CERT_RSA
extern const uint8_t cert_ini[] asm("_binary_rascunho_cert_rsa_pem_start");
extern const uint8_t cert_fim[] asm("_binary_rascunho_cert_rsa_pem_end");
extern const uint8_t chave_ini[] asm("_binary_rascunho_chave_rsa_pem_start");
extern const uint8_t chave_fim[] asm("_binary_rascunho_chave_rsa_pem_end");
#else
extern const uint8_t cert_ini[] asm("_binary_rascunho_cert_ec_pem_start");
extern const uint8_t cert_fim[] asm("_binary_rascunho_cert_ec_pem_end");
extern const uint8_t chave_ini[] asm("_binary_rascunho_chave_ec_pem_start");
extern const uint8_t chave_fim[] asm("_binary_rascunho_chave_ec_pem_end");
#endif

namespace {

struct Quadro {
  uint8_t origem[6];
  uint8_t tamanho;
  uint8_t dados[64];
};
QueueHandle_t fila;
uint32_t validas = 0, invalidas = 0, confs = 0, httpsPedidos = 0, httpPedidos = 0, conexoesTls = 0;

void aoReceber(const esp_now_recv_info_t* info, const uint8_t* d, int n) {
  if (n <= 0 || n > 64) return;
  Quadro q;
  memcpy(q.origem, info->src_addr, 6);
  q.tamanho = n;
  memcpy(q.dados, d, n);
  xQueueSend(fila, &q, 0);
}

const char* JSON = "{\"coordenador\":\"exp\",\"versao_api\":1}";

esp_err_t statusHttps(httpd_req_t* r) {
  httpsPedidos++;
  httpd_resp_set_type(r, "application/json");
  return httpd_resp_sendstr(r, JSON);
}

void aoEventoHttps(void*, esp_event_base_t, int32_t id, void*) {
  if (id == HTTPS_SERVER_EVENT_ON_CONNECTED) conexoesTls++;
}

WebServer servidor(80);
size_t heapInicial = 0;

void estatistica() {
  Serial.printf("[EST] validas=%lu invalidas=%lu conf=%lu https=%lu tls=%lu http=%lu clientes=%u heap=%lu heap_min=%lu "
                "maior_bloco=%lu\n",
                (unsigned long)validas, (unsigned long)invalidas, (unsigned long)confs, (unsigned long)httpsPedidos,
                (unsigned long)conexoesTls, (unsigned long)httpPedidos, WiFi.softAPgetStationNum(),
                (unsigned long)ESP.getFreeHeap(), (unsigned long)ESP.getMinFreeHeap(),
                (unsigned long)ESP.getMaxAllocHeap());
}

}  // namespace

void setup() {
  Serial.begin(115200);
  delay(200);
  fila = xQueueCreate(16, sizeof(Quadro));
  heapInicial = ESP.getFreeHeap();
  Serial.printf("\n[BOOT] coord_https heap=%lu\n", (unsigned long)heapInicial);

  WiFi.persistent(false);
  WiFi.mode(WIFI_AP);
#if REDE_WPA3 == 1
  wifi_auth_mode_t auth = WIFI_AUTH_WPA3_PSK;
#elif REDE_WPA3 == 2
  wifi_auth_mode_t auth = WIFI_AUTH_WPA2_WPA3_PSK;
#else
  wifi_auth_mode_t auth = WIFI_AUTH_WPA2_PSK;
#endif
  bool ap = WiFi.softAP(rev::SSID, rev::SENHA, rev::CANAL, 0, 4, false, auth);
  wifi_config_t cfg{};
  esp_wifi_get_config(WIFI_IF_AP, &cfg);
  Serial.printf("[WIFI] softAP=%d authmode=%d (3=WPA2_PSK, 6=WPA3_PSK, 7=WPA2_WPA3_PSK) pmf_req=%d heap=%lu\n", ap,
                cfg.ap.authmode, cfg.ap.pmf_cfg.required, (unsigned long)ESP.getFreeHeap());

  esp_now_init();
  esp_now_register_recv_cb(aoReceber);
  servidor.on("/status", HTTP_GET, [] {
    httpPedidos++;
    servidor.send(200, "application/json", JSON);
  });
  servidor.begin();
  size_t antesHttps = ESP.getFreeHeap();
  Serial.printf("[HTTP] servidor na porta 80; heap=%lu\n", (unsigned long)antesHttps);

#ifndef SO_HTTP
  esp_event_handler_register(ESP_HTTPS_SERVER_EVENT, ESP_EVENT_ANY_ID, aoEventoHttps, nullptr);
  httpd_ssl_config_t conf = HTTPD_SSL_CONFIG_DEFAULT();
  conf.servercert = cert_ini;
  conf.servercert_len = cert_fim - cert_ini;
  conf.prvtkey_pem = chave_ini;
  conf.prvtkey_len = chave_fim - chave_ini;
  conf.httpd.max_open_sockets = 3;
  httpd_handle_t h = nullptr;
  int64_t t0 = esp_timer_get_time();
  esp_err_t e = httpd_ssl_start(&h, &conf);
  int64_t dt = esp_timer_get_time() - t0;
  httpd_uri_t u{};
  u.uri = "/status";
  u.method = HTTP_GET;
  u.handler = statusHttps;
  if (e == ESP_OK) httpd_register_uri_handler(h, &u);
  Serial.printf("[HTTPS] httpd_ssl_start=%s em %lld us; cert=%s; heap antes=%lu depois=%lu (custo %ld B)\n",
                esp_err_to_name(e), dt,
#ifdef CERT_RSA
                "RSA-2048",
#else
                "ECDSA-P256",
#endif
                (unsigned long)antesHttps, (unsigned long)ESP.getFreeHeap(),
                (long)antesHttps - (long)ESP.getFreeHeap());
#endif
  Serial.println("[PRONTO]");
}

void loop() {
  Quadro q;
  while (xQueueReceive(fila, &q, 0) == pdTRUE) {
    protocolo::PacoteLeitura p{};
    if (q.tamanho == 42 && rev::validar(q.dados, 42, p)) {
      validas++;
      if (!esp_now_is_peer_exist(q.origem)) {
        esp_now_peer_info_t peer{};
        memcpy(peer.peer_addr, q.origem, 6);
        peer.channel = rev::CANAL;
        peer.ifidx = WIFI_IF_AP;
        esp_now_add_peer(&peer);
      }
      uint8_t c[25];
      rev::confirmar(p.boot, p.seq, c);
      if (esp_now_send(q.origem, c, 25) == ESP_OK) confs++;
    } else {
      invalidas++;
    }
  }
  servidor.handleClient();
  static uint32_t ultimo = 0;
  if (millis() - ultimo >= ESTATISTICA_MS) {
    ultimo = millis();
    estatistica();
  }
  delay(1);
}
