# Tear: a arquitetura do compilador

23/12/2026. O que é preciso para o compilador do Modal deixar de ser uma fila de três fases sem perder o
controle que a fila dá. Medido em um Ryzen 3 3200G, 4 núcleos, com `reached.modal`: um arquivo de 3,4 MB,
162.547 linhas, 54.001 funções. O motor está em `docs/tear.md`; os estudos anteriores, em
`docs/tear-study.md`.

> O estado de hoje, a ordem dos próximos passos e o que espera o dono estão em [v3.md](v3.md), que vale onde os dois
> divergirem. Aqui ficam o desenho e as medidas que o sustentam, cada uma com a sua data.

## Resumo

- **Controle.** Quase tudo entre o texto e o código já é obra do motor: 3,55 de 4 núcleos em uso, 10% do
  tempo com um núcleo só. Não é assim em toda ponta (seção 1).
- **O maior buraco era o compilador C**: 13,4 s de `gcc -O1` depois de 0,15 s de v3. `modal3 --run` gera o
  código de máquina em obras, na memória: de 10,5 a 13,4 ms para as 54.002 funções, com registradores. O `hello`
  inteiro, do texto à saída, leva 0,38 ms, contra 58.
- **Um bilhão de linhas em microssegundos não existe** nesta máquina nem em outra parecida: só ler o texto
  da memória leva 0,6 s. Existe **recompilar em microssegundos**, com custo do tamanho da edição.
- **O que impedia isso não era velocidade, era forma.** Pôr uma linha no topo do arquivo mudava o resultado de
  54.001 das 54.002 funções. Agora o lugar fica fora do resultado, e não muda o de nenhuma (seção 3).
- **Um processo aberto já faz isso** (`modal3 --open`). Mudar o corpo de uma das 54 mil funções leva 0,5 ms até as
  mensagens e 0,7 ms até o programa poder rodar, contra 62 e 120 ms do zero. Só vale para o corpo de uma função no
  arquivo principal; o resto recomeça do zero (seção 7).

## 1. Onde o motor manda e onde não manda

`python3 src/v3/tools/control.py --flag=--run ARQUIVO` faz esta tabela para qualquer programa. "Núcleos" é
a média dos que trabalhavam; "só um" é o tempo em que os outros esperavam. Medida de 23/12, antes de tirar o lugar das
mensagens do resultado e antes dos registradores; a de 24/12 está em [v3.md](v3.md) §8.

| Etapa | ms | Núcleos | Só um, ms | Forma |
|---|---|---|---|---|
| ler, analisar, declarar | 25,0 | 3,14 | 0,0 | tarefas verdes |
| alcance da std | 0,6 | 3,50 | 0,0 | rodada |
| corpos adiantados | 2,8 | 2,91 | 1,0 | rodada |
| checar os corpos | 32,3 | 3,99 | 0,0 | rodada |
| unir a checagem e os que desistem | 4,6 | 1,16 | 4,2 | em série |
| alcançar e rebaixar | 69,0 | 3,98 | 0,0 | obras que acham obras |
| numerar | 1,9 | 1,00 | 1,9 | em série |
| dar lugar | 2,4 | 3,76 | 0,0 | rodada |
| código de máquina | 6,9 | 3,83 | 0,2 | rodada |
| juntar e ligar | 2,7 | 2,89 | 0,9 | rodada |

| Ponta | Várias threads | Tarefas verdes | O que falta |
|---|---|---|---|
| disco, texto, tokens, árvore, nomes | sim | sim | |
| corpos, especializações | sim | não esperam: desistem | 263 de 2.273 corpos desistem e são checados um a um |
| comptime | dentro do corpo que pede | não | uma avaliação longa prende o seu operário |
| fecho do grafo de chamadas, ciclos, plano de pilha | não | não | 0,8 ms em `specs` |
| MIR, C, código de máquina | sim | não precisam | |
| compilador C (`--backend c --run`) | não | não | fica fora do motor; `--run` o dispensa |
| `--audit`, `--sig` | não | não | escritos em série, na ordem |
| o programa que roda | não | não | é o G5 do estudo, decisão do dono |

O pior caso conhecido é `specs` (4.000 especializações, 20 mil corpos). A união passou a ter dois tempos, e o
fecho do grafo passou a ordenar só as vistas que importam:

| `specs`, 4 operários | Antes | Depois |
|---|---|---|
| tempo todo | 70,0 ms | 56,5 ms |
| unir corpos | 19,5 ms | 10,8 ms |
| fechar o grafo | 4,7 ms | 0,8 ms |
| alcance da std | 0,93 ms | 0,38 ms |
| núcleos, em média | 2,74 | 3,32 |
| com um núcleo só | 38% | 18% |

`reached` vai de 112,2 a 111,0 ms, e de 13% a 12% com um núcleo só. As duas versões foram medidas em seguida,
com a máquina livre.

- **Numerar em série, copiar em obras.** Só a ordem dos corpos diz o número de um tipo, de uma especialização
  e de uma função que ele é o primeiro a nomear. O resto (arestas, vistas, garfos) só precisa saber em que
  lugar da lista começa, e isso é uma soma. As cadeias de chamadas deixaram de ser procuradas numa tabela a
  cada corpo: valem pelo lugar.
