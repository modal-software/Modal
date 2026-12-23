# Tear: o motor de obras

Tear é uma biblioteca separada (`src/tear`), sem nada do Modal. A v3 é hóspede: entrega obras e
recebe o resultado. `make tear` falha se um arquivo de `src/tear` incluir algo de fora da pasta, então
a separação é conferida por comando, e a pasta pode virar outro repositório quando o dono quiser.

## As quatro regras

1. **Uma obra escreve só no que é dela.** Uma faixa de obras `[a, b)` tem um dono só. Dividir é
   trocar `[a, b)` por `[a, k)` e `[k, b)`: é o valor linear do Par, usado uma vez.
2. **O que é de todos fica congelado durante a rodada.** Nenhuma obra espera outra, então não há trava.
3. **Número que depende da ordem é dado depois da rodada, na ordem das obras.** Durante a rodada cada
   obra usa números próprios. A união traduz.
4. **O que uma obra cria é dela até a união.** Um tipo, o número de uma função, uma especialização, um
   fato sobre uma declaração: a obra cria o seu e usa. A união, na ordem das obras, adota o que é novo
   e troca o que já existia pelo que ficou.

Consequência: a saída tem os mesmos bytes com qualquer número de operários e em qualquer ordem.

## O que já é obra na v3

| Etapa | Obra | O que é da obra | União, em série |
|---|---|---|---|
| Leitura e análise | um arquivo (tarefa verde) | texto, tokens, árvore | declarar, na ordem dos `import` |
| Ordem dos corpos | uma declaração | a lista do que ela chama | percurso em profundidade |
| Função feita por tipo? | uma função | a resposta no símbolo dela | as que são, uma a uma |
| Checagem | um corpo, e depois o corpo de uma especialização | fatos dos seus nós, tipos, chamadas, escritas, views | números de função, tipo e cadeia |
| Alcance | uma função | a lista do que ela chama | numeração por distância a `main` |
| Rebaixamento | uma função | MIR, textos, variáveis, mensagens | posições no programa |
| Escrita do C | uma função, um bloco de tabela | o seu pedaço de texto | gravar os pedaços em ordem |

Um corpo que precisa do que só um pode fazer (relatar um erro, criar uma função literal ou a struct de
uma função de tipo, carregar um arquivo da std, saber o que outro corpo devolve) **desiste**, e a união o
checa na sua vez. A desistência depende só do que estava congelado, então são sempre os mesmos corpos.
`MODAL3_JOBS_WHY=1` diz a linha de cada uma. Em `examples` e nos programas de teste são 272, e 145
delas são para relatar um erro.

Perguntar ao grafo de chamadas o que outra função pode fazer também é desistir (`fx_close`): o grafo
de uma obra só tem o corpo dela. Sem isso, `b, f := add(1, 2)` era tido como capaz de falhar.

### Obras que criam obras

A especialização de uma função é uma obra que nasce dentro de outra. As criadas numa rodada são as
obras da rodada seguinte, até não nascer nenhuma. É a árvore do HVM em ondas, sem fila compartilhada: a
ordem da próxima rodada é a ordem em que a união adotou.

- A chave de uma especialização é a função, os tipos, os tamanhos e as funções dadas. Duas obras que
  pedem a mesma criam duas, e a união fica com a do corpo que vem antes.
- Tipos e especializações se citam (`[3]u16` só existe num corpo; uma função feita por tipo pode ser o
  tipo de um valor), então a união junta os dois na ordem em que nasceram.
- A árvore de uma função genérica é de todas as especializações dela. Quem checa uma e precisa
  escrever na árvore desiste. Num corpo comum a escrita vai para um diário, que a desistência desfaz.

### Obras que esperam

Ler um arquivo é esperar o disco, e uma obra comum que espera prende um núcleo. Para isso há as tarefas
verdes (`src/tear/green.c`): cada uma tem a sua pilha, e quem espera dá lugar a outra. Na v3 elas leem e
analisam os arquivos adiante; a declaração continua na ordem dos `import`.

