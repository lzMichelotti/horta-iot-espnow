// Testes do DS3231 (coordenador/lib/ds3231): BCD, conversão de hora,
// século, dia da semana, temperatura e regras de validade. Rodados no PC:
//   cd coordenador && pio test -e native -f test_ds3231
// Epochs e dias da semana de referência conferidos com o datetime do Python (UTC).
#include <unity.h>

#include <ds3231.h>

using namespace ds3231;

void setUp() {}
void tearDown() {}

constexpr int64_t MIN = 1767225600;  // 2026-01-01T00:00:00Z (config::HORA_MINIMA_UTC)
constexpr int64_t MAX = 4102444800;  // 2100-01-01T00:00:00Z (config::HORA_MAXIMA_UTC)

// ---------------------------------------------------------------- BCD
void test_bcd_ida_e_volta() {
  for (uint8_t v = 0; v < 100; v++) {
    uint8_t b = paraBcd(v);
    TEST_ASSERT_TRUE(bcdValido(b));
    TEST_ASSERT_EQUAL_UINT8(v, deBcd(b));
  }
  TEST_ASSERT_EQUAL_HEX8(0x59, paraBcd(59));
  TEST_ASSERT_EQUAL_HEX8(0x07, paraBcd(7));
}

void test_bcd_invalido() {
  TEST_ASSERT_FALSE(bcdValido(0x0A));
  TEST_ASSERT_FALSE(bcdValido(0xA0));
  TEST_ASSERT_FALSE(bcdValido(0xFF));
}

// ---------------------------------------------------------------- Hora
void test_decodifica_leitura_real_de_fabrica() {
  // Leitura de 06/12/2026 no diag_rtc (módulo nunca acertado): 2000-01-01 00:02:36.
  const uint8_t r[TAM_HORA] = {0x36, 0x02, 0x00, 0x01, 0x01, 0x01, 0x00};
  int64_t t = 0;
  TEST_ASSERT_TRUE(decodificar(r, t));
  TEST_ASSERT_EQUAL_INT64(946684800 + 156, t);
}

void test_codifica_e_decodifica() {
  uint8_t r[TAM_HORA];
  TEST_ASSERT_TRUE(codificar(1796571045, r));  // 2026-12-06T15:30:45Z, domingo
  const uint8_t esperado[TAM_HORA] = {0x45, 0x30, 0x15, 7, 0x06, 0x12, 0x26};
  TEST_ASSERT_EQUAL_HEX8_ARRAY(esperado, r, TAM_HORA);
  int64_t t = 0;
  TEST_ASSERT_TRUE(decodificar(r, t));
  TEST_ASSERT_EQUAL_INT64(1796571045, t);
}

void test_seculo() {
  uint8_t r[TAM_HORA];
  TEST_ASSERT_TRUE(codificar(4102444799, r));  // 2099-12-31T23:59:59Z
  TEST_ASSERT_EQUAL_HEX8(0x12, r[5]);           // sem o bit de século
  TEST_ASSERT_EQUAL_HEX8(0x99, r[6]);
  TEST_ASSERT_TRUE(codificar(4102444800, r));  // 2100-01-01T00:00:00Z
  TEST_ASSERT_EQUAL_HEX8(0x81, r[5]);           // século + janeiro
  TEST_ASSERT_EQUAL_HEX8(0x00, r[6]);
  int64_t t = 0;
  TEST_ASSERT_TRUE(decodificar(r, t));
  TEST_ASSERT_EQUAL_INT64(4102444800, t);
}

void test_codificar_fora_da_faixa_do_chip() {
  uint8_t r[TAM_HORA] = {1, 2, 3, 4, 5, 6, 7};
  TEST_ASSERT_FALSE(codificar(946684799, r));  // 1999-12-31T23:59:59Z
  TEST_ASSERT_EQUAL_UINT8(1, r[0]);            // intocado
}

void test_bissexto() {
  uint8_t r[TAM_HORA];
  TEST_ASSERT_TRUE(codificar(1835438400, r));  // 2028-02-29T12:00:00Z, terça
  TEST_ASSERT_EQUAL_HEX8(0x29, r[4]);
  TEST_ASSERT_EQUAL_HEX8(0x02, r[5]);
  TEST_ASSERT_EQUAL_UINT8(2, r[3]);
  // 29/02/2026 não existe.
  const uint8_t inexistente[TAM_HORA] = {0x00, 0x00, 0x12, 1, 0x29, 0x02, 0x26};
  int64_t t = 0;
  TEST_ASSERT_FALSE(decodificar(inexistente, t));
}

void test_modo_12h() {
  int64_t t = 0;
  // 12 h, PM, 03:30:45 → 15:30:45 de 2026-12-06.
  const uint8_t pm[TAM_HORA] = {0x45, 0x30, 0x40 | 0x20 | 0x03, 7, 0x06, 0x12, 0x26};
  TEST_ASSERT_TRUE(decodificar(pm, t));
  TEST_ASSERT_EQUAL_INT64(1796571045, t);
  // 12 AM = meia-noite.
  const uint8_t meiaNoite[TAM_HORA] = {0x00, 0x00, 0x40 | 0x12, 7, 0x06, 0x12, 0x26};
  TEST_ASSERT_TRUE(decodificar(meiaNoite, t));
  TEST_ASSERT_EQUAL_INT64(1796571045 - 15 * 3600 - 30 * 60 - 45, t);
  // 13 no modo 12 h não existe.
  const uint8_t treze[TAM_HORA] = {0x00, 0x00, 0x40 | 0x13, 7, 0x06, 0x12, 0x26};
  TEST_ASSERT_FALSE(decodificar(treze, t));
}

