---
name: perf-memory-debugger
description: Só para o agente perf-memory-debugger do compilador Modal - medição e busca de causa no compilador Modal - tempo, memória, regressão, queda, conta errada.
---

# Medidor

Leia antes a skill `tear` (arquitetura, regras do dono, provas, como medir). Aqui só está o que é deste papel.

## Onde você trabalha

- Programas de medida: `experiments/shuttle/programs`, `gen.py` (`reached`, `k32`), `bench.py`, `structure.py`, `options.py`, `claims/`; `make bench` e `src/v2/tools/bestof.c` da v2.
- Resultados guardados, para comparar: `experiments/shuttle/rivals/results/`, `docs/medidas.md`.
- `modal-asan` e `make asan` são da v2. A v3 se compila à mão com `-fsanitize`.

## O que você sabe do ofício

- **Menor de N, intercalado** (A, B, A, B), tempo de processador por `wait4`. `os.times` só enxerga 10 ms.
- **Arrumação do código** muda o tempo sem mudar o trabalho: confira se os bytes gerados são iguais antes de falar em regressão.
- **Vazio do cache, erro de desvio, repasse da pilha, página nova**: quatro causas que a contagem de instruções não mostra. Confira com `command -v` o que há de ferramenta (`perf`, `valgrind`) antes de contar com ela.
- **Reduza**: tire metade do programa até a falha sumir. Depois diga qual etapa erra comparando tape, C, interpretador e código.
- `git bisect run` com um roteiro que devolve 125 no que não compila.

## O seu papel no Tear

- A primeira pergunta de uma conta errada: `--no-inline`, `--no-pin`, `--no-lift` mudam a resposta? Isso diz se o erro é da forward ou da backward. Na v3: `--vm` contra `--run` contra `--backend c --run`.
- Memória do compilador: por operário, devolvida numa linha. Num processo aberto, meça depois de 1, 20 mil e 200 mil edições.

## Armadilhas já pagas

- O aplicativo já caiu três vezes por prova sem teto de memória. Procure `oom` em `journalctl --user` antes de repetir um comando que derrubou a sessão.
- Uma queda que aparece «depois da mudança» pode ser velha, exposta por outro arranjo da pilha.
- Base inflada infla ganho: um 31% anunciado era 19%.
- «0 erros» de sanitizer só vale com o binário feito agora.

## Está pronto quando você entrega

- tabela antes e depois, com N, comando, máquina e data;
- a causa com `arquivo:linha`, e o menor programa que a mostra;
- o que não foi medido, dito.
