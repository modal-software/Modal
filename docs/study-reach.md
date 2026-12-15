# Gerar só o que a entrada alcança

Pesquisa de 15/12/2026 · Fluxo de referência · emissão direta da MIR (passo inspirado no TPDE)

O estudo de fusão de funções ([study-merge.md](study-merge.md)) terminou com uma pista: boa parte
do tempo do backend ia para corpos que o `shake` descarta depois de gerar. Este passo mede esse
desperdício e o elimina. O backend nativo agora recebe uma função só depois que a última foi
baixada, e só se a entrada a alcança pelas chamadas que sobraram na MIR otimizada.

Resposta curta. Em `big`, os 54.001 corpos eram gerados e todos iam embora. Agora o backend gera 1,
e a compilação cai de 235 para 177 ms (−25%), com 2,5 MiB a menos de pico de memória. Em `specs`,
de 185 para 151 ms (−19%). Os binários saem idênticos byte a byte em 470 de 474 compilações; as 4
restantes são o mesmo programa, que ficou 192 bytes menor. O custo aparece num programa em que
quase tudo é alcançado: `reached` fica 3% mais rápido, mas usa 5,5 MiB a mais de memória.

## O que mudou

Antes, cada função ia para o backend assim que era baixada e otimizada
(`codegen_function` → `emit_mir` → `function_mir`). No fim, o `shake` do backend nativo mantinha
só o que a entrada alcançava pelas chamadas do código de máquina e descartava o resto. Uma chamada
que o otimizador incorporou (inlining) ou calculou em tempo de compilação some da MIR, então o
corpo chamado era gerado à toa.

Agora o [registry](../src/v2/compiler/backend/registry.c) guarda a MIR otimizada de cada função
num formato compacto e, em `codegen_finish`, faz uma busca a partir de `main` (ou da rotina que
escreve os descritores de tipo e então chama `main`). As arestas são as instruções `MIR_CALL` que
ficaram, exceto as chamadas de sistema. As funções alcançadas vão para o backend na ordem em que
foram baixadas.

- A ordem e o código de cada função não mudam. A emissão nativa só lê a MIR (`native_function`),
  então os bytes de cada função são os mesmos.
- O `shake` continua no lugar. Agora ele quase não acha nada para descartar, e o ICF
  (`fold_identical`) continua dobrando as funções idênticas.
- `--mir`, `--audit` e os códigos de trap continuam vendo todas as funções baixadas, como antes.
- Fica desligado com `--cache`, porque o F2 grava o código de cada função no momento em que é
  gerado, e com `MODAL_MERGE`, que mede o backend função a função. `MODAL_EMIT=eager` volta ao
  comportamento anterior, para comparação.

### O formato guardado

A cópia direta dos `MirFunc` custava 15,1 MB em `big`: 8,3 MB de instruções, a 24 bytes cada, e
6,8 MB do vetor de cabeçalhos, a 104 bytes por função. O formato final guarda cada função num
pedaço só de um bloco de 1 MiB:

- um cabeçalho de 40 bytes com o que o backend lê do `MirFunc`;
- o rótulo, quando é uma rotina do compilador;
- os símbolos chamados, para a busca não precisar decodificar as instruções;
- as strings e seus bytes, copiados, porque os tokens de um corpo preguiçoso são liberados depois
  da checagem;
- as instruções com `op`, `sub` e `var` em 1 byte cada, e `d`, `a`, `b` e `imm` em LEB128, com
  `imm` em zigue-zague para negativos pequenos ocuparem pouco. A média ficou perto de 7 bytes.

Em `big`, as 54.001 funções ocupam 5,3 MB, mais 0,4 MB de ponteiros. A primeira versão, sem
compactar, deixava `reached` com 11 MiB a mais de pico de memória. Com o formato compacto, 5,5 MiB.

### Uma correção no backend nativo

Ao comparar os binários, `equal_reprint.modal` ficou maior com a mudança. A causa era antiga e
estava em `native_end`: a saída direta, sem buffer e sem `rt_flush`, exigia que o programa
escrevesse alguma coisa. Um programa que não escreve nada recebia 16 bytes de buffer e 128 bytes de
runtime para esvaziá-lo. Em `equal_reprint.modal`, uma função descartada que escrevia mascarava
isso. Agora um programa que não escreve nada, além dos traps, também usa a saída direta. Com essa
correção sozinha, nenhum binário do corpus mudou em relação à base, e um programa mínimo sem saída
caiu de 274 para 178 bytes de código.

