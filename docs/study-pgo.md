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

## O que falta

1. **Inlining guiado pelo perfil.** O inliner decide no lowering, antes de o perfil ser lido, e
   guarda só corpos de até 32 instruções. Usar o perfil ali pede ler o perfil antes do lowering,
   guardar corpos maiores só para funções quentes e invalidar a cache F2 quando o perfil muda. Fica
   para o próximo passo.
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
