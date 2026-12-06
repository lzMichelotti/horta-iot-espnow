#include "ds3231.h"

#include <calendario.h>

namespace ds3231 {

bool bcdValido(uint8_t v) { return (v >> 4) <= 9 && (v & 0x0F) <= 9; }

uint8_t deBcd(uint8_t v) { return static_cast<uint8_t>((v >> 4) * 10 + (v & 0x0F)); }

uint8_t paraBcd(uint8_t v) { return static_cast<uint8_t>(((v / 10) << 4) | (v % 10)); }

bool decodificar(const uint8_t (&r)[TAM_HORA], int64_t& utc_s) {
  // Máscaras: bits que não fazem parte do valor (datasheet, Figure 1).
  const uint8_t seg = r[0] & 0x7F, min = r[1] & 0x7F, dia = r[4] & 0x3F, mes = r[5] & 0x1F, ano = r[6];
  if (!bcdValido(seg) || !bcdValido(min) || !bcdValido(dia) || !bcdValido(mes) || !bcdValido(ano)) return false;

  uint8_t hora;
  if (r[2] & bit::MODO_12H) {
    const uint8_t h12 = r[2] & 0x1F;
    if (!bcdValido(h12)) return false;
    const uint8_t h = deBcd(h12);
    if (h < 1 || h > 12) return false;
    hora = static_cast<uint8_t>(h % 12 + ((r[2] & bit::PM) ? 12 : 0));
  } else {
    const uint8_t h24 = r[2] & 0x3F;
    if (!bcdValido(h24)) return false;
    hora = deBcd(h24);
  }

  calendario::DataHora d{};
  d.ano = 2000 + deBcd(ano) + ((r[5] & bit::SECULO) ? 100 : 0);
  d.mes = deBcd(mes);
  d.dia = deBcd(dia);
  d.hora = hora;
  d.minuto = deBcd(min);
  d.segundo = deBcd(seg);
  if (!calendario::dataValida(d)) return false;
  utc_s = calendario::paraEpoch(d);
  return true;
}

bool codificar(int64_t utc_s, uint8_t (&r)[TAM_HORA]) {
  const calendario::DataHora d = calendario::deEpoch(utc_s);
  if (d.ano < 2000 || d.ano > 2199) return false;
  const int32_t aa = d.ano - 2000;
  r[0] = paraBcd(d.segundo);
  r[1] = paraBcd(d.minuto);
  r[2] = paraBcd(d.hora);  // bit 6 = 0: modo 24 h
  r[3] = diaDaSemana(utc_s);
  r[4] = paraBcd(d.dia);
  r[5] = static_cast<uint8_t>(paraBcd(d.mes) | (aa >= 100 ? bit::SECULO : 0));
  r[6] = paraBcd(static_cast<uint8_t>(aa % 100));
  return true;
}

uint8_t diaDaSemana(int64_t utc_s) {
  // 1970-01-01 foi uma quinta-feira (4 na numeração ISO).
  int64_t dias = utc_s / calendario::SEGUNDOS_POR_DIA;
  if (utc_s < 0 && utc_s % calendario::SEGUNDOS_POR_DIA != 0) dias--;
  int64_t k = (dias + 3) % 7;
  if (k < 0) k += 7;
  return static_cast<uint8_t>(k + 1);
}

int16_t temperaturaC100(uint8_t msb, uint8_t lsb) {
  return static_cast<int16_t>(static_cast<int8_t>(msb) * 100 + (lsb >> 6) * 25);
}

const char* nomeEstado(Estado e) {
  switch (e) {
    case Estado::NAO_LIDO: return "nao_lido";
    case Estado::OK: return "ok";
    case Estado::PARADO: return "parado";
    case Estado::SEM_RESPOSTA: return "sem_resposta";
    case Estado::HORA_INVALIDA: return "hora_invalida";
  }
  return "?";
}

Estado avaliar(bool respondeu, const uint8_t (&hora)[TAM_HORA], uint8_t status, int64_t minimo, int64_t maximo,
               int64_t& utc_s) {
  if (!respondeu) return Estado::SEM_RESPOSTA;
  // OSF antes da hora: com o oscilador parado, qualquer hora lida é suspeita,
  // mesmo que pareça plausível (ela parou e voltou a contar de onde estava).
  if (status & bit::OSF) return Estado::PARADO;
  int64_t t = 0;
  if (!decodificar(hora, t) || t < minimo || t >= maximo) return Estado::HORA_INVALIDA;
  utc_s = t;
  return Estado::OK;
}

}  // namespace ds3231
