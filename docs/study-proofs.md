# Provas executáveis de docs/study.md

Gerado por `make study MD=docs/study-proofs.md`. Não edite à mão: rode de novo.

Execução: 7944bad, Linux x86_64, backends: gcc, clang, elf.

Cada prova roda os programas descritos no estudo com o compilador desta árvore e compara o que o estudo registrou (*esperado*) com o que o compilador fez (*observado*). Tempos são checados só pela razão de crescimento quando a entrada quadruplica; contagens, saídas e tamanhos são checados exatamente. Os programas fixos estão em `src/v2/tests/study/`; as famílias geradas estão em `proofs.py`.

| Prova | Seção | Estado | Afirmação |
|---|---|---|---|
| [`stages`](#stages) | §1.1 | confirmada | Um estágio alimenta, sequencia ou continua um braço conforme a forma do que está nele. |
| [`arms`](#arms) | §1.2 | confirmada | Braços agrupados e encadeados, braço como instrução e como expressão, `x.(x + 2)` e `x.(-2)`: mesma saída em GCC, Clang e ELF. |
| [`proposals-rejected`](#proposals-rejected) | §1.2, §1.6 | confirmada | A branch rejeita `.(+ 2)`, `else:` e `.(par campo: f)`, as três sintaxes propostas. |
| [`eval-order`](#eval-order) | §1.3 | confirmada | O C emitido deixa a ordem dos argumentos ao compilador C: GCC avalia da direita para a esquerda, Clang e o ELF seguem o fonte. |
| [`arms-count`](#arms-count) | §1.4 | confirmada | `led_stage` guarda a contagem de braços em 8 bits: com 256 braços o estágio seguinte consome o match inteiro, com 257 continua só o último braço, e o ciclo se repete a cada 256. |
| [`arms-quadratic`](#arms-quadratic) | §1.4 | confirmada | Um estágio por braço copia a lista anterior a cada estágio: o trabalho do parser cresce com N², enquanto uma lista só cresce com N. |
| [`captures`](#captures) | §2.5 | confirmada | Os backends veem no máximo 64 capturas por literal: com 65 o Modal aceita e emite C que não compila (`v_v64`), e o nativo recusa a closure. |
| [`generic-arity`](#generic-arity) | §3.4 | confirmada | Uma especialização guarda até 8 parâmetros (`SPEC_MAX_BOUND`): o nono tipo formal sai como `unknown type`, embora declarado. |
| [`unit-ceiling`](#unit-ceiling) | §3.3 | confirmada | O build carrega no máximo 1.024 arquivos: 1.023 imports mais a entrada passam, 1.024 saem com status 2. |
| [`vm-descriptors`](#vm-descriptors) | §4.2 | confirmada | A VM de comptime guarda 256 descritores (`CT_DESCS`), um deles o de `u32`: 255 structs passam, a 256ª falha. |
| [`vm-retry-output`](#vm-retry-output) | §4.2 | confirmada | Quando a pilha da VM cresce, `evaluate_value` repete a avaliação e a saída da tentativa anterior já foi publicada: `evaluation` sai duas vezes a partir da profundidade 255. |
| [`interner-lengths`](#interner-lengths) | Apêndice: trabalho superlinear | confirmada | `type_slot` não mistura `len` no hash: arrays do mesmo elemento com comprimentos distintos caem no mesmo bucket e a checagem cresce com N². |
| [`cache-kinds`](#cache-kinds) | §2.1 | confirmada | O cache pula as fases que produzem os fatos de efeito: `--cache --sig` mostra `run time (prints, ...)` na execução fria e perde o motivo nas quentes. |
| [`cache-stale-comptime`](#cache-stale-comptime) | §2.1 | confirmada | Mudar o corpo de uma dependência não invalida o cache: com o cache quente, uma divisão por zero em comptime passa a ser aceita. |
| [`par-serial`](#par-serial) | §1.6 | confirmada | A referência serial da pipe paralela roda igual nos três caminhos; duas referências alcançam a mesma célula; `par` já é um nome válido de função. |
| [`callback-producer`](#callback-producer) | §2.4 | confirmada | Um produtor com callback que interrompe o percurso: imprime 4, 9 e a contagem 2. |
| [`junction`](#junction) | §5.9 | confirmada | A junção de `choose` dá `9 4` em todos os caminhos; o ELF tem 974 bytes com registradores e 1.270 com stencils; com um efeito por braço sai `9 1`, depois `4 11`. |
| [`reentry`](#reentry) | §5.10 | confirmada | Reentrar no mesmo produtor preserva a captura de cada ativação: outer 97 → inner 105 → outer 98 → inner 105. |
| [`native-sizes`](#native-sizes) | §5.7 | confirmada | Tamanho do ELF completo de quatro exemplos, com registradores e com stencils; os três executáveis concordam; só `loops` diverge da fixture. |

<a id="stages"></a>

## `stages` (§1.1): confirmada

Um estágio alimenta, sequencia ou continua um braço conforme a forma do que está nele.

Reproduzir: `make study P=stages`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| feed, sequence, open(5), open(6), closed(5), closed(6), gcc | left f 3 left f 2 f 20 f 20 f 99 4 3 21 99 21 100 | left f 3 left f 2 f 20 f 20 f 99 4 3 21 99 21 100 | ok |
| feed, sequence, open(5), open(6), closed(5), closed(6), clang | left f 3 left f 2 f 20 f 20 f 99 4 3 21 99 21 100 | left f 3 left f 2 f 20 f 20 f 99 4 3 21 99 21 100 | ok |
| feed, sequence, open(5), open(6), closed(5), closed(6), elf | left f 3 left f 2 f 20 f 20 f 99 4 3 21 99 21 100 | left f 3 left f 2 f 20 f 20 f 99 4 3 21 99 21 100 | ok |

<a id="arms"></a>

## `arms` (§1.2): confirmada

Braços agrupados e encadeados, braço como instrução e como expressão, `x.(x + 2)` e `x.(-2)`: mesma saída em GCC, Clang e ELF.

Reproduzir: `make study P=arms`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| arms12.modal, gcc | é dois nunca foi dois só o dois 10 21 11 21 7 3 5 -2 | é dois nunca foi dois só o dois 10 21 11 21 7 3 5 -2 | ok |
| arms12.modal, clang | é dois nunca foi dois só o dois 10 21 11 21 7 3 5 -2 | é dois nunca foi dois só o dois 10 21 11 21 7 3 5 -2 | ok |
| arms12.modal, elf | é dois nunca foi dois só o dois 10 21 11 21 7 3 5 -2 | é dois nunca foi dois só o dois 10 21 11 21 7 3 5 -2 | ok |

<a id="proposals-rejected"></a>

## `proposals-rejected` (§1.2, §1.6): confirmada

A branch rejeita `.(+ 2)`, `else:` e `.(par campo: f)`, as três sintaxes propostas.

Reproduzir: `make study P=proposals-rejected`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| rejected/plus.modal | expected an expression | expected an expression | ok |
| rejected/else.modal | expected a pattern | expected a pattern: a number, a range (`0..9`), a string, true, false, a name or _ | ok |
| rejected/par.modal | expected ')' after the stage | expected ')' after the stage | ok |

<a id="eval-order"></a>

## `eval-order` (§1.3): confirmada

O C emitido deixa a ordem dos argumentos ao compilador C: GCC avalia da direita para a esquerda, Clang e o ELF seguem o fonte.

Reproduzir: `make study P=eval-order`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| pair(left(), right()), gcc | right left 5 | right left 5 | ok |
| pair(left(), right()), clang | left right 5 | left right 5 | ok |
| pair(left(), right()), elf | left right 5 | left right 5 | ok |
| pair(p.v, change(&p)), gcc | 92 | 92 | ok |
| pair(p.v, change(&p)), clang | 12 | 12 | ok |
| pair(p.v, change(&p)), elf | 12 | 12 | ok |

<a id="arms-count"></a>

## `arms-count` (§1.4): confirmada

`led_stage` guarda a contagem de braços em 8 bits: com 256 braços o estágio seguinte consome o match inteiro, com 257 continua só o último braço, e o ciclo se repete a cada 256.

Reproduzir: `make study P=arms-count`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| 2 braços | this stage would continue several arms | this stage would continue several arms: put it inside the arm it is for | ok |
| 255 braços | this stage would continue several arms | this stage would continue several arms: put it inside the arm it is for | ok |
| 256 braços, gcc | 60 57 | 60 57 | ok |
| 256 braços, clang | 60 57 | 60 57 | ok |
| 256 braços, elf | 60 57 | 60 57 | ok |
| 257 braços, gcc | 10 57 | 10 57 | ok |
| 257 braços, clang | 10 57 | 10 57 | ok |
| 257 braços, elf | 10 57 | 10 57 | ok |
| 258 braços | this stage would continue several arms | this stage would continue several arms: put it inside the arm it is for | ok |
| 512 braços, gcc | 60 57 | 60 57 | ok |
| 512 braços, clang | 60 57 | 60 57 | ok |
| 512 braços, elf | 60 57 | 60 57 | ok |
| 513 braços, gcc | 10 57 | 10 57 | ok |
| 513 braços, clang | 10 57 | 10 57 | ok |
| 513 braços, elf | 10 57 | 10 57 | ok |

<a id="arms-quadratic"></a>

## `arms-quadratic` (§1.4): confirmada

Um estágio por braço copia a lista anterior a cada estágio: o trabalho do parser cresce com N², enquanto uma lista só cresce com N.

Reproduzir: `make study P=arms-quadratic`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| pico de nós, lista, 4096 braços | — | 1054 KB | info |
| pico de nós, lista, 4096/1024 | <= 5x | 4.4x | ok |
| fase parse, lista, 4096/1024 | <= 8x | 4.0x | ok |
| pico de nós, cadeia, 4096 braços | — | 143132 KB | info |
| pico de nós, cadeia, 4096/1024 | >= 6x | 8.8x | ok |
| fase parse, cadeia, 4096/1024 | >= 8x | 16.5x | ok |

<a id="captures"></a>

## `captures` (§2.5): confirmada

Os backends veem no máximo 64 capturas por literal: com 65 o Modal aceita e emite C que não compila (`v_v64`), e o nativo recusa a closure.

Reproduzir: `make study P=captures`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| 2 capturas, gcc | 2 | 2 | ok |
| 2 capturas, clang | 2 | 2 | ok |
| 2 capturas, elf | 2 | 2 | ok |
| 63 capturas, gcc | 63 | 63 | ok |
| 63 capturas, clang | 63 | 63 | ok |
| 63 capturas, elf | 63 | 63 | ok |
| 64 capturas, gcc | 64 | 64 | ok |
| 64 capturas, clang | 64 | 64 | ok |
| 64 capturas, elf | 64 | 64 | ok |
| 65 capturas, modal emite C | sim | sim | ok |
| 65 capturas, gcc | v_v64 | gcc: /tmp/modal-study-8d7f347n/captures65.c:97:2955: error: ‘v_v64’ undeclared (first use in this function); did you mean ‘v_v63’? | ok |
| 65 capturas, clang | v_v64 | clang: /tmp/modal-study-8d7f347n/captures65.c:97:2955: error: use of undeclared identifier 'v_v64' | ok |
| 65 capturas, elf | (a closure) is not supported yet | modal: backend native: a function literal that uses a local of the function around it (a closure) is not supported yet (in 'soma', which the program calls) | ok |
| 66 capturas, modal emite C | sim | sim | ok |
| 66 capturas, gcc | v_v64 | gcc: /tmp/modal-study-8d7f347n/captures66.c:97:2978: error: ‘v_v64’ undeclared (first use in this function); did you mean ‘v_v63’? | ok |
| 66 capturas, clang | v_v64 | clang: /tmp/modal-study-8d7f347n/captures66.c:97:2978: error: use of undeclared identifier 'v_v64' | ok |
| 66 capturas, elf | (a closure) is not supported yet | modal: backend native: a function literal that uses a local of the function around it (a closure) is not supported yet (in 'soma', which the program calls) | ok |

<a id="generic-arity"></a>

## `generic-arity` (§3.4): confirmada

Uma especialização guarda até 8 parâmetros (`SPEC_MAX_BOUND`): o nono tipo formal sai como `unknown type`, embora declarado.

Reproduzir: `make study P=generic-arity`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| 8 tipos formais, gcc | 1 | 1 | ok |
| 8 tipos formais, clang | 1 | 1 | ok |
| 8 tipos formais, elf | 1 | 1 | ok |
| 9 tipos formais: tipos desconhecidos | I | I | ok |
| 12 tipos formais: tipos desconhecidos | IJKL | IJKL | ok |

<a id="unit-ceiling"></a>

## `unit-ceiling` (§3.3): confirmada

O build carrega no máximo 1.024 arquivos: 1.023 imports mais a entrada passam, 1.024 saem com status 2.

Reproduzir: `make study P=unit-ceiling`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| 1023 imports: status | 0 | 0 | ok |
| 1023 imports: mensagem | 1024 files | ok: /tmp/modal-study-8d7f347n/imports1023/main.modal: 1024 files, 2047 declarations, 0 invocations and 0 names resolved  | ok |
| 1024 imports: status | 2 | 2 | ok |
| 1024 imports: mensagem | too many source files (limit is 1024) | fatal: too many source files (limit is 1024)  | ok |

<a id="vm-descriptors"></a>

## `vm-descriptors` (§4.2): confirmada

A VM de comptime guarda 256 descritores (`CT_DESCS`), um deles o de `u32`: 255 structs passam, a 256ª falha.

Reproduzir: `make study P=vm-descriptors`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| 255 structs, gcc | 0 0 | 0 0 | ok |
| 255 structs, clang | 0 0 | 0 0 | ok |
| 255 structs, elf | 0 0 | 0 0 | ok |
| 256 structs | 'o255' cannot be computed by the compiler: describes more types than the compiler keeps | 'o255' cannot be computed by the compiler: describes more types than the compiler keeps | ok |

<a id="vm-retry-output"></a>

## `vm-retry-output` (§4.2): confirmada

Quando a pilha da VM cresce, `evaluate_value` repete a avaliação e a saída da tentativa anterior já foi publicada: `evaluation` sai duas vezes a partir da profundidade 255.

Reproduzir: `make study P=vm-retry-output`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| profundidade 254: linhas `evaluation` no build | 1 | 1 | ok |
| profundidade 254: valor no programa | 254 | 254 | ok |
| profundidade 255: linhas `evaluation` no build | 2 | 2 | ok |
| profundidade 255: valor no programa | 255 | 255 | ok |
| profundidade 999: linhas `evaluation` no build | 2 | 2 | ok |
| profundidade 999: valor no programa | 999 | 999 | ok |

<a id="interner-lengths"></a>

## `interner-lengths` (Apêndice: trabalho superlinear): confirmada

`type_slot` não mistura `len` no hash: arrays do mesmo elemento com comprimentos distintos caem no mesmo bucket e a checagem cresce com N².

Reproduzir: `make study P=interner-lengths`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| fase check, mesmo comprimento, 4096 structs | — | 0.325 ms | info |
| fase check, mesmo comprimento, 4096/1024 | <= 8x | 4.6x | ok |
| fase check, comprimentos distintos, 4096 structs | — | 13.560 ms | info |
| fase check, comprimentos distintos, 4096/1024 | >= 8x | 14.3x | ok |

<a id="cache-kinds"></a>

## `cache-kinds` (§2.1): confirmada

O cache pula as fases que produzem os fatos de efeito: `--cache --sig` mostra `run time (prints, ...)` na execução fria e perde o motivo nas quentes.

Reproduzir: `make study P=cache-kinds`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| execução fria: motivo de main | run time  (prints, main.modal:2) | run time  (prints, main.modal:2) | ok |
| execução quente: motivo de main | — | — | ok |
| execução quente: motivo de main | — | — | ok |

<a id="cache-stale-comptime"></a>

## `cache-stale-comptime` (§2.1): confirmada

Mudar o corpo de uma dependência não invalida o cache: com o cache quente, uma divisão por zero em comptime passa a ser aceita.

Reproduzir: `make study P=cache-stale-comptime`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| antes da edição, cache frio: status | 0 | 0 | ok |
| depois da edição, cache quente: status | 0 | 0 | ok |
| depois da edição, sem cache: status | 1 | 1 | ok |
| depois da edição, sem cache: erro | 'k' divides by zero | 'v' cannot be computed by the compiler: 'k' divides by zero | ok |

<a id="par-serial"></a>

## `par-serial` (§1.6): confirmada

A referência serial da pipe paralela roda igual nos três caminhos; duas referências alcançam a mesma célula; `par` já é um nome válido de função.

Reproduzir: `make study P=par-serial`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| par16.modal, gcc | 3 9 11 3 | 3 9 11 3 | ok |
| par16.modal, clang | 3 9 11 3 | 3 9 11 3 | ok |
| par16.modal, elf | 3 9 11 3 | 3 9 11 3 | ok |

<a id="callback-producer"></a>

## `callback-producer` (§2.4): confirmada

Um produtor com callback que interrompe o percurso: imprime 4, 9 e a contagem 2.

Reproduzir: `make study P=callback-producer`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| visitar.modal, gcc | 4 9 2 | 4 9 2 | ok |
| visitar.modal, clang | 4 9 2 | 4 9 2 | ok |
| visitar.modal, elf | 4 9 2 | 4 9 2 | ok |

<a id="junction"></a>

## `junction` (§5.9): confirmada

A junção de `choose` dá `9 4` em todos os caminhos; o ELF tem 974 bytes com registradores e 1.270 com stencils; com um efeito por braço sai `9 1`, depois `4 11`.

Reproduzir: `make study P=junction`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| choose.modal, gcc | 9 4 | 9 4 | ok |
| choose.modal, clang | 9 4 | 9 4 | ok |
| choose.modal, elf | 9 4 | 9 4 | ok |
| choose.modal, elf stencils | 9 4 | 9 4 | ok |
| visits.modal, gcc | 9 1 4 11 | 9 1 4 11 | ok |
| visits.modal, clang | 9 1 4 11 | 9 1 4 11 | ok |
| visits.modal, elf | 9 1 4 11 | 9 1 4 11 | ok |
| visits.modal, elf stencils | 9 1 4 11 | 9 1 4 11 | ok |
| bytes do ELF, registradores | 974 | 974 | ok |
| bytes do ELF, stencils | 1270 | 1270 | ok |

<a id="reentry"></a>

## `reentry` (§5.10): confirmada

Reentrar no mesmo produtor preserva a captura de cada ativação: outer 97 → inner 105 → outer 98 → inner 105.

Reproduzir: `make study P=reentry`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| reentry.modal, gcc | outer 97 inner 105 outer 98 inner 105 | outer 97 inner 105 outer 98 inner 105 | ok |
| reentry.modal, clang | outer 97 inner 105 outer 98 inner 105 | outer 97 inner 105 outer 98 inner 105 | ok |
| reentry.modal, elf | outer 97 inner 105 outer 98 inner 105 | outer 97 inner 105 outer 98 inner 105 | ok |
| reentry.modal, elf stencils | outer 97 inner 105 outer 98 inner 105 | outer 97 inner 105 outer 98 inner 105 | ok |
| ELF arm64 é gerado | sim | sim | ok |

<a id="native-sizes"></a>

## `native-sizes` (§5.7): confirmada

Tamanho do ELF completo de quatro exemplos, com registradores e com stencils; os três executáveis concordam; só `loops` diverge da fixture.

Reproduzir: `make study P=native-sizes`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| generic_loop, bytes registradores | 826 | 826 | ok |
| generic_loop, bytes stencils | 962 | 962 | ok |
| generic_loop, bytes C (gcc -O2, depende da toolchain) | — | 16224 | info |
| generic_loop, executáveis concordam | sim | sim | ok |
| generic_loop, saída igual à fixture | sim | sim | ok |
| loops, bytes registradores | 1510 | 1510 | ok |
| loops, bytes stencils | 2110 | 2110 | ok |
| loops, bytes C (gcc -O2, depende da toolchain) | — | 16192 | info |
| loops, executáveis concordam | sim | sim | ok |
| loops, saída igual à fixture | não | não | ok |
| map_fold, bytes registradores | 3270 | 3270 | ok |
| map_fold, bytes stencils | 6070 | 6070 | ok |
| map_fold, bytes C (gcc -O2, depende da toolchain) | — | 16400 | info |
| map_fold, executáveis concordam | sim | sim | ok |
| map_fold, saída igual à fixture | sim | sim | ok |
| matching, bytes registradores | 5114 | 5114 | ok |
| matching, bytes stencils | 8202 | 8202 | ok |
| matching, bytes C (gcc -O2, depende da toolchain) | — | 20416 | info |
| matching, executáveis concordam | sim | sim | ok |
| matching, saída igual à fixture | sim | sim | ok |
