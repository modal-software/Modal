# Tear: o motor de obras

Tear é uma biblioteca separada (`src/tear`), sem nada do Modal. A v3 é hóspede: entrega obras e
recebe o resultado. `make tear` falha se um arquivo de `src/tear` incluir algo de fora da pasta, então
a separação é conferida por comando, e a pasta pode virar outro repositório quando o dono quiser.

## As três formas de trabalho

| Forma | Quando serve | Espera? | Unidade na v3 |
|---|---|---|---|
| **Rodada** (`tear_run`) | as obras são conhecidas antes de começar | nunca | um corpo, uma especialização |
| **Obras que acham obras** (`tear_grow`) | uma obra leva a outras, e o total só se sabe no fim | nunca | uma função |
| **Tarefas verdes** (`tear_green`) | o trabalho depende do que ainda não chegou, ou do disco | sim, sem parar o núcleo | um arquivo, um pedaço de arquivo |

### Regras das duas primeiras

1. **Uma obra escreve só no que é dela.** Uma faixa de obras `[a, b)` tem um dono só. Dividir é
   trocar `[a, b)` por `[a, k)` e `[k, b)`: é o valor linear do Par, usado uma vez. Gravar o mesmo valor
   também é escrever: `x += 0` lê e grava, e apaga o que outro escreveu no meio.
2. **O que é de todos fica congelado durante a rodada.** Nenhuma obra espera outra, então não há trava.
3. **Número que depende da ordem é dado depois, na ordem das obras.** Durante a rodada cada obra usa
   números próprios. A união traduz.
4. **O que uma obra cria é dela até a união.** Um tipo, uma especialização, um fato sobre uma
   declaração: a obra cria o seu e usa. A união, na ordem das obras, adota o que é novo e troca o que já
   existia pelo que ficou.
5. **Uma obra começa sem nada da anterior.** Quais obras um operário faz, e em que ordem, muda a cada
   execução. O que ele guarda entre duas só pode ser memória a reusar, nunca um valor, nem quando a
   anterior parou no meio.
6. **Uma obra não pergunta o que depende das outras: anota a pergunta.** Quem responde é a etapa
   seguinte, uma vez, com tudo pronto. Perguntar no meio custa caro e dá uma resposta que muda com a ordem.

Duas obras podem querer a mesma coisa. Há dois jeitos, e a v3 usa os dois:

- **Marcar primeiro.** Quem marca antes numa tabela acrescenta a obra, e ela roda uma vez só. Serve
  quando a coisa já tem nome antes da rodada: uma função alcançada é o seu símbolo.
- **Criar repetido.** Cada uma cria a sua, e a união fica com a da obra que vem antes. Serve quando o
  nome nasce na própria obra: um tipo, uma especialização.

### Regras das tarefas verdes

Uma tarefa tem pilha própria. Se precisa de algo que ainda não existe, dorme, e o seu operário
continua com outra. A chamada que pode bloquear (ler do disco) é feita por uma thread à parte.

1. **O que uma tarefa entrega é uma célula**: escrita uma vez, depois só lida.
2. **Uma tarefa termina no operário em que começou.** A memória dele é a mesma antes e depois da espera.
3. **A ordem é de quem precisa dela.** A primeira tarefa faz o trabalho em ordem: dá os números e diz
   os erros. As outras vão na frente dela.
4. **O que é feito adiante é palpite.** Quem pede confere. Se o arquivo tem erro ou o palpite falhou, a
   tarefa em ordem faz de novo, sozinha, e o erro sai uma vez e no lugar certo.

`tear_spawn` cria o que alguém espera. `tear_ahead` cria o que só vai na frente: começa depois, e é o
único que pode ser jogado fora quando o trabalho em ordem acaba.

Consequência das regras: a saída tem os mesmos bytes com qualquer número de operários e em qualquer
ordem.

## O grafo da v3

