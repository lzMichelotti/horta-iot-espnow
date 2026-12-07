// Coordenador experimental (revisão ERRC). NÃO é o firmware de produção.
//
// SoftAP WPA2 "horta-exp" no canal 1 + recepção do PacoteAssinado (42 B, chave
// de teste) por:
//   - ESP-NOW (1 Mbps, pelo MAC AP), respondendo com a confirmação assinada
//     (25 B), como a produção (docs/protocolo.md, seção 13);
//   - UDP (porta 4210) e HTTP (POST /leitura, corpo em hexadecimal), com a
//     mesma confirmação na resposta (A2: Wi-Fi com associação);
//   - LR_STA: modo AP+STA, interface STA com o protocolo LR da Espressif
//     (ESP-IDF v5.5, Wi-Fi Driver, "Long Range"); o nó manda pelo MAC STA (A4);
//   - BLE_SCAN: varredura BLE ativa (anúncio + scan response, A3/A4);
//   - MULA: difunde o sinal "MULA" por ESP-NOW a cada MULA_MS (A5);
//   - MULA_BLE: anuncia o sinal por BLE (A5b);
//   - ALCANCE: conta entrega e RSSI por (ponto, modo) e guarda na NVS (A4).
//
// Comandos na serial: "est" (estatística), "pontos" (tabela do alcance),
// "zerar" (apaga a tabela).
#include <Arduino.h>
#include <Preferences.h>
#include <WebServer.h>
#include <WiFi.h>
#include <WiFiUdp.h>
#include <esp_now.h>
#include <esp_timer.h>
#include <esp_wifi.h>
#include <freertos/queue.h>

#include "rev.h"
#if defined(BLE_SCAN) || defined(MULA_BLE)
#include "hci.h"
#endif

