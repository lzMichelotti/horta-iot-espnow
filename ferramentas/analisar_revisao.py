"""Análise dos testes de bancada da resposta à revisão da ERRC (docs/avaliacao_protocolos.md).

Lê as capturas de ferramentas/rodar_revisao.sh (dados/revisao_errc/<teste>/) e
imprime as tabelas em Markdown. Separa sempre MEDIDO (tempos, entrega) de
CALCULADO (carga = tempo medido × corrente do datasheet, faixa).

Uso:
  .venv/bin/python ferramentas/analisar_revisao.py a2      # ESP-NOW × Wi-Fi com associação
  .venv/bin/python ferramentas/analisar_revisao.py lr      # Long Range (bancada)
  .venv/bin/python ferramentas/analisar_revisao.py a3      # BLE
  .venv/bin/python ferramentas/analisar_revisao.py a5      # mula (dreno e escuta)
  .venv/bin/python ferramentas/analisar_revisao.py a6      # ataques, HTTPS, WPA3

Correntes (ESP32 Series Datasheet v5.3), as mesmas de docs/energia.md, seção 1:
  CPU ativa (modem-sleep, 240 MHz): 30–68 mA (tab. 4-2)
  rádio ligado: 30–100 mA (entre a CPU sozinha e a recepção, RX 95–100 mA, tab. 5-4)
ROM + bootloader: 36 ms (medido na Etapa 5, docs/energia.md seção 2; o horário do
PC nas capturas via usbipd tem atraso de lote e não serve para medir essa fase).
"""
import re
import statistics as st
import sys
from pathlib import Path

RAIZ = Path(__file__).resolve().parent.parent
DADOS = RAIZ / "dados" / "revisao_errc"
sys.path.insert(0, str(RAIZ / "ferramentas"))
import autonomia  # noqa: E402  (faixas de corrente dormindo e base do ciclo, Etapa 5)

ROM_MS = 36.0
CPU_MA = (30.0, 68.0)
RADIO_MA = (30.0, 100.0)
LINHA = re.compile(r"^\s*([\d.]+) (.*)$")
CAMPOS = ["modo", "seq", "ok", "ligar", "assoc", "ip", "enviar", "resp", "desligar", "fim", "extra1", "extra2"]


def ler(arquivo):
    """Lista de (t_pc, texto) de uma captura."""
    saida = []
    for bruta in Path(arquivo).read_text(encoding="utf-8", errors="replace").splitlines():
        m = LINHA.match(bruta)
        if m:
            saida.append((float(m.group(1)), m.group(2)))
    return saida


def ciclos(arquivo):
    res = []
    for t, texto in ler(arquivo):
        if texto.startswith("[CICLO] ") and texto[8:9].isalpha():
            v = texto[8:].split(",")
            if len(v) != len(CAMPOS):
                continue
            c = dict(zip(CAMPOS, [v[0]] + [int(x) for x in v[1:]]))
            c["t"] = t
            res.append(c)
    return res


def fmt(x, casas=1):
    return f"{x:.{casas}f}".replace(".", ",")


def resumo(valores):
    if not valores:
        return None
    v = sorted(valores)
    p95 = v[min(len(v) - 1, int(round(0.95 * (len(v) - 1))))]
    return {"n": len(v), "media": st.mean(v), "dp": st.pstdev(v), "mediana": st.median(v), "p95": p95,
            "min": v[0], "max": v[-1]}


# Do início do setup() até ligar o rádio (Serial, assinar o pacote): medido nos
# ciclos completos do ESP-NOW (fim − ligar − envio − desligar), ~27,5 ms.
PREFIXO_MS = 27.5


def radio_ms(c):
    """Rádio ligado = do início de ligar() ao fim de desligar(). Calculado como
    fim − prefixo, porque nos ciclos sem resposta a espera não aparece nos campos."""
    return max(c["fim"] / 1000 - PREFIXO_MS, 0)


def carga_mc(c):
    """Carga do ciclo (mC, faixa): rádio ligado × 30–100 mA + resto acordado × 30–68 mA (+ ROM)."""
    r = radio_ms(c)
    resto_ms = max(c["fim"] / 1000 + ROM_MS - r, 0)
    return (r * RADIO_MA[0] + resto_ms * CPU_MA[0]) / 1000, (r * RADIO_MA[1] + resto_ms * CPU_MA[1]) / 1000


