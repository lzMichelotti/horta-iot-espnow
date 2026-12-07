// BLE só pelo controlador (VHCI), sem pilha. Base: experimentos/radio/src/hci.h
// (auditoria de 13/10), com scan response e o endereço/tipo de cada relatório.
// Comandos e eventos HCI: Bluetooth Core Specification v4.2, Vol 2, Part E
// (o ESP32 é "compliant with Bluetooth v4.2 BR/EDR and Bluetooth LE",
// ESP32 Series Datasheet v5.3, seção 3.6).
#pragma once

#include <cstddef>
#include <cstdint>

namespace hci {

constexpr uint16_t SET_EVENT_MASK = 0x0C01;
constexpr uint16_t RESET = 0x0C03;
constexpr uint16_t LE_SET_ADV_PARAM = 0x2006;
constexpr uint16_t LE_SET_ADV_DATA = 0x2008;
constexpr uint16_t LE_SET_SCAN_RSP_DATA = 0x2009;
constexpr uint16_t LE_SET_ADV_ENABLE = 0x200A;
constexpr uint16_t LE_SET_SCAN_PARAM = 0x200B;
constexpr uint16_t LE_SET_SCAN_ENABLE = 0x200C;

// Tipos de relatório (Core 4.2, Vol 2, Part E, 7.7.65.2)
constexpr uint8_t RELATORIO_ADV_IND = 0x00;
constexpr uint8_t RELATORIO_ADV_SCAN_IND = 0x02;
constexpr uint8_t RELATORIO_ADV_NONCONN_IND = 0x03;
constexpr uint8_t RELATORIO_SCAN_RSP = 0x04;

// Chamado na tarefa do controlador para cada LE Advertising Report. Não pode bloquear.
using Relatorio = void (*)(uint8_t tipo, const uint8_t* endereco, const uint8_t* dados, uint8_t tamanho,
                           int8_t rssi);

bool iniciar(Relatorio relatorio = nullptr);
uint8_t comando(uint16_t opcode, const uint8_t* parametros, uint8_t tamanho, uint32_t esperaMs = 500);
void desligar();

}  // namespace hci
