// A4 (campo): teste de alcance. O nó fica acordado (alimentado por power bank);
// a cada aperto do botão BOOT (GPIO0) — ou do comando "ponto" na serial — ele
// mede um ponto novo:
//   modo 1: 30 envios ESP-NOW a 1 Mbps (padrão da produção) para o MAC AP
//   modo 2: 30 envios ESP-NOW Long Range 250 kbps para o MAC STA (env exp_coord_alcance)
//   modo 3: 30 envios ESP-NOW Long Range 500 kbps
//   modo 4: 30 anúncios BLE (26 B, 100 ms cada), depois de pedir por LR a janela BLE à COORD
// Conta ACK MAC e confirmações assinadas (o lado da COORD conta a entrega e o
// RSSI por ponto e guarda na NVS dela). O LED azul mostra a entrega do modo 1 e
// do modo 2: 3 piscadas = ≥ 90 %, 2 = 50–89 %, 1 = 1–49 %, aceso 2 s = 0.
// Comandos: "ponto" (mede), "pontos" (tabela guardada), "zerar".
// NÃO é firmware de produção.
#include <Arduino.h>
#include <Preferences.h>
#include <WiFi.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include <freertos/queue.h>

#include "hci.h"
#include "rev.h"

namespace {

constexpr int ENVIOS = 30, INTERVALO_MS = 100, MAX_PONTOS = 40;
constexpr uint8_t PINO_BOTAO = 0;
#ifdef LED_BUILTIN
constexpr uint8_t PINO_LED = LED_BUILTIN;
#else
constexpr uint8_t PINO_LED = 2;
#endif

struct Resultado {
  uint8_t ack[3], conf[3];
  int8_t rssiConf[3];  // RSSI médio das confirmações recebidas pelo nó
};
Resultado resultados[MAX_PONTOS];
Preferences nvs;
uint16_t ponto = 0;

QueueHandle_t filaAck, filaResp;
volatile int8_t rssiResp = 0;
void aoEnviar(const esp_now_send_info_t*, esp_now_send_status_t s) { xQueueOverwrite(filaAck, &s); }
void aoReceber(const esp_now_recv_info_t* info, const uint8_t* d, int n) {
  if (n != 25) return;
  uint8_t b[26];
  memcpy(b, d, 25);
  b[25] = static_cast<uint8_t>(info->rx_ctrl->rssi);
  xQueueOverwrite(filaResp, b);
}

void ligarWifi() {
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  esp_wifi_set_protocol(WIFI_IF_STA, WIFI_PROTOCOL_11B | WIFI_PROTOCOL_11G | WIFI_PROTOCOL_11N | WIFI_PROTOCOL_LR);
  WiFi.setChannel(rev::CANAL);
  esp_now_init();
  esp_now_register_send_cb(aoEnviar);
  esp_now_register_recv_cb(aoReceber);
  for (const uint8_t* mac : {rev::MAC_COORD_AP, rev::MAC_COORD_STA}) {
    esp_now_peer_info_t peer{};
    memcpy(peer.peer_addr, mac, 6);
    peer.channel = rev::CANAL;
    peer.ifidx = WIFI_IF_STA;
    esp_now_add_peer(&peer);
  }
  esp_now_rate_config_t taxa{};
  taxa.phymode = WIFI_PHY_MODE_11B;
  taxa.rate = WIFI_PHY_RATE_1M_L;
  esp_now_set_peer_rate_config(rev::MAC_COORD_AP, &taxa);
  int8_t pot = 0;
  esp_wifi_get_max_tx_power(&pot);
  Serial.printf("[ALCANCE] potencia maxima de TX: %d (0,25 dBm) = %.2f dBm\n", pot, pot * 0.25);
}

void taxaLr(wifi_phy_rate_t r) {
  esp_now_rate_config_t taxa{};
  taxa.phymode = WIFI_PHY_MODE_LR;
  taxa.rate = r;
  esp_now_set_peer_rate_config(rev::MAC_COORD_STA, &taxa);
}

uint32_t seq = 0;

void rajadaEspnow(uint8_t modo, const uint8_t* destino, Resultado& r) {
  int ack = 0, conf = 0, somaRssi = 0;
  for (int i = 0; i < ENVIOS; i++) {
    uint8_t p[42];
    rev::montar(3, seq, p, ponto, modo);
    xQueueReset(filaAck);
    xQueueReset(filaResp);
    esp_now_send(destino, p, sizeof(p));
    esp_now_send_status_t s;
    if (xQueueReceive(filaAck, &s, pdMS_TO_TICKS(150)) == pdTRUE && s == ESP_NOW_SEND_SUCCESS) {
      ack++;
      uint8_t b[26];
      if (xQueueReceive(filaResp, b, pdMS_TO_TICKS(60)) == pdTRUE && rev::validarConfirmacao(b, 25, 3, seq)) {
        conf++;
        somaRssi += static_cast<int8_t>(b[25]);
      }
    }
    seq++;
    delay(INTERVALO_MS);
  }
  r.ack[modo - 1] = ack;
  r.conf[modo - 1] = conf;
  r.rssiConf[modo - 1] = conf ? somaRssi / conf : 0;
  Serial.printf("[ALCANCE] ponto=%u modo=%u ack=%d/%d conf=%d rssi_conf=%d\n", ponto, modo, ack, ENVIOS, conf,
                r.rssiConf[modo - 1]);
}

void rajadaBle() {
  // Pede à COORD (por LR, o modo de maior alcance) que abra a varredura BLE por 8 s
  uint8_t pedido[4] = {'B', 'L', static_cast<uint8_t>(ponto & 0xFF), static_cast<uint8_t>(ponto >> 8)};
  for (int i = 0; i < 3; i++) {
    esp_now_send(rev::MAC_COORD_STA, pedido, sizeof(pedido));
    delay(30);
  }
  esp_wifi_stop();
  delay(200);
  if (!hci::iniciar()) {
    Serial.println("[ALCANCE] BLE nao iniciou");
    return;
  }
  uint8_t pa[15] = {0x20, 0x00, 0x20, 0x00, 0x03, 0, 0, 0, 0, 0, 0, 0, 0, 0x07, 0x00};
  if (hci::comando(hci::LE_SET_ADV_PARAM, pa, sizeof(pa)) != 0) {
    pa[0] = pa[2] = 0xA0;
    hci::comando(hci::LE_SET_ADV_PARAM, pa, sizeof(pa));
  }
  for (int i = 0; i < ENVIOS; i++) {
    uint8_t p[42];
    rev::montar(3, seq++, p, ponto, 4);
    uint8_t ad[32] = {30, 29, 0xFF, 0xFF, 0xFF};
    memcpy(&ad[5], p, 26);
    uint8_t um = 1, zero = 0;
    hci::comando(hci::LE_SET_ADV_DATA, ad, 32);
    hci::comando(hci::LE_SET_ADV_ENABLE, &um, 1);
    delay(100);
    hci::comando(hci::LE_SET_ADV_ENABLE, &zero, 1);
  }
  hci::desligar();
  Serial.printf("[ALCANCE] ponto=%u modo=4 anuncios=%d (entrega contada na COORD)\n", ponto, ENVIOS);
  esp_wifi_start();
  WiFi.setChannel(rev::CANAL);
}

void piscar(uint8_t entregues) {
  int n = entregues * 100 >= 90 * ENVIOS ? 3 : entregues * 100 >= 50 * ENVIOS ? 2 : entregues ? 1 : 0;
  if (n == 0) {
    digitalWrite(PINO_LED, HIGH);
    delay(2000);
    digitalWrite(PINO_LED, LOW);
  }
  for (int i = 0; i < n; i++) {
    digitalWrite(PINO_LED, HIGH);
    delay(250);
    digitalWrite(PINO_LED, LOW);
    delay(250);
  }
  delay(1000);
}

void medirPonto() {
  ponto++;
  if (ponto >= MAX_PONTOS) ponto = MAX_PONTOS - 1;
  nvs.putUShort("ponto", ponto);
  digitalWrite(PINO_LED, HIGH);  // aceso = medindo
  Resultado& r = resultados[ponto];
  rajadaEspnow(1, rev::MAC_COORD_AP, r);
  taxaLr(WIFI_PHY_RATE_LORA_250K);
  rajadaEspnow(2, rev::MAC_COORD_STA, r);
  taxaLr(WIFI_PHY_RATE_LORA_500K);
  rajadaEspnow(3, rev::MAC_COORD_STA, r);
  rajadaBle();
  nvs.putBytes("res", resultados, sizeof(resultados));
  digitalWrite(PINO_LED, LOW);
  delay(1000);
  piscar(r.conf[0]);  // ESP-NOW 1 Mbps
  piscar(r.conf[1]);  // LR 250 kbps
}

void imprimir() {
  Serial.println("[PONTOS_NO] ponto,modo,ack,conf,rssi_conf");
  for (int p = 1; p < MAX_PONTOS; p++)
    for (int m = 0; m < 3; m++)
      if (resultados[p].ack[m] || resultados[p].conf[m] || p <= ponto)
        Serial.printf("[PONTOS_NO] %d,%d,%u,%u,%d\n", p, m + 1, resultados[p].ack[m], resultados[p].conf[m],
                      resultados[p].rssiConf[m]);
}

}  // namespace