def tabela_ciclos(grupos, titulo):
    """grupos: lista de (rótulo, lista de ciclos)."""
    print(f"\n### {titulo}\n")
    print("| Modo | Ciclos | Entregues (confirmação) | Acordado: média ± dp (ms) | Mediana / p95 / máx. (ms) "
          "| Rádio ligado, mediana (ms) | Associação / IP, mediana (ms) | Confirmação após o envio, mediana (ms) "
          "| Carga por ciclo (mC) |")
    print("|---|---|---|---|---|---|---|---|---|")
    linhas = {}
    for rotulo, cs in grupos:
        if not cs:
            print(f"| {rotulo} | 0 | — | — | — | — | — | — | — |")
            continue
        acordado = resumo([c["fim"] / 1000 + ROM_MS for c in cs])
        radio = st.median([radio_ms(c) for c in cs])
        assoc = [c["assoc"] / 1000 for c in cs if c["assoc"] >= 0]
        ip = [c["ip"] / 1000 for c in cs if c["ip"] >= 0]
        resp = [c["resp"] / 1000 for c in cs if c["resp"] >= 0]
        ok = sum(c["ok"] for c in cs)
        cargas = [carga_mc(c) for c in cs]
        cmin, cmax = st.median([x[0] for x in cargas]), st.median([x[1] for x in cargas])
        a_ip = f"{fmt(st.median(assoc))} / {fmt(st.median(ip))}" if assoc and ip else "—"
        print(f"| {rotulo} | {len(cs)} | {ok}/{len(cs)} | {fmt(acordado['media'])} ± {fmt(acordado['dp'])} "
              f"| {fmt(acordado['mediana'])} / {fmt(acordado['p95'])} / {fmt(acordado['max'])} | {fmt(radio)} "
              f"| {a_ip} | {fmt(st.median(resp), 2) if resp else '—'} | {fmt(cmin, 2)}–{fmt(cmax, 2)} |")
        linhas[rotulo] = {"acordado": acordado, "carga": (cmin, cmax), "entrega": ok / len(cs)}
    return linhas


def autonomia_por_carga(rotulo_carga, carga_espnow):
    """Autonomia (dias) trocando, no ciclo de produção (energia.md 7.3), a carga do
    ESP-NOW experimental pela de cada modo. Capacidade útil de EXEMPLO (autonomia.py)."""
    util = 3000 * 0.8
    dorm = autonomia.soma(autonomia.DORMINDO_UA.values())
    base = autonomia.soma([autonomia.BASE_MC, autonomia.ESPERA_MC, autonomia.SOLO_MC])
    print("\n| Modo | Carga por ciclo no nó de produção (mC) | mAh/dia a 15 min | Autonomia (dias, 2400 mAh úteis de exemplo) |")
    print("|---|---|---|---|")
    for rotulo, carga in rotulo_carga.items():
        ciclo = (base[0] - carga_espnow[0] + carga[0], base[1] - carga_espnow[1] + carga[1])
        _, _, tot = autonomia.por_dia(96, ciclo, dorm)
        print(f"| {rotulo} | {fmt(ciclo[0], 2)}–{fmt(ciclo[1], 2)} | {fmt(tot[0], 2)}–{fmt(tot[1], 2)} "
              f"| {fmt(util / tot[1], 0)}–{fmt(util / tot[0], 0)} |")


def separar_coord_fora(cs, inicio_fora=200.0):
    """Primeiro ciclo (boot) descartado; 'ligado' antes de inicio_fora, 'fora' depois (+5 s de margem)."""
    validos = [c for c in cs if c["seq"] > 0]
    return [c for c in validos if c["t"] < inicio_fora], [c for c in validos if c["t"] > inicio_fora + 5]


