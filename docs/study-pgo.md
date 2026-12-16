# Perfil próprio: o programa mede a si mesmo e a próxima compilação usa a medida

Pesquisa de 15/12/2026 · Fluxo de referência · PGO próprio (laço "Optional Profiling → Persistent
Profile → Native Optimizer" do diagrama)

O passo anterior ([study-order.md](study-order.md)) ordena as funções alcançadas pelo grafo de
chamadas com contagens estimadas do código. Este passo fecha o laço do perfil: um build
instrumentado conta, enquanto o programa roda, quantas vezes cada função entra e quantas voltas os
seus laços dão; o programa grava as contagens ao sair; a compilação seguinte lê o arquivo e usa as
contagens medidas no lugar das estimativas. Tudo dentro do compilador, sobre a MIR que ele já
guarda, sem LLVM, sem ferramenta externa e sem runtime residente.

Resposta curta. Quando a função quente depende dos dados (todas as chamadas estão na mesma
profundidade de laço, e só a execução mostra quais rodam), a estimativa não vê a diferença e o
perfil vê: no programa `data`, a execução cai de cerca de 505 ms (estimativa) para 451 ms com o
perfil (−11%; −15% contra a ordem do código). Quando a estrutura do código já mostra o que é quente, o
perfil dá o mesmo resultado que a estimativa (`layout`: 318 contra 314 ms; `reached`: 1,05 ms nos
dois), como deveria. O binário instrumentado faz o mesmo que o normal nos 136 programas do corpus
executados. Ler o perfil custa cerca de 10 ms em `reached` (50 mil funções) e nada mensurável em
`layout`; o build instrumentado, que só se faz uma vez, custa de 8% a 19% a mais.

O perfil também guia o inlining (seção [Inlining guiado pelo perfil](#inlining-guiado-pelo-perfil)):
uma função quente de até 128 instruções entra no chamador quente, uma por chamador. Num laço que
chama uma função de 65 instruções, o tempo cai 7% (97 para 90 ms); nos outros programas fica igual.

## Como usar

```sh
MODAL_PROFILE_GEN=app.prof ./modal -b native -o app.inst app.modal   # build instrumentado
./app.inst                                                           # grava app.prof ao sair
MODAL_PROFILE_USE=app.prof ./modal -b native -o app app.modal        # build com o perfil
```

`app.prof.keys` fica ao lado de `app.prof`, uma linha por função (`arquivo:nome#k`, legível).
`MODAL_PROFILE_PRINT=1` mostra quantas funções o perfil encontrou.

## O que mudou

Tudo em [registry.c](../src/v2/compiler/backend/registry.c), na mesma passada que já ordena e
emite (`later_emit`), mais duas funções pequenas em [lower.c](../src/v2/compiler/mir/lower.c):
`mir_global_reserve` (reserva slots globais depois dos do programa) e `mir_reframe` (expõe o
deslocamento de slots que a junção de cláusulas já usava).

**Build instrumentado** (`MODAL_PROFILE_GEN`, alvos Linux):

1. Cada função alcançada ganha dois contadores nos globais do programa, que já ficam no fundo da
   pilha de valores: entradas e voltas.
2. Ao passar a função para o backend, a cópia instrumentada ganha um slot a mais no quadro (a
   janela de chamada sobe um, com `mir_reframe`), e esse slot só é usado para contar. A contagem é
   `GLOAD; BINI +1; GSTORE`: três instruções de MIR que o backend já sabe emitir.
3. O contador de entradas sobe no começo da função; o de voltas, antes de cada salto para trás
   (todo laço do Modal é uma função que chama a si mesma, e o lowering vira isso um salto para
   trás).
4. A raiz (`main` ou a rotina de entrada) zera os contadores no começo, porque a pilha de valores
   não vem zerada, e antes de cada retorno grava os contadores com duas chamadas de sistema,
   `openat` e `write`, no caminho absoluto do perfil. Uma chamada em cauda na raiz vira uma chamada
   normal seguida da gravação.
5. O compilador grava `perfil.keys` na hora de compilar.

Nenhuma representação nova: a instrumentação é inserida na MIR no momento em que cada função sai do
formato compacto para o backend, no mesmo laço que já fazia isso. O backend e os stencils não
mudam.

**Build com o perfil** (`MODAL_PROFILE_USE`):

1. As chaves das funções alcançadas são calculadas como partes (arquivo, nome, índice da cláusula),
   sem montar strings, e procuradas pelo hash de 64 bits da linha (FNV-1a). O arquivo de chaves é
   lido uma vez para uma tabela de hashes.
2. Em `call_order`, uma função que o perfil conhece passa a ter as entradas medidas no lugar das
   chamadas estimadas, e entradas mais voltas como "calor". Uma função que o perfil não conhece
   (nova, ou de outro arquivo) fica com as estimativas. O resto do C3 não muda.
3. Um perfil que não bate (sem arquivo, ou chaves e contagens com tamanhos diferentes) é ignorado
   com um aviso; a compilação segue com as estimativas.

**Calor também nas estimativas.** O C3 antes media cada função só pelas chamadas que recebe. Uma
função que é um laço de 30.000 voltas, chamada uma vez, ficava entre as mais frias, longe do que
ela chama. Agora cada função tem um "calor": as chamadas estimadas vezes 8 se ela tem laço (a mesma
regra de peso das chamadas dentro de laços). O calor ordena o agrupamento e a densidade dos grupos,
e uma chamada dentro de laço pesa pelo calor de quem chama. Com o perfil, o calor é entradas mais
voltas medidas. Isso muda a ordem por estimativa de programas com laços; no teste pequeno, a ordem
passa de `main, cold, run, hot` para `main, run, hot, cold` (o laço e o que ele chama antes do que
roda uma vez).

## Método

O script [pgo_cost.py](../src/v2/tools/experiments/pgo_cost.py) usa o mesmo protocolo dos estudos
anteriores: `taskset -c 2`, uma execução descartada por modo, 31 amostras por modo em cada um de
dois lotes, em ordem pseudoaleatória (semente 20261215), um processo novo por amostra e `os.wait4`
para CPU, pico de memória e faltas de página. Mesmo binário do compilador; só as variáveis mudam.
Três modos de build: ordem do código (`MODAL_ORDER=lowered`), estimativa (o padrão) e perfil.

- `data`: 20.000 funções do mesmo tamanho, uma em cada 20 quente. Um laço de 30.000 voltas chama
  `pick`, que chama as quentes na maioria das voltas e as frias (por grupos de 1.000) uma volta em
  cada 1.000. Todas as chamadas estão na mesma profundidade, então a estimativa dá a mesma contagem
  a todas.
- `layout`: o programa do estudo anterior. As quentes estão num laço e as frias são chamadas uma vez
  por `main`; a estrutura já mostra o que é quente.
- `reached`: o programa pequeno dos estudos anteriores (50.221 funções, cada uma roda uma vez).

O perfil de cada programa vem de uma execução do build instrumentado. Máquina: VM com Xeon de
2,3 GHz e 4 vCPUs.

## Resultados

### O programa gerado

| programa | build | mesma saída e status | tempo p50 / p95 ms, lotes 1 e 2 | CPU p50 ms | faltas de página p50 |
|---|---|---|---|---|---|
| data | ordem do código | sim | 527,07 / 567,03 · 530,88 / 570,47 | 524,62 · 527,12 | 24 · 24 |
| data | estimativa | sim | 502,24 / 540,78 · 508,84 / 534,57 | 499,78 · 503,51 | 24 · 24 |
| data | perfil | sim | 447,52 / 487,99 · 455,21 / 472,22 | 445,97 · 452,15 | 24 · 24 |
| layout | ordem do código | sim | 409,51 / 461,68 · 400,65 / 433,62 | 404,30 · 398,61 | 27 · 27 |
| layout | estimativa | sim | 321,69 / 401,04 · 314,23 / 413,40 | 316,92 · 311,58 | 27 · 27 |
| layout | perfil | sim | 314,69 / 484,67 · 312,49 / 402,45 | 314,10 · 311,94 | 27 · 27 |
| reached | ordem do código | sim | 2,14 / 2,23 · 2,14 / 2,25 | 2,04 · 2,04 | 21 · 21 |
| reached | estimativa | sim | 1,05 / 1,13 · 1,04 / 1,12 | 0,93 · 0,94 | 21 · 21 |
| reached | perfil | sim | 1,05 / 1,12 · 1,02 / 1,13 | 0,94 · 0,93 | 21 · 21 |

Em `data`, a estimativa deixa as 1.000 funções quentes espalhadas entre as frias (posições 5 a
19.985 da ordem de emissão), porque todas têm a mesma contagem estimada. Com o perfil, elas ficam
juntas nas posições 1 a 1.004. Em `layout` e `reached` as duas ordens já juntam o que é quente, e a
diferença fica no ruído.

### A compilação

| programa | build | tempo p50 / p95 ms, lotes 1 e 2 | CPU p50 ms | pico de RSS p50 KiB |
|---|---|---|---|---|
| layout | estimativa | 634,157 / 847,817 · 626,821 / 651,143 | 625,314 · 619,754 | 61112 · 61108 |
| layout | perfil | 637,354 / 713,354 · 624,051 / 649,352 | 627,137 · 618,043 | 63604 · 63560 |
| layout | instrumentado | 684,563 / 765,204 · 681,875 / 726,410 | 676,693 · 671,713 | 67416 · 67420 |
| reached | estimativa | 251,643 / 278,333 · 248,447 / 265,615 | 247,593 · 245,617 | 50640 · 50640 |
| reached | perfil | 261,067 / 272,349 · 262,820 / 292,585 | 258,330 · 260,438 | 54476 · 54476 |
| reached | instrumentado | 298,165 / 316,416 · 299,108 / 319,328 | 295,091 · 296,589 | 57020 · 57020 |

Com o perfil, `reached` compila 10 a 14 ms mais devagar (+4% a +6%) e usa 3,8 MB a mais: ler as
50.221 chaves (1,4 MB de texto), calcular o hash de cada uma e montar a tabela. Pelo callgrind são
38 milhões de instruções a mais (+1,7%). Depois desta tabela, o hash do caminho do arquivo passou a
ser calculado uma vez por arquivo; uma nova medida só de `reached` deu +7,5 a +13 ms, dentro da mesma
faixa. Em `layout` (20 mil funções) a diferença some no ruído. O build instrumentado custa +8% em
`layout` e +19% em `reached`: cada função ganha as instruções de contagem, e a raiz ganha uma escrita
por contador para zerá-lo.

## Verificação

- `sh src/v2/tests/run.sh`: 715 ok, com as mesmas 41 falhas de antes (lista idêntica). Dois testes novos: o build instrumentado de um programa
  pequeno conta 1 entrada e 5 voltas no laço e grava o perfil ao sair; a compilação seguinte encontra
  as 4 funções no perfil. O teste de ordem pela estimativa passou a esperar `main, run, hot, cold`
  (calor dos laços).
- Todos os `.modal` do repositório nos 6 alvos (532 compilações), com o build instrumentado contra o
  normal: as 136 compilações para x86_64-linux executam com a mesma saída e o mesmo status. Fora do
  Linux o compilador avisa e não instrumenta (os arquivos saem idênticos).
- A ordem por estimativa com calor contra a ordem do código, nos mesmos 532: 248 idênticos, 284 só
  com a ordem diferente (mesmo tamanho em todos), 136 execuções com a mesma saída e status.
- ASan e UBSan (gcc `-O1`): build instrumentado de `data` para x86-64 e arm64, build com o perfil e
  o programa pequeno: limpos.
- Perfil que não bate: tamanho errado é recusado com aviso; um programa em outro caminho encontra 0
  funções (a chave inclui o caminho do arquivo) e fica com as estimativas.

## Como isso entra no algoritmo integrado

O diagrama pede um laço: execução opcional com perfil, perfil persistente, otimizador nativo. O
que este passo junta, sem passadas nem representações a mais:

- **Uma representação.** A instrumentação, a ordem e a emissão trabalham na mesma MIR guardada no
  formato compacto. Não existe IR de perfil nem segundo backend.
- **Uma passada.** As chaves são calculadas, o perfil é lido, a ordem é decidida e cada função é
  instrumentada (ou não) no mesmo `later_emit`, função por função, no buffer que já existia.
- **Sem alocação por função.** As chaves são partes e hashes, não strings; a tabela do perfil é um
  vetor de hashes. A memória a mais é a da tabela.
- **A estimativa e a medida são a mesma grandeza.** As duas dão entradas e voltas, na mesma escala
  (a raiz vale 1), então uma função sem perfil cai no lugar certo ao lado das medidas.

## Inlining guiado pelo perfil

Segundo passo do mesmo dia. O inliner decide no lowering e, sem perfil, só incorpora corpos de até
16 instruções (32 dentro de um laço). Com `MODAL_PROFILE_USE`, ele passa a ler o perfil antes:

1. **O perfil é lido uma vez, antes do lowering.** A mesma tabela de hashes serve ao inliner e à
   ordem. Ao montar a tabela, as chaves medidas quentes (entradas mais voltas a partir de 1.024)
   vão para uma segunda tabela, pequena: o lowering pergunta por toda função, e quase nenhuma é
   quente, então a pergunta quase sempre termina nessa tabela, sem tocar a grande.
2. **Corpos maiores, só de funções quentes.** Uma função com 1.024 entradas medidas ou mais fica
   guardada para ser incorporada com até 128 instruções.
3. **Só em quem chama quente, e com orçamento.** Uma função cujas entradas mais voltas passam de
   1.024 recebe esses corpos maiores até 128 instruções no total, ou seja, um deles. O chamador só
   é procurado no perfil quando aparece um corpo quente para incorporar.
4. **A cache F2 acompanha o perfil.** O hash do perfil (as duas partes do arquivo) entra no
   contexto de todo produto guardado (`global_ctx` em [cache.c](../src/v2/compiler/sema/cache.c)):
   trocar o perfil, ou tirá-lo, gera de novo o código guardado; repetir o mesmo perfil reaproveita.
   A checagem de tipos (`unit_key`) não muda, porque o perfil não muda o que ela decide.
5. `MODAL_PROFILE_INLINE=0` mantém só a ordem pelo perfil, para comparar.

**Por que o orçamento é de um corpo.** A primeira versão deixava até 2.048 instruções por chamador.
Medido com o tempo de CPU mínimo de 15 execuções intercaladas (duas rodadas separadas por barra,
quando houve duas):

| programa | só ordem pelo perfil | com inlining até 2.048 | com inlining até 128 |
|---|---|---|---|
| 1 função de 65 instruções no laço | 75,1 / 78,5 ms | 69,8 / 73,7 ms | 73,6 ms |
| 2 funções | 71,0 ms | 71,6 ms | |
| 4 funções | 73,6 ms | 74,1 ms | |
| 8 funções | 72,5 / 75,3 ms | 75,3 / 75,1 ms | 72,6 ms |
| `layout` (52 incorporadas no laço) | 231,5 ms | 244,4 ms | 233,4 ms |

Incorporar uma função de 65 instruções no laço que a chama acelera cerca de 6%. Incorporar duas ou
mais não acelera, e as 52 de `layout` deixam o programa 5% mais lento, embora o cachegrind mostre 8%
menos instruções e quase nenhum acesso à memória no lugar das chamadas. A causa provável é o
tamanho do corpo do laço (o que a CPU guarda das instruções já decodificadas), mas sem `perf`
neste ambiente isso não foi confirmado. Com o orçamento de 128, os casos ruins ficam iguais à
ordem pelo perfil e o caso bom continua.

### Resultados com o protocolo

Mesmo protocolo de antes, com dois programas a mais e um modo a mais: `perfil, só ordem`
(`MODAL_PROFILE_INLINE=0`) e `perfil` (ordem e inlining). `inline` tem 8 funções de 65 instruções
chamadas em toda volta de um laço de 1 milhão de voltas, e 200 iguais chamadas uma vez; `one` é o
mesmo com uma função quente e 8 milhões de voltas. Os números de `data`, `layout` e `reached`
desta rodada são de outro momento da VM; compare os modos dentro da mesma tabela.

| programa | build | mesma saída e status | tempo p50 / p95 ms, lotes 1 e 2 | CPU p50 ms |
|---|---|---|---|---|
| data | estimativa | sim | 535,59 / 565,01 · 538,99 / 574,17 | 534,58 · 538,35 |
| data | perfil, só ordem | sim | 477,52 / 504,70 · 474,46 / 508,34 | 474,61 · 472,45 |
| data | perfil | sim | 476,67 / 510,15 · 483,13 / 518,13 | 474,14 · 479,54 |
| layout | estimativa | sim | 293,58 / 311,12 · 297,58 / 320,39 | 292,52 · 294,99 |
| layout | perfil, só ordem | sim | 297,09 / 313,45 · 300,37 / 317,14 | 295,17 · 297,71 |
| layout | perfil | sim | 296,12 / 316,31 · 302,49 / 329,76 | 295,15 · 299,40 |
| inline | estimativa | sim | 93,85 / 102,68 · 93,01 / 98,81 | 92,74 · 92,53 |
| inline | perfil, só ordem | sim | 94,28 / 97,88 · 93,05 / 98,60 | 92,77 · 92,57 |
| inline | perfil | sim | 94,11 / 104,71 · 91,73 / 96,20 | 91,81 · 91,37 |
| one | estimativa | sim | 97,15 / 101,20 · 97,22 / 100,20 | 96,36 · 96,43 |
| one | perfil, só ordem | sim | 97,25 / 101,44 · 96,77 / 103,15 | 96,52 · 96,26 |
| one | perfil | sim | 89,80 / 92,43 · 90,43 / 95,05 | 89,24 · 90,01 |
| reached | estimativa | sim | 1,18 / 1,54 · 1,21 / 1,64 | 1,05 · 1,06 |
| reached | perfil, só ordem | sim | 1,18 / 1,52 · 1,23 / 1,64 | 1,05 · 1,10 |
| reached | perfil | sim | 1,20 / 1,50 · 1,29 / 1,58 | 1,04 · 1,13 |

Em `one`, o inlining pelo perfil tira 7% do tempo (97 para 90 ms): a função quente entra no laço,
e as chamadas e a passagem de argumentos pela pilha somem. Nos outros quatro programas o resultado
fica igual ao da ordem pelo perfil, dentro do ruído: em `inline` só uma das 8 cabe no orçamento, e em
`data`, `layout` e `reached` as funções quentes não passam de 32 instruções ou não estão num laço
quente.

| programa | build | tempo de compilação p50 / p95 ms, lotes 1 e 2 | CPU p50 ms | pico de RSS p50 KiB |
|---|---|---|---|---|
| layout | estimativa | 584,120 / 614,418 · 576,578 / 613,624 | 575,125 · 567,847 | 61292 · 61292 |
| layout | perfil, só ordem | 583,855 / 610,378 · 586,350 / 622,362 | 576,980 · 579,809 | 65352 · 65352 |
| layout | perfil | 591,000 / 612,305 · 589,102 / 619,397 | 579,821 · 579,770 | 66880 · 66880 |
| inline | estimativa | 8,373 / 9,431 · 8,624 / 10,686 | 7,602 · 7,771 | 48112 · 48112 |
| inline | perfil, só ordem | 8,541 / 10,052 · 8,682 / 9,722 | 7,704 · 7,875 | 48112 · 48112 |
| inline | perfil | 8,473 / 9,187 · 8,722 / 10,153 | 7,723 · 7,859 | 48112 · 48112 |
| reached | estimativa | 249,954 / 261,734 · 250,179 / 279,361 | 246,875 · 247,831 | 50860 · 50856 |
| reached | perfil, só ordem | 266,699 / 280,456 · 260,942 / 283,548 | 263,811 · 257,963 | 60160 · 60160 |
| reached | perfil | 268,273 / 287,141 · 268,110 / 287,192 | 263,516 · 265,710 | 55948 · 55952 |

Perguntar ao perfil durante o lowering custa pouco: de 2 a 7 ms a mais que só ordenar em
`reached` (50 mil funções), de 3 a 7 ms em `layout`, nada em `inline`. A primeira versão perguntava
direto à tabela grande e custava cerca de 9 ms em `reached`; a tabela só das quentes resolveu.
(O pico de RSS de `reached` oscila entre os dois modos com perfil; não investiguei.)

### Verificação do inlining

- `sh src/v2/tests/run.sh`: 716 ok, as mesmas 41 falhas. Um teste novo: uma função de 65
  instruções, chamada 2.000 vezes num laço, entra no laço com o perfil (`functions 3` vira
  `functions 2`, mesma saída).
- Sem perfil o código não muda: os `.modal` do repositório nos 6 alvos saem idênticos byte a byte
  ao compilador anterior (532 compilações; 136 execuções x86_64-linux iguais).
- Com perfil, num build com o limiar de quente em 1 (`-DMIR_PROFILE_HOT=1`, para o inlining agir
  em quase tudo): 130 programas do corpus geram o perfil, recompilam com ele e executam com a mesma
  saída e status; 45 mudam de bytes. Os mesmos perfis compilam para arm64-linux, e para arm64-macos
  nos programas que já compilam para esse alvo sem perfil.
- Cache: compilar com `--cache` sem perfil, com perfil, com o mesmo perfil e sem de novo gera,
  gera, reaproveita e gera; o binário com perfil pela cache é idêntico ao sem cache.
- ASan e UBSan com o limiar em 1: os 45 programas do corpus que mudam, compilados com o perfil para
  x86-64 e arm64, o programa de `inline` e a sequência da cache: limpos, salvo um aviso do UBSan em
  `comptime.c:1101` que já aparece no compilador anterior, sem perfil.

## O que falta

1. **Inlining guiado pelo perfil, além de um corpo.** Feito com orçamento de um corpo por
   chamador (acima). Entender por que vários corpos não aceleram pede contadores da CPU, que este
   ambiente não tem.
2. **Contagens por chamada e por bloco.** Hoje cada função tem entradas e voltas. A escolha de
   quem chama mais, no C3, ainda usa o peso estático da chamada; contar por chamada (arestas) e por
   bloco é o que o Propeller usa para ordenar blocos e separar a parte fria.
3. **Saídas pelo meio.** O perfil é gravado quando a raiz retorna. Um programa que termina por
   `trap` ou por uma chamada de sistema de saída não grava.
4. **Persistência com o F2.** O perfil é um arquivo à parte; guardá-lo junto dos fragmentos da cache
   F2, e somar perfis de várias execuções, é o "perfil persistente" do diagrama.
5. **Alvos não Linux.** macOS e bare metal não gravam o perfil (as chamadas de sistema são as do
   Linux).

## O que não foi verificado

- Tempos no Ryzen 3 3200G.
- Execução de binários arm64, macOS e bare metal: o build instrumentado para arm64-linux compila e
  passa nos sanitizadores, mas não foi executado (não há arm64 neste ambiente).
- Contadores de cache e TLB: sem `perf` neste ambiente, o efeito aparece só no tempo.
- Um programa real em Modal. Os três programas medidos são sintéticos; `data` foi feito para o caso
  em que a estimativa não enxerga o que é quente.
- O trabalho local de `MODAL_REGS=leaf`, que não está no GitHub.