namespace {

// ---------------------------------------------------------------- recepção ESP-NOW
struct Quadro {
  uint8_t origem[6];
  uint8_t destino[6];
  int8_t rssi;
  uint16_t tamanho;
  int64_t instanteUs;
  uint8_t dados[ESP_NOW_MAX_DATA_LEN_V2];
};
QueueHandle_t filaQuadros;
volatile uint32_t quadrosDescartados = 0;

void aoReceberEspnow(const esp_now_recv_info_t* info, const uint8_t* d, int n) {
  if (n <= 0 || n > ESP_NOW_MAX_DATA_LEN_V2) return;
  static Quadro q;  // o callback roda sempre na mesma tarefa do Wi-Fi
  memcpy(q.origem, info->src_addr, 6);
  memcpy(q.destino, info->des_addr, 6);
  q.rssi = static_cast<int8_t>(info->rx_ctrl->rssi);
  q.tamanho = static_cast<uint16_t>(n);
  q.instanteUs = esp_timer_get_time();
  memcpy(q.dados, d, n);
  if (xQueueSend(filaQuadros, &q, 0) != pdTRUE) quadrosDescartados++;
}

// ---------------------------------------------------------------- contadores
uint32_t leiturasValidas = 0, leiturasInvalidas = 0, quadrosRecebidos = 0, confirmacoesEnviadas = 0;
uint32_t porOrigem[6] = {0};  // espnow, espnow_lr, udp, http, ble, ble_26
const char* NOME_ORIGEM[6] = {"espnow", "espnow_lr", "udp", "http", "ble", "ble_26"};

#ifdef ALCANCE
// ---------------------------------------------------------------- alcance (A4)
// Modos de rádio, no campo tentativas_ant do pacote: 1 = ESP-NOW 1 Mbps,
// 2 = ESP-NOW LR 250 kbps, 3 = ESP-NOW LR 500 kbps, 4 = BLE.
constexpr uint8_t MAX_PONTOS = 40, MAX_MODOS = 5;
struct Celula {
  uint16_t recebidos;
  int16_t rssiMin, rssiMax;
  int32_t rssiSoma;
};
Celula tabela[MAX_PONTOS][MAX_MODOS];
Preferences nvs;
uint32_t alteracoes = 0;
void abrirJanelaBle(uint16_t ponto);

void registrarAlcance(uint16_t ponto, uint8_t modo, int8_t rssi) {
  if (ponto >= MAX_PONTOS || modo >= MAX_MODOS) return;
  Celula& c = tabela[ponto][modo];
  if (c.recebidos == 0) c.rssiMin = c.rssiMax = rssi;
  c.recebidos++;
  c.rssiSoma += rssi;
  if (rssi < c.rssiMin) c.rssiMin = rssi;
  if (rssi > c.rssiMax) c.rssiMax = rssi;
  alteracoes++;
}

void salvarAlcance() {
  if (alteracoes == 0) return;
  nvs.putBytes("tabela", tabela, sizeof(tabela));
  alteracoes = 0;
}

void imprimirAlcance() {
  Serial.println("[PONTOS] ponto,modo,recebidos,rssi_medio,rssi_min,rssi_max");
  for (uint8_t p = 0; p < MAX_PONTOS; p++)
    for (uint8_t m = 0; m < MAX_MODOS; m++) {
      const Celula& c = tabela[p][m];
      if (c.recebidos == 0) continue;
      Serial.printf("[PONTOS] %u,%u,%u,%.1f,%d,%d\n", p, m, c.recebidos, (double)c.rssiSoma / c.recebidos, c.rssiMin,
                    c.rssiMax);
    }
}
#endif

// ---------------------------------------------------------------- respostas ESP-NOW
// O nó pode chegar pelo MAC AP (1 Mbps) ou pelo MAC STA (LR): a resposta sai
// pela mesma interface e, no LR, com a taxa LR (esp_now_set_peer_rate_config).
void responderEspnow(const uint8_t* mac, bool viaSta, uint16_t boot, uint32_t seq) {
  esp_now_peer_info_t peer{};
  memcpy(peer.peer_addr, mac, 6);
  peer.channel = rev::CANAL;
  peer.ifidx = viaSta ? WIFI_IF_STA : WIFI_IF_AP;
  peer.encrypt = false;
  static int8_t ultimaInterface = -1;
  if (!esp_now_is_peer_exist(mac)) {
    esp_now_add_peer(&peer);
    ultimaInterface = -1;
  }
  if (ultimaInterface != (viaSta ? 1 : 0)) {
    esp_now_mod_peer(&peer);
#ifdef LR_STA
    esp_now_rate_config_t taxa{};
    taxa.phymode = viaSta ? WIFI_PHY_MODE_LR : WIFI_PHY_MODE_11B;
    taxa.rate = viaSta ? WIFI_PHY_RATE_LORA_250K : WIFI_PHY_RATE_1M_L;
    esp_now_set_peer_rate_config(mac, &taxa);
#endif
    ultimaInterface = viaSta ? 1 : 0;
  }
  uint8_t conf[25];
  if (rev::confirmar(boot, seq, conf) && esp_now_send(mac, conf, sizeof(conf)) == ESP_OK) confirmacoesEnviadas++;
}

bool verbosa = true;

// Processa um quadro ESP-NOW: 1 leitura (42 B) ou várias (k × 42 B, A5).
void processarQuadro(const Quadro& q) {
  quadrosRecebidos++;
  if (q.tamanho == sizeof(rev::SINAL_MULA) && memcmp(q.dados, rev::SINAL_MULA, sizeof(rev::SINAL_MULA)) == 0)
    return;  // outra mula (ignorado)
#ifdef ALCANCE
  if (q.tamanho == 4 && q.dados[0] == 'B' && q.dados[1] == 'L') {  // pedido de janela BLE (A4)
    uint16_t ponto;
    memcpy(&ponto, &q.dados[2], 2);
    abrirJanelaBle(ponto);
    return;
  }
#endif
  bool viaSta = memcmp(q.destino, rev::MAC_COORD_STA, 6) == 0;
  uint8_t origem = viaSta ? 1 : 0;
  if (q.tamanho % 42 != 0) {
    leiturasInvalidas++;
    return;
  }
  uint16_t n = q.tamanho / 42, validas = 0;
  protocolo::PacoteLeitura p{}, ultima{};
  for (uint16_t i = 0; i < n; i++) {
    if (rev::validar(&q.dados[42 * i], 42, p)) {
      validas++;
      ultima = p;
    } else {
      leiturasInvalidas++;
    }
  }
  if (validas == 0) return;
  leiturasValidas += validas;
  porOrigem[origem] += validas;
  uint8_t modo = ultima.tentativas_ant;
#ifdef ALCANCE
  registrarAlcance(ultima.acordado_ant_ms, modo & 0x7F, q.rssi);
#endif
  if (!(modo & 0x80)) responderEspnow(q.origem, viaSta, ultima.boot, ultima.seq);  // 0x80: "não confirmar"
  if (verbosa)
    Serial.printf("[RX] %s,%lu,%d,%u,%u,%lld\n", NOME_ORIGEM[origem], (unsigned long)ultima.seq, q.rssi, n, validas,
                  q.instanteUs);
}

// ---------------------------------------------------------------- UDP e HTTP (A2)
WiFiUDP udp;
WebServer servidor(80);

void tratarUdp() {
  int n = udp.parsePacket();
  if (n <= 0) return;
  uint8_t buf[64];
  int lidos = udp.read(buf, sizeof(buf));
  protocolo::PacoteLeitura p{};
  if (lidos == 42 && rev::validar(buf, 42, p)) {
    leiturasValidas++;
    porOrigem[2]++;
    uint8_t conf[25];
    rev::confirmar(p.boot, p.seq, conf);
    udp.beginPacket(udp.remoteIP(), udp.remotePort());
    udp.write(conf, sizeof(conf));
    udp.endPacket();
    if (verbosa) Serial.printf("[RX] udp,%lu,%d,1,1,%lld\n", (unsigned long)p.seq, WiFi.RSSI(), esp_timer_get_time());
  } else {
    leiturasInvalidas++;
  }
}

int hexa(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }

void tratarHttp() {
  const String& corpo = servidor.arg("plain");
  uint8_t buf[42];
  bool ok = corpo.length() == 84;
  for (int i = 0; ok && i < 42; i++) {
    int a = hexa(corpo[2 * i]), b = hexa(corpo[2 * i + 1]);
    ok = a >= 0 && b >= 0;
    buf[i] = static_cast<uint8_t>(a << 4 | b);
  }
  protocolo::PacoteLeitura p{};
  if (!ok || !rev::validar(buf, 42, p)) {
    leiturasInvalidas++;
    servidor.send(400, "text/plain", "invalido");
    return;
  }
  leiturasValidas++;
  porOrigem[3]++;
  uint8_t conf[25];
  rev::confirmar(p.boot, p.seq, conf);
  char resp[51];
  for (int i = 0; i < 25; i++) snprintf(&resp[2 * i], 3, "%02x", conf[i]);
  servidor.send(200, "text/plain", resp);
  if (verbosa) Serial.printf("[RX] http,%lu,0,1,1,%lld\n", (unsigned long)p.seq, esp_timer_get_time());
}

#ifdef BLE_SCAN
// ---------------------------------------------------------------- BLE (A3/A4)
// Formatos (AD de fabricante, ID 0xFFFF; sem Flags: anúncio não conectável):
//  - 26 B sem assinatura: [29][FF][FF FF][PacoteLeitura 26 B]            = 30 de 31 B
//  - 42 B assinado: anúncio [len][FF][FF FF]["HR"][1][parte 1: 24 B]     = 31 de 31 B
//                   scan response [len][FF][FF FF]["HR"][2][parte 2: 18 B]
//  - sinal da mula: ["HR"]["MULA"]
// Remonta os 42 B (anúncio + scan response consecutivos do mesmo anunciante).
struct Ble {
  uint8_t tipo;
  int8_t rssi;
  uint8_t tamanho;
  uint8_t dados[31];
};
QueueHandle_t filaBle;
volatile bool bleAtivo = false;

void aoRelatarBle(uint8_t tipo, const uint8_t*, const uint8_t* d, uint8_t n, int8_t rssi) {
  for (uint8_t i = 0; i + 1 < n;) {
    uint8_t tam = d[i];
    if (tam == 0 || i + 1 + tam > n) return;
    if (d[i + 1] == 0xFF && tam >= 4 && d[i + 2] == 0xFF && d[i + 3] == 0xFF) {
      Ble b{tipo, rssi, static_cast<uint8_t>(tam - 3), {}};
      memcpy(b.dados, &d[i + 4], b.tamanho);
      if (filaBle) xQueueSend(filaBle, &b, 0);
      return;
    }
    i += 1 + tam;
  }
}

uint8_t parte1[31], tam1 = 0;
uint32_t ultimoSeqBle = UINT32_MAX, ultimoSeqBle26 = UINT32_MAX;
uint32_t relatoriosBle = 0;

void tratarBle() {
  Ble b;
  while (xQueueReceive(filaBle, &b, 0) == pdTRUE) {
    relatoriosBle++;
    bool marca = b.tamanho >= 3 && b.dados[0] == rev::MARCA_BLE[0] && b.dados[1] == rev::MARCA_BLE[1];
    if (!marca && b.tamanho == 26 && b.dados[0] == protocolo::VERSAO) {  // 26 B sem assinatura (A3)
      protocolo::PacoteLeitura p;
      memcpy(&p, b.dados, sizeof(p));
      if (p.seq != ultimoSeqBle26) {
        ultimoSeqBle26 = p.seq;
        porOrigem[5]++;
        if (verbosa) Serial.printf("[RX] ble_26,%lu,%d,1,0,%lld\n", (unsigned long)p.seq, b.rssi, esp_timer_get_time());
#ifdef ALCANCE
        registrarAlcance(p.acordado_ant_ms, 4, b.rssi);
#endif
      }
    } else if (marca && b.dados[2] == 1) {
      tam1 = b.tamanho - 3;
      memcpy(parte1, &b.dados[3], tam1);
    } else if (marca && b.dados[2] == 2 && tam1 > 0 && tam1 + b.tamanho - 3 == 42) {
      uint8_t pacote[42];
      memcpy(pacote, parte1, tam1);
      memcpy(&pacote[tam1], &b.dados[3], 42 - tam1);
      protocolo::PacoteLeitura p{};
      if (rev::validar(pacote, 42, p) && p.seq != ultimoSeqBle) {
        ultimoSeqBle = p.seq;
        leiturasValidas++;
        porOrigem[4]++;
        if (verbosa) Serial.printf("[RX] ble,%lu,%d,1,1,%lld\n", (unsigned long)p.seq, b.rssi, esp_timer_get_time());
#ifdef ALCANCE
        registrarAlcance(p.acordado_ant_ms, 4, b.rssi);
#endif
      }
    }
  }
}

void varredura(bool ligar) {
  if (ligar) {
    // Ativa (pede o scan response), intervalo = janela = 60 ms
    uint8_t p[7] = {0x01, 0x60, 0x00, 0x60, 0x00, 0x00, 0x00};
    hci::comando(hci::LE_SET_SCAN_PARAM, p, sizeof(p));
  }
  uint8_t e[2] = {static_cast<uint8_t>(ligar ? 1 : 0), 0x00};
  hci::comando(hci::LE_SET_SCAN_ENABLE, e, sizeof(e));
  bleAtivo = ligar;
}
#endif

#ifdef ALCANCE
uint32_t fimJanelaBle = 0;
void abrirJanelaBle(uint16_t ponto) {
#ifdef BLE_SCAN
  if (!bleAtivo) varredura(true);
  fimJanelaBle = millis() + 8000;
  Serial.printf("[BLE] janela aberta para o ponto %u\n", ponto);
#endif
}
#endif

#ifdef MULA
uint32_t sinaisEnviados = 0;
#endif

void imprimirEstatistica() {
  Serial.printf("[EST] validas=%lu invalidas=%lu quadros=%lu descartados=%lu conf=%lu espnow=%lu lr=%lu udp=%lu http=%lu "
                "ble=%lu ble26=%lu clientes=%u heap=%lu heap_min=%lu",
                (unsigned long)leiturasValidas, (unsigned long)leiturasInvalidas, (unsigned long)quadrosRecebidos,
                (unsigned long)quadrosDescartados, (unsigned long)confirmacoesEnviadas, (unsigned long)porOrigem[0],
                (unsigned long)porOrigem[1], (unsigned long)porOrigem[2], (unsigned long)porOrigem[3],
                (unsigned long)porOrigem[4], (unsigned long)porOrigem[5], WiFi.softAPgetStationNum(),
                (unsigned long)ESP.getFreeHeap(), (unsigned long)ESP.getMinFreeHeap());
#ifdef BLE_SCAN
  Serial.printf(" relatorios_ble=%lu", (unsigned long)relatoriosBle);
#endif
#ifdef MULA
  Serial.printf(" sinais=%lu", (unsigned long)sinaisEnviados);
#endif
  Serial.println();
}

}  // namespace

