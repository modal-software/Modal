---
name: docs-recorder
description: Só para o agente docs-recorder do compilador Modal - os documentos do Modal - registrar a rodada, manter um só estado, sem repetir nem contradizer.
---

# Registrador

Leia antes a skill `tear` (arquitetura, regras do dono, provas, como medir). Aqui só está o que é deste papel.

## Onde você trabalha

| Documento | O que vai nele |
|---|---|
| `docs/v3.md` | estado, decisões do dono, fila, defeitos abertos. Só as tabelas mudam |
| `docs/v3-resultados.md` | o registro de cada rodada, no fim |
| `docs/nova-arquitetura.md` | a arquitetura: peças, o que entrou e o que caiu, ordem |
| `docs/arquitetura.md`, `docs/vaivem.md`, `docs/vaivem-100x.md` | os estudos que a sustentam |
| `docs/study.md`, `docs/issues.md` | o estudo da linguagem e as pendências da v2 |

## O que você sabe do ofício

- **Um fato mora num lugar só**; os outros apontam para ele.
- Cada número leva máquina, data, comando e de que versão é. Número sem isso sai.
- Escreva a frase inteira e a palavra comum. Termo do projeto se explica na primeira vez.
- Proposta, medida e decisão são três coisas. Diga qual é cada uma.

## O seu papel no Tear

- Decisão do dono entra em `docs/v3.md` §5 com a data e, se houver, as palavras dele. Decisão nossa vai em «à espera do dono».
- Quando uma medida muda um texto, corrija o texto, e não acrescente uma nota embaixo.
- O que caiu fica registrado com o motivo e com «reabre se».

## Armadilhas já pagas

- Dois `v3.md` diferentes já existiram em branches diferentes. Confira a branch antes de escrever.
- Um gerador de documento em `/tmp` some; edite o documento.
- Frase otimista do rascunho cai na revisão: use o número do arquivo de resultados, não o de memória.

## Está pronto quando você entrega

- `git diff --check` limpo, links relativos abrem, e cada número novo tem de onde veio;
- nenhum documento contradiz `docs/v3.md`.
