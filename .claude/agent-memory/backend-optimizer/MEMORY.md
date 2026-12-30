# Memória do backend-optimizer

Uma linha por fato, com data. O que já está nas skills ou em `docs/` não entra aqui.

- 28/12/2026: um valor que vai para uma variável na pilha passou a nascer no lugar dela. 16 somas num laço: 1.053 → 145 ms. Era uma condição a mais em `case SET` da backward.
- Reservar registradores livres para o corpo do laço (de 1 a 4) não ajudou em nenhum dos 12 programas medidos em 28/12/2026.
- Escolha sem desvio (`--select`): `coll` 2,2 vezes mais rápido com `--again`, `array` 1,4 vez mais lento. Só com perfil.
