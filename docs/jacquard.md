# Jacquard: a arquitetura da v4

Status: 30/12/2026. Do caminho (§9) existem J0, o juiz (`src/v4/tests`); J1, os strands e o keeper (`src/tear/work`); e
**J2, o núcleo do compilador novo** (`src/v4`, `make v4`): números, funções, laços e arrays, do texto ao executável. **J3, a
linguagem inteira, está começada** (337 de 785 programas do juiz; §9). **O resto é desenho.** Junta numa só as arquiteturas anteriores (Tear,
urdidura e trama, shuttle, gate) e acrescenta o que faltava: sinais, supervisão, prova e concorrência no programa. Cada
parte diz se já roda na v3, se roda num protótipo ou se é só desenho. As medidas são de um Ryzen 3 3200G, 4 núcleos,
Linux, e estão em [medidas.md](medidas.md). As decisões do dono estão em [decisoes.md](decisoes.md).

**A regra acima de todas, do dono (30/12):** *tudo o que já funciona na linguagem funciona na v4.* A arquitetura muda por
dentro. Um programa que hoje compila e roda continua compilando e rodando, com a mesma saída. Quem cobra é o juiz (J0): cada
recurso tem um programa que o usa, e a v4 só troca a v2 quando todos passarem.

O nome vem do tear em que cada fio é levantado sozinho, por um cartão. A biblioteca chama-se só **tear**.

## 1. Em uma página

> **Não há fases do programa. Há funções, cada uma com a sua vida.** Cada função é um fio (*strand*) com um dono só. Ela é
> lida para a frente uma vez, lida para trás uma vez, e sai pronta. O que ela promete aos outros fica num cartão (*card*).
> O que ela não sabe fica num buraco (*hole*), que alguém preenche. Quem vigia sabe refazer uma sem parar as outras.

Um compilador comum corta o trabalho pela **forma** do programa: árvore, forma do meio, máquina. Todas as funções esperam
juntas em cada parede. O Jacquard corta por duas perguntas:

1. **De que lado está a resposta?** No passado do corpo, no futuro dele, no laço, ou no programa inteiro (§3).
2. **De quem é o trabalho?** De um dono só, que pode falhar e ser refeito sem estragar o resto (§4).

**A ideia que amarra tudo:** o compilador e o programa que ele produz usam o mesmo modelo de trabalho.

| | Dentro do compilador | Dentro do programa Modal |
|---|---|---|
| unidade de trabalho | *strand*: uma função sendo compilada | *task*: uma função que espera |
| memória dela | a do operário, usada de novo a cada função | um quadro de tamanho fixo, que o programa reserva |
| aviso | *signal*: escrito uma vez, acorda quem parou | a mesma célula, escrita uma vez |
| falha | o *keeper* refaz só aquela função | `n, e := f()` recebe a falha, e o programa decide |
| o que promete | *card* | o mesmo card: efeitos, pilha, quadro, se espera |

O que o compilador precisa provar para rodar em paralelo sem trava é o que ele precisa provar sobre o seu programa.
Então a regra se escreve uma vez.

## 2. As palavras

São em inglês, iguais no código e aqui.

| Nome | O que é |
|---|---|
| **strand** | a vida de uma função no compilador, do texto aos bytes |
| **face** | o que os outros veem dela: nome, parâmetros, resultado |
| **forward** | a leitura do corpo do começo ao fim, que escreve a tape |
| **gate** | por onde toda linha da tape entra: dobra contas, acha repetição, copia função curta |
| **tape** | as linhas de uma função, 16 bytes cada. É a única forma entre o texto e o código |
| **backward** | a leitura da tape do fim ao começo, que escreve o código de máquina |
| **piece**, **hole** | os bytes de uma função, e os lugares deles que faltam preencher |
| **card** | o que a função diz de si: efeitos, posse, erros, pilha, quadro, o que perguntou |
| **closing** | quem lê todos os cards e responde o que depende do programa inteiro |
| **finish** | põe as pieces no lugar e preenche os holes: memória ou executável |
| **signal** | um estado que mudou, escrito uma vez |
| **keeper** | quem vigia os strands e refaz o que falhou |
| **claim**, **witness** | o que uma etapa afirma que preservou, e o programa pequeno que confere |
| **worker** | uma thread do compilador. Há uma por núcleo; strands há milhares |

