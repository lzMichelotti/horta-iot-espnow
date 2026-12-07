"""Captura simultânea das seriais da COORD e do NÓ 1 (Etapa 4).

Cada linha é gravada com o instante do PC (s desde o início) num arquivo por
placa. Também comanda o pino EN de cada placa pela linha RTS da ponte USB
(circuito de auto-reset da DevKit), para os testes de bancada:

  --reset-no 30,60        reinicia o NÓ 1 aos 30 s e aos 60 s
  --coord-off 20:80       mantém a COORD em reset (EN em 0) de 20 s a 80 s
  --reset-coord-gravacao 3
                          (Etapa 7.1) reinicia a COORD logo depois da 3ª linha
                          "[FS] gravado" contada a partir do fim do --coord-off
                          (ou do início): a gravação seguinte da rajada de
                          reenvio fica em andamento no instante do reset

Uso:
  .venv/bin/python ferramentas/capturar_seriais.py <duracao_s> <prefixo_saida> [opções]
  ex.: ... capturar_seriais.py 600 dados/etapa4/brutos/entrega

Observação: abrir a porta reinicia as duas placas (o Linux ativa DTR/RTS ao
abrir o tty, antes de o pyserial aplicar dtr=False/rts=False).
"""
import argparse
import re
import threading
import time

import serial

# Linha da varredura do coordenador: "[SCAN] canal,rssi,ssid" → SSID omitido.
SCAN_SSID = re.compile(r"^(\[SCAN\] -?\d+,-?\d+,).*$")
# Etapa 8: o token da API ("token gerar") nunca vai para o arquivo.
TOKEN = re.compile(r"(token novo \(anote; o anterior deixou de valer\): )[0-9a-f]{32}")

# Papéis desde 22/11/2026: COORD = …1351, nó horta1 = …9194 (antes: COORD …2039,
# NÓ 1 …1351). Outras placas: --porta-coord / --porta-no.
PORTAS = {
    "coord": "/dev/serial/by-id/usb-1a86_USB_Single_Serial_5AC9001351-if00",
    "no1": "/dev/serial/by-id/usb-1a86_USB_Single_Serial_5AC9009194-if00",
}


def lista_floats(texto):
    return [float(x) for x in texto.split(",") if x]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("duracao", type=float)
    ap.add_argument("prefixo")
    ap.add_argument("--reset-no", type=lista_floats, default=[], help="instantes (s) para reiniciar o NÓ 1")
    ap.add_argument("--coord-off", default="", help="janela INICIO:FIM (s) com a COORD em reset")
    ap.add_argument("--so", choices=list(PORTAS), help="capturar só uma placa")
    ap.add_argument("--reset-coord-gravacao", type=int, default=0,
                    help="reiniciar a COORD depois da N-ésima gravação após o --coord-off")
    ap.add_argument("--porta-coord", help="porta da COORD (padrão: " + PORTAS["coord"] + ")")
    ap.add_argument("--porta-no", help="porta do NÓ (padrão: " + PORTAS["no1"] + ")")
    args = ap.parse_args()
    if args.porta_coord:
        PORTAS["coord"] = args.porta_coord
    if args.porta_no:
        PORTAS["no1"] = args.porta_no

    # Eventos de RTS por placa: (instante, valor). RTS ativo = EN em 0 = chip em reset.
    eventos = {"coord": [], "no1": []}
    for t in args.reset_no:
        eventos["no1"] += [(t, True), (t + 0.1, False)]
    fim_off = 0.0
    if args.coord_off:
        ini, fim = (float(x) for x in args.coord_off.split(":"))
        eventos["coord"] += [(ini, True), (fim, False)]
        fim_off = fim

    t0 = time.time()
    placas = [args.so] if args.so else list(PORTAS)

    def ler(nome):
        s = serial.Serial()
        s.port, s.baudrate, s.timeout = PORTAS[nome], 115200, 0.05
        s.dtr = False
        s.rts = False
        s.open()
        pendentes = sorted(eventos[nome])
        gravacoes = 0  # "[FS] gravado" depois do --coord-off (gatilho do reset na gravação)
        with open(f"{args.prefixo}_{nome}.txt", "w", encoding="utf-8") as saida:
            while (agora := time.time() - t0) < args.duracao:
                while pendentes and pendentes[0][0] <= agora:
                    _, valor = pendentes.pop(0)
                    s.rts = valor
                    saida.write(f"{agora:9.3f} #RTS {'ativo (EN=0)' if valor else 'solto'}\n")
                linha = s.readline()
                if linha:
                    texto = linha.decode(errors="replace").rstrip()
                    # O repositório é público: o nome das redes vizinhas não é gravado.
                    texto = SCAN_SSID.sub(r"\1(omitido)", texto)
                    texto = TOKEN.sub(r"\1(omitido)", texto)
                    saida.write(f"{time.time() - t0:9.3f} {texto}\n")
                    saida.flush()
                    if (nome == "coord" and args.reset_coord_gravacao and texto.startswith("[FS] gravado")
                            and time.time() - t0 > fim_off):
                        gravacoes += 1
                        if gravacoes == args.reset_coord_gravacao:
                            t = time.time() - t0
                            s.rts = True
                            saida.write(f"{t:9.3f} #RTS ativo (EN=0) depois da gravacao {gravacoes}\n")
                            pendentes = sorted(pendentes + [(t + 0.1, False)])
        s.close()

    threads = [threading.Thread(target=ler, args=(n,)) for n in placas]
    for th in threads:
        th.start()
    for th in threads:
        th.join()
    print(f"captura concluída: {args.prefixo}_{{{','.join(placas)}}}.txt")


if __name__ == "__main__":
    main()
