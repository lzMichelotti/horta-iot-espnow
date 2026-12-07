#!/usr/bin/env python3
"""Relógio do coordenador (Etapa 6, DS3231) pela serial: acerto e deriva.

Uso (dentro do WSL, na raiz do repositório, com o venv):
  .venv/bin/python ferramentas/rtc.py acertar
  .venv/bin/python ferramentas/rtc.py conferir
  .venv/bin/python ferramentas/rtc.py deriva --intervalo-h 3 --duracao-h 168

- acertar: espera a virada do segundo do PC e manda "hora <epoch>" ao
  coordenador, que acerta o relógio do sistema e grava no DS3231. Em seguida,
  confere.
- conferir: mede a diferença DS3231 − PC (e sistema − PC) com resolução de
  ~10 ms: manda o comando "rtc" a cada 10 ms e acha a virada do segundo do
  DS3231 entre duas respostas.
- deriva: deixa a porta aberta e repete o "conferir" a cada --intervalo-h
  horas, gravando um CSV em dados/etapa6/brutos/ (mais um .log com as linhas
  [RTC] do coordenador, entre elas as sincronias de hora em hora).

A hora do PC é a do Linux do WSL, que o WSL mantém igual à do Windows
(sincronizada por NTP pelo serviço de hora do Windows).

Atenção: abrir a porta da COORD (...1351) a reinicia, mesmo com DTR = RTS = 0
(diário de 26/11/2026). O script espera o fim do boot antes de mandar comandos.
"""

import argparse
import datetime as dt
import math
import pathlib
import socket
import struct
import sys
import time

import serial

PORTA_COORD = "/dev/serial/by-id/usb-1a86_USB_Single_Serial_5AC9001351-if00"
RAIZ = pathlib.Path(__file__).resolve().parent.parent
# Servidores do NTP.br (referência de hora oficial no Brasil): https://ntp.br/
SERVIDORES_NTP = ("a.st1.ntp.br", "b.st1.ntp.br", "c.st1.ntp.br")
NTP_EPOCH = 2208988800  # segundos de 1900-01-01 a 1970-01-01 (RFC 5905)


def sntp(servidor, tentativas=4):
    """Erro do relógio do PC pelo SNTP (RFC 4330): (pc_menos_ntp_ms, atraso_ms).

    Fica a consulta com o menor atraso de ida e volta. None se não responder.
    """
    melhor = None
    for _ in range(tentativas):
        try:
            with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as so:
                so.settimeout(2)
                pedido = bytearray(48)
                pedido[0] = 0x23  # LI = 0, versão 4, modo 3 (cliente)
                t1 = time.time()
                so.sendto(pedido, (servidor, 123))
                dados, _ = so.recvfrom(48)
                t4 = time.time()
        except OSError:
            continue
        if len(dados) < 48:
            continue
        seg2, fra2, seg3, fra3 = struct.unpack("!IIII", dados[32:48])
        t2 = seg2 - NTP_EPOCH + fra2 / 2**32
        t3 = seg3 - NTP_EPOCH + fra3 / 2**32
        atraso = (t4 - t1) - (t3 - t2)
        desvio = ((t2 - t1) + (t3 - t4)) / 2  # NTP − PC
        if melhor is None or atraso < melhor[1]:
            melhor = (-desvio * 1000, atraso * 1000)
    return melhor


def erro_pc():
    for s in SERVIDORES_NTP:
        r = sntp(s)
        if r:
            return r
    return None


def abrir(porta, esperar_boot=True):
    s = serial.Serial()
    s.port = porta
    s.baudrate = 115200
    s.dtr = False
    s.rts = False
    s.timeout = 0.05
    s.open()
    if esperar_boot:
        limite = time.time() + 25
        while time.time() < limite:
            linha = s.readline().decode(errors="replace").rstrip()
            if linha.startswith("[RTC] boot") or linha.startswith("[RELOGIO]"):
                print(linha)
            if "HTTP pronto" in linha:
                break
        time.sleep(0.3)
    s.reset_input_buffer()
    return s


def ler_linhas(s, segundos, filtro=("[RTC]", "[RELOGIO]"), log=None):
    limite = time.time() + segundos
    while time.time() < limite:
        linha = s.readline().decode(errors="replace").rstrip()
        if linha and linha.startswith(filtro):
            print(linha)
            if log:
                log.write(f"{time.time():.3f} {linha}\n")
                log.flush()


