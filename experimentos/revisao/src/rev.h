// Experimentos da resposta à revisão da ERRC (nov/2026): constantes e pacote
// comuns aos firmwares de teste. NÃO é firmware de produção.
//
// O pacote é o PacoteAssinado real (comum/protocolo, v3: 26 + 16 = 42 B), mas
// assinado com uma CHAVE DE TESTE fixa (abaixo), não com as chaves dos
// segredos.h: os experimentos não precisam dos segredos de produção. A exceção
// é o env exp_ataque, que usa a chave real do nó contra a COORD de produção.
#pragma once

#include <cstddef>
#include <cstdint>

#include <protocolo.h>

namespace rev {

constexpr uint8_t CANAL = 1;  // o mesmo da produção (no_sensor/src/config.h)

// Placas (papéis desde 22/11/2026, CLAUDE.md)
constexpr uint8_t MAC_COORD_AP[6] = {0x88, 0x57, 0x21, 0x70, 0x93, 0x71};
constexpr uint8_t MAC_COORD_STA[6] = {0x88, 0x57, 0x21, 0x70, 0x93, 0x70};
constexpr uint8_t MAC_NO_STA[6] = {0x88, 0x57, 0x21, 0x70, 0xa6, 0xec};
constexpr uint8_t MAC_DIFUSAO[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

// Rede de teste do coordenador experimental (só bancada, não é a da produção)
constexpr const char* SSID = "horta-exp";
constexpr const char* SENHA = "experimento-123";
constexpr uint16_t PORTA_UDP = 4210;
constexpr uint8_t IP_COORD[4] = {192, 168, 4, 1};  // padrão do SoftAP do ESP-IDF
constexpr uint8_t IP_NO[4] = {192, 168, 4, 50};     // IP fixo do modo "Wi-Fi rápido"

// Sinal da mula (A5): ESP-NOW de difusão com estes 4 bytes
constexpr uint8_t SINAL_MULA[4] = {'M', 'U', 'L', 'A'};

// Anúncio BLE dos experimentos: AD de fabricante com o ID 0xFFFF (reservado
// para testes, Bluetooth SIG Assigned Numbers) e 2 bytes de marca.
constexpr uint8_t MARCA_BLE[2] = {'H', 'R'};

// Campos do pacote usados como rótulo nos testes de alcance (A4):
// acordado_ant_ms = ponto, tentativas_ant = modo de rádio.

// Monta um PacoteAssinado (42 B) com leituras fixas e o (boot, seq) dados.
// Devolve o tamanho (42) ou 0 se a assinatura falhar.
size_t montar(uint16_t boot, uint32_t seq, uint8_t* saida, uint16_t ponto = 0, uint8_t modo = 0);

// Valida 42 B com a chave de teste.
bool validar(const uint8_t* dados, size_t tamanho, protocolo::PacoteLeitura& p);

// Confirmação assinada (25 B) "tudo até (boot, seq)".
size_t confirmar(uint16_t boot, uint32_t seq, uint8_t* saida);

// Valida uma confirmação recebida pelo nó.
bool validarConfirmacao(const uint8_t* dados, size_t tamanho, uint16_t boot, uint32_t seq);

}  // namespace rev