```mermaid
flowchart LR
    subgraph F["Frente: tarefas verdes"]
        ler["ler um arquivo"] --> varrer["varrer e analisar<br/>(arquivo grande: em pedaços)"]
        varrer --> declarar["declarar<br/>(arquivo grande: em partes)"]
        varrer -. "imports achados" .-> ler
        declarar --> ligar["ligar em ordem<br/>EM SÉRIE"]
    end
    subgraph M["Meio: rodadas"]
        corpos["checar cada corpo"] --> uniao["dar números aos que terminaram<br/>EM SÉRIE"]
        uniao --> sozinhos["checar os que desistiram<br/>EM SÉRIE"]
        sozinhos -. "especializações criadas" .-> corpos
        sozinhos --> respostas["fechar o grafo de chamadas<br/>e responder o que os corpos anotaram<br/>EM SÉRIE"]
    end
    subgraph B["Fundo: obras que acham obras, e rodada"]
        alcance["alcançar uma função<br/>e rebaixá-la"] -. "funções achadas" .-> alcance
        alcance --> numerar["numerar<br/>EM SÉRIE"]
        numerar --> grafo["grafo de chamadas e pilha<br/>quase todo EM SÉRIE"]
        grafo --> escrever["escrever o C de cada função"]
    end
    ligar ==> corpos
    respostas ==> alcance
```

Cada caixa EM SÉRIE e cada seta grossa é uma parede: todos os núcleos esperam por ela. Dentro da frente
não há parede entre arquivos: um pode estar sendo declarado enquanto outro ainda é lido. Dentro do fundo
não há mais parede entre alcançar e rebaixar.

## O que já é obra na v3

| Etapa | Obra | O que é da obra | União, em série |
|---|---|---|---|
| Leitura e análise | tarefa: um arquivo | texto, tokens, árvore | número do arquivo, na ordem dos imports |
| Arquivo grande | tarefa: um pedaço | seus tokens, suas declarações, os símbolos delas | lugar dos tokens, conferência do corte, primeiro número de cada pedaço |
| Declaração | tarefa: um arquivo | seus símbolos e seu escopo | o domínio do módulo |
| Declaração de um arquivo grande | tarefa: uma parte da tabela de nomes | os nomes dessa parte, os métodos das structs dela | métodos do próprio módulo, conferência das cláusulas |
| Ordem dos que desistiram | uma declaração | a lista do que ela chama | percurso em profundidade |
| Função feita por tipo? | uma função | a resposta no símbolo dela | as que são, uma a uma |
| Checagem | um corpo, e depois o corpo de uma especialização | fatos dos seus nós, tipos, chamadas, escritas, views | números de função, tipo e cadeia |
| Alcance e rebaixamento | uma função | o que ela chama, MIR, textos, variáveis, mensagens | numeração por distância a `main`, posições no programa |
| Escrita do C | uma função, um bloco de tabela | o seu pedaço de texto | gravar os pedaços em ordem |
| Código de máquina (`--run`) | uma função | os seus bytes e as chamadas a preencher | somar os tamanhos; copiar e preencher é outra rodada |

Um corpo que precisa do que só um pode fazer (relatar um erro, criar uma função literal ou a struct de
uma função de tipo, carregar um arquivo da std, saber o que outro corpo devolve) **desiste**. A união junta
primeiro todos os que terminaram, na ordem do arquivo, e depois checa os que desistiram, um a um. A
desistência depende só do que estava congelado, então são sempre os mesmos corpos.
`MODAL3_JOBS_WHY=1` diz a linha de cada uma. Em `examples` e nos programas de teste são 263 de 2.273
corpos (12%): 146 para relatar um erro, 43 para criar uma função literal, 27 uma união de resultado e
18 a struct de uma função de tipo.

**Só quem desistiu precisa de ordem**, porque só ele pergunta o que os outros fazem. Se dois ou mais
desistem no mesmo arquivo, cada um vem depois dos que chama. Achar essa ordem é ler as chamadas do
arquivo inteiro, e custava 6,4 dos 160 ms mesmo quando ninguém desistia. Duas consequências:

- Com `--sig` e `--audit` a ordem das chamadas vale para todos os corpos: o que eles criam é listado na
  ordem em que nasce, e a v2 lista nessa.
- Entre funções que se chamam em círculo, quem desistiu conhece mais tipos de resultado do que antes. Em
  2.100 programas sorteados com círculos, os que a v2 e a v3 aceitavam deram o mesmo C.

