"""Parte B da resposta à revisão da ERRC: tempo no ar, carga por envio e
orçamento de enlace de cada tecnologia para o pacote assinado de 42 B
(docs/avaliacao_protocolos.md). Tudo CALCULADO a partir de datasheets e
documentos oficiais (fonte em cada constante); nada aqui é medição.

uso: python ferramentas/comparar_protocolos.py
"""
import math

PL = 42  # PacoteAssinado v3 (comum/protocolo/src/protocolo.h, static_assert)


def fmt(x, casas=2):
    return f"{x:.{casas}f}".replace(".", ",")


# ------------------------------------------------------------------ ESP-NOW (802.11b, 1 Mbps)
# Quadro: 43 B fixos + carga (ESP-IDF v5.5, ESP-NOW, "Frame Format"; docs/protocolo.md 9).
# PHY DSSS 1 Mbps, preâmbulo longo + PLCP = 192 µs; 8 µs por byte (IEEE 802.11, docs/protocolo.md 9).
# ACK 802.11 = 14 B, depois de um SIFS de 10 µs.
def toa_espnow_us(carga):
    return 192 + 8 * (43 + carga)


ACK_US = 192 + 8 * 14
SIFS_US = 10
TX_80211B_MA = 240  # ESP32 Series Datasheet v5.3, tab. 5-4 (TX 802.11b 1 Mbps, +19,5 dBm)
RX_MA = (95, 100)   # idem, RX 802.11b/g/n


# ------------------------------------------------------------------ LoRa (SX1276 Rev. 7, seção 4.1.1.7)
def toa_lora_ms(sf, bw_hz=125e3, pl=PL, cr=1, preambulo=8, cabecalho=True, crc=True):
    ts = (2 ** sf) / bw_hz * 1000  # ms
    de = 1 if ts > 16 else 0  # "Its use is mandated when the symbol duration exceeds 16ms"
    ih = 0 if cabecalho else 1
    n = 8 + max(math.ceil((8 * pl - 4 * sf + 28 + 16 * crc - 20 * ih) / (4 * (sf - 2 * de))) * (cr + 4), 0)
    return (preambulo + 4.25) * ts + n * ts, ts, de


# Correntes de TX (mA): SX1276 Rev. 7, tab. 6 (IDDT, PA_BOOST): +20 dBm 120, +17 dBm 87.
# SX1262 DS.SX1261-2 Rev. 1.2, tab. 3-6 (915 MHz, PA de +22 dBm): +22 dBm 118, +14 dBm 90.
LORA_TX = {"SX1276 +20 dBm": 120, "SX1276 +17 dBm": 87, "SX1262 +22 dBm": 118, "SX1262 +14 dBm": 90}
# Sensibilidade SX1276, banda 1, 125 kHz (Rev. 7, tab. 10, RFS_L125_HF): SF7 −123 ... SF12 −136 dBm.
SENS_SX1276 = {7: -123, 8: -126, 9: -129, 10: -132, 11: -133, 12: -136}
# Durante o tempo no ar o ESP32 pode esperar em light sleep (0,8 mA) ou ativo (30–68 mA),
# ESP32 Series Datasheet v5.3, tab. 4-2.
ESP32_ESPERA_MA = (0.8, 68)

# ------------------------------------------------------------------ 802.15.4 (Zigbee)
# PHY O-QPSK 2,4 GHz: 250 kb/s = 32 µs por byte; PSDU de até 127 B (IEEE 802.15.4;
# Wikipedia "IEEE 802.15.4" consultada em 26/11/2026; norma não acessada). SHR (preâmbulo
# 4 B + SFD 1 B) + PHR 1 B = 6 B: valor da norma, NÃO conferido na fonte primária (TODO).
# Cabeçalhos MAC/NWK/APS e segurança do Zigbee: NÃO verificados (TODO); usa-se uma faixa
# de 11 B (só MAC com endereços curtos + FCS) a 60 B (com NWK, APS e segurança), hipótese.
def toa_154_us(sobrecarga):
    return 32 * (6 + sobrecarga + PL)


# ESP32-H2 Datasheet v1.3, tab. 5-7 (pico): TX 802.15.4 @ 0 dBm 36 mA, @ 20 dBm 140 mA; RX 25 mA.
# ESP32-C6 Datasheet v1.6, tab. 5-9 (pico): TX @ 0 dBm 119 mA, @ 20 dBm 305 mA; RX 74 mA.
H2_TX = {"0 dBm": 36, "20 dBm": 140}