## 3. A vida de um strand

```
 text ─► FACES ─► FORWARD ─► │gate│ ─► tape ─► BACKWARD ─► piece + holes ─► FINISH ─► memory, executable
                     │                            │                           ▲
                     └──────── card ──────────────┴────► CLOSING ─────────────┘
          KEEPER: watches every strand          WITNESS: checks what each step claims
```

Cada strand anda sozinho. Enquanto um já tem bytes, outro ainda está sendo lido.

### 3.1 De que lado está cada resposta

| A resposta está | Quem resolve | O que sai daí |
|---|---|---|
| **antes**, no corpo | forward, no gate | nome, tipo, conta entre constantes, conta repetida, índice já provado, função curta copiada, versão para argumento conhecido |
| **depois**, no corpo | backward | último uso, registradores, conta que ninguém usa, instruções que se juntam, chamada no fim que vira salto |
| **no laço** | na hora em que ele fecha | o que não muda sai dele; uma linha `KEEP` por valor que ele usa; lanes |
| **no programa inteiro** | closing, lendo só cards | erros possíveis, efeitos, posse, garfos, pilha, tamanho dos quadros |
| **só ao rodar** | duas versões prontas, escolhidas por teste | nunca um compilador dentro do programa |

Uma otimização nova tem de caber numa dessas linhas. Se não couber, é um passe, e um passe tem de provar que vale.

**Por que o código já sai otimizado.** Não existe uma versão ruim que depois se melhora. A linha que não precisa existir não
é escrita, e o que não é escrito não custa tempo, memória nem bytes. O array que só alimenta outro laço (*promise*) também não.

**O que isso já mediu.** O mesmo compilador escrito dos dois jeitos: com frente, meio e fundo ele leva de 1,31 a 1,49 vez o
tempo. O programa pronto sai com a **mesma** velocidade. A estrutura compra tempo de compilar e menos código, não um
programa mais rápido.

### 3.2 O que é igual e o que muda em relação à v3

| Peça | Hoje | Na v4 |
|---|---|---|
| faces, regras de tipos e posse, mensagens | v3 (`sema/`) | as mesmas respostas, perguntadas uma vez |
| árvore checada e rebaixamento | v3: 3,4 µs por função, o mais caro | **somem**: a forward escreve a tape direto |
| gate | v3 | o mesmo, recebendo linhas da forward e não da MIR |
| promise e lanes | protótipo | entram |
| backward | v3 (x86-64) | a mesma, e depois arm64 |
| finish: memória, arquivo guardado, ELF | v3 | o mesmo |
| closing | v3, espalhado em vários arquivos | um mecanismo só |
| strand, signal, keeper | prontos em `src/tear/work`, sem linguagem nenhuma (J1) | os mesmos |
| claim, witness, quadros | não existem | novos |

## 4. Quem trabalha

### 4.1 Os estados

```
born ─► faced ─► taped ─► cut ─► closed ─► placed
           └─► parked (the disk)        any ─► failed ─► redone, by the plain route
```

Cada strand tem uma palavra de estado, só dele. Mudar de estado é o **signal**: uma escrita, uma vez, na ordem certa. Quem
quer saber de um strand lê a palavra. Milhares de strands cabem assim sem milhares de mensagens.

- **Quem pergunta responde.** Um strand que precisa de algo que ainda não há (a tape de uma função curta, uma conta da
  compilação, um tipo deduzido) calcula ele mesmo, na memória dele, e publica. Se dois fizerem ao mesmo tempo, fazem igual,
  e fica o primeiro. **Um strand nunca espera outro**, então não há como travar. O preço é, às vezes, uma conta feita duas
  vezes. O protótipo já copia funções curtas assim.
- **O círculo aparece na própria cadeia de perguntas** de quem perguntou, e a mensagem é a mesma em qualquer ordem: ela
  começa sempre pelo primeiro do círculo na ordem do texto.
- **Uma cadeia de perguntas pode ter qualquer tamanho.** Passou de 48, o strand anota a cadeia, larga a pilha e recomeça
  pelo fim dela. Custa no máximo fazer cada etapa duas vezes.
- **Só se espera o disco** (*parked*). Aí o worker pega outro strand, e o signal devolve o que parou à fila. A etapa que
  parou recomeça do zero, então ninguém guarda pilha enquanto espera.
