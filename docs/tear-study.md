# Tear: estudo da ordem

Perguntas de quem implementa o motor, respondidas com medida. Tudo foi feito em cópias; nada de
`src/` mudou. Os protótipos estão em `experiments/tear/*.patch` e são para ler e medir, não para aplicar
como estão.

22/12/2026, Ryzen 3 3200G, 4 operários, `reached.modal` (um arquivo de 3,4 MB, 54.001 funções). Menor
tempo de cada etapa, versões em turnos. "Todos os programas" são os de `examples`, `src/v3/tests/programs`
e `src/v2/tests`, menos `slow_ct`, que é longo demais.

## Resumo

| Em série hoje | ms | Resposta | Depois, medido |
|---|---|---|---|
| ordem dos corpos | 6,5 | só quem desiste precisa dela | 1,1 a 2,2 |
| declarar um arquivo grande | 8,3 | declarar em partes; com erro, refazer em ordem | 3,6 |
| números depois da checagem | 3,0 | nem nome pelo conteúdo nem união como soma e cópia compensam (3 e 6) | 2,8 contra 3,8 na mesma medição |
| numerar depois do rebaixamento | 2,6 (o resto dos 4,2 já é paralelo) | trocar o percurso pela posição na declaração não compensa (3) | 4,0 contra 4,2 na etapa; nada no total |

As duas primeiras, juntas, levaram o total de 162,5 para 154,5 ms (5%). O ganho das etapas é claro; o do
total é pequeno e perto do ruído da máquina. Ele cresce com mais núcleos, porque é tempo em série.

## 1. Um corpo precisa esperar os que ele chama?

**Não, se ele termina na rodada. Sim, se ele desiste.**

Na rodada nenhum corpo espera outro: se precisa do que outro descobre, desiste. Então a ordem só é usada
depois, por quem desistiu e é checado sozinho. O exemplo é `examples/errors/order.modal`: `main` pergunta
se `add` pode falhar, e a resposta só está certa se `add` já foi unido.

Prova, trocando a ordem da lista (escrita no arquivo, invertida, sorteada):

| | escrita | invertida | sorteada |
|---|---|---|---|
| `claude/tear-motor` (372 programas): C diferente | 0 | 0 | 0 |
| erros ou contrato com outro conteúdo | 1 | 5 | 4 |
| `claude/tear-nucleo` (382 programas): C diferente | 0 | 2 | 2 |

**Desenho.** A lista vai na ordem do arquivo. Depois da rodada, une-se primeiro tudo o que terminou. Só se
sobrar mais de um que desistiu calcula-se a ordem, e só eles a seguem.

- Em `claude/tear-motor`: C, erros (na mesma ordem) e contrato iguais nos 372 programas.
- Em `claude/tear-nucleo`, com as especializações em rodadas: iguais em 381 de 382, e iguais entre 1 e 4
  operários com ordem sorteada e `TEAR_FREEZE`. O que muda é `--sig` de `array_methods.modal`: as mesmas
  linhas, com duas especializações listadas em outra posição. A v2 lista na ordem antiga, então o
  `sig_diff.sh` acusaria. **Com `--sig` e `--audit`, manter a ordem de hoje.**

A ideia de o corpo esperar em tarefa verde não é necessária para isso. Ela só serviria para diminuir os que
desistem, e boa parte deles desiste para relatar um erro, o que espera nenhuma resolve.

Protótipo: `ordem-dos-corpos.patch`, sobre `e06a522`.

## 2. Declarar um arquivo grande em partes

**O primeiro erro não muda, porque a declaração em partes nunca relata erro.** Um arquivo com erro já é
refeito em ordem pela primeira tarefa. Basta a versão em partes acertar arquivos sem erro e dizer quando
não sabe.

1. **Por pedaço de 1.024 declarações**: cria os símbolos e manda cada um para uma de 16 partes da tabela,
   pelo hash do nome.
2. **Em série, curto**: declara as structs e dá a cada pedaço o seu primeiro número.
3. **Por parte da tabela**: um dono só. Lê os pedaços em ordem, então a primeira definição de um nome é a
   primeira escrita. Um nome repetido fica de lado.
4. **Em série, só o que sobrou**: nomes repetidos (sobrecargas e cláusulas) e métodos de struct, em ordem.
   Qualquer dúvida devolve "não sei", e o arquivo é refeito.

| Etapa | ms |
|---|---|
| achar os pedaços andando pela lista | 0,6 |
| símbolos, por pedaço | 1,9 |
| tabela, por parte | 1,1 |
| o que sobrou | 0,0 |

Os 0,6 somem se cada pedaço da análise guardar as suas declarações, o que ela já faz.