def a2():
    d = DADOS / "a2_wifi"
    nomes = {"espnow": "ESP-NOW (como a produção)", "wifi_dhcp": "Wi-Fi comum: busca + WPA2 + DHCP + UDP",
             "wifi_rapido": "Wi-Fi otimizado: canal/BSSID/IP fixos + UDP",
             "wifi_pmk": "Wi-Fi otimizado + PMK pré-calculada + UDP", "wifi_http": "Wi-Fi otimizado + HTTP POST"}
    ligado, fora = [], []
    for m, rotulo in nomes.items():
        f = d / f"{m}_no1.txt"
        if not f.exists():
            continue
        a, b = separar_coord_fora(ciclos(f))
        ligado.append((rotulo, a))
        fora.append((rotulo, b))
    l1 = tabela_ciclos(ligado, "A2 — coordenador ligado (MEDIDO; carga CALCULADA)")
    tabela_ciclos(fora, "A2 — coordenador fora do ar (MEDIDO; carga CALCULADA)")
    if "ESP-NOW (como a produção)" in l1:
        print("\n### A2 — autonomia com cada modo no nó de produção (CALCULADO)")
        autonomia_por_carga({k: v["carga"] for k, v in l1.items()}, l1["ESP-NOW (como a produção)"]["carga"])


def lr():
    d = DADOS / "a4_alcance" / "bancada"
    grupos = []
    for m in ["espnow", "espnow_lr250", "espnow_lr500", "wifi_rapido"]:
        f = d / f"lr_{m}_no1.txt"
        if f.exists():
            cs = [c for c in ciclos(f) if c["seq"] > 0]
            grupos.append((m, cs))
            erros = {(c["extra1"], c["extra2"]) for c in cs}
            print(f"{m}: (set_protocol, set_peer_rate) = {erros}")
    tabela_ciclos(grupos, "A4 — Long Range na bancada, coordenador em AP+STA (MEDIDO)")
    for m in ["espnow", "espnow_lr250", "espnow_lr500", "wifi_rapido"]:
        f = d / f"lr_{m}_coord.txt"
        if f.exists():
            rx = [t for _, t in ler(f) if t.startswith("[RX] ")]
            rssi = [int(x.split(",")[2]) for x in rx if x.split(",")[0] != "[RX] udp"]
            print(f"COORD {m}: {len(rx)} recebidos; origens {sorted({x.split(',')[0][5:] for x in rx})}; "
                  f"RSSI mediano {st.median(rssi) if rssi else '—'}")


def a3():
    d = DADOS / "a3_ble"
    grupos = []
    for m in ["ble26", "ble42", "espnow"]:
        f = d / f"{m}_no1.txt"
        if not f.exists():
            continue
        cs = [c for c in ciclos(f) if c["seq"] > 0]
        grupos.append((m, cs))
        for _, t in ler(f):
            if t.startswith("[BLE] LE_Set"):
                print(f"{m}: {t}")
        coord = d / f"{m}_coord.txt"
        if coord.exists():
            rx = [t for _, t in ler(coord) if t.startswith("[RX] ")]
            seqs = {int(x.split(",")[1]) for x in rx}
            enviados = {c["seq"] for c in cs}
            print(f"{m}: enviados {len(enviados)}, recebidos na COORD {len(seqs & enviados)} "
                  f"({fmt(100 * len(seqs & enviados) / max(len(enviados), 1))} %); intervalo de anúncio "
                  f"{sorted({c['extra2'] for c in cs})} ms")
    tabela_ciclos(grupos, "A3 — BLE (anúncio) × ESP-NOW, mesmo firmware de base (MEDIDO)")


