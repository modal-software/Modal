# Tear: o motor de obras

Tear é uma biblioteca separada (`src/tear`), sem nada do Modal. A v3 é hóspede: entrega obras e
recebe o resultado. `make tear` falha se um arquivo de `src/tear` incluir algo de fora da pasta, então
a separação é conferida por comando, e a pasta pode virar outro repositório quando o dono quiser.

## As três formas de trabalho

| Forma | Quando serve | Espera? | Unidade na v3 |
|---|---|---|---|
| **Rodada** (`tear_run`) | as obras são conhecidas antes de começar | nunca | um corpo, uma função |
| **Obras que acham obras** (`tear_grow`) | uma obra leva a outras, e o total só se sabe no fim | nunca | uma função |
| **Tarefas verdes** (`tear_green`) | o trabalho depende do que ainda não chegou, ou do disco | sim, sem parar o núcleo | um arquivo, um pedaço de arquivo |

### Regras das duas primeiras

1. **Uma obra escreve só no que é dela.** Uma faixa de obras `[a, b)` tem um dono só. Dividir é
   trocar `[a, b)` por `[a, k)` e `[k, b)`: é o valor linear do Par, usado uma vez.
2. **O que é de todos fica congelado durante a rodada.** Nenhuma obra espera outra, então não há trava.
3. **Número que depende da ordem é dado depois, na ordem das obras.** Durante a rodada cada obra usa
   números próprios. A união traduz.

Quando duas obras acham a mesma, quem marca primeiro numa tabela a acrescenta: ela roda uma vez só. A
numeração é feita no fim, andando a partir da primeira pelo que cada uma achou.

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
        varrer --> declarar["declarar"]
        varrer -. "imports achados" .-> ler
        declarar --> ligar["ligar em ordem<br/>EM SÉRIE"]
    end
    subgraph M["Meio: rodada"]
        ordem["ordem dos corpos<br/>EM SÉRIE no fim"] --> corpos["checar cada corpo"]
        corpos --> uniao["dar números<br/>EM SÉRIE"]
    end
    subgraph B["Fundo: obras que acham obras, e rodada"]
        alcance["alcançar uma função<br/>e rebaixá-la"] -. "funções achadas" .-> alcance
        alcance --> numerar["numerar<br/>EM SÉRIE"]
        numerar --> grafo["grafo de chamadas e pilha<br/>quase todo EM SÉRIE"]
        grafo --> escrever["escrever o C de cada função"]
    end
    ligar ==> ordem
    uniao ==> alcance
