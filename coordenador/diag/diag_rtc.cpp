// Diagnóstico do módulo RTC (DS3231, placa HW-084) — Etapa 6, primeiro contato.
// Fora do src/: não entra no firmware de produção (env diag_rtc).
// SÓ LÊ: não escreve em nenhum registrador do DS3231 nem na EEPROM.
//
// 1. Varre o barramento I²C (endereços 0x08–0x77) e lista quem responde.
//    Esperado: DS3231 em 0x68 (datasheet DS3231, "I2C Serial Data Bus":
//    endereço 1101000) e a EEPROM AT24C32 em 0x50–0x57 (datasheet AT24C32:
//    1010 A2 A1 A0; no módulo, A0–A2 ficam em nível alto → 0x57).
// 2. A cada 5 s lê os registradores 00h–12h do DS3231 e mostra hora, status
//    (OSF), controle (EOSC) e o sensor de temperatura interno.
//
// Mapa de registradores: datasheet DS3231 (Analog Devices), Figure 1
// "Timekeeping Registers", "Control Register (0Eh)", "Status Register (0Fh)",
// "Temperature Registers (11h–12h)".
// https://www.analog.com/media/en/technical-documentation/data-sheets/DS3231.pdf
//
// I²C: Wire nos pinos padrão da DOIT DevKit V1 (variants/doitESP32devkitV1/
// pins_arduino.h: SDA = 21, SCL = 22), 100 kHz.
// https://docs.espressif.com/projects/arduino-esp32/en/latest/api/i2c.html
#include <Arduino.h>
#include <Wire.h>

namespace {

constexpr uint8_t END_DS3231 = 0x68;
constexpr uint32_t FREQ_I2C = 100000;
constexpr uint32_t INTERVALO_MS = 5000;

uint8_t deBcd(uint8_t v) { return static_cast<uint8_t>((v >> 4) * 10 + (v & 0x0F)); }

void varrer() {
  Serial.println("[RTC] varredura I2C (0x08-0x77):");
  int achados = 0;
  for (uint8_t a = 0x08; a <= 0x77; a++) {
    Wire.beginTransmission(a);
    if (Wire.endTransmission() == 0) {
      const char* nome = a == END_DS3231 ? "DS3231" : (a >= 0x50 && a <= 0x57) ? "EEPROM (AT24C32?)" : "?";
      Serial.printf("[RTC]   0x%02X  %s\n", a, nome);
      achados++;
    }
  }
  Serial.printf("[RTC] %d dispositivo(s)\n", achados);
}

// Lê n registradores a partir de 'inicio'. false se o DS3231 não responder.
bool lerRegs(uint8_t inicio, uint8_t* buf, uint8_t n) {
  Wire.beginTransmission(END_DS3231);
  Wire.write(inicio);
  if (Wire.endTransmission(false) != 0) return false;  // repeated start
  if (Wire.requestFrom(END_DS3231, n) != n) return false;
  for (uint8_t i = 0; i < n; i++) buf[i] = static_cast<uint8_t>(Wire.read());
  return true;
}

void lerRelogio() {
  uint8_t r[0x13];
  uint32_t t0 = micros();
  bool ok = lerRegs(0x00, r, sizeof(r));
  uint32_t dt = micros() - t0;
  if (!ok) {
    Serial.println("[RTC] ERRO: o DS3231 nao respondeu em 0x68");
    return;
  }

  Serial.print("[RTC] regs 00-12:");
  for (uint8_t i = 0; i < sizeof(r); i++) Serial.printf(" %02X", r[i]);
  Serial.printf("  (%lu us)\n", static_cast<unsigned long>(dt));

  // 02h: bit 6 = 12/24 h (1 = 12 h). Em 24 h, bits 5–4 = dezenas.
  bool modo12h = r[0x02] & 0x40;
  uint8_t hora = modo12h ? deBcd(r[0x02] & 0x1F) : deBcd(r[0x02] & 0x3F);
  // 05h: bit 7 = século; bits 4–0 = mês em BCD. 06h: ano 00–99.
  bool seculo = r[0x05] & 0x80;
  Serial.printf("[RTC] hora: 20%02u-%02u-%02u %02u:%02u:%02u  dia_semana=%u  seculo=%d  modo=%s%s\n",
                deBcd(r[0x06]), deBcd(r[0x05] & 0x1F), deBcd(r[0x04] & 0x3F), hora, deBcd(r[0x01] & 0x7F),
                deBcd(r[0x00] & 0x7F), r[0x03] & 0x07, seculo, modo12h ? "12h" : "24h",
                modo12h ? ((r[0x02] & 0x20) ? " PM" : " AM") : "");

  // 0Eh: bit 7 = /EOSC (1 = oscilador PARA quando só na bateria).
  // 0Fh: bit 7 = OSF (oscilador parou em algum momento), bit 3 = EN32kHz, bit 2 = BSY.
  uint8_t ctl = r[0x0E], st = r[0x0F];
  Serial.printf("[RTC] controle=0x%02X (EOSC=%d INTCN=%d)  status=0x%02X (OSF=%d EN32kHz=%d BSY=%d A2F=%d A1F=%d)  aging=%d\n",
                ctl, (ctl >> 7) & 1, (ctl >> 2) & 1, st, (st >> 7) & 1, (st >> 3) & 1, (st >> 2) & 1, (st >> 1) & 1,
                st & 1, static_cast<int8_t>(r[0x10]));

  // 11h: parte inteira em complemento de 2; 12h bits 7–6: frações de 0,25 °C.
  float temp = static_cast<int8_t>(r[0x11]) + (r[0x12] >> 6) * 0.25f;
  Serial.printf("[RTC] temperatura interna: %.2f C\n", temp);

  if (st & 0x80)
    Serial.println("[RTC] OSF = 1: o oscilador parou desde o ultimo acerto -> hora NAO confiavel");
  else
    Serial.println("[RTC] OSF = 0: o oscilador nao parou -> hora confiavel (se foi acertada um dia)");
}

}  // namespace

void setup() {
  Serial.begin(115200);
  delay(300);
  Serial.println();
  Serial.println("[RTC] diag_rtc - so leitura");
  Wire.begin(SDA, SCL, FREQ_I2C);
  varrer();
  lerRelogio();
}

void loop() {
  static uint32_t proximo = millis() + INTERVALO_MS;
  if ((int32_t)(millis() - proximo) >= 0) {
    proximo += INTERVALO_MS;
    lerRelogio();
  }
}