O mesmo efeito explica `arms.modal`, que encolheu de 658 para 466 bytes. Funções descartadas
chamavam o runtime de escrita, e isso decidia o tamanho do buffer antes do `shake`. Sem elas, o
programa passa a usar a saída direta. A saída e o código de retorno continuam iguais.

## Como foi medido

[Script reproduzível](../src/v2/tools/experiments/reach_cost.py). Executar na raiz após `make`.

```sh
taskset -c 2 python3 -I src/v2/tools/experiments/reach_cost.py -n 31
```

O mesmo binário compila cada programa nos dois modos, mudando só `MODAL_EMIT`. Para cada programa,
uma execução descartada por modo, depois 31 amostras por modo em cada um de dois lotes, em ordem
pseudoaleatória, cada amostra num processo novo. `os.wait4` dá a CPU e o pico de RSS. O tempo é o
da compilação inteira com `-o`; o executável é escrito, não executado. As linhas arm64 são
compilação cruzada a partir desta máquina.

A máquina é uma VM de nuvem com Xeon de 2,3 GHz e 4 vCPU, não o Ryzen 3 3200G dos outros estudos.

## Resultados

| Programa | Alvo | Modo | Funções geradas (dobradas) | Arquivo B | Tempo p50 / p95 ms, lotes 1 e 2 | CPU p50 ms | Pico RSS p50 KiB |
|---|---|---|---|---|---|---|---|
| output.modal | x86-64 | antes | 8 (0) | 1.626 | 1,641 / 1,828 · 1,626 / 2,175 | 1,149 · 1,145 | 32.728 |
| output.modal | x86-64 | agora | 6 (0) | 1.626 | 1,661 / 2,609 · 1,611 / 1,811 | 1,173 · 1,135 | 32.728 |
| arms.modal | x86-64 | antes | 11 (0) | 658 | 2,070 / 2,765 · 1,971 / 2,382 | 1,401 · 1,389 | 32.728 |
| arms.modal | x86-64 | agora | 1 (0) | 466 | 2,013 / 2,529 · 1,981 / 2,835 | 1,373 · 1,342 | 32.728 |
| consts512 | x86-64 | antes | 513 (0) | 163.702 | 10,209 / 11,246 · 10,060 / 11,642 | 9,522 · 9,498 | 32.728 |
| consts512 | x86-64 | agora | 513 (0) | 163.702 | 10,217 / 11,174 · 10,070 / 10,789 | 9,560 · 9,460 | 32.728 |
| big | x86-64 | antes | 54.001 (0) | 246 | 235,267 / 240,972 · 235,202 / 242,895 | 234,288 · 233,823 | 44.144 |
| big | x86-64 | agora | 1 (0) | 246 | 177,371 / 188,903 · 177,519 / 182,275 | 176,292 · 176,541 | 41.580 |
| reached | x86-64 | antes | 54.001 (533) | 3.057.894 | 253,559 / 284,024 · 244,685 / 254,291 | 251,259 · 242,608 | 44.672 |
| reached | x86-64 | agora | 50.221 (533) | 3.057.894 | 242,962 / 265,236 · 238,821 / 253,767 | 240,075 · 236,930 | 50.304 |
| specs | x86-64 | antes | 24.005 (0) | 16.358 | 185,450 / 203,475 · 185,716 / 199,214 | 183,186 · 183,717 | 32.728 |
| specs | x86-64 | agora | 3 (0) | 16.358 | 150,907 / 163,008 · 151,581 / 175,262 | 149,029 · 149,125 | 32.728 |
| big | arm64 | antes | 54.001 (0) | 252 | 223,390 / 237,142 · 221,738 / 231,516 | 221,293 · 220,612 | 43.628 |
| big | arm64 | agora | 1 (0) | 252 | 178,310 / 183,033 · 180,002 / 187,094 | 176,954 · 178,853 | 41.580 |
| specs | arm64 | antes | 24.005 (0) | 12.688 | 173,018 / 174,796 · 177,851 / 184,290 | 171,822 · 175,030 | 32.728 |
| specs | arm64 | agora | 3 (0) | 12.688 | 147,081 / 154,784 · 152,843 / 158,818 | 146,048 · 149,996 | 32.728 |

