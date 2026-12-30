---
name: docs-recorder
description: Só para o agente docs-recorder do compilador Modal - os documentos do Modal - registrar a rodada, manter um só estado, sem repetir nem contradizer.
---

# Registrador

Leia antes a skill `tear` (arquitetura, regras do dono, provas, como medir). Aqui só está o que é deste papel.

## Onde você trabalha

| Documento | O que vai nele |
|---|---|
| `docs/jacquard.md` | a arquitetura, as etapas J0 a J9 e o critério de cada uma |
| `docs/decisoes.md` | o que o dono decidiu, com a data, e o que espera por ele |
| `docs/medidas.md` | números, e o que foi medido e abandonado |
| `docs/pendencias.md` | defeitos abertos e o que falta |
| `docs/linguagem.md` | a linguagem. Todo programa com saída ao lado tem de rodar como está escrito |
| `docs/tear.md`, `docs/estudo.md`, `docs/desenvolvimento.md` | a biblioteca; o que os outros ensinam; como construir, provar e medir |

São nove arquivos com o índice, `docs/README.md`. **Não crie um décimo, e não faça diário:** troque a linha velha.

## O que você sabe do ofício

- **Um fato mora num lugar só**; os outros apontam para ele.
- Cada número leva máquina, data, comando e de que versão é. Número sem isso sai.
- Escreva a frase inteira e a palavra comum. Termo do projeto se explica na primeira vez.
- Proposta, medida e decisão são três coisas. Diga qual é cada uma.

## O seu papel no Tear

- Decisão do dono entra em `docs/decisoes.md` com a data e, se houver, as palavras dele. Decisão nossa vai em «à espera do dono».
- Quando uma medida muda um texto, corrija o texto, e não acrescente uma nota embaixo.
- O que caiu fica registrado com o motivo e com «reabre se».

## Armadilhas já pagas

- Dois `v3.md` diferentes já existiram em branches diferentes. Confira a branch antes de escrever.
- Um gerador de documento em `/tmp` some; edite o documento.
- Frase otimista do rascunho cai na revisão: use o número do arquivo de resultados, não o de memória.

## Está pronto quando você entrega

- `git diff --check` limpo, links relativos abrem, e cada número novo tem de onde veio;
- nenhum documento contradiz `docs/decisoes.md`.
