# Fusão de funções no código real do Modal

Pesquisa de 15/12/2026 · Partida e reúso · passo 1 do "Próximo experimento com o mesmo fonte" de
"Compilar uma família de funções uma vez"

A pergunta decisiva daquele estudo era quanto código real do Modal admite um corpo nativo
compartilhado para funções que só diferem em dados. Este passo responde em modo de observação:
o compilador conta as funções fundíveis sobre a MIR que o backend recebe e não muda nada do que gera.

Resposta curta. Fora do programa sintético, quase nada. Nos exemplos, na std e nos testes de
estudo, a regra estrita do passo 2 encontra 3 grupos fundíveis e 3 corpos evitáveis em 963 funções, e o
backend gastou 0,004 ms nesses corpos, de 7,288 ms. Nos programas gerados do `bench.sh`, 42 corpos
em 54.001. As duplicatas exatas pesam bem mais que os grupos fundíveis, e a maior parte delas é de corpos
que o `shake` descarta depois de gerar. A recomendação é não implementar a fusão com
parâmetros agora e medir primeiro o trabalho gasto em corpos que não chegam ao executável.

## O contador

`MODAL_MERGE=1` liga [merge.c](../src/v2/compiler/mir/merge.c). O [registry](../src/v2/compiler/backend/registry.c)
entrega a ele cada função logo antes de `function_mir`, inclusive as rotinas de saída que o
compilador cria, e mede quanto o backend levou para gerá-la. No fim da geração, o relatório vai
para a saída de erro. `MODAL_MERGE=2` acrescenta os maiores grupos fundíveis pelo nome. Sem a variável,
o custo é um `getenv`.

Cada função ganha três hashes, numa única passada pelas instruções, e o agrupamento sempre termina
com comparação integral das instruções e do cabeçalho (frame, parâmetros, retorno e bytes das
strings). Uma colisão de hash só inicia a comparação.

| Agrupamento | O que pode diferir | Uso |
|---|---|---|
| exato | nada | o que `fold_identical` poderia fundir, mas antes da emissão |
| estrito | só constantes de dados | a regra do passo 2 |
| solto | qualquer imediato de `MIR_CONST` ou `MIR_BINI` | limite superior, sem proposta |

