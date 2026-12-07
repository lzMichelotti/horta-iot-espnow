"""Rotas de escrita da API (sem token, token errado, token certo) pela ponte
HTTP (experimentos/ponte_http), para o PC sem Wi-Fi. Mesmos casos de
testar_api.py modo "escrita" (Etapa 8), com o nó de produção atual.

O token é lido de dados/etapa8/rascunho/token.txt (fora do Git) e NÃO é gravado
na saída (aparece como <token>).

  .venv/bin/python ferramentas/testar_escrita_ponte.py <saida.txt>
"""
import re
import sys
import time
from pathlib import Path

import serial

PORTA = "/dev/serial/by-id/usb-1a86_USB_Single_Serial_5AC9009194-if00"
TOKEN_ARQ = Path(__file__).parent.parent / "dados" / "etapa8" / "rascunho" / "token.txt"
NO = "88:57:21:70:a6:ec"  # nó horta1 (desde 22/11/2026)


def main():
    token = TOKEN_ARQ.read_text().strip()
    errado = "0123456789abcdef0123456789abcdef"
    epoch = int(time.time())
    casos = [
        ("sem token", "PUT", "/api/v1/hora", "-", '{"epoch": %d}' % epoch),
        ("token errado", "PUT", "/api/v1/hora", errado, '{"epoch": %d}' % epoch),
        ("token certo", "PUT", "/api/v1/hora", token, '{"epoch": %d}' % epoch),
        ("sem token", "PATCH", f"/api/v1/nos/{NO}", "-", '{"nome": "horta1"}'),
        ("token errado", "PATCH", f"/api/v1/nos/{NO}", errado, '{"nome": "horta1"}'),
        ("token certo", "PATCH", f"/api/v1/nos/{NO}", token, '{"nome": "horta1"}'),
        ("sem token", "POST", f"/api/v1/nos/{NO}/calibrar", "-", '{"ponto": "seco"}'),
        ("token errado", "POST", f"/api/v1/nos/{NO}/calibrar", errado, '{"ponto": "seco"}'),
        ("método errado", "DELETE", "/api/v1/status", "-", ""),
    ]
    s = serial.Serial()
    s.port, s.baudrate, s.timeout = PORTA, 115200, 0.1
    s.dtr = False
    s.rts = False
    s.open()
    time.sleep(8)  # a placa reinicia ao abrir a porta; espera o Wi-Fi
    s.reset_input_buffer()
    with open(sys.argv[1], "w", encoding="utf-8") as saida:
        for nome, metodo, rota, tok, corpo in casos:
            s.write(f"{metodo} {rota}|{tok}|{corpo}\n".encode())
            buf, t0 = b"", time.time()
            while b"### fim" not in buf and time.time() - t0 < 20:
                buf += s.read(4096)
            txt = buf.decode("utf-8", "replace").replace(token, "<token>")
            m = re.search(r"### status=(-?\d+) ms=(\d+)", txt)
            corpo_resp = txt[txt.find("\n", m.end()) + 1: txt.rfind("### fim")].strip() if m else ""
            linha = f"{nome:14s} {metodo:6s} {rota:40s} -> {m.group(1) if m else '?'} ({m.group(2) if m else '?'} ms) {corpo_resp[:120]}"
            print(linha)
            saida.write(linha + "\n")
    s.close()


if __name__ == "__main__":
    main()
