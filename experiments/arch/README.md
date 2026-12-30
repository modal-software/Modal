# O plano do Tear, medido

As provas de [ESTUDO.md](ESTUDO.md), de 24/12. Medido em 24/12/2026 num Ryzen 3 3200G (4 núcleos, Zen+),
Linux 7.3.7, gcc 16.2.1, com outros programas abertos, sobre a v3 em `53c9f4f`. Nada aqui muda `src/`: os dois `.patch`
são para uma cópia. Os tempos são o menor de várias rodadas alternadas, salvo onde está escrito outra coisa.

| Arquivo | A pergunta |
|---|---|
| `calls.c`, `calls.sh`, `*.modal` | quanto vale manter valores em registradores através de uma chamada, e passar argumentos neles |
| `outside.c` | dá para melhorar um programa enquanto ele roda, de outro processo, sem que ele possa escrever código? |
| `kept.patch`, `snap_check.sh`, `runs.c`, `key.c` | quanto custa rodar de novo um programa guardado pronto, e saber que ele ainda vale |
| `mmu.c`, `stale.modal` | o que a proteção de páginas custa e o que ela dá: marcar escrita, tirar o teste de índice, matar o endereço solto |
| `scan.c`, `scanner-swar.patch`, `constants.c` | quanto a leitura pesa, quanto se ganha de 8 em 8 bytes, e quantas contas só têm números |
| `lang.c`, `lang.sh` | a metade de máquina da v3 serve a outra linguagem, sem nada do Modal? |
| `foreign.c`, `foreign.sh`, `kernels.*` | uma função compilada por C, C++, Rust ou Zig pode ser uma peça como as outras? |

Da raiz, depois de `make v3`:

```
bash experiments/arch/calls.sh ./modal3
bash experiments/arch/lang.sh
bash experiments/arch/foreign.sh
gcc -O1 -fno-ipa-cp -fno-ipa-sra -fno-ipa-ra experiments/arch/outside.c -o outside
./outside flip 3; ./outside split 3; ./outside delay 20000
for m in slow fast outside watch; do ./outside weave $m; done
gcc -O2 -falign-loops=32 experiments/arch/mmu.c -o mmu && ./mmu marks && ./mmu guard && ./mmu drop
gcc -O2 experiments/arch/key.c -o key && ./key 1 3446307 && ./key 100 34000
```

`kept.patch` numa cópia:

```
mkdir COPIA && git archive HEAD | tar x -C COPIA
patch -d COPIA -p1 < experiments/arch/kept.patch && make -C COPIA v3 && cd COPIA
MODAL3_SNAP=prog.kept ./modal3 --run prog.modal    # roda e guarda
./modal3 --snap prog.kept                          # roda o guardado, sem compilar
MODAL3_RAN=1 ./modal3 --run prog.modal             # quantas das funções compiladas foram chamadas
bash snap_check.sh ./modal3 $(find examples src/v3/tests/programs -name '*.modal')
```

`scan.c` e `constants.c` se ligam com os objetos da v3 menos `main.c` (`src/v3/*/*.c` e `src/tear/{tear,grow,green}.c`, sem
`tools/`, `tests/` e `stencils_v3.c`), e recebem os arquivos: `git ls-files '*.modal' | xargs ./constants`.
`reached.modal` é feito por um dos blocos `awk` de `src/v2/tools/bench.sh`.

## Chamadas dentro de um laço (`calls.sh`)

Tempo de CPU, em ms. As quatro linhas do meio são C feito à mão, compilado com `gcc -O1`, sem embutir nada e sem o `gcc`
espiar a função chamada (`-fno-ipa-ra`). «Nenhum fica» tira do `gcc` os seis registradores que o C preserva, que é a
regra de hoje da v3. É um modelo: a v3 não foi mudada.

| | `calls`, 100 milhões de voltas | `nest`, 30 milhões de voltas | `fib(38)` |
|---|---|---|---|
| **v3 hoje, `--run`** | 557 | 161 | 217 |
| argumentos na memória, nenhum fica | 721 | 173 | 278 |
| argumentos na memória, seis ficam | 388 | 115 | 224 |
| argumentos em registradores, nenhum fica | 559 | 126 | 176 |
| **argumentos em registradores, seis ficam** | **207** | **93** | **174** |
| o mesmo, e quem chama lê o que a chamada estraga (`-fipa-ra`), sem os seis | 207 | 85 | 176 |