# ------------------------------------------------------------------ BLE 4.2 (anúncio legado)
# PDU de anúncio a 1 Mb/s: preâmbulo 1 + endereço de acesso 4 + cabeçalho 2 + AdvA 6 +
# AdvData ≤ 31 + CRC 3 = até 47 B (Bluetooth Core 4.2, Vol 6, Part B, 2.1 e 2.3; página
# oficial devolveu 403 em 26/11/2026: estrutura NÃO conferida na fonte, TODO). 3 canais por evento.
def toa_ble_us(advdata):
    return 8 * (1 + 4 + 2 + 6 + advdata + 3)


BLE_TX_MA = 130  # ESP32 Series Datasheet v5.3, tab. 5-4: TX BT/BLE, 0 dBm


def main():
    print("## Tempo no ar e carga de TX por envio do pacote de 42 B (CALCULADO)\n")
    print("| Tecnologia | Tempo no ar (ms) | Corrente de TX (mA) | Carga só do TX (mC) | Observação |")
    print("|---|---|---|---|---|")
    t = toa_espnow_us(PL) / 1000
    print(f"| ESP-NOW 1 Mbps (quadro de {43 + PL} B) | {fmt(t, 3)} | {TX_80211B_MA} | {fmt(t * TX_80211B_MA / 1000, 3)} "
          f"| + ACK {fmt(ACK_US / 1000, 3)} ms; ida e volta (leitura + ACK + confirmação de 68 B + ACK) "
          f"{fmt((toa_espnow_us(PL) + toa_espnow_us(25) + 2 * (ACK_US + SIFS_US)) / 1000, 2)} ms |")
    for taxa in (250, 500):
        tl = 8 * (43 + PL) / (taxa * 1000) * 1000
        print(f"| ESP-NOW Long Range {taxa} kbps | ≥ {fmt(tl, 2)} | {TX_80211B_MA} (hipótese: a do 802.11b) "
              f"| ≥ {fmt(tl * TX_80211B_MA / 1000, 3)} | só os bytes do quadro; o preâmbulo do LR não é documentado (TODO) |")
    for sf in (7, 9, 10, 12):
        tl, ts, de = toa_lora_ms(sf)
        cargas = [tl * i / 1000 for i in LORA_TX.values()]
        print(f"| LoRa SF{sf}/125 kHz, CR 4/5 (DE={de}) | {fmt(tl, 1)} | {min(LORA_TX.values())}–{max(LORA_TX.values())} "
              f"| {fmt(min(cargas), 1)}–{fmt(max(cargas), 1)} | só o rádio; o ESP32 esperando soma "
              f"{fmt(tl * ESP32_ESPERA_MA[0] / 1000, 2)}–{fmt(tl * ESP32_ESPERA_MA[1] / 1000, 1)} mC |")
    for s in (11, 60):
        tz = toa_154_us(s) / 1000
        print(f"| 802.15.4 / Zigbee (cabeçalhos {s} B, hipótese) | {fmt(tz, 2)} | {H2_TX['0 dBm']}–{H2_TX['20 dBm']} (ESP32-H2) "
              f"| {fmt(tz * H2_TX['0 dBm'] / 1000, 3)}–{fmt(tz * H2_TX['20 dBm'] / 1000, 3)} | exige outro chip |")
    tb = toa_ble_us(31) / 1000
    print(f"| BLE 4.2, anúncio de 31 B, 1 canal | {fmt(tb, 3)} | {BLE_TX_MA} | {fmt(tb * BLE_TX_MA / 1000, 3)} "
          f"| × 3 canais por evento; 42 B não cabem num anúncio (2 PDUs: anúncio + scan response) |")

    print("\n## LoRa: limite de 400 ms de ocupação (AU915, RP002-1.0.4, 2.8.2/2.8.3)\n")
    for sf in range(7, 13):
        tl, _, de = toa_lora_ms(sf)
        print(f"SF{sf}: {fmt(tl, 1)} ms {'(acima de 400 ms: não permitido com UplinkDwellTime = 1)' if tl > 400 else ''}")

    print("\n## Orçamento de enlace (potência máxima − sensibilidade) (CALCULADO a partir de datasheets)\n")
    print("| Tecnologia | Potência (dBm) | Sensibilidade (dBm) | Orçamento (dB) | Fonte |")
    print("|---|---|---|---|---|")
    linhas = [
        ("ESP-NOW 802.11b 1 Mbps", 19.5, -98, "ESP32 DS v5.3, tab. 5-6"),
        ("ESP-NOW Long Range", 19.5, -102, "−98 dBm + ganho de ~4 dB (ESP-IDF v5.5, Wi-Fi Driver, LR)"),
        ("BLE 4.2 (ESP32), 0 dBm", 0, -93, "ESP32 DS v5.3, tab. 5-11/5-12"),
        ("BLE 4.2 (ESP32), máx. +9 dBm", 9, -93, "idem"),
        ("802.15.4 (ESP32-H2), +20 dBm", 20, -102.5, "ESP32-H2 DS v1.3, características"),
        ("LoRa SX1276 SF7/125 kHz, +20 dBm", 20, SENS_SX1276[7], "SX1276 Rev. 7, tab. 6 e 10"),
        ("LoRa SX1276 SF12/125 kHz, +20 dBm", 20, SENS_SX1276[12], "idem"),
    ]
    for nome, p, s, fonte in linhas:
        print(f"| {nome} | {fmt(p, 1)} | {fmt(s, 1)} | {fmt(p - s, 1)} | {fonte} |")
    print("\nCada 6 dB a mais de orçamento dobram a distância no espaço livre (perda ∝ 20·log10(d)); "
          "perto do solo e com obstáculos a perda cresce mais rápido, por isso o alcance real é MEDIDO (A4).")


