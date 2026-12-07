"""Captura as seriais da COORD e do NÓ e envia comandos de texto a cada placa
em instantes definidos (para os firmwares de experimentos/revisao com console:
exp_no_alcance "ponto"/"pontos", exp_coord_alcance "pontos", e o console da
COORD de produção, ex.: "token gerar").

Uso:
  .venv/bin/python ferramentas/serial_comandos.py <duracao_s> <prefixo> [--no T:cmd ...] [--coord T:cmd ...]
  ex.: ... serial_comandos.py 90 dados/revisao_errc/a4_alcance/bancada/campo_teste --no 8:ponto --no 40:ponto --no 75:pontos --coord 80:pontos

O token da API, se aparecer, não é gravado na captura (como em capturar_seriais.py);
com --token-arq ARQ ele é salvo só nesse arquivo (use dados/*/rascunho/, fora do Git).
"""
import argparse
import re
import threading
import time

import serial

from capturar_seriais import PORTAS, SCAN_SSID, TOKEN

TOKEN_VALOR = re.compile(r"token novo \(anote; o anterior deixou de valer\): ([0-9a-f]{32})")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("duracao", type=float)
    ap.add_argument("prefixo")
    ap.add_argument("--no", action="append", default=[], help="T:comando para o nó")
    ap.add_argument("--coord", action="append", default=[], help="T:comando para a COORD")
    ap.add_argument("--token-arq", help="arquivo (fora do Git) onde salvar o token gerado")
    args = ap.parse_args()
    cmds = {"no1": sorted((float(c.split(":", 1)[0]), c.split(":", 1)[1]) for c in args.no),
            "coord": sorted((float(c.split(":", 1)[0]), c.split(":", 1)[1]) for c in args.coord)}
    t0 = time.time()

    def ler(nome):
        s = serial.Serial()
        s.port, s.baudrate, s.timeout = PORTAS[nome], 115200, 0.05
        s.dtr = False
        s.rts = False
        s.open()
        pend = list(cmds[nome])
        with open(f"{args.prefixo}_{nome}.txt", "w", encoding="utf-8") as saida:
            while (agora := time.time() - t0) < args.duracao:
                while pend and pend[0][0] <= agora:
                    _, c = pend.pop(0)
                    s.write((c + "\n").encode())
                    saida.write(f"{agora:9.3f} #CMD {c}\n")
                linha = s.readline()
                if linha:
                    texto = linha.decode(errors="replace").rstrip()
                    m = TOKEN_VALOR.search(texto)
                    if m and args.token_arq:
                        with open(args.token_arq, "w", encoding="utf-8") as f:
                            f.write(m.group(1) + "\n")
                    texto = TOKEN.sub(r"\1(omitido)", SCAN_SSID.sub(r"\1(omitido)", texto))
                    saida.write(f"{time.time() - t0:9.3f} {texto}\n")
                    saida.flush()
        s.close()

    th = [threading.Thread(target=ler, args=(n,)) for n in ("coord", "no1")]
    for t in th:
        t.start()
    for t in th:
        t.join()
    print(f"captura concluída: {args.prefixo}_{{coord,no1}}.txt")


if __name__ == "__main__":
    main()