void setup() {
  Serial.begin(115200);
  delay(200);
  filaQuadros = xQueueCreate(12, sizeof(Quadro));
#ifdef SILENCIOSA
  verbosa = false;
#endif
  Serial.printf("\n[BOOT] coord_rx lr_sta=%d ble_scan=%d mula=%d alcance=%d heap=%lu\n",
#ifdef LR_STA
                1,
#else
                0,
#endif
#ifdef BLE_SCAN
                1,
#else
                0,
#endif
#ifdef MULA
                1,
#else
                0,
#endif
#ifdef ALCANCE
                1,
#else
                0,
#endif
                (unsigned long)ESP.getFreeHeap());

  WiFi.persistent(false);
#ifdef LR_STA
  WiFi.mode(WIFI_AP_STA);
  // AP continua em b/g/n para o celular; só a interface STA (sem associação)
  // ganha o LR: "For LR-enabled AP of ESP32, it is incompatible with
  // traditional 802.11 mode, because the beacon is sent in LR mode" (Wi-Fi Driver, LR Compatibility).
  esp_err_t e = esp_wifi_set_protocol(WIFI_IF_STA, WIFI_PROTOCOL_11B | WIFI_PROTOCOL_11G | WIFI_PROTOCOL_11N | WIFI_PROTOCOL_LR);
  Serial.printf("[WIFI] protocolo STA com LR: %s\n", esp_err_to_name(e));
#else
  WiFi.mode(WIFI_AP);
#endif
  WiFi.softAP(rev::SSID, rev::SENHA, rev::CANAL, 0, 4);
#ifdef LR_STA
  WiFi.setChannel(rev::CANAL);
#endif
  esp_now_init();
  esp_now_register_recv_cb(aoReceberEspnow);
  uint32_t versao = 0;
  esp_now_get_version(&versao);
  Serial.printf("[WIFI] canal %u, MAC AP %s, MAC STA %s, ESP-NOW v%lu\n", WiFi.channel(),
                WiFi.softAPmacAddress().c_str(), WiFi.macAddress().c_str(), (unsigned long)versao);

  udp.begin(rev::PORTA_UDP);
  servidor.on("/leitura", HTTP_POST, tratarHttp);
  servidor.begin();

#ifdef MULA
  esp_now_peer_info_t difusao{};
  memcpy(difusao.peer_addr, rev::MAC_DIFUSAO, 6);
  difusao.channel = rev::CANAL;
  difusao.ifidx = WIFI_IF_AP;
  esp_now_add_peer(&difusao);
#endif

#if defined(BLE_SCAN) || defined(MULA_BLE)
#ifdef BLE_SCAN
  filaBle = xQueueCreate(32, sizeof(Ble));
  bool okBle = hci::iniciar(aoRelatarBle);
#else
  bool okBle = hci::iniciar();
#endif
  Serial.printf("[BLE] controlador: %d heap=%lu\n", okBle, (unsigned long)ESP.getFreeHeap());
#if defined(BLE_SCAN) && !defined(ALCANCE)
  varredura(true);
#endif
#ifdef MULA_BLE
  // Sinal da mula por BLE: ADV_IND a cada 20 ms (0x20 × 0,625 ms), AD de fabricante "HR" + "MULA"
  uint8_t pa[15] = {0x20, 0x00, 0x20, 0x00, 0x00, 0, 0, 0, 0, 0, 0, 0, 0, 0x07, 0x00};
  hci::comando(hci::LE_SET_ADV_PARAM, pa, sizeof(pa));
  uint8_t ad[32] = {10, 9, 0xFF, 0xFF, 0xFF, rev::MARCA_BLE[0], rev::MARCA_BLE[1], 'M', 'U', 'L', 'A'};
  hci::comando(hci::LE_SET_ADV_DATA, ad, 32);
  uint8_t um = 1;
  Serial.printf("[BLE] anuncio da mula: %u\n", hci::comando(hci::LE_SET_ADV_ENABLE, &um, 1));
#endif
#endif

#ifdef ALCANCE
  nvs.begin("alcance", false);
  if (nvs.getBytesLength("tabela") == sizeof(tabela)) nvs.getBytes("tabela", tabela, sizeof(tabela));
  imprimirAlcance();
#endif
  Serial.printf("[PRONTO] heap=%lu\n", (unsigned long)ESP.getFreeHeap());
}

