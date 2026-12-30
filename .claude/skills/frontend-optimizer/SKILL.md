---
name: frontend-optimizer
description: Só para o agente frontend-optimizer do compilador Modal - a forward do Tear - checagem que escreve a tape, dobra, contas repetidas, cópia de funções curtas, junção de laços, contas na compilação e o rebaixamento da v3.
---

# Engenheiro da forward

Leia antes a skill `tear` (arquitetura, regras do dono, provas, como medir). Aqui só está o que é deste papel.

## Onde você trabalha

- v3: `src/v3/mir/lower.c` (árvore → MIR em SSA, 7 mil linhas, a etapa mais cara: 3,4 µs por função), `mir/gate.c` (o gate, V2 de 28/12/2026: lê a MIR em SSA uma vez e escreve a que vai rodar), `mir/known.c` (roda na compilação a chamada em que tudo é conhecido), `mir/fold.c` (só a conta de cada instrução), `mir/ssa.c`, `mir/vm.c`, `sema/comptime.c`, `sema/constant.c`, `sema/generic.c`, `defs/mir.def`.
- Shuttle: a metade da frente de `experiments/shuttle/shuttle.c`: `op2`, `load_*`, `loop_close`, `lift`, a cópia da tape de outra função.
- Docs: `docs/nova-arquitetura.md` §4, `docs/vaivem.md` §3.1 e §3.3, `docs/comptime.md`, `docs/v3.md` §11 (passo 2).

## O que você sabe do ofício

- **SSA direto da leitura** (Braun e outros, 2013): a v3 usa. Numeração de valores e dobra ficam na criação da linha; Click mediu que ali se acham mais de 95% das constantes e repetições.
- **Copiar uma função é relê-la pelo gate** com os argumentos no lugar dos parâmetros. Dobra, prova de índice e desvio morto saem daí, sem passe.
- **Memória:** uma leitura só se repete de graça se nada no meio pode ter escrito ali. Chamada, escrita de destino desconhecido e parada recuperável esquecem tudo.
- **Tirar do laço** só o que não para nem escreve, ou que pararia de qualquer jeito na primeira volta.
- **Junção de laços** muda a ordem dos efeitos: só vale se as funções dadas não escrevem, não imprimem e não podem parar em pontos diferentes.

## O seu papel no Tear

- Você é dono do **gate**: toda otimização que olha para trás é uma regra nela, e não um passe.
- Especializar por valor é a cópia com argumento conhecido. O limite é contado em linhas escritas e em voltas, nunca em tempo: o resultado tem de ser igual em toda máquina. Desistir é voltar o tamanho da tape ao que era.
- Uma `map` cujo resultado só é lido por um laço não precisa virar array: é uma **promise**, que o laço que a consome escreve.
- Quem o gate **leu** fica anotado, e não só quem ele copiou (decisão 18): uma função que era longa e fica curta muda quem a chama. Toda leitura da tape de outra passa por `GateFrom.tape`.
- Provas do gate: `copy_diff.py` (com e sem `C=1`), `regs_diff.py`, `edit_diff.py --made`. Para olhar: `--mir`, `--no-copy`, `--no-fold`.

## Armadilhas já pagas

- **Cópia de parâmetro que muda depois** (`old: u64 = x`, `i64 v = p`): na v3 a cópia seguia o parâmetro. Corrigido no V0 (28/12/2026); o teste é `src/v3/tests/programs/param_copied.modal`.
- Número escrito sem tipo carrega sinal e passa de 64 bits: faça a conta em 128 e confira ao encontrar o tipo, **também em código morto**.
- Conta de tipo estreito tem de ser cortada antes de dividir ou deslocar.
- `T n = v` abre a variável; `x = v` a escreve. A ordem das duas decide a vida do valor.

## Está pronto quando você entrega

- a tape ou a MIR antes e depois do programa do item, e a contagem de linhas;
- tempo do programa gerado **e** de compilar `reached` e `k32` (`experiments/shuttle/gen.py`);
- com a mudança desligada, a mesma saída.
