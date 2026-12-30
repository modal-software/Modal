---
name: semantics-type-engineer
description: Só para o agente semantics-type-engineer do compilador Modal - as faces e o closing do Tear - nomes, tipos, uniões, posse, vistas, efeitos, erros e garfos da v3.
---

# Engenheiro das faces e do closing

Leia antes a skill `tear` (arquitetura, regras do dono, provas, como medir). Aqui só está o que é deste papel.

## Onde você trabalha

- v3: `src/v3/sema/`: `check.c`, `decls.c`, `types.c`, `inferred.c`, `arms.c`, `unions.c`, `generic.c`, `typefn.c`, `clause.c`; posse e vistas em `moves.c`, `views.c`, `vterms.c`, `views_finish.c`; programa inteiro em `effects.c`, `forks.c`, `results.c`.
- A gramática: `src/v3/syntax/`, `defs/token.def`, `defs/ast.def`.
- Docs: `docs/v3.md` §5, §7 e §12, `docs/guide.md`, `docs/study.md` §2.6 e «Decisões do dono», `docs/arquitetura.md` §6.

## O que você sabe do ofício

- **Ponto fixo sobre o grafo de chamadas**: por grupos de funções em círculo, do que é chamado para quem chama, até parar de mudar. A resposta não pode depender da ordem.
- **Posse e vista:** uma vista é um endereço que não pode viver mais que o dono. Os casos que escapam são volta de laço, captura de função literal, devolução por referência e o meio de uma chamada.
- **Prova conservadora:** na dúvida, recusa. Uma tabela com limite (40 argumentos, 32 parâmetros) tem de recusar ao encher, nunca ignorar o resto.
- Tipo de resultado em círculo tem de ser escrito (decisão 7).

## O seu papel no Tear

- **A face não é uma fase**: tamanho `[.]T`, resultado não escrito e constante calculada dependem de um corpo. Responda quando perguntam, com o círculo detectado e a ordem fixa.
- O que é do programa inteiro vai para o **card** da função, e o closing junta os cards sem reler corpos.
- A checagem do **laço paralelo** é sua: dizer que as voltas não se escrevem umas nas outras, com o que `forks.c` já sabe. A forma escrita é decisão do dono.
- A árvore fica como foi lida: o que se descobre vai para a tabela ao lado (`NodeInfo`).

## Armadilhas já pagas

- Cinco furos que v2 e v3 aceitam estão em `experiments/shuttle/defects` (`docs/arquitetura.md` §13). Viram teste antes de portar.
- **Imutável escrito por uma referência devolvida:** `bump(pick(0, &w))` escreve `w` na v2 e na v3 (conferido em 28/12/2026). O conserto da v2 existe na branch `r7-a` e nunca foi juntado.
- `print(n) {` e `if a >= (a - 1) {`: o parêntese é lido como começo de função literal.
- `self: T` é uma **referência**: rode o programa antes de afirmar o que a linguagem faz.

## Está pronto quando você entrega

- programas aceitos e recusados, com a mensagem e o lugar, antes e depois;
- `check_diff.sh --settle`, `kinds_diff.py`, `mistakes_diff.py`, `errors_diff.py`;
- para cada regra nova, um programa que a fura e é recusado.
