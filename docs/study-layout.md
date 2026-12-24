# Ordem dos blocos: o caminho quente cai direto, a parte fria vai para o fim

Pesquisa de 16/12/2026 · Fluxo de referência · "Global Layout" e "Machine Code Opt" do diagrama,
dentro de cada função

Os passos anteriores ordenam as funções ([study-order.md](study-order.md)) e usam o perfil do
próprio programa para isso e para o inlining ([study-pgo.md](study-pgo.md)). Este passo desce um
nível: a ordem dos blocos dentro de cada função, que é o que o Propeller faz depois do BOLT e o que
o `MachineBlockPlacement` do LLVM faz em todo build. Tudo sobre a MIR que o compilador já tem, sem
LLVM e sem ferramenta externa.

Resposta curta.

- **Com o perfil, o ganho é real quando o código esconde o que é quente.** No programa `arms`, um
  `match` de cinco braços cujo braço quente (1020 de 1024 voltas) é testado por último, a execução
  cai de 165 ms para 127 ms (−23%). Com funções e laços alinhados, cai de 149 para 127 ms (−15%).
  Nos outros programas os blocos pelo perfil não mudam o tempo.
- **Sem perfil, reordenar não deu ganho mensurável nesta máquina.** A ordem estática põe o corpo do
  laço logo depois do teste e o `trap` das checagens de índice no fim. O código de máquina do laço
  fica o mesmo, só sem os desvios tomados, e o tempo fica igual ao da ordem do código, desde que o
  alinhamento seja controlado. Ela também deixa o código 0,04% menor no corpus.
- **O alinhamento manda mais do que a ordem.** Sem alinhar, o mesmo laço de `checks`, com o mesmo
  código de máquina, roda de 108 a 125 ms (de 187 a 230 ms na versão com duas checagens) só pela
  posição em que cai. Alinhar funções e cabeças de laço em 16 bytes tira esse ruído, deixa `arms`
  9% mais rápido mesmo sem perfil e custa 1,2% de tamanho. Ficou como experimento
  (`MODAL_ALIGN=16`), não como padrão. O motivo está em "O que falta".

> **Atualização de 24/12/2026, depois de juntar o study/proofs (R78 a R112).** A base passou a
> posicionar as funções para que os laços pequenos caibam em linhas de cache (`x_loop_starts` em
> `native/emit.c`), o que faz o mesmo papel do alinhamento estudado aqui. Por isso `MODAL_ALIGN`
> saiu na junção: os dois mecanismos brigariam pelo mesmo preenchimento. Os números abaixo são da
> base antiga. Sobre a base nova, numa medição rápida (21 amostras, sem o protocolo completo),
> `arms` roda em uns 86 ms sem perfil e uns 83 ms com os blocos pelo perfil: o ganho de 23% caiu
> para poucos por cento, porque a base já gera um código bem mais rápido para esse laço. A base
> agora também testa o laço no fim (laço rotacionado); o contador de voltas do build instrumentado
> passou a contar também o teste no fim, e os testes foram ajustados.

## Como usar

```sh
./modal -b native -o app app.modal                                   # ordem estática (padrão)
MODAL_LAYOUT=0 ./modal -b native -o app app.modal                    # blocos como a lowering deixa
MODAL_PROFILE_GEN=app.prof ./modal -b native -o app.inst app.modal   # conta blocos e desvios
./app.inst
MODAL_PROFILE_USE=app.prof ./modal -b native -o app app.modal        # blocos pelo perfil
MODAL_PROFILE_BLOCKS=0 MODAL_PROFILE_USE=app.prof ...                # perfil só para o resto
MODAL_PROFILE_PRINT=1 MODAL_PROFILE_USE=app.prof ...                 # mostra os blocos reordenados
```

## O problema

A lowering escreve os blocos na ordem do fonte. Num laço por recursão de cauda, o teste vem
primeiro, depois a saída e por fim o corpo. Numa checagem de índice, o `trap` fica entre a checagem
e o acesso. A cada volta, o caminho quente pula por cima do código frio:

```text
L3:  s4 = ne s3, 8                 L3:  s4 = ne s3, 8
     jnz L1          (tomado)           jz  L4          (não tomado)
     copy; ret       (saída)       L1:  s5 = lt s1, 8
L1:  s5 = lt s1, 8                      jz  L5          (não tomado)
     jnz L2          (tomado)      L2:  ... corpo ...
     str; trap       (frio)             jump L3
L2:  ... corpo ...                 L4:  copy; ret
     jump L3                       L5:  str; trap
```

À esquerda, três desvios tomados por volta. À direita, um só, o de volta ao topo.

## O que mudou

1. **[layout.c](../src/v2/compiler/mir/layout.c)** (novo), o encadeamento de blocos de Pettis e
   Hansen, a mesma base do LLVM e do Propeller:
   - Blocos: um rótulo começa um; um desvio, um retorno ou um `trap` termina um. O que vem depois
     de um fim sem rótulo nunca roda e sai.
   - Frequências estimadas: 8 elevado ao número de laços em que o bloco está. Um desvio para trás
     fecha um laço sobre os blocos entre o alvo e ele que chegam até ele, de modo que a saída do
     laço não conta como parte dele. Um bloco que termina em `trap` vale 0.
   - Arestas por peso (o menor dos dois lados), a mais pesada primeiro; no empate, a queda da ordem
     do código. Cada aresta junta a cadeia que termina na origem com a que começa no destino. A
     entrada fica em primeiro.
   - Ordem: a cadeia da entrada, depois as outras na ordem do código, as frias por último.
   - Reescrita: um `jump` para o bloco seguinte sai, um desvio condicional cujo alvo é o seguinte é
     invertido, uma queda que deixou de ser vizinha vira `jump`.
   - Se a ordem encontrada é a do código, nada muda, byte a byte.
   - Roda em `emit_mir`, antes de a função ser guardada, então vale para a cache F2 e para os
     dois backends nativos.
2. **Perfil por bloco** ([registry.c](../src/v2/compiler/backend/registry.c)):
   - O build instrumentado ganha, em cada função com mais de um bloco, um contador por bloco (as
     entradas) e um por desvio condicional (as quedas). As tomadas são a diferença.
   - O arquivo `.keys` ganha uma linha `~n arquivo:nome#k` por função assim, e o `.prof` ganha os
     n contadores dela, depois dos dois de cada função. As linhas antigas não mudam.
   - Com `MODAL_PROFILE_USE`, cada função medida passa de novo pelo encadeamento em `later_emit`,
     com os pesos medidos no lugar das estimativas. Um bloco que nunca rodou é frio e vai para o
     fim, junto do resto da parte fria. Se a função mudou e o número de contadores não bate, ela
     fica com a ordem estática.
   - `MODAL_PROFILE_BLOCKS=0` desliga só essa parte, e entra no hash do perfil da cache, como
     `MODAL_LAYOUT` e `MODAL_ALIGN` entram no contexto global dela (um fragmento guardado com uma
     opção não é reaproveitado com outra).
3. **Alinhamento** ([emit.c](../src/v2/compiler/backend/native/emit.c), experimento,
   `MODAL_ALIGN=16`, só x86-64). Hoje uma função começa onde a anterior terminou. Com a opção, cada
   função começa num limite de 16 bytes (preenchido com `int3`) e cada cabeça de laço também (com
   `nop`). O código da imagem já começa num limite de 16 em ELF, Mach-O e na memória, então não
   precisa de ajuste por sistema.

## Resultados

Protocolo: `taskset -c 2`, uma execução descartada por modo, 21 amostras em cada um de dois lotes,
em ordem pseudoaleatória (semente 20261215), um processo novo por amostra, p50 de `os.wait4`.
x86-64, Intel Xeon 2,1 GHz numa VM. Script:
[layout_cost.py](../src/v2/tools/experiments/layout_cost.py).

Modos: `off` (como a lowering deixa), `static` (padrão), `order` (perfil para a ordem das funções,
sem os blocos), `profile` (perfil para as funções e os blocos). `+16`: com `MODAL_ALIGN=16`. O
inlining pelo perfil fica desligado em todos, para separar o efeito.

