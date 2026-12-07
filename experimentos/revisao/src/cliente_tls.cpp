// A6: cliente na placa do nó, contra o env exp_coord_https*. Mede:
//  - o tempo de associação ao SoftAP (WPA2 ou WPA3-SAE) e o modo negociado;
//  - 30 pedidos HTTP (porta 80) e 30 HTTPS (porta 443): tempo de conexão
//    (TCP, ou TCP + handshake TLS) e total;
//  - ao mesmo tempo, uma tarefa envia uma leitura ESP-NOW de 42 B a cada 250 ms
//    e mede o ACK MAC e o tempo até a confirmação assinada: o efeito do
//    HTTP/HTTPS sobre o ESP-NOW no coordenador.
// Fases: so_espnow (30 s), http, https, so_espnow (30 s). NÃO é firmware de produção.
#include <Arduino.h>
#include <NetworkClientSecure.h>
#include <WiFi.h>
#include <esp_now.h>
#include <esp_timer.h>
#include <esp_wifi.h>
#include <freertos/queue.h>

#include "rev.h"

namespace {

constexpr int PEDIDOS = 30;

QueueHandle_t filaAck, filaResp;
void aoEnviar(const esp_now_send_info_t*, esp_now_send_status_t s) { xQueueOverwrite(filaAck, &s); }
void aoReceber(const esp_now_recv_info_t*, const uint8_t* d, int n) {
  if (n == 25) {
    uint8_t b[25];
    memcpy(b, d, 25);
    xQueueOverwrite(filaResp, b);
  }
}

struct Contagem {
  uint32_t enviados = 0, ack = 0, conf = 0;
  int64_t somaConfUs = 0, maxConfUs = 0;
};
Contagem cont;
volatile bool rodarEspnow = true;
uint32_t seq = 0;

void tarefaEspnow(void*) {
  for (;;) {
    if (rodarEspnow) {
      uint8_t p[42];
      rev::montar(4, seq, p);
      xQueueReset(filaAck);
      xQueueReset(filaResp);
      int64_t t0 = esp_timer_get_time();
      cont.enviados++;
      if (esp_now_send(rev::MAC_COORD_AP, p, 42) == ESP_OK) {
        esp_now_send_status_t s;
        if (xQueueReceive(filaAck, &s, pdMS_TO_TICKS(100)) == pdTRUE && s == ESP_NOW_SEND_SUCCESS) {
          cont.ack++;
          uint8_t r[25];
          if (xQueueReceive(filaResp, r, pdMS_TO_TICKS(100)) == pdTRUE && rev::validarConfirmacao(r, 25, 4, seq)) {
            int64_t dt = esp_timer_get_time() - t0;
            cont.conf++;
            cont.somaConfUs += dt;
            if (dt > cont.maxConfUs) cont.maxConfUs = dt;
          }
        }
      }
      seq++;
    }
    vTaskDelay(pdMS_TO_TICKS(250));
  }
}

void fecharFase(const char* nome) {
  Serial.printf("[FASE] %s,%lu,%lu,%lu,%lld,%lld\n", nome, (unsigned long)cont.enviados, (unsigned long)cont.ack,
                (unsigned long)cont.conf, cont.conf ? cont.somaConfUs / cont.conf : -1LL, cont.maxConfUs);
  cont = Contagem();
}

void pedidos(bool tls) {
  IPAddress coord(rev::IP_COORD[0], rev::IP_COORD[1], rev::IP_COORD[2], rev::IP_COORD[3]);
  for (int i = 0; i < PEDIDOS; i++) {
    NetworkClientSecure seguro;
    NetworkClient simples;
    seguro.setInsecure();  // o teste mede o custo do TLS; a validação do certificado é discutida no documento
    NetworkClient& c = tls ? static_cast<NetworkClient&>(seguro) : simples;
    int64_t t0 = esp_timer_get_time();
    bool ok = tls ? seguro.connect(coord, 443, 5000) : simples.connect(coord, 80, 5000);
    int64_t tConectar = esp_timer_get_time() - t0;
    int bytes = 0;
    int64_t tFimResposta = -1;
    if (ok) {
      c.print("GET /status HTTP/1.1\r\nHost: 192.168.4.1\r\nConnection: close\r\n\r\n");
      // Lê até a resposta parar de chegar por 100 ms (o esp_https_server não fecha
      // a conexão depois da resposta), com limite de 5 s
      int64_t limite = esp_timer_get_time() + 5000000, ultimoDado = 0;
      while ((c.connected() || c.available()) && esp_timer_get_time() < limite) {
        while (c.available()) {
          c.read();
          bytes++;
          ultimoDado = esp_timer_get_time();
        }
        if (bytes > 0 && esp_timer_get_time() - ultimoDado > 100000) break;
        delay(1);
      }
      if (ultimoDado) tFimResposta = ultimoDado - t0;
    }
    int64_t tTotal = tFimResposta >= 0 ? tFimResposta : esp_timer_get_time() - t0;  // até o último byte
    c.stop();
    Serial.printf("[REQ] %s,%d,%d,%lld,%lld,%d,%lu\n", tls ? "https" : "http", i, ok, tConectar, tTotal, bytes,
                  (unsigned long)ESP.getMinFreeHeap());
    delay(1000);
  }
}

}  // namespace

void setup() {
  Serial.begin(115200);
  delay(2000);
  filaAck = xQueueCreate(1, sizeof(esp_now_send_status_t));
  filaResp = xQueueCreate(1, 25);
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  int64_t t0 = esp_timer_get_time();
  WiFi.begin(rev::SSID, rev::SENHA);
  while (WiFi.status() != WL_CONNECTED && esp_timer_get_time() - t0 < 15000000) delay(1);
  int64_t tAssoc = esp_timer_get_time() - t0;
  wifi_ap_record_t info{};
  esp_wifi_sta_get_ap_info(&info);
  Serial.printf("[ASSOC] conectado=%d em %lld us; authmode=%d (3=WPA2, 6=WPA3, 7=WPA2/WPA3); rssi=%d\n",
                WiFi.status() == WL_CONNECTED, tAssoc, info.authmode, info.rssi);
  if (WiFi.status() != WL_CONNECTED) return;

  esp_now_init();
  esp_now_register_send_cb(aoEnviar);
  esp_now_register_recv_cb(aoReceber);
  esp_now_peer_info_t peer{};
  memcpy(peer.peer_addr, rev::MAC_COORD_AP, 6);
  peer.channel = 0;  // canal atual (o do AP associado)
  peer.ifidx = WIFI_IF_STA;
  esp_now_add_peer(&peer);
  xTaskCreate(tarefaEspnow, "espnow", 4096, nullptr, 1, nullptr);

  Serial.println("[FASE] nome,enviados,ack,conf,conf_media_us,conf_max_us");
  Serial.println("[REQ] tipo,i,ok,conectar_us,total_us,bytes,heap_min_cliente");
  delay(30000);
  fecharFase("so_espnow_1");
  pedidos(false);
  fecharFase("http");
  pedidos(true);
  fecharFase("https");
  delay(30000);
  fecharFase("so_espnow_2");
  Serial.println("[FIM]");
}

void loop() { delay(1000); }