def a5():
    d = DADOS / "a5_mula"
    f = d / "dreno_no1.txt"
    if f.exists():
        print("\n### A5a — esvaziar a fila de 256 leituras para a mula (MEDIDO)\n")
        nomes = {1: "1 por quadro, ACK MAC", 2: "1 por quadro + confirmação assinada", 3: "5 por quadro (210 B, v1.0)",
                 4: "34 por quadro (1428 B, v2.0)"}
        por_modo = {}
        for _, t in ler(f):
            if t.startswith("[DRENO] ") and t[8].isdigit():
                v = t[8:].split(",")
                por_modo.setdefault(int(v[0]), []).append(
                    {"quadros": int(v[3]), "falhas": int(v[4]), "conf": int(v[5]), "us": int(v[6])})
        print("| Modo | Repetições | Tempo para 256 leituras, mediana (máx.) (ms) | Leituras/s (mediana) "
              "| Quadros (falhas de ACK) | Confirmadas |")
        print("|---|---|---|---|---|---|")
        for m, rs in sorted(por_modo.items()):
            tempos = [r["us"] / 1000 for r in rs]
            print(f"| {nomes[m]} | {len(rs)} | {fmt(st.median(tempos))} ({fmt(max(tempos))}) "
                  f"| {fmt(256 / (st.median(tempos) / 1000), 0)} | {rs[0]['quadros']} ({sum(r['falhas'] for r in rs)}) "
                  f"| {sum(r['conf'] for r in rs)} |")
    grupos = []
    for f in sorted(d.glob("escuta_*_no1.txt")):
        cs = [c for c in ciclos(f) if c["seq"] > 0]
        rotulo = f.stem.replace("_no1", "")
        vistos = [c for c in cs if c["extra1"]]
        lat = [c["extra2"] for c in vistos]
        print(f"{rotulo}: viu a mula em {len(vistos)}/{len(cs)}; latência mediana {st.median(lat) if lat else '—'} ms")
        grupos.append((rotulo, cs))
    if grupos:
        linhas = tabela_ciclos(grupos, "A5b — custo de cada despertar para escutar a mula (MEDIDO)")
        # Autonomia do nó de produção somando os despertares de escuta (CALCULADO)
        util = 3000 * 0.8
        dorm = autonomia.soma(autonomia.DORMINDO_UA.values())
        base = autonomia.soma([autonomia.BASE_MC, autonomia.ESPERA_MC, autonomia.SOLO_MC])
        _, _, tot0 = autonomia.por_dia(96, base, dorm)
        print("\n### A5b — autonomia com escuta periódica, além do ciclo de 15 min (CALCULADO)\n")
        print(f"Referência sem escuta: {fmt(tot0[0], 2)}–{fmt(tot0[1], 2)} mAh/dia, "
              f"{fmt(util / tot0[1], 0)}–{fmt(util / tot0[0], 0)} dias\n")
        print("| Escuta | Período N (s) | Despertares/dia | Escuta (mAh/dia) | Total (mAh/dia) | Autonomia (dias) |")
        print("|---|---|---|---|---|---|")
        for rotulo in ("escuta_espnow_10ms", "escuta_espnow_30ms", "escuta_ble_100ms"):
            if rotulo not in linhas:
                continue
            cmin, cmax = linhas[rotulo]["carga"]
            for n in (10, 30, 60, 300):
                k = 86400 // n
                e = (k * cmin / 3600, k * cmax / 3600)
                t = (tot0[0] + e[0], tot0[1] + e[1])
                print(f"| {rotulo} | {n} | {k} | {fmt(e[0], 2)}–{fmt(e[1], 2)} | {fmt(t[0], 2)}–{fmt(t[1], 2)} "
                      f"| {fmt(util / t[1], 0)}–{fmt(util / t[0], 0)} |")


def a6():
    d = DADOS / "a6_seguranca"
    for f in sorted(d.glob("*.txt")):
        linhas = [t for _, t in ler(f) if t.startswith(("[ATAQUE]", "[REQ]", "[FASE]", "[ASSOC]", "[HTTPS]", "[WIFI]",
                                                         "[HTTP]", "[EST]"))]
        if not linhas:
            continue
        print(f"\n#### {f.name}")
        reqs = {}
        for t in linhas:
            if t.startswith("[REQ] ") and t[6:7].isalpha() and not t.startswith("[REQ] tipo"):
                v = t[6:].split(",")
                reqs.setdefault(v[0], []).append((int(v[2]), int(v[3]) / 1000, int(v[4]) / 1000))
            elif not t.startswith("[EST]"):
                print(t)
        ests = [t for t in linhas if t.startswith("[EST]")]
        if ests:
            print(ests[-1])
        for tipo, r in reqs.items():
            con = resumo([x[1] for x in r if x[0]])
            tot = resumo([x[2] for x in r if x[0]])
            if con:
                print(f"{tipo}: {sum(x[0] for x in r)}/{len(r)} ok; conectar mediana {fmt(con['mediana'])} ms "
                      f"(p95 {fmt(con['p95'])}, máx. {fmt(con['max'])}); total mediana {fmt(tot['mediana'])} ms")


if __name__ == "__main__":
    {"a2": a2, "lr": lr, "a3": a3, "a5": a5, "a6": a6}[sys.argv[1]]()