| programa | off | static | order | profile | off+16 | static+16 | order+16 | profile+16 |
|---|---|---|---|---|---|---|---|---|
| checks | 193,9 · 185,6 | 249,8 · 227,3 | 230,7 · 225,3 | 235,0 · 227,1 | 198,7 · 187,5 | 193,3 · 187,3 | 194,9 · 186,1 | 207,9 · 189,8 |
| arms | 165,2 · 165,1 | 165,8 · 165,7 | 166,6 · 165,0 | **127,5 · 128,7** | 147,9 · 148,9 | 150,8 · 151,0 | 150,0 · 150,9 | **127,7 · 126,9** |
| data | 551,0 · 556,8 | 552,7 · 547,7 | 491,8 · 487,3 | 491,2 · 490,4 | 555,2 · 568,3 | 566,5 · 566,4 | 499,1 · 501,4 | 505,8 · 496,2 |
| layout | 334,8 · 337,7 | 335,5 · 336,9 | 336,6 · 334,8 | 337,2 · 333,1 | 335,0 · 334,4 | 334,7 · 336,0 | 335,4 · 337,3 | 334,5 · 334,2 |
| inline | 104,6 · 105,5 | 104,9 · 104,0 | 105,4 · 104,9 | 104,3 · 103,6 | 103,3 · 106,4 | 104,0 · 105,9 | 103,7 · 104,6 | 103,2 · 104,2 |
| reached | 1,13 · 1,14 | 1,13 · 1,15 | 1,11 · 1,16 | 1,18 · 1,17 | 1,13 · 1,16 | 1,13 · 1,12 | 1,12 · 1,14 | 1,15 · 1,17 |

Execução, p50 em ms, lotes 1 · 2. Todos os modos imprimem o mesmo e terminam com o mesmo status.

Como ler:

- **arms**: o ganho é todo dos blocos. `order` não muda nada; `profile` tira 23% sem alinhar e 15%
  com alinhamento. Com o perfil, os quatro testes antes do braço quente caem direto e os braços
  frios vão para o fim.
- **data**: o ganho é todo da ordem das funções (o resultado de [study-pgo.md](study-pgo.md));
  os blocos não acrescentam nada, como esperado num programa de blocos em linha reta.
- **checks**: sem alinhar, `static`, `order` e `profile` ficam 18 a 25% mais lentos que `off`.
  O código de máquina do laço é o mesmo nos quatro, só sem os desvios tomados. A diferença é a
  posição do laço, e some com `+16`. O `profile+16` do lote 1 tem p95 de 364 ms, sinal de ruído da
  VM; o lote 2 dá 189,8.
- **layout**, **inline**, **reached**: iguais em todos os modos.

### O alinhamento, isolado

Para separar posição de ordem, um teste à parte desloca a cabeça do laço de `check1` (`checks` com
uma checagem só) de 0 a 28 bytes dentro de um bloco de 32, com o mesmo código:

| deslocamento | 0 | 4 | 8 | 12 | 16 | 20 | 24 | 28 |
|---|---|---|---|---|---|---|---|---|
| off (ms) | 109,8 | 108,8 | 108,0 | 113,0 | 109,1 | 116,9 | 111,8 | 112,5 |
| static (ms) | 108,9 | 112,5 | 109,8 | 107,4 | 106,8 | 107,1 | 113,8 | 113,0 |

Nove amostras por célula. A faixa de cada modo (107 a 117 ms) é maior que a diferença entre eles.
Sem alinhar, a medida de uma mudança de layout mede, em boa parte, onde o laço caiu. Isso vale
também para as medidas dos estudos anteriores, que não controlavam o alinhamento. Os ganhos
grandes (data −11% com o perfil) são maiores que essa faixa; os pequenos não.

Sem contadores da CPU nesta VM (não há PMU: `perf_event_open` responde ENOENT para eventos de
hardware), não dá para dizer qual estrutura do processador explica a faixa. Os candidatos de sempre
são o cache de micro-ops por janela de 32 bytes e a errata de JCC dos Skylake. Uma busca por desvios
que cruzam um limite de 32 bytes não bateu com os casos lentos.