### Perguntas ao grafo de chamadas

`x, e := f()` pergunta duas coisas: `e` pode vir diferente de nil? E, se ninguém lê `e`, a função que chama
pode parar o programa? As duas dependem de tudo o que `f` alcança. O corpo anota a pergunta (`fx_nil`), e
`fx_finish` fecha o grafo uma vez, depois do último corpo, e responde a todas. A segunda vira um sinal na
chamada: se algo volta de `f`, quem chama ganha `panic.unhandled`, e o fecho leva isso adiante como
qualquer outro pânico.

Antes a resposta saía no meio da checagem, como na v2. Eram quatro defeitos com a mesma causa:

- **Custo.** Cada pergunta fechava o grafo inteiro de novo: tempo e memória cresciam com o quadrado do
  programa, e um com 8.000 funções que tratam o erro de outra não compilava.
- **Aviso que faltava.** Se `f` usa uma função feita por tipo, que só é checada no fim, «sempre nil» não
  saía, e a função que chama ficava com um `panic.unhandled` que nunca acontece.
- **Aviso falso.** Uma função literal pergunta por `g`, e `g` chama a função de fora, que ainda não foi
  checada até a divisão dela: «`g` não falha nem entra em pânico». A v2 tem este também.
- **Corpos largados.** Quem perguntava desistia e era feito de novo, em série.

Os avisos agora saem depois dos erros dos corpos, junto com os de `if e { … }`, que já eram respondidos
no fim.

### Arquivo grande em pedaços

Um arquivo de 128 KB ou mais é cortado a cada 64 KB, mais ou menos, em linhas que começam com um nome.
Uma linha assim pode estar dentro de um comentário, de um texto ou de um corpo, então o corte é um
palpite. Ele está certo se cada pedaço termina exatamente onde o seguinte começa, sem nada aberto e
sem erro. Se um falha, o arquivo inteiro é feito como antes. Em código comum quase nenhum corte
falha: 859 de 878 arquivos deram certo mesmo com pedaços de 32 bytes.

### Nomes em partes

Declarar é pôr cada nome numa tabela e ver se já estava lá. A tabela é cortada em 16 partes pelo começo
do hash do nome, e cada parte é de uma tarefa só. Dois nomes iguais caem sempre na mesma parte.

- O símbolo é feito junto com a árvore, pela tarefa do pedaço: isso não pergunta nada a ninguém e é a
  maior parte do trabalho.
- Cada parte percorre os pedaços na ordem do arquivo. Então, de duas definições do mesmo nome, a primeira
  é a mesma de sempre, e as sobrecargas e cláusulas ficam na ordem em que foram escritas.
- Um método escrito fora da struct vai para a parte da struct, não para a do nome dele.
- Se há algo a dizer (erro ou aviso), ou um caso raro (`self: <módulo>` com o nome de outra função,
  método de `type.each`), o arquivo é declarado de novo em ordem. A mensagem sai de um lugar só.

Isso tirou cerca de 7,5 dos 156 ms do arquivo grande com 4 operários. Com 1 operário nada muda: o arquivo
não é cortado.

### Lotes no rebaixamento

As funções vão em lotes de 16: primeiro se anda por todas, depois se rebaixam todas. Uma de cada vez
trocava o código e os dados do cache a cada passo, e custava 3,5% com 1 operário.

### Especializações em rodadas

A especialização de uma função é uma obra que nasce dentro de outra. As criadas numa rodada são as
obras da rodada seguinte, até não nascer nenhuma. É a árvore do HVM em ondas, sem fila compartilhada: a
ordem da próxima rodada é a ordem em que a união adotou.

- A chave de uma especialização é a função, os tipos, os tamanhos e as funções dadas. Duas obras que
  pedem a mesma criam duas, e a união fica com a do corpo que vem antes.
- Tipos e especializações se citam (`[3]u16` só existe num corpo; uma função feita por tipo pode ser o
  tipo de um valor), então a união junta os dois na ordem em que nasceram.
