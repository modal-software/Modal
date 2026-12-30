# Memória do frontend-optimizer

Uma linha por fato, com data. O que já está nas skills ou em `docs/` não entra aqui.

- O rebaixamento é o mais caro da v3: 183 de 375 ms em `reached` com 1 operário (24/12/2026).
- Em 126 programas de exemplo, 45% das chamadas dão ao menos um número conhecido, e pouco mais da metade delas vai para função curta, que a cópia já resolve (`experiments/shuttle/claims/known.py`, 28/12/2026).
- map, map, fold num laço só: 2,0 a 2,1 vezes mais rápido que em três laços escritos à mão, no shuttle e na v3 (28/12/2026).
- `map` e `fold` da std no `--run` da v3 levam 291 ms onde um laço escrito à mão leva 16 (18 vezes); v2 nativa 40 contra 13; C com gcc -O3 9,6 contra 4,0. Programas em `experiments/shuttle/claims/` (28/12/2026).