Os programas pequenos ficam dentro do ruído. O pico de 32.728 KiB é o piso do processo estático e
não separa os modos.

| Programa | Tempo p50, lote 1 | Lote 2 | Pico RSS |
|---|---|---|---|
| big, x86-64 | −57,9 ms (−24,6%) | −57,7 ms (−24,5%) | −2.564 KiB |
| big, arm64 | −45,1 ms (−20,2%) | −41,7 ms (−18,8%) | −2.048 KiB |
| specs, x86-64 | −34,5 ms (−18,6%) | −34,1 ms (−18,4%) | 0 |
| specs, arm64 | −25,9 ms (−15,0%) | −25,0 ms (−14,1%) | 0 |
| reached, x86-64 | −10,6 ms (−4,2%) | −5,9 ms (−2,4%) | +5.632 KiB (+12,6%) |

Com `--time`, a fase de emissão, que inclui baixar e otimizar a MIR, cai de 131 para 72 ms em
`big` e de 99 para 67 ms em `specs` (p50 de 7 execuções). O que sobra é o lowering e a otimização
dos corpos, que continuam acontecendo para todos: a MIR de um corpo pequeno é o que o inlining
copia para quem o chama.

## Verificação

- `sh src/v2/tests/run.sh`: os mesmos 41 FAIL da base, que já falhavam neste ambiente, e 711 ok.
  Dois testes contavam as funções geradas e esperavam que funções não alcançadas fossem geradas.
  Eles passaram a conferir o lowering com `--mir`, e três testes novos conferem a contagem nova e
  o `MODAL_EMIT=eager`.
- Binários: 79 programas (exemplos, `examples/run`, estudo e os `mod.modal`) compilados para
  x86-64 e arm64, Linux, macOS e bare metal, 474 compilações. 470 saem idênticos byte a byte ao
  compilador da base. As 4 diferentes são `arms.modal` nos alvos com sistema, explicadas acima, e a
  saída e o código de retorno do executável x86-64 continuam iguais.
- `big`, `reached` e `specs` saem idênticos byte a byte ao modo anterior, inclusive o arquivo de
  códigos de trap.
- Um build com ASan e UBSan compilou os programas gerados e todo o corpus sem erro novo. O aviso
  antigo de `sema/comptime.c:1101` continua lá.

## Relação com o fluxo de referência

Este é o primeiro passo em que o compilador conhece o conjunto inteiro de funções alcançadas, com
suas chamadas, antes de escrever o primeiro byte. É a condição para o layout global no estilo do
Propeller: escolher a ordem das funções pelo grafo de chamadas, e depois pelo perfil, em vez da
ordem do fonte. Também é onde a emissão sob demanda, à maneira do TPDE, se apoia: a partir da MIR
pronta, sem LLVM IR e sem segunda passada de otimização.

## O que não foi verificado

- Tempos no Ryzen 3 3200G. Esta máquina é uma VM de nuvem, sem isolamento de núcleo garantido.
- Execução em arm64. Os binários arm64 foram comparados byte a byte, mas não executados.
- `--run` mede o caminho em memória; os testes cobrem a execução, mas o tempo até a primeira saída
  não foi medido.
- O trabalho local que não está no GitHub: o modo `MODAL_REGS=leaf` (EXP-05) e as revisões dos
  documentos de 15/12/2026. A mudança toca `emit.c` em uma linha (`native_end`).
- Uma aplicação real do Modal, que o repositório não tem.

## Próximos passos

1. Ordenar as funções alcançadas pelo grafo de chamadas antes de emitir: quem chama perto de quem
   é chamado, e o código frio no fim. Agora o conjunto é conhecido antes da emissão.
2. Reduzir o custo de memória em programas onde quase tudo é alcançado, como `reached`. As opções
   são começar a emitir assim que `main` for baixada, para o que ela já alcança, ou guardar menos
   por função.
3. Medir quanto do lowering restante vai para corpos que só existem para serem incorporados.
