#include "relogio.h"

#include <Preferences.h>
#include <Wire.h>
#include <esp_attr.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <sys/time.h>

#include <calendario.h>
#include <cstring>

#include "config.h"

namespace relogio {

namespace {

// RTC_NOINIT_ATTR: "will keep its value after restart or during a deep sleep /
// wake cycle" (esp_attr.h, ESP-IDF 5.5). No power-on o conteúdo é indefinido,
// por isso a marca e o seu complemento: lixo dificilmente acerta os dois.
constexpr uint32_t MARCA = 0x484F5241;  // "HORA"
struct MarcaRtc {
  uint32_t marca;
  uint32_t complemento;
};
RTC_NOINIT_ATTR MarcaRtc marcaRtc;

// NVS via Preferences (Arduino-ESP32): nomes de até 15 caracteres.
// https://docs.espressif.com/projects/arduino-esp32/en/latest/api/preferences.html
constexpr const char* NVS_NAMESPACE = "coordenador";
constexpr const char* NVS_CHAVE_BOOT = "boot";

Fonte fonte = Fonte::NENHUMA;
uint16_t bootAtual = 0;
Acerto acerto{};
bool houveAcerto = false;

// ---------------------------------------------------------------- Estado do DS3231
EstadoRtc rtc{};  // estado NAO_LIDO
uint32_t proximaVerificacao = 0;
uint32_t proximaSincronia = 0;
uint32_t proximaGravacao = 0;
// Espera da virada do segundo, sem bloquear o loop().
bool esperando = false;
uint8_t segundoAntes = 0;
uint32_t inicioEspera = 0;
uint32_t ultimaConsulta = 0;

bool plausivel(int64_t utc_s) { return utc_s >= config::HORA_MINIMA_UTC && utc_s < config::HORA_MAXIMA_UTC; }

bool marcaPresente() { return marcaRtc.marca == MARCA && marcaRtc.complemento == ~MARCA; }

void gravarMarca() {
  marcaRtc.marca = MARCA;
  marcaRtc.complemento = ~MARCA;
}

void apagarMarca() {
  marcaRtc.marca = 0;
  marcaRtc.complemento = 0;
}

// Resets em que o temporizador RTC continua contando ("persist time keeping
// across any resets (with the exception of power-on resets)", System Time,
// ESP-IDF v5.5). Brownout e motivo desconhecido ficam de fora por cautela:
// sugerem problema na alimentação. No ESP32 o pino EN gera ESP_RST_POWERON.
bool resetMantemHora(esp_reset_reason_t r) {
  switch (r) {
    case ESP_RST_SW:
    case ESP_RST_PANIC:
    case ESP_RST_INT_WDT:
    case ESP_RST_TASK_WDT:
    case ESP_RST_WDT:
      return true;
    default:
      return false;
  }
}

uint64_t desdeBootMs() { return static_cast<uint64_t>(esp_timer_get_time()) / 1000; }

bool passou(uint32_t instante) { return static_cast<int32_t>(millis() - instante) >= 0; }

int64_t sistemaUs() {
  timeval tv{};
  gettimeofday(&tv, nullptr);
  return static_cast<int64_t>(tv.tv_sec) * 1000000 + tv.tv_usec;
}

void ajustarSistema(int64_t utc_s, uint32_t fracao_us) {
  timeval tv{};
  tv.tv_sec = static_cast<time_t>(utc_s);
  tv.tv_usec = static_cast<suseconds_t>(fracao_us);
  settimeofday(&tv, nullptr);
}

// "27.25" / "-3.50" (sem float no printf).
void textoTemperatura(int16_t c100, char (&s)[12]) {
  int v = c100 < 0 ? -c100 : c100;
  snprintf(s, sizeof(s), "%s%d.%02d", c100 < 0 ? "-" : "", v / 100, v % 100);
}

// ---------------------------------------------------------------- I²C
// https://docs.espressif.com/projects/arduino-esp32/en/latest/api/i2c.html
bool lerRegs(uint8_t inicio, uint8_t* buf, size_t n) {
  Wire.beginTransmission(ds3231::ENDERECO);
  Wire.write(inicio);
  if (Wire.endTransmission(false) != 0) return false;  // repeated start (datasheet, Figure 6: leitura)
  if (Wire.requestFrom(ds3231::ENDERECO, n) != n) return false;
  for (size_t i = 0; i < n; i++) buf[i] = static_cast<uint8_t>(Wire.read());
  return true;
}

bool escreverRegs(uint8_t inicio, const uint8_t* buf, size_t n) {
  Wire.beginTransmission(ds3231::ENDERECO);
  Wire.write(inicio);
  Wire.write(buf, n);
  return Wire.endTransmission() == 0;
}

void mudarEstado(ds3231::Estado e) {
  if (e == rtc.estado) return;
  Serial.printf("[RTC] estado: %s -> %s\n", ds3231::nomeEstado(rtc.estado), ds3231::nomeEstado(e));
  rtc.estado = e;
}

// Lê 00h–12h, atualiza o estado e a temperatura. utc_s só vale com OK;
// segundos = registrador 00h (para a espera da virada).
ds3231::Estado lerTudo(int64_t& utc_s, uint8_t& segundos) {
  uint8_t r[ds3231::TAM_LEITURA];
  const bool ok = lerRegs(ds3231::REG_SEGUNDOS, r, sizeof(r));
  uint8_t hora[ds3231::TAM_HORA];
  memcpy(hora, r, sizeof(hora));
  const ds3231::Estado e = ds3231::avaliar(ok, hora, ok ? r[ds3231::REG_STATUS] : 0, config::HORA_MINIMA_UTC,
                                           config::HORA_MAXIMA_UTC, utc_s);
  if (ok) {
    segundos = r[ds3231::REG_SEGUNDOS];
    rtc.temTemperatura = true;
    rtc.temperatura_c100 = ds3231::temperaturaC100(r[ds3231::REG_TEMP_MSB], r[ds3231::REG_TEMP_MSB + 1]);
  } else {
    rtc.falhas++;
  }
  mudarEstado(e);
  return e;
}

// Grava a hora, liga o oscilador na bateria (EOSC = 0) e zera a OSF. Confere a
// OSF depois: true só se ela ficou em 0.
bool gravarRtc(int64_t utc_s) {
  uint8_t h[ds3231::TAM_HORA];
  if (!ds3231::codificar(utc_s, h)) return false;
  // Escrever os segundos zera a contagem do segundo em curso (datasheet,
  // "Clock and Calendar"): o DS3231 fica alinhado com o instante da escrita.
  if (!escreverRegs(ds3231::REG_SEGUNDOS, h, sizeof(h))) return false;
  uint8_t cs[2];  // 0Eh controle, 0Fh status
  if (!lerRegs(ds3231::REG_CONTROLE, cs, sizeof(cs))) return false;
  const uint8_t novo[2] = {static_cast<uint8_t>(cs[0] & ~ds3231::bit::EOSC),
                           static_cast<uint8_t>(cs[1] & ~ds3231::bit::OSF)};
  if (!escreverRegs(ds3231::REG_CONTROLE, novo, sizeof(novo))) return false;
  uint8_t st = 0xFF;
  return lerRegs(ds3231::REG_STATUS, &st, 1) && (st & ds3231::bit::OSF) == 0;
}

// DS3231 respondeu sem hora confiável: com a hora do sistema válida, regrava.
void tratarSemHora(ds3231::Estado e) {
  if ((e == ds3231::Estado::PARADO || e == ds3231::Estado::HORA_INVALIDA) && fonte != Fonte::NENHUMA &&
      !rtc.gravacaoPendente) {
    Serial.printf("[RTC] DS3231 %s: sera regravado com a hora do sistema\n", ds3231::nomeEstado(e));
    rtc.gravacaoPendente = true;
    proximaGravacao = millis();
  }
}

// Sistema ← DS3231. fracao_us: tempo desde a virada do segundo do DS3231.
void aplicarSincronia(int64_t utc_s, uint32_t fracao_us) {
  const bool eraValida = fonte != Fonte::NENHUMA;
  const int64_t rtcUs = utc_s * 1000000 + fracao_us;
  const int64_t ajusteUs = eraValida ? rtcUs - sistemaUs() : 0;
  ajustarSistema(utc_s, fracao_us);
  if (fonte == Fonte::NENHUMA || fonte == Fonte::HERDADA) {
    if (fonte == Fonte::NENHUMA) Serial.println("[RTC] hora do sistema recuperada do DS3231");
    fonte = Fonte::RTC;
  }
  gravarMarca();
  rtc.sincronizou = true;
  rtc.ultimaSincronia_utc = utc_s;
  rtc.ultimoAjuste_ms = static_cast<int32_t>(ajusteUs / 1000);
  char iso[calendario::TAM_ISO];
  calendario::formatarIso(utc_s, iso);
  // ajuste_us = DS3231 − sistema: positivo = o relógio do ESP32 estava atrasado.
  Serial.printf("[RTC] sincronia,%s,ajuste_us=%+lld,antes=%s\n", iso, static_cast<long long>(ajusteUs),
                eraValida ? "valida" : "invalida");
}

// Fração do segundo já passada quando a virada foi vista: o tempo desde a
// consulta que viu a virada + metade do intervalo entre consultas (a virada
// aconteceu, em média, no meio dele).
uint32_t fracaoDesde(uint64_t viradaUs) {
  return static_cast<uint32_t>(esp_timer_get_time() - viradaUs) + config::RTC_INTERVALO_CONSULTA_MS * 500;
}

void comecarSincronia() {
  int64_t utc = 0;
  uint8_t seg = 0;
  const ds3231::Estado e = lerTudo(utc, seg);
  if (e != ds3231::Estado::OK) {
    tratarSemHora(e);
    proximaSincronia = millis() + config::RTC_VERIFICACAO_MS;
    return;
  }
  esperando = true;
  segundoAntes = seg;
  inicioEspera = ultimaConsulta = millis();
}

void continuarEspera() {
  const uint32_t agoraMs = millis();
  if (agoraMs - ultimaConsulta < config::RTC_INTERVALO_CONSULTA_MS) return;
  const uint32_t intervalo = agoraMs - ultimaConsulta;
  uint8_t s = 0;
  if (!lerRegs(ds3231::REG_SEGUNDOS, &s, 1)) {
    esperando = false;
    rtc.falhas++;
    mudarEstado(ds3231::Estado::SEM_RESPOSTA);
    proximaSincronia = agoraMs + config::RTC_VERIFICACAO_MS;
    return;
  }
  if (s == segundoAntes) {
    ultimaConsulta = agoraMs;
    if (agoraMs - inicioEspera > config::RTC_ESPERA_VIRADA_MS) {
      esperando = false;
      Serial.println("[RTC] o segundo do DS3231 nao virou: oscilador parado?");
      mudarEstado(ds3231::Estado::PARADO);
      tratarSemHora(ds3231::Estado::PARADO);
      proximaSincronia = agoraMs + config::RTC_VERIFICACAO_MS;
    }
    return;
  }
  if (intervalo > config::RTC_FOLGA_VIRADA_MS) {
    // O loop() demorou (ex.: resposta HTTP longa): a virada ficou imprecisa.
    // Espera a próxima.
    segundoAntes = s;
    inicioEspera = ultimaConsulta = agoraMs;
    return;
  }
  const uint64_t viradaUs = esp_timer_get_time();
  esperando = false;
  int64_t utc = 0;
  uint8_t seg = 0;
  const ds3231::Estado e = lerTudo(utc, seg);
  if (e == ds3231::Estado::OK) {
    aplicarSincronia(utc, fracaoDesde(viradaUs));
    proximaSincronia = agoraMs + config::RTC_SINCRONIA_MS;
  } else {
    tratarSemHora(e);
    proximaSincronia = agoraMs + config::RTC_VERIFICACAO_MS;
  }
}

// Gravação pendente: espera o começo de um segundo do relógio do sistema (sem
// bloquear) e grava esse segundo no DS3231.
void tentarGravacao() {
  timeval tv{};
  gettimeofday(&tv, nullptr);
  if (tv.tv_usec > static_cast<suseconds_t>(config::RTC_FOLGA_VIRADA_MS) * 1000) return;
  int64_t utc = 0;
  uint8_t seg = 0;
  if (gravarRtc(tv.tv_sec)) {
    rtc.gravacaoPendente = false;
    lerTudo(utc, seg);
    char iso[calendario::TAM_ISO];
    calendario::formatarIso(tv.tv_sec, iso);
    Serial.printf("[RTC] DS3231 gravado com a hora do sistema: %s\n", iso);
    proximaSincronia = millis() + config::RTC_SINCRONIA_MS;
  } else {
    lerTudo(utc, seg);
    proximaGravacao = millis() + config::RTC_VERIFICACAO_MS;
  }
}

void verificar() {
  int64_t utc = 0;
  uint8_t seg = 0;
  const ds3231::Estado e = lerTudo(utc, seg);
  if (e == ds3231::Estado::OK && fonte == Fonte::NENHUMA && !esperando) proximaSincronia = millis();
  tratarSemHora(e);
}

}  // namespace

const char* nomeFonte(Fonte f) {
  switch (f) {
    case Fonte::NENHUMA: return "nenhuma";
    case Fonte::MANUAL: return "manual";
    case Fonte::HERDADA: return "herdada";
    case Fonte::RTC: return "rtc";
  }
  return "?";
}

void iniciar() {
  // Uma escrita na NVS por boot (mesmo esquema do contador do nó).
  Preferences nvs;
  nvs.begin(NVS_NAMESPACE, false);
  bootAtual = static_cast<uint16_t>(nvs.getUShort(NVS_CHAVE_BOOT, 0) + 1);  // dá a volta em 65535
  nvs.putUShort(NVS_CHAVE_BOOT, bootAtual);
  nvs.end();

  esp_reset_reason_t motivo = esp_reset_reason();
  if (resetMantemHora(motivo) && marcaPresente() && plausivel(time(nullptr))) {
    fonte = Fonte::HERDADA;
  } else {
    fonte = Fonte::NENHUMA;
    apagarMarca();
  }
  Serial.printf("[RELOGIO] boot %u, motivo do reset %d\n", bootAtual, static_cast<int>(motivo));

  // DS3231: lê; se a hora é confiável, espera a virada do segundo (até ~1 s,
  // antes do rádio: nada a atender ainda) e acerta o sistema nela.
  const uint64_t t0 = esp_timer_get_time();
  Wire.begin(config::RTC_PINO_SDA, config::RTC_PINO_SCL, config::RTC_FREQ_I2C);
  Wire.setTimeOut(config::RTC_TIMEOUT_I2C_MS);
  int64_t utc = 0;
  uint8_t seg = 0;
  ds3231::Estado e = lerTudo(utc, seg);
  if (e == ds3231::Estado::OK) {
    const uint32_t inicio = millis();
    bool virou = false;
    uint8_t s = seg;
    while (millis() - inicio <= config::RTC_ESPERA_VIRADA_MS) {
      delay(config::RTC_INTERVALO_CONSULTA_MS);
      if (!lerRegs(ds3231::REG_SEGUNDOS, &s, 1)) break;
      if (s != seg) {
        virou = true;
        break;
      }
    }
    if (virou) {
      const uint64_t viradaUs = esp_timer_get_time();
      e = lerTudo(utc, seg);
      if (e == ds3231::Estado::OK) aplicarSincronia(utc, fracaoDesde(viradaUs));
    } else {
      Serial.println("[RTC] o segundo do DS3231 nao virou no boot");
      lerTudo(utc, seg);  // SEM_RESPOSTA se foi o I²C
      if (rtc.estado == ds3231::Estado::OK) mudarEstado(ds3231::Estado::PARADO);
      e = rtc.estado;
    }
  }
  tratarSemHora(e);
  rtc.leituraBoot_us = static_cast<uint32_t>(esp_timer_get_time() - t0);
  Serial.printf("[RTC] boot: DS3231 %s, leitura em %lu us\n", ds3231::nomeEstado(rtc.estado),
                static_cast<unsigned long>(rtc.leituraBoot_us));

  proximaVerificacao = millis() + config::RTC_VERIFICACAO_MS;
  if (e == ds3231::Estado::OK) proximaSincronia = millis() + config::RTC_SINCRONIA_MS;
  else proximaSincronia = millis() + config::RTC_VERIFICACAO_MS;
  imprimirEstado();
}

void passo() {
  if (esperando) {
    continuarEspera();
    return;
  }
  if (rtc.gravacaoPendente && fonte != Fonte::NENHUMA && passou(proximaGravacao)) tentarGravacao();
  if (passou(proximaVerificacao)) {
    proximaVerificacao = millis() + config::RTC_VERIFICACAO_MS;
    verificar();
  }
  if (!esperando && !rtc.gravacaoPendente && passou(proximaSincronia)) comecarSincronia();
}

Instante agora() {
  timeval tv{};
  gettimeofday(&tv, nullptr);
  Instante i{};
  i.utc_s = tv.tv_sec;
  i.fonte = fonte;
  i.valida = fonte != Fonte::NENHUMA;
  i.desdeBoot_ms = desdeBootMs();
  i.boot = bootAtual;
  return i;
}

bool acertar(int64_t utc_s) {
  if (!plausivel(utc_s)) return false;
  Instante antes = agora();
  esperando = false;  // uma sincronia em curso perderia o sentido
  ajustarSistema(utc_s, 0);

  acerto.utc_s = utc_s;
  acerto.desdeBoot_ms = antes.desdeBoot_ms;
  acerto.havia = antes.valida;
  acerto.salto_s = antes.valida ? utc_s - antes.utc_s : 0;
  houveAcerto = true;
  fonte = Fonte::MANUAL;
  gravarMarca();

  // Logo depois do settimeofday: o DS3231 fica alinhado com o acerto (~1 ms).
  int64_t utc = 0;
  uint8_t seg = 0;
  if (gravarRtc(utc_s)) {
    rtc.gravacaoPendente = false;
    lerTudo(utc, seg);
    Serial.println("[RTC] acerto gravado no DS3231 (OSF zerada)");
  } else {
    rtc.gravacaoPendente = true;
    lerTudo(utc, seg);
    proximaGravacao = millis() + config::RTC_VERIFICACAO_MS;
    Serial.println("[RTC] ERRO: acerto nao gravado no DS3231; fica pendente");
  }
  proximaSincronia = millis() + config::RTC_SINCRONIA_MS;
  return true;
}

bool ultimoAcerto(Acerto& a) {
  if (houveAcerto) a = acerto;
  return houveAcerto;
}

EstadoRtc estadoRtc() { return rtc; }

void comandoHora(const char* argumento) {
  if (argumento == nullptr || argumento[0] == '\0') {
    imprimirEstado();
    return;
  }
  int64_t utc = 0;
  if (!calendario::interpretar(argumento, utc)) {
    Serial.println("[RELOGIO] formato invalido. Use: hora 1791297000  ou  hora 2026-10-06T14:30:00Z");
    return;
  }
  if (!acertar(utc)) {
    char min[calendario::TAM_ISO], max[calendario::TAM_ISO];
    calendario::formatarIso(config::HORA_MINIMA_UTC, min);
    calendario::formatarIso(config::HORA_MAXIMA_UTC, max);
    Serial.printf("[RELOGIO] hora fora da faixa plausivel [%s, %s)\n", min, max);
    return;
  }
  if (acerto.havia)
    Serial.printf("[RELOGIO] acertada; ajuste de %+lld s\n", static_cast<long long>(acerto.salto_s));
  else
    Serial.println("[RELOGIO] acertada (antes: invalida)");
  imprimirEstado();
}

void comandoRtc(const char*) {
  // Só leitura, sem mexer no estado: "[RTC] leitura,<epoch do DS3231>,<estado>,<sistema_us>,<temperatura>".
  // epoch = -1 se a hora do DS3231 não existir; sistema_us = relógio do sistema logo após a leitura.
  uint8_t r[ds3231::TAM_LEITURA];
  const bool ok = lerRegs(ds3231::REG_SEGUNDOS, r, sizeof(r));
  const int64_t sis = sistemaUs();
  if (!ok) {
    Serial.printf("[RTC] leitura,-1,sem_resposta,%lld,\n", static_cast<long long>(sis));
    return;
  }
  uint8_t hora[ds3231::TAM_HORA];
  memcpy(hora, r, sizeof(hora));
  int64_t utc = -1, t = 0;
  if (ds3231::decodificar(hora, t)) utc = t;
  const ds3231::Estado e =
      ds3231::avaliar(true, hora, r[ds3231::REG_STATUS], config::HORA_MINIMA_UTC, config::HORA_MAXIMA_UTC, t);
  char temp[12];
  textoTemperatura(ds3231::temperaturaC100(r[ds3231::REG_TEMP_MSB], r[ds3231::REG_TEMP_MSB + 1]), temp);
  Serial.printf("[RTC] leitura,%lld,%s,%lld,%s\n", static_cast<long long>(utc), ds3231::nomeEstado(e),
                static_cast<long long>(sis), temp);
}

void imprimirEstado() {
  Instante i = agora();
  char iso[calendario::TAM_ISO];
  calendario::formatarIso(i.utc_s, iso);
  Serial.printf("[RELOGIO] utc=%s epoch=%lld valida=%d fonte=%s boot=%u desde_boot_ms=%llu\n",
                i.valida ? iso : "invalida", static_cast<long long>(i.utc_s), i.valida, nomeFonte(i.fonte), i.boot,
                static_cast<unsigned long long>(i.desdeBoot_ms));
  char temp[12] = "-";
  if (rtc.temTemperatura) textoTemperatura(rtc.temperatura_c100, temp);
  char sinc[calendario::TAM_ISO] = "-";
  if (rtc.sincronizou) calendario::formatarIso(rtc.ultimaSincronia_utc, sinc);
  Serial.printf("[RTC] estado=%s temperatura=%s ultima_sincronia=%s ajuste_ms=%ld falhas=%lu pendente=%d "
                "leitura_boot_us=%lu\n",
                ds3231::nomeEstado(rtc.estado), temp, sinc, static_cast<long>(rtc.ultimoAjuste_ms),
                static_cast<unsigned long>(rtc.falhas), rtc.gravacaoPendente,
                static_cast<unsigned long>(rtc.leituraBoot_us));
}

}  // namespace relogio