void setup() {
  Serial.begin(115200);
  pinMode(PINO_LED, OUTPUT);
  pinMode(PINO_BOTAO, INPUT_PULLUP);
  filaAck = xQueueCreate(1, sizeof(esp_now_send_status_t));
  filaResp = xQueueCreate(1, 26);
  nvs.begin("alcance", false);
  ponto = nvs.getUShort("ponto", 0);
  if (nvs.getBytesLength("res") == sizeof(resultados)) nvs.getBytes("res", resultados, sizeof(resultados));
  ligarWifi();
  Serial.printf("[ALCANCE] pronto; ultimo ponto medido = %u. Aperte BOOT ou envie 'ponto'.\n", ponto);
  // 2 piscadas curtas: pronto
  for (int i = 0; i < 2; i++) {
    digitalWrite(PINO_LED, HIGH);
    delay(100);
    digitalWrite(PINO_LED, LOW);
    delay(100);
  }
}

void loop() {
  if (digitalRead(PINO_BOTAO) == LOW) {
    delay(50);
    if (digitalRead(PINO_BOTAO) == LOW) {
      while (digitalRead(PINO_BOTAO) == LOW) delay(10);
      medirPonto();
    }
  }
  if (Serial.available()) {
    String c = Serial.readStringUntil('\n');
    c.trim();
    if (c == "ponto") medirPonto();
    else if (c == "pontos") imprimir();
    else if (c == "zerar") {
      memset(resultados, 0, sizeof(resultados));
      ponto = 0;
      nvs.putUShort("ponto", 0);
      nvs.putBytes("res", resultados, sizeof(resultados));
      Serial.println("[ALCANCE] zerado");
    }
  }
  delay(10);
}
