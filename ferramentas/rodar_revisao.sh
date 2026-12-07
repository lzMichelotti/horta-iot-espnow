#!/bin/bash
# Roteiro dos testes de bancada da resposta à revisão da ERRC (docs/avaliacao_protocolos.md).
# Grava os firmwares de experimentos/revisao/ e captura as duas seriais com
# ferramentas/capturar_seriais.py. Uso (na raiz do repositório, dentro do WSL):
#   bash ferramentas/rodar_revisao.sh a2            # ESP-NOW × Wi-Fi com associação
#   bash ferramentas/rodar_revisao.sh a3            # BLE
#   bash ferramentas/rodar_revisao.sh lr            # Long Range na bancada
#   bash ferramentas/rodar_revisao.sh a5b           # escuta periódica
# Depois: regravar a produção (ver experimentos/revisao/platformio.ini).
set -euo pipefail
cd "$(dirname "$0")/.."
PIO=~/.local/bin/pio
PY=.venv/bin/python
EXP=experimentos/revisao

gravar() {  # gravar <env> [<env> ...]
  for e in "$@"; do
    (cd "$EXP" && $PIO run -e "$e" -t upload >/tmp/rev_upload_"$e".log 2>&1) || { echo "falha ao gravar $e"; tail -20 /tmp/rev_upload_"$e".log; exit 1; }
    echo "gravado: $e"
  done
}

capturar() {  # capturar <segundos> <prefixo> [opções do capturar_seriais.py]
  mkdir -p "$(dirname "$2")"
  $PY ferramentas/capturar_seriais.py "$@"
}

case "${1:-}" in
  a2)
    D=dados/revisao_errc/a2_wifi
    gravar exp_coord
    for m in espnow wifi_dhcp wifi_rapido wifi_pmk wifi_http; do
      gravar "exp_no_$m"
      # 200 s com o coordenador ligado + 200 s com ele em reset (EN = 0)
      capturar 400 "$D/$m" --coord-off 200:400
    done
    ;;
  lr)
    D=dados/revisao_errc/a4_alcance/bancada
    gravar exp_coord_lr
    for m in espnow espnow_lr250 espnow_lr500 wifi_rapido; do
      gravar "exp_no_$m"
      capturar 150 "$D/lr_$m"
    done
    ;;
  a3)
    D=dados/revisao_errc/a3_ble
    gravar exp_coord_ble
    for m in ble26 ble42 espnow; do
      gravar "exp_no_$m"
      capturar 300 "$D/$m"
    done
    ;;
  a5b)
    D=dados/revisao_errc/a5_mula
    gravar exp_mula
    for x in 10 30 50 100; do
      ESCUTA_MS=$x gravar exp_no_escuta_espnow
      capturar 120 "$D/escuta_espnow_${x}ms"
    done
    gravar exp_mula_ble
    for x in 30 100 200; do
      ESCUTA_MS=$x gravar exp_no_escuta_ble
      capturar 120 "$D/escuta_ble_${x}ms"
    done
    ;;
  a5a)
    D=dados/revisao_errc/a5_mula
    gravar exp_mula exp_no_mula
    capturar 240 "$D/dreno"
    ;;
  campo)
    # Valida na bancada o firmware do teste de campo (A4): 2 pontos pela serial
    D=dados/revisao_errc/a4_alcance/bancada
    mkdir -p "$D"
    gravar exp_coord_alcance exp_no_alcance
    $PY ferramentas/serial_comandos.py 75 "$D/campo_validacao" --coord 3:zerar --no 4:zerar \
      --no 8:ponto --no 35:ponto --no 65:pontos --coord 70:pontos
    ;;
  https)
    D=dados/revisao_errc/a6_seguranca
    gravar exp_cliente_tls
    for c in exp_coord_http exp_coord_https exp_coord_https_rsa exp_coord_https_wpa3; do
      gravar "$c"
      capturar 330 "$D/${c#exp_}"
    done
    ;;
  ataque)
    # Contra a COORD de PRODUÇÃO (regravada antes) e com a chave real do nó
    D=dados/revisao_errc/a6_seguranca
    (cd coordenador && $PIO run -t upload --upload-port /dev/serial/by-id/usb-1a86_USB_Single_Serial_5AC9001351-if00 >/tmp/rev_coord_prod.log 2>&1) || { tail /tmp/rev_coord_prod.log; exit 1; }
    echo "gravado: coordenador de produção"
    gravar exp_ataque
    capturar 75 "$D/ataques_v3"
    ;;
  token)
    # Depois de "ataque" (COORD de produção gravada). Gera o token da API na
    # COORD (salvo só em dados/etapa8/rascunho/, fora do Git) e testa as rotas
    # de escrita pela ponte HTTP; no fim, regrava o nó de produção (bancada).
    D=dados/revisao_errc/a6_seguranca
    mkdir -p dados/etapa8/rascunho
    $PY ferramentas/serial_comandos.py 25 "$D/token_gerar" --coord 15:"token gerar" --token-arq dados/etapa8/rascunho/token.txt
    test -s dados/etapa8/rascunho/token.txt || { echo "token não capturado"; exit 1; }
    (cd experimentos/ponte_http && $PIO run -e ponte -t upload >/tmp/rev_ponte.log 2>&1) || { tail /tmp/rev_ponte.log; exit 1; }
    echo "gravado: ponte_http"
    $PY ferramentas/testar_escrita_ponte.py "$D/escrita_token.txt"
    (cd no_sensor && $PIO run -e bancada -t upload --upload-port /dev/serial/by-id/usb-1a86_USB_Single_Serial_5AC9009194-if00 >/tmp/rev_no_prod.log 2>&1) || { tail /tmp/rev_no_prod.log; exit 1; }
    echo "gravado: nó de produção (bancada)"
    ;;
  *)
    echo "uso: $0 a2|lr|a3|a5a|a5b|campo|https|ataque|token"; exit 2 ;;
esac
echo "fim: $1"