- **A fila é de cada worker**, e quem fica sem trabalho toma metade da de outro. É o motor que já existe em `src/tear`.
- **O signal diz que algo está pronto, nunca quem chegou primeiro.** Por isso os bytes não mudam com o número de workers.

**Onde os signals não entram.** A minha primeira ideia era fechar o programa inteiro com eles, cada função avisando quem a
chama. Medi ([signals.c](../experiments/jacquard/signals.c)): em 54 mil funções, uma leitura só por um worker leva de 0,7 a
1,0 ms. Com signals leva de 1,0 a 1,9, e com 4 workers no melhor caso empata. O closing fica como uma leitura só, no fim. O
signal serve para dizer o estado, acordar quem esperava o disco e avisar o keeper, não para fazer conta.

**A ordem dos erros.** Um erro sai assim que tudo o que vem antes dele no texto foi conferido. Sai cedo, como o dono pediu
(R73), e sai na mesma ordem com qualquer número de workers. Quem sabe até onde já se conferiu é o signal. Os erros que
dependem do programa inteiro saem no fim, do closing.

### 4.2 O keeper: a supervisão

É o que o Erlang/OTP ensina: não tentar evitar toda falha, e sim saber recomeçar uma parte num estado conhecido. Um
strand pode ser refeito porque **só escreve na memória dele até a hora de publicar**, e publica tudo de uma vez.

| O que falhou | O que o keeper faz |
|---|---|
| uma conferência interna ou uma prova | joga fora aquele strand, refaz pela **rota simples** (sem gate, sem registrador entre linhas), diz o nome da função e segue |
| um acesso proibido à memória | a memória do processo deixa de ser confiável: recomeça a compilação, com aquela função na rota simples |
| a mesma função outra vez | para, com o relatório |
| qualquer uma, num build de distribuição | para sempre. Nada refeito é entregue |
| um strand que não termina | o limite é em **linhas e voltas**, nunca em tempo: a mesma resposta em toda máquina |

**Quem pergunta é quem vigia.** Se uma etapa morre também na rota simples, quem perguntou por ela falha junto, e tenta a
rota simples dele, que pode não precisar dela. É assim que a falha de uma cópia especializada sobe para o corpo que a pediu. O
desenho falava em três níveis fixos (programa, arquivo, corpo); a cadeia de perguntas faz o mesmo sem níveis.

**O acesso proibido** recomeça o processo no mesmo lugar (`execve`), com aquela etapa na rota simples desde o começo. O que já
foi dito na tela não se repete. São no máximo 8 recomeços; depois disso, o processo morre e diz onde. Só no Linux.

O relatório diz a função, a etapa, a afirmação que falhou e o comando que repete. Ele sai na mensagem, e vai para um arquivo
quando você der o nome dele.

O keeper existe desde J1. A rota simples de cada etapa chega com a etapa; na v3 ela é opção de teste (`--no-fold` e
`MODAL3_CUT_PLAIN=1`).

### 4.3 As regras do motor

1. Um strand escreve só no que é dele.
2. O que é de todos está congelado enquanto alguém lê.
3. Número que depende da ordem é dado no fim, na ordem do texto.
4. O que um strand cria é dele até publicar.
5. Um strand começa sem nada do anterior.
6. O que ele leu dos outros fica anotado. É isso que a edição usa para saber quem refazer.

## 5. A prova

O compilador prova duas coisas diferentes: que **ele** não errou, e o que dá para garantir sobre o **seu programa**.

### 5.1 Sobre ele mesmo

Cada etapa deixa *claims* desde o primeiro dia (J2), e o *witness* confere (J5). O witness é pequeno, escrito à parte e não usa o código que confere.

| Afirmação | De quem | Como o witness confere |
|---|---|---|
| esta conta deu este número | gate | refaz pela linha da tabela |
| esta linha é igual àquela, e nada escreveu no meio | gate | relê o trecho |
| este índice cabe | gate | acha a comparação que prova |
| estes bytes fazem o que a tape diz | backward | lê os bytes com um leitor próprio e segue os valores, bloco a bloco. No laço, usa as linhas `KEEP` |
| todo salto cai numa instrução, a pilha volta ao lugar, todo hole está preenchido | finish | uma leitura |

