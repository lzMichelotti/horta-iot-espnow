// Relógio do coordenador: hora UTC + validade + tempo desde o boot.
//
// Etapa 6: o relógio do sistema do ESP32 (gettimeofday) continua sendo a
// referência de quem pede a hora; o DS3231 (lib/ds3231) guarda a hora durante
// a falta de energia e corrige o relógio do sistema. A interface da Etapa 7
// não mudou: quem usa agora() (registro, API, alertas) não sabe do DS3231.
//
// Política (docs/relogio.md):
// - No boot: DS3231 com OSF = 0 e hora plausível → relógio do sistema acertado
//   na virada do segundo do DS3231, fonte RTC. Senão, como antes: herdada (reset
//   por software) ou nenhuma (hora inválida).
// - A cada RTC_VERIFICACAO_MS: confere o DS3231 (estado e temperatura).
// - A cada RTC_SINCRONIA_MS: corrige o relógio do sistema pelo DS3231.
// - acertar() (serial, API, app) grava também no DS3231 e zera a OSF. Se o
//   DS3231 não responder, a gravação fica pendente para quando ele voltar.
// - DS3231 parado (OSF = 1) com a hora do sistema válida: regravado.
// - Erro no I²C nunca trava nem invalida a hora do sistema: só muda o estado do
//   RTC (/status) e gera uma linha [RTC].
//
// https://docs.espressif.com/projects/esp-idf/en/v5.5/esp32/api-reference/system/system_time.html
#pragma once

#include <Arduino.h>

#include <ds3231.h>

namespace relogio {

enum class Fonte : uint8_t {
  NENHUMA = 0,  // não acertada desde o último power-on e DS3231 sem hora confiável: hora inválida
  MANUAL = 1,   // acertada por comando ("hora" na serial ou PUT /hora) neste boot
  HERDADA = 2,  // acertada antes de um reset por software; o temporizador RTC manteve
  RTC = 3,      // lida do DS3231 (Etapa 6)
};

const char* nomeFonte(Fonte f);

struct Instante {
  int64_t utc_s;          // segundos desde 1970-01-01 UTC; sem sentido se !valida
  bool valida;            // fonte != NENHUMA
  Fonte fonte;
  uint64_t desdeBoot_ms;  // esp_timer (64 bits): não dá a volta como o millis()
  uint16_t boot;          // contador de boots do coordenador (NVS)
};

// Último acerto neste boot: permite reconstruir a hora de eventos anteriores
// do mesmo boot (calendario::reconstruir).
struct Acerto {
  int64_t utc_s;
  uint64_t desdeBoot_ms;
  int64_t salto_s;    // nova hora − hora anterior (só se a anterior era válida)
  bool havia;         // a hora já era válida antes deste acerto
};

// Situação do DS3231, para o /status e a serial.
struct EstadoRtc {
  ds3231::Estado estado;
  bool temTemperatura;
  int16_t temperatura_c100;  // sensor interno do DS3231 (±3 °C, datasheet)
  bool sincronizou;          // houve ao menos uma sincronia do sistema pelo DS3231 neste boot
  int64_t ultimaSincronia_utc;
  int32_t ultimoAjuste_ms;   // DS3231 − sistema na última sincronia (0 na do boot, quando a hora era inválida)
  uint32_t falhas;           // leituras sem resposta neste boot
  bool gravacaoPendente;     // um acerto não chegou ao DS3231 (será gravado quando ele responder)
  uint32_t leituraBoot_us;   // tempo da leitura no boot, com a espera da virada do segundo
};

// Incrementa o contador de boots (uma escrita na NVS), lê o DS3231 e decide a
// validade. Chamar uma vez no setup(), antes de usar agora(). Bloqueia até ~1 s
// (espera da virada do segundo do DS3231).
void iniciar();

// Verificação e sincronia periódicas. Chamar a cada volta do loop(); não bloqueia
// mais que uma transação I²C (~2 ms).
void passo();

Instante agora();

// Acerta o relógio do sistema e grava no DS3231. false (e nada muda) se a hora
// estiver fora da faixa plausível de config.h.
bool acertar(int64_t utc_s);

// false se não houve acerto neste boot.
bool ultimoAcerto(Acerto& a);

EstadoRtc estadoRtc();

// Comando "hora" da serial: sem argumento mostra o estado; com argumento
// (epoch ou AAAA-MM-DDTHH:MM:SSZ) acerta.
void comandoHora(const char* argumento);

// Comando "rtc" da serial: lê o DS3231 na hora e imprime uma linha
// "[RTC] leitura,..." (usada por ferramentas/rtc.py para medir a deriva).
void comandoRtc(const char* argumento);

void imprimirEstado();

}  // namespace relogio