```

Cada caixa EM SÉRIE e cada seta grossa é uma parede: todos os núcleos esperam por ela. Dentro da frente
não há parede entre arquivos: um pode estar sendo declarado enquanto outro ainda é lido. Dentro do fundo
não há mais parede entre alcançar e rebaixar.

## O que já é obra na v3

| Etapa | Obra | O que é da obra | União, em série |
|---|---|---|---|
| Leitura e análise | tarefa: um arquivo | texto, tokens, árvore | número do arquivo, na ordem dos imports |
| Arquivo grande | tarefa: um pedaço | seus tokens, suas declarações | lugar dos tokens, conferência do corte |
| Declaração | tarefa: um arquivo | seus símbolos e seu escopo | o domínio do módulo |
| Ordem dos corpos | uma declaração | a lista do que ela chama | percurso em profundidade |
| Função feita por tipo? | uma função | a resposta no símbolo dela | as que são, uma a uma |
| Checagem | um corpo | fatos dos seus nós, tipos, chamadas, escritas, views | números de função, tipo e cadeia |
| Alcance e rebaixamento | uma função | o que ela chama, MIR, textos, variáveis, mensagens | numeração por distância a `main`, posições no programa |
| Escrita do C | uma função, um bloco de tabela | o seu pedaço de texto | gravar os pedaços em ordem |

Um corpo que precisa do que só um pode fazer (relatar um erro, criar uma função para um tipo,
carregar um arquivo da std, saber o que outro corpo devolve) **desiste**, e a união o checa na sua vez.
A desistência depende só do que estava congelado, então são sempre os mesmos corpos. Em `examples` e
nos programas de teste são cerca de 15% dos corpos (321 de 2.091).

Perguntar ao grafo de chamadas o que outra função pode fazer também é desistir (`fx_close`): o grafo
de uma obra só tem o corpo dela. Sem isso, `b, f := add(1, 2)` era tido como capaz de falhar.

### Arquivo grande em pedaços

Um arquivo de 128 KB ou mais é cortado a cada 64 KB, mais ou menos, em linhas que começam com um nome.
Uma linha assim pode estar dentro de um comentário, de um texto ou de um corpo, então o corte é um
palpite. Ele está certo se cada pedaço termina exatamente onde o seguinte começa, sem nada aberto e
sem erro. Se um falha, o arquivo inteiro é feito como antes. Em código comum quase nenhum corte
falha: 859 de 878 arquivos deram certo mesmo com pedaços de 32 bytes.

### Lotes no rebaixamento

As funções vão em lotes de 16: primeiro se anda por todas, depois se rebaixam todas. Uma de cada vez
trocava o código e os dados do cache a cada passo, e custava 3,5% com 1 operário.

## Como se prova

- `src/v3/tests/jobs_diff.sh REF`: o C gerado e o contrato (`--sig`) são iguais aos de um binário de
  referência com 1 operário, com 4 e com 4 em ordem sorteada.
- `TEAR_JITTER=N`: sorteia a ordem das obras e das tarefas, e corta **todo** arquivo em pedaços de 16 a
  512 bytes.
- `src/v3/tests/cut_diff.py REF`: arquivos feitos para enganar o corte, com código válido dentro de
  comentários e textos, linhas que continuam na seguinte e coisas que nunca fecham.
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
toa. `MODAL3_PTIME=1` diz o tempo de cada etapa.

## Processador

`src/tear/tools/cpu.c` lê os contadores do processador (`cpu -n 9 CMD` para totais, `cpu -e misses CMD`
por função). No perfil da v3, falta de cache custa muito mais que falta de página, e esta mais que
desvio mal previsto. O que saiu disso:

- fatos de um nó achados pela posição do nó, sem hash, e guardados na ordem em que são lidos;
- busca da linha de um erro sem desvio que dependa do dado;
- nome procurado com hash, tamanho e posição na própria entrada (antes, quatro ponteiros em cadeia);
- um resumo por função no lugar de seis leituras do código inteiro;
- cada operário escreve em memória e linhas de cache próprias;
- **memória nunca tocada custa mais que o que se escreve nela.** O sistema zera cada página no primeiro
  uso, e vários núcleos zerando a mesma página de 2 MB não andam mais rápido que um. Os pedaços de um
  arquivo só renderam quando cada operário passou a reusar um rascunho só dele;
- um teste a mais num caminho muito usado pode custar caro sem parecer: `if (n)` em cada pedaço de texto
  escrito deu 440 mil desvios errados.

## Medidas

22/12/2026, Ryzen 3 3200G (4 núcleos), `--emit-c`, tempo total do processo em ms. As versões rodam em
turnos e fica o menor tempo de cada uma, porque os outros programas da máquina só somam. A saída é a
mesma em todas.

**Um arquivo só, de 3,4 MB, com 54.001 funções** (143 execuções com 4 operários, 35 com 1 e com 2):

| | 1 operário | 2 | 4 |
|---|---|---|---|
| checagem, rebaixamento e escrita em obras (`a9ed0fa`) | 454 | 287 | 195 |
| mais arquivos lidos adiante (`14c9be6`) | 457 | 288 | 197 |
| mais alcance junto com rebaixamento, e arquivo em pedaços | 466 | 259 | 163 |

**600 módulos** (49 execuções):

| | 1 operário | 4 |
|---|---|---|
| checagem, rebaixamento e escrita em obras (`a9ed0fa`) | 353 | 171 |
| mais arquivos lidos adiante (`14c9be6`) | 352 | 125 |
| mais alcance junto com rebaixamento, e arquivo em pedaços | 359 | 124 |

- As tarefas verdes ajudam quem tem muitos arquivos (27% com 4 operários). Os pedaços e o alcance junto
  com o rebaixamento ajudam quem tem um arquivo grande (17%). Uma coisa quase não muda o caso da outra.
- **Com 1 operário fica 2% mais lento.** São 1,9% mais instruções para achar as funções numa tabela que
  todos podem usar, contra um milhão de faltas de cache a menos.
- O disco estava em cache em todas as medidas. Com o disco frio não foi medido.

Antes disso, na mesma máquina e com o mesmo programa de 54.001 funções (mediana de 11, outra hora do
dia, não comparar com as tabelas acima):

| | 1 operário | 2 | 3 | 4 | memória |
|---|---|---|---|---|---|
| v3 em série, só com as buscas corrigidas (`dafb42f`) | 783 | | | | 382 MB |
| alcance, rebaixamento e escrita em obras (`430ec0f`) | 584 | | | 344 | 160 MB |
| mais a checagem em obras (`2d3f69d`) | 608 | 384 | 347 | 302 | 178 MB |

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

## O que falta

Com 4 operários, dos 160 ms do arquivo grande cerca de 42 ainda são em série. É o piso: com mais núcleos
o tempo não desce abaixo disso.

| Em série | ms | O que fazer |
|---|---|---|
| grafo de chamadas e plano de pilha | 11 | as componentes do grafo em obras; o plano numa passada já existe em `claude/tear-nucleo` |
| declarar um arquivo grande | 9 | declarar por pedaço e unir os escopos |
| ordem dos corpos | 6,4 | não exigir ordem: um corpo espera, em tarefa verde, só o que usa |
| numerar e dar lugar | 4,0 | numerar enquanto as obras rodam |
| números depois da checagem | 3,0 | nomes pelo conteúdo, que não dependem de ordem |
| adiantar corpos, std, ler, ligar, resto | 8,5 | |

- **Muitas especializações**: cada corpo que cria uma função para um tipo desiste. `claude/tear-nucleo` faz
  essas em rodadas; as duas branches ainda não foram juntadas.

## Proposto, à espera do dono

- Usar o Tear como executor do garfo da linguagem. O estudo (G5) desenha green threads com um
  operário e uma ponte na std. O motor agora tem tarefas verdes, mas com vários operários e em cima de
  pthreads: é outro mecanismo, então não foi começado.
