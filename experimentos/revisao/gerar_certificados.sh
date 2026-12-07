#!/bin/bash
# Gera os certificados AUTOASSINADOS de teste do servidor HTTPS experimental
# (env exp_coord_https*) em rascunho/ (fora do Git). Não servem para produção.
# ECDSA P-256 e RSA 2048, válidos para o IP do SoftAP (192.168.4.1).
set -euo pipefail
cd "$(dirname "$0")"
mkdir -p rascunho
openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:prime256v1 -nodes -days 365 \
  -subj "/CN=192.168.4.1" -addext "subjectAltName=IP:192.168.4.1" \
  -keyout rascunho/chave_ec.pem -out rascunho/cert_ec.pem 2>/dev/null
openssl req -x509 -newkey rsa:2048 -nodes -days 365 \
  -subj "/CN=192.168.4.1" -addext "subjectAltName=IP:192.168.4.1" \
  -keyout rascunho/chave_rsa.pem -out rascunho/cert_rsa.pem 2>/dev/null
ls -l rascunho