Prova: iguais ao original em todos os programas com pedaços de 1, 2 e 3 declarações; em 300 arquivos
sorteados com nomes repetidos, quase todos com erro; e em 300 válidos, com sobrecargas, métodos e
cláusulas, todos resolvidos em partes. Lendo os pedaços ao contrário de propósito, os 300 válidos passaram
a responder "não sei" e a saída continuou certa. **Falta**: um arquivo com muitos métodos de struct quase
não ganha, porque eles ficam no passo 4; e não rodei o ThreadSanitizer neste protótipo.

Protótipo: `declarar-em-partes.patch`, sobre `ac21ff1` (os dois remendos aplicam com `patch -p0`).

## 3. Trocar números por nomes tirados do conteúdo

**Não vale a pena para os tipos.** Separando os 3 ms da união da checagem, os tipos custam quase nada: quase
nenhum corpo cria um tipo. O que mais pesa é copiar as listas de chamadas e escritas e tocar no símbolo de
cada função. Um nome de conteúdo teria de ser de 64 bits, dobraria o que se guarda por nó, e a cópia
continuaria lá.

**Para funções existe algo melhor que o conteúdo: o lugar da declaração.** O módulo e a posição dela nele são
conhecidos antes da rodada e não dependem de quem roda primeiro. Dando os números assim, C, erros e
contrato ficaram iguais nos 371 programas. Perde-se a ordem de duas listas do `--audit` (2 programas), que
teria de ser refeita na hora de imprimir.

Só numerar antes não economiza: feito em série, custa 1,0 ms e devolve mais ou menos isso. A união como
soma e cópia, em cima desses números, está medida no item 6: não compensa.

**No rebaixamento**, o percurso que numera por distância a `main` leva cerca de 1,5 dos 4,2 ms, e é uma
cadeia: não se divide. Numerar as alcançadas na ordem de declaração troca o percurso por uma soma
acumulada, que se divide. O preço é o C gerado sair com as funções em outra ordem e com outros `f123`:
o resultado do programa não deveria mudar, mas a referência do `jobs_diff.sh` teria de ser refeita uma vez.

**Medido em 23/12/2026, sobre 6162913: não compensa.** Dos 4,2 ms, só 2,6 são em série: o percurso (1,2), a
soma dos registros (0,7) e os textos e variáveis (0,7). O resto é a segunda rodada, que já é paralela. Menor
tempo de cada etapa, em ms, no arquivo de 54.001 funções:

| | operários | numerar e unir | ciclos e pilha | resumo e tabelas |
|---|---|---|---|---|
| hoje | 4 | 4,2 | 2,5 | 7,0 |
| pelo lugar da declaração | 4 | 4,0 | 1,5 | 8,0 |
| hoje | 1 | 6,4 | 3,0 | 18,8 |
| pelo lugar da declaração | 1 | 7,7 | 2,1 | 22,4 |

O percurso some, mas as funções passam a ser lidas fora da ordem em que estão na memória, e as etapas
seguintes devolvem o ganho. Numa segunda medição deu o mesmo. O total do processo não muda além do ruído.

**Manter os números e só somar os registros em partes** deixa o C igual byte a byte nos três programas
medidos (não passou pelo `jobs_diff.sh`) e a parte em série cai de 2,6 para menos de 1,5 ms. Mas com 4
operários o ganho da etapa é de 0,3 ms (4,0 para 3,75), e some no total. Fica de fora nesta máquina; é o
primeiro a tentar de novo com mais núcleos.

Os dois protótipos estão em `experiments/tear/`: `numerar-por-declaracao.patch` e `somar-registros.patch`.

## 4. Tratar erros custa tempo quadrático

Achado ao medir a pergunta 5, em `cad9257`. **É um defeito, e vem antes do resto.**

Um corpo que trata o erro de uma chamada (`x, e := f()`, e depois usa `e`) pergunta ao grafo o que `f` pode
dar. `fx_close` então fecha o grafo **inteiro** de novo, porque o corpo anterior acrescentou fatos, e a
memória de cada fechamento não é devolvida.

Tempo da união e dos corpos checados sozinhos, em ms (N funções tratam o erro de outra que não falha):

| N | 1.000 | 2.000 | 4.000 | 8.000 |
|---|---|---|---|---|
| `cad9257` | 30 | 124 | 515 | para: «a region passed its 4294967296 bytes» |
| protótipo | 5 | 10 | 13 | 25 |

A v2 também é quadrática (0,19 s, 0,56 s e 2,2 s no total, com 2.000, 4.000 e 8.000), mas termina.