- A árvore de uma função genérica é de todas as especializações dela. Quem checa uma e precisa
  escrever na árvore desiste. Num corpo comum a escrita vai para um diário, que a desistência desfaz.

### O que é de cada um fica perto dele

As capturas de um literal eram achadas relendo a lista de todas as capturas do programa. Com 6.000
literais isso era metade do tempo do rebaixamento. Agora cada literal tem a corrente das suas, e o
rebaixamento caiu de 102 para cerca de 55 ms (1 operário, o menor de várias medidas).

## Como se prova

- `src/v3/tests/jobs_diff.sh REF`: o C gerado e o contrato (`--sig`) são iguais aos de um binário de
  referência com 1 operário, com 4 e com 4 em ordem sorteada.
- `src/v3/tests/jobs/`: programas em que a v3 só é comparada consigo mesma (o C que a v2 gera para eles
  não compila).
- `TEAR_JITTER=N`: sorteia a ordem das obras e das tarefas, e corta **todo** arquivo em pedaços de 16 a
  512 bytes.
- `src/v3/tests/cut_diff.py REF`: arquivos feitos para enganar o corte, com código válido dentro de
  comentários e textos, linhas que continuam na seguinte e coisas que nunca fecham.
- `src/v3/tests/names_diff.py REF`: arquivos de declarações sorteadas em qualquer ordem, metade com algo
  errado: nomes repetidos, cláusulas fora de ordem, métodos de tipos que não são do arquivo. Dezessete
  falhas plantadas: doze ele vê; uma só faz o arquivo ser declarado em ordem; as outras quatro mudam
  números e ordem que quase nunca chegam à saída. Para essas, um binário de teste declarou cada arquivo das duas
  formas e comparou símbolo por símbolo. Foi ele que achou o `x += 0` da regra 1, em 1 de 150 execuções.
- `src/v3/tests/calls_diff.py REF`: programas sorteados com muitas funções de tipos diferentes, em vários
  arquivos, que se chamam umas às outras. Existe porque um defeito da regra 5 passou por todos os outros
  testes: o `out` de uma função ficava para a seguinte do mesmo lote, e o programa podia sair com uma
  função a mais, conforme a ordem. Os programas do repositório são pequenos demais para um lote misturar
  funções tão diferentes. Este vê o defeito em 6 de 300 programas.
- `src/v3/tests/errors_diff.py`: o que pode voltar de cada função, contra um modelo escrito em Python. A
  v2 não serve de juiz sozinha, porque a resposta dela muda com a ordem; ela só é ouvida nos programas sem
  recursão, sem função feita por tipo e de um arquivo só. São sorteados arquivos que se importam em
  círculo, recursões, saltos, literais e erros que ninguém lê. A versão anterior erra em 177 de 300
  programas. Catorze falhas plantadas, dez vistas; das outras, três só importam em programa com erro, e a
  última é a guarda que cala os corpos da std. Além disso, um binário de teste refez cada fecho por força
  bruta: 1.628 fechos, 36.467 funções, todos iguais.
- **Falhas plantadas.** Doze no corte: as oito que mudam a saída são vistas por um dos dois testes acima, e
  as outras quatro só fazem o arquivo ser refeito inteiro. No motor, `make tear` vê todas as plantadas em
  `grow.c` e em `tear_drop`, menos uma, que é corrida e quem vê é o ThreadSanitizer.
- `TEAR_FREEZE=1`: a memória compartilhada fica só de leitura durante a rodada. Quem escreve onde não
  deve para na linha do erro.
- **AddressSanitizer e UBSan** com 4 operários e ordem sorteada, em todos os programas.
- **ThreadSanitizer** com ordem sorteada; o motor avisa a ele cada troca de pilha. Ele não entende o
  `longjmp` da desistência e aborta: para o teste, compile com um `setjmp.h` que use `__builtin_setjmp` e
  `__builtin_longjmp`. Uma corrida plantada na checagem foi vista em 34 de 40 programas, então ele enxerga,
  mas não tudo. As duas provas se completam: ele achou o texto estático de `fn_name`; a memória congelada
  achou uma escrita na árvore que ele não viu.