### Custo de compilar

| programa | off | static | order | profile | off+16 | static+16 | order+16 | profile+16 |
|---|---|---|---|---|---|---|---|---|
| data | 1065 · 1056 | 1063 · 1060 | 1083 · 1080 | 1060 · 1070 | 1060 · 1078 | 1060 · 1070 | 1078 · 1083 | 1094 · 1076 |
| reached | 266,6 · 268,3 | 268,2 · 265,4 | 287,0 · 289,5 | 290,2 · 294,7 | 269,0 · 272,6 | 268,7 · 274,7 | 290,5 · 291,6 | 290,4 · 290,3 |

Compilação, p50 em ms, lotes 1 · 2.

- A ordem estática não custa nada mensurável.
- Ler o perfil custa cerca de 20 ms em `reached` (50 mil funções), igual com e sem os blocos. Os
  blocos em si somam uns 3 ms. Na primeira versão, que gravava uma linha de blocos também para as
  funções de um bloco só, eram 60 ms; agora só funções com mais de um bloco ganham contadores.
- O alinhamento custa uns 3 MB de pico de memória (uma cópia do código ao compactar) e nada de
  tempo.

## Verificação

- Testes: 717 ok. As mesmas 41 falhas de antes, que já falham na base. Dois testes novos ou
  ajustados: o build instrumentado conta os blocos de `run` (teste entrado 6 vezes, corpo 5, saída
  1, queda 5), e o perfil faz o braço quente de `step` cair direto (o primeiro desvio vira `jz`
  para o braço 0).
- Corpus, ordem estática contra `MODAL_LAYOUT=0`, mesmo binário, seis alvos: 532 compilados, 330
  idênticos, 202 diferentes (197 menores, 5 maiores, −0,04% no total). As 136 execuções em
  x86_64-linux dão a mesma saída e o mesmo status.
- Corpus com perfil (x86_64-linux): 130 programas perfilados; a saída do binário instrumentado e a
  do binário com perfil são iguais à do normal nos 130; 64 mudam de bytes. Os 7 erros em
  arm64-macos com perfil também acontecem sem perfil.
- Alinhamento no corpus: 136 execuções iguais, +1,2% de tamanho.
- ASan e UBSan: os 54 programas que a ordem estática muda, em x86-64 e arm64-linux (na primeira
  versão do passo), e 42 programas na versão final, gerando e usando perfil, com e sem
  alinhamento, e usando o perfil para arm64-linux: limpos, fora o aviso antigo de
  `comptime.c:1101`.

## O que falta

1. **Alinhamento como padrão.** Os números pedem: tira o ruído de posição, deixa `arms` 9% mais
   rápido e custa 1,2%. Não liguei por padrão porque muda os bytes de todo binário e mexe em
   `emit.c`, onde está o trabalho local de `MODAL_REGS=leaf` que não está no GitHub. Falta também
   o mesmo para arm64 e preencher com `nop` longo em vez de vários `nop` de um byte.
2. **Rotação de laço.** O laço ainda testa no topo e volta com `jump`. Pôr o teste no fim (`jnz`
   para o topo) tira uma instrução por volta. É a próxima coisa que o LLVM faz depois do
   encadeamento.
3. **Parte fria em outra região.** Hoje a parte fria vai para o fim da própria função. O Propeller
   a manda para uma seção separada, longe de todo o código quente. Aqui isso pede que o backend
   aceite uma função em dois pedaços.
4. **Contagens por chamada.** Os contadores de bloco já dão quantas vezes cada chamada roda; falta
   usar isso no C3 da ordem das funções, que ainda usa o peso estático da chamada.
5. **Medir com contadores da CPU**, numa máquina com PMU, para explicar a faixa do alinhamento.

## O que não foi verificado

- Tempos no Ryzen 3 3200G e em qualquer máquina que não seja esta VM.
- Execução de binários arm64, macOS e bare metal (compilam e passam nos sanitizadores).
- Um programa real em Modal: `checks` e `arms` foram feitos para os dois casos.
- O trabalho local de `MODAL_REGS=leaf`.