def medir(s, log=None, janela=2.5, passo=0.010):
    """Acha a virada do segundo do DS3231 em relação ao relógio do PC.

    Devolve dict com rtc_menos_pc_ms, sistema_menos_pc_ms, temperatura e estado,
    ou None se não achou a virada.
    """
    s.reset_input_buffer()
    timeout_antes = s.timeout
    s.timeout = 0.001  # a leitura não pode segurar o envio dos pedidos
    respostas = []  # (t_envio, t_chegada, epoch_rtc, estado, sistema_us, temperatura)
    pendentes = []
    buf = b""
    fim = time.time() + janela
    proximo = time.time()
    while time.time() < fim:
        agora = time.time()
        if agora >= proximo:
            s.write(b"rtc\n")
            pendentes.append(agora)
            proximo = agora + passo
        dados = s.read(s.in_waiting or 1)
        buf += dados
        while b"\n" in buf:
            bruta, buf = buf.split(b"\n", 1)
            linha = bruta.decode(errors="replace").strip()
            if linha.startswith("[RTC] leitura,") and pendentes:
                t_env = pendentes.pop(0)
                p = linha.split(",")
                respostas.append((t_env, time.time(), int(p[1]), p[2], int(p[3]), p[4] if len(p) > 4 else ""))
            elif log and linha.startswith(("[RTC]", "[RELOGIO]")):
                log.write(f"{time.time():.3f} {linha}\n")
    s.timeout = timeout_antes
    if len(respostas) < 2:
        return None
    for a, b in zip(respostas, respostas[1:]):
        if b[2] == a[2] + 1 and a[2] > 0:
            # Instante de cada leitura ≈ meio do caminho entre o envio e a chegada.
            ma = (a[0] + a[1]) / 2
            mb = (b[0] + b[1]) / 2
            virada_pc = (ma + mb) / 2
            rtc_menos_pc = b[2] - virada_pc
            sistema_menos_pc = b[4] / 1e6 - mb
            return {
                "rtc_menos_pc_ms": rtc_menos_pc * 1000,
                "incerteza_ms": (mb - ma) / 2 * 1000,
                "sistema_menos_pc_ms": sistema_menos_pc * 1000,
                "ida_e_volta_ms": (b[1] - b[0]) * 1000,
                "estado": b[3],
                "temperatura_c": b[5],
                "epoch_rtc": b[2],
            }
    return {"estado": respostas[-1][3], "epoch_rtc": respostas[-1][2]}


def mostrar(m):
    if m is None:
        print("[PC] sem resposta ao comando rtc")
        return
    if "rtc_menos_pc_ms" not in m:
        print(f"[PC] DS3231 {m['estado']}, epoch {m['epoch_rtc']}: virada do segundo nao encontrada")
        return
    print(
        f"[PC] DS3231 - PC = {m['rtc_menos_pc_ms']:+.1f} ms (+-{m['incerteza_ms']:.1f}); "
        f"sistema - PC = {m['sistema_menos_pc_ms']:+.1f} ms; estado {m['estado']}; "
        f"{m['temperatura_c']} C; ida e volta {m['ida_e_volta_ms']:.1f} ms"
    )


def cmd_acertar(a):
    s = abrir(a.porta)
    # Manda o comando ~3 ms antes da virada do segundo do PC (latência da USB
    # e do loop() do coordenador), com o epoch do segundo que começa.
    alvo = math.ceil(time.time() + 0.5)
    while time.time() < alvo - 0.003:
        time.sleep(0.0005)
    s.write(f"hora {alvo}\n".encode())
    print(f"[PC] enviado: hora {alvo} ({dt.datetime.fromtimestamp(alvo, dt.timezone.utc):%Y-%m-%dT%H:%M:%SZ})")
    ler_linhas(s, 2.0)
    mostrar(medir(s))
    s.close()


def cmd_conferir(a):
    s = abrir(a.porta, esperar_boot=not a.sem_esperar)
    mostrar(medir(s))
    s.close()


