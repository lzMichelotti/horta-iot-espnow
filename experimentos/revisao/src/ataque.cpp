// A6: ataques ao coordenador de PRODUÇÃO (protocolo v3), feitos da placa do nó
// (mesmo MAC do nó: equivale a um intruso que forja o MAC de origem, que no
// 802.11 não é autenticado). NÃO é firmware de produção.
//
// Usa a chave REAL do nó (no_sensor/src/segredos.h, fora do Git) só para os
// ataques que precisam de um pacote autêntico (repetição, byte alterado); nada
// é impresso. Nenhum ataque usa um (boot, seq) que a COORD aceitaria: o
// histórico de produção não recebe leitura falsa. O contador de boots do nó é
// só LIDO da NVS (namespace "protocolo", no_sensor/src/contadores.cpp).
//
// Resultado de cada envio: na serial da COORD (linha [CSV], colunas validacao e classe).
#include <Arduino.h>
#include <Preferences.h>
#include <WiFi.h>
#include <esp_now.h>
#include <esp_random.h>
#include <esp_wifi.h>

#include <protocolo.h>

#include "segredos.h"

namespace {

using segredos::CHAVE_NO;

constexpr uint8_t CANAL = 1;
constexpr uint8_t MAC_COORD_AP[6] = {0x88, 0x57, 0x21, 0x70, 0x93, 0x71};
constexpr uint8_t MAC_INTRUSO[6] = {0x02, 0x00, 0x00, 0x00, 0x00, 0x01};  // MAC local administrado
constexpr int REPETICOES = 5;

volatile int acks = 0;
void aoEnviar(const esp_now_send_info_t*, esp_now_send_status_t s) {
  if (s == ESP_NOW_SEND_SUCCESS) acks++;
}

protocolo::PacoteLeitura leitura(uint16_t boot, uint32_t seq, uint8_t flags) {
  protocolo::DadosLeitura d{};
  d.boot = boot;
  d.seq = seq;
  d.temperaturaC = 25.0f;
  d.estadoTemperatura = protocolo::Estado::OK;
  d.umidadeArPct = 60.0f;
  d.estadoUmidadeAr = protocolo::Estado::OK;
  d.soloMv = 1500.0f;
  d.estadoSolo = protocolo::Estado::OK;
  d.alimentacaoMv = 0;
  d.estadoAlimentacao = protocolo::Estado::ERRO;
  d.motivoBoot = 1;
  d.flags = flags;
  return protocolo::montarLeitura(d);
}

void enviar(const char* nome, const uint8_t* dados, size_t n) {
  acks = 0;
  for (int i = 0; i < REPETICOES; i++) {
    esp_now_send(MAC_COORD_AP, dados, n);
    delay(1000);
  }
  Serial.printf("[ATAQUE] %s,%u,%d,%d\n", nome, (unsigned)n, REPETICOES, acks);
}

void assinar(const protocolo::PacoteLeitura& p, const uint8_t* chave, uint8_t* saida) {
  protocolo::PacoteAssinado a;
  protocolo::assinar(p, chave, protocolo::hmacSha256, a);
  memcpy(saida, &a, sizeof(a));
}

void ligarRadio() {
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.setChannel(CANAL);
  esp_now_init();
  esp_now_register_send_cb(aoEnviar);
  esp_now_peer_info_t peer{};
  memcpy(peer.peer_addr, MAC_COORD_AP, 6);
  peer.channel = CANAL;
  peer.ifidx = WIFI_IF_STA;
  esp_now_add_peer(&peer);
}

}  // namespace

void setup() {
  Serial.begin(115200);
  delay(12000);  // a COORD de produção liga o rádio 5–8 s depois do boot (docs/alertas.md 5.1)
  Preferences nvs;
  nvs.begin("protocolo", true);  // só leitura
  uint16_t boot = nvs.getUShort("boot", 0);
  nvs.end();
  Serial.printf("[ATAQUE] inicio: boot atual do no = %u; formato: nome,bytes,enviados,ack_mac\n", boot);
  ligarRadio();
  uint8_t buf[64];

  // S1: estrutura correta, assinada com uma chave aleatória (intruso sem a chave mestra)
  uint8_t chaveAleatoria[32];
  esp_fill_random(chaveAleatoria, sizeof(chaveAleatoria));
  assinar(leitura(boot, 1, 0), chaveAleatoria, buf);
  enviar("S1_chave_aleatoria", buf, 42);

  // S2: pacote v3 sem a assinatura (26 B)
  protocolo::PacoteLeitura p = leitura(boot, 1, 0);
  memcpy(buf, &p, sizeof(p));
  enviar("S2_sem_assinatura", buf, 26);

  // S3: pacote no formato v2 (versao = 2, 38 B), como o de um firmware antigo
  memcpy(buf, &p, 22);
  buf[0] = 2;
  memset(&buf[22], 0xAB, 16);
  enviar("S3_versao_2", buf, 38);

  // S4: pacote autêntico com 1 byte alterado depois de assinado (temperatura)
  assinar(leitura(boot, 1, 0), CHAVE_NO, buf);
  buf[8] ^= 0x01;
  enviar("S4_byte_alterado", buf, 42);

  // S5: repetição de um pacote autêntico já gravado (mesmo boot, seq antigo)
  assinar(leitura(boot, 1, 0), CHAVE_NO, buf);
  enviar("S5_repeticao_seq_antigo", buf, 42);

  // S6: repetição de um pacote autêntico de um boot anterior
  assinar(leitura(static_cast<uint16_t>(boot - 1), 1, protocolo::flag::SEM_ANTERIORES), CHAVE_NO, buf);
  enviar("S6_repeticao_boot_antigo", buf, 42);

  // S7: pacote autêntico muito à frente, sem declarar SEM_ANTERIORES
  assinar(leitura(boot, 1000000, 0), CHAVE_NO, buf);
  enviar("S7_fora_de_ordem", buf, 42);

  // S8: outro MAC de origem com a assinatura do nó (a COORD deriva a chave pelo MAC)
  esp_wifi_stop();
  esp_wifi_set_mac(WIFI_IF_STA, MAC_INTRUSO);
  esp_wifi_start();
  WiFi.setChannel(CANAL);
  assinar(leitura(boot, 1, protocolo::flag::SEM_ANTERIORES), CHAVE_NO, buf);
  enviar("S8_mac_intruso", buf, 42);

  Serial.println("[ATAQUE] fim");
}

void loop() { delay(1000); }