- **O que resta em série é procurar tipos e especializações** (4,7 dos 6,4 ms), e cada um pode depender do
  anterior.

O que foi medido e não ficou:

| Tentativa | Resultado |
|---|---|
| numerar as funções em obras (o menor corpo que nomeia, contar, dar, copiar) | só um núcleo cai a 13%, mas a união de `reached` vai de 4,2 a 8,1 ms: são quatro passadas sobre 10 MB que não cabem no cache |
| pôr em obras, com instruções atômicas, as fichas dos nós das especializações | dentro do ruído |
| dar às tabelas o tamanho final de antemão | 2%, dentro do ruído |
| pedir ao processador as fichas seguintes antes da vez | 6% da união em `reached`, nada em `specs` |

**A fração com um núcleo só não é meta sozinha.** A primeira tentativa da tabela a melhora e piora o
programa. O que decide é o tempo; a fração diz onde olhar.

**Tarefa verde só serve para espera.** Uma etapa que só calcula sobre o que está congelado não ganha nada
com ela: paga a troca de pilha e não tem o que esperar. O critério é "nenhum núcleo parado", não "tudo é
verde".

## 2. O que a máquina permite

| | Medido | O que quer dizer |
|---|---|---|
| ler da memória, 1 e 4 threads | 21,7 e 34,9 GB/s | 10⁹ linhas de 21 bytes: 0,6 s, sem fazer nada |
| achar fins de linha com AVX2, 1 e 4 | 21,8 e 33,2 GB/s | achar a estrutura do texto custa o mesmo que ler |
| copiar, 4 threads | 14,3 GB/s | gravar o resultado custa mais que ler o texto |

Mais núcleos não compram isso: com 2 threads a memória já dá 91% do que dá com 4. O teto de uma compilação
inteira é banda de memória. O que se controla é **quantos bytes cada etapa toca**.

Também de 23/12. Hoje rebaixar custa 3,4 µs por função e o código de máquina 0,6 ([v3.md](v3.md) §8).

| Etapa | Por linha, em um núcleo | Por função | Do piso |
|---|---|---|---|
| ler, analisar, declarar | 484 ns (23 ns por byte) | 1,5 µs | 500 vezes |
| checar | 793 ns | 2,4 µs | |
| rebaixar | 1.689 ns | 5,1 µs | |
| código de máquina | 135 ns | 0,41 µs | |

A v3 compila hoje perto de 1 milhão de linhas por segundo com 4 núcleos. Um bilhão levaria uns 16 minutos, e
não caberia na memória. Duas leituras da tabela:

- **O código de máquina já está na escala pedida**, menos de meio microssegundo por função.
- **O mais caro é o rebaixamento, não a análise.** É a primeira etapa a olhar para instruções a menos.
- Na análise há espaço: simdjson passa de 1 GB/s em um núcleo com instruções vetoriais e quase nenhum desvio
  ([Langdale e Lemire](https://arxiv.org/abs/1902.08318)). JSON é bem mais simples que uma linguagem, então
  isso é uma direção e não uma meta.

## 3. A forma do resultado decide se ele serve de novo

Uma edição de verdade muda uma ou duas funções. O protótipo resumiu a MIR de cada função antes e depois da
edição e contou as que ficaram diferentes, conforme o que entra no resultado:

| Edição | Funções | Como era | Mensagem pelo texto | Chamada pelo nome | Lugar fora |
|---|---|---|---|---|---|
| uma constante em um corpo | 54.002 | 1 | 1 | 1 | **1** |
| uma linha no topo | 54.002 | 54.001 | 54.001 | 54.001 | **0** |
| uma função nova, chamada uma vez | 54.003 | 51.572 | 51.301 | 26.911 | **2** |
| uma linha no topo, 181 programas do repositório | 1.426 | 1.237 | 1.224 | 1.224 | **0** |

O que estragava era o `arquivo:linha:coluna` das mensagens de parada, e depois o número da função chamada. Cada
um entrava em milhares de resultados e não mudava o que nenhum deles faz.

**Feito no rebaixamento.** A obra de uma função já nomeava pelo lugar na própria lista o que ela chama, as
variáveis, os textos e as mensagens; o número do programa só entra na união. Faltava o lugar. Uma mensagem de
parada agora guarda o arquivo e a distância em bytes até o começo da função, e a linha só é contada por quem lê a
mensagem (`MirMsg`, em `mir.h`). Não montar textos que quase nunca são lidos também poupa tempo: no `reached`,
com 1 operário, 9% dos ciclos com `--run` e 7% com `--emit-c`. O C gerado é o mesmo. (As tabelas das seções 1 e
2 são de antes disso.)

`MODAL3_FACTS=ARQUIVO` escreve o resumo do que a obra de cada função deu, e `src/v3/tests/facts_diff.py` edita
cada programa do repositório e exige que nada mude sem motivo:

| Edição | Funções, em 228 programas | Mudaram | Sem motivo |
|---|---|---|---|
| uma linha no topo | 1.584 | 4 | 0 |
| uma função que ninguém chama, no topo | 1.584 | 4 | 0 |
| a mesma, no fim | 1.584 | 0 | 0 |
| um erro que ninguém devolve, no topo | 1.584 | 4 | 0 |
| um arquivo com mais um erro, importado primeiro | 1.584 | 4 | 0 |

As 4 têm o próprio lugar num texto do programa (`site`), e a saída delas muda mesmo.

**Um erro é o seu nome** (decisão do dono, 23/12/2026). O número que o programa carrega vinha da ordem em que os erros são
declarados: 59 dessas funções mudavam com qualquer coisa escrita acima. Agora ele é um hash do nome e do arquivo onde
o erro foi escrito, visto da pasta do programa (`sema/module.c`).

- Dois nomes podem dar o mesmo número: em cem mil erros, são 8 pares. Os dois são calculados de novo até cada número ser
  de um só, antes de checar o primeiro corpo. Nenhum programa sai errado por acaso.
- O `print(e)` era um teste por erro do programa, em cada função que imprime um. Agora é uma instrução (`err_name`) que
  procura numa tabela só. Um programa com 200 erros e 2.000 funções que imprimem um: de 171 para 21 ms, da checagem à saída.
- O número antigo era cortado em 32 bits. Com mais de 256 arquivos, dois erros diferentes eram o mesmo valor, e
  `if e == bad` tomava o lado errado. A v2 não tem esse defeito.
- O nome impresso é o mesmo de antes, e dois erros de mesmo nome em arquivos diferentes continuam diferentes.

`tests/error_names.py` cobra isso com 300 arquivos e com cem mil erros num arquivo, na ordem direta e na contrária.

**O que uma obra leu, anotado pela porta (regra 4), no rebaixamento.** Uma obra só recebe algo do resto do
programa pela porta `typed_*` (`sema/typed.h`), e é a porta que anota o que entregou (`sema/reads.c`). Quem
escreve a obra não declara nada, então não há como esquecer. Seis leituras passavam por fora e agora passam por
ela: o corpo de quem é chamado (escreve no parâmetro?), quatro nomes procurados direto no escopo e a linha de um
`site`. O juiz achou mais duas: o número de um tipo em `typeof(x).id` e a lista de todos os erros em `print(e)`, que hoje não é mais lida.

Cada declaração lida entra na chave pelo que ela **mostra aos outros**: como está escrita, fora o corpo; os
tipos; o layout ou o valor; e o que a checagem achou do corpo (o que devolve quando ninguém escreveu, se sempre
volta, que parâmetros escreve, o que captura). A chave de uma função é o próprio texto mais isso.

`src/v3/tests/keys_diff.py` é o juiz (regra 5). Ele tira cada linha de cada programa, uma por vez, e sorteia
outras edições. Compila tudo do zero e exige que a mesma chave dê o mesmo resultado:

| 221 programas, 25.149 edições que compilam | Funções |
|---|---|
| compiladas | 173.328 |
| refeitas pela chave | 12.983 |
| que saíram mesmo diferentes | 9.390 |
| mesma chave e resultado diferente | **0** |
| que só a checagem sabe que mudaram | 19 |

As 19 são o que falta anotar na checagem: um valor que passa por outra constante, e se uma falha devolve a arena.
Em `reached`, com 54.001 funções, mudar o corpo de uma refaz 1; trocar o nome de um parâmetro refaz 2, ela e
quem a chama. Sem ninguém pedir as notas, a compilação com 1 operário ficou 0,8% mais lenta (350,6 e 353,5 ms),
e com 4 não deu diferença.

**O que a checagem de um corpo leu, anotado onde os nomes são procurados.** Aqui não há porta: a checagem lê as
declarações direto. Mas um corpo só alcança o resto do programa pelos nomes que estão nele, e todo nome passa por
`scope_find`. É ali que fica a nota (`sema/checked.c`), e quem escreve a checagem não declara nada.

O que se guarda são as **perguntas**, não as respostas: este nome, neste escopo. Guardar só o que foi achado erra
no caso de um nome que não existia e passou a existir, porque não houve achado para comparar. Para usar uma
checagem guardada, fazem-se as mesmas perguntas ao programa de agora; se o texto do corpo e as respostas são os
mesmos, ela vale. Uma resposta é o que a declaração mostra aos outros, até o último struct que há dentro dela.

Sete perguntas não são um nome num escopo e têm nota própria: o que a checagem achou de outra função (o tipo que
ninguém escreveu, a cláusula seguinte), a linha de uma declaração, a linha do próprio corpo, se um nome solto é
membro de algum struct, se um `.*` pode trazê-lo, o `type` da std e a função dada a uma especialização.

O resultado comparado é tudo o que a checagem deixa: o que se sabe de cada nó, as mensagens e o que fica para
depois dos corpos (chamadas, escritas, visões guardadas). Por isso uma edição recusada também conta.
`MODAL3_CHECKS=ARQUIVO` escreve isso com as perguntas por extenso, `MODAL3_ASK=ARQUIVO` responde aqui às perguntas
de outra compilação, e `keys_diff.py --check` julga nos dois sentidos, a edição e a edição desfeita:

| 379 programas, 36.206 edições, 2 sorteios | Corpos |
|---|---|
| checados | 340.457 |
| refeitos pela chave | 50.739 |
| que saíram mesmo diferentes | 28.214 |
| mesma chave e resultado diferente | **0** |
| com uma pergunta que não tem nome para ser refeita | 51 |

Seis esquecimentos plantados foram todos achados. Em `reached`, das 54.001 checagens:

| Edição | Refeitas |
|---|---|
| uma linha no topo | 0 |
| o corpo de uma função | 1 |
| a assinatura de uma função | 2: ela e quem a chama |
| uma função nova no fim | 1 |

Sem ninguém pedir as notas, o tempo é o mesmo (163,9 e 164,5 ms com 1 operário; 72,3 e 71,9 com 4). Com elas, e
escrevendo o arquivo, vai a 343 ms: quem for guardar de verdade não precisa das palavras, só dos ponteiros.

O que o juiz achou além das notas da checagem, tudo já corrigido:

- O rebaixamento lia `fork_message` do `build.modal` sem anotar: mesma chave, quadro de outro tamanho. Nenhum
  programa de teste tinha um; agora há `tests/jobs/fork_text`, e o juiz edita também os arquivos ao lado de um
  `main.modal`.
- Dois structs feitos por uma função de tipo tinham o mesmo nome na chave (`pair`, para `pair(u8)` e `pair(u16)`).
- O juiz tratava uma queda do compilador como um programa recusado e o pulava. Havia duas: uma só com
  `MODAL3_FACTS`, num nó que a checagem cria, e outra que qualquer pessoa encontrava, `==` de um struct que contém
  a si mesmo (`tests/jobs/endless_struct.modal`; a v2 cai nela até hoje).

Isto prova quando um resultado guardado vale. Guardar e usar veio depois, no 6c (seção 7).

E achar o que mudou é barato. `experiments/tear/o-que-mudou.c` corta o texto em declarações, resume cada uma e
procura na tabela da vez anterior:

| Operários | 162.547 linhas | |
|---|---|---|
| 1 | 1,40 ms | 2,5 GB/s |
| 4 | 0,50 ms | 6,8 GB/s |

Somando: 0,5 ms para achar, uns 8 µs para checar, rebaixar e gerar uma função. Contra os 154 ms de então. Se quem
edita disser qual pedaço mudou, sobra a parte em microssegundos. **Esta soma era uma conta, não uma medida.** O 6c
a mediu inteira: 0,7 ms até o programa poder rodar.

## 4. A estrutura

### A fórmula

```
do zero:    T = max(caminho mais longo, trabalho / núcleos) + S
na edição:  T = achar + (obras cujo lido mudou) / núcleos + S' + remendo
```

`S` é o que um núcleo faz sozinho. Hoje são 13 de 125 ms, então nem com infinitos núcleos o ganho passa de
10 vezes. Na edição, `S'` só presta se também for do tamanho da mudança: uma união que percorre as 54 mil
funções custa milissegundos e anula o resto.

### Três planos no lugar de três fases

| Plano | O que é | Regra |
|---|---|---|
| **Fatos** | o que se sabe: a árvore de uma declaração, a assinatura, a MIR de uma função, os bytes dela | tem um dono, um nome e um resumo do conteúdo |
| **Obras** | o cálculo de um fato a partir de outros | só lê o que está congelado e anota o que leu |
| **Cortes** | o pedido: erros, `--sig`, C, código na memória, executável | puxa só os fatos de que precisa |

Front-end, middle-end e back-end continuam como **nomes de contratos**: que forma tem o fato e quem o confere.
Deixam de ser barreiras no tempo. Uma função pode estar virando bytes enquanto outra ainda é checada, como já
acontece hoje entre alcance e rebaixamento.

### Cinco regras para um fato

1. **Nome, não número.** Quem é chamado, um tipo, uma mensagem: pelo nome. O número é dado depois, na união.
2. **Lugar fora do resultado.** Ele fica numa tabela ao lado, contado a partir do começo da declaração.
3. **Resumo do que saiu.** Se o resultado refeito é igual ao antigo, quem depende dele não é refeito.
4. **O lido é anotado pelo motor**, não por quem escreve a obra. Dependência declarada à mão se esquece.
5. **Do zero é o juiz.** Um teste recompila sem nada guardado e exige os mesmos bytes, em toda edição sorteada.

As regras 1 e 2 parecem contradizer `tear-study.md` §3, que mediu nomes pelo conteúdo e desistiu. Lá a pergunta
era outra: se aceleravam uma compilação do zero, e não aceleram. Aqui o ganho é na segunda.

### O produto: o que cada obra entrega

Um fato guardado é um **produto**, e tem quatro partes. As três primeiras já existem nas obras de hoje, espalhadas;
a proposta é que todo produto tenha as quatro, com o mesmo nome em toda etapa.

| Parte | O que é | Para que serve |
|---|---|---|
| **conteúdo** | o resultado: nós checados, MIR, bytes | é o que se reaproveita |
| **face** | só o que os outros podem ler dele | se ela não mudou, ninguém mais é refeito |
| **perguntas** | o que ele leu, e onde perguntou | dizem se ele ainda vale |
| **lugar** | linha, posição, número no programa | muda sem invalidar o resto |

Exemplo: trocar `k * 2` por `k * 3` no corpo de `dobro` muda o conteúdo e não a face. Só `dobro` é refeita.
Trocar o tipo do resultado muda a face, e quem chama `dobro` volta a ser perguntado.

| Produto | Face | Perguntas anotadas | Guardado no processo aberto |
|---|---|---|---|
| declaração (texto, árvore) | a assinatura, os campos | não precisa: vem do texto | sim, em blocos |
| **resultado inferido** (`sema/inferred.c`) | o tipo | sim, com as do corpo | não: a edição de um corpo desses recomeça do zero |
| checagem de um corpo | o que escreve, se volta, o que captura | sim (`checked.c`) | sim |
| efeitos no grafo de chamadas | se para, se falha, que vistas guarda | as chamadas do grafo | sim, por grupo |
| MIR de uma função | nenhuma: só o código dela a lê | sim (`reads.c`) | sim |
| código de máquina | o tamanho e as chamadas a preencher | não precisa: vem da MIR | sim |

### A vida de um produto na edição

```
fechado --(algo que ele perguntou mudou de face)--> em dúvida
em dúvida --(mesmas respostas)--> fechado, sem refazer
em dúvida --(resposta diferente)--> refeito --(mesma face)--> para aqui
                                           --(outra face)--> quem perguntou fica em dúvida
```

Só o que está em dúvida é visitado. Do zero, todo produto começa ausente e o caminho é o mesmo, então não há dois
compiladores para manter iguais.

### O que falta para isso valer

1. **O índice ao contrário: falta.** Hoje um corpo sabe o que perguntou, mas um nome não sabe quem perguntou por ele.
   Sem isso, mudar uma assinatura obriga a repetir as perguntas de todos os corpos. O índice vai de (escopo, nome) aos
   corpos, inclusive quando o nome não existia. Até lá, mudar uma assinatura recomeça do zero.
2. **O grafo de chamadas por grupos: feito** (6c.3). Os efeitos sobem de quem é chamado para quem chama. Cada grupo de
   funções que se chamam em círculo é refeito junto, e sobe-se só enquanto a resposta mudar. No pior caso, uma função que
   todos usam, ainda é o programa inteiro.
3. **Números que não andam: feito para tokens e funções** (6c.1, 6c.2). Eles guardam o número enquanto o processo está
   aberto. O texto que sai de uso deixa um buraco, e o próximo que couber o ocupa. A ordem do programa fica numa tabela à
   parte, para a saída ser igual à do zero. O tipo não foi preciso: um corpo que cria um tipo recomeça do zero.
4. **Memória por produto, com dono e hora de soltar: feito** (6c.2 a 6c.4). Cada produto tem o seu bloco, e quem põe o
   novo no lugar solta o antigo ali mesmo, numa linha que se lê no código. **Regra do dono (23/12/2026): nenhum
   controle implícito de memória**, nem no compilador nem na linguagem. Nada de coletor, contagem de lixo ou limpeza
   que começa sozinha.

### O controle da v2, um a um

| O que a fila de fases dá | O que dá isso na estrutura nova |
|---|---|
| olhar a saída de cada fase | todo fato tem forma escrita, e dá para pedir o de uma função só |
| conferir entre fases | o fato é conferido ao ser fechado, uma vez, na obra que o fez |
| a mesma saída sempre | número só na união, em ordem fixa; ordem sorteada nos testes |
| saber onde o tempo foi | `MODAL3_PTIME=1` e `control.py`, com núcleos e tempo sozinho por etapa |
| trocar uma parte | `mir.def` alimenta VM, C e código de máquina; uma instrução nova é uma linha |
| comparar backends | o C é a referência: `cut_run_diff.sh` exige saída, erro e status iguais |
| parar no meio | um corte que pede menos (`--check`, `--sig`) |

O que se perde: ler o compilador de cima a baixo na ordem em que ele roda. O remédio é rodar com 1 operário, em
que a ordem é fixa e o depurador anda em linha reta.

## 5. O corte, feito

`modal3 --run ARQUIVO` (`src/v3/mir/cut.c`). Sem compilador C, montador, ligador nem arquivo. `--backend c --run`
compila pelo C, para um programa que roda por muito tempo. Onde o corte não cobre (arm64), `--run` vai pelo C sozinho.

1. Uma obra por função: o código é escrito da última instrução para a primeira (`x64.c`), e o lugar de cada valor é
   decidido no caminho (`backward.c`; até 28/12 era um plano à parte, `regs.c`). As chamadas ficam anotadas.
2. Um núcleo soma os tamanhos: 0,15 ms.
3. Uma obra por função copia o código para o lugar e preenche as chamadas.

| `reached`, 54.001 funções | Bytes | 1 operário, ms | 4 operários, ms |
|---|---|---|---|
| Todo valor na memória, um stencil por instrução (até 23/12) | 11,3 MB | 17,7 | 7,0 a 8,4 |
| Valores em registradores (24/12) | 5,2 MB | 36,3 | 10,5 a 13,4 |

**O código gerado.** A meta do passo 5 era até 3 vezes o `gcc -O1` nos laços.

| Programa | antes | agora | `gcc -O1` | `gcc -O2` |
|---|---|---|---|---|
| Collatz até 300 mil | 500 ms | 86 ms | 58 (1,5 vez) | 51 (1,7) |
| laço sobre 100 mil `u32`, 200 vezes | 335 ms | 61 ms | 54 (1,1) | 22 (2,8) |
| `fib(35)` | 144 ms | 45 ms | 3 | 0,6 (o GCC desfaz a recursão) |

### Onde fica cada valor

O trecho entre duas chamadas é a unidade: uma chamada não deixa nada nos registradores.

- **O valor que atravessa uma chamada** tem um lugar no quadro. Toda escrita vai também para lá, e cada trecho o
  carrega uma vez, antes do laço sem chamadas que o lê.
- **Os outros valores** existem só no registrador. Um laço sem chamadas tem os 11 registradores para ele, não
  importa o que a função faz em volta.
- **O que a instrução pode dizer sozinha** não ocupa registrador: um número, um endereço do quadro, uma soma ou um
  produto por 2, 4 ou 8 dentro de um endereço.

O plano é um passe para a frente, um para trás e um pelos pontos onde um valor começa. Nenhum repete até parar de
mudar. Se faltar registrador, fica na memória o valor menos lido, e uma leitura dentro de um laço vale 8 vezes a de
fora. A chamada de si mesma no fim da função vira um salto, a não ser dentro de um laço. A divisão por um número
conhecido vira um produto.

**O preço.** Fazer o código de uma função custa cerca de 0,6 µs, contra 0,25 dos stencils. São 3 a 5 ms a mais em 54
mil funções, e nada que se meça numa edição (0,8 ms nos dois, lado a lado).

**O que falta para chegar ao `-O2`:** o mesmo endereço e a mesma conferência de índice calculados duas vezes na mesma
volta, os argumentos passados pela memória e a expansão em linha.

**Provas.**

- `cut_run_diff.sh` compara saída, erro e status com o backend C, com 1 e 4 operários e duas ordens
  sorteadas: 228 programas, 0 diferentes. O C, por sua vez, é igual à v2 nos 205 que as duas rodam e em que ela serve de
  referência.
- ASan e UBSan em 370 arquivos, entre os que rodam e os recusados, e ThreadSanitizer nos mesmos e nos três
  grandes: nada.
- Pilha cheia de lixo antes de rodar: a saída não muda em arquivo nenhum. Nenhum deles lê registro que não
  escreveu.
- `regs_diff.py` sorteia programas com muitos valores vivos ou com poucos, cada um lido pela última vez num ponto
  qualquer. Compara com o interpretador, que não tem registradores, e repete com um valor errado posto em todos os
  registradores a cada chamada (`MODAL3_CUT_POISON`). Mais de 30 mil programas, 0 diferentes. Nove mudanças erradas
  postas de propósito no plano e no código: oito foram vistas, e a nona só deixa um laço mais lento.
- A divisão por número contra a do processador: 75 milhões de contas, 0 erradas.
- Quando o corte ainda era por stencils, nove falhas plantadas. Seis foram vistas numa amostra dos programas, e uma pelo programa feito para ela, que
  estava fora da amostra. Uma não era falha. A última (cópia de 2 bytes) não era vista por programa nenhum, e
  agora é, por `copy_sizes.modal`.

**Limites.** Só x86-64. Rodado em Linux; o código prevê macOS, onde nunca foi compilado. Em arm64 o programa vai pelo C. Não
grava executável. Uma função de mais de 1 GB de quadro é recusada.

## 6. O que outros fazem

- **Build systems à la carte** ([Mokhov, Mitchell e Peyton Jones](https://www.microsoft.com/en-us/research/publication/build-systems-a-la-carte/))
  separa a ordem em que as tarefas rodam da decisão de refazer cada uma. As regras 3 e 4 são de lá e do Shake.
  **Guardar resultados com o que leram não é novidade nossa.**
- **rustc** ([guia](https://rustc-dev-guide.rust-lang.org/queries/incremental-compilation-in-detail.html)):
  consultas com cor. Se a refeita dá o mesmo resultado, quem depende dela não refaz. Quem faz uma pergunta já
  em andamento espera a resposta; aqui a obra desiste, então não há impasse.
- **Zig** ([devlog de 2026](https://ziglang.org/devlog/2026/)): remenda o executável no lugar. O próprio
  compilador dele leva 36 s na primeira vez e de 228 a 288 ms em cada edição. É a prova de que o caminho
  funciona em programa grande. O texto de Matthew Lugg sobre o interior do mecanismo não abriu, então nada dele
  foi usado.
- **TypeScript 7** ([anúncio](https://devblogs.microsoft.com/typescript/announcing-typescript-7-0/)): checa com
  4 operários que não dividem o que descobrem e repetem trabalho em comum. Vai de 7,7 a 11,9 vezes mais rápido
  que a versão 6, somando a troca de linguagem. O anúncio avisa que mudar o número de operários pode, raramente,
  mudar o resultado. Aqui isso é erro, e `jobs_diff.sh` existe para vê-lo.

O que não vi junto em nenhum deles: checagem, rebaixamento e código de máquina como obras do mesmo motor, com
os mesmos bytes para qualquer número de operários. Não procurei o bastante para dizer que ninguém faz.

## 7. Roteiro

Cada passo se fecha com uma medida, e nenhum muda a linguagem. **A ordem que vale hoje é a de [v3.md](v3.md) §11**, que
põe outros passos entre estes. Aqui fica o que cada um é.

| | Passo | Fecha quando | Depende |
|---|---|---|---|
| 1 | O corte em memória | feito | |
| 2 | Lugar e número fora do resultado (regras 1 e 2) | feito no rebaixamento; na checagem, o resumo não tem lugar, mas os nós guardam o índice do símbolo no arquivo | |
| 3 | `specs`: unir corpos e fechar o grafo em obras | feito em parte: 19% menos tempo; 18% com um núcleo só, e não os 15% pedidos (seção 1) | |
| 4 | Menos instruções no rebaixamento | 3 µs por função; hoje 3,4 | |
| 5 | Registradores por região no corte | feito: 1,1 e 1,5 vez o `gcc -O1` nos dois laços medidos; o pedido era 3 (seção 5) | |
| 6a | Anotar o que cada obra lê, no rebaixamento | feito: 0 erros em 173 mil funções (seção 3) | |
| 6b | O mesmo na checagem de um corpo | feito: 0 erros em 340 mil corpos, erros incluídos (seção 3) | |
| 6c | Guardar e usar de novo, num processo que fica aberto | feito para o corpo de uma função: 0,5 ms até as mensagens e 0,7 ms até poder rodar em `reached`, com os bytes de uma compilação do zero (abaixo) | |
| 6d | Guardar em disco | só se medir que vale: hoje um programa comum compila do zero em 0,5 ms | 6c |
| 6e | Assinatura, campo e arquivo importado sem recomeçar: o índice de quem perguntou | mudar a assinatura de uma função de `reached` refaz só quem a usa | 6c |
| 7 | Remendar o programa em memória | menos de 100 µs depois de achada a mudança | 6c, dono |
| 8 | Achar a estrutura do texto com instruções vetoriais | 5 ns por byte | |

O passo 7 não reserva espaço vazio, que o EXP-15 descartou. A função que cresceu vai para o fim, e no lugar
antigo fica um salto. Só vale para rodar enquanto se escreve; o executável entregue é sempre recompactado.

**Por que um processo aberto antes do disco** (decidido por Claude, à espera de revisão). A meta é menos de 2 ms
com 54 mil funções. Ler do disco e religar o resultado de todas deve gastar isso sozinho (é uma conta, não uma
medida). Num processo aberto, o que não mudou não é nem tocado. O passo 3 entra como condição porque a união dos corpos e o
grafo de chamadas ainda percorrem o programa inteiro a cada vez.

### O passo 6c, aprovado em 23/12/2026

O que se sabe antes de começar:

| Pergunta | Medida |
|---|---|
| Achar o que mudou num arquivo de 3,4 MB | 0,58 ms com um núcleo: lê de novo e compara com o que está na memória |
| Corpos checados de novo por edição | 1,4 em média (25.289 em 18.119 edições) |
| Funções rebaixadas de novo por edição | 0,6 em média (3.568 em 5.637 edições) |
| O que hoje percorre o programa inteiro em `reached`, mesmo sem nada mudar | lista e união dos corpos, números, lugares: mais de 10 ms |

Refazer é barato. O caro é tudo o que percorre as 54 mil funções, e a causa principal é o número do token: um
token a mais desloca o de todas as declarações seguintes. Proposta:

- **O texto novo vai para o fim.** A declaração mudada é escrita depois do fim do texto e dos tokens, e o que
  não mudou guarda o seu número. Uma tabela pequena diz em que ordem os trechos aparecem no arquivo; só a
  linha e a coluna de uma mensagem precisam dela.
- **Primeiro, só edições dentro de um corpo.** Mudar uma assinatura, um struct ou uma declaração do arquivo
  recompila do zero (111 ms em `reached`), até as perguntas da seção 3 mostrarem que não é preciso.
- **O grafo só se fecha de novo se mudou o que os outros leem do corpo**: se para, se falha, o que escreve, que
  vistas guarda.

| | Parte | Fechou com |
|---|---|---|
| 6c.1 | Trecho novo no fim, com a tabela de ordem | 0 diferenças em 14.526 edições encaixadas |
| 6c.2 | Checar só o corpo mudado, com as mensagens guardadas por corpo | igual ao zero; 0,5 ms em `reached` (o pedido era 1) |
| 6c.3 | Refazer no grafo só os grupos que a edição alcança | igual ao zero, também quando o efeito muda; 2,4 → 0,6 ms |
| 6c.4 | Rebaixar e codificar só o que mudou | os mesmos bytes por função, fora o lugar; 0,7 ms ao todo (o pedido era 2) |

### Como ficou

`modal3 --open --check|--run ARQUIVO` compila, responde e fica. Cada linha na entrada pergunta de novo, sobre o arquivo
como está. A resposta termina numa linha que diz o que foi refeito e em quanto tempo (`serve.h`).

| Edição de um corpo, mediana e máximo (`--run`: até o programa poder rodar) | `--check` | `--run` |
|---|---|---|
| `reached`, 54 mil funções | 0,52 (1,44) ms | 0,71 (1,09) ms |
| o corpo passa a chamar mais uma função | 0,57 (0,73) ms | 0,77 (1,05) ms |
| o mesmo, com um erro tratado: o grafo tem de ser fechado | 0,62 (1,04) ms | 0,78 (1,58) ms |
| do zero, `reached`, 4 operários | 62 ms | 120 ms |

Quase tudo é ler o arquivo de novo e achar a diferença. Compilar do zero não ficou mais lento: as instruções são as
mesmas, a menos de 0,1%.

**A memória** é a do programa mais a das funções editadas. As mesmas 10 funções editadas 1.600 vezes: 174 MB no começo
e no fim. 200 funções diferentes somam 6 MB. Texto, tokens e árvore ficam em blocos dentro do mesmo vetor
(`base/blocks.h`), então o número do token não mudou e ler um token não ganhou nenhum passo.

**O grafo por grupos** (`sema/effects_again.c`). A resposta de uma função é feita do que ela tem e das respostas de
quem ela chama. Refazem-se as da edição, depois quem as chama, e para onde a resposta sai igual. Um grupo recomeça do
vazio, porque um «falha» que só o círculo sustentava não pode ficar. Os grupos têm uma ordem, quem é chamado primeiro;
uma chamada contra a ordem move só os grupos entre as duas pontas (Pearce e Kelly, 2006). Uma edição que faz ou desfaz um
círculo fecha o grafo inteiro, como antes.

**O que recomeça do zero**, no mesmo processo: qualquer mudança fora do corpo de uma função; outro arquivo do
programa mudado, sumido ou surgido onde não havia; um arquivo com erro de sintaxe ou de nome; um `build.modal`; um corpo que cria um
tipo, ou de uma função sem o tipo do resultado escrito. Nas edições sorteadas dos exemplos do repositório, de 27 a 30%
são respondidas no lugar: muitos são provas de erro, e o sorteio quebra a sintaxe. Em programas gerados que compilam, todas as que são de um corpo só.

**O juiz** (`tests/edit_diff.py`) edita, pergunta ao processo aberto e compila do zero. Mensagens, saída, status e o
código de cada função têm de ser iguais, e uma edição que refaz mais do que o seu limite falha, mesmo que acerte. O
grafo e o código guardados são refeitos à parte e comparados. Dezesseis falhas plantadas foram vistas. Uma falha
verdadeira ele não via, porque só editava um arquivo: **a edição de um arquivo importado era ignorada**, e a resposta
antiga voltava como certa. Os programas gerados agora importam um segundo arquivo, que muda, some e volta.

**O programa roda num processo filho.** Criá-lo custa mais que a edição inteira num compilador de 190 MB: `reached`
leva de 5,4 a 5,6 ms da gravação ao fim do programa. Tirar a memória do compilador da cópia não foi adotado em 23/12,
porque rendeu 0,5 ms. Medido de novo em 24/12, com registradores, rende 1,1, e com o mapa duplo 1,6: é o passo C3 de
[v3.md](v3.md) §15.6. A entrada do programa é vazia, porque a do processo é por onde se pergunta.

## 8. Decisões do dono

Em 23 e 24/12/2026:

- **Guardar o resultado das obras** (passo 6): sim. Troca o mecanismo do cache incremental do estudo.
- **O corte como o modo de rodar**: sim. `--run` gera código de máquina na memória, `--backend c --run` vai pelo
  C, e o que o corte não cobre vai pelo C sozinho.
- **O tipo de um resultado que ninguém escreveu, em círculo** (`tear-study.md` §7): exige-se o tipo, na forma que
  já existe (`u64 fat(u64 k): ...`), sem sintaxe nova. Avaliar os valores fica só para sugerir o tipo na mensagem.
  Feito na v3.

- **Código em inglês**: nomes, comentários e arquivos. Nada de português no código.
- **Memória**: nenhum controle implícito por agora. Toda memória tem dono e um ponto escrito em que é solta.
- **Depois do artefato «A face é a arquitetura»** (as posições que Claude propôs, aceitas pelo dono):
  1. na edição, uma função lê da outra só a **face de sentido**; nenhum corpo é copiado;
  2. «igual ao zero» inclui os bytes de cada função, fora o lugar, até o fim do 6c.4. Volta à mesa com a expansão em linha;
  3. bytes por **preço**, e não por teto, quando houver otimizador; o total da v2 fica de conferência;
  4. nada de compilador dentro do programa entregue;
  5. a memória que a edição troca fica em **blocos**, soltos na linha que os troca;
  6. o juiz cobra também o **trabalho**: uma edição que refaz mais do que o seu limite falha, mesmo que acerte.
- **Erro identificado pelo nome**: sim, e feito (seção 3). O dono falou só de erros; o número de um tipo fica como está.
- **Passo 6c**: aprovado como desenhado na seção 7, com o trecho editado no fim do texto na memória, o índice de quem
  perguntou, o grafo por grupos e os números que não andam.
  Feito, menos o índice: ele só serve a edições fora do corpo de uma função, que recomeçam do zero. Ficou como passo 6e.
- **Codificação direta no lugar do stencil** (passo 5): confirmada em 24/12. O texto da compilação
  convergente põe a codificação direta como regra e o stencil como reserva; `docs/v3.md` §4 dizia stencils. Um stencil
  lê e escreve na memória em posições fixas, e um para cada combinação de registradores seriam milhares. O stencil
  fica no X1 e na divisão com sinal por uma variável. O custo da escolha: uma instrução nova em `mir.def`, que tinha
  código sozinha pelo stencil, agora pede também o seu em `x64.c`.
  O que vem depois está em [v3.md](v3.md) §15.

À espera (a lista inteira está em [v3.md](v3.md) §12):

- **Tipo identificado pelo nome**, no lugar do número: muda o que `typeof(x).id` mostra. Hoje um programa que lê esse
  número não pode ser guardado de uma edição para a outra.
- **Remendo em memória** (passo 7): dois programas com o mesmo texto teriam bytes diferentes na memória, conforme
  as edições. A saída deles é a mesma.