### O que é de cada um fica perto dele

As capturas de um literal eram achadas relendo a lista de todas as capturas do programa. Com 6.000
literais isso era metade do tempo do rebaixamento. Agora cada literal tem a corrente das suas, e o
rebaixamento caiu de 102 para cerca de 55 ms (1 operário, o menor de várias medidas).

## Como se prova

- `src/v3/tests/jobs_diff.sh REF`: o C gerado e o contrato (`--sig`) são iguais aos de um binário de referência com 1 operário,
  com 4 e com 4 em ordem sorteada (`TEAR_JITTER`).
- `src/v3/tests/jobs/`: programas em que a v3 só é comparada consigo mesma (o C que a v2 gera para eles não compila).
- `TEAR_FREEZE=1`: a memória compartilhada fica só de leitura durante a rodada. Quem escreve onde não
  deve para na linha do erro.
- ThreadSanitizer com ordem sorteada. Ele não entende o `longjmp` da desistência e aborta: para o
  teste, compile com um `setjmp.h` que use `__builtin_setjmp` e `__builtin_longjmp`. Uma corrida plantada de propósito foi vista em 34 de 40
  programas, então o detector enxerga, mas não tudo. As duas provas se completam: ele achou o texto
  estático de `fn_name`; a memória congelada achou uma escrita na árvore que ele não viu.

## Processador

`src/tear/tools/cpu.c` lê os contadores do processador (`cpu -n 9 CMD` para totais, `cpu -e misses CMD`
por função). No perfil da v3, falta de cache custa muito mais que falta de página, e esta mais que
desvio mal previsto. O que saiu disso:

- fatos de um nó achados pela posição do nó, sem hash, e guardados na ordem em que são lidos;
- busca da linha de um erro sem desvio que dependa do dado;
- nome procurado com hash, tamanho e posição na própria entrada (antes, quatro ponteiros em cadeia);
- um resumo por função no lugar de seis leituras do código inteiro;
- cada operário escreve em memória e linhas de cache próprias;
- especialização achada por tabela, e não relendo a lista inteira (era 55% das faltas de cache de um
  programa com muitas);
- plano de pilha numa passada só, de quem é chamado para quem chama. Antes relia todas as chamadas a
  cada nível de profundidade, o que é quadrático numa cadeia.

## Medidas

22/12/2026, Ryzen 3 3200G (4 núcleos), `--emit-c` de um programa de 54.001 funções, mediana de 11
execuções intercaladas. A saída é a mesma em todas.

| | 1 operário | 2 | 3 | 4 | memória |
|---|---|---|---|---|---|
| v3 em série, só com as buscas corrigidas (`dafb42f`) | 783 ms | | | | 382 MB |
| alcance, rebaixamento e escrita em obras (`430ec0f`) | 584 ms | | | 344 ms | 160 MB |
| mais a checagem em obras (`2d3f69d`) | 608 ms | 384 ms | 347 ms | 302 ms | 178 MB |

A checagem em obras custa cerca de 4% com um operário e ganha cerca de 12% com quatro. Nesse programa nenhum
corpo desiste, então é o melhor caso.

### Especializações e cadeias

Com 1 operário, contado pelo processador (mediana de 7; não depende da carga da máquina), antes
(`a9ed0fa`) e depois:

| programa | ciclos | instruções | faltas de cache |
|---|---|---|---|
| `specs`: 20.141 corpos, 4.000 especializações | 760 → 617 M | 1.248 → 945 M | 11,9 → 2,6 M |
| `chain20k`: 20 mil funções em cadeia | 1.145 → 616 M | 3.192 → 1.181 M | 2,3 → 1,1 M |
| `reached`: 54.001 funções comuns | 1.989 → 1.958 M | 2.889 → 2.811 M | 7,3 → 6,8 M |

