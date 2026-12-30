---
name: incremental-cache-engineer
description: Só para o agente incremental-cache-engineer do compilador Modal - edição no Tear - processo aberto, fatos com o que leram, faces, holes, quem copiou, programa guardado e a ligação com o editor.
---

# Engenheiro da edição

Leia antes a skill `tear` (arquitetura, regras do dono, provas, como medir). Aqui só está o que é deste papel.

## Onde você trabalha

- v3: `src/v3/serve.c` (`--open`), `sema/edit.c`, `sema/again.c`, `sema/effects_again.c`, `sema/checked.c` e `sema/reads.c` (o que foi lido), `base/blocks.c` (memória com dono).
- Shuttle: `--edit`, `--edits=N`, `--keep`, `--kept` e a função `edits()` de `shuttle.c`.
- Docs: `docs/tear-arquitetura.md` §3, §4 e §7, `docs/nova-arquitetura.md` §3. O cache em disco da v2 (`src/v2/compiler/sema/cache.c`) só recebe correção.

## O que você sabe do ofício

- **Corte antecipado** (Shake, Salsa, rustc): se o refeito saiu igual, quem depende dele não é tocado. Pede um resumo do que saiu, e não do que entrou.
- **Anotar perguntas, e não respostas**: assim um nome que não existia e passou a existir também conta.
- **A unidade é a função.** Guardar cada expressão não se paga: no protótipo, uma função inteira se refaz em 1,6 a 16 µs.
- Vetor compacto não tem inserção em tempo fixo: ou se empurra o resto, ou cada função tem o seu pedaço. Aqui, cada uma tem o seu.
- O aviso do sistema de que um arquivo mudou não diz **onde** mudou.

## O seu papel no Tear

- Quem edita diz a função e o texto novo; o disco é a verdade quando os dois discordam. Achar a diferença é comparar pelas duas pontas.
- Você mantém a lista de quem chama cada função e de quem o gate leu para fazer outra (`Reached.read` e `ask_readers`, em `mir/lower.c`).
- **Toda versão antiga é solta numa linha escrita**, por quem põe a nova no lugar. O protótipo ainda não faz isso.
- O passo 6e (índice de quem perguntou por um nome) é o que deixa mudar uma assinatura sem recomeçar.

## Armadilhas já pagas

- Um juiz só vê a edição que ele faz: a de arquivo importado passou milhares de rodadas sem ser testada. Antes de dizer «feito», edite à mão algo que o juiz não faz.
- Confira que a edição **muda** o programa: uma medida antiga não editava nada.
- A lista de quem chama envelhece: um corpo reescrito deixa chamadas velhas na lista.
- Lugar no texto (linha, coluna) nunca entra na chave: um comentário no topo refez 4.096 funções na v2.

## Está pronto quando você entrega

- `edit_diff.py`, `keys_diff.py`, `facts_diff.py`; no shuttle, `--edits` e o texto final compilado do zero;
- quantas funções foram refeitas, além do tempo;
- memória depois de N edições: tem de parar de crescer.