def cmd_deriva(a):
    pasta = RAIZ / "dados" / "etapa6" / "brutos"
    pasta.mkdir(parents=True, exist_ok=True)
    nome = a.nome or f"deriva_{dt.datetime.now():%Y%m%d_%H%M}"
    csv_path = pasta / f"{nome}.csv"
    log_path = pasta / f"{nome}.log"
    novo = not csv_path.exists()
    with open(csv_path, "a") as csv, open(log_path, "a") as log:
        if novo:
            # rtc_menos_ntp_ms = rtc_menos_pc_ms + pc_menos_ntp_ms: é esta a coluna da deriva.
            csv.write("pc_utc,pc_epoch,horas,rtc_menos_pc_ms,incerteza_ms,sistema_menos_pc_ms,"
                      "ida_e_volta_ms,temperatura_c,estado,pc_menos_ntp_ms,atraso_ntp_ms,rtc_menos_ntp_ms\n")
        s = abrir(a.porta)
        inicio = time.time()
        fim = inicio + a.duracao_h * 3600
        print(f"[PC] deriva: {csv_path} (a cada {a.intervalo_h} h por {a.duracao_h} h)", flush=True)
        while True:
            try:
                m = medir(s, log)
            except (serial.SerialException, OSError) as e:
                # Placa desconectada (usbipd, cabo): tenta reabrir a cada minuto.
                # Reabrir reinicia a COORD; a linha fica marcada no CSV.
                log.write(f"{time.time():.3f} [PC] erro na serial: {e}\n")
                log.flush()
                try:
                    s.close()
                except Exception:
                    pass
                time.sleep(60)
                try:
                    s = abrir(a.porta)
                    csv.write(f"{dt.datetime.now(dt.timezone.utc):%Y-%m-%dT%H:%M:%SZ},{time.time():.3f},"
                              f"{(time.time() - inicio) / 3600:.3f},,,,,,serial_reaberta\n")
                    csv.flush()
                except (serial.SerialException, OSError):
                    pass
                continue
            agora = time.time()
            agora = time.time()
            mostrar(m)
            ntp = erro_pc()
            txt_ntp = f"{ntp[0]:.1f},{ntp[1]:.1f}" if ntp else ","
            if ntp:
                print(f"[PC] PC - NTP.br = {ntp[0]:+.1f} ms (atraso {ntp[1]:.1f} ms)", flush=True)
            if m and "rtc_menos_pc_ms" in m:
                rtc_ntp = f"{m['rtc_menos_pc_ms'] + ntp[0]:.1f}" if ntp else ""
                csv.write(
                    f"{dt.datetime.fromtimestamp(agora, dt.timezone.utc):%Y-%m-%dT%H:%M:%SZ},{agora:.3f},"
                    f"{(agora - inicio) / 3600:.3f},{m['rtc_menos_pc_ms']:.1f},{m['incerteza_ms']:.1f},"
                    f"{m['sistema_menos_pc_ms']:.1f},{m['ida_e_volta_ms']:.1f},{m['temperatura_c']},{m['estado']},"
                    f"{txt_ntp},{rtc_ntp}\n"
                )
            else:
                estado = m["estado"] if m else "sem_resposta"
                csv.write(f"{dt.datetime.fromtimestamp(agora, dt.timezone.utc):%Y-%m-%dT%H:%M:%SZ},"
                          f"{agora:.3f},{(agora - inicio) / 3600:.3f},,,,,,{estado},{txt_ntp},\n")
            csv.flush()
            proxima = agora + a.intervalo_h * 3600
            if proxima > fim:
                break
            # Entre as medições, guarda as linhas [RTC]/[RELOGIO] (sincronias, erros).
            try:
                ler_linhas(s, proxima - time.time(), log=log)
            except (serial.SerialException, OSError) as e:
                log.write(f"{time.time():.3f} [PC] erro na serial: {e}\n")
                log.flush()
        s.close()


def main():
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    p.add_argument("--porta", default=PORTA_COORD)
    sub = p.add_subparsers(dest="cmd", required=True)
    sub.add_parser("acertar").set_defaults(f=cmd_acertar)
    c = sub.add_parser("conferir")
    c.add_argument("--sem-esperar", action="store_true", help="não esperar o boot (porta que não reinicia a placa)")
    c.set_defaults(f=cmd_conferir)
    d = sub.add_parser("deriva")
    d.add_argument("--intervalo-h", type=float, default=3.0)
    d.add_argument("--duracao-h", type=float, default=168.0)
    d.add_argument("--nome", help="nome dos arquivos em dados/etapa6/brutos/ (padrão: deriva_<data>)")
    d.set_defaults(f=cmd_deriva)
    a = p.parse_args()
    a.f(a)


if __name__ == "__main__":
    sys.exit(main())