| Quando | O que roda |
|---|---|
| **sempre**, com teto de 5% do tempo | as conferências de uma leitura em toda função; e a prova inteira numa amostra **escolhida pelo conteúdo** da função, a mesma em toda máquina |
| **`--prove`** | a prova inteira em toda função, em lotes, soltando a memória de cada lote |
| **distribuição** | a prova inteira, e só entrega se tudo passou |

O que isto **não** prova: que a forward entendeu o texto certo. Para isso há a v2 como juiz, programa por programa, e o
interpretador da tape como segunda opinião. O custo de tudo isto ainda não foi medido, e a etapa J5 (§9) existe para isso.

### 5.2 Sobre o seu programa

O compilador já prova tipos, posse, lado de união tratado, garfo sem escrita dividida e índices. O que ele não consegue
provar vira uma parada com mensagem, e o `--audit` lista **cada uma com o motivo**. Quem decide é você: nada é proibido por ser
difícil de provar, e nada fica escondido. Limites que você escreve no `build.modal` (efeitos por domínio, pilha, RAM,
código) viram erro de compilação.

## 6. Esperar sem runtime

A ideia: **uma função que espera é cortada nos pontos de espera, e o que está vivo ali é o quadro dela.** A backward já
sabe o que está vivo em cada linha, porque é assim que escolhe registradores. O quadro sai de graça dessa leitura.

**Quem é cortada só se sabe no fim.** Se `f()` pode esperar depende do programa inteiro, e a backward vem antes do closing.
Por isso toda função sai primeiro na versão comum. Depois do closing, as que uma tarefa alcança **e** podem esperar são lidas
de novo e ganham uma segunda versão, com quadro. A comum serve a quem chama de fora de uma tarefa. Um programa sem tarefas não
paga nada, nem tempo nem bytes. O `--sig` mostra quais têm as duas.

| 100 mil tarefas, cada uma acordada 100 vezes | por vez que acorda | para criar | memória de cada |
|---|---|---|---|
| **quadro de tamanho fixo** | **de 1,6 a 4 ns** | de 6 a 12 ns | **32 bytes** |
| pilha própria, a menor possível | 112 ns (24 com mil tarefas) | 1.100 ns | 4.128 bytes |
| thread do sistema (mil) | 6.900 ns | 14.300 ns | 8,7 mil bytes |

É um C escrito à mão ([frames.c](../experiments/jacquard/frames.c)), uma tarefa pequena, num núcleo só. Mostra a distância
entre os três, não o que o Modal vai fazer.

### 6.1 As peças

| Peça | O que é | Quem escreve |
|---|---|---|
| **efeito `waits`** | entra no card, inferido como os outros. O `--sig` mostra, com o tamanho do quadro | compilador |
| **linha `WAIT`** | corta a função na tape | compilador |
| **quadro** | tamanho exato, conhecido ao compilar. O de quem é chamado fica dentro do de quem chama | compilador |
| **três primitivas** | o quadro de uma função como tipo; andar um quadro até a próxima espera; esperar uma célula | compilador, o mínimo |
| **executor** (`exec`) | um valor: o programa o cria, dá a memória, diz quantas threads e o fecha | std, em Modal |
| **canal** | fila de tamanho fixo, um lado escreve e o outro lê | std |
| **aio** | o pedido vai ao sistema (`io_uring`), a resposta preenche a célula. Sem ele, uma thread à parte bloqueia | std |

Quem não usa não leva nada disso: só vai para o executável o que `main` alcança.

### 6.2 Como cada coisa fica

| Você pediu | Como funciona | Sem executor |
|---|---|---|
| **io** | chamada direta ao sistema | igual |
| **aio** | a tarefa espera a célula, o núcleo faz outra | vira io comum |
| **fork** (garfo) | um ramo roda aqui, na mesma pilha, e o outro fica oferecido às outras threads. O resultado nunca muda, só o tempo | roda em série, na ordem escrita |
| **channel** | enviar espera se está cheio; receber, se está vazio | erro de compilação: não há quem ande o outro lado |
| **pipe** | estágios que dá para juntar viram um laço só; os outros se ligam por canal | um laço, ou um estágio de cada vez |
| **efeitos** | `waits` entra na lista e pode ser limitado por domínio | igual |
| **green thread** | é a tarefa: um quadro que o executor anda | |