As duas mudanças valem juntas mais que cada uma: 3,5 vezes em `calls`, 1,9 em `nest`. Ler os registradores que a função
chamada estraga, no lugar dos seis, empata com eles em `calls` e `fib` e ganha 9% em `nest`.

## Melhorar de fora (`outside.c`)

O pai tem o código num `memfd` com vista de escrita. O filho tem as mesmas páginas só para ler e rodar, o arquivo está
selado (`F_SEAL_FUTURE_WRITE`), e o filho abriu mão de criar código (`PR_SET_MDWE`). O programa confere, no começo, que
o filho não consegue abrir outra vista de escrita nem mudar a dele.

| | |
|---|---|
| `flip`: trocar o destino de uma chamada enquanto o filho passa por ela, campo alinhado | 134 milhões de trocas, 545 milhões de voltas, nenhuma errada |
| `split`: o mesmo com o campo entre duas linhas do cache | o filho morre em menos de um segundo, em 7,2 e em 5,7 milhões de trocas |
| `delay`: da escrita no pai até o destino novo rodar no filho | mediana 0,21 µs, 99% em até 0,33 µs |
| `weave slow`, `weave fast`: a versão com chamadas, e a com o corpo no lugar | 825 a 847 ms, e 415 a 424 |
| `weave outside`: começa na lenta; o pai tira amostras do filho, acha a função e troca a chamada | **412 a 421 ms**, com a troca entre 3 e 19 ms depois do começo |
| `weave watch`: só as amostras, 4.000 por segundo, sem trocar nada | 826 a 841 ms: o custo some no ruído |

A versão nova já estava pronta. O tempo de tecê-la não está aí; na v3, uma função custa cerca de 4 µs.

## O programa guardado (`kept.patch`)

O programa vai inteiro para lugares fixos (`MAP_FIXED_NOREPLACE`, acima de 4 GB), então nada precisa ser relocado.

| | Compilar e rodar | Rodar o guardado |
|---|---|---|
| `hello` | 0,38 ms | 0,22 ms (um programa C estático vazio: 0,17 a 0,21) |
| `reached`, 54.002 funções, 4 operários | 132 a 166 ms | **1,5 ms**, dos quais 1,25 é o programa |
| `reached`, 1 operário | 404 a 410 ms | o mesmo |

- **Guardar custa.** 19 ms em `reached`, em série, para um arquivo de 9,4 MB. `hello` são 16 KB.
- **Saber que ainda vale** (`key.c`): perguntar ao sistema por 1 arquivo, 3 µs; por 100, 47 µs. Ler e dar nome ao
  conteúdo dos 3,4 MB de `reached`, 1,1 ms; de 100 arquivos de 34 KB, 1,1 ms.
- **Sai igual?** Dos 251 programas que a checagem aceita, 211 têm `main` e cabem no corte. Em 207, a saída, as mensagens
  e o status são os mesmos. Os outros quatro: `pipes`, `equal_reprint` e `compile_print` imprimem **durante a
  compilação**, e o guardado não repete isso; `stack_names` difere por uma simplificação do protótipo (a função que a
  pilha cheia nomeia).
- **Quanto do programa roda** (`MODAL3_RAN=1`): 99,7% das funções compiladas são chamadas, em 208 programas. São
  pequenos: o maior tem 37 funções. Em `reached`, todas.

## Páginas (`mmu.c`)

| Saber quais páginas foram escritas | |
|---|---|
| página protegida e sinal (`mprotect` e `SIGSEGV`) | 4,4 µs na primeira escrita de cada página |
| `userfaultfd` assíncrono | 0,46 a 0,51 µs |
| uma marca escrita pelo próprio programa | cerca de 0,5 ns por escrita, perto do ruído |

| Tirar o teste de índice | |
|---|---|
| `a[i]` com o teste | 0,38 ns |
| sem teste, com 16 GB de `PROT_NONE` atrás (todo índice de 32 bits num array de `u32`) | 0,33 ns; 0,52 se o laço não estiver alinhado |

