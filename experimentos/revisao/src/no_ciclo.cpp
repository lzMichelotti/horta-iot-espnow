// Nó experimental (revisão ERRC): um ciclo por despertar do deep sleep, sem
// sensores (a leitura custa o mesmo em qualquer rádio: docs/energia.md), com o
// PacoteAssinado real de 42 B (chave de teste). NÃO é o firmware de produção.
//
// Modos (-D, um por env do platformio.ini):
//   MODO_ESPNOW        como a produção: ESP-NOW 1 Mbps + confirmação (A2)
//   MODO_ESPNOW_LR     ESP-NOW no modo Long Range, para o MAC STA do coordenador (A4)
//   MODO_WIFI_DHCP     Wi-Fi "comum": busca, WPA2, DHCP, UDP (A2, W1)
//   MODO_WIFI_RAPIDO   canal + BSSID + IP fixos, UDP (A2, W2)
//   MODO_WIFI_PMK      W2 com a PMK pré-calculada (sem o PBKDF2 no nó) (A2, W2b)
//   MODO_WIFI_HTTP     W2 + HTTP POST (A2, W3)
//   MODO_BLE_26        anúncio BLE não conectável, 26 B sem assinatura (A3)
//   MODO_BLE_42        anúncio + scan response, 42 B assinados (A3)
//   MODO_ESCUTA_ESPNOW escuta ESCUTA_MS o sinal da mula por ESP-NOW (A5b)
//   MODO_ESCUTA_BLE    escuta ESCUTA_MS o sinal da mula por BLE (A5b)
//
// Linha por ciclo (tempos em µs desde o início do setup, esp_timer):
// [CICLO] modo,seq,ok,ligar_us,assoc_us,ip_us,enviar_us,resp_us,desligar_us,fim_us,extra1,extra2
#include <Arduino.h>
#include <esp_sleep.h>
#include <esp_timer.h>

#include "rev.h"

#if defined(MODO_ESPNOW) || defined(MODO_ESPNOW_LR) || defined(MODO_ESCUTA_ESPNOW)
#define USA_ESPNOW
#include <WiFi.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include <freertos/queue.h>
#elif defined(MODO_WIFI_DHCP) || defined(MODO_WIFI_RAPIDO) || defined(MODO_WIFI_PMK) || defined(MODO_WIFI_HTTP)
#define USA_WIFI
#include <HTTPClient.h>
#include <WiFi.h>
#include <WiFiUdp.h>
#include <esp_wifi.h>
#elif defined(MODO_BLE_26) || defined(MODO_BLE_42) || defined(MODO_ESCUTA_BLE)
#define USA_BLE
#include "hci.h"
#endif

#ifndef PERIODO_MS
#define PERIODO_MS 5000
#endif
#ifndef ANUNCIO_MS
#define ANUNCIO_MS 100
#endif
#ifndef ESCUTA_MS
#define ESCUTA_MS 50
#endif
#ifndef PRAZO_MS
#define PRAZO_MS 3000  // prazo máximo acordado da produção (no_sensor/src/config.h)
#endif

