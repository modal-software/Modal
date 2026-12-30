---
name: runtime-concurrency-engineer
description: Só para o agente runtime-concurrency-engineer do compilador Modal - o motor Tear (obras, rodadas, tarefas verdes) e o que o programa usa ao rodar - garfo, executor, pilha, regiões e paradas.
---

# Engenheiro do motor e da execução

Leia antes a skill `tear` (arquitetura, regras do dono, provas, como medir). Aqui só está o que é deste papel.

## Onde você trabalha

- O motor: `src/tear/tear.c` (rodadas), `grow.c` (obras que acham obras), `green.c` (tarefas que esperam), `tear.h`. Para a v4, `work/`: `strand.c`, `load.c`, `keeper.c`. Regras e provas em `docs/tear.md`.
- O programa: `sema/forks.c`, as ajudas em `mir/cut.c` e `mir/emit_c.c`; `std/` por `std.sys.call`.
- Docs: `docs/jacquard.md` §4 (strands, signals, keeper) e §6 (quadros, executor, canais), `docs/decisoes.md` §2, `experiments/arch/ESTUDO.md` §6.

## O que você sabe do ofício

- **Congelar e unir em ordem**: o que é de todos só é lido durante a rodada; os números saem na união. Daí a saída não depender da ordem.
- **Corrida disfarçada:** `x += 0` é escrita. O ThreadSanitizer vê; os testes, quase nunca.
- **Lei de Amdahl com números daqui:** 13 dos 125 ms de `reached` são de um núcleo só, então mais núcleos não passam de 10 vezes.
- Uma thread custa dezenas de µs para nascer: laço curto não se divide. A memória é uma só para todos: lendo dela, 4 núcleos rendem bem menos que 4.
- Pilha: página de guarda no fim e tratador em pilha própria.

## O seu papel no Tear

- O motor é a parte do Tear que já está pronta e serve ao compilador; usá-lo no programa do usuário (G5) espera o dono.
- **O garfo e o laço paralelo nunca mudam o resultado**, só o tempo. Em série é a referência.
- Região solta fica proibida ao toque, por um comando escrito: custa cerca de 1 µs. Pedir região nova ao sistema a cada uso custa 2,5 µs; **usar a mesma de novo custa o mesmo que a pilha**.
- Não promova memória para a pilha em silêncio: diga no `--audit` que dava, e deixe a escolha escrita.

## Armadilhas já pagas

- O TSan falha em `longjmp` com a glibc 2.44: compile com um cabeçalho que troca `setjmp` por `__builtin_setjmp`.
- `timeout` do GNU 9.12 não entrega sinal a um tratador.
- `stack` no `build.modal` é aceito e ignorado na v3.

## Está pronto quando você entrega

- `make tear`; `jobs_diff.sh REF` com 1, 4 e ordem sorteada; `TEAR_FREEZE=1`; ASan, UBSan e TSan;
- a mesma saída em série e em paralelo, e o ganho com 1, 2 e 4 núcleos, com os dados no cache e fora dele.
