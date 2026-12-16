# Ordenar as funções pelo grafo de chamadas antes de emitir

Pesquisa de 15/12/2026 · Fluxo de referência · base do layout global (passo inspirado no Propeller)

O passo anterior ([study-reach.md](study-reach.md)) passou a guardar a MIR otimizada de cada função
e a gerar só o que a entrada alcança. Com isso, o conjunto de funções é conhecido antes da emissão,
e a ordem em que o backend as recebe pode ser escolhida. Este passo escolhe essa ordem pelo grafo
de chamadas, como o Propeller e o BOLT fazem com o perfil, mas com contagens estimadas do próprio
código.

Resposta curta. Os binários saem do mesmo tamanho e fazem a mesma coisa (136 programas executados,
mesma saída e mesmo status). No programa feito para medir layout, com 1.000 funções quentes
espalhadas entre 19.000 frias, a execução cai de 404 para 314 ms (−22%). Em `reached`, que executa
cada uma das suas 50 mil funções uma vez, cai de 2,5 para 1,1 ms. A compilação de `reached` fica
cerca de 5 ms mais lenta (+2%); nos outros programas a diferença some no ruído.

## O que mudou

Em [registry.c](../src/v2/compiler/backend/registry.c), `later_emit` agora junta as funções
alcançadas e as reordena em `call_order` antes de passá-las ao backend. A emissão nativa não muda:
ela já lê só a MIR e escreve as funções uma depois da outra, na ordem em que as recebe, e as
chamadas entre funções são corrigidas no fim. O ponto de entrada continua indo por último.

A ordem segue o C3 ("call-chain clustering", Ottoni e Maher, CGO 2017), o algoritmo que o hfsort do
HHVM, o BOLT e o Propeller usam para ordenar funções:

1. **Peso de cada chamada.** Cada chamada vale 8 por laço em que está, até 4 laços (`call_depths`).
   Todo laço do Modal é uma função que chama a si mesma, que o lowering vira um salto para trás;
   as instruções entre o rótulo e o salto são o laço. A profundidade de cada chamada sai numa
   passada linear, guardada como um byte por chamada no formato compacto.
2. **Chamadas estimadas de cada função.** Uma raiz vale 1 (`main`, a rotina de entrada, uma função
   sem símbolo). Em ordem pós-reversa a partir das raízes, cada função soma as chamadas estimadas de
   quem a chama vezes o peso dessas chamadas. Uma chamada de volta para cima no grafo (recursão)
   não soma nada.
3. **Agrupamento.** Da função mais chamada para a menos chamada, o grupo de cada função vai para
   depois do grupo de quem mais a chama, enquanto os dois juntos couberem em 4 KiB. O tamanho de
   cada função é estimado da MIR (16 + 8 bytes por instrução).
4. **Ordem dos grupos.** Por densidade: chamadas estimadas por byte, a maior primeiro.

Os empates seguem a ordem em que as funções foram baixadas, então a ordem é a mesma a cada
execução. Quem chama vem antes de quem é chamado, e o código chamado dentro de laços fica junto, no
começo.

O PGO próprio do fluxo de referência entra aqui sem mudar o algoritmo: um perfil troca as
estimativas dos passos 1 e 2 por contagens medidas.

`MODAL_ORDER=lowered` volta à ordem em que as funções foram baixadas, para comparação.
`MODAL_ORDER=print` mostra a ordem escolhida (`MODAL_ORDER=lowered,print` mostra a anterior).

## Método

O script [order_cost.py](../src/v2/tools/experiments/order_cost.py) usa o mesmo protocolo dos
estudos anteriores: `taskset -c 2`, uma execução descartada por modo, 31 amostras por modo em cada
um de dois lotes, em ordem pseudoaleatória (semente 20261215), um processo novo por amostra e
`os.wait4` para CPU, pico de memória e faltas de página. Mesmo binário do compilador; só a variável
muda.

- `big`, `reached` e `specs` são os programas gerados dos estudos anteriores.
- `layout` é gerado pelo script: 20.000 funções na ordem do texto, uma em cada 20 quente (chamada
  num laço de 30.000 voltas), as outras chamadas uma vez. Os corpos quentes têm mais de 32
  instruções de MIR, para não serem incorporados.

Máquina: VM com Xeon de 2,3 GHz e 4 vCPUs.

## Resultados

### O programa gerado

| programa | ordem | mesma saída e status | tempo p50 / p95 ms, lotes 1 e 2 | CPU p50 ms | faltas de página p50 |
|---|---|---|---|---|---|
| reached | baixada | sim | 2,51 / 2,88 · 2,47 / 2,53 | 2,40 · 2,36 | 21 · 21 |
| reached | grafo | sim | 1,07 / 1,26 · 1,04 / 1,26 | 0,96 · 0,94 | 21 · 21 |
| layout | baixada | sim | 406,67 / 474,23 · 399,57 / 424,76 | 404,11 · 397,71 | 27 · 27 |
| layout | grafo | sim | 316,02 / 331,73 · 311,79 / 337,44 | 313,28 · 311,41 | 27 · 27 |

