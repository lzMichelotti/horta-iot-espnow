// DS3231 (RTC do coordenador, Etapa 6): registradores, BCD e regras de
// validade da hora. C++ puro, sem I²C: compila no ESP32 e no PC (testes
// nativos). A comunicação fica em src/relogio.cpp.
//
// Fonte de cada número: datasheet DS3231 (Analog Devices, rev. 10),
// Figure 1 "Timekeeping Registers", "Control Register (0Eh)",
// "Status Register (0Fh)" e "Temperature Registers (11h–12h)".
// https://www.analog.com/media/en/technical-documentation/data-sheets/DS3231.pdf
#pragma once

#include <cstddef>
#include <cstdint>

namespace ds3231 {

// Endereço I²C de 7 bits: 1101000 ("I2C Serial Data Bus").
constexpr uint8_t ENDERECO = 0x68;

// ---------------------------------------------------------------- Registradores
constexpr uint8_t REG_SEGUNDOS = 0x00;  // 00h–06h: segundos, minutos, horas, dia da semana, dia, mês/século, ano
constexpr uint8_t REG_CONTROLE = 0x0E;
constexpr uint8_t REG_STATUS = 0x0F;
constexpr uint8_t REG_TEMP_MSB = 0x11;
constexpr size_t TAM_HORA = 7;      // 00h–06h
constexpr size_t TAM_LEITURA = 0x13;  // 00h–12h: hora, alarmes, controle, status, aging e temperatura

namespace bit {
constexpr uint8_t MODO_12H = 0x40;  // 02h, bit 6: 1 = 12 h (o firmware grava sempre 24 h)
constexpr uint8_t PM = 0x20;        // 02h, bit 5 no modo 12 h
constexpr uint8_t SECULO = 0x80;    // 05h, bit 7: muda quando o ano passa de 99 para 00
constexpr uint8_t EOSC = 0x80;      // 0Eh, bit 7 (ativo em 0): 1 = oscilador PARA quando só na bateria
constexpr uint8_t OSF = 0x80;       // 0Fh, bit 7: o oscilador parou em algum momento (1 no primeiro power-on)
}  // namespace bit

// ---------------------------------------------------------------- BCD
bool bcdValido(uint8_t v);           // os dois dígitos entre 0 e 9
uint8_t deBcd(uint8_t v);            // não valida: chamar bcdValido antes
uint8_t paraBcd(uint8_t v);          // v de 0 a 99

// ---------------------------------------------------------------- Hora
// 00h–06h → segundos UTC desde 1970. false se algum campo não for BCD válido
// ou a data não existir. Ano = 2000 + AA (+ 100 com o bit de século): o DS3231
// conta de 2000 a 2199 (o ajuste de ano bissexto vale até 2100, datasheet,
// "Clock and Calendar").
bool decodificar(const uint8_t (&r)[TAM_HORA], int64_t& utc_s);

// Segundos UTC → 00h–06h, em 24 h. false (r intocado) fora de 2000–2199.
bool codificar(int64_t utc_s, uint8_t (&r)[TAM_HORA]);

// Dia da semana gravado no 03h (o DS3231 só incrementa; o significado é
// definido pelo usuário): 1 = segunda … 7 = domingo (ISO 8601).
uint8_t diaDaSemana(int64_t utc_s);

// 11h (inteiro, complemento de 2) + 12h bits 7–6 (0,25 °C) → centésimos de °C.
int16_t temperaturaC100(uint8_t msb, uint8_t lsb);

// ---------------------------------------------------------------- Validade
enum class Estado : uint8_t {
  NAO_LIDO = 0,   // ainda não houve tentativa
  OK,             // respondeu, OSF = 0 e a hora é plausível
  PARADO,         // OSF = 1: o oscilador parou (pilha fora/fraca ou nunca acertado)
  SEM_RESPOSTA,   // erro no I²C (fio solto, módulo sem energia)
  HORA_INVALIDA,  // respondeu com OSF = 0, mas a hora não existe ou está fora da faixa plausível
};

const char* nomeEstado(Estado e);  // "nao_lido", "ok", "parado", "sem_resposta", "hora_invalida"

// Decide o estado de uma leitura. utc_s só tem sentido com Estado::OK.
// Faixa plausível [minimo, maximo): a mesma do acerto manual (config.h).
Estado avaliar(bool respondeu, const uint8_t (&hora)[TAM_HORA], uint8_t status, int64_t minimo, int64_t maximo,
               int64_t& utc_s);

}  // namespace ds3231