**O garfo não usa quadro.** Um ramo não chama o sistema (R23), então não espera, e dividir uma árvore em dois ramos recursivos
continua valendo. Quem junta e acha o outro ramo ainda rodando só pega trabalho de quem o levou. Medido em C
([joins.c](../experiments/jacquard/joins.c)): de 5 a 8 ns por garfo, sem memória pedida, e de 237–296 ms para 60–78 com 4
threads. **Falta provar** que a falta de pilha dentro de um ramo dá o mesmo resultado que em série.

O executor chega às funções como o `out` e a `arena` já chegam: por um parâmetro com o nome do tipo. Não há sintaxe nova.

### 6.3 O que é garantido

- **Fechar é obrigatório** para tarefa, canal, arquivo e executor: um caminho sem a linha que encerra é erro. Memória comum
  segue como hoje.
- **Enviar entrega a posse, e só se deu certo.** Canal cheio ou fechado devolve o valor a quem tentou.
- **Troca só em ponto de espera.** Entre dois deles ninguém interrompe uma tarefa.
- **Cancelar é um erro que a espera devolve.** A tarefa passa pelas suas linhas de fechar, como em qualquer erro.
- **Recursão que espera** precisa de um limite provado, senão é erro: o quadro não teria tamanho. Isto não alcança o garfo.
- **Todos dormindo e ninguém por vir:** o executor para e diz quem espera o quê. Onde a ligação dos canais é uma árvore, o
  compilador prova que isso não acontece.
- **Sem sistema:** a interrupção preenche a célula, os quadros são memória fixa, e o núcleo dorme quando não há trabalho.

### 6.4 O que não resolve

- Uma tarefa que faz conta longa sem esperar segura o núcleo. O `--audit` pode mostrar o laço; interromper, não.
- Ponteiro para dentro do quadro impede mover o quadro. Ele não se move: nasce e morre no lugar que o programa deu.
- Uma função guardada num valor e que pode esperar usa o maior quadro entre as candidatas.

## 7. O que sai: assembler, linker, alvos

**O tear faz tudo.** A mesma tabela de instruções escreve os bytes, lê os bytes para o witness e mostra o assembly para
você. O finish é o linker. Peças de C, C++, Rust e Zig entram como pieces com holes, lidas do arquivo objeto: as quatro já
rodaram num protótipo.

| | O que depende da máquina | Ordem |
|---|---|---|
| **x86-64 Linux** | já roda na v3 | 1 |
| **arm64 Linux** | outra tabela e outra backward, a mesma tape. Conferido por emulador | 2 |
| **sem sistema** | sem processo nem chamadas; memória contada; o executável é a imagem | 3 |
| macOS, Windows | outro cabeçalho e outra convenção de chamada | quando houver onde rodar |

Um alvo só conta quando roda os programas de teste com a mesma saída e o mesmo status. A v4 não gera C: quem gera é a v2, que
fica congelada como juiz.

**O próprio compilador é portável** porque a única parte que fala com o sistema é uma pasta do tear, e o mesmo código roda
com uma thread só.

## 8. O código

```
src/tear/            the library: knows no language
  work/              strands, signals, keeper, queues, green tasks; the only part that talks to the system
  tape/              lines, gate, loops, promise
  back/              backward, x86-64, arm64, lanes; one instruction table for writing, reading and showing
  finish/            pieces, memory, executable, foreign objects
  prove/             claims, witness
src/v4/              the guest: Modal
  text/  face/  body/  card/  say/  main.c
std/                 exec, task, channel, aio: written in Modal
```

`make tear` já falha se um arquivo do tear incluir algo de fora. Continua assim. A fronteira é o gate: quem lê uma linguagem
chama funções como `op2`, `load`, `store`, `loop_open`, `call`, `wait`, e recebe a otimização, os registradores, a edição e a
prova.

**Regras de leitura:** uma pergunta por arquivo; o cabeçalho diz o que ele responde, o que lê, o que escreve e quem solta a
memória; comentário só diz o porquê; um fato numa tabela, uma vez; nenhum arquivo acima de 1.500 linhas; nenhum passe sem
medida ao lado.

### 8.1 As leis