| Devolver uma região | 16 KB | 256 KB | 4 MB | Um ponteiro guardado lê |
|---|---|---|---|---|
| `munmap` | 1,5 µs | 8,1 | 114 | os bytes da próxima região, 400 vezes em 400 |
| `MADV_DONTNEED` (o que a v3 faz nas regiões dela) | 0,8 | 6,0 | 96 | zeros |
| `MADV_DONTNEED` e `PROT_NONE` | 1,9 | 7,3 | 99 | **para**, 400 em 400 |
| `MADV_GUARD_INSTALL` (Linux 6.13) | 1,0 | 7,1 | 113 | **para**, 400 em 400 |

Nos quatro, a memória volta ao sistema.

`stale.modal` é o mesmo defeito num programa do Modal de hoje: uma vista guardada depois de `free` lê os dados do `vec`
seguinte. Imprime `702` onde estava `2`, com status 0. Sem o segundo `vec`, o programa morre com status 1 e sem mensagem.

## Ler (`scan.c`, `constants.c`)

| | `reached`, 3,4 MB | texto como o da std, 2,4 MB |
|---|---|---|
| bytes por token | 2,5 | 6,1 |
| tokens | 13,2 ms (3,8 ns por byte) | 5,8 ms (2,4) |
| tokens, de 8 em 8 bytes (`scanner-swar.patch`) | 13,1 | 5,2 |
| árvore | 14,5 ms | 5,7 |
| dar nome ao conteúdo | 0,7 ms (5 GB/s) | |

Achar os tokens é 3,5% da compilação de `reached` com um operário (376 ms). De 8 em 8, o ganho vai de nada a 11% dessa
parte. Nos 416 arquivos `.modal` do repositório há 1.841 contas de dois valores, e 78 (4,2%) só têm números embaixo. Em
`reached`, nenhuma de 109.080.

## Outra linguagem (`lang.sh`)

`lang.c` é uma linguagem de listas, com 113 linhas. Ela inclui só `tear.h` e `mir.h` e se liga a 15 arquivos `.c` de
`tear`, `base` e `mir` (9.022 linhas, com os cabeçalhos deles e `mir.def`): nada do parser, da checagem nem do rebaixamento do Modal. `fib(35)` compila e roda em
52 ms, pelo código de máquina, e o mesmo programa sai pelo C.

## A peça estrangeira (`foreign.sh`)

`foreign.c` lê arquivos `.o`, tira a função pedida e o que ela pede, dá lugares na memória e preenche as lacunas, uma
por relocação. Nenhum ligador roda. `mean`, em C, chama `sum`, que não está no arquivo dela: quem responde essa lacuna é
escolhido na hora.

| Quem responde `sum` | Peças | Ler, pôr no lugar e preencher |
|---|---|---|
| `sum_any`, C, `gcc` | 224 B | 0,05 ms |
| `sum_avx2`, C, `gcc`, só se o processador tiver | 448 B | 0,05 |
| `sum_avx2`, C, `clang` | 416 B | 0,04 |
| `sum_cpp`, C++, um template | 198 B | 0,04 |
| `sum_rust`, Rust | 259 B | 0,04 |
| `sum_zig`, Zig | 277 B | 0,09 |
| ninguém | recusada: «nobody answers sum» | |

Os seis dão o resultado certo. Três tipos de relocação bastaram: chamada, dado por distância e dado por endereço.
Outra qualquer num trecho de código é recusada. **Um cuidado:** se as duas funções estão no mesmo arquivo, o
compilador copia uma dentro da outra ou conta com os registradores que ela não estraga. A lacuna que se troca tem de ser
uma função declarada e não escrita ali.

## Fechar o corpo em três passadas, no Ryzen

`experiments/tear/finish.patch`, da branch `claude/v3-travessia`, só tinha sido medido numa máquina virtual. Aqui, as
duas versões em turnos, até o programa terminar:

| | Hoje | Com o patch | |
|---|---|---|---|
| `reached`, 1 operário | 380 ms | 338 | −11% |
| `reached`, 4 operários | 124 (mediana 145) | 117 (131) | −6% (−10%) |
| `K32`, 1 operário | 321 | 294 | −8% |
| `K32`, 4 operários | 100 (111) | 93 (95) | −7% (−14%) |

O C emitido é o mesmo nos 374 programas de `examples` e `src/v3/tests/programs`, em `reached` e em `K32`.