namespace {

RTC_DATA_ATTR uint32_t seq = 0;
constexpr uint16_t BOOT = 1;

struct Ciclo {
  bool ok = false;
  int64_t ligar = -1, assoc = -1, ip = -1, enviar = -1, resp = -1, desligar = -1;
  int32_t extra1 = 0, extra2 = 0;
};

#if defined(USA_ESPNOW)
// ---------------------------------------------------------------- ESP-NOW
#if defined(MODO_ESPNOW_LR)
const char* MODO = "espnow_lr";
const uint8_t* DESTINO = rev::MAC_COORD_STA;
#elif defined(MODO_ESCUTA_ESPNOW)
const char* MODO = "escuta_espnow";
const uint8_t* DESTINO = rev::MAC_COORD_AP;
#else
const char* MODO = "espnow";
const uint8_t* DESTINO = rev::MAC_COORD_AP;
#endif
QueueHandle_t filaAck, filaResp;
volatile int64_t instanteMula = -1;

void aoEnviar(const esp_now_send_info_t*, esp_now_send_status_t s) { xQueueOverwrite(filaAck, &s); }
void aoReceber(const esp_now_recv_info_t* info, const uint8_t* d, int n) {
  if (n == sizeof(rev::SINAL_MULA) && memcmp(d, rev::SINAL_MULA, n) == 0) {
    if (instanteMula < 0) instanteMula = esp_timer_get_time();
    return;
  }
  if (n == 25) {
    uint8_t buf[25];
    memcpy(buf, d, 25);
    xQueueOverwrite(filaResp, buf);
  }
}

bool ligar(Ciclo& c) {
  filaAck = xQueueCreate(1, sizeof(esp_now_send_status_t));
  filaResp = xQueueCreate(1, 25);
  WiFi.persistent(false);
  if (!WiFi.mode(WIFI_STA)) return false;
#if defined(MODO_ESPNOW_LR)
  // "Call esp_wifi_set_protocol(ifx, WIFI_PROTOCOL_LR)" (ESP-IDF v5.5, Wi-Fi Driver, LR)
  c.extra1 = esp_wifi_set_protocol(WIFI_IF_STA, WIFI_PROTOCOL_11B | WIFI_PROTOCOL_11G | WIFI_PROTOCOL_11N | WIFI_PROTOCOL_LR);
#endif
  if (WiFi.setChannel(rev::CANAL) != ESP_OK) return false;
  if (esp_now_init() != ESP_OK) return false;
  esp_now_register_send_cb(aoEnviar);
  esp_now_register_recv_cb(aoReceber);
  esp_now_peer_info_t peer{};
  memcpy(peer.peer_addr, DESTINO, 6);
  peer.channel = rev::CANAL;
  peer.ifidx = WIFI_IF_STA;
  if (esp_now_add_peer(&peer) != ESP_OK) return false;
#if defined(MODO_ESPNOW_LR)
  esp_now_rate_config_t taxa{};
  taxa.phymode = WIFI_PHY_MODE_LR;
  taxa.rate = LR_TAXA;  // WIFI_PHY_RATE_LORA_250K ou _500K
  c.extra2 = esp_now_set_peer_rate_config(DESTINO, &taxa);
#endif
  return true;
}

void enviar(const uint8_t* p, size_t n, Ciclo& c) {
#if defined(MODO_ESCUTA_ESPNOW)
  // A5b: só escuta o canal por ESCUTA_MS; extra1 = viu a mula; extra2 = ms até ver
  int64_t t0 = esp_timer_get_time();
  delay(ESCUTA_MS);
  c.extra1 = instanteMula >= 0;
  c.extra2 = instanteMula >= 0 ? static_cast<int32_t>((instanteMula - t0) / 1000) : -1;
  c.ok = c.extra1;
  (void)p, (void)n;
#else
  int64_t t0 = esp_timer_get_time();
  if (esp_now_send(DESTINO, p, n) != ESP_OK) return;
  esp_now_send_status_t s;
  if (xQueueReceive(filaAck, &s, pdMS_TO_TICKS(100)) == pdTRUE) c.enviar = esp_timer_get_time() - t0;
  if (c.enviar < 0 || s != ESP_NOW_SEND_SUCCESS) return;
  uint8_t r[25];
  if (xQueueReceive(filaResp, r, pdMS_TO_TICKS(30)) == pdTRUE && rev::validarConfirmacao(r, 25, BOOT, seq)) {
    c.resp = esp_timer_get_time() - t0;
    c.ok = true;
  }
#endif
}

void desligar() { esp_wifi_stop(); }

#elif defined(USA_WIFI)
// ---------------------------------------------------------------- Wi-Fi com associação
#if defined(MODO_WIFI_DHCP)
const char* MODO = "wifi_dhcp";
#elif defined(MODO_WIFI_RAPIDO)
const char* MODO = "wifi_rapido";
#elif defined(MODO_WIFI_PMK)
const char* MODO = "wifi_pmk";
#else
const char* MODO = "wifi_http";
#endif
// PMK = PBKDF2-HMAC-SHA1(senha, SSID, 4096, 32) da rede de TESTE (IEEE 802.11i).
// Passada como "senha" de 64 dígitos hexadecimais, o driver a usa direto.
const char* PMK_HEX = "3c3fcda1ffba6c0ed61a03387207b4d8094ffe78bf172ebaae51dfff1b8148fd";
volatile int64_t tAssoc = -1, tIp = -1;
int64_t tInicio = 0;

bool ligar(Ciclo& c) {
  WiFi.persistent(false);
  WiFi.onEvent([](WiFiEvent_t e, WiFiEventInfo_t) {
    if (e == ARDUINO_EVENT_WIFI_STA_CONNECTED && tAssoc < 0) tAssoc = esp_timer_get_time();
    if (e == ARDUINO_EVENT_WIFI_STA_GOT_IP && tIp < 0) tIp = esp_timer_get_time();
  });
  tInicio = esp_timer_get_time();
  if (!WiFi.mode(WIFI_STA)) return false;
#if defined(MODO_WIFI_DHCP)
  WiFi.begin(rev::SSID, rev::SENHA);
#else
  IPAddress ip(rev::IP_NO[0], rev::IP_NO[1], rev::IP_NO[2], rev::IP_NO[3]);
  IPAddress gw(rev::IP_COORD[0], rev::IP_COORD[1], rev::IP_COORD[2], rev::IP_COORD[3]);
  WiFi.config(ip, gw, IPAddress(255, 255, 255, 0));
#if defined(MODO_WIFI_PMK)
  WiFi.begin(rev::SSID, PMK_HEX, rev::CANAL, rev::MAC_COORD_AP);
#else
  WiFi.begin(rev::SSID, rev::SENHA, rev::CANAL, rev::MAC_COORD_AP);
#endif
#endif
  while (WiFi.status() != WL_CONNECTED && esp_timer_get_time() < PRAZO_MS * 1000LL) delay(1);
  if (tAssoc >= 0) c.assoc = tAssoc - tInicio;
  if (tIp >= 0) c.ip = tIp - tInicio;
  return WiFi.status() == WL_CONNECTED;
}

int hexa(char x) { return x >= '0' && x <= '9' ? x - '0' : x >= 'a' && x <= 'f' ? x - 'a' + 10 : -1; }

void enviar(const uint8_t* p, size_t n, Ciclo& c) {
  int64_t t0 = esp_timer_get_time();
  IPAddress coord(rev::IP_COORD[0], rev::IP_COORD[1], rev::IP_COORD[2], rev::IP_COORD[3]);
#if defined(MODO_WIFI_HTTP)
  char corpo[85];
  for (size_t i = 0; i < n; i++) snprintf(&corpo[2 * i], 3, "%02x", p[i]);
  HTTPClient http;
  http.begin("http://192.168.4.1/leitura");
  http.setTimeout(1000);
  int codigo = http.POST(reinterpret_cast<uint8_t*>(corpo), 84);
  c.enviar = esp_timer_get_time() - t0;
  c.extra1 = codigo;
  if (codigo == 200) {
    String r = http.getString();
    uint8_t conf[25];
    bool ok = r.length() == 50;
    for (int i = 0; ok && i < 25; i++) {
      int a = hexa(r[2 * i]), b = hexa(r[2 * i + 1]);
      ok = a >= 0 && b >= 0;
      conf[i] = static_cast<uint8_t>(a << 4 | b);
    }
    if (ok && rev::validarConfirmacao(conf, 25, BOOT, seq)) {
      c.resp = esp_timer_get_time() - t0;
      c.ok = true;
    }
  }
  http.end();
#else
  WiFiUDP udp;
  udp.begin(rev::PORTA_UDP + 1);
  udp.beginPacket(coord, rev::PORTA_UDP);
  udp.write(p, n);
  bool saiu = udp.endPacket();
  c.enviar = esp_timer_get_time() - t0;
  c.extra1 = saiu;
  while (saiu && esp_timer_get_time() - t0 < 200000) {  // espera a confirmação por até 200 ms
    if (udp.parsePacket() == 25) {
      uint8_t conf[25];
      udp.read(conf, 25);
      if (rev::validarConfirmacao(conf, 25, BOOT, seq)) {
        c.resp = esp_timer_get_time() - t0;
        c.ok = true;
      }
      break;
    }
    delay(1);
  }
  udp.stop();
#endif
  c.extra2 = WiFi.RSSI();
}

void desligar() {
  esp_wifi_disconnect();
  esp_wifi_stop();
}

#elif defined(USA_BLE)
// ---------------------------------------------------------------- BLE (controlador, VHCI)
#if defined(MODO_BLE_26)
const char* MODO = "ble_26";
#elif defined(MODO_BLE_42)
const char* MODO = "ble_42";
#else
const char* MODO = "escuta_ble";
volatile int64_t instanteMula = -1;
void aoRelatar(uint8_t, const uint8_t*, const uint8_t* d, uint8_t n, int8_t) {
  for (uint8_t i = 0; i < n;) {
    uint8_t tam = d[i];
    if (tam == 0 || i + 1 + tam > n) return;
    if (tam >= 9 && d[i + 1] == 0xFF && d[i + 4] == rev::MARCA_BLE[0] && d[i + 6] == 'M' && d[i + 9] == 'A') {
      if (instanteMula < 0) instanteMula = esp_timer_get_time();
      return;
    }
    i += 1 + tam;
  }
}
#endif

uint8_t tipoAnuncio = 0;

bool ligar(Ciclo& c) {
#if defined(MODO_ESCUTA_BLE)
  return hci::iniciar(aoRelatar);
#else
  if (!hci::iniciar()) return false;
  // Intervalo 20 ms (0x20 × 0,625 ms), canais 37–39, sem Flags (não conectável).
  // Core 4.2 (Vol 6, Part B, 4.4.2.2): ADV_SCAN_IND/ADV_NONCONN_IND exigem
  // intervalo ≥ 100 ms; se o controlador recusar 20 ms, usa 100 ms (0xA0).
  tipoAnuncio = 0x03;  // ADV_NONCONN_IND
#if defined(MODO_BLE_42)
  tipoAnuncio = 0x02;  // ADV_SCAN_IND (com scan response)
#endif
  uint8_t p[15] = {0x20, 0x00, 0x20, 0x00, tipoAnuncio, 0, 0, 0, 0, 0, 0, 0, 0, 0x07, 0x00};
  c.extra2 = 20;
  if (hci::comando(hci::LE_SET_ADV_PARAM, p, sizeof(p)) != 0) {
    p[0] = p[2] = 0xA0;
    c.extra2 = 100;
    if (hci::comando(hci::LE_SET_ADV_PARAM, p, sizeof(p)) != 0) return false;
  }
  return true;
#endif
}

void enviar(const uint8_t* pac, size_t n, Ciclo& c) {
#if defined(MODO_ESCUTA_BLE)
  // Varredura passiva contínua (intervalo = janela = 10 ms) por ESCUTA_MS
  uint8_t sp[7] = {0x00, 0x10, 0x00, 0x10, 0x00, 0x00, 0x00};
  hci::comando(hci::LE_SET_SCAN_PARAM, sp, sizeof(sp));
  uint8_t e[2] = {1, 0};
  int64_t t0 = esp_timer_get_time();
  hci::comando(hci::LE_SET_SCAN_ENABLE, e, 2);
  delay(ESCUTA_MS);
  e[0] = 0;
  hci::comando(hci::LE_SET_SCAN_ENABLE, e, 2);
  c.extra1 = instanteMula >= 0;
  c.extra2 = instanteMula >= 0 ? static_cast<int32_t>((instanteMula - t0) / 1000) : -1;
  c.ok = c.extra1;
  (void)pac, (void)n;
#else
  uint8_t ad[32] = {0};
#if defined(MODO_BLE_26)
  // [29][FF][FF FF][26 B do PacoteLeitura, sem assinatura]
  ad[0] = 30;
  ad[1] = 29;
  ad[2] = 0xFF;
  ad[3] = 0xFF;
  ad[4] = 0xFF;
  memcpy(&ad[5], pac, 26);
  uint8_t st = hci::comando(hci::LE_SET_ADV_DATA, ad, 32);
#else
  // Anúncio: ["HR"][1][parte 1: 24 B]; scan response: ["HR"][2][parte 2: 18 B]
  ad[0] = 31;
  ad[1] = 30;
  ad[2] = 0xFF;
  ad[3] = 0xFF;
  ad[4] = 0xFF;
  ad[5] = rev::MARCA_BLE[0];
  ad[6] = rev::MARCA_BLE[1];
  ad[7] = 1;
  memcpy(&ad[8], pac, 24);
  uint8_t sr[32] = {0};
  sr[0] = 25;
  sr[1] = 24;
  sr[2] = 0xFF;
  sr[3] = 0xFF;
  sr[4] = 0xFF;
  sr[5] = rev::MARCA_BLE[0];
  sr[6] = rev::MARCA_BLE[1];
  sr[7] = 2;
  memcpy(&sr[8], &pac[24], 18);
  uint8_t st = hci::comando(hci::LE_SET_ADV_DATA, ad, 32) | hci::comando(hci::LE_SET_SCAN_RSP_DATA, sr, 32);
#endif
  uint8_t um = 1, zero = 0;
  int64_t t0 = esp_timer_get_time();
  st |= hci::comando(hci::LE_SET_ADV_ENABLE, &um, 1);
  delay(ANUNCIO_MS);
  hci::comando(hci::LE_SET_ADV_ENABLE, &zero, 1);
  c.enviar = esp_timer_get_time() - t0;
  c.extra1 = st;  // 0 = comandos aceitos; o anúncio não tem confirmação de entrega
  c.ok = st == 0;
  (void)n;
#endif
}

void desligar() { hci::desligar(); }

// Uma vez: o controlador aceita mais de 31 B de dados de anúncio? (Core 4.2,
// Vol 2, Part E, 7.8.7: Advertising_Data_Length 0–31)
void testarLimite() {
  if (!hci::iniciar()) return;
  uint8_t ad[44] = {42};
  uint8_t st = hci::comando(hci::LE_SET_ADV_DATA, ad, 43);
  Serial.printf("[BLE] LE_Set_Advertising_Data com 42 B: status HCI 0x%02x\n", st);
  hci::desligar();
}
#endif

}  // namespace