Constante de dados, no agrupamento estrito, é o imediato de um `MIR_BINI` de soma ou subtração, ou
de um `MIR_CONST` cujo slot só é lido como valor: operando de soma ou subtração, cópia, valor
gravado ou escrito, argumento na janela de chamada ou resultado. Multiplicador, divisor, operando
de comparação, condição de desvio, endereço, deslocamento, contagem e tamanho são estrutura, como o
passo 2 pede ("recusar constantes que provam limites, definem tamanho, alteram divisão, selecionam
instrução ou eliminam ramos"). Largura, sinal, layout, fluxo e operações precisam ser iguais.

Um grupo fundível é um conjunto de funções com a mesma forma e dois ou mais vetores de constantes distintos. Os vetores além do
primeiro são os corpos que uma implementação compartilhada deixaria de gerar, e as posições cujo
valor varia são os parâmetros que ela exigiria. O relatório separa especializações genéricas
(`sema_spec_generic`), funções escritas à mão e rotinas do compilador, e marca as folhas: corpos
sem chamadas, saída, traps, memória, globais ou endereços. Visibilidade e endereço observável não
são verificados aqui.

## Correção

O contador não altera o que é gerado. Em 119 programas de `examples/run` e `src/v2/tests/study`, o
ELF com `MODAL_MERGE=1` é idêntico byte a byte ao ELF sem a variável. `sh src/v2/tests/run.sh`
dá o mesmo conjunto de falhas antes e depois da mudança (708 ok, 41 falhas que a árvore de
f84b22c já tinha neste ambiente). Uma build com AddressSanitizer e UBSan rodou o contador nos
mesmos programas e nos gerados sem erro em `merge.c`. O UBSan acusou um ponteiro nulo passado a
`fwrite` em [comptime.c](../src/v2/compiler/sema/comptime.c) linha 1101, que já existia.

Duas otimizações do contador não mudaram nenhuma contagem: a análise de uso dos slots passou de
quadrática a linear, e os três hashes passaram a sair de uma passada só.

## Medição

[Script reproduzível](../src/v2/tools/experiments/merge_count.py). Executar na raiz após `make`.

```
python3 -I src/v2/tools/experiments/merge_count.py
taskset -c 2 python3 -I src/v2/tools/experiments/merge_count.py --cost -n 31
```

Ambiente: VM de nuvem, Intel Xeon a 2,3 GHz, 4 vCPUs, Linux x86-64, árvore de f84b22c com esta
mudança. Não é o Ryzen 3 3200G dos estudos anteriores: não comparar tempos absolutos entre as
duas máquinas.

Corpora:

- exemplos: `examples/*.modal`, `examples/run/*.modal`, `src/v2/tests/study/*.modal` e os
  `mod.modal` das pastas de exemplos, cada programa compilado inteiro com `-b native -o`,
  incluindo a std que importa. Uma função da std conta uma vez por programa que a usa. 122 de 134
  compilam; os outros são exemplos de erro.
- `big`, `reached` e `specs`: os programas que o `bench.sh` gera, escritos da mesma forma.
- `consts32`, `consts512` e `leaves512`: a forma sintética do estudo. Cada função soma uma
  constante própria e aplica oito vezes `(3x + 7) / 2`. As duas primeiras também somam a uma
  global mutável, como no estudo; `leaves512` só calcula. É um gerador novo, escrito a partir da
  descrição do estudo, porque o `families.py` original não está no GitHub.

Não há uma aplicação real do Modal no repositório. O maior fonte tem 190 linhas. Essa parte do
passo 1 fica para quando existir uma.

### Contagens

As contagens são determinísticas e saíram iguais nas duas execuções.

| Corpus | Funções | Espec. | Folhas | Exato: corpos além do primeiro | Estrito: grupos / funções / corpos / instruções evitáveis | Solto: grupos / corpos / instruções |
|---|---|---|---|---|---|---|
| exemplos, estudo, std | 963 | 200 | 174 | 23 | 3 / 6 / 3 / 29 | 15 / 30 / 413 |
| big | 54.001 | 0 | 4.320 | 4.270 | 7 / 3.780 / 42 / 504 | 7 / 42 / 504 |
| reached | 54.001 | 0 | 4.320 | 4.270 | 7 / 3.780 / 42 / 504 | 7 / 42 / 504 |
| specs | 24.005 | 4.000 | 0 | 19.999 | 0 | 0 |
| consts32 | 33 | 0 | 0 | 0 | 1 / 32 / 31 / 930 | 1 / 31 / 930 |
| consts512 | 513 | 0 | 0 | 0 | 1 / 512 / 511 / 15.330 | 1 / 511 / 15.330 |
| leaves512 | 513 | 0 | 512 | 0 | 1 / 512 / 511 / 13.797 | 1 / 511 / 13.797 |

Nos exemplos, as 23.029 instruções geradas incluem 29 evitáveis pela regra estrita, 0,13%. Os três
grupos fundíveis estritos são `twice` em `lengths.modal` e `f` em `plus.modal`, ambos com 2 instruções, e
`nest` em `deep_tail.modal`, com 25. Num corpo de 2 instruções, o parâmetro extra custa mais do que
o corpo poupado. Dos três, um vem de especialização genérica e dois foram escritos à mão.

O agrupamento solto acha 15 grupos fundíveis e mostra o que a regra estrita recusa:

- `d0` em `quotients.modal`: 13 funções que dividem por constantes diferentes. O divisor é
  estrutura, porque decide a sequência de instruções e o trap.
- `grow_to` e `free` de `std/vec.modal`, especializados para tipos de tamanhos diferentes: o
  tamanho do elemento é multiplicador e define tamanho.

Nos programas gerados, os 7 grupos fundíveis estritos vêm do inlining. O otimizador incorpora em `f(100k+j)`
os elos `f(100k+1)` a `f(100k+j-1)` de cada cadeia, e `f(100k+j)` vira uma folha que só difere nas
constantes `i % 7` entre cadeias. Por isso são 540 funções em 7 variantes cada, com até 7
parâmetros.

Em `specs`, as 4.000 especializações de `first<g>` para 100 structs de layout igual são duplicatas
exatas, não grupos fundíveis: o tipo muda e a MIR não.

### Tempo do backend nos corpos evitáveis

O contador soma o tempo de `function_mir` por função. É um limite superior do que não gerar um
corpo pouparia, porque não cobra a chamada que o substitui nem o reconhecimento. Execução única
em cada programa.

| Programa | Compilação total (`--time`) | Backend, todas as funções | Corpos exatos além do primeiro | Variantes estritas além da primeira |
|---|---|---|---|---|
| exemplos (soma de 119) | n/m | 7,288 ms | 0,028 ms | 0,004 ms |
| specs | 151 ms | 27,968 ms | 22,656 ms | 0 |
| big | 206 ms | 47,229 ms | 7,121 ms | 0,076 ms |
| consts512 | 7,9 ms | 2,083 ms | 0 | 1,875 ms |

O tempo de lowering e otimização não entra: a fase `emit` de `specs` leva 78,6 ms e o backend,
28 ms. Reconhecer o grupo fundível na MIR não poupa o lowering.

As duplicatas exatas quase não chegam a `fold_identical`. Com `--stats`, `reached` funde 533
funções e `specs` funde 0, contra 4.270 e 19.999 duplicatas exatas na MIR. O `shake` roda antes de
`fold_identical` e descarta o que a entrada não alcança: em `specs`, `main` chama só `g0` e
`g19999`, e o código final tem 16 KB. Em `reached`, os elos já incorporados pelo inlining deixam de
ser chamados. Ou seja, boa parte do backend de `specs` e `big` vai para corpos que não chegam ao
executável, sejam duplicados ou não. Isso não foi medido função a função aqui.

Uma constante que não cabe em 16 bits muda a forma. `x * 5 + 300` gera um `MIR_BINI` e
`x * 5 + 700000` gera um `MIR_CONST` seguido de `MIR_BIN`. As duas funções ficam fora do mesmo
grupo fundível, em qualquer agrupamento. Um reconhecedor de produção teria que normalizar essa escolha do
lowering.

### Custo de observar

Dois lotes, 31 amostras por modo em cada lote, uma rodada descartada por modo, ordem
pseudoaleatória, processo novo a cada amostra, `taskset -c 2`, sem cache de produtos. Cada processo
compila com `-o` e grava o ELF, sem executá-lo. CPU e pico de RSS vêm de `os.wait4`. Duas execuções
completas do script deram valores próximos; a tabela mostra a segunda.

| Programa | `MODAL_MERGE` | Tempo p50 / p95 ms, lotes 1 e 2 | CPU p50 ms, lotes 1 e 2 | Pico RSS p50 KiB |
|---|---|---|---|---|
| output.modal | ausente | 1,651 / 1,774 · 1,648 / 1,792 | 1,253 · 1,217 | 33.572 |
| output.modal | 1 | 1,671 / 2,078 · 1,706 / 1,940 | 1,284 · 1,257 | 33.572 |
| reached | ausente | 196,353 / 210,919 · 195,900 / 211,978 | 194,048 · 193,649 | 44.664 |
| reached | 1 | 219,070 / 234,118 · 218,113 / 230,324 | 217,895 · 215,221 | 59.384 |
| specs | ausente | 140,425 / 152,978 · 139,747 / 145,288 | 139,120 · 138,284 | 33.572 |
| specs | 1 | 158,309 / 171,675 · 153,782 / 158,522 | 156,750 · 152,947 | 33.572 |
| consts512 | ausente | 8,227 / 8,646 · 8,232 / 9,179 | 7,776 · 7,752 | 33.572 |
| consts512 | 1 | 8,770 / 9,575 · 8,798 / 10,470 | 8,347 · 8,229 | 33.572 |

Observar custa de 10% a 13% do tempo mediano em `reached` e `specs` e cerca de 7% em
`consts512`. Em `output.modal`, a diferença fica perto do ruído. Em `reached`, o pico de RSS
sobe 14,4 MiB. `specs`, que não tem nenhum grupo fundível estrito, paga o custo inteiro: é o custo de
reconhecer quando nada é encontrado. O próprio relatório atribui 10,5 ms de observação e 6,8 ms de
agrupamento a `reached`, e 6,9 ms e 5,1 ms a `specs`. O resto da diferença vem da cópia de cada
função, que a comparação integral exige: 13 MB em `reached`.

Esse custo é do modo de observação, não de um reconhecedor de produção. O de produção guardaria
só um representante por forma e compararia durante o lowering. Mesmo assim, esses números servem
de régua: o reconhecimento precisa custar bem menos que os 0,004 ms que os grupos fundíveis poupariam nos
exemplos, e isso não é plausível com um hash por função.

## Decisão experimental

Não implementar agora a fusão parametrizada (passos 2 a 5). Ela só compensa no programa
sintético, que foi construído para isso. No código existente, a regra estrita deixa 0,13% das
instruções e 0,05% do tempo do backend, e dois dos três grupos fundíveis têm corpos de 2 instruções. O que
o agrupamento solto acharia a mais são divisores e tamanhos de elemento, justamente o que o passo 2
manda recusar.

Manter o contador, desligado por padrão, para repetir a contagem quando houver uma aplicação real
ou mais código genérico na std.

O passo seguinte, gerar só o que a entrada alcança depois da otimização, está em
[study-reach.md](study-reach.md).

Próximo passo sugerido, ainda dentro do fluxo de referência (emissão rápida e especialização
incremental via F2): medir quanto do tempo de `function_mir` vai para corpos que o `shake` descarta,
por inalcançáveis ou por já terem sido incorporados pelo inlining. Em `specs` e `big`, a geração
inteira das funções custa 28 ms e 47 ms, e o código que sobra tem 16 KB e 3 MB. Se a maior parte for
descarte, emitir sob demanda a partir de `main`, ou decidir o inlining antes de emitir os elos
incorporados, poupa mais que qualquer fusão parametrizada. Isso precisa de medição função a função
antes de qualquer mudança.

## O que não foi verificado

- Tempos no Ryzen 3 3200G. Esta máquina é uma VM de nuvem, sem isolamento de núcleo garantido.
- arm64. O contador é independente de arquitetura, mas só rodou com o alvo x86-64.
- O trabalho local que não está no GitHub: o modo `MODAL_REGS=leaf` (EXP-05), `families.py`,
  `emission.py`, `leaf.py` e as revisões dos três documentos de 15/12/2026. Esta mudança parte de
  f84b22c e não toca `emit.c`.
- Uma aplicação real do Modal, que o repositório não tem.
- Tempo até a primeira saída e o caminho `--run` em memória. As medições usam `-o`.
- Interação com o cache F2 (`--cache`). Uma função que o cache repõe não passa pelo contador, então
  as contagens valem para builds sem cache.