void loop() {
  Quadro q;
  while (xQueueReceive(filaQuadros, &q, 0) == pdTRUE) processarQuadro(q);
  tratarUdp();
  servidor.handleClient();
#ifdef BLE_SCAN
  tratarBle();
#endif
#ifdef ALCANCE
#ifdef BLE_SCAN
  if (bleAtivo && fimJanelaBle && (int32_t)(millis() - fimJanelaBle) > 0) {
    varredura(false);
    fimJanelaBle = 0;
    Serial.println("[BLE] janela fechada");
  }
#endif
  static uint32_t ultimoSalvo = 0;
  if (millis() - ultimoSalvo > 2000) {
    ultimoSalvo = millis();
    salvarAlcance();
  }
#endif
#ifdef MULA
  static uint32_t ultimoSinal = 0;
  if (millis() - ultimoSinal >= MULA_MS) {
    ultimoSinal = millis();
    if (esp_now_send(rev::MAC_DIFUSAO, rev::SINAL_MULA, sizeof(rev::SINAL_MULA)) == ESP_OK) sinaisEnviados++;
  }
#endif
  static uint32_t ultimo = 0;
  if (millis() - ultimo >= ESTATISTICA_MS) {
    ultimo = millis();
    imprimirEstatistica();
  }
  if (Serial.available()) {
    String c = Serial.readStringUntil('\n');
    c.trim();
    if (c == "est") imprimirEstatistica();
#ifdef ALCANCE
    else if (c == "pontos") imprimirAlcance();
    else if (c == "zerar") {
      memset(tabela, 0, sizeof(tabela));
      nvs.putBytes("tabela", tabela, sizeof(tabela));
      Serial.println("[PONTOS] tabela zerada");
    }
#endif
  }
  delay(1);
}