def b3():
    """Carga por ciclo e autonomia de cada tecnologia no nó de produção (seção B3).
    MEDIDO = ciclos de bancada (analisar_revisao.py a2/lr/a3); CALCULADO = LoRa."""
    import sys
    from pathlib import Path
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    import autonomia

    # Ciclo experimental ESP-NOW (A2, MEDIDO): 99,4 ms acordado, 35,3 ms de rádio → 2,97–7,85 mC.
    ESPNOW_EXP = (2.97, 7.85)
    # Parte fixa do ciclo experimental sem o rádio: (99,4 − 35,3) ms × CPU 30–68 mA (ESP32 DS v5.3, tab. 4-2)
    BASE_SEM_RADIO = (64.1 * 30 / 1000, 64.1 * 68 / 1000)
    perfis = {
        "ESP-NOW 1 Mbps (MEDIDO, A2)": ESPNOW_EXP,
        "ESP-NOW LR 250 kbps (MEDIDO, A4 bancada)": (3.17, 8.55),
        "Wi-Fi com associação, comum (MEDIDO, A2)": (41.75, 137.15),
        "Wi-Fi com associação, otimizado + PMK (MEDIDO, A2)": (5.93, 17.75),
        "BLE anúncio, 42 B (MEDIDO, A3)": (10.03, 31.39),
    }
    for sf in (7, 9, 12):
        tl, _, _ = toa_lora_ms(sf)
        tx = (tl * min(LORA_TX.values()) / 1000, tl * max(LORA_TX.values()) / 1000)
        espera = (tl * ESP32_ESPERA_MA[0] / 1000, tl * ESP32_ESPERA_MA[1] / 1000)
        perfis[f"LoRa P2P SF{sf} (CALCULADO, sem ACK)"] = (BASE_SEM_RADIO[0] + tx[0] + espera[0],
                                                           BASE_SEM_RADIO[1] + tx[1] + espera[1])
    util = 3000 * 0.8
    dorm = autonomia.soma(autonomia.DORMINDO_UA.values())
    base = autonomia.soma([autonomia.BASE_MC, autonomia.ESPERA_MC, autonomia.SOLO_MC])
    print("\n## B3 — carga por ciclo e autonomia no nó de produção (2400 mAh úteis de exemplo)\n")
    print("| Tecnologia | Carga do ciclo de rádio (mC) | mAh/dia a 15 min | Autonomia (dias) |")
    print("|---|---|---|---|")
    for nome, c in perfis.items():
        ciclo = (base[0] - ESPNOW_EXP[0] + c[0], base[1] - ESPNOW_EXP[1] + c[1])
        _, _, tot = autonomia.por_dia(96, ciclo, dorm)
        print(f"| {nome} | {fmt(c[0])}–{fmt(c[1])} | {fmt(tot[0])}–{fmt(tot[1])} | {fmt(util / tot[1], 0)}–{fmt(util / tot[0], 0)} |")


if __name__ == "__main__":
    main()
    b3()
