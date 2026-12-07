// A5a: quanto tempo de contato uma mula de dados precisa para esvaziar a fila
// cheia do nó (256 leituras, no_sensor/src/config.h). O nó espera o sinal da
// mula (ESP-NOW de difusão "MULA", env exp_mula) e então envia as 256 leituras
// assinadas (42 B cada, assinadas no envio como na produção), em 4 modos:
//   1 = 1 leitura por quadro, espera o ACK MAC de cada (como o reenvio da produção)
//   2 = idem + espera a confirmação assinada de cada leitura (estrito)
//   3 = 5 leituras por quadro (210 B, cabe no ESP-NOW v1.0: 250 B)
//   4 = 34 leituras por quadro (1428 B, ESP-NOW v2.0: até 1470 B)
// Cada modo 5 vezes. NÃO é firmware de produção.
// Linha: [DRENO] modo,repeticao,leituras,quadros,falhas_ack,confirmadas,tempo_us,leituras_por_s
#include <Arduino.h>
#include <WiFi.h>
#include <esp_now.h>
#include <esp_timer.h>
#include <esp_wifi.h>
#include <freertos/queue.h>

#include "rev.h"

namespace {

constexpr int FILA = 256, REPETICOES = 5;
QueueHandle_t filaAck, filaResp;
volatile int64_t viuMula = -1;
uint32_t seqGlobal = 0;

void aoEnviar(const esp_now_send_info_t*, esp_now_send_status_t s) { xQueueOverwrite(filaAck, &s); }
void aoReceber(const esp_now_recv_info_t*, const uint8_t* d, int n) {
  if (n == 4 && memcmp(d, rev::SINAL_MULA, 4) == 0) {
    if (viuMula < 0) viuMula = esp_timer_get_time();
  } else if (n == 25) {
    uint8_t b[25];
    memcpy(b, d, 25);
    xQueueSend(filaResp, b, 0);
  }
}

bool enviarQuadro(const uint8_t* d, size_t n) {
  xQueueReset(filaAck);
  if (esp_now_send(rev::MAC_COORD_AP, d, n) != ESP_OK) return false;
  esp_now_send_status_t s;
  return xQueueReceive(filaAck, &s, pdMS_TO_TICKS(100)) == pdTRUE && s == ESP_NOW_SEND_SUCCESS;
}

void drenar(uint8_t modo, int rep) {
  static uint8_t quadro[ESP_NOW_MAX_DATA_LEN_V2];
  const int porQuadro = modo == 3 ? 5 : modo == 4 ? 34 : 1;
  const uint8_t marca = modo == 2 ? modo : (modo | 0x80);  // 0x80: a mula não confirma
  int quadros = 0, falhas = 0, confirmadas = 0;
  xQueueReset(filaResp);
  int64_t t0 = esp_timer_get_time();
  for (int i = 0; i < FILA;) {
    int k = 0;
    for (; k < porQuadro && i + k < FILA; k++) rev::montar(2, seqGlobal++, &quadro[42 * k], 0, marca);
    bool ok = enviarQuadro(quadro, 42 * k);
    quadros++;
    if (!ok) {
      falhas++;
      seqGlobal -= k;  // reenvia as mesmas leituras (o nó não perde da fila sem ACK)
      continue;
    }
    if (modo == 2) {
      uint8_t r[25];
      if (xQueueReceive(filaResp, r, pdMS_TO_TICKS(30)) == pdTRUE &&
          rev::validarConfirmacao(r, 25, 2, seqGlobal - 1))
        confirmadas++;
    }
    i += k;
  }
  int64_t dt = esp_timer_get_time() - t0;
  Serial.printf("[DRENO] %u,%d,%d,%d,%d,%d,%lld,%.1f\n", modo, rep, FILA, quadros, falhas, confirmadas, dt,
                FILA * 1e6 / dt);
}

}  // namespace

void setup() {
  Serial.begin(115200);
  delay(2000);
  filaAck = xQueueCreate(1, sizeof(esp_now_send_status_t));
  filaResp = xQueueCreate(8, 25);
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.setChannel(rev::CANAL);
  esp_now_init();
  esp_now_register_send_cb(aoEnviar);
  esp_now_register_recv_cb(aoReceber);
  esp_now_peer_info_t peer{};
  memcpy(peer.peer_addr, rev::MAC_COORD_AP, 6);
  peer.channel = rev::CANAL;
  peer.ifidx = WIFI_IF_STA;
  esp_now_add_peer(&peer);
  uint32_t versao = 0;
  esp_now_get_version(&versao);
  Serial.printf("[MULA] ESP-NOW v%lu; esperando o sinal da mula...\n", (unsigned long)versao);
  while (viuMula < 0) delay(1);
  Serial.println("[MULA] sinal recebido; formato: modo,repeticao,leituras,quadros,falhas_ack,confirmadas,tempo_us,leituras_por_s");
  for (uint8_t modo = 1; modo <= 4; modo++)
    for (int rep = 1; rep <= REPETICOES; rep++) {
      drenar(modo, rep);
      delay(500);
    }
  Serial.println("[MULA] fim");
}

void loop() { delay(1000); }