`MODAL3_JOBS_STATS=1` diz quantos arquivos foram aproveitados, refeitos, feitos em pedaços e cortados à
toa. `MODAL3_PTIME=1` diz, para cada etapa, o tempo, quantos núcleos trabalharam em média, quanto tempo um
trabalhou sozinho, e o que o motor fez nela: obras, obras que mudaram de operário, tarefas verdes, esperas e
bloqueios. `src/v3/tools/control.py ARQUIVO...` junta isso numa tabela, com o melhor de várias rodadas. O motor
só mede quando pedem (`tear_watch`); sem isso, são 0,02% de instruções a mais.

- `src/v3/tests/cut_run_diff.sh`: um programa rodado pelo corte dá a mesma saída, o mesmo erro e o mesmo status
  que pelo compilador C, com 1 e 4 operários e em duas ordens sorteadas.
  Ele compara backends do mesmo binário: um erro nos dois lados só aparece em `jobs_diff.sh REF`.
- `src/v3/tests/facts_diff.py`: o que a obra de uma função dá não muda quando a edição é em outro lugar.
- `src/v3/tests/keys_diff.py`: a mesma chave do que a obra leu dá o mesmo resultado, em edições sorteadas de todos
  os programas (`-n` quantas, `-s` a semente, `-v` mostra o que só a checagem leu).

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
  cada nível de profundidade, o que é quadrático numa cadeia;
- **memória nunca tocada custa mais que o que se escreve nela.** O sistema zera cada página no primeiro
  uso, e vários núcleos zerando a mesma página de 2 MB não andam mais rápido que um. Os pedaços de um
  arquivo só renderam quando cada operário passou a reusar um rascunho só dele;
- um teste a mais num caminho muito usado pode custar caro sem parecer: `if (n)` em cada pedaço de texto
  escrito deu 440 mil desvios errados.

## Medidas

22/12/2026, Ryzen 3 3200G (4 núcleos), `--emit-c`, tempo total do processo em ms. As versões rodam em
turnos e fica o menor tempo de cada uma, porque os outros programas da máquina só somam. A saída é a
mesma em todas. O motor e as especializações foram feitos em duas branches, medidas também em separado.

| Programa | Operários | Antes (`a9ed0fa`) | Só o motor (`ac21ff1`) | Só especializações e pilha (`e06a522`) | Juntos |
|---|---|---|---|---|---|
| um arquivo de 3,4 MB, 54.001 funções | 4 | 193 | 160 | 192 | 157 |
| | 1 | 459 | 456 | 461 | 461 |
| 600 módulos | 4 | 170 | 122 | 127 | 125 |
| `specs`: 20.141 corpos, 4.000 especializações | 4 | 173 | 168 | 87 | 77 |
| | 1 | 195 | 195 | 160 | 161 |
| `chain20k`: 20 mil funções em cadeia | 4 | 208 | 236 | 70 | 55 |
| | 1 | 268 | 272 | 138 | 135 |

- Os arquivos lidos adiante ajudam quem tem muitos arquivos. Os pedaços e o alcance junto com o
  rebaixamento ajudam quem tem um arquivo grande. Quase não se somam, porque são casos diferentes.
- Com 1 operário a diferença fica em 1%, que é o ruído desta medida.
- **A cadeia é o pior caso do alcance junto com o rebaixamento**: cada função só é achada pela anterior.
  Na primeira junção ela piorou de 70 para 104, com um operário só trabalhando. Duas coisas resolveram:
  o lote que recebeu poucas obras se completa com as que ele mesmo acha, e uma obra que vai demorar
  acorda os outros mesmo que tenha achado uma só (`tear_help`). O motor não acorda ninguém por uma obra
  só, porque não sabe se quem a achou já vai rodá-la.
- O disco estava em cache em todas as medidas. Com o disco frio não foi medido.

Antes disso, na mesma máquina e com o mesmo programa de 54.001 funções (mediana de 11, outra hora do
dia, não comparar com a tabela acima):

| | 1 operário | 2 | 3 | 4 | memória |
|---|---|---|---|---|---|
| v3 em série, só com as buscas corrigidas (`dafb42f`) | 783 | | | | 382 MB |
| alcance, rebaixamento e escrita em obras (`430ec0f`) | 584 | | | 344 | 160 MB |
| mais a checagem em obras (`2d3f69d`) | 608 | 384 | 347 | 302 | 178 MB |

