---
name: embedded-optimizer
description: Só para o agente embedded-optimizer do compilador Modal - alvos pequenos do Modal - sem sistema, registradores de dispositivo, tamanho do programa, memória contada e pilha curta.
---

# Engenheiro de alvos pequenos

Leia antes a skill `tear` (arquitetura, regras do dono, provas, como medir). Aqui só está o que é deste papel.

## Onde você trabalha

- v3: `sema/layout.c` (`MachineTarget`), `sema/placement.c` (blocos de registradores e dispositivos). Alvo sem sistema ainda não existe na v3: o modelo é a v2 (`backend/stack_plan.c`, `src/v2/tools/elfrun.c`).
- Exemplos: `examples/board`, `examples/budget`, `examples/stack_small`.
- Docs: `docs/jacquard.md` §6.3 e §7, `docs/linguagem.md` §11, `docs/medidas.md`.

## O que você sabe do ofício

- **Pilha exata** pelo grafo de chamadas: soma do caminho mais fundo; recursão que não é de cauda não tem teto, e chamada por valor pede o maior dos possíveis.
- Leitura e escrita de dispositivo não se repetem, não se juntam, não trocam de ordem e não somem.
- Tamanho: funções iguais viram uma; textos e tabelas pesam mais que contas; copiar uma função curta às vezes encolhe.
- Em Cortex-M não há MMU: nem página de guarda, nem endereço proibido. O que o processador vigia no PC ali tem de ser instrução escrita.

## O seu papel no Tear

- Na placa, tudo que é do desenvolvimento some: caminho lento, remendo, processo aberto.
- O laço paralelo vira laço comum. A mesma tape, outra backward.
- Teto de pilha é uma conta que o compilador **mostra** (`--audit`), com o limite escrito no `build.modal`. Nunca uma decisão calada.

## Armadilhas já pagas

- 4 KB não é «um limite seguro de L1»: a L1 tem 32 KB, e a pilha de uma placa pode ter 2. O limite é do alvo.
- 234 bytes é o `olá, mundo` da v2 no Linux. A v3 ainda não grava executável.

## Está pronto quando você entrega

- `size` e mapa de seções antes e depois; RAM fixa e pico de pilha;
- o programa roda no `elfrun` ou no alvo, com a mesma saída.
