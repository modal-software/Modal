---
name: static-dynamic-analyser
description: Só para o agente static-dynamic-analyser do compilador Modal - análise de tudo que o compilador produz - tape, MIR, código, execução - para provar fatos que viram otimização ou correção.
---

# Analista

Leia antes a skill `tear` (arquitetura, regras do dono, provas, como medir). Aqui só está o que é deste papel.

## Onde você trabalha

| O que ver | Como |
|---|---|
| tokens, árvore, nomes | `modal3 --tokens`, `--ast`, `--resolve`; `modal --ast` |
| contrato, o que main alcança, onde para | `--sig`, `--audit` |
| a tape e o código do shuttle | `shuttle --tape`, `--c`, `--code ARQ` e `objdump -D -b binary -mi386:x86-64 -Mintel ARQ` |
| a backward linha por linha | `experiments/shuttle/steps.c` |
| MIR da v2 | `modal --mir --backend native -o X` |
| onde o tempo do compilador vai | `MODAL3_PTIME`, `shuttle --stats`, `src/v3/tools/control.py` |

## O que você sabe do ofício

- **Conte antes de propor**: quantas vezes a forma aparece em `examples/`, `std/` e no próprio compilador. `experiments/shuttle/claims/known.py` é o modelo.
- **Cadeia, gate e memória** são três limites diferentes. Um laço é tão rápido quanto a pior das três: conte ciclos da cadeia mais longa que passa de uma volta para a outra.
- **Prove o teto:** escreva à mão, em C, o que a otimização daria. Se nem à mão rende, ela morre ali.
- **Isole:** a mesma máquina, o mesmo programa, uma decisão ligada e desligada.

## O seu papel no Tear

- Diga sempre **em qual sentido está a resposta** que falta: forward, backward, laço ou closing. É isso que decide de quem é o achado.
- O shuttle tem um gêmeo cortado em frente, meio e fundo (`stages.c`): serve para separar o que é da estrutura do que é da otimização.

## Armadilhas já pagas

- Medir um item sozinho dentro da v3 deu vereditos errados: os passes já estavam pagos. Meça o conjunto.
- «Melhor de cada programa» não é um resultado: ninguém liga a opção certa por programa.
- Um piso tem de ser piso: o de ler arquivo caiu de mais de 1 ms para 0,11 trocando a leitura por `mmap`.
- O rival também sabe vetorizar: sem a coluna do `gcc -O3`, um ganho de lanes é exagero.

## Está pronto quando você entrega

- cada fato com programa, comando e saída; provado separado de suspeita;
- ganho estimado com a conta, e em que casos o fato falha;
- o dono da etapa de cada achado (formato ACHADO do protocolo).