### Especializações e cadeias

Com 1 operário, contado pelo processador (mediana de 7; não depende da carga da máquina), antes
(`a9ed0fa`) e depois:

| programa | ciclos | instruções | faltas de cache |
|---|---|---|---|
| `specs`: 20.141 corpos, 4.000 especializações | 760 → 617 M | 1.248 → 945 M | 11,9 → 2,6 M |
| `chain20k`: 20 mil funções em cadeia | 1.145 → 616 M | 3.192 → 1.181 M | 2,3 → 1,1 M |
| `reached`: 54.001 funções comuns | 1.989 → 1.958 M | 2.889 → 2.811 M | 7,3 → 6,8 M |

Em `specs`, os 20.000 corpos que desistiam são zero.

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

## Medido e não adotado

- **Uma função por vez** no alcance com rebaixamento, sem lotes: perdia 3,5% com 1 operário.
- **Pedir a memória antes** (prefetch) na numeração: de −0,2 a +0,5 ms, ruído.
- **Páginas de 4 KB** para a lista final de tokens: nenhum ganho no total.
- **Perguntar só à parte do grafo que a pergunta alcança**, guardando o que já é definitivo. O tempo deixa
  de ser quadrático, mas a resposta continua a depender da ordem, e quem pergunta continua a desistir: 22 ms
  em 4.000 funções, contra 13 com a pergunta anotada.
- **Segunda rodada para os corpos que perguntaram ao grafo**: 30,2 contra 34,7 ms no protótipo do estudo.
  Ninguém mais pergunta no meio.
- **União da checagem como soma e cópia**: 2,8 contra 3,8 ms com 4 operários, mas 5,7 contra 4,2 com 1
  (protótipo do estudo).
- **Numerar o rebaixamento pelo lugar da declaração**: 4,0 contra 4,2 ms na etapa com 4 operários, 7,7 contra
  6,4 com 1, e nada no total. Mudaria o C de todo programa.
- **Somar os registros do rebaixamento em partes**, com os mesmos números: 0,3 ms a menos com 4 operários,
  que não aparece no total. Vale medir de novo com mais núcleos.

## O que falta

Com 4 operários, dos 149 ms do arquivo grande cerca de 18 ainda são em série. É o piso: com mais núcleos
o tempo não desce abaixo disso. O estudo de como tirar cada um está em `docs/tear-study.md`, e o
desenho do compilador inteiro em volta do motor, em `docs/tear-arquitetura.md`.

| Em série | ms | O que fazer |
|---|---|---|
| numerar e dar lugar às funções | 2,6 | as duas formas medidas não compensam com 4 núcleos (acima) |
| números depois da checagem | 3,7 | fazer como soma e cópia foi medido e não compensa |
| adiantar corpos, std, ligar, lista dos corpos, ciclos do grafo, plano de pilha, resto | 11 | |

- **Funções literais, uniões de resultado e structs de funções de tipo** ainda fazem o corpo desistir.
  Podem seguir a regra 4, como as especializações.
- **Função de uma linha sem tipo escrito, chamada em círculo** (`b := (k: u64): a(k - 1)`, com `a` chamando
  `b`). O tipo do que ela devolve só existe depois de ela ser checada. Quem pergunta antes disso recebe
  «nada» na v2, que recusa o programa, e silêncio na v3, que aceita até devolver `u64` como `u8`. O que se
  aceita depende da ordem de checagem. Falta uma regra que não dependa: é semântica, decisão do dono.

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
- **Especializações sem rodadas.** Elas esperam a união de cada rodada porque os seus nomes são números
  dados nela. Com nomes tirados do conteúdo, podem ser obras que acham obras, como o alcance.
- **Usar o Tear como executor do garfo da linguagem.** O estudo (G5) desenha green threads com um
  operário e uma ponte na std. O motor agora tem tarefas verdes, mas com vários operários e em cima de
  pthreads: é outro mecanismo, então não foi começado.