| | Lei | Como se cobra |
|---|---|---|
| 1 | Cada pergunta se faz uma vez, onde a resposta já está | contar perguntas por função |
| 2 | Os mesmos bytes com qualquer número de workers e em qualquer ordem | ordem sorteada (`TEAR_JITTER`) |
| 3 | Lugar só existe no finish | nenhuma linha da tape tem endereço |
| 4 | Nenhum limite fixo recusa um programa certo | programas gerados enormes |
| 5 | O programa entregue não escreve código e não leva compilador | a página é só de leitura e execução |
| 6 | O que melhora nunca é necessário: a rota simples dá a mesma saída | desligar cada melhora |
| 7 | Nada aparece sozinho: arquivo, limpeza e tarefa têm uma linha escrita | comparar pasta e memória |
| 8 | Toda otimização cabe numa linha da tabela de §3.1 | revisão |
| 9 | Desistir não deixa rastro | mesma saída com a tentativa ligada e desligada |
| 10 | Limite se conta em linhas e voltas, nunca em tempo | os mesmos bytes em outra máquina |
| 11 | Do programa inteiro ficam cards e números. Tape só fica a das funções curtas que outros copiam | pico de memória por função |
| 12 | Só vai para o arquivo o que `main` alcança | a soma das partes é o tamanho |
| 13 | Uma segunda versão do mesmo código só a pedido. Exceção: a função que espera dentro de uma tarefa (§6) | tamanho com e sem ela |
| 14 | Um strand publica uma vez e inteiro, ou nada | falha plantada em cada etapa |
| 15 | O witness não usa o código que confere | a pasta `prove/` não inclui `tape/gate` nem `back/` |
| 16 | O que a linguagem já faz, a v4 faz igual | o juiz de J0: um programa por recurso, e nenhum fora da conta |
| 17 | Um strand nunca espera outro, só o disco | nenhuma chamada de espera fora de `work/` |

## 9. O caminho

Cada etapa vale sozinha, tem um número para fechar e um motivo para parar. A comparação é sempre com a v2, a v3 e o rival bem
usado (`gcc -O2`, `clang -O2`).

| | Etapa | Fecha quando | Para ou volta à mesa se |
|---|---|---|---|
| **J0** feita em 30/12 | **O juiz** ([desenvolvimento.md](desenvolvimento.md) §4). Um registro da v2 para cada programa: aceita ou não, linha do erro, saída, status, tamanho. E a lista de tudo o que a linguagem já faz, cada item com o seu programa | roda tudo em menos de um minuto, e nenhum recurso fica sem programa | |
| **J1** feita em 30/12 | **O tear novo** ([tear.md](tear.md) §2): strands, signals e keeper sobre o motor atual, sem linguagem nenhuma | grafos sorteados com falha plantada dão o mesmo resultado; no máximo 100 ns por strand | custar mais que o motor de hoje |
| **J2** feita em 30/12 | **O núcleo de ponta a ponta:** números, funções, laços, arrays, do texto ao executável | os 34 programas do protótipo iguais à v2; 54 mil funções em até 120 ms com um worker (v3: 401; protótipo: 80); **programa pronto em até 1,3 vez o `gcc -O2`, na média dos seis de [medidas.md](medidas.md) §3** (protótipo: 1,4) | passar de 190 ms, ou de 1,4 do gcc |
| **J3** começada em 30/12 | **A linguagem inteira**, uma construção por vez, a mais difícil primeiro: função literal que só ganha tipo ao ser chamada | todo o J0 igual; checar mais rápido que a v2 (115 ms), o que a v3 não conseguiu (152) | com structs, uniões, fatias e literais prontos, o tempo passar de 60% do da v3, ou a forward passar de 15 mil linhas |
| **J4** | **O closing:** efeitos, posse, erros, garfos, pilha; e os furos conhecidos fechados | mesmos erros, mais os dos furos; memória até 40 MB em 54 mil funções (v3: 190) | o total de linhas não cair |
| **J5** | **A prova:** o witness, nos três níveis | 5% no build comum; toda falha plantada é achada | o nível «sempre» não couber em 5%: fica só a amostra |
| **J6** | **Esperar:** quadros, executor, canais, aio | 100 mil tarefas na memória que o `--sig` prometeu; um servidor de eco contra C com `io_uring` e contra Go | o quadro sair maior que o dobro do que se escreve à mão |
| **J7** | **arm64 e sem sistema** | os mesmos programas, iguais | |
| **J8** | **O processo aberto** e o editor | edição pronta para rodar em 0,1 ms (v3: 0,7) | |
| **J9** | **A troca** | **todo recurso da lista de J0**, sem exceção, e mais rápida que a v2 em todo caso do `make bench` | |