void setup() {
  int64_t inicio = esp_timer_get_time();
  Serial.begin(115200);
  Ciclo c;
  uint8_t pac[42];
  rev::montar(BOOT, seq, pac);

#if defined(USA_BLE) && !defined(MODO_ESCUTA_BLE)
  if (esp_reset_reason() != ESP_RST_DEEPSLEEP) testarLimite();
#endif

  int64_t t = esp_timer_get_time();
  bool ligado = ligar(c);
  c.ligar = esp_timer_get_time() - t;
  if (ligado) enviar(pac, sizeof(pac), c);
  t = esp_timer_get_time();
  desligar();
  c.desligar = esp_timer_get_time() - t;
  int64_t fim = esp_timer_get_time();

  Serial.printf("[CICLO] %s,%lu,%u,%lld,%lld,%lld,%lld,%lld,%lld,%lld,%ld,%ld\n", MODO, (unsigned long)seq, c.ok,
                c.ligar, c.assoc, c.ip, c.enviar, c.resp, c.desligar, fim, (long)c.extra1, (long)c.extra2);
  (void)inicio;
  seq++;
  Serial.flush();
  int64_t ativo = esp_timer_get_time();
  esp_sleep_enable_timer_wakeup((uint64_t)PERIODO_MS * 1000 - (ativo < PERIODO_MS * 1000LL ? ativo : 0));
  esp_deep_sleep_start();
}

void loop() {}
