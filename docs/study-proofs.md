# Provas executáveis de docs/study.md

Gerado por `make study MD=docs/study-proofs.md`. Não edite à mão: rode de novo.

Execução: 712ec0a, Linux x86_64, backends: gcc, clang, elf.

Cada prova roda os programas descritos no estudo com o compilador desta árvore e compara o que o estudo registrou (*esperado*) com o que o compilador fez (*observado*). Tempos são checados só pela razão de crescimento quando a entrada quadruplica; contagens, saídas e tamanhos são checados exatamente. Os programas fixos estão em `src/v2/tests/study/`; as famílias geradas estão em `proofs.py`.

| Prova | Seção | Estado | Afirmação |
|---|---|---|---|
| [`stages`](#stages) | §1.1 | confirmada | Um estágio alimenta, sequencia ou continua um braço conforme a forma do que está nele. |
| [`arms`](#arms) | §1.2 | confirmada | Braços agrupados e encadeados, braço como instrução e como expressão, `x.(x + 2)` e `x.(-2)`: mesma saída em GCC, Clang e ELF. |
| [`proposals`](#proposals) | §1.2, §1.6 | confirmada | `.(+ 2)` e `else:` foram implementados. Um estágio que começa por operador binário sem forma prefixa recebe à esquerda o valor que chega, avaliado uma vez; `x.(-2)` continua −2. `else:` é o último braço, agrupado ou encadeado, em pipe ou em bloco de `if`, e um braço depois dele aponta a linha do `else:`. `.(par campo: f)` (§1.6) continua rejeitado. |
| [`eval-order`](#eval-order) | §1.3 | confirmada | Uma chamada avalia os argumentos da esquerda para a direita em todos os backends. Antes da correção, o C emitido deixava a ordem ao compilador C, e o GCC avaliava da direita para a esquerda. |
| [`arms-count`](#arms-count) | §1.4 | confirmada | Um estágio depois de um grupo de vários braços é recusado para qualquer número de braços. Antes da correção, a contagem ficava em 8 bits: com 256 braços o estágio consumia o match inteiro e com 257 continuava só o último, a cada 256. |
| [`arms-quadratic`](#arms-quadratic) | §1.4 | confirmada | Uma cadeia de N estágios de um braço custa o mesmo que uma lista de N braços: os braços de todos os estágios são juntados e dispostos uma vez. Antes da correção, cada estágio copiava a lista anterior e o parser crescia com N². |
| [`captures`](#captures) | §2.5 | confirmada | A assinatura, cada chamada e o lowering leem a mesma lista completa de capturas de um literal, em todos os backends. O nativo só recusa quando a chamada passaria mais de 256 valores, com um diagnóstico na chamada. Antes da correção, os consumidores copiavam no máximo 64: com 65, o C emitido não compilava (`v_v64`) e o nativo recusava a closure. |
| [`generic-arity`](#generic-arity) | §3.4 | confirmada | Uma especialização guarda até 8 parâmetros conhecidos em compilação (`SPEC_MAX_BOUND`). O nono é diagnosticado no próprio parâmetro, com o limite. Antes, o erro aparecia depois, como `unknown type 'I'` onde o tipo era usado, embora declarado. |
| [`unit-ceiling`](#unit-ceiling) | §3.3 | confirmada | O build carrega até 16.384 arquivos, e uma pasta por arquivo (um domínio cada). Arquivos, inodes, domínios e manifestos são achados por índice, e a fase `link` cresce linearmente. Antes, o teto era 1.024 arquivos e 256 pastas, e cada busca percorria todas as unidades: 4× mais arquivos custavam 11× em `link`. |
| [`vm-descriptors`](#vm-descriptors) | §4.2 | confirmada | A tabela de descritores da VM de comptime cresce, com índice hash por tipo: 256 e 3.000 structs consultadas em comptime passam. Antes da correção, ela guardava 256 descritores (`CT_DESCS`), um deles o de `u32`, e a 256ª struct falhava. |
| [`vm-retry-output`](#vm-retry-output) | §4.2 | confirmada | Quando a pilha da VM cresce, `evaluate_value` repete a avaliação, e a saída da tentativa abandonada é descartada: `evaluation` sai uma vez em qualquer profundidade, inclusive quando a tentativa final termina em erro. Antes da correção, a saída da tentativa anterior já tinha sido publicada, e a linha saía duas vezes a partir da profundidade 255. |
| [`interner-lengths`](#interner-lengths) | Apêndice: trabalho superlinear | confirmada | O hash do interner mistura `(kind, ref, len)`, os mesmos campos que a igualdade compara: arrays do mesmo elemento com comprimentos distintos se espalham pela tabela, e a checagem cresce com N. Antes da correção, `type_slot` ignorava `len`, todos caíam no mesmo bucket e a checagem crescia com N². |
| [`cache-kinds`](#cache-kinds) | §2.1 | confirmada | `--cache --sig` mostra o motivo `run time (prints, ...)` também nas execuções quentes: enquanto os fatos de efeito não são guardados no cache, `--sig` e `--audit` checam todos os corpos. Antes da correção, o acerto pulava os corpos e o motivo sumia. |
| [`cache-stale-comptime`](#cache-stale-comptime) | §2.1 | confirmada | A chave de cache de um arquivo inclui o fonte inteiro dos outros: editar só o corpo de uma dependência faz o build quente checar de novo e encontrar a divisão por zero em comptime. Sem edição, o cache ainda acerta. Antes da correção, a chave via só as declarações dos outros, e o build quente aceitava o erro. |
| [`cache-warm-linear`](#cache-warm-linear) | §2.1, §6 (etapa B) | confirmada | No build quente, a fase `check` cresce linearmente com o número de arquivos: a chave de cada arquivo tira o próprio termo de um XOR de todos, mantido enquanto os arquivos carregam, e a entrada do cache é achada por índice. Antes, cada chave percorria todos os outros arquivos e cada busca, todas as entradas (no máximo 4.096): 1.023 imports gastavam ~25 ms de `check` com tudo em cache. |
| [`par-serial`](#par-serial) | §1.6 | confirmada | A referência serial da pipe paralela roda igual nos três caminhos; duas referências alcançam a mesma célula; `par` já é um nome válido de função. |
| [`callback-producer`](#callback-producer) | §2.4 | confirmada | Um produtor com callback que interrompe o percurso: imprime 4, 9 e a contagem 2. |
| [`junction`](#junction) | §5.9 | confirmada | A junção de `choose` dá `9 4` em todos os caminhos; o ELF tem 974 bytes com registradores e 1.270 com stencils; com um efeito por braço sai `9 1`, depois `4 11`. |
| [`reentry`](#reentry) | §5.10 | confirmada | Reentrar no mesmo produtor preserva a captura de cada ativação: outer 97 → inner 105 → outer 98 → inner 105. |
| [`method-receiver`](#method-receiver) | §5.11 (consolidação) | confirmada | Um método altera a struct que o chama mesmo quando ela é global ou campo de uma struct local, inlinado ou não, e um argumento que altera a global antes da chamada é visto pelo método. No nativo o método recebe uma cópia da global, guardada de volta depois. Um método que também usa a global pelo nome, mesmo por uma função auxiliar, perderia uma escrita, e o nativo recusa esse programa. O C passa um ponteiro real e dá 111. Antes da correção, as escritas se perdiam; um método grande demais para inline terminava em segfault. |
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

<a id="proposals"></a>

## `proposals` (§1.2, §1.6): confirmada

`.(+ 2)` e `else:` foram implementados. Um estágio que começa por operador binário sem forma prefixa recebe à esquerda o valor que chega, avaliado uma vez; `x.(-2)` continua −2. `else:` é o último braço, agrupado ou encadeado, em pipe ou em bloco de `if`, e um braço depois dele aponta a linha do `else:`. `.(par campo: f)` (§1.6) continua rejeitado.

Reproduzir: `make study P=proposals`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| f(1), g(3), h() (ler roda uma vez), 1+2*3, 3+1>4, 4+1>4, arm(2), arm(3), -2, gcc | 3 8 ler 10 7 false true 8 3 -2 | 3 8 ler 10 7 false true 8 3 -2 | ok |
| f(1), g(3), h() (ler roda uma vez), 1+2*3, 3+1>4, 4+1>4, arm(2), arm(3), -2, clang | 3 8 ler 10 7 false true 8 3 -2 | 3 8 ler 10 7 false true 8 3 -2 | ok |
| f(1), g(3), h() (ler roda uma vez), 1+2*3, 3+1>4, 4+1>4, arm(2), arm(3), -2, elf | 3 8 ler 10 7 false true 8 3 -2 | 3 8 ler 10 7 false true 8 3 -2 | ok |
| grupo, cadeia, valor, bloco if, if dentro de braço, gcc | a b c d 7 9 um outro e f | a b c d 7 9 um outro e f | ok |
| grupo, cadeia, valor, bloco if, if dentro de braço, clang | a b c d 7 9 um outro e f | a b c d 7 9 um outro e f | ok |
| grupo, cadeia, valor, bloco if, if dentro de braço, elf | a b c d 7 9 um outro e f | a b c d 7 9 um outro e f | ok |
| braço depois de else: | this arm never runs: the arm at line 5 (`else:`) takes every value | this arm never runs: the arm at line 5 (`else:`) takes every value. Move it above that arm, or remove it | ok |
| rejected/par.modal | expected ')' after the stage | expected ')' after the stage | ok |

<a id="eval-order"></a>

## `eval-order` (§1.3): confirmada

Uma chamada avalia os argumentos da esquerda para a direita em todos os backends. Antes da correção, o C emitido deixava a ordem ao compilador C, e o GCC avaliava da direita para a esquerda.

Reproduzir: `make study P=eval-order`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| pair(left(), right()) e pair(pair(left(), right()), right()), gcc | left right 5 left right right 8 | left right 5 left right right 8 | ok |
| pair(left(), right()) e pair(pair(left(), right()), right()), clang | left right 5 left right right 8 | left right 5 left right right 8 | ok |
| pair(left(), right()) e pair(pair(left(), right()), right()), elf | left right 5 left right right 8 | left right 5 left right right 8 | ok |
| pair(p.v, change(&p)), gcc | 12 | 12 | ok |
| pair(p.v, change(&p)), clang | 12 | 12 | ok |
| pair(p.v, change(&p)), elf | 12 | 12 | ok |

<a id="arms-count"></a>

## `arms-count` (§1.4): confirmada

Um estágio depois de um grupo de vários braços é recusado para qualquer número de braços. Antes da correção, a contagem ficava em 8 bits: com 256 braços o estágio consumia o match inteiro e com 257 continuava só o último, a cada 256.

Reproduzir: `make study P=arms-count`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| 2 braços | this stage would continue several arms | this stage would continue several arms: put it inside the arm it is for | ok |
| 255 braços | this stage would continue several arms | this stage would continue several arms: put it inside the arm it is for | ok |
| 256 braços | this stage would continue several arms | this stage would continue several arms: put it inside the arm it is for | ok |
| 257 braços | this stage would continue several arms | this stage would continue several arms: put it inside the arm it is for | ok |
| 258 braços | this stage would continue several arms | this stage would continue several arms: put it inside the arm it is for | ok |
| 512 braços | this stage would continue several arms | this stage would continue several arms: put it inside the arm it is for | ok |
| 513 braços | this stage would continue several arms | this stage would continue several arms: put it inside the arm it is for | ok |
| 299 braços e depois `_` sozinho, gcc | 10 57 | 10 57 | ok |
| 299 braços e depois `_` sozinho, clang | 10 57 | 10 57 | ok |
| 299 braços e depois `_` sozinho, elf | 10 57 | 10 57 | ok |

<a id="arms-quadratic"></a>

## `arms-quadratic` (§1.4): confirmada

Uma cadeia de N estágios de um braço custa o mesmo que uma lista de N braços: os braços de todos os estágios são juntados e dispostos uma vez. Antes da correção, cada estágio copiava a lista anterior e o parser crescia com N².

Reproduzir: `make study P=arms-quadratic`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| pico de nós, lista, 4096 braços | — | 1054 KB | info |
| pico de nós, lista, 4096/1024 | <= 5x | 4.4x | ok |
| fase parse, lista, 4096/1024 | <= 8x | 3.6x | ok |
| pico de nós, cadeia, 4096 braços | — | 1118 KB | info |
| pico de nós, cadeia, 4096/1024 | <= 5x | 4.4x | ok |
| fase parse, cadeia, 4096/1024 | <= 8x | 3.8x | ok |
| 300 braços, lista, gcc | 3 | 3 | ok |
| 300 braços, lista, clang | 3 | 3 | ok |
| 300 braços, lista, elf | 3 | 3 | ok |
| 300 braços, cadeia, gcc | 3 | 3 | ok |
| 300 braços, cadeia, clang | 3 | 3 | ok |
| 300 braços, cadeia, elf | 3 | 3 | ok |

<a id="captures"></a>

## `captures` (§2.5): confirmada

A assinatura, cada chamada e o lowering leem a mesma lista completa de capturas de um literal, em todos os backends. O nativo só recusa quando a chamada passaria mais de 256 valores, com um diagnóstico na chamada. Antes da correção, os consumidores copiavam no máximo 64: com 65, o C emitido não compilava (`v_v64`) e o nativo recusava a closure.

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
| 65 capturas, gcc | 65 | 65 | ok |
| 65 capturas, clang | 65 | 65 | ok |
| 65 capturas, elf | 65 | 65 | ok |
| 66 capturas, gcc | 66 | 66 | ok |
| 66 capturas, clang | 66 | 66 | ok |
| 66 capturas, elf | 66 | 66 | ok |
| 200 capturas, gcc | 200 | 200 | ok |
| 200 capturas, clang | 200 | 200 | ok |
| 200 capturas, elf | 200 | 200 | ok |
| callback especializado com 70 capturas, gcc | 150 | 150 | ok |
| callback especializado com 70 capturas, clang | 150 | 150 | ok |
| callback especializado com 70 capturas, elf | 150 | 150 | ok |
| callback especializado com 70 capturas, elf stencils | 150 | 150 | ok |
| 300 capturas, gcc | 300 | 300 | ok |
| 300 capturas, elf | a call that passes more than 256 values | modal: backend native: a call that passes more than 256 values (its arguments and the locals its function literal reads) is not supported yet (in 'main') | ok |

<a id="generic-arity"></a>

## `generic-arity` (§3.4): confirmada

Uma especialização guarda até 8 parâmetros conhecidos em compilação (`SPEC_MAX_BOUND`). O nono é diagnosticado no próprio parâmetro, com o limite. Antes, o erro aparecia depois, como `unknown type 'I'` onde o tipo era usado, embora declarado.

Reproduzir: `make study P=generic-arity`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| 8 tipos formais, gcc | 1 | 1 | ok |
| 8 tipos formais, clang | 1 | 1 | ok |
| 8 tipos formais, elf | 1 | 1 | ok |
| 9 tipos formais: primeiro erro | 'I' is one type parameter too many: a function takes at most 8 | 'I' is one type parameter too many: a function takes at most 8 parameters known while compiling | ok |
| 12 tipos formais: primeiro erro | 'I' is one type parameter too many: a function takes at most 8 | 'I' is one type parameter too many: a function takes at most 8 parameters known while compiling | ok |

<a id="unit-ceiling"></a>

## `unit-ceiling` (§3.3): confirmada

O build carrega até 16.384 arquivos, e uma pasta por arquivo (um domínio cada). Arquivos, inodes, domínios e manifestos são achados por índice, e a fase `link` cresce linearmente. Antes, o teto era 1.024 arquivos e 256 pastas, e cada busca percorria todas as unidades: 4× mais arquivos custavam 11× em `link`.

Reproduzir: `make study P=unit-ceiling`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| 2.000 pastas (um domínio cada), C | 2000 3 | 2000 3 | ok |
| 2.000 pastas, elf | 2000 3 | 2000 3 | ok |
| 16383 imports: status | 0 | 0 | ok |
| 16383 imports: mensagem | 16384 files | ok: /tmp/modal-study-0z3no03z/imports16383/main.modal: 16384 files, 32768 declarations, 3 invocations and 16385 names resolved  | ok |
| 16384 imports: status | 2 | 2 | ok |
| 16384 imports: mensagem | too many source files (limit is 16384) | fatal: too many source files (limit is 16384)  | ok |
| fase link, 4.081 arquivos | — | 9.839 ms | info |
| fase link, 4.080/1.020 imports | <= 6x | 4.7x | ok |

<a id="vm-descriptors"></a>

## `vm-descriptors` (§4.2): confirmada

A tabela de descritores da VM de comptime cresce, com índice hash por tipo: 256 e 3.000 structs consultadas em comptime passam. Antes da correção, ela guardava 256 descritores (`CT_DESCS`), um deles o de `u32`, e a 256ª struct falhava.

Reproduzir: `make study P=vm-descriptors`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| 255 structs, gcc | 4 4 | 4 4 | ok |
| 255 structs, clang | 4 4 | 4 4 | ok |
| 255 structs, elf | 4 4 | 4 4 | ok |
| 256 structs, gcc | 4 4 | 4 4 | ok |
| 256 structs, clang | 4 4 | 4 4 | ok |
| 256 structs, elf | 4 4 | 4 4 | ok |
| 3000 structs, gcc | 4 4 | 4 4 | ok |
| 3000 structs, clang | 4 4 | 4 4 | ok |
| 3000 structs, elf | 4 4 | 4 4 | ok |
| 3.000 structs com --repeat 3 (tabela refeita a cada compilação): status | 0 | 0 | ok |

<a id="vm-retry-output"></a>

## `vm-retry-output` (§4.2): confirmada

Quando a pilha da VM cresce, `evaluate_value` repete a avaliação, e a saída da tentativa abandonada é descartada: `evaluation` sai uma vez em qualquer profundidade, inclusive quando a tentativa final termina em erro. Antes da correção, a saída da tentativa anterior já tinha sido publicada, e a linha saía duas vezes a partir da profundidade 255.

Reproduzir: `make study P=vm-retry-output`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| profundidade 254: linhas `evaluation` no build | 1 | 1 | ok |
| profundidade 254: valor no programa | 254 | 254 | ok |
| profundidade 255: linhas `evaluation` no build | 1 | 1 | ok |
| profundidade 255: valor no programa | 255 | 255 | ok |
| profundidade 999: linhas `evaluation` no build | 1 | 1 | ok |
| profundidade 999: valor no programa | 999 | 999 | ok |
| profundidade 1000 (acima de comptime_depth): linhas `evaluation` | 1 | 1 | ok |
| profundidade 1000: erro | calls nest deeper than comptime_depth | 'value' cannot be computed by the compiler: calls nest deeper than comptime_depth = 1000 (mod.modal) allows | ok |

<a id="interner-lengths"></a>

## `interner-lengths` (Apêndice: trabalho superlinear): confirmada

O hash do interner mistura `(kind, ref, len)`, os mesmos campos que a igualdade compara: arrays do mesmo elemento com comprimentos distintos se espalham pela tabela, e a checagem cresce com N. Antes da correção, `type_slot` ignorava `len`, todos caíam no mesmo bucket e a checagem crescia com N².

Reproduzir: `make study P=interner-lengths`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| fase check, mesmo comprimento, 4096 structs | — | 0.356 ms | info |
| fase check, mesmo comprimento, 4096/1024 | <= 8x | 4.6x | ok |
| fase check, comprimentos distintos, 4096 structs | — | 0.486 ms | info |
| fase check, comprimentos distintos, 4096/1024 | <= 8x | 4.5x | ok |
| fase check com 4096 structs, distintos/mesmo comprimento | <= 3x | 1.4x | ok |

<a id="cache-kinds"></a>

## `cache-kinds` (§2.1): confirmada

`--cache --sig` mostra o motivo `run time (prints, ...)` também nas execuções quentes: enquanto os fatos de efeito não são guardados no cache, `--sig` e `--audit` checam todos os corpos. Antes da correção, o acerto pulava os corpos e o motivo sumia.

Reproduzir: `make study P=cache-kinds`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| execução fria: motivo de main | run time  (prints, main.modal:2) | run time  (prints, main.modal:2) | ok |
| execução quente: motivo de main | run time  (prints, main.modal:2) | run time  (prints, main.modal:2) | ok |
| execução quente: motivo de main | run time  (prints, main.modal:2) | run time  (prints, main.modal:2) | ok |

<a id="cache-stale-comptime"></a>

## `cache-stale-comptime` (§2.1): confirmada

A chave de cache de um arquivo inclui o fonte inteiro dos outros: editar só o corpo de uma dependência faz o build quente checar de novo e encontrar a divisão por zero em comptime. Sem edição, o cache ainda acerta. Antes da correção, a chave via só as declarações dos outros, e o build quente aceitava o erro.

Reproduzir: `make study P=cache-stale-comptime`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| antes da edição, cache frio: status | 0 | 0 | ok |
| sem edição, cache quente: status | 0 | 0 | ok |
| sem edição, cache quente: fase check frio/quente | >= 10x | 919.5x | ok |
| depois da edição, cache quente: status | 1 | 1 | ok |
| depois da edição, cache quente: erro | 'k' divides by zero | 'v' cannot be computed by the compiler: 'k' divides by zero | ok |
| depois da edição, sem cache: status | 1 | 1 | ok |

<a id="cache-warm-linear"></a>

## `cache-warm-linear` (§2.1, §6 (etapa B)): confirmada

No build quente, a fase `check` cresce linearmente com o número de arquivos: a chave de cada arquivo tira o próprio termo de um XOR de todos, mantido enquanto os arquivos carregam, e a entrada do cache é achada por índice. Antes, cada chave percorria todos os outros arquivos e cada busca, todas as entradas (no máximo 4.096): 1.023 imports gastavam ~25 ms de `check` com tudo em cache.

Reproduzir: `make study P=cache-warm-linear`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| check quente, 1101 arquivos | — | 0.126 ms | info |
| check quente, 4401 arquivos | — | 0.518 ms | info |
| check quente, 4400/1100 arquivos | <= 6x | 4.1x | ok |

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

<a id="method-receiver"></a>

## `method-receiver` (§5.11 (consolidação)): confirmada

Um método altera a struct que o chama mesmo quando ela é global ou campo de uma struct local, inlinado ou não, e um argumento que altera a global antes da chamada é visto pelo método. No nativo o método recebe uma cópia da global, guardada de volta depois. Um método que também usa a global pelo nome, mesmo por uma função auxiliar, perderia uma escrita, e o nativo recusa esse programa. O C passa um ponteiro real e dá 111. Antes da correção, as escritas se perdiam; um método grande demais para inline terminava em segfault.

Reproduzir: `make study P=method-receiver`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| receiver.modal, gcc | 17 17 7 1 7 237 | 17 17 7 1 7 237 | ok |
| receiver.modal, clang | 17 17 7 1 7 237 | 17 17 7 1 7 237 | ok |
| receiver.modal, elf | 17 17 7 1 7 237 | 17 17 7 1 7 237 | ok |
| receiver.modal, elf stencils | 17 17 7 1 7 237 | 17 17 7 1 7 237 | ok |
| método sem inline (80 instruções), gcc | 17 17 | 17 17 | ok |
| método sem inline (80 instruções), clang | 17 17 | 17 17 | ok |
| método sem inline (80 instruções), elf | 17 17 | 17 17 | ok |
| método sem inline (80 instruções), elf stencils | 17 17 | 17 17 | ok |
| método que usa a global pelo nome, gcc | 111 | 111 | ok |
| método que usa a global pelo nome, clang | 111 | 111 | ok |
| método que usa a global pelo nome, elf | native code calls 'bump' on a copy of the module-level 'g', and 'poke' uses 'g' | native code calls 'bump' on a copy of the module-level 'g', and 'poke' uses 'g' by name during the call: one of the two writes would be lost. Keep 'g' out of the method, or call it on a local and assign the local back | ok |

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