Promise e lanes entram em J2, porque são regras do gate. Também em J2, pela velocidade do programa: abrir a recursão uma
vez, no gate, e trocar desvio por conta, na backward. O gate e a backward já nascem escrevendo as claims. A linha `WAIT` também entra na tape em J2, mesmo sem uso, para a
backward nascer sabendo cortar.

**Como J2 fechou (30/12):** 54 mil funções em 108 a 111 ms com um operário, e 28 MB; os seis programas em 0,98 do tempo do
`gcc -O2`, na média; os programas do protótipo que são só do núcleo, iguais à v2, fora uma pergunta aberta (a conta que
passa de 63 bits). Números em [medidas.md](medidas.md) §1 e §3. O que a v4 ainda não lê, ela diz com `unsupported:` e o
status 2, e nunca adivinha: dos 785 programas do juiz, 121 estão como devem, nenhum errado, 658 esperam J3 em diante.

**O que mudou do desenho em J2:** trocar desvio por conta ficou no gate, e não na backward, porque é lá que se sabe o que os
dois lados fazem. Só o gate escreve claims; as da backward ficam para J5, com o leitor de x86-64 que as confere.

**As três construções difíceis, provadas em J2.** O literal sem tipo e a função feita por tipo já estão em `src/v4`. A união
aberta por referência foi feita só numa cópia de rascunho, com lados de número, `bool` e `nil`: a forward aguenta, em uma
leitura e sem árvore, e a saída foi a da v2. O ponto difícil é o braço que é só um número (`nil: 0, u64: *v`): ele só ganha
tipo num braço de depois. A saída é guardar o número e escrever aquele braço no fim, quando o tipo já se sabe.

**J3, onde está (30/12).** Dos 785 programas do juiz, 337 estão como devem, 435 ainda não são lidos (`unsupported:`), 6 não
têm resposta e **7 estão errados**: são programas que a v2 recusa e a v4 aceita, e quem os recusa é o closing (J4): quatro de
vista ou de posse, três de garfo que escreve. Nenhum programa certo é recusado, e nenhum roda diferente.

- **Feito:** função literal que ganha tipo na chamada, e o que ela lê em volta; braços, cláusulas, sobrecarga, padrões e
  estágios; textos e fatias, que leem ou que escrevem; structs, métodos, referências, campo sem nome, array dentro de struct;
  o garfo escrito `v.t{ f, x: g }`, com um ramo depois do outro.
- **Falta, com quantos programas espera cada um:** nomes da std (85), pasta e vários arquivos (65), módulo que não é da std
  (58), `T, error` e `T, nil` (51), uniões (cerca de 17), valor calculado na compilação (17), tamanho só conhecido ao rodar
  (9), mais de um valor (8), contexto, `vec`.
- **Um valor é uma lista de partes** (números de máquina). Uma struct que ninguém aponta não existe na memória: cada campo é
  uma variável da tape. Ela só vai para o quadro se o texto da função tem `&nome` ou um método que pode mudá-la.
- **Checar não escreve mais código de máquina.** Com um operário: 100 ms em `reached` (v2: 114), mas 101 ms em `k32`, de
  funções compridas (v2: 83). O limite combinado para voltar à mesa é 60% do tempo da v3, 91 ms, **e já passou**, antes das
  uniões. A forward (ler, faces, tipos e corpos) tem 10 mil linhas, de 15 mil.

## 10. O que se espera, contra os grandes

| | v2 | v3 | gcc e clang `-O2` | Meta da v4 |
|---|---|---|---|---|
| compilar 54 mil funções, um worker | 487 ms, até rodar | 401 ms | 9.350 e 14.306 ms | até 190, buscando 120 |
| memória nisso | não medi | 190 MB | 939 e 409 MB | até 40 MB |
| 241 programas entregues, soma | 632.146 bytes | 147.594 | 16 mil cada, com a libc de fora | não maior que a v3 |
| velocidade do programa, código comum | | nível do `gcc -O1` | 1,4 e 1,6 vez mais rápidos que o protótipo | 1,3 do gcc |
| laços sobre arrays (`map, map, fold`) | 38 ms | 81 ms | 8,0 (`gcc -O3`) | até 5 (protótipo: 4,2) |
| editar uma função, até poder rodar | 14,1 ms com 4 mil funções | 0,7 ms com 54 mil | recompila o arquivo | 0,1 ms |

