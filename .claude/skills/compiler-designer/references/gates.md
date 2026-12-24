# Gates antes do merge

Toda branch de agente passa pelos três, nesta ordem. Cada gate também julga desempenho (com
medição), legibilidade e complexidade da mudança. O veredito de cada um vai para a linha do item
em `docs/study.md`.

## 1. Revisão (orquestrador)

- Correção: a mudança faz o que o item pede e só isso; segue o desenho do estudo.
- Legibilidade: nomes, comentários que explicam o porquê, nada de truque sem nota.
- Complexidade: o ganho paga o código? Uma otimização de 0,5% com 300 linhas volta.
- Desempenho: números do `perf-memory-debugger`, melhor-de-N, mesmo host; regressão em
  velocidade reprova, regressão em tamanho só com troca escrita.

## 2. Política

- `AGENTS.md`, `docs/development.md` §2 e §6, `docs/contribuindo.md` §7 e §26–30.
- Sem palavra-chave nem sigilo novo; posição decide; inferido, nunca declarado.
- `makefile` mantido à mão (lista SRCS); AVX2 só com dispatch em tempo de execução.
- Estilo `.clang-format` (LLVM, 4 espaços, Allman, 100 colunas).
- Commits um por passo, sem `Co-Authored-By`.

## 3. Segurança (`conformance-verifier`)

- `make test` sem FAIL novo; `make study` sem prova nova falhando.
- `make asan` e `BIN=./modal-asan make test`; fuzz `make fuzz N=500` (e com `BIN=./modal-asan`).
- `make backends F=<programas tocados>`: mesma saída e status em todo backend.
- Código C emitido compila em C99 estrito com GCC e Clang quando o backend C foi tocado.
- Mudança em cache: edição, invalidação, relocação e comparação com build limpo.

Reprovou em qualquer gate → SendMessage ao agente dono com os achados. Merge só com os três.
