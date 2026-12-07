#include "rev.h"

#include <cstring>

namespace rev {

namespace {
// Chave de TESTE (pública, só para os experimentos de bancada).
const uint8_t CHAVE_TESTE[protocolo::TAMANHO_CHAVE] = {
    'c', 'h', 'a', 'v', 'e', '-', 'd', 'e', '-', 't', 'e', 's', 't', 'e', '-', 'r',
    'e', 'v', 'i', 's', 'a', 'o', '-', 'e', 'r', 'r', 'c', '-', '2', '0', '2', '6'};
}  // namespace

size_t montar(uint16_t boot, uint32_t seq, uint8_t* saida, uint16_t ponto, uint8_t modo) {
  protocolo::DadosLeitura d{};
  d.boot = boot;
  d.seq = seq;
  d.temperaturaC = 25.0f;
  d.estadoTemperatura = protocolo::Estado::OK;
  d.umidadeArPct = 60.0f;
  d.estadoUmidadeAr = protocolo::Estado::OK;
  d.soloMv = 1500.0f;
  d.estadoSolo = protocolo::Estado::OK;
  d.alimentacaoMv = 3900.0f;
  d.estadoAlimentacao = protocolo::Estado::OK;
  d.motivoBoot = 8;
  d.acordadoAntMs = ponto;
  d.tentativasAnt = modo;
  d.flags = protocolo::flag::SEM_ANTERIORES;
  protocolo::PacoteLeitura p = protocolo::montarLeitura(d);
  protocolo::PacoteAssinado a;
  if (!protocolo::assinar(p, CHAVE_TESTE, protocolo::hmacSha256, a)) return 0;
  memcpy(saida, &a, sizeof(a));
  return sizeof(a);
}

bool validar(const uint8_t* dados, size_t tamanho, protocolo::PacoteLeitura& p) {
  return protocolo::validar(dados, tamanho, CHAVE_TESTE, protocolo::hmacSha256, p) == protocolo::Rejeicao::NENHUMA;
}

size_t confirmar(uint16_t boot, uint32_t seq, uint8_t* saida) {
  protocolo::Confirmacao c{protocolo::VERSAO, static_cast<uint8_t>(protocolo::Tipo::CONFIRMACAO), boot, seq, 0};
  protocolo::ConfirmacaoAssinada a;
  if (!protocolo::assinarConfirmacao(c, CHAVE_TESTE, protocolo::hmacSha256, a)) return 0;
  memcpy(saida, &a, sizeof(a));
  return sizeof(a);
}

bool validarConfirmacao(const uint8_t* dados, size_t tamanho, uint16_t boot, uint32_t seq) {
  protocolo::Confirmacao c;
  return protocolo::validarConfirmacao(dados, tamanho, CHAVE_TESTE, protocolo::hmacSha256, boot, seq, c) ==
             protocolo::RejeicaoConfirmacao::NENHUMA &&
         c.boot == boot && c.seq == seq;
}

}  // namespace rev