void test_campos_impossiveis() {
  int64_t t = 0;
  const uint8_t segundoA[TAM_HORA] = {0x5A, 0x00, 0x00, 1, 0x01, 0x01, 0x26};
  TEST_ASSERT_FALSE(decodificar(segundoA, t));
  const uint8_t mes13[TAM_HORA] = {0x00, 0x00, 0x00, 1, 0x01, 0x13, 0x26};
  TEST_ASSERT_FALSE(decodificar(mes13, t));
  const uint8_t hora24[TAM_HORA] = {0x00, 0x00, 0x24, 1, 0x01, 0x01, 0x26};
  TEST_ASSERT_FALSE(decodificar(hora24, t));
  const uint8_t dia0[TAM_HORA] = {0x00, 0x00, 0x00, 1, 0x00, 0x01, 0x26};
  TEST_ASSERT_FALSE(decodificar(dia0, t));
}

void test_dia_da_semana() {
  TEST_ASSERT_EQUAL_UINT8(4, diaDaSemana(0));           // 1970-01-01, quinta
  TEST_ASSERT_EQUAL_UINT8(6, diaDaSemana(946684800));   // 2000-01-01, sábado
  TEST_ASSERT_EQUAL_UINT8(7, diaDaSemana(1796571045));  // 2026-12-06, domingo
  TEST_ASSERT_EQUAL_UINT8(5, diaDaSemana(4102444800));  // 2100-01-01, sexta
}

void test_temperatura() {
  TEST_ASSERT_EQUAL_INT16(2725, temperaturaC100(0x1B, 0x40));  // diag_rtc de 06/12: 27,25 °C
  TEST_ASSERT_EQUAL_INT16(2700, temperaturaC100(0x1B, 0x00));
  TEST_ASSERT_EQUAL_INT16(-1825, temperaturaC100(0xED, 0xC0));  // −19 + 0,75 (datasheet: complemento de 2)
}

// ---------------------------------------------------------------- Validade
void test_estado_ok() {
  uint8_t r[TAM_HORA];
  codificar(1796571045, r);
  int64_t t = 0;
  TEST_ASSERT_EQUAL(Estado::OK, avaliar(true, r, 0x08, MIN, MAX, t));  // EN32kHz ligado não importa
  TEST_ASSERT_EQUAL_INT64(1796571045, t);
}

void test_estado_sem_resposta() {
  uint8_t r[TAM_HORA];
  codificar(1796571045, r);
  int64_t t = 0;
  TEST_ASSERT_EQUAL(Estado::SEM_RESPOSTA, avaliar(false, r, 0x00, MIN, MAX, t));
}

void test_estado_parado_vence_hora_plausivel() {
  uint8_t r[TAM_HORA];
  codificar(1796571045, r);
  int64_t t = 0;
  TEST_ASSERT_EQUAL(Estado::PARADO, avaliar(true, r, 0x88, MIN, MAX, t));  // status de fábrica: OSF = 1
  TEST_ASSERT_EQUAL_INT64(0, t);
}

void test_estado_hora_fora_da_faixa() {
  // De fábrica, mas com a OSF já zerada: 2000 está antes de 2026.
  const uint8_t fabrica[TAM_HORA] = {0x36, 0x02, 0x00, 0x01, 0x01, 0x01, 0x00};
  int64_t t = 0;
  TEST_ASSERT_EQUAL(Estado::HORA_INVALIDA, avaliar(true, fabrica, 0x08, MIN, MAX, t));
  uint8_t r[TAM_HORA];
  codificar(MAX, r);  // 2100-01-01: o limite é exclusivo
  TEST_ASSERT_EQUAL(Estado::HORA_INVALIDA, avaliar(true, r, 0x00, MIN, MAX, t));
  codificar(MIN, r);
  TEST_ASSERT_EQUAL(Estado::OK, avaliar(true, r, 0x00, MIN, MAX, t));
}

void test_estado_hora_inexistente() {
  const uint8_t lixo[TAM_HORA] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};  // barramento em nível alto
  int64_t t = 0;
  TEST_ASSERT_EQUAL(Estado::HORA_INVALIDA, avaliar(true, lixo, 0x00, MIN, MAX, t));
}

void test_nomes() {
  TEST_ASSERT_EQUAL_STRING("ok", nomeEstado(Estado::OK));
  TEST_ASSERT_EQUAL_STRING("parado", nomeEstado(Estado::PARADO));
  TEST_ASSERT_EQUAL_STRING("sem_resposta", nomeEstado(Estado::SEM_RESPOSTA));
  TEST_ASSERT_EQUAL_STRING("hora_invalida", nomeEstado(Estado::HORA_INVALIDA));
  TEST_ASSERT_EQUAL_STRING("nao_lido", nomeEstado(Estado::NAO_LIDO));
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_bcd_ida_e_volta);
  RUN_TEST(test_bcd_invalido);
  RUN_TEST(test_decodifica_leitura_real_de_fabrica);
  RUN_TEST(test_codifica_e_decodifica);
  RUN_TEST(test_seculo);
  RUN_TEST(test_codificar_fora_da_faixa_do_chip);
  RUN_TEST(test_bissexto);
  RUN_TEST(test_modo_12h);
  RUN_TEST(test_campos_impossiveis);
  RUN_TEST(test_dia_da_semana);
  RUN_TEST(test_temperatura);
  RUN_TEST(test_estado_ok);
  RUN_TEST(test_estado_sem_resposta);
  RUN_TEST(test_estado_parado_vence_hora_plausivel);
  RUN_TEST(test_estado_hora_fora_da_faixa);
  RUN_TEST(test_estado_hora_inexistente);
  RUN_TEST(test_nomes);
  return UNITY_END();
}