Tempo com 4 operários, o menor de 11 (a máquina tinha outra carga, então as medianas não servem):
`specs` de 203 para 120 ms, `chain20k` de 247 para 119 ms. Em `specs`, os 20.000 corpos que desistiam
são zero.

### GPU

`experiments/tear/gpu.c`: o mesmo cálculo no processador e na GPU integrada (Vega 8), com o mesmo
resultado bit a bit. Tempo em ms, com as cópias de ida e volta na conta da GPU:

| elementos | passos por elemento | 1 núcleo | 4 núcleos | GPU com cópias |
|---|---|---|---|---|
| 65.536 | 256 | 4,3 | 1,7 | 2,2 |
| 1.048.576 | 16 | 4,1 | 1,4 | 3,7 |
| 1.048.576 | 256 | 68,4 | 23,8 | 25,3 |
| 4.194.304 | 16 | 16,5 | 7,3 | 12,4 |
| 4.194.304 | 256 | 319,6 | 83,0 | 76,4 |

Só no maior caso a GPU ganha dos 4 núcleos, por 8%. E é um cálculo uniforme, sem desvios nem
ponteiros, o contrário do trabalho de um compilador: nesta máquina não há ganho a buscar aí.

## O que falta

- **A ligação dos módulos** continua em série.
- **Em `reached`, com 4 operários, cerca de um quarto do tempo ainda é em série**, e mais da metade
  dele é ler o arquivo. O grafo de chamadas e o plano de pilha são em série, mas somam 3 ms.
- **Funções literais, uniões de resultado e structs de funções de tipo**: podem seguir a regra 4, como as
  especializações.
- **O alcance escala mal** (de 47 para cerca de 30 ms com 4): cada nível do grafo é uma rodada.

## O que outros fazem

Lido em 22/12/2026, para saber o que é nosso e o que não é.

- **Vx** ([arXiv 2611.32217](https://arxiv.org/html/2611.32217), §2.2, §4.9) é o mais parecido: checa os
  corpos em paralelo sobre uma tabela congelada, sem trava, com união em ordem fixa e os mesmos bytes.
  Relata de 3,9 a 5,9 vezes em 48 núcleos. **Congelar e unir em ordem não é novidade do Tear.** A
  diferença: lá o modo é opcional, e o texto diz que a checagem das declarações, a união das
  especializações e o back-end são em série. Aqui o rebaixamento e a escrita do C também são obras.
- **rustc** ([objetivos de 2026](https://rust-lang.github.io/rust-project-goals/2026/parallel-front-end.html),
  [guia](https://rustc-dev-guide.rust-lang.org/parallel-rustc.html)): consultas sob demanda, em que uma
  thread espera a que já faz a mesma pergunta. Teve impasses e ainda trata diferenças entre o modo
  paralelo e o em série. É o preço de esperar no meio de uma obra; aqui ela desiste.
- **LVars** ([POPL 2014](https://www.cl.cam.ac.uk/~nk480/lvish-popl.pdf)): memória compartilhada que só
  cresce, com resultado que não depende da ordem. É a base teórica para, um dia, uma obra ver o que
  outra criou na mesma rodada. A regra 4 chega ao mesmo resultado sem escrever em nada compartilhado,
  ao custo de criar repetido.

## Proposto, à espera do dono

- **Guardar o resultado de uma obra.** Uma obra só lê o que está congelado e devolve um registro. Se ele
  for guardado com o que ela leu, recompilar é repetir só as obras cujo lido mudou, e a união não
  muda. Junta o cache incremental do estudo ao motor, mas muda o mecanismo dele.
- **As ondas no motor.** Alcance e especializações fazem as suas rodadas à mão. Uma chamada do Tear
  («obras que criam obras») serviria aos dois.

- Usar o Tear como executor do garfo da linguagem. O estudo (G5) desenha green threads com um
  operário e uma ponte na std. É outro mecanismo, então não foi começado.