**Desenho.** Fechar só o que a pergunta alcança, e guardar o que já é definitivo. Uma função é definitiva
quando o seu corpo acabou e o de todas as que ela alcança também: nada mais muda nela. Cada função e cada
chamada é andada uma vez, por mais que perguntem. O percurso é o de Tarjan, a partir da função perguntada; numa
recursão os fatos dão voltas até nenhum ser novo. Quem alcança um corpo ainda não checado, ou o que está
sendo checado, não é guardado e é andado de novo.

Prova: cada resposta foi comparada com a do fechamento completo. 3.952 perguntas nos programas da árvore e
23.743 em 400 grafos sorteados com recursões: todas iguais. Tirando de propósito a proteção do corpo ainda
aberto, 29 ficam diferentes, então o teste enxerga. `--sig` e C dos 400 iguais aos de `cad9257`.

**Falta**: um anel em que cada função trata o erro da seguinte continua quadrático (4.000 funções: 290 ms contra
902), porque nada ali é definitivo antes do fim.

Protótipo: `perguntar-ao-grafo.patch`, sobre `cad9257`, com a comparação ligada por `STUDY_VERIFY=1`.
Programas: `graph_ask.py`.

## 5. Uma segunda rodada só com quem perguntou algo de outro corpo

**Funciona, mas quase não paga. Primeiro o item 4.**

Depois da união, a resposta existe e não muda mais, então esses corpos podem ir juntos. Só vão os que
desistiram por perguntar; quem desistiu por outro motivo, como relatar um erro, desistiria de novo.

| 4.000 funções que perguntam, 4 operários | item 4 | item 4 e segunda rodada |
|---|---|---|
| perguntam se a outra pode falhar, e ela pode: total | 34,7 | 30,2 |
| perguntam o tipo do resultado: total | 31,3 | 27,9 |
| perguntam, e a resposta dá um aviso: total | 57,7 | 63,8 |

Nos programas da árvore, os checados sozinhos caem só de 289 para 269. C e erros ficaram iguais em todos, com
1 e 4 operários, ordem sorteada e `TEAR_FREEZE`; `--sig` e `--audit` mudam só a ordem de listagem, como no
item 1. Se for feita, só acima de uns 64 corpos.

## 6. A união da checagem como soma e cópia

**Não compensa. O meu palpite do item 3 estava errado.**

Protótipo: cada função recebe o número pelo lugar da declaração, na rodada que já passa por todas; os corpos
somam tamanhos em blocos de 256; cada bloco copia as suas chamadas e escritas para o lugar final; só o que é
raro vai em série. A saída é a mesma.

| 54.001 funções | em série | soma e cópia |
|---|---|---|
| 4 operários | 3,8 | 2,8 |
| 1 operário | 4,2 | 5,7 |

O que custa é buscar na memória o registro de cada corpo e o símbolo de cada função, e isso não some ao
dividir. Ganha 1 ms com 4 operários, perde 1,5 com 1, e acrescenta umas 200 linhas. Para baixar daí seria
preciso a obra escrever direto no lugar final, sem registro. Não foi tentado.

## 7. O tipo de um resultado que ninguém escreveu, em círculo

**Decidido pelo dono em 23/12/2026: a opção A. Quem fecha o círculo escreve o tipo, na forma que já existe,
`u64 fat(u64 k): ...`. Nenhuma sintaxe nova.** Feito na v3 (`sema/unwritten.c`); a v2 fica como está.

`b := (k: u64): expressão` tem o tipo da expressão. Se ela chama alguém que chama `b`, o tipo pode depender
dele mesmo.

| Programa | v2 | v3 |
|---|---|---|
| `b` sem tipo chama `a`, com tipo; `b` escrita antes | recusa | aceita |
| o mesmo, com `a` escrita antes | **aceita** | aceita |
| `g` sem tipo chama a si mesma | recusa, com mensagem confusa | aceita |
| `p` e `q`, as duas sem tipo, uma chama a outra | recusa, com mensagem confusa | aceita |
| `u8 f(k) { return g(k) }`, com `g` dando u64 | recusa pelo motivo errado | **aceita, e está errado** |

As duas primeiras linhas são o mesmo programa com duas funções trocadas de lugar: **hoje a v2 também depende da
ordem**. Nos programas da árvore há 3 funções com nome e sem tipo escrito, nenhuma em círculo, e 54 literais.
Nenhuma das opções muda um deles.