Em `layout`, as 1.000 funções quentes ficavam a 20 funções de distância umas das outras, espalhadas
por 14 MB de código. Agora ficam juntas no começo do texto. Em `reached`, cada `fN` chama `f(N−1)`:
na ordem baixada, a execução andava para trás na memória, função por função; na ordem do grafo,
anda para frente, que é a direção que a busca antecipada de instruções do processador espera. É o
melhor caso possível para esta ordem, não um programa típico.

As faltas de página não mudam: os dois binários são estáticos e o kernel mapeia o código em blocos
grandes. O ganho vem do cache de instruções, do TLB e da busca antecipada, que este ambiente não
deixa medir por contadores (não há `perf`).

### A compilação

| programa | alvo | ordem | arquivo B | tempo p50 / p95 ms, lotes 1 e 2 | CPU p50 ms | pico de RSS p50 KiB |
|---|---|---|---|---|---|---|
| big | x86_64-linux | baixada | 246 | 190,962 / 305,448 · 189,782 / 225,370 | 189,081 · 188,676 | 50488 · 50488 |
| big | x86_64-linux | grafo | 246 | 185,997 / 271,960 · 180,675 / 212,539 | 183,397 · 179,660 | 50488 · 50488 |
| reached | x86_64-linux | baixada | 3057894 | 272,445 / 411,642 · 247,393 / 400,822 | 268,888 · 246,073 | 50628 · 50628 |
| reached | x86_64-linux | grafo | 3057894 | 277,899 / 416,786 · 253,876 / 383,237 | 274,285 · 252,145 | 50760 · 50760 |
| specs | x86_64-linux | baixada | 16358 | 151,614 / 205,825 · 147,137 / 159,672 | 149,526 · 145,908 | 50488 · 50488 |
| specs | x86_64-linux | grafo | 16358 | 149,982 / 172,831 · 147,740 / 172,421 | 148,025 · 146,142 | 50488 · 50488 |
| layout | x86_64-linux | baixada | 14621626 | 641,041 / 802,479 · 653,487 / 771,151 | 631,949 · 649,475 | 61228 · 61228 |
| layout | x86_64-linux | grafo | 14621626 | 635,292 / 907,119 · 653,976 / 770,146 | 629,213 · 644,169 | 61228 · 61228 |
| reached | arm64-linux | baixada | 2805204 | 247,523 / 310,199 · 243,719 / 288,162 | 244,602 · 237,978 | 50488 · 50488 |
| reached | arm64-linux | grafo | 2805204 | 248,716 / 368,476 · 242,516 / 291,344 | 243,433 · 240,850 | 50504 · 50508 |

Em `reached` para x86-64, ordenar 50.221 funções custa cerca de 5,5 ms nos dois lotes (+2%) e
132 KiB de memória. Em arm64 a mesma ordenação fica dentro do ruído. Em `big` e `specs` quase nada
é alcançado, então não há o que ordenar. O tamanho dos arquivos é o mesmo em todos os casos.

## Verificação

- `sh src/v2/tests/run.sh`: 713 ok, com as mesmas 41 falhas de antes (lista idêntica). Dois testes
  novos conferem a ordem de um programa pequeno: `main, cold, run, hot` pelo grafo e
  `cold, hot, run, main` com `MODAL_ORDER=lowered`.
- Todos os `.modal` do repositório nos 6 alvos (532 compilações): 264 saem idênticos byte a byte,
  268 mudam só a ordem (o tamanho é o mesmo em todas). As 136 compilações para x86_64-linux foram
  executadas nos dois modos: mesma saída e mesmo status em todas.
- ASan e UBSan (gcc `-O1`) em `reached` e `layout`, para x86-64 e arm64: limpos. `specs` falha com
  "unknown type 'T'" no build com sanitizadores, igual no build da base, então não vem desta
  mudança.

## Relação com o fluxo de referência

O fluxo pede layout global no estilo do Propeller, a partir de contagens. Este passo é a camada de
funções desse layout: decide a ordem antes de emitir, sem passar por um linker nem por uma
ferramenta externa, e sem nada do LLVM. O que falta para o layout completo:

1. **Contagens medidas.** Feito em [study-pgo.md](study-pgo.md): o PGO próprio troca as
   estimativas pelas entradas e voltas medidas. Esse passo também acrescentou o "calor" de cada
   função (as voltas dos seus laços) à ordem por estimativa, o que muda a ordem de programas com
   laços; os números desta página são de antes dessa mudança.
2. **Blocos dentro da função e divisão quente/fria.** O Propeller também ordena os blocos de cada
   função e separa as partes frias. Isso pede que o backend saiba emitir uma função em mais de um
   pedaço.
3. **Ajustes finais com os metadados do emissor**, no estilo do BOLT.

## O que não foi verificado

- Tempos no Ryzen 3 3200G.
- Execução dos binários arm64, macOS e bare metal: só a comparação de tamanho e a execução em
  x86_64-linux.
- Contadores de cache e TLB: sem `perf` neste ambiente, o efeito aparece só no tempo.
- Um programa real em Modal. Os dois programas medidos são sintéticos; `reached` é o melhor caso.
- O trabalho local de `MODAL_REGS=leaf`, que não está no GitHub.