**Onde não vamos ganhar:** vetorização geral, reordenação de instruções e fórmulas no lugar de laços. É o trabalho de
centenas de passes, e custa o tempo que a gente não quer gastar.

## 11. O que é nosso, e o que não é

Nenhuma peça é inédita, e quem disser o contrário não procurou:

| Peça | Quem já faz |
|---|---|
| vetor de linhas, dobra ao escrever, código de trás para a frente | LuaJIT |
| gerar em duas leituras | TPDE, Umbra |
| checar corpos em paralelo sobre tabelas congeladas | Vx |
| perguntas com resposta guardada | rustc, Zig |
| conferir o resultado em vez do otimizador | Alive2, o verificador do regalloc2 da Cranelift |
| supervisão | Erlang/OTP |
| tarefa com quadro fixo, sem memória dinâmica | [Embassy](https://docs.rs/embassy-executor), em Rust |
| I/O passado como valor | [Zig](https://andrewkelley.me/post/zig-new-async-io-text-version.html) |

**O que não achei junto em lugar nenhum:**

1. a função, e não a fase, como unidade de paralelismo, de falha, de prova e de edição ao mesmo tempo;
2. supervisão dentro de um compilador, com rota simples por função. Procurei e não achei; não prova que não exista;
3. a mesma leitura para trás dando registradores e quadros de tarefa;
4. um card só servindo ao erro, ao efeito, à edição, à memória da tarefa e à prova.

## 12. O que pode dar errado

| Risco | Como se vê cedo |
|---|---|
| **A forward virar um monstro.** Junta leitura, tipos e otimização. A do Zig 0.13 tinha 38 mil linhas num arquivo | J3 tem teto de linhas e começa pelo mais difícil |
| **Refazer do zero demora** e a v3 já funciona | J0 e J2 mostram cedo se o ganho é real; as peças provadas da v3 entram como estão |
| **O keeper esconder defeito.** Refazer em silêncio é pior que parar | sempre avisa; em teste e em distribuição, para |
| **A prova custar caro** | é a primeira medida de J5; a amostra segura o teto |
| **Quadro errado corromper uma tarefa** | todo programa que espera também roda com quadros cheios de lixo a cada espera |
| **A linguagem precisar de regra nova** para fechar obrigatório | está em [decisoes.md](decisoes.md), à espera do dono, e só pesa em J6 |
| **Tudo medido num processador só** | arm64 em J7, e outra máquina antes da troca |

## 13. Os seus pedidos, um a um

| Pedido | Onde está | Situação |
|---|---|---|
| biblioteca à parte, só `tear` | §8 | feito: motor, strands, gate, backward e finish estão em `src/tear`, que não inclui nada do Modal |
| etapas distribuídas e paralelas | §4 | feito no núcleo (J2): cada função é um strand, sem parede entre fases |
| código já otimizado, sem pesar na compilação | §3.1 | feito no núcleo (J2): 0,98 do `gcc -O2`, compilando 54 mil funções em 110 ms |
| confiável, com OTP interno, fila e paralelo | §4.1, §4.2 | filas, strands e keeper prontos na biblioteca (J1) |
| aio, io, efeitos, forks, channels, pipes sem runtime | §6 | efeitos e garfo em série existem na v2 e na v3; o resto é desenho |
| provar as próprias falhas e o código, com o controle seu | §5 | parte da linguagem existe; claims e witness, desenho |
| linker e assembler próprios | §7 | feitos para x86-64 Linux, na v3 e na v4 |
| comparar cada evolução com os grandes | §9, §10 | bancada pronta em `experiments/shuttle` |
| código acessível e organizado | §8 | regra da v4 |
| portável | §7 | três alvos, nessa ordem |
| arquitetura única | §1, §11 | |
| contexto que se comunica por sinais internos | §4.1 | desenho; medido onde não serve |
| green threads e separação de trabalhos | §6 | medido em C; desenho no Modal |
| a linguagem 1 para 1, com tudo o que já funciona | [linguagem.md](linguagem.md), J0, lei 16 | a v2 é o juiz |