| Opção | Aceita | A favor | Contra |
|---|---|---|---|
| **A. Quem fecha o círculo escreve o tipo** (recomendada) | a chama b e b chama a, se uma das duas tem tipo escrito | não depende da ordem; o erro diz o que escrever; é o que a v2 já quis fazer | `n := (k: u64): if k { 0: 1, _: n(k - 1) * 2 }` pede `u64 n(u64 k)` |
| B. Deduzir pelos ramos que não voltam ao círculo | também a recursão e o círculo todo sem tipo | escreve-se menos | é preciso resolver o círculo inteiro junto; `0: 1` não diz qual inteiro; o erro aparece longe da causa |
| C. Vale o primeiro ramo escrito | a recursão, se o primeiro ramo não volta | simples para uma função só | trocar dois ramos de lugar muda o que compila; não resolve o círculo entre duas |
| D. Sempre escrever o tipo | nada sem tipo | a mais simples | tira da linguagem uma forma que existe, e os literais dependem dela |

**Como A ficou no motor.** A regra é do que está escrito, não do que os corpos fazem: antes dos corpos, uma obra
por função sem tipo anota quais outras sem tipo ela nomeia, e quem volta a si mesma está num círculo. Por isso
não depende da ordem das funções, dos arquivos nem dos operários. Depois:

- as funções sem tipo são checadas antes das outras, cada uma depois das que ela nomeia;
- os corpos de um círculo são checados com «qualquer coisa» no lugar do tipo desconhecido, sem erros em cascata;
- há um erro por círculo, no primeiro lugar em que dá para sugerir um tipo.

Num método, `self.more(k)` diz qual função é, e `made().more(k)` não diz, porque falta o tipo do que vem antes do
ponto. Esse caso entra na ordem, mas não conta como círculo; se a ordem não bastar, o erro sai na própria
chamada («o que 'more' dá não é conhecido aqui»). O `T_NONE` aceito calado acabou.

**O que passou a compilar**, e antes era recusado pelas duas versões: funções sem tipo em arquivos que importam um
ao outro, e um método sem tipo que chama outro escrito mais abaixo na mesma struct.

**O que deixou de compilar na v3**, e a v2 já recusava: a recursão sem tipo, `fat := (k: u64): if k { 0: 1, _: k *
fat(k - 1) }`.

### Avaliar os valores para achar o tipo

Ideia do dono: rodar a função e tirar o tipo do valor. Fora de um círculo é o que já acontece, sem rodar nada: o
tipo da expressão é conhecido. Dentro de um círculo, o valor não basta, como o dono previu:

| Função | O que os valores dizem | O que acontece |
|---|---|---|
| `f := (k: u64): if k { 0: 1, _: f(k - 1) * 1000 }` | `f(1)`, `f(2)` e `f(3)` cabem em `int` | com `int`, `f(4)` dá −727379968; com `u64`, 1000000000000 |
| `p := (k: u64): q(k)` e `q := (k: u64): p(k)` | não há valor: não termina | não há tipo a achar |
| `w := (k: u64): if k { 0: 1, 9: "one", _: w(k - 1) }` | número para `k` de 0 a 8, texto para 9 | o tipo mudaria conforme o argumento que se testou; hoje é erro |

A primeira linha é a perigosa: o programa compilaria e daria o número errado sem aviso. Além disso, mudar uma
constante no corpo mudaria o tipo, e com ele quem chama; e a checagem de um corpo passaria a depender de executar
outros, o que tira do motor a rodada em paralelo.

**Onde a ideia ficou:** na mensagem. O compilador olha os valores e os ramos que já têm tipo e sugere: `fat` recebe
`u64 fat(u64 k): ...`, porque `k *` é u64. Quando só há números, ele sugere `int` e diz que os números não
decidem qual inteiro. Se o palpite errar, erra só a sugestão. (O compilador não executa a função: lê os tipos das
partes. Executar não diria mais, pela primeira linha da tabela.)

**Como foi verificado:** `src/v3/tests/circles_diff.py` sorteia programas de funções e métodos que se chamam, com e
sem tipo, em até 3 arquivos, e compara com um modelo próprio da regra. Em 2.700 programas sorteados, 0 erros. Conferido em cada um: um erro por círculo; a mesma saída que com todos os tipos escritos; a mesma resposta
com 1 e 4 operários e com as funções em outra ordem; e o tipo sugerido compila. Três defeitos plantados foram
achados. O juiz também achou um defeito na primeira versão: a ordem passava por funções com tipo escrito, que não
esperam ninguém, e um programa certo era recusado conforme a ordem do arquivo.

## Ordem sugerida

1. O fechamento do grafo (4): é defeito, e um programa grande que trata erros não compila.
2. O resultado desconhecido aceito calado (7): feito, com a regra decidida pelo dono.
3. A ordem dos corpos (1) e a declaração em partes (2).

A numeração do rebaixamento (3), a segunda rodada (5) e a união como soma e cópia (6) ficam de fora.
