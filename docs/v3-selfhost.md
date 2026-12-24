# Modal v3 · O plano de 17/12: um compilador escrito em Modal

> **Este não é o plano em execução.** A v3 está sendo construída em C, sobre o motor Tear: ver [v3.md](v3.md). Este
> texto é de 17/12/2026, de antes da construção, e fica como estudo do que vem depois da troca: o compilador escrito
> em Modal, a semente, os alvos, os certificados e o arquivo de cache.
>
> O que já foi superado está em [v3.md](v3.md) §5 («Onde duas decisões se contradizem») e §10. Em especial: a v3 tem
> backend C; o grafo de produtos vive na memória de um processo aberto; a compilação assentada (§3), com a chamada
> inteira, não passou no limite, mas a escolha por fatia passou e entra na v3; o layout estável (§4.5) só foi simulado;
> `view` e `pages` (§4.1.2) entram na v3, e não antes na v2; o orçamento da compilação conta hoje os passos da v3, e não
> os da v2 (§8.2, item 1), à espera do dono; e nenhuma limpeza de memória ou de cache começa sozinha.
>
> «A v2» e as linhas citadas são as de 17/12. Os relatórios citados (`ledger/`, `step2/`, `scratchpad/`) ficaram fora do
> repositório. Onde o texto diz «este plano» ou «a v3», leia «a v3 em Modal».


Status: 17/12/2026, revisado com as decisões do dono, a rodada do swarm, a conferência individual de cada afirmação (§9.1) a segunda etapa, que preencheu sete lacunas (§2.3, §3.2, §4.1.1, §4.8, §4.9, §4.10; §9.3), e a terceira rodada de decisões do dono (§8.1). **Só plano.** Nada aqui está implementado, e a v2 continua sendo o compilador. Este documento junta o que a v2 mediu em [study.md](study.md) §7 e §8, o caminho de self-hosting de [development.md §9](development.md) e o modelo de falhas de [guards.md](guards.md). A partir disso, propõe uma arquitetura nova, com um conceito próprio, e as fases para chegar nela sem perder a v2 no caminho.

**Pedido do dono (17/12/2026).** Uma estrutura de compilador nova, muito mais otimizada, eficiente e rápida que a v2. Os eixos são:

- desempenho;
- reprodutibilidade;
- extensibilidade;
- leveza;
- segurança, com a meta de nove noves de tolerância a falhas;
- controle do desenvolvedor.

O compilador é extensível e construído por ele mesmo. A refatoração também é o lugar de experimentar conceitos novos, entre eles um método de execução além do AOT e do JIT.

**Regra deste plano.** Cada proposta diz o número que a v2 já mediu, a meta, como medir e quando desistir. Uma proposta sem teto medido entra como experimento, não como decisão. «Mais rápido que o mercado» só vale onde há medida contra GCC, Clang, Zig ou outro compilador, na mesma máquina e com a mesma carga.

**Decisões do dono (17/12/2026).**

1. **Mesma linguagem, outro compilador.** Toda a sintaxe e todas as mecânicas da v2 valem 1 pra 1 na v3. O que se refatora é a forma de implementar. Nenhuma proposta deste plano pode pedir anotação, palavra ou regra nova; onde um conceito precisaria disso, ele é derivado pelo compilador ou fica fora.
2. **Nove noves para os dois:** o compilador não gera código errado, e os programas gerados continuam de pé apesar das falhas (§5.5).
3. **Ordem:** primeiro o grafo de produtos, depois o frontend em Modal. Revisado na segunda rodada de decisões: o grafo é feito já na v3, em Modal (fase 2), e não na v2 (§8.1).
4. **Extensões geram código para o núcleo,** com certificado conferido pelo núcleo (§5.3).
5. **Sem backend C na v3.** A v3 tem só o nativo. A referência passa a ser o interpretador da MIR, e a v2 em C fica como estágio 0 do bootstrap e como oráculo do 1 pra 1.

**Ênfase do dono:** um método de compilação e execução próprio, **além** do AOT e do JIT, no extremo do desempenho, **sem cache bomb**: o cache não pode consumir gigabytes. Equilíbrio entre velocidade, disco e memória é requisito, não detalhe (§3.1).

---

## 1. O que a v2 ensinou, em números

A v2 tem 66.681 linhas de C (`src/v2/compiler` e `main.c`, sem os headers de stencils gerados; com `tests/` e `tools/`, 74.825), um binário estático de 6,4 MB (2,43 MB sem símbolos: 62% do arquivo é DWARF e tabela de símbolos, 55,5% só DWARF) e 544 linhas de std em Modal. As medidas abaixo são de 17/12/2026, num Ryzen 3 3200G, e estão detalhadas em [study §7.2](study.md#72-onde-o-tempo-vai-hoje-medida-de-17122026). As linhas novas desta revisão vêm da rodada do swarm de 17/12 (§9); a máquina estava carregada por outras sessões, então valem as razões medidas na mesma sessão, e não os valores absolutos. Os relatórios mediram com carga de 6 a 12 e melhor de 5 a 25 execuções; cada número tem a fonte, o N e o método na conferência individual de 17/12 (§9.1).

**Nomes dos programas.** `big` sem qualificação é o gerador do study §7.2, com 16.384 funções. O `bench.sh` tem outro `big` e o `reached`, ambos com 54.000 funções e 3,4 MB de fonte; onde o plano usa esse `big`, ele é escrito «`big` do `bench.sh`».

| O que se mediu | Número | O que isso decide na v3 |
|---|---|---|
| A emissão é 71% do build de `big` (16.384 funções) | 166,7 de 233,8 ms | O alvo número um é a emissão, não o parser |
| Código emitido e jogado fora pelo `shake` | 53% em `big`, 8,3% em `reached` e 6,2% nos exemplos | Emitir depois de saber o que sobra (E8) |
| Rodadas de `mir_optimize` que não mudam nada | 57% das rodadas nos exemplos | Otimizar ao construir, e não em rodadas (E1) |
| Custo por função pequena em `reached` (54.000 funções) | 3,85 µs: lowering 1,33, otimização 0,54, emissão 1,98. São spans sob carga; a soma bate com a sonda `rdtsc` do §7.2, a divisão por fase não | Lowering e otimização valem para os dois níveis; só a emissão muda com o nível (§4.4) |
| Stencils contra registradores em `reached` | Emissão 0,97 contra 1,98 µs por função (2,0 vezes, e não 5); executável 2,09 vezes maior | Dois níveis de emissão, decididos pela colheita; o nível frio nunca recebe laço (§4.4) |
| Até a MIR otimizada, por fase, em `reached` | Scan 4%, parse 10%, check 27%, lowering 21%, otimização 9% | A checagem (27%) pesa quase tanto quanto lowering e otimização juntos (30%): ela também é produto (§2) |
| O link no build | De 1,5% a 6% | O link não é o gargalo do build frio. Ele vale na edição e na entrega |
| Laço inline num `main` que chama | De 4,1 a 8,9 vezes mais lento que numa função sem chamadas | O alocador precisa ver o laço, não a função (X0) |
| Checagem da pilha em cada chamada | No backend C, `fib(35)` cai de 17,8 para 0,6 ms com a página de guarda. No nativo, tirar a checagem não ganha nada medível (66,1 contra 67,7 ms) | Sem backend C, a guarda entra só se ganhar em tamanho de código ou na pilha por tarefa (§4.6) |
| Ordem dos laços no produto de matrizes | 3,6 vezes na soma da varredura no GCC, 16 vezes no pico (n = 512), e só 1,16 vez no nativo; a melhor ordem muda com o tamanho e o backend | A decisão rende mais que o valor: base do assentamento (§3) |
| O mesmo fato escrito em muitos lugares | `MIR_MOVE` em 7 arquivos e 37 lugares, 14 deles `case MIR_MOVE` (17/12) | Um fato, uma fonte (§2.1) |
| Cache por produto (F2, CACHE-03, R107) | Edição no build nativo com 4.096 funções: de 26,4 para 14,1 ms | O cache é o centro da arquitetura, não um acessório |
| Tamanho do cache | 330 B por função com corpos reais; 4,18 MB para um executável de 246 B (o `big` do `bench.sh`, cujo `main` alcança 3 de 54.000 funções), porque guarda funções que o `shake` descarta | Orçamento com teto e regra de custo: sem cache bomb (§3.1) |
| A chave do cache leva linha e coluna | Uma linha de comentário no topo regenera 4.096 de 4.096 funções | Nenhuma posição nem SymId na chave (§3.1, §4.5) |
| O backend C emite da árvore, não da MIR | É hoje o único oráculo independente de `lower.c` (9.203 linhas) e `opt.c` | Sem C na v3, um avaliador de árvore à parte faz esse papel (§5.5) |

**A lição geral.** O que custa na v2 não é a linguagem, e sim três hábitos herdados do C:

1. decidir cedo demais, emitindo antes de saber o que sobra e otimizando antes de saber o que muda;
2. escrever o mesmo fato em vários lugares;
3. tratar o resultado de cada fase como estado global, e não como produto com chave.

A v3 é desenhada para não ter esses três hábitos.

---

## 2. O conceito: o compilador como grafo de produtos provados

A proposta tem um nome de trabalho: **grafo de produtos provados**. O compilador não é uma sequência de fases que passam estado adiante. É um conjunto de **produtos**, e cada um deles:

- é uma função pura das suas entradas;
- tem uma chave de conteúdo, um hash das entradas que ele de fato leu;
- guarda o log do que perguntou ao resto do programa, que é validado antes de reaproveitar o produto (o desenho do F2, R75);
- carrega uma **prova** ou um **certificado** do que garante (efeitos, limites, equivalência), que outro produto pode consultar sem refazer a análise.

Um build é pedir o produto `executável(entrada, alvo, plano)`. O compilador calcula só o que falta, na ordem que as dependências pedem. O modo de checagem, o LSP, o cache em disco, o cache compartilhado entre máquinas e o build limpo são **o mesmo mecanismo**, com memórias diferentes.

O que já existe no mercado e o que muda:

- **Consultas com memória** (Salsa no rust-analyzer, consultas do `rustc`): calculam por demanda. A chave é a identidade da consulta; o conteúdo só entra como impressão digital do resultado, para o corte antecipado (red/green). O resultado não traz prova. O vocabulário vem de *Build Systems à la Carte* (Mokhov, Mitchell e Peyton Jones).
- **Endereçamento por conteúdo** (Unison, Bazel): a chave é o conteúdo. O Unison faz hash por definição, sobre a árvore; o Bazel, por ação, com as saídas num armazém por conteúdo. Nenhum dos dois chega ao código de máquina por função.
- **Na v3** a chave é o conteúdo, a granularidade é a função, o produto chega ao código de máquina, e cada produto traz a prova que os outros consomem. A ficha de efeitos (C1, C4), a posse (§2.6) e os limites provados (`known_bounds`) deixam de ser análises refeitas por fase e viram produtos como os outros.

### 2.1 Um fato, uma fonte

É a aplicação 1 de [development §9.4.1](development.md#941-doing-more-with-less-every-fact-written-once), elevada a regra de arquitetura:

- **Uma instrução da MIR é uma função Modal.** O interpretador a executa, o fold a avalia em compilação e a ficha de efeitos sai da assinatura. O stencil é essa função compilada pelo próprio backend nativo. Hoje são 7 arquivos por instrução; a meta é 1.
- **Um nó da árvore é uma variante de união** (U2, R84), e os percursos são gerados por `field(v, i)` sobre as variantes.
- **Um diagnóstico é um valor de erro** com dados, e não uma chamada montada à mão.
- **Uma tabela é dado:** palavras-chave, precedências, codificação de instruções e campos de ELF e Mach-O. O que procura na tabela é gerado em compilação.

**Métrica:** o número de lugares tocados para acrescentar uma instrução, um nó ou um diagnóstico. A meta é 1. **Freio:** uma derivação que gere código mais lento que o escrito à mão não entra.

### 2.2 Três tempos e um quarto

A v2 tem dois tempos: compilação (comptime) e execução. A v3 tem quatro, todos explícitos:

| Tempo | Quem roda | O que produz |
|---|---|---|
| comptime | A VM da MIR dentro do compilador | Valores, tipos e escalonamentos (produtos) |
| build | O compilador | Versões provadas equivalentes de cada núcleo quente, e o resto em um nível só |
| **assentamento** | O programa, nas primeiras chamadas | A escolha medida entre as versões, sem gerar código |
| execução | O programa | O trabalho, com a escolha já fixa e só de leitura |

O assentamento é o método de execução além do AOT e do JIT (§3).

### 2.3 Diagnósticos, checagem e LSP sobre o grafo

Esta seção diz como §2 («checagem e LSP são o mesmo mecanismo») e §5.5 («lista completa de diagnósticos, byte a byte») se cumprem. Primeiro o que a v2 tem; depois o desenho; depois a latência.

#### O que a v2 tem (medido)

| O quê | Número | Onde |
|---|---|---|
| Chamadas que emitem diagnóstico | 320 em sema e backend (check.c 253, module.c 32, native/emit.c 17, resolve.c 9, comptime.c 7, c/emit.c 2), 73 no parser e no scanner (65 formatos distintos), 41 `parser_consume` com mensagem (38 distintas): cerca de 434 chamadas e 410 formatos distintos | conta por script sobre `src/v2/compiler` (§ Evidências) |
| Quantas só no build | 19 estão no backend (`native/emit.c` 17, `c/emit.c` 2): o modo de checagem não as alcança | idem |
| Quantas podem ser aviso | 8 chamadas (3 com nível fixo, 5 com nível calculado); aviso só é impresso com `--warn` | `cx.c:652` |
| Como o span é guardado | Um índice de token (`uint32_t`). O token tem 12 bytes, com `len` de 24 bits; linha e coluna **não** são guardadas, são recalculadas por `source_pos` só no erro. A saída imprime só o início e um `^`; o fim do span existe (`len`) e não é impresso | `scanner.h:105-116`, `cx.c:684` |
| Coluna | É em **bytes**. `s := "ãé" + zz`: `zz` sai na coluna 19; em caracteres seria 17 | `utf.modal` |
| `source_pos` supõe ordem | Guarda o último resultado em variável `static` porque «os diagnósticos chegam mais ou menos em ordem de fonte» | `scanner.c:78` |
| Quando o diagnóstico é impresso | No ato, em `stderr`, por `fprintf`. Não há lista de diagnósticos: o que existe são os contadores `cx.errors`, `u->errors`, `cx.warnings` | `cx.c:645-723` |
| Teto | 20 erros impressos, o resto só contado: «N errors (the first 20 are shown)» | `cx.h:79`, `main.c:1014` |
| Texto com posição de outro lugar | 6 formatos põem «line %d» ou «%s:%d» de **outra** declaração dentro da mensagem | `resolve.c:21,939`, `check.c:4068,6498,7741,11624` |
| Recuperação do parser | Um erro por região: `parser_error_at` liga `panic` e não repete até `parser_synchronize` (próxima linha, `;`, `,` ou `}`). Em corpos, um erro por instrução (`body5.modal`: 3 erros em 3 linhas). Corpos são produtos separados: um erro de sintaxe num corpo não esconde o tipo errado de outra função (`mix.modal`: 3 de 3). 40 funções ruins dão «40 errors (the first 20 are shown)» | `parser.c:73-120`, `many.modal` |
| O que a recuperação não alcança | Um colchete que não fecha é erro do scanner e a unidade fica `broken`: as fases seguintes pulam o arquivo. `multi.modal` tinha 3 erros de corpo e um tipo errado; saíram só os 3 do scanner | `scanner.c:641-661`, `cx.h` (`broken`) |
| Ordem de saída | Por fase (scanner, parser, declare, check), entre arquivos pela dependência (`order_files`: «uma função de um arquivo importado é checada antes dos chamadores»), e dentro do arquivo **não** por posição: **14 de 79** arquivos de `examples/errors/*.modal` saem fora da ordem de posição. Exemplo `syntax.modal`: 5:5, 10:4, 31:5, 20:1, 25:4, 27:12, 16:17 | `run.sh:745`, script de ordem |
| Determinismo | Duas execuções sobre os 83 arquivos de `examples/errors/*.modal` dão saída idêntica (89.759 B) | `cmp` |
| Corpus de erros | 83 arquivos, 79 com erro, 365 diagnósticos, 323 textos distintos. Erros por arquivo: de 0 a 20, a maioria de 1 a 4 | `all_err.txt` |
| **Cobertura dos formatos pelo corpus** | Das 414 chamadas de diagnóstico do frontend (sema 301, parser e scanner 113), o corpus de rejeição em modo de checagem alcança **227 (55%)**: sema 176 de 301, parser e scanner 51 de 113 | gcov, abaixo |
| Os testes de mensagem | `run.sh` tem 437 linhas `expect_output` ou `expect_fail`, que procuram um trecho com `grep`. Não há registro dourado da lista inteira | `run.sh` |

**Tempo do modo de checagem** (o modo padrão da v2, `./modal arquivo`; não existe `--check`). Processo frio, melhor de N:

| Caso | Tempo | Comando |
|---|---:|---|
| `hello` | 0,43 ms | `bestof 30 modal examples/run/hello.modal` |
| `mid`: 2.114 linhas, 700 funções, gerado como o `reached` | 1,93 ms frio; 1,23 ms em processo (`--repeat 200`: scan 0,104, parse 0,291, declare 0,016, link 0,014, check 0,806) | `bestof 50`; `--time --repeat 200` |
| `reached`: 54.003 funções, 3,4 MB, um arquivo | 121,7 ms frio; 109,5 ms em processo (`--repeat 20`: scan 7,8, parse 25,9, declare 3,2, link 1,8, check 70,7) | `bestof 15`; `--time --repeat 20` |
| `reached` com uma função editada, sem cache | 163,2 ms (mínimo de 10 edições, cada uma um processo) | laço de `sed` e `date +%s%N` |
| `reached` com uma função editada, `--cache` (o arquivo mudou) | 263,6 ms (mínimo de 10) | idem |
| `reached` com `--cache`, arquivo igual | 46,7 a 58,2 ms | `bestof 15` |
| `mid` editado, sem cache e com `--cache` | 3,2 ms e 4,3 ms (mínimo de 20; inclui cerca de 1,2 ms do laço de medida) | idem |
| `reached` com um erro de sintaxe ou de tipo | 123 a 135 ms, o mesmo que sem erro dentro do ruído (125 ms) | `bestof 20`, duas rodadas |

Três leituras:

1. **Não há checagem incremental na v2.** `--cache` é por arquivo: arquivo igual vira 0,4 do tempo, arquivo editado fica pior (263,6 contra 163,2 ms), porque confere e regrava o arquivo de cache inteiro (1,9 MB aqui). Isso confirma o que §1 diz do cache.
2. **O caminho com erro não custa a mais** (dentro do ruído de 125 ms). A meta «diagnóstico só custa quando há erro» já vale e tem de continuar valendo.
3. **O piso de uma edição sem varrer o arquivo todo é o `scan + parse + declare + link`** (conta: 38,7 ms em `reached`, 0,43 ms em `mid`). O `check` (70,7 e 0,806 ms) é o que o grafo corta, e dá 1,31 µs por função em `reached` (70,7 ms ÷ 54.000).

#### O desenho

**Um diagnóstico é um valor, e o valor é a saída do produto `check`, não um produto.** Os produtos continuam sendo os de §2: `check(função)` e o código por grupo. A lista de diagnósticos de uma função é parte do valor de `check(função)`, junto da ficha e da assinatura.

O valor de um diagnóstico (desenho, sem sintaxe nova; o formato é de dados do compilador, escrito em Modal como qualquer outro `struct`):

| Campo | O quê | Por que |
|---|---|---|
| `site` | A linha da tabela de diagnósticos: formato, nível e tipos dos argumentos | §2.1: um diagnóstico, um lugar. Hoje são cerca de 410 formatos espalhados por 7 arquivos |
| `nivel` | erro ou aviso | O aviso fica no valor e **o filtro é na saída** (`--warn`); assim a chave de `check` não leva a opção |
| `inicio`, `tam` | Deslocamento e comprimento **relativos ao início da função** | A chave não tem posição (§3.1). A edição acima da função não invalida o produto; o deslocamento é somado na saída |
| `args` | Os argumentos **já como texto** (nomes, tipos impressos, números), como o `%.*s` da v2 | O valor não depende de `SymId` nem de tabela de tipos viva; a saída é `formato(site)` aplicado aos `args`, byte a byte o `printf` de hoje |
| `relacionados` | Zero ou mais spans de **outros** lugares, com a função a que pertencem | Os 6 formatos com «line %d» (acima) deixam de guardar o número: guardam o span e a saída escreve a linha atual |
| `fase`, `passada`, `seq` | Em que fase e passada nasceu e a ordem de emissão dentro do produto | A ordem (abaixo) |

O que **entra na chave** de `check(função)`: o conteúdo dos tokens da função, as respostas do log (a assinatura de cada função chamada, os tipos e constantes lidos, o resultado de comptime) e a versão do compilador e das extensões. O que **não entra**: caminho, linha, coluna, `--warn`, o teto de 20, o alvo (a conferir: `layout.c` lê o alvo; se algum diagnóstico de `check` depender dele, a pergunta entra no log, não na chave).

**Por que nunca vai ao disco.** Três razões, a primeira com conta:

1. **Não paga a regra de §3.1.** Refazer o `check` de uma função pequena custa 1,31 µs (medido em `reached`, conta por função). Ler uma lista de 150 B custa 0,11 µs + 6,3 ns × 150 = cerca de 1,06 µs (ajuste de §3.1). A razão é 1,2, e a regra pede 3.
2. **Quase nunca existe.** Um produto com erro não vira código; só o produto sem erro vai ao cache, e o `check` sem erro tem lista vazia, que custa zero bytes.
3. **O texto depende de outros lugares** (os 6 formatos com linha, a cadeia «'first' returns a view of its parameter…» que nasce do log). Gravar o texto gravaria uma dependência de posição que a chave proíbe.

**Em memória, sim.** O servidor de LSP e o build guardam o produto com erro na memória da sessão, com a chave de conteúdo: uma função que não mudou e continua errada não é checada de novo, e o editor continua mostrando o mesmo diagnóstico. Isso é o que `--cache` não faz hoje (um arquivo com erro é checado de novo toda vez; confirmado com `ord.modal --cache` rodado duas vezes).

**Conflito entre chamadas.** A v2 já mostra as duas cadeias no corpo do texto (`view_calls.modal`: «'first' returns a view of its parameter 'xs', and 'first' of…»). Na v3 cada elo da cadeia é um `relacionado` com o span da declaração, para o editor poder saltar a cada um.

##### A ordem das mensagens

O 1 pra 1 exige que a lista saia na mesma ordem em qualquer escalonamento dos produtos (o grafo é pedido em qualquer ordem e pode rodar em paralelo). A regra: **ninguém imprime; todos devolvem valores, e um único passo no fim ordena e imprime.**

Chave de ordenação, total e sem endereço, sem hash e sem `SymId`:

`(posição da unidade na ordem de dependência, fase, passada, posição da função no arquivo, seq)`

- `fase`: scanner, parser, declare, check (o que a v2 faz hoje);
- unidade: a ordem de `order_files` (a função de um arquivo importado vem antes dos chamadores), derivada do grafo de imports e do caminho, nunca da ordem em que os produtos terminaram;
- `passada` e `seq`: existem porque **a posição sozinha não reproduz a v2**. Dos 79 arquivos com erro, 14 saem fora da ordem de posição. Duas causas vistas: dentro de uma instrução o erro interno sai depois do externo (`zero_assign.modal`: 5:9 antes de 5:7) e uma segunda passada sobre o corpo escreve depois de tudo (`view_escapes.modal`: 50:18 depois de 65:12, causa não confirmada). A coluna `passada` da tabela de diagnósticos guarda a passada de cada linha; o `seq` é a ordem de emissão **dentro** do produto, que é pura e portanto determinística;
- **o teto de 20 vale depois de ordenar**, só no modo de linha de comando. O LSP não tem teto.

O esboço do valor e da comparação compila hoje nos dois backends (`diagval.modal`, `-b native --run` e `-b c --run`, saída `1 0` nos dois): é um `struct` com `fase`, `passada` e `seq` e uma função `before(a, b)`; não é o compilador, só mostra que o dado e a ordem cabem na linguagem de hoje, sem sintaxe nova.

**Hipótese a conferir (fase 3):** a ordem acima reproduz a v2 em todo o corpus. Se faltar uma linha de tabela com `passada`, o diferencial a acha; se a ordem da v2 depender de uma coisa que a chave não tem (por exemplo, um corpo checado sob demanda por um chamador), isso vai a `divergencias.md` e à decisão do compiler-designer (§8.1, item 3).

##### O modo de checagem e o LSP

São o mesmo pedido: `diagnosticos(arquivo)` = a união dos valores de `check` das funções do arquivo, mais os erros de scanner, parser e declare do arquivo, ordenados e impressos. A linha de comando imprime em texto, com teto. O LSP converte o mesmo valor em `publishDiagnostics`.

| | Linha de comando | LSP |
|---|---|---|
| Valor | O mesmo | O mesmo |
| Teto de 20 | Sim (1 pra 1) | Não |
| Coluna | Bytes, como hoje | Conversão na saída, a partir do texto da linha (a v2 não guarda coluna em caractere) |
| Span | Início e `^` | `inicio` e `inicio + tam`, que a v2 já tem no token e não imprime |
| Aviso | Só com `--warn` | Sempre, com o nível |
| Unidade com colchete que não fecha | Só os erros do scanner (igual à v2) | O mesmo na primeira versão |
| Cancelamento | Não se aplica | Um produto está completo ou não existe; uma edição nova abandona a computação nas fronteiras de produto, e o resultado de uma revisão antiga nunca é atribuído à nova |

Sem formato novo de saída para o CLI: o texto é o de hoje. Uma saída para máquina é opcional e não toca a linguagem.

#### Latência de uma edição no editor

| Cenário | Hoje (medido) | Meta (escolha) | Piso (conta) |
|---|---|---|---|
| Arquivo de ~2.000 linhas, uma função editada | 1,23 ms em processo, checagem inteira; 3,2 a 4,3 ms em processo novo, com a edição | Do `didChange` ao `publishDiagnostics` pronto: p95 ≤ 1 ms no servidor | 0,43 ms (scan + parse + declare + link do arquivo, medidos em `mid`) |
| Um arquivo de 54.000 funções (`reached`) | 109,5 ms em processo, 163,2 ms processo novo com edição | p95 ≤ 40 ms | 38,7 ms relendo o arquivo inteiro; abaixo disso só com scanner e parser incrementais por função, que é desenho e não está medido |
| Arquivo igual, nada mudou | 46,7 a 58,2 ms com `--cache` | Sem trabalho: a chave do arquivo bate, a resposta vem da memória | |
| Caminho sem erro | 125 ms | ≤ 1,0 vez o da v2 (125 ms em `reached`, 1,93 ms em `mid`) | |

As metas de 1 ms e 40 ms são **escolhas**, postas um pouco abaixo da checagem inteira em processo da v2 (1,23 e 109,5 ms) e perto do piso. O que sustenta que a meta é alcançável é o piso, que é conta sobre fases medidas; o que a v3 acrescenta é só o corte do `check`. A edição de um corpo muda uma chave e refaz um `check` de 1,31 µs mais os dependentes cujo log perguntou algo que mudou (o corte antecipado de §2).

**Como medir.** Um programa de medida na v3 que: abre `mid` e `reached`, aplica 100 edições de uma função (a mesma do `sed` acima), lê o tempo do `didChange` até a lista pronta e escreve o p95. Na v2, o mesmo programa roda `./modal` em processo novo; isso dá a linha de base de §1 (163,2 ms em `reached`). Sempre melhor de N, com o host.

**Cobertura dos formatos (a medida que o 1 pra 1 está faltando).** O corpus de 83 arquivos alcança 55% das chamadas de diagnóstico. A lista «completa» do §5.5 só prova o que o corpus exercita. Meta da fase 3: **toda linha da tabela de diagnósticos tem pelo menos um programa no corpus**, e a construção da v3 falha se uma linha não tiver. Os que faltam vêm de mutantes de token (§5.5) e de programas escritos para a linha.

#### Quando desistir

- **Da latência:** se o p95 de uma edição em `mid` passar de 1,23 ms × 1,2 (a checagem inteira da v2 em processo), ou em `reached` passar de 55 ms (metade da v2), o grafo não paga no editor e o LSP volta a refazer o arquivo inteiro com a v3. Ainda dá 109 ms em `reached`.
- **Da ordem:** se mais de 10% das linhas da tabela precisarem de `passada` própria, a ordem depende do percurso da v2 e não do valor; então o 1 pra 1 da ordem vai para o registro de divergências e a ordem canônica passa a ser por posição.
- **Do caminho sem erro:** se o `check` limpo da v3 passar de 1,0 vez o da v2 por causa do valor de diagnóstico (lista vazia deve custar zero), o valor volta a ser uma chamada de impressão no ato, com a ordem garantida só no CLI.
- **Da cobertura:** se alguma linha da tabela não puder ser alcançada por programa algum (código morto), a linha sai da tabela.

---

## 3. O método: compilação assentada, além do AOT e do JIT

O AOT decide tudo antes de ver a máquina e os dados. O JIT vê a máquina e os dados, mas paga por isso dentro do processo: um compilador residente, aquecimento por níveis, especulação, desotimização e memória de código gravável. A v3 separa **gerar** de **decidir**. O compilador gera, antes da execução, só versões que ele prova equivalentes. O programa decide entre elas medindo, na máquina e com os dados reais. A decisão volta ao build como um produto de poucos bytes.

O nome de trabalho do método é **compilação assentada**. O passo de decidir no programa é o **assentamento**, desenhado em [study §8](study.md#8-pesquisa-assentamento-um-tempo-de-execução-entre-o-aot-e-o-jit).

| | AOT | JIT | Compilação assentada (v3) |
|---|---|---|---|
| Quem gera o código | O compilador, antes | O processo, durante | O compilador, antes, e só versões provadas equivalentes |
| Quem decide entre alternativas | Uma heurística fixa | Um perfil especulativo | Uma medida com trabalho útil, na máquina real |
| Código gravável na execução | Não | Sim | Não: a tabela de escolhas vira só de leitura |
| Desotimização | Não | Sim | Não existe: toda versão dá o mesmo resultado, os mesmos traps e a mesma ordem de efeitos |
| Aquecimento | Nenhum | Interpretador e níveis | As primeiras fatias de trabalho, que não são jogadas fora |
| O que volta ao build | Nada | Nada, ou um cache de código | Uma decisão de poucos bytes por núcleo |
| Reprodutível | Sim | Não | Sim: o mesmo `--plan` dá o mesmo executável |

As peças, todas com tecnologia própria e cada uma já com medida ou desenho:

1. **Versões provadas (A1).** O build gera de 2 a 4 versões de um núcleo quente. A prova de equivalência é um produto do grafo, conferido pelo núcleo como um certificado (§5.3).
2. **Exploração por fatia.** Cada versão roda uma fatia pequena do trabalho real, e a vencedora faz o resto da mesma chamada. Nada é medido em vão (medido abaixo).
3. **Chave pela forma do problema.** A classe de tamanho é o tamanho exato ou o alinhamento, e não uma potência de 2, que apaga o ganho (medido abaixo).
4. **Colheita de decisões (A4).** O build seguinte com o mesmo plano emite só a vencedora. O executável distribuído fica do tamanho do AOT, com a escolha que só uma medida faria.
5. **Grafo de produtos com chave de conteúdo até o código de máquina por função (§2).** Uma edição refaz só o que mudou, e uma decisão colhida vale enquanto a chave do núcleo não mudar.

O que o diferencia, em uma linha cada:

- **do JIT:** não há compilador, IR, especulação nem desotimização no processo;
- **do AOT:** a escolha é feita na máquina e com os dados reais;
- **do PGO:** o que volta ao build é uma decisão entre versões provadas, e não um perfil que muda o que o compilador acha provável;
- **do FMV e do `ifunc`:** o seletor do GCC escolhe pela lista de recursos da CPU e não mede nada;
- **do FFTW, do ATLAS e do `lib/raid6` do Linux:** esses já escolhem por medida na máquina real, e o FFTW até guarda a escolha (*wisdom*), o que é a colheita. É o parente mais próximo, e o plano o reconhece. A diferença está em três pontos. Lá as versões são escritas à mão numa biblioteca; aqui o compilador as gera para qualquer núcleo e prova a equivalência. Lá a medida roda à parte, num planejamento que descarta o trabalho (o `FFTW_MEASURE` sobrescreve os arrays); aqui a exploração faz trabalho útil, por fatia. Lá a escolha fica num arquivo lido em execução; aqui ela volta ao build, e o executável distribuído só tem a vencedora.

**Medido nesta rodada (17/12, protótipo em C fora do repositório, numa só máquina, o Ryzen 3 3200G carregado, com ruído de 5% a 8%; ainda não registrado no [study §8](study.md#8-pesquisa-assentamento-um-tempo-de-execução-entre-o-aot-e-o-jit), que só traz 3,6 vezes no GCC e 1,16 vez no nativo):**

- **Explorar com a chamada inteira não serve** quando há poucas chamadas por tamanho. Na varredura de 14 tamanhos do produto de matrizes, com uma chamada por tamanho, o seletor por chamada inteira fica igual à pior ordem: 3.111 contra 1.012 ms no `gcc -O3`. Com quatro chamadas, fica 51% acima da melhor.
- **Explorar por fatia resolve.** Cada versão roda poucas linhas da matriz, e a melhor faz o resto da mesma chamada. Com 2 linhas por versão, o seletor fica dentro do ruído da melhor ordem fixa (1.004 contra 1.012 ms) já com uma chamada por tamanho. A condição é provar que as fatias são independentes, a mesma prova que o garfo precisa (FORK-02).
- **A classe de tamanho decide o ganho.** No nativo, classes por potência de 2 dão 3.854 ms na varredura de H1, contra 3.859 da melhor ordem fixa: o ganho some. Ele aparece com a classe igual ao tamanho exato, ou com uma chave de alinhamento (o número de zeros à direita de `n`). Que essa chave separa 512 e 768 é dedução, a medir.
- **A melhor versão muda também com a forma do fonte.** No nativo, o mesmo produto escrito numa função separada tem `ijk` como melhor ordem nos pontos registrados (256, 512 e 768); a varredura completa não está registrada. Escrito dentro do `main`, `ikj` vence em 512 (189 contra 557 ms) e em 768 (660 contra 1.328). Uma heurística fixa não acompanha isso; uma medida acompanha.
- **Outro núcleo com a mesma propriedade:** a busca num array ordenado. A busca binária passa a vencer a linear perto de 64 elementos no GCC e perto de 128 a 256 no Clang. A melhor versão muda com o tamanho e com o backend.
- **O preço da segunda versão** (rodada do swarm, nativo, nível quente, um só programa: n = 256, `u64`, `MODAL_REGS=1`): de 576 a 732 B no executável, conforme qual ordem já estava lá.

**Desenho, ainda não medido:** a tabela de escolhas de 8 B por (núcleo, classe), o `mprotect` dela e a emissão só da vencedora com `--plan`. A lei de crescimento do tamanho é conta. Também falta medir três coisas: o eixo «máquina» (nunca se mediu em outra CPU), a fração de código versionável num programa real e o custo da exploração contra o teto de 1%.

**Na v3,** o assentamento deixa de ser um experimento sobre a v2 e vira parte do desenho:

- o escalonamento (H1) é um valor de comptime;
- a prova de equivalência é um produto;
- o seletor por fatia é um trecho da std;
- a tabela de escolhas é só de leitura depois do assentamento (`mprotect`);
- a colheita é um produto do cache.

**Desistir se:** em programas reais, a melhor versão for a mesma em todas as máquinas e tamanhos medidos (basta escolher no build), ou se a exploração custar mais de 1% da execução típica.

### 3.1 Sem cache bomb: guardar decisões, não código

O extremo do desempenho não pode vir de guardar tudo. A regra da v3 é uma conta: **o disco guarda só o que custa mais refazer do que ler.** Código de máquina é barato de refazer. Uma decisão do assentamento é cara de refazer, porque exige executar o programa, e é pequena. Por isso a v3 guarda decisões e guarda pouco código.

Os números da v2 (rodada de 17/12, `reached`, `mix` e os 130 exemplos):

| O que | Medido | Consequência |
|---|---|---|
| Uma decisão colhida | 8 B por (núcleo, classe de tamanho) | 100 núcleos × 16 classes × 4 CPUs dão 51 KB (conta, não medida) |
| Refazer uma função | De 3,8 µs (pequena, `reached`) a 15,8 µs (corpo real, `mix`) | |
| Ler um produto do disco | Cerca de 0,11 µs + 6,3 ns por byte (ajuste de dois pontos) | Ler sai de 6 a 7 vezes mais barato que refazer, hoje |
| Bytes por função no cache | 330 B com corpos reais; 78 B com corpos quase iguais | |
| Gravar o arquivo do cache | Reescreve o arquivo inteiro: de 20% a 30% do build quente | Log de acréscimo |
| Programa de 246 B | 4,18 MB de cache, porque a v2 guarda funções que o `shake` descarta | Só vai ao cache o que chega ao executável |

**As regras** (propostas da rodada do swarm; nenhuma existe na v2, onde não há `cost_ns`):

- **Só guarda o que paga.** Cada produto guarda o próprio custo de refazer (`cost_ns`) e só vai ao disco se esse custo for pelo menos 3 vezes o de ler. Quando a v3 chegar à meta de emissão (§4.4), o produto por função pequena deixa de pagar, e o grão passa a ser o grupo de funções (arquivo ou módulo).
- **Teto por programa** (aprovado pelo dono em 17/12): 64 KiB + 400 B por função, e o teto de 50 MB por pasta (`CACHE_MAX_BYTES`, F4) continua. Os 400 B são escolha, 332 B medidos mais 20%. Um programa de 100 mil funções fica perto de 40 MB, e nunca em gigabytes. O teto conta também os órfãos que `--cache` sem `-o` deixa até o próximo `-o` (hoje, 4.096 produtos para um programa de 2.048 funções).
- **Despejo:** sai primeiro o produto de menor custo de refazer por byte; no empate, o usado há mais tempo. Marca e varre a cada gravação (hoje, com `-o`: 0 órfãos depois de 100 edições).
- **Log de acréscimo** dentro do arquivo único (aprovado pelo dono, com a mudança de formato). A edição acrescenta registros e grava o cabeçalho por último. O arquivo é compactado quando os registros mortos passam de 50%. **Conflito achado em §3.2.7:** só esse gatilho fura o teto aprovado a partir de 252 funções (pior caso perto de 660 B por função); falta um segundo gatilho, decisão do dono (§8.4).
- **A chave nunca leva posição nem SymId.** Linha e coluna de um trap são uma tabela relocada no link.
- **Nunca vão ao disco:** tokens, árvore, diagnósticos, tudo o que depende de SymId ou de endereço, e as funções que o `shake` descartaria.
- **Compressão e deduplicação só com medida.** O `pack.c` comprime 2,1 vezes os corpos reais. O zstd nível 3 daria 5,2 vezes a custo parecido, mas exigiria um codec próprio. A ficha de efeitos é única por função (4.096 de 4.096), então só o corpo pode ser deduplicado, e nos exemplos isso rende 10,7%.
- **Memória do compilador:** uma arena por fase, descartada inteira. Hoje o pico é de 31 MB só checando e 43 MB gerando, no `big` do `bench.sh`.

**Ponto de partida, medido na v2:** o cache já custa de 17% a 61% a mais no build frio, e o build quente de `mix` é 34% do build sem cache (31,3 contra 93,0 ms). Trocar `--target` dá acerto zero, nos dois sentidos.

**Desistir do orçamento se** (limites propostos, não medidos):

- o acerto quente nas 934 edições cair abaixo de 90% do acerto sem teto;
- o build quente de `mix` passar de 70% do build sem cache;
- a leitura passar de 25% do build quente;
- o arquivo passar de 1,5 vez os produtos vivos;
- medir o custo de cada produto passar de 1% do build frio.

Entra depois de §3.1. Substitui, na fase 2, as frases «o log validado (o desenho do F2)» e «o log de acréscimo de §3.1» por este formato.

### 3.2 O produto e o arquivo

Levantado em 17/12 pelo engenheiro do cache incremental, com um cache real decodificado pelo `unpack_bytes` do `pack.c` e protótipos do hash e do log em C e em Modal.

#### 3.2.0 O formato de hoje (v2), medido

O arquivo é um só por programa: `.modal-cache/<hash do caminho relativo>.cache` (`cache.c:name_cache`). Foi decodificado com um programa em C (`dump.c`, que usa o `unpack_bytes` do `pack.c` sem mudança) sobre caches reais.

| Parte | Tamanho | Conteúdo | Fonte |
|---|---:|---|---|
| `FileHead` | 32 B | `magic` 8 (`"MODCHED"`), `len` 8 (bytes depois de descompactar), `sum` 8 (soma de todos os blocos), `manifest` 8 (bytes do manifesto) | `cache.c:597` |
| Manifesto | 16 B + arquivos | `sum` 8, `run_key` 8, e por arquivo lido: soma 8, tamanho 8, modo 4, tamanho do caminho 4, **o caminho absoluto** com enchimento a 8 B | `cache.c:3470-3520` |
| Blocos | 8 B de cabeçalho cada | `len` 4 e `packed` 4, blocos de 256 KiB de entrada, compactados pelo `pack.c` (cópias de 4 B ou mais, janela de 64 KiB) | `cache.c:597-606`, `pack.c` |
| Entradas por arquivo | 8 B + 64 B por arquivo | contagem, e `CacheHead` (caminho 8, chave 8, contadores 16, `nout[3]` 24, `ncards` 8). Seguem arestas de 32 B, linhas de alcance de 24 B, saída por fase e fichas de efeitos (`u32`) | `cache.c:54-62` |
| Grafo de chamadas | 8 B de soma, 8 B de contagem, 32 B por aresta | `from_path`, `from_id`, `to_path`, `to_id` | `cache.c:3160` |
| Produtos | 48 B de cabeçalho + refs + código + ficha | `ProductHead`: `path` 8, `id` 8, `key` 8, `node` 8, `nrefs` 4, `len` 4, `ncard` 4, 4 de enchimento. Cada ref: 24 B (`path`, `id`, `kind`, `aux`). Código e ficha vão a 8 B | `cache.c:1676-1678`, `cx.h:563` |

Um build `--cache -o` deixa **0 entradas por arquivo** (a seção de entradas é só do modo de checagem sem `-o`: 1 entrada e 7 arestas num programa de 3 funções). Os produtos e o grafo vão sempre.

**Hexdump de um cache real** (programa gerado de 3 funções, `work-produto/h3`, 1.000 B no disco, `xxd`):

```
00000000: 4d4f 4443 4845 4400 2806 0000 0000 0000  MODCHED.(.......   magic | len=1576
00000010: 0e5d e54e a13f 49db 9001 0000 0000 0000  .].N.?I.........   sum  | manifest=400
00000020: f7a7 4e7f cf49 3506 4732 fae2 1630 d9e5  ........           manifest.sum | run_key
00000030: 0981 4ac5 eef0 f3a1 9b01 0000 0000 0000  ........           arquivo: soma | len=411
00000040: 0000 0000 4b00 0000 2f74 6d70 2f63 6c61  ....K.../tmp/cla   modo=0 | nome=75 | "/tmp/cla..."   <- caminho ABSOLUTO
000001b0: 2806 0000 3002 0000 1300 0100 9372 199b  (...0........r..   BlockHead: len=1576 packed=560 | bytes compactados
```

Descompactado (1.576 B): `0000000000000000` (0 entradas), `soma do grafo` 8 B, `03` (3 arestas), 3 × 32 B de arestas, e depois 3 produtos. O primeiro:

```
00000078: d730 4b53 b077 f811  1600 0000 0000 0000   path=0x11f877b0534b30d7 | id=0x16
00000088: 2c4f d564 7801 afb7  1600 0000 0000 0000   key=0xb7af017864d54f2c  | node=0x16
00000098: 0000 0000 5801 0000  1700 0000 0000 0000   nrefs=0 len=344         | ncard=23 pad=0
000000a8: ...                                         344 B de código, depois 96 B de ficha (23 palavras + 1 de enchimento)
```

O `id` e o `node` (0x16 = 22) são o **número do nó da árvore** do arquivo, ou seja, um ID cru que muda quando se insere uma declaração acima. Não é nome. A chave `key` já é um hash de conteúdo, mas o produto se acha por `(path, id)`, e as arestas e as refs também levam `id`.

**Tamanho por produto, medido** nos 130 exemplos de `examples/run/` com `--cache -b native -o` (126 geram produto; 907 produtos):

| Parcela, por produto | Descompactado |
|---|---:|
| Cabeçalho | 48,0 B |
| Refs (2,30 por produto, 24 B cada) | 55,2 B |
| Código | 468,9 B |
| Ficha de efeitos | 192,1 B |
| Arestas do grafo (0,97 por produto, 32 B cada) | 31,0 B |
| **Soma** | **795,2 B** |
| **No disco, sem o manifesto e sem o `FileHead`** | **328,4 B** (mediana por programa 331; p90 520; máximo 769) |

É o número de 330 B do §1 e do §3.1, reproduzido com outro método. O maior programa do corpus tem 31 produtos e 16.186 B. Um gerado com 4.096 funções pequenas tem 509.799 B, ou 124,5 B por função (corpos quase iguais; o pack acha as cópias).

#### 3.2.1 O registro de um produto (desenho)

Um produto é um registro único, auto-contido e só de acréscimo. Nenhum campo é um ID cru, uma posição ou um caminho absoluto.

| Campo | Bytes | O que é |
|---|---:|---|
| `key` | 16 | Chave de conteúdo de 128 bits, ver §3.2.2. É a identidade: o registro se acha por ela |
| `sum` | 8 | Soma de integridade do registro inteiro (não é a chave), ver §3.2.3 |
| `rlen` | 4 | Tamanho total do registro, múltiplo de 8 |
| `cost_ns` | 4 | Custo de refazer, em ns, saturado em 4,29 s |
| `body` | 4 | Bytes do corpo |
| `nq` | 2 | Número de perguntas do log |
| `card` | 2 | Palavras da ficha de efeitos |
| `kind` | 1 | `função`, `valor de módulo`, `grupo`, `equivalência`, `decisão colhida` |
| `flags` | 1 | bit 0: gerado pelo caminho de referência (sem otimizar) |
| (enchimento) | 6 | |
| **Cabeçalho** | **48** | Igual ao de hoje (48 B) |
| Log de perguntas | 16 × `nq` | Cada pergunta: `nome` 8 (hash do nome qualificado e do tipo de pergunta, nunca um número de nó) e `resposta` 8 (o hash da resposta que o produto viu: a chave da função chamada, o hash do corpo inlinado, o valor dobrado, o alvo) |
| Corpo | `body`, a 8 B | Código, mais os nomes a remendar, por hash |
| Ficha | 4 × `card`, a 8 B | Efeitos (CACHE-02) |

**Chave por dependências, não pela saída** (lição do R75): `key = H(contexto global, o que a função leu: corpo, declarações, os `answers` do log em ordem, o nível `flags`)`. O contexto global é o que `global_ctx` já mistura hoje: executável (R112), alvo, opções e `build.modal`. O byte `flags` entra na chave, para que o produto de referência (refeito por falha na validação) nunca tenha a mesma chave do otimizado.

**Validar um produto sem refazer:** a leitura confere o log. Para cada pergunta, calcula a resposta de hoje e compara com a gravada. Se todas batem, o produto vale e nada rodou (esse é o «pular trabalho» do F2). Se uma muda, o produto é refeito e vira registro novo; o velho morre por um registro de morte (§3.2.4).

**Diferenças para hoje:** sai o `id`/`node` (número de nó), sai a `refs` de 24 B com `path`+`id` (viram perguntas de 16 B com hash de nome), saem as arestas de 32 B do grafo (cada pergunta já é uma aresta), e `cost_ns`, `kind`, `flags` e a soma por registro entram.

#### 3.2.2 O hash: o que a v3 pode escrever hoje, e qual escolher

**Restrição achada:** o Modal de hoje não tem `^`, `&`, `|`, `<<`, `>>` nem `%`. Só `+ - * /`, e todo inteiro dá a volta. Cada operador, testado com `a OP b` em `u64`: `^` dá «unexpected character», `%` dá «unexpected character», `&`, `|`, `<<`, `>>` dão «expected a newline or ';'». O `hash_bytes` da v2 (`cache.c:131`) usa `^` e `>>`, então não pode ser reescrito 1 pra 1. O estudo já registra isso (`study.md:243`: «o Modal não tem operador de bits»). Sintaxe nova está fora (decisão 1). Os dois candidatos usam só `+ - * /`: a rotação é `x * 2^31 + x / 2^33` e o resto é `x - x / p * p`.

| Candidato | O que é |
|---|---|
| **M** | Misturador de 4 faixas de 8 B, 32 B por volta, rotação-multiplicação, fechamento com três dobras. É o desenho da família xxHash64, escrito sem `^`. 64 bits por semente; 128 bits com duas semeaduras sobre as mesmas palavras |
| **P** | Polinomial módulo dois primos de 32 bits (2^32−5 e 2^32−17), 64 bits; com quatro primos, 128 bits. É um hash universal: dois textos diferentes de n palavras colidem em uma faixa com probabilidade de no máximo n/p, para base sorteada (conta, e a base aqui é fixa) |

Os dois dão **o mesmo valor** em C, em `-b c` e em `-b native` (conferido; ver evidências).

**Medido, por byte** (`hbench.c`, `hbench2.c`, `hp.c`, `hp4.c`; C com `gcc -O2`, melhor de 15; Modal nativo com `hpb.modal`, `hmixb.modal`, `hm8.modal`: 2.000 chamadas sobre 32 KiB, melhor de 9 execuções, com a partida do processo incluída):

| Hash | 24 B | 96 B | 344 B | 4 KiB | No Modal nativo de hoje |
|---|---:|---:|---:|---:|---:|
| v2 `hash_bytes` (usa `^`, não escrevível) | 0,34 ns/B | 0,28 | 0,20 | 0,19 | n/a |
| **M** 4 faixas, 64 bits | 0,42 | 0,11 | 0,088 | 0,070 | **0,92 ns/B** |
| **M** 8 faixas, 128 bits | n/m | n/m | n/m | n/m | **2,16 ns/B** |
| **P** 2 primos, 64 bits | 1,18 | 0,93 | 0,87 | 0,85 | **5,6 ns/B** |
| **P** 4 primos, 128 bits | 1,25 | 1,10 | 1,08 | 1,06 | n/m |

O Modal nativo é cerca de 10 vezes mais lento que o C no M (0,92 contra 0,089 ns/B, mesma conta), e 6,5 vezes no P (5,6 contra 0,86). O P só é provável, não é rápido: no Modal, 344 B custariam 1,9 µs, metade dos 3,85 µs de refazer uma função pequena.

**Qualidade, medida** (colisões de uma faixa de 32 bits; o esperado de um hash ideal é N²/2^33):

- **Texto real:** janelas de 96 B (passo de 1 byte) sobre 2,64 MB de fonte (C da v2, exemplos, std), 2.526.927 janelas distintas, esperado 743,4 colisões. v2: 754 e 736; **M: 730 e 763**; **P: 712 e 683** (faixa baixa e alta). Os três estão no esperado.
- **Chaves sintéticas** (2^24 chaves, esperado 32.768): o M tem **déficits** (0 a 17.478) em contadores pequenos e bits altos, e **um excesso** de 5,9 vezes (194.671) numa família construída como `i × constante áurea`, que ressoa com a própria constante do hash. O P dá 0 em todas as faixas: ele é injetor quando as chaves diferem em poucas palavras. O v2 fica em 32.4xx a 32.9xx em todas.

**Escolha:** **M** para a chave de conteúdo e para a soma de integridade, com 128 bits para a chave.

Por quê:

1. O P custa 6 vezes mais no Modal de hoje, e `§6 fase 2` limita o chaveamento a 10% do build frio.
2. O M está no esperado em texto real. O defeito (excesso de 5,9 vezes) aparece só em chaves aritméticas construídas contra a própria constante. A Merkle da chave mistura sempre uma palavra de entropia alta (o hash do nome) antes dos contadores.
3. Conta do custo: um build frio de `reached` tem 3,4 MB de fonte em 54.000 funções, 63 B por função. A 2,16 ns/B (128 bits) isso são 0,14 µs por função, 3,6% dos 3,85 µs do §1. Em `big` do estudo (3,4 MB a 0,92 ns/B, 64 bits) seriam 3,1 ms, 1,3% de 233,8 ms. (As duas contas supõem que o fonte já vira palavras `u64` de graça. A leitura de 8 bytes em uma palavra no Modal não foi medida.)

**Largura da chave, conta:** com 64 bits, uma chave de função alterada cai por acaso na antiga com probabilidade 2^-64 = 5,4·10^-20 por edição. Para 10^9 edições, 5,4·10^-11. Isso cobre um desenvolvedor, mas não um cache compartilhado entre máquinas, e o plano pede nove noves do compilador. Por isso **128 bits**: 8 B a mais por registro, e o dobro do custo de hash da chave.

**Desistir do M se** uma colisão de 64 bits for vista em um corpus real de 2^28 janelas, ou se o excesso numa faixa de 32 bits em texto real passar de 1,2 vez o esperado. Nesse caso, volta o P (só a chave, no Merkle de poucas palavras, e não o corpo), e a soma de integridade continua M. **Mudar também se** a std ganhar uma primitiva de hash do núcleo (opção do dono 2).

#### 3.2.3 O arquivo: log de acréscimo, cabeçalho gravado por último

```
[slot A 64 B][slot B 64 B][registro][registro]...[cauda ignorada]
slot: magic 8 | versão 4 | 4 | geração 8 | commit 8 | vivos 8 | mortos 8 | corrente 8 | soma 8
```

- O `commit` é o fim do último acréscimo válido. A geração decide qual dos dois slots vale (o maior com `soma` certa).
- **Gravar:** (1) acrescentar os registros do build depois de `commit`, como um bloco compactado; (2) gravar o slot de geração par ou ímpar, por último, com os novos `commit`, `vivos` e `mortos`. Dois slots alternados: um corte no meio da escrita do slot deixa o outro intacto.
- **Ler:** escolhe o slot válido de maior geração. Percorre os registros de 128 até `commit`, nunca além. Cada registro tem sua soma; um registro com soma errada é descartado e a leitura segue pelo `rlen` só se ele cabe. Tudo que não passa é refeito.
- **Sem `fsync` no caminho do build.** Medido em `/home/zero` (btrfs): acrescentar 500 B e regravar 64 B do slot custa 4,5 µs; com `fdatasync` custa 822 µs (melhor de 5 rodadas de 100 e de 30). A meta de edição é de menos de 1 ms. A integridade vem das somas por registro, não do `fsync`. Custo de não sincronizar: o trabalho do último build pode se perder numa queda, e o build seguinte o refaz.

**O que acontece num corte de energia no meio** (simulado em `logsim.c`, protocolo acima, 3 commits de 4 registros de 100 a 400 B):

| Corte | O que fica no disco | Resultado da leitura |
|---|---|---|
| Durante os registros, antes do slot | slot antigo, cauda lixo depois de `commit` | A cauda é ignorada. O próximo acréscimo escreve por cima dela. Perde o trabalho do build |
| Registros ok, slot não gravado | idem | idem |
| No meio do slot | um slot rasgado (soma errada), o outro antigo | Usa o antigo |
| Depois do slot | tudo | Tudo |
| Slot gravado, registros não (a gravação foi reordenada, sem `fsync`) | `commit` aponta para lixo | A soma de cada registro falha: descarta só os que falham; os anteriores continuam |
| Um bit virado no meio | 1 registro com soma errada | Descarta esse registro |

Resultado do simulador: **0 aceites errados** em 3.175 cortes de todo byte (modelo 1); **0 aceites errados** em 2.684 casos com o cabeçalho durável e a cauda de registros apagada ou com 0xAA (modelo 2, média de 9,26 de 12 registros aceitos); **0 aceites errados** em 200.000 viradas de 1 bit na região consolidada, todas pegas por alguma soma (modelo 3). O simulador é um protótipo do protocolo, não o código do compilador; ele usa o misturador M de 64 bits como soma.

**Cada registro é compactado sozinho ou em lote?** Medido (`packone.c`, o `pack_bytes` do v2): os 907 produtos do corpus dão **764,2 B brutos por produto, 420,1 B compactando cada um sozinho, 319,5 B compactando o programa inteiro em um bloco**. Compactar registro por registro estoura o teto de 400 B. Por isso: **o acréscimo de um build é um bloco só** (os registros do build são compactados juntos), e a compactação (§3.2.4) recompacta tudo em blocos de 256 KiB. Um build que muda 1 função faz um bloco de 1 registro e paga a razão ruim (cerca de 420 B), até a próxima compactação. Não medi se uma janela que alcance o bloco anterior recupera a razão; fica como experimento, com a desvantagem de que ler um registro passa a exigir ler outro.

**Relocação.** Os produtos já são relocáveis na v2: o nome do arquivo e os caminhos são hashes relativos (`relative_hash`, `cache.c:155`). Provado movendo a pasta com o cache: depois do `mv`, o build seguinte refez só o manifesto (a contagem de chamadas de `check`/`lower`/`emit` foi 9/2/3 contra 265/130/67 do build limpo) e o arquivo de cache manteve o mesmo nome. O manifesto não é relocável: leva o caminho absoluto de cada arquivo lido e `run_key` mistura o `cwd`. Na v3 o manifesto é só o atalho de «nada mudou»: sai do arquivo de produtos (ou fica fora do teto) e é regravado ao mover.

#### 3.2.4 Mortos, compactação e despejo

- **Morto:** um registro substituído (a mesma função com chave nova) ou removido (a função não existe mais). O build acrescenta um **registro de morte** de 24 B (`key` 16 + soma 8). O contador `mortos` do slot soma os bytes dos registros mortos. Os vivos são conhecidos na memória no fim do build (a varredura por marca de §3.1 é a diferença entre o que foi lido e o que foi usado).
- **Compactação a 50% de mortos:** quando `mortos ≥ vivos`, reescreve os vivos num arquivo novo (`.tmp` de nome fixo, recompactado em blocos de 256 KiB) e `rename` por cima, como a v2 faz. O corte no meio deixa o arquivo velho inteiro e um `.tmp` que o próximo build sobrescreve. Custo amortizado: cada byte vivo é reescrito uma vez por cada byte morto acumulado, no máximo 1 byte reescrito por byte acrescentado (conta).
- **Achado: a regra dos 50% sozinha fura o teto aprovado.** O pior arquivo logo antes de compactar é 2 × os vivos. Com cerca de 330 B de vivos por função, são 660 B por função, contra os 400 B do teto. O teto `64 KiB + 400 B × n` é furado quando 660 n > 65.536 + 400 n, isto é, para n > 252 funções. A compactação precisa de dois gatilhos: **mortos ≥ 50% ou tamanho > 0,9 × o teto**. Se os vivos sozinhos passam do teto, o despejo por custo/byte de §3.1 corre antes.
- **Compilar o compilador mata tudo.** O executável faz parte de toda chave (R112); depois de recompilar o compilador, 100% dos registros são mortos e a primeira gravação recria o arquivo.

#### 3.2.5 Versão do formato

O slot leva `versão` (u32). **A leitura aceita só a igual**; qualquer outra é um cache vazio e a próxima gravação o recria. Não há migração, porque o cache é só trabalho refazível (invalidação conservadora). A versão do formato muda quando o layout muda; a identidade do compilador continua na chave de cada produto. O `magic` muda: `"MODCHED"` é o da v2, e a v3 usa outro, para um binário v2 não abrir um arquivo da v3.

#### 3.2.6 Como um produto validado continua validado

«Validado» não é um campo que se muda no registro (o arquivo é só de acréscimo). É um **registro de validação** de 32 B (`key` 16, versão do validador 4, passo 1 (V1 a V6), enchimento 3, soma 8) que o validador acrescenta ao fim de cada lote (um slot por lote).

- No carregamento, um produto está validado se existe um registro de validação com a mesma `key` e versão do validador igual à de hoje.
- **Continua validado enquanto a chave não muda.** A chave é só de entradas e inclui o nível `flags`; produto igual na chave é a mesma função das mesmas entradas, então a prova de equivalência vale (§5.5 «um produto validado continua validado enquanto a chave não muda»).
- Mudou o validador (a versão sobe): todas as validações ficam velhas e o build de distribuição espera o lote refazer. O build de desenvolvimento segue.
- Um produto que falha: acrescenta-se um registro de morte e o produto é refeito com `flags` = referência. A chave do refeito é outra, então as perguntas dos dependentes (cuja resposta era a chave antiga) falham e eles também são refeitos. Isso evita validar um dependente contra uma função que já não existe.
- Custo: 32 B por produto validado, que não compactam (chaves). Está na conta abaixo.

#### 3.2.7 Conta do tamanho por função, contra o teto de 64 KiB + 400 B por função

**Medido** (corpus de 907 produtos, §3.2.0): bruto de hoje 795,2 B, 328,4 B no disco, razão 0,413.

**Conta** do registro novo, por produto, sem compactar:

| Parcela | Bytes |
|---|---:|
| Cabeçalho | 48,0 |
| Perguntas: 0,97 arestas + 2,30 refs = 3,27 por produto, a 16 B | 52,3 |
| Código | 468,9 |
| Ficha | 192,1 |
| **Registro** | **761,3** |

| Cenário | B por função | Contra o teto de 400 B |
|---|---:|---|
| Arquivo recém-compactado, tudo em blocos de 256 KiB: 761,3 × 0,418 (razão medida, 319,5/764,2) | 318 | 80% |
| E mais um registro de validação de 32 B que não compacta | 350 | 87% |
| Todos acrescentados um a um, sem compactar (420,1/764,2 = 0,55): 761,3 × 0,55 + 32 | 451 | **113%: estoura** |
| Meio a meio, 50% de mortos e o resto compactado: cerca de 2 × 350 | 700 | **175%: estoura** |
| Programa de 4.096 funções pequenas (gerado), medido hoje: 124,5 B por função | 125 | 31% |

A parte fixa: 128 B de slots, mais as perguntas de nível de módulo; nada perto dos 64 KiB. Um programa de 100 mil funções teria no teto 40,06 MB e, recém-compactado, perto de 35 MB.

**Conclusão da conta:** o formato cabe no teto aprovado **se e só se** a compactação tiver o gatilho do próprio teto (§3.2.4). A margem do arquivo compactado é de 13% (350 contra 400); os 400 B do §3.1 foram 332 B medidos mais 20%, e este corpus deu 328 B. O registro de validação (+ 32 B) come 8 pontos da margem.

**Regra de custo contra o teto:** gravar um produto só paga se `cost_ns ≥ 3 × (110 + 6,3 × bytes)` (a regra de 3× do §3.1). Para um registro de 330 B, `cost_ns ≥ 6,6 µs`. Uma função pequena (3,85 µs de refazer no §1) **não paga**; uma de corpo real (15,8 µs) paga. É o §3.1 dizendo «o grão passa a ser o grupo» quando a emissão chegar à meta. O campo `cost_ns` mede com `clock_gettime`: 23,5 ns por chamada (melhor de 15 × 10^6), 47 ns por par, 1,2% de uma função de 3,85 µs, acima do limite de 1% de §3.1. Para função pequena, o custo vem do grupo, repartido pelo tamanho da MIR, e não de um par de relógios por função.

#### 3.2.8 Meta, como medir, quando desistir

| | |
|---|---|
| **Meta** | (1) Um build que muda 1 função grava ≤ 1 KiB e ≤ 50 µs de arquivo (hoje a v2 gasta 5,4 ms de `publish` com 4.096 funções, melhor de 5). (2) O arquivo ≤ `64 KiB + 400 B × n` em toda edição, por construção. (3) Chavear (hash, perguntas) ≤ 10% do build frio. (4) Ler um produto ≤ 0,11 µs + 6,3 ns/B (hoje) |
| **Como medir** | `publish` em `--spans` antes e depois, em 4.096 funções, com uma edição de uma função, melhor de 5 (v2: 5,39 a 7,37 ms, frio 6,26 ms). Tamanho do arquivo depois de 100 edições e depois de cada compactação. O simulador de corte (`logsim.c`) em CI, com mais registros. Hash por byte no Modal real (`hm8.modal`) e a taxa de colisão em um corpus de 2^28 janelas |
| **Desistir se** | o arquivo passar do teto depois da compactação; a compactação passar de 5% das edições; a leitura de um registro passar de 1,3 vez a de hoje; o hash M tiver colisão em texto real; ou um aceite errado aparecer no simulador de corte |

---

## 4. A arquitetura, camada por camada

### 4.1 Núcleo pequeno, escrito em Modal

O compilador v3 é escrito em Modal, na linguagem da v2 sem mudança alguma (decisão 1), e construído pelo nativo. A v2 em C fica como estágio 0 do bootstrap e como árbitro do 1 pra 1 (§4.7, §5.5). O núcleo tem só o que a linguagem não consegue exprimir sobre si mesma:

- **scanner e parser:** Pratt, com tokens de 12 bytes e corpos lidos quando checados, o que já se provou na v2;
- **checagem:** tipos, posse, efeitos e limites. Cada fato é um produto;
- **MIR:** uma só, em SSA construída direto da árvore (Braun, E4). A VM de comptime, o fold e a emissão leem a mesma MIR;
- **emissão:** dois níveis (§4.4) e um codificador por CPU, que é uma tabela e um laço;
- **escritor de objeto:** ELF e Mach-O como tabelas, sem linker externo, como na v2.

**O que falta para escrever o compilador em Modal, sem mudar a linguagem** (levantado na rodada de 17/12):

- **Já existe** (conferido em 17/12 com um programa por item, nos dois backends): `vec` sobre `mmap`, `[]u8 == []u8`, struct dentro de struct e uniões como tipo (R84). Também já existem, em parte:
  - `field(v, &a, i)`, de `import("std").field`, que lê os slots físicos da união, inclusive a palavra do lado. `fieldsof(v)` dá 3 para dois lados;
  - a variável de módulo com inicializador que o compilador calcula (`g: u64 = f()`, mutável ou não);
  - a função como alias (`h := inc`) e como parâmetro (`f: function(u64): u64`);
  - a leitura de elemento de um array que não é local (`mk()[2]`).

  O [development §9.4](development.md) está desatualizado nesses pontos.
- **Falta na std,** escrito sobre `sys.call`:
  - tabela hash e internação de nomes;
  - arena por fase;
  - escrita de arquivo;
  - argumentos e ambiente. O compilador exige `main()` sem parâmetros, então os argumentos vêm de uma função da std que o início do processo alimenta, e não de parâmetros do `main`;
  - formatação em buffer;
  - inteiro de 128 bits para o valor exato de comptime, como struct de dois `u64` na std (`u128` é tipo desconhecido hoje);
  - hash de conteúdo.
- **Falta na implementação** (cada item com o erro de hoje):
  - `field` por lado da união, que é parte do U2 aprovado: hoje ele não tem semântica de lado;
  - variável de módulo com inicializador de tempo de execução: `i64 g = call(39)` dá «'g' cannot be computed by the compiler: makes a system call»;
  - função como valor em tempo de execução: `h = inc` dá «using a function, a type or an import as a value is not supported yet», função em campo de struct não é aceita, e `if` com braços que são funções também não;
  - array no nível do módulo (`[3]u64 tab` dá «a value of type [3]u64 is not supported yet» no C) e escrita em elemento que não é de local, parâmetro nem campo («only the elements of an array local, parameter or field can be assigned»).
- **A aritmética da linguagem é `+ - * /` e as comparações.** Não há `%`, operador de bits nem deslocamento, e isso é decisão da linguagem ([guide.md](guide.md), linha 322; study C2: «acrescentar um seria compilador»). A MIR tem só `ADD SUB MUL DIV` e as seis comparações. Conferido em 17/12: `a % b` dá «unexpected character '%'», e `|`, `&`, `^`, `<<` e `>>` também são recusados. Um compilador precisa de bits em dois lugares, e os dois cabem na aritmética, sem mudar a linguagem:
  - **codificar e decodificar instruções:** campos que não se sobrepõem se juntam por soma, e não por `|`; um campo sai por divisão e pelo resto escrito como `a - (a / 2^k) * 2^k`. Hoje o compilador já dobra essas contas em constantes; transformar `* 2^k` e `/ 2^k` sem sinal em deslocamento é otimização da v3, a medir;
  - **hash:** um hash de multiplicar e somar com volta (`h = h * K + b`) não precisa de `^`. Medido em 17/12 (§4.1.1): com o primo do FNV, ele deu 0 colisões em 64 bits sobre nomes e corpos reais, como o FNV-1a com `xor`, e no mesmo tempo em C. Por isso não entra primitiva de bits (§8.2, item 17).
- **Não existe, e o compilador não usa:** estado global mutável, ponteiros entre fases e visitantes genéricos. No lugar deles entram um contexto explícito, índices `u32` com época e percursos gerados por `type.each` sobre a união.
- **Nenhum item pede sintaxe nova.** Só o scanner e o parser escritos em Modal provam isso, na fase 3. Antes deles, o grafo (fase 2) é o primeiro programa grande em Modal e já exercita a maior parte da lista.

Tudo o mais é std ou extensão. **Meta de tamanho, a medir e não prometida:** um núcleo bem menor que as 66.681 linhas de C. A métrica que vale é a de §2.1, não a contagem de linhas.

#### 4.1.1 A std da fase 1, item por item

Levantado em 17/12 pelo engenheiro da std: cada item tem um protótipo que compila e roda hoje nos dois backends, um teste com `.expected` e uma medida contra um gêmeo em C (`gcc -O2`), melhor de 7 a 9 dentro do processo. Os caminhos `std/...` e `tests/...` abaixo são dos protótipos, guardados em `step2/work-std/` na pasta de notas, e não da árvore.

Cada item abaixo tem: a API mínima, o protótipo, o teste, o custo contra um equivalente em C (`gcc -O2`, mesmo algoritmo, mesma carga, mesmo resultado bit a bit) e o que bloqueia. Nada pede sintaxe, palavra ou anotação nova.

##### Resultado em uma tabela (medido)

Razão = tempo do Modal ÷ tempo do C com `gcc -O2`. A meta da fase 1 é até 1,2. O nativo é o que vale: a v3 não tem backend C (decisão 5).

| Item | Carga | gcc -O2 | Modal, backend C | Modal, nativo | Razão no C | Razão no nativo |
|---|---|---:|---:|---:|---:|---:|
| Hash de conteúdo, texto grande | 64 MiB | 13,3 ms | 13,3 ms | 17,5 ms | 1,00 | **1,31** |
| Hash de conteúdo, textos curtos | 4 M textos de 4 a 16 bytes | 21,1 ms | 21,2 ms | 63,7 ms | 1,00 | **3,0** |
| Tabela de nomes (internação) | 4 M buscas, 200 mil nomes | 473 ms | 541 ms | 1096 ms | 1,14 | **2,3** |
| Arena | 20 M `take` de 16 bytes (inclui os page faults, iguais nos dois) | 85,2 ms | 119,9 ms | 264,9 ms | 1,41 | **3,1** |
| Formatação em buffer | 5 M números decimais | 114,5 ms | 140,0 ms | 227,6 ms | 1,22 | **2,0** |
| 128 bits, `mul` + `add` | 20 M | 31,1 ms | 116,8 ms | 378,8 ms | 3,8 | **12,2** |
| 128 bits, `mul` + `add` + decimal | 1 M | 214,5 ms | 185,8 ms | 463,2 ms | 0,87 | **2,2** |
| Escrita de arquivo, argumentos e ambiente | não medidos (custo de sistema, não de código) | | | | | |

Em todos os casos o resultado impresso é idêntico (mesmo `sum`, mesmo hash) nos três: gcc, backend C e nativo. Quem lê isto: **no nativo nenhum item que tem laço quente cumpre 1,2 hoje.** O critério de desistência da fase 1 («tabela hash e hash de conteúdo mais de 1,2 vez mais lentos que o C») **já dispara no nativo de hoje**. No backend C o hash e a tabela cumprem (1,00 e 1,14). A causa não está na std: está no código que o nativo gera (ver «O que bloqueia»). A conclusão é que a fase 1 precisa incluir o conserto do nativo nesses pontos antes de julgar a std, ou o critério vira «igual no backend C, e o nativo fecha a diferença com as correções listadas».

##### Fato que molda todo o desenho (medido)

Modal não tem `^ | & % << >>` (`guide.md:322`; `t1.modal`: «unexpected character '^'» e «'%'»). Tudo abaixo usa `+ - *`, a divisão por constante (vira deslocamento no nativo) e `a - a/b*b` no lugar do resto. Isso muda os algoritmos conhecidos (xorshift, wyhash, FNV com xor), e por isso cada hash abaixo é um algoritmo novo, validado contra um gêmeo em C que faz exatamente as mesmas contas.

##### 1. Hash de conteúdo: `std.hash`

**API (a mínima):**

```
hash := import("std").hash
h := hash.bytes("texto", 0)     -- u64; mesmos bytes e mesma semente dão o mesmo valor em todo alvo
h2 := hash.bytes(mais, h)       -- encadeia: a semente é o hash anterior
```

**Como é (protótipo `std/hash.modal`, 63 linhas):** passo `a = (h + w*k1)*k2; h = a + a/2^31`; oito bytes por vez; a leitura de palavras é uma «vista» `struct { *[..]u64, u64 cap }` posta sobre o endereço do próprio `[]u8` (`s.at`); um texto de 8 bytes ou mais termina com a palavra que sobrepõe a anterior (o desenho do `hash_bytes` da v2, `sema/cache.c:131`); abaixo de 8 bytes, os bytes viram um número. O `/2^31` e o `/2^32` são escritos como `/ 32768 / 32768 / 2` (ver bloqueio 1).

**Teste:** `tests/std_hash.modal` (mesmo valor nos dois backends; sobre fatia `s[2..17]` dá o mesmo que sobre o texto copiado).

**Qualidade (medido, `hq.c`, o gêmeo em C):** 16.777.216 chaves: 0 colisões em 64 bits; os 20 bits baixos distribuídos sem viés; avalanche médio de 32,06 bits de 64 ao virar um bit de entrada.

**Sobre o conjunto real que o coordenador pediu (medido, `coll.c`):** 14.890 identificadores distintos de `src/v2/**/*.[ch]` e `std/*.modal` (163.396 bytes), e 2.001 «corpos» distintos de `examples/**/*.modal` (214.497 bytes; um corpo = um bloco que começa numa coluna 0 e vai até o próximo). Colisões em 64 bits, bits baixos ocupados (16 e 20 bits) contra o esperado de chaves aleatórias, e tempo por byte, em C `-O2`:

| Hash | colisões 64 bits (ids / corpos) | 16 bits baixos ocupados, ids (aleatório: 13.320) | 20 bits baixos, ids (aleatório: 14.785) | ns por byte (ids / corpos) |
|---|---:|---:|---:|---:|
| FNV-1a (com xor) | 0 / 0 | 13.354 | 14.787 | 1,146 / 1,186 |
| `h = h*K + b`, K = primo do FNV, só mul e soma | 0 / 0 | 13.363 | 14.794 | 1,127 / 1,176 |
| `h = h*31 + b` | **39** / 0 | 13.329 | 14.762 | 1,166 / 0,911 |
| `h*K + b` e depois uma dobra `a + a/2^32` | 0 / 0 | 13.297 | 14.789 | 1,171 / 1,179 |
| **`hash.bytes` (palavras, o do protótipo)** | 0 / 0 | 13.262 | 14.789 | **0,672 / 0,218** |

Leitura: sem xor, `h*K + b` com K ímpar grande empata com o FNV-1a em colisões, em distribuição dos bits baixos e em tempo (a cadeia de multiplicação limita os dois a ~1,13 ns/byte). `h*31` é pior (39 colisões de 64 bits em 14.890 chaves). O hash por palavras é 1,7 vez (ids) a 5,4 vezes (corpos) mais rápido por byte no C. O `h*K + b` não distingue zeros iniciais (`"\0a"` e `"a"`): a regra é misturar o comprimento na semente, como o protótipo faz. A tabela hash usa os bits baixos; não achei viés neles em nenhum dos cinco.

**Nativo, byte a byte (medido, `hm.modal`):** `h*K + b` num laço `for c: s` sobre 64 MiB: 318 ms contra 69 ms no C (4,6 vezes); no backend C do Modal, 69 ms (1,0). Então o hash por palavras (1,31) é o caminho; o por byte não serve no nativo de hoje.

**Custo:** tabela do início. Hash grande 1,31 no nativo; curto 3,0 (o custo é de chamada, não de conta, ver bloqueios 2 e 3).

**Quando desistir:** se, depois dos consertos 1 a 3 do nativo, o grande passar de 1,2 ou o curto de 1,5, o hash vira primitiva do compilador, e isso volta ao dono (§8.2, item 17).

##### 2. Tabela hash e internação de nomes: `std.names`

**API:**

```
names := import("std").names
names ns = {}                    -- vazio, sem memória ainda
id := ns.intern("count")         -- u32 a partir de 1; o mesmo texto dá o mesmo id
ns.find("count")                 -- o id, ou 0 se nunca foi internado (não cria)
ns.text(id)                      -- []u8, como foi dado (não é copiado; quem chama o mantém vivo, como o scanner da v2)
ns.release()
```

O id 0 é «sem nome». É a tabela da v2 (`name_intern_hashed`, `ast/symbol.c:58`): endereçamento aberto, a posição guarda `hash32 << 32 | id`, sempre menos que meia cheia. A posição inicial é `h32 * cap / 2^32` (sem módulo e sem exigir potência de dois), o que dispensa `%` e `&`.

**Protótipo:** `std/names.modal` (130 linhas) sobre `vec` e `hash`. **Teste:** `tests/std_names.modal` (ids, `find` sem criar, 30 rodadas de repetidos, crescimento de 16 para 32 posições, `release`).

**Custo (tabela de cima):** nativo 2,3; backend C 1,14. Decomposição medida (nativo, mesmo programa, só a linha de comparação muda):

| Variante | Tempo |
|---|---:|
| completa (`ns.all[i].s == s`) | 1096 ms |
| só `ns.all[i].s.len == s.len` | 1060 ms |
| sem tocar na entrada (`if 1 == 1`, sem checar o texto; o resultado continua igual) | 642 ms |
| só o hash dos 4 M textos (`nb2.modal`) | 105 ms |
| C `gcc -O2`, completa | 473 ms |

A comparação de `[]u8 == []u8` em si custa 9 ns no nativo e ~0 no C (`eq.modal`), então não é ela. Hipótese (desenho, não medida): o laço do nativo tem muito mais instruções por volta, e isso tira do processador a sobreposição entre as faltas de cache (a tabela e as entradas têm 4 a 5 MB cada, mais que o L3 compartilhado de 4 MB do 3200G). Não consegui confirmar: não há `perf` nesta máquina.

**Falta:** uma tabela `u64 -> u64` (chaves de produto do grafo). Não escrevi; é este mesmo código sem o texto. Entra na fase 2, não aqui.

**Quando desistir:** igual ao hash: se depois dos consertos do nativo passar de 1,2.

##### 3. Arena por fase: `std.arena`

**API:**

```
arena := import("std").arena
slab := import("std").slab
arena a = {}
slab(u32) xs = {}
a.take(&xs, 1000)        -- xs vira 1000 elementos zerados da arena: xs[i], xs.len, for x: xs
a.release()              -- tudo volta ao sistema junto
```

Bump allocator sobre `mmap` em pedaços (1 MiB, ou o que o pedido exigir, cabeçalho de 2 palavras: anterior e tamanho). Alinhado a 8. Não há `free` de uma peça (é o desenho de §9.4.1 / «uma arena por fase»). `slab(T)` é o corpo do `vec` sem crescimento: não faz `push` e não possui memória (um `vec` com `cap = 0` faria `push` escrever fora; por isso o tipo é outro). Linux apenas, como o `vec` (os números de syscall vêm de `target.arch`).

**Protótipo:** `std/arena.modal` (107 linhas). **Teste:** `tests/std_arena.modal` (três tamanhos, um pedaço de 2,4 MB que força pedaço novo, soma, `release`).

**Custo:** nativo 3,1; backend C 1,41 (carga: 20 M `take`, 320 MB de página tocada; os page faults são os mesmos nos dois, então a razão sub-estima o custo do código). Não consegui medir só o caminho de compra sem o page fault; fica como medida a refazer com reuso de pedaço (a API não tem `reset` que guarda o primeiro pedaço; seria o acréscimo natural).

**Limite honesto:** o único jeito de ter memória tipada a partir de um endereço é a vista `*[..]T` com `.at` atribuído, o que a `vec.modal` já faz (`xs.at = u64(at)`). O dono decidiu trocar esse escape por uma primitiva do núcleo (§4.1.2).

##### 4. Escrita de arquivo: `std.io.file` ganha `save`, `append`, `replace`

**API (em `std/file.modal`, mesmo estilo de `read`):**

```
file := import("std").io.file
n, e := file.save("a.txt", "dados")       -- cria ou esvazia; n = bytes escritos
n, e := file.append("log.txt", "linha\n") -- O_APPEND: uma chamada ao sistema por texto curto
n, e := file.replace("a.txt", "dados")    -- escreve a.txt.tmp, fsync, renameat sobre a.txt: nunca fica pela metade
```

Erros: `file.missing`, `denied`, `too_long`, `failed` e o novo `full` (ENOSPC, EDQUOT). `replace` é o que o cache e o log validado de §3.1 e do nove-noves pedem; `append` é o log de acréscimo de §3.1. Números de syscall escolhidos por `target.arch` (`write` 1/64, `renameat` 264/38, `fsync` 74/82); `rename` não existe no arm64, por isso `renameat`. EINTR é refeito; escrita curta continua de onde parou.

**Teste:** `tests/std_file_save.modal` (save, append, replace, leitura de volta, pasta que não existe → `missing`). O arm64 **não foi executado** (só os números da tabela de `target.arch`).

**Nome:** a função não pode se chamar `write` (é primitiva): `func write(path…` dá «expected a newline or ';' after this declaration». Por isso `save`.

**Custo:** não medido (o tempo é do sistema).

##### 5. Argumentos e ambiente: `std.args`

**API:**

```
args := import("std").args
lookup := import("std").args.lookup            -- importar a função direto (ver achado 4)
[4096]u8 raw
n, e := args.cmdline(&raw)         -- "prog\0um\0dois\0"
args.count(&raw, n)                -- 3
args.nth(&raw, n, 1)               -- "um" (um []u8 dentro de raw; "" depois do último)
[16384]u8 env
m, e2 := args.environ(&env)
lookup(&env, m, "HOME").(nil: "")  -- o valor, ou nil
```

**Como:** lê `/proc/self/cmdline` e `/proc/self/environ` por `file.read`. É **Linux apenas** e funciona **hoje, sem mudar o início do processo**. O plano dizia «uma função da std que o início do processo alimenta»; este protótipo mostra que, no Linux, nem isso é preciso. No macOS não há `/proc`: ali o início do processo teria de entregar `argc/argv/envp` (mudança no runtime, não na std). `main()` continua sem parâmetros.

**Limite:** o buffer é do chamador; argumentos além dele são cortados (`n < buf.len` diz se coube tudo).

**Teste:** `tests/std_args.modal` (parse sobre um buffer montado no próprio teste; mais a leitura real de `/proc/self/cmdline` só conferindo `> 0`). Rodado também como executável com `FOO=bar ./g1n one "two words"`: `20 3`, `one two words 0`, `bar`, `unset`.

##### 6. Formatação em buffer: `std.fmt`

**API:**

```
fmt := import("std").fmt
[64]u8 line
u64 at = fmt.text(&line, 0, "pass ")   -- devolve a posição depois (5)
at = fmt.dec(&line, at, 42)
at = fmt.hex(&line, at, 255)
at = fmt.sdec(&line, at, -7)
out := line[0..at - 1]                  -- fatia é inclusiva nos dois lados
```

Nada é escrito além do buffer: o que não cabe é cortado e a posição devolvida é `buf.len`. Os dígitos saem de trás para frente num `[24]u8` e são copiados uma vez (o desenho do formatador em C de `std.md` §6).

**Protótipo:** `std/fmt.modal` (94 linhas). **Teste:** `tests/std_fmt.modal`.

**Custo:** nativo 2,0; backend C 1,22. Duas medidas que importam: com a base como parâmetro (`n / base`) a divisão é real e o nativo ficou em **802 ms** (7,0 vezes); com uma função por base (`n / 10` constante, que vira multiplicação) ficou em **227,6 ms**. Por isso o código tem `ten` e `sixteen` separados. Isto concorda com o `std.md` §6: um formatador em Modal era 2,1 vezes o do compilador; aqui, 2,0 vezes o C.

##### 7. Inteiro de 128 bits como dois `u64`: `std.u128`

**API:**

```
u128 := import("std").u128          -- o tipo (struct com lo e hi)
wide := import("std").wide          -- os construtores
a := wide.from(18446744073709551615)
b := a.add(a)                       -- sub, mul (mod 2^128), div_small(d < 2^32), lt, eq
b.mul_over(b)                       -- o produto estourou 128 bits?
[48]u8 line
n := b.dec(&line, 0)                -- "36893488147419103230"
```

Tudo dá a volta em 2^128, como os inteiros da linguagem. `mul_over` é o que o comptime exato precisa para recusar o estouro. O produto 64×64→128 sai em pedaços de 32 bits (cada produto parcial cabe em `u64`).

**Protótipo:** `std/u128.modal` (154 linhas). **Testes:** `tests/std_u128.modal` e `tests/std_u128_random.modal`. O segundo roda 2.000 casos pseudo-aleatórios (`mul`, `add`, `sub`, `mul_over`, `div_small`) e imprime sete somas; **as sete somas são idênticas às de um Python com inteiros de precisão arbitrária** (`3429547667014411456 1983251036189526983 8832967976090909568 8409330994218299990 1834 8558354877788937015 13783881136913983`).

**Custo:** tabela do início. `mul` + `add` em laço: 12,2 vezes no nativo e 3,8 no backend C (o gcc usa uma instrução `mul` de 64×64→128; o Modal usa quatro multiplicações de 32 bits e deslocamentos). Chamadas de função pequenas custam muito no nativo: com `mul` chamando `wide`, `low`, `top` e `make` foram **1112 ms**; escrevendo as contas dentro do `mul`, sem chamada, **379 ms**. Com o decimal de 10⁹ em 10⁹ (o C usa `v % 10` sobre `__int128`, que chama `__udivti3`), o Modal no backend C fica em 0,87 e no nativo em 2,2.

**Observação:** o uso previsto é o valor de comptime (poucas operações), não um laço quente. A razão de 12 vezes importa pouco ali; o que importa é a correção, que o teste aleatório cobre. Mesmo assim reporto o número como pedido.

**Nome:** o tipo é `u128` e o módulo dos construtores é `wide`. Se o módulo também se chamasse `u128`, `u128 x = ...` dá «backend c: a value of type external is not supported yet» (o nome aponta para o módulo, não para o tipo).

---

##### O que bloqueia, com o erro exato (implementação, não std)

Nenhum item da lista da fase 1 está **impossível** hoje. O que bloqueia é o critério de 1,2 no nativo. As causas medidas, para os engenheiros de backend e semântica:

1. **Divisão por constante a partir de 65.536 não vira multiplicação nem deslocamento.** `--mir`: `a / 8` sai `div.u64 s0, 8` (forma imediata, que o `div_magic` do `emit.c:1167` transforma), mas `a / 65535` sai com imediato e `a / 65536`, `/ 1048576`, `/ 2147483648`, `/ 4294967296` saem `div.u64 s0, s1` (registrador) e o `objdump` mostra `div %r8` real. Causa: `lower.c:5900` (`mir_normalize(k, p.var) < 0x10000`) e `opt.c:457` (`b < 0x10000`) só trocam `BIN` por `BINI` abaixo de 0x10000. Impacto: o deslocamento por 2^32, que todo hash e todo 128 bits precisa, vira ~25 a 40 ciclos. Contorno na std: três divisões por constantes menores (`/ 32768 / 32768 / 4`).
2. **Uma constante de módulo (ou literal grande) dentro de um laço vai para o quadro de pilha.** O `objdump` mostra `movabs $0xbf58…,%rax; mov %rax,0x48(%rdi); … imul 0x48(%rdi),%rax` a cada volta, com uma cadeia de `mov` à memória. Copiar a constante para um local tipado antes do laço (`m1: u64 = k1`) a põe em registrador: o hash grande foi de 97 ms para 17,7 ms (só essa mudança e o corte de `step` como função). Um local sem tipo (`m1 := k1`) dá «13787848793156543929 does not fit int (-2147483648 to 2147483647, 32 bits)».
3. **Função pequena que devolve struct não é incorporada.** A MIR mantém `call words`; cada chamada paga o prólogo com 6 `push`/`pop`. No hash curto isso é 3,0 vezes; no `u128`, 1112 ms contra 379 ms ao escrever as contas dentro do `mul`. Também o laço com `view v = {}` e campos escritos (`v.at = s.at`) põe a vista no quadro (34,6 ms para o grande, contra 17,5 ms com a vista devolvida por função).
4. **Fragilidade da alocação de registradores:** o mesmo algoritmo reescrito de três jeitos deu 17,7, 34,6 e 97 ms (hash grande). Quem escreve a std precisa conhecer isso; não deve ser assim.
5. **`&data[at]` num parâmetro `[]u8` (por valor)** no nativo: «backend native: this unary operator is not supported yet (in 'put_all', which the program calls)». Contorno: `data.at + at` (inteiro). Com `*[]B` (por referência) funciona, como no `file.read` atual.
6. **Estágio com argumentos e genérico:** `xs.(take(a, 1000))` dá «'take': no argument gives T (an untyped number takes the type the others give): say it, `u64(1)`»; com `u64(1000)` dá o mesmo erro. Funciona como método: `a.take(&xs, 1000)`.
7. **Retorno `T, nil` chamado por membro de módulo:** `args.lookup(&env, m, "FOO").(nil: "unset")` dá «'lookup' gives a value or nil, and nothing here takes its nil: take it where it is called…» e «the pattern 'nil' is nil, but the value matched is []u8». Importar a função direto (`lookup := import("std").args.lookup`) funciona. A mesma função e o mesmo estágio, com a função local, funcionam (`nl.modal`).
8. **`-b c -o prog`** grava o fonte C, não um executável (`file g1c` → texto). Para rodar com argumentos é preciso `cp g1c g1c.c; gcc`. Só o nativo gera executável com `-o`.
9. **Fatias são inclusivas nos dois lados:** `buf[0..b.len]` dá «slice out of range (its end is past the end)»; `s[2..1]` dá comprimento 0; texto vazio com `s[i..i + n - 1]` e `n = 0, i = 0` volta ao máximo do `u64` e dá erro. A std tem de proteger o caso `n = 0` (o `hash.bytes` não usa essa forma).
10. **Só x86-64 foi executado aqui.** A leitura de `u64` em endereço não alinhado (a vista do hash) e os números de syscall do arm64 **não foram testados**; o arm64 aceita acesso não alinhado em memória normal, mas isto é conta, não medida.

##### Resumo por item: pode ser escrito hoje?

| Item | API escrita | Roda nos dois backends | Teste | ≤ 1,2 no C | ≤ 1,2 no nativo |
|---|---|---|---|---|---|
| Hash de conteúdo | sim | sim | `std_hash` | sim (1,00) | não (1,31 / 3,0) |
| Tabela e nomes | sim | sim | `std_names` | sim (1,14) | não (2,3) |
| Arena | sim | sim | `std_arena` | não (1,41, com page fault) | não (3,1) |
| Escrita de arquivo | sim | sim | `std_file_save` | n/a | n/a |
| Argumentos e ambiente | sim (Linux) | sim | `std_args` | n/a | n/a |
| Formatação em buffer | sim | sim | `std_fmt` | quase (1,22) | não (2,0) |
| 128 bits | sim | sim | `std_u128`, `std_u128_random` | não (3,8) | não (12,2) |

#### 4.1.2 A vista tipada sobre bytes, primitiva do núcleo (decisão do dono, 17/12)

**O furo de hoje (medido).** A std põe um tipo sobre memória escrevendo o endereço à mão no campo `.at` de uma vista `*[..]T`. A `vec.modal` faz isso com o endereço que o `mmap` devolve. Os protótipos da fase 1 fazem o mesmo para ler oito bytes de uma vez (`hash.modal:26,37`, `v.at = s.at`) e para dar memória tipada a partir da arena (`arena.modal:68,80,99`). Nada confere o tamanho, o tipo nem quanto tempo a memória vive. Qualquer código pode forjar uma vista.

**O que entra (desenho; os nomes são proposta de Claude, à espera do dono).** São duas funções da std implementadas pelo núcleo, no molde de `sys.call` e de `load(T, endereço, deslocamento)`, que já existe (`std/type.modal:33,39`). Nenhuma pede sintaxe:

| Primitiva | O que faz | O que o núcleo confere |
|---|---|---|
| `view(T, b)` | Devolve uma `*[..]T` sobre os bytes de `b: []u8`, com `b.len / sizeof(T)` elementos | Em compilação: `T` é dado puro, sem referência, vista nem união que as contenha, e por isso uma vista não forja referência. Em execução: `b.len` é múltiplo de `sizeof(T)`, e o alinhamento é conferido onde o alvo o exige (`MachineTarget`). A vista não sobrevive a `b`: valem as análises de vistas e referências de hoje (R66, R72, R91) |
| `pages(n)` e `pages_grow(b, n)` | Devolvem um `[]u8` de páginas novas do sistema (`mmap`, `mremap`) e as devolvem ao fim (`munmap`) | O tamanho e o dono. É a única fonte de memória nova da std; a `vec` e a arena passam a usá-la |

**Como a std fica:**

- **o hash** lê palavras por `view(u64, s[0..k])`, e a cauda por `view(u64, s[s.len - 8..])`;
- **a arena** pede `pages(n)` e entrega `view(T, pedaço)`;
- **a `vec`** cresce com `pages_grow`.

Nenhum arquivo da std da v3 escreve `.at`.

**O 1 pra 1 continua.** O `.at` atribuído segue aceito, porque a v3 aceita os mesmos programas que a v2 (decisão 1). O `--audit` passa a listar quem escreve `.at` fora da std, como lista hoje os pontos de falha.

**Onde entra:**

- **Fase 1, na v2.** A v2 compila o fonte da v3 (estágio 0, §4.7). Por isso as duas primitivas entram primeiro na v2, nos backends C e nativo, e entram na lista de confiança do núcleo, ao lado de `sys.call` e `load`.
- **Fase 3, na v3,** com a mesma assinatura.

**Como medir:**

- o hash grande e a arena de §4.1.1 com `view` contra o `.at` de hoje, na mesma sessão;
- um corpus negativo: `view` sobre tamanho que não é múltiplo dá trap com posição; `view` de um `T` com referência é recusado em compilação; uma vista que sobrevive aos bytes é recusada;
- no arm64, a leitura não alinhada, que ainda não foi testada (§4.1.1).

**Desistir ou rever se:** a checagem custar mais de 2% no hash grande; ou se a arena ou a `vec` precisarem de algo que as duas primitivas não exprimem. Nesse caso, o que falta volta ao dono antes de qualquer `.at` voltar à std.

### 4.2 Otimizar ao construir

- Cada instrução passa pelas regras quando nasce, como o fold do LuaJIT a cada emissão (o Cranelift aplica regras parecidas num passe de e-graph; o Go, num passe depois da construção): constantes, cópias e valores já calculados.
- A regra só roda se a função tem a instrução que ela trata, e uma lista de trabalho substitui as rodadas.
- O fold segue os desvios no mesmo passe (E9). Na v2, o protótipo levou o build de `big` de 259 para 162 ms, porque `big` vira constante e o `main` some. Nos exemplos o tempo de compilação não mudou além do ruído.
- As dobras que estouram o orçamento ficam lembradas.
- **Meta** (por função pequena; hoje 3,85 µs, sendo 1,33 de lowering, 0,54 de otimização e 1,98 de emissão): total de até 2,5 µs no nível quente; lowering de até 0,8 µs; otimização, alocação e bytes abaixo de 1 µs no nível frio. Caminho: E8, E1, E5, E10 e E4.
- **Ressalva:** as metas por fase assentam numa divisão dos spans que não bate com a sonda `rdtsc`. Antes de fixá-las, a fase 0 refaz a divisão com contadores `rdtsc` por fase, melhor de N.
- **Desistir de Braun** se, protótipo na v2, a soma de lowering e otimização não cair 20%.

### 4.3 Emitir só o que sobra, e no lugar final

- Uma função pequena o bastante para o inline guarda a MIR e só é emitida se ainda tiver referência no fim (E8).
- O tamanho máximo de cada função é conhecido antes da emissão. O layout vem antes dos bytes, e cada função é escrita direto no seu offset do arquivo (L1, E3).
- O alocador de registradores enxerga o laço, inclusive o corpo inline numa função que chama (X0). Nos laços sem chamada, ganha `rdi`, `rsi`, `rax` e `rcx` (X7, decidido).

### 4.4 Dois níveis de emissão, decididos pela colheita, sem backend C

- **Só o nativo.** A v3 não tem backend C (decisão 5). A referência é o interpretador da MIR, com o avaliador de árvore e a v2 congelada como árbitros (§5.5).
- **Nível frio:** stencils copiados e remendados. A emissão custa 0,97 µs por função pequena em `reached`. Lowering e otimização (1,9 µs) são os mesmos nos dois níveis. Por isso tudo frio corta o build de `reached` em só 15% a 18%, e o executável cresce 2,09 vezes em `reached` (1,48 vez nos 130 exemplos).
- **Nível quente:** registradores, laços e as versões do assentamento. A emissão custa 1,98 µs por função.
- **O frio nunca recebe laço.** Um laço quente em stencils ficou de 6,3 a 10,4 vezes mais lento (produto de matrizes, n = 256), e `fib(35)` 1,66 vez. Sem colheita, tudo vai pelo nível quente, como hoje.
- **O stencil é a função Modal da instrução** (§2.1), compilada pelo nível quente em modo de stencil:
  - furos tipados (slot, imediato, deslocamento);
  - registradores fixos;
  - a continuação como último desvio, que pode ser removido;
  - sem prólogo.

  Cada stencil é um produto do grafo: não há header gerado nem clang no build. Com o furo como deslocamento, o `add_u64` do x86-64 teria 4 instruções em vez das 7 do clang. Isso é conta de codificação, a medir.
- **As versões do assentamento ficam no nível quente.**
  - A segunda versão de um núcleo de três laços custou de 576 a 732 B (`ijk` + `ikj`).
  - A tabela de escolhas custará 8 B por (núcleo, classe), numa página anônima (conta de desenho).
  - Com `--plan`, só a vencedora é emitida, por chamada direta e sem tabela.
- **Falta medir:** o custo em cache de instruções e iTLB do código frio maior (EXP-14), o tamanho do seletor, a fração de código versionável num programa real, e o custo em bytes e tempo de trocar o `minsize` do clang pelo nível quente nas 18 rotinas `RT_*`.
- **Desistir se:**
  - o stencil gerado pelo nível quente passar de 1,10 vez os bytes ou o tempo do clang;
  - o diferencial sem C deixar uma diferença sem explicação;
  - o ganho de um build 90% frio ficar abaixo de 1,15 vez;
  - a escolha mudar entre duas execuções iguais com o mesmo plano.

### 4.5 Link: layout estável pelo nome e link incremental, no modo de desenvolvimento

**O desenho:**

- O endereço de cada função sai do hash do seu **nome qualificado**, e não do corpo, dentro de páginas de 4 KiB.
- Cada página enche até 90%, na ordem do hash. O que não cabe vai para uma zona de transbordo, paginada do mesmo jeito e em dois níveis, e o fim dela é compacto.
- O número de páginas sai de uma série de razão 1,05 sobre o tamanho do texto. As entradas alinham a 8 B.
- Abaixo de 64 KiB de texto, o layout é compacto.
- O resultado depende só do conjunto de funções, nunca do histórico. Por isso o link incremental produz os mesmos bytes do link cheio. O build de distribuição continua compacto e reproduzível.

**Medido por simulação** (rodada de 17/12, sobre o despejo das funções mantidas; ainda não é o linker real):

| Desenho | Vazio em `reached` | Funções iguais no lugar quando um corpo cresce | Bytes reescritos | Páginas tocadas |
|---|---:|---:|---:|---:|
| Compacto (hoje) | 0% | 50,1% | 50,3% | 316 |
| Faixas por classe com lugares em potência de 2 (1ª tentativa) | 69% com enchimento 0,75 (outra variante, com razão 1,25, deu 38,5%) | 100% | 0,00% nesta rodada (1,1% na anterior) | |
| **Páginas pelo hash do nome, alinhamento 8** | **19,6%** (19,3% em `mixed`) | **100%** | **0,00%** | **1** |

- **Função nova no topo:** reescreve cerca de 1% dos bytes (0,99% em `reached`, 0,56% em `mixed`), que são quase só o `main` de 22 KB que a chama. Mas toca 60 páginas em `reached` e 36 em `mixed`, e não uma.
- **O que a simulação não cobre:** dados, cabeçalhos e o tempo de link real; as chamadas a destino fundido pelo ICF (533 funções, 1,1% em `reached`), o que pode subestimar o 0,0% e o 0,1% em menos de 1 ponto.
- **O alinhamento é a maior alavanca do vazio.** Em funções de 52 B, alinhar a 16 custa sozinho 19%: o vazio fica em 30,5% com alinhamento 16, 19,6% com 8 e 15,6% com 4.
- **Chamadas a remendar:** os 14% da primeira tentativa eram artefato da identidade pelo hash do corpo (14,1% com e sem ICF). Com a identidade pelo nome, ficam em 0,0% quando um corpo cresce e em 0,1% com uma função nova.
- **Descartados:**
  - faixas finas por classe: uma edição que cruza um degrau refaz a classe inteira. Com uma função nova em `mixed`, 22,6% das funções se moveram, 40% dos bytes mudaram e 17,3% das chamadas também;
  - ilhas com folga por função: precisam do estado do build anterior, e servem só como acelerador.
- **Link incremental:** grava só as funções com hash ou endereço diferente, 4 B por chamada cujo alvo mudou, e as tabelas inteiras. Cai para o link cheio quando o número de páginas muda (a cada 5% de crescimento, mais ou menos; conta, não medida). Que o incremental dê os mesmos bytes do cheio é propriedade por construção, a provar com `cmp` no CI.
- **Falta medir:**
  - o tempo do link incremental: o critério é pelo menos 3 vezes menos que reescrever o executável;
  - a perda do ganho de partida por gravar num bloco só. Ele foi medido no próprio binário `modal`, e não num executável gerado: 14% na R92 (617 para 533 µs, com o aviso de que comparar sem igualar a gravação inventa de 3% a 14%) e 6% na R98 (679 para 635 µs, em 401 execuções de `hello`);
  - dados, cabeçalhos e funções maiores que uma página.
- **Desistir se:**
  - o vazio passar de 30% com alinhamento 8 num programa real;
  - mais de 5% das edições de crescimento reescreverem mais de 5% dos bytes.

  Nesse caso, volta o compacto com cache de fragmentos por hash.
- **Identidade:** posição, número de erro e endereço vêm do nome e do conteúdo, nunca da ordem de declaração nem do SymId. Na v2, uma função nova ou um `error` novo no topo de `examples/run/errors.modal` muda 9 bytes do ELF, com a mesma saída e o mesmo status; no `hello`, nenhum.
- **Falta definir:** o nome qualificado de uma especialização genérica. Nos exemplos, 96 de 874 funções repetem o nome; a simulação usou `nome#ocorrência`, que depende da ordem. O nome tem de incluir os argumentos da especialização.
- **Edições que não mudam os bytes,** como um comentário ou uma linha em branco, não mudam byte algum de código. As posições ficam na tabela de traps.

### 4.6 Runtime

- **Sem libc e sem loader no Linux:** `rt_sigaction`, `sigaltstack`, `mprotect`, `mmap`, `clone` e `futex` direto. No macOS fica a libSystem, onde não há ABI estável de chamada de sistema. As 18 rotinas `RT_*` de hoje, que são C do clang mesmo no modo de registradores, passam a ser Modal.
- **Pilha por página de guarda,** só em programa com recursão. O prefixo por chamada continua como modo dos alvos sem proteção de memória, com a mesma mensagem e o mesmo status.
  - **A razão no nativo não é velocidade.** Tirar a checagem do `fib(35)` não ganhou nada (66,1 contra 67,7 ms). O ganho do PERF-13 foi medido só no backend C, que a v3 não tem.
  - **As razões a medir:** código menor (17 B por função no x86-64, 24 B no arm64), PERF-09 e a pilha por tarefa.
  - **Desistir:** sem ganho em nenhuma das três, a checagem fica.
- **Fronteira de falha:** `n, e := f()`, sem sintaxe nova. Medido no nativo:
  - entrar e sair da fronteira custa cerca de 4,2 ns ((217,4 − 132,6) ms em 20 milhões de voltas);
  - um trap recuperado não tem custo medível acima do laço;
  - o desenrolar é um salto, sem custo por quadro;
  - uma falha por sinal recuperada custa de 1,06 a 1,52 µs, medido numa sonda em C.
- **Tabela do assentamento:**
  - Fica numa página anônima, só de leitura depois de assentar, e é regravada só na junção do garfo.
  - A segurança vem do protocolo: as versões são equivalentes, então uma leitura velha só muda o tempo. Basta ler uma palavra alinhada.
  - O `mprotect` é endurecimento. Ele custou 0,83 µs com 1 thread.
  - Num reinício de função a tabela sobrevive. Num reinício de processo, o `--plan` leva a escolha ao build seguinte.
- **Green threads e garfo** (G5, FORK-03) como std sobre primitivos pequenos. Cada tarefa tem uma pilha com guarda, reaproveitada. O `mprotect` custou 0,83 µs com 1 thread e 1,54 µs com 3; o `mmap` não foi medido.

### 4.7 Bootstrap e semente

A cadeia tem quatro estágios:

| Estágio | O que é | Quem o compila |
|---|---|---|
| 0 | A v2 em C, congelada e etiquetada | gcc |
| 1 | A v3 | O estágio 0, com `-b native` |
| 2 | A v3 | O estágio 1 |
| 3 | A v3 | O estágio 2 |

- **Ponto fixo:** os estágios 2 e 3 têm os mesmos bytes, em dois hosts e em dois caminhos de diretório. Qualquer diferença bloqueia. Os estágios 1 e 2 diferem por construção, porque o backend de um é o da v2. A v2 já é determinística: `reached` compilado de outro caminho e com outro nome de arquivo dá os mesmos bytes. Isso foi medido só no ELF x86-64 nativo; Mach-O e arm64 faltam.
- **Semente:** na fase 5 entra no repositório uma semente binária por arquitetura de host. É a v3 do estágio 2, sem símbolos. A meta é cerca de 2,4 MB, o tamanho da v2 sem símbolos hoje (2.432.944 B); a semente ainda não existe.
  - Ela é conferida por compilação dupla diversa (Wheeler, DDC): a v2 compila a v3, o resultado compila a v3 de novo, e o resultado tem de ser igual à semente. A premissa do DDC é que o compilador confiável (a v2 com o gcc) tenha origem independente da semente e que os dois não estejam comprometidos de forma coordenada; a v3 também precisa ser determinística.
  - A semente leva junto o header de stencils da geração 0 e a versão do clang que o gerou, porque sem ele o estágio 1 é circular.
  - Os outros alvos saem da semente por compilação cruzada. A v2 lista seis alvos (`x86_64` e `arm64`, em `linux`, `macos` e `none`), mas só `arm64-linux` já foi gerado de fato a partir de um host x86-64. Cada arquitetura de host com semente precisa ser gerada e rodada antes da fase 5.
  - Enquanto a v3 usar só a linguagem da v2 (decisão 1), a v2 compila qualquer commit, e a semente não fica obsoleta.
- **Stencils sem clang, em duas gerações:**
  - a geração 0 é o header de hoje (`STENCIL_CC = clang`, `makefile:45`), que ainda não registra a versão do clang (só diz «GENERATED by tools/stencilgen.c»). Ele passa a registrar a versão numa linha do próprio header, conferida pelo CI;
  - a geração 1 é escrita em Modal e compilada pelo nativo da geração 0, que precisa emitir a própria lista de furos.

  O clang sai do `makefile` quando as duas gerações dão a mesma saída e o mesmo status em toda a suíte, nas provas e no fuzz.
- **Antes do estágio 1,** o padrão da v2 precisa passar a ser o nativo: `backend_default()` ainda escolhe `c`.
- **Tamanho:** a meta é o estágio 2 sem símbolos com até 2,43 MB, o tamanho da v2 sem símbolos. Rever se passar do dobro.

### 4.8 Alvos e embarcado, sem backend C

Levantado em 17/12 pelo engenheiro de embarcado, com cada alvo gerado e, onde havia corredor, rodado.

#### 4.8.1 O que a v2 cobre hoje

O `--help` lista seis alvos: `arm64-macos`, `arm64-linux`, `x86_64-macos`, `x86_64-linux` e, bare metal, `arm64-none` e `x86_64-none`. `MachineTarget` os descreve numa linha cada (`layout.c:16-23`) com nove campos: nome, CPU, SO, tamanho do ponteiro, da palavra, alinhamento de `i64`, endianness, aritmética de 64 bits nativa e capacidades (`SYSOUT`, `EXIT`). Os seis têm ponteiro de 8, palavra de 8, little-endian. Os campos para 32 bits e big-endian existem, mas nenhuma linha os usa. O código que os lê é pequeno: `layout.c:830-832`, `comptime.c:266` (recusa `ptr_size != 8`) e `check.c:14051` (confere o endereço de um registrador contra a largura do ponteiro).

**Medido: nenhum alvo da v2 só existe pelo C.** O backend C recusa `--target` (`target 'arm64-linux' is built by the native backend, not 'c'`). Ele gera para o host, e só isso. Os seis alvos saem do nativo.

| Alvo | Gerado (medido) | Rodado (medido ou documentado) |
|---|---|---|
| `x86_64-linux` | ELF de 234 B (`hello`) | rodou aqui (`--run`, status 3) |
| `arm64-linux` | ELF de 244 B | **não rodou**: sem `qemu-aarch64` aqui; `study.md:232` já diz o mesmo |
| `x86_64-macos` / `arm64-macos` | Mach-O de 4.320 / 16.704 B | **não rodou**: host Linux |
| `x86_64-none` | `blink`: 1.140 B de arquivo | rodou no `elfrun` (status 42, UART `0a 01 02 03 0e 05 06 07`) |
| `arm64-none` | `blink`: 1.232 B de arquivo | **não rodou**: só gerado (RT-01 já diz «arm64 só por desmontagem») |

Dois dos seis alvos nunca foram rodados no host de hoje, e dois só rodam num macOS. A cobertura de alvos da v3 começa por **provar** o que a v2 só gera.

Um achado do corpo do alvo `none`: sem `out` o programa não compila (`target x86_64-none has no system output: declare out: struct with put(self: out, b: u8)`), e sem `flash_origin`, `flash_size`, `ram_origin`, `ram_size` no `build.modal` também não (`target x86_64-none runs without a system: its build.modal gives the memory map`). O alvo é uma descrição mais um perfil de placa, sem `#ifdef`, e a v3 mantém isso.

#### 4.8.2 O que se perde sem o C (decisão 5)

Medido, com o C de hoje como régua:

| O que o C dá | Evidência | Perda real na v3 |
|---|---|---|
| Alvos que só ele alcança | Nenhum alvo listado. O C compila com `gcc -m32` (hello rodou, status 3), mas dos 130 programas de `examples/run` só 74 geram C que o `gcc -m32` compila, e 63 desses saem iguais ao `.expected`. O motivo: o C afirma o layout de 64 bits (`typedef char m_size_28[sizeof(struct p3_any) == 16 ? 1 : -1]` falha em 32 bits). | Quase nada: 32 bits «funciona» por acidente num subconjunto |
| C para um alvo sem SO | **Não existe.** O C inclui `<stdlib.h>` e `<sys/resource.h>` e `clang --target=thumbv7m-none-eabi -ffreestanding` falha com `'stdlib.h' file not found`; `riscv64-none-elf` igual. | Nenhuma: nunca houve C embarcado |
| Outro SO de host (BSD, Windows) | `m_sys` só compila em Linux x86-64/arm64 (`hc.c:24-42`); não medi BSD nem Windows. | Não sei; não há medida |
| Dois compiladores independentes conferindo o programa (QA-03) | `counter` e `device` passam `-std=c99 -pedantic-errors` em GCC e Clang. Mas qualquer programa com guarda de pilha emite `register uintptr_t m_sp __asm__("rsp")` no escopo do arquivo, que `-pedantic` avisa (`board/blink` e `stack_small`). | O oráculo independente some. O substituto é o interpretador da MIR mais a v2 congelada (§4.4), que o plano já prevê |
| `stack` do `build.modal` | O C **ignora** `stack`: `stack_small` dá `10` e `1000`, status 0, e o nativo dá `10` e `the stack is full`, status 1. O teste já exige a diferença (`run.sh:754-758`). | Ganho: some uma divergência da referência de RT-01 |

Resumo: o C não dá alvo, não dá embarcado e não dá verificação estrita completa. O que se perde é o segundo compilador. Isso é o que o §5.5 já cobre com MIR interpretada e v2 como árbitro; a lista de alvos não muda por causa dele.

#### 4.8.3 Lista de alvos da fase 4

**Decidido pelo dono em 17/12 (§8.1, item 5).** A fase 4 sai com os seis alvos da v2, e cada um só conta como coberto se for provado:

| Alvo | Classe | Como a fase 4 o prova |
|---|---|---|
| `x86_64-linux` | provado | roda direto no CI; registro 1 pra 1 contra a v2 e a MIR interpretada |
| `x86_64-none` | provado | `elfrun` em Linux: `blink`, `device`, `counter`, `stack_small` com `out` |
| `arm64-linux` | provado só com emulador | exige `qemu-aarch64` ou host arm64 no CI; sem isso fica «gerado, não provado» |
| `arm64-none` | idem | exige emulador ou placa; o `elfrun` roda arm64 só em host arm64 (`elfrun.c:11-13`) |
| `arm64-macos`, `x86_64-macos` | provado só em host macOS | exige host macOS no CI |

Regra: um alvo só entra na lista «coberto» da v3 se o corpus roda nele com saída e status iguais ao da MIR interpretada. Um alvo gerado e não rodado é dito assim no `--help` e na doc. Depois dos seis, a ordem de candidatos é por custo (desenho, a decidir pelo dono): RISC-V 64 `none` (mesma largura de ponteiro, só tabela de codificação), depois alvos de 32 bits (`thumbv7m`, `riscv32`), que pedem as linhas já previstas em `MachineTarget` (`ptr_size 4`, `has_64 0`, `align_i64 4`) e backend com pares de registradores.

#### 4.8.4 Como um alvo novo entra

1. **Uma linha em `MachineTarget`** (como `layout.c:16-23`). É a descrição; nada mais no compilador pode supor 8 bytes ou little-endian (`layout.c:1-5`).
2. **Uma tabela de codificação.** Na v2 cada arquitetura é um header de stencils gerado pelo clang (`stencils_arm64.h` 23.382 linhas, `stencils_x86_64.h` 10.954; `makefile:58-60`) mais 6-7 linhas em `arch_*.c`, e `emit.c` menciona CPU 43 vezes. Na v3 o stencil é a função Modal da instrução (§4.4) e o codificador é uma tabela: instrução → bytes com furos tipados, registradores fixos, convenção de chamada, tipos de relocação. Novo alvo = nova tabela, sem clang.
3. **Um perfil de placa** (arquivo, não código): `build.modal` com `flash_origin`, `flash_size`, `ram_origin`, `ram_size`, `stack`, e `max_code`/`max_ram` (que por padrão são `flash_size`/`ram_size`, `emit.c:4722-4723`). Dispositivos são `struct` com `@ endereço`. Estouro é erro de compilação (medido abaixo).
4. **Um corredor**: emulador ou `elfrun`. É o que torna o alvo «provado».
5. **Corpus**: os programas de `run/` que não pedem SO rodam no corredor com saída e status iguais.

Acesso a registrador de dispositivo continua explícito e fica fora da otimização (o `--sig` o marca «a device register» e roda em execução; `run.sh`, teste `device.modal`). A v3 mantém essa classificação como produto do grafo, e o certificado do §5.3.1 não pode reordená-lo.

#### 4.8.5 Metas de tamanho e RAM

**Medido hoje**, `examples/board/blink.modal` (recursivo, `stack := 1024`, UART de teste), `--target X-none`:

| | `x86_64-none` | `arm64-none` |
|---|---:|---:|
| Código (menor `flash_size` aceito) | 964 B | 1.056 B |
| RAM (menor `ram_size` aceito) | 1.392 B | 1.440 B |
| Arquivo ELF | 1.140 B | 1.232 B |

A RAM do x86-64 se divide em pilha de valores 1.032, buffer de saída 16, chamadas aninhadas 80, runtime 160 e entrada 96 (mensagem do compilador). A pilha de valores é o `stack` que o programa declara; o resto é custo do runtime.

Comparação, **medido**: o mesmo programa pelo backend C, `gcc -Os`: 2.563 B de texto, 616 de dados, 4.160 de bss, executável de 16.520 B, e depende de libc e SO. O `.o` tem `mrt_buf` de 4.096 B no bss. Com libc estática e `--gc-sections` o texto passa de 770 KB.

**Metas (desenho):**

| Meta | Valor | Por quê |
|---|---|---|
| Código das imagens `none` de `blink`, `counter`, `device`, `stack_small` | não maior que a v2: ≤ 964 B x86-64, ≤ 1.056 B arm64 em `blink` | `max_code` é erro; subir o piso quebra placas que cabiam |
| RAM estática do runtime (RAM sem a pilha declarada) | não maior que a v2: 360 B em x86-64 (1.392 − 1.032), 408 B em arm64 (1.440 − 1.032) | conta; a pilha é do programa |
| Nível de emissão em `none` | **nível quente**; frio só se medido dentro da meta de código | o frio cresce o executável 2,09 vezes em `reached` (§4.4); em flash isso é erro de `max_code` |

**Troca de tamanho por velocidade (a escrever no relatório do passo):** o nível frio compila 15% a 18% mais rápido e o código cresce; em `none` o flash manda, então o frio só vale se `max_code` ainda couber.

**Como medir:** `size`, `nm --size-sort`, o menor `flash_size`/`ram_size` aceito (bisseção como acima), `readelf -lS`; melhor de N para tempo; saída e status contra a MIR interpretada.

#### 4.8.6 Quando desistir

- Um alvo `none` da v3 passar de 1,05 vez o código da v2 em `blink` com o nível quente: fica no nível quente e o codificador é revisto; se ainda passar, o alvo não entra.
- Um alvo sem corredor no CI fica «gerado, não provado»; não entra na lista de coberto.
- O tempo para a tabela de codificação de uma arquitetura nova passar o corpus é medido no primeiro alvo novo, e só então vira critério.
- A pilha: se `panic.stack` antes do estouro (RT-01) falhar em qualquer alvo `none` no corredor, o alvo bloqueia a fase 4.
- Divergência de saída ou status entre dois alvos do mesmo corpus sem explicação: bloqueia.

### 4.9 O compilador em vários núcleos

§5.1 fala em «antes de paralelismo» e não diz como os núcleos entram. Esta seção diz. A máquina de medida tem 4 núcleos (`nproc` → 4; study §7.2).

**Regra.** O paralelismo muda o tempo e nunca o resultado. O executável, os diagnósticos e o arquivo de cache têm de ser os mesmos bytes com 1, 2, 3, 4 ou 7 threads. É o mesmo critério do garfo da linguagem (study G6).

#### O que é independente por função e o que é global

Levantado no código da v2 (`src/v2/compiler`) e nas frações já medidas em §1 e no study §7.2.

| Etapa | Por função? | O que a prende ao resto (v2) | Parcela medida |
|---|---|---|---|
| scan, parse | Por arquivo. Na v3 o corpo é lido quando checado (§4.1), então o parse do corpo vira por função | `big` é um arquivo só: o scan do arquivo não se divide | scan 1,7% e parse 8,6% em `big`; 4% e 10% em `reached` |
| declare, resolve, nomes | **Global** | Monta a tabela de símbolos que todo o resto lê | 0,5% em `big` (1,2 ms) |
| layout de structs | **Global** | A v2 refaz o programa inteiro quando um `==` pede um campo (`main.c`, laço `layout_recompile`) | sem medida própria |
| check | Por corpo, com dependência de leitura | Lê assinatura e ficha de efeitos de cada função chamada; cria especializações; chama comptime | 18% em `big`; 27% em `reached` |
| lowering | Por função | Pede números globais na ordem em que pergunta (`lower.c`: `nglobals`, slot de global dado a quem pergunta primeiro); inline lê o corpo de outra função | 44,8 ms em `big` (19%); 21% em `reached` |
| otimização | Por função | Só 2 variáveis estáticas, de rascunho (`opt.c:44,49`); o fold chama o comptime do chamado (`opt.c:561-571`) | 49,8 ms em `big` (21%); 9% em `reached` |
| registradores | Por função, pura | `regalloc.c` não tem variável estática | 35,3 ms em `big` |
| bytes e desvios curtos | Por função, se o tamanho máximo e o layout vêm antes (§4.3, §4.5) | Na v2 `emit.c` empilha os bytes numa região só, na ordem de chegada | 18,4 + 2,5 ms em `big` |
| `shake`, ICF, `native_end`, ELF | **Global** | Alcançabilidade do programa inteiro e fusão de funções iguais | 3,2 ms (1,5%) em `big`; 6% em `reached` |
| leitura e gravação do cache | Leitura por produto; gravação **global** (um escritor) | O log de acréscimo (§3.1) | 0,11 µs + 6,3 ns por byte |

Duas amarras da v2 que a v3 já remove por outros motivos, e que fazem a ordem das threads importar se ficarem: o código de trap e o slot de global são numerados na ordem em que os lowerings perguntam (study R75), e o número de um erro depende do SymId. A §4.5 (identidade pelo nome, nunca pela ordem) e a §3.1 (chave sem SymId) já pedem isso. Aqui a regra vira requisito de paralelismo.

Dois fatos que limitam o ganho em `big`: ele tem **um** arquivo e **uma** função enorme, o `main` com tudo inline. Só as passagens do `main` somam cerca de 39 ms de 233,8 (otimização ≈ 12, registradores 18,2, bytes 7,6, desvios 1,4; study §7.2). Esse trecho é uma unidade e corre numa thread só.

#### O teto pela lei de Amdahl, 4 núcleos (conta)

Fórmula: `1 / (S + P/4)`, com `S` a parte serial e `P` a parte que se divide, em fração do build. As frações são as medidas de §1 e do study §7.2; **não há medida de quanto do check é de fato independente**, então o check entra em três cenários. É teto: não conta custo de sincronização, de memória nem de cache.

`reached` (54.001 funções; frações de §1: scan 4, parse 10, check 27, lowering 21, otimização 9; o resto, 29%, é registradores, bytes e link, dos quais 6% são `shake` + `native_end` + ICF):

| Cenário | Parte que se divide (P) | Teto com 4 núcleos |
|---|---:|---:|
| Só a cadeia por função: lowering, otimização, registradores, bytes | 52% (21 + 9 + 22) | **1,64 vez** |
| Idem e metade do check | 65,5% | 1,97 vez |
| Idem e o check inteiro | 79% | 2,45 vez |
| Idem, o check e o parse e scan | 93% (serial: resolve e link, 7%) | 3,31 vez |
| Limite com infinitos núcleos, no último cenário | 93% | 14,3 vezes |

`big` (233,8 ms; só a cadeia por função = 150,8 ms; o trecho de uma função só, 39,2 ms, é o piso do tempo paralelo; 12,4 ms do «registradores, bytes e ELF» não têm divisão por fase e ficam como serial):

| Cenário | Tempo paralelo | Teto |
|---|---:|---:|
| Cadeia por função, com o `main` como caminho crítico | 122,2 ms | **1,91 vez** |
| Idem e scan, parse e check (216,7 ms divisíveis) | 71,3 ms | 3,28 vez |

Leitura:

- **A lei limita a cadeia por função a 1,64 vez em `reached`.** Sem paralelizar o check, 4 núcleos não chegam a 2 vezes. O check (27%) pesa quase o que lowering e otimização juntos (§1), e é o item que decide se o teto passa de 2.
- **O teto cai com a otimização que o plano já faz.** E8 e E9 (§1, §4.2) tiram o trabalho que o `shake` jogava fora (53% em `big`) e o `main` inteiro. A parte divisível encolhe e a serial (resolve, link, escrita) cresce em fração. O teto desta seção vale para o compilador de hoje; a medida na v3 refaz a conta.
- **Edição de uma função é uma unidade.** O ciclo de edição (menos de 1 ms, §5.1) não ganha nada com núcleos. O ganho é do build frio, de CI e da primeira compilação. É também o caso em que o build mais pesa.

#### A unidade de trabalho

A unidade é o **produto** de §2, e não a função solta nem a fase.

- **Um lote de funções** (ou um grupo, §3.1) percorre a cadeia inteira numa thread: check, lowering, otimização, registradores, bytes. Nenhuma fase espera outra no meio, e o lote usa uma arena só (abaixo).
- **Grão mínimo, conta.** Uma função pequena custa 3,85 µs (§1). Um revezamento por futex entre duas threads medido nesta rodada custa 2,88 µs de ida e volta, melhor de 7 com 200.000 voltas, com a máquina carregada (carga 3,5). Despachar uma função por vez gastaria mais que o trabalho. Para a sincronização ficar abaixo de 3% do trabalho do lote, o lote tem de passar de uns 100 µs: cerca de 25 funções pequenas. É ponto de partida, a medir na fase 2 por varredura do tamanho do lote.
- **Dependências entre produtos.** O check de uma função precisa da ficha dos chamados. Uma função pede a ficha de outra; se ela ainda não existe, a thread a calcula. Como o produto é puro, duas threads que calculem a mesma chegam ao mesmo resultado, e a primeira a publicar vale (a segunda é descartada pela chave). Um ciclo de chamadas é um nó só, como no F2 (study R75).
- **Fronteira serial.** Resolve, nomes, layout e o índice de funções com nome qualificado e número de ordem de declaração (que só serve para ordenar diagnósticos) saem de uma passagem serial antes do trabalho paralelo. Depois dela, a tabela de nomes é só de leitura.

#### Determinismo: a saída não depende da ordem das threads

Cinco regras. Cada uma tem um teste (abaixo).

1. **Nada é numerado por ordem de chegada.** Slot de global, código de trap, número de erro e especialização saem do nome qualificado e do conteúdo (§4.5), nunca de um contador compartilhado. O produto carrega referências simbólicas, e o link as resolve numa passagem serial ordenada por nome. É a regra que a v2 hoje quebraria (study R75).
2. **A junção ordena por chave.** O resultado de cada lote entra no executável pela posição que o layout dá ao nome (§4.5), e no cache e nos relatórios pela chave. A ordem de término não é lida por ninguém.
3. **Diagnósticos saem na ordem do fonte.** Cada produto guarda os seus; a junção os ordena por (arquivo, número de ordem de declaração, posição). Isso mantém a lista igual à da v2 no oráculo 1 pra 1 (§5.5).
4. **O orçamento de comptime é por avaliação.** Conta passos da MIR da v2 (decisão 8.2.1), numa conta da própria avaliação. Nenhum orçamento é compartilhado entre threads, senão o ponto do erro dependeria do agendamento.
5. **Quem cria algo global, como uma especialização, propõe e não grava.** A thread guarda a proposta na arena dela, com a chave; na junção as propostas com a mesma chave se fundem e as demais entram ordenadas. O resultado é o de uma execução serial em qualquer ordem, porque o produto é função pura da chave. Dois resultados diferentes para a mesma chave são um defeito e o modo de verificação o acusa.

**Teste de determinismo (desenho):** o executável com `--jobs` 1, 2, 3, 4 e 7, e com a fila embaralhada por uma semente (cada thread dorme um tempo aleatório antes de cada lote), `cmp` byte a byte do executável, do arquivo de cache depois da junção e da saída de diagnósticos. Vale em todo o corpus de §5.5 e no fuzz. **Qualquer diferença é bloqueio**, como no ponto fixo do bootstrap (§4.7). Esse teste entra na fase 2, antes de qualquer outra otimização de velocidade.

#### Arena por thread

- Cada thread tem a **sua arena**: páginas de `mmap` pedidas por ela, sem trava, descartadas inteiras quando o lote termina. É a «arena por fase» de §3.1 e §5.4, com um eixo a mais.
- O **produto sai da arena** para um armazém de leitura comum (segmento por thread, imutável depois de publicado). Nenhuma thread guarda ponteiro para a arena de outra.
- **Memória, conta.** O pico de hoje é de 31 MB (só checando) e 43 MB (gerando) no `big` do `bench.sh`. Com a arena do lote descartada ao fim dele, o pico fica perto de «o que o armazém guarda + N lotes em andamento», e não de N vezes o programa. O tamanho do lote é então também o teto de memória (o mesmo botão do validador, §5.5). A medir.

#### Os primitivos que a v2 já tem (medido nesta rodada)

| Primitivo | Estado hoje |
|---|---|
| Chamada de sistema | Existe: `std.sys.call` (R21 a R25), em Modal, nos backends nativo e C |
| `futex` | **Funciona** de um programa Modal, por `call(202, &palavra, ...)`: `WAKE` sem espera devolve 0 e `WAIT` com valor diferente devolve -11 (EAGAIN), no nativo e no C |
| `clone` | **Não funciona só com `sys.call`.** O filho nasce numa pilha nova e volta da chamada para dentro do quadro do pai. No C o filho imprimiu de novo a linha do pai; no nativo, o programa terminou com núcleo despejado. Falta uma rotina de runtime que crie a thread e entre no código dela sem voltar ao quadro do pai (é o G5 do study, ainda sem implementação) |
| Operação atômica (soma, troca com comparação) | **Não existe** em Modal nem em `std/`. A linguagem também não tem `\|` nem outro operador de bits (erro «expected a newline or ';'»), então as flags do `clone` vão como soma |
| Executor | O G5 do study (green threads, 1 trabalhador, e uma biblioteca da std com um trabalhador por núcleo, `clone` e `futex` diretos no Linux) está **só desenhado**. A fila de capacidade 1 do teste do study (G, ordem proposta) vale também aqui |

Consequência: o compilador v3 não precisa esperar um executor de green threads. Ele precisa de um **pool de threads do sistema** (a camada de baixo do G5) com duas coisas que hoje faltam: o `clone` com entrada limpa e a espera por `futex`. Nenhuma pede sintaxe: são rotinas do runtime e funções da std, no molde do `sys.call` (decisão 1).

**Desenho sem operação atômica (opção A, decidida em §8.2, item 13).** Uma thread principal reparte lotes por **caixas de correio**, uma palavra por trabalhador: escrita comum pela principal, leitura e `futex` pelo trabalhador, resposta numa palavra do trabalhador. O estudo já diz que o garfo não precisa de atômico quando a junção basta (study, «Ninguém mais alcança este dado durante o garfo»). O custo é uma thread que reparte, e por isso lotes de ~25 funções ou mais.

**Desenho com atômico (opção B, só se A não chegar a 85% do teto).** Uma fila comum com `fetch_add`. Mais simples de balancear, mas pede uma instrução nova na MIR (função da std, como `sys.call`) e um stencil por arquitetura, mais as barreiras do arm64.

#### A fila de lotes do validador divide os núcleos com o build

O validador de §5.5 usa a mesma fila, com duas classes.

| Classe | Quem | Regra |
|---|---|---|
| Caminho crítico | Lotes do build | Têm preferência sempre |
| Ociosa | Lotes do validador | Entram quando não há lote de build pronto; no máximo `K` em andamento |

- **Build de desenvolvimento:** `K` = 1 enquanto houver lote de build. A validação aproveita o tempo morto: a junção serial, o link e a espera de I/O. Ela não segura o build, como §5.5 pede.
- **Build de distribuição:** quando o último lote de build termina, `K` = todos os núcleos até a fila de validação esvaziar. §5.5 diz que o build de distribuição só sai com tudo validado, então a validação entra no tempo total dele e é o que vale medir.
- **Memória:** cada lote do validador é uma arena, descartada no passo 4 do ciclo de §5.5. O pico de memória é `N_construção × lote + K × lote_validador`. O tamanho do lote é o botão.
- **Sem fome:** um lote de validação com mais de um tempo limite na fila passa a classe de build. Em desenvolvimento a fila de não validados não cresce sem parar (o critério de §5.5).

#### O que fica sequencial

- scan e parse do arquivo de topo, declare, resolve, nomes, layout de structs (fronteira serial, acima);
- o índice de funções e a numeração dos diagnósticos;
- o link: `shake`, ICF (o hash por função pode se dividir, a fusão não), layout, escrita do executável: 1,5% em `big`, até 6% em `reached`. Não vale paralelizar antes dos 6% virarem o gargalo, o que o teto de Amdahl mostra só depois de a cadeia por função cair;
- a gravação do log do cache, por um escritor só, depois da junção;
- o fold e o comptime que dependem de ordem de avaliação do usuário (efeito de saída): serial, como o garfo da linguagem rejeita `sys.call` num ramo (R23).

#### A meta e quando desistir

Metas **escolhidas**, não calculadas, e relativas ao mesmo compilador v3 com `--jobs 1` na mesma máquina, melhor de 9 execuções, mesmo `reached`:

| Etapa | O que entra | Teto (conta) | Meta | Desistir da etapa se |
|---|---|---:|---:|---|
| P1 | Cadeia por função, em lotes, 4 núcleos | 1,64 vez | Pelo menos 1,4 vez (85% do teto) | Abaixo de 1,25 vez depois de tratar contenção de memória e tamanho de lote |
| P2 | P1 e o check por corpo | 1,97 a 2,45 vezes | Pelo menos 1,8 vez | O ganho sobre P1 for menor que 15%, ou a fração do check fora da cadeia de dependências, medida, ficar abaixo de 50% |
| P3 | P2 e parse por corpo | até 3,31 vezes | Só se P2 mostrar a serial de scan e parse acima de 10% | Nunca antes de P2 |

Critérios gerais para desistir de tudo:

1. `--jobs 1` mais de 3% mais lento que o compilador sem a infraestrutura de threads;
2. o tempo total de CPU (soma das threads) subir mais de 25% contra `--jobs 1`;
3. uma diferença de byte, entre quantidades de threads, que o teste de determinismo ache e que custe mais de uma semana para explicar. A etapa fica bloqueada, e o plano volta ao build serial;
4. o pico de memória com 4 threads passar de 2 vezes o de `--jobs 1`.

**A medir (fase 2, no grafo):** a fração do check fora da cadeia de dependências; o tamanho de lote que equilibra sincronização e balanceamento; o tempo de parede com 1, 2, 3 e 4 threads (a lei prevê o formato da curva, não o valor); o ganho do build frio contra o do quente, que já poupa trabalho pelo cache (§3.1).

**Onde entra nas fases (§6):** o pool e o teste de determinismo na fase 2, junto com o grafo; P1 na fase 4, com o backend; P2 depois que a fase 3 existir. O `clone` com entrada limpa e a espera por `futex` pedem a mesma peça do G5 da v2 (study G); se o G5 não sair antes da fase 2, o pool vira item da fase 1 (std e runtime).

### 4.10 O contrato da MIR v3

Levantado em 17/12 pelo engenheiro de frontend, com as contagens feitas por script sobre `src/v2/compiler` (commit d489de0).

#### 4.10.1 A MIR de hoje (medido)

A MIR da v2 é um vetor plano de `MirInst` (`mir.h:~210`): `{op, sub, var, d, a, b, imm}`. Os operandos são **slots de quadro de 8 bytes**. Não é SSA: um slot é escrito quantas vezes for preciso, e o `ADDR` pega o endereço de um slot. Os rótulos são instruções (`MIR_LABEL`).

| O quê | Número | Fonte |
|---|---:|---|
| Instruções (`MirOp`) | **26** | `mir.h`, enum; `count.sh` |
| Formas, contando subtipos | **60** (conta: 26 + 9 `MirBinOp` extras em BIN + 9 em BINI + 6 de `MirWrite` + 4 de CALL + 3 de TRAP + 2 de LOAD/STORE de dispositivo + 1 de STR bytes) | `mir.h` |
| Variantes inteiras | 8 (`u8..i64`) | `mir.h` |
| Stencils gerados (x86-64) | 802, mais 18 rotinas de runtime | `stencils_x86_64.h`: `ST__COUNT` na linha 832, entradas nas linhas 30–831; `RT__COUNT` |
| Funções que enumeram instruções por `switch` | **27 `switch`** em 6 arquivos (lower 8, emit 8, opt 5, regalloc 3, vector 2, comptime 1) | grep (relatório em `step2/mir.md`) |
| Funções auxiliares «lê/escreve/produz» repetidas | **19** distintas (`lower.c`: `makes_address`, `slot_read`, `slot_written`, `inst_writes`, `reframe_inst`, `produces_value`; `opt.c`: `produces`, `reads`, `live_reads`; `emit.c`: `acc_operand`, `can_produce_acc`, `reads`, `writes`, `count_readers`, `clobbers`; `regalloc.c`: `inst_reads`, `inst_writes`, `only_makes`; `vector.c`: `makes`) | grep |
| Comparações `op ==` / `op !=` | 256 | grep |

**Quem tem efeito, trap ou memória** (medido no código; a classificação é minha, do que cada `case` faz em `comptime.c:run` e em `opt.c:produces`):

| Classe (v2) | Instruções | Efeito | Trap | Memória |
|---|---|---|---|---|
| Valor puro | CONST, COPY, NEG, NOT, NORM, BIN, BINI, STR, DESC, GADDR | nenhum | só BIN/BINI com `MB_DIV` (o lowering coloca antes um `JNZ` + `TRAP`; a divisão em si não tem trap) | não |
| Quadro | ADDR, ZERO, MOVE, LOADN | escrevem slots | não | MOVE, LOADN leem/escrevem blocos |
| Memória | LOAD, STORE | STORE escreve; LOAD de dispositivo (`sub = MIR_MEM_DEVICE`) é efeito | não (o limite é um `JNZ`+`TRAP` antes) | sim |
| Global | GLOAD, GSTORE | GSTORE | não | variável de módulo |
| Controle | LABEL, JZ, JNZ, JUMP, RET | desviam | não | não |
| Chamada | CALL (5 formas: normal, tail, guard, sys, fork) | qualquer | herdam do que chamam; `GUARD` recebe o panic | qualquer |
| Saída | WRITE (7 formas) | escreve na saída | não | não |
| Trap | TRAP (4 formas: final, part, open, keep) | encerra (ou escreve parte da mensagem) | é o trap | não |

Um fato central: **nenhuma instrução «tem» trap.** O trap é uma instrução à parte, `MIR_TRAP`, atrás de um desvio. Em `lower.c` ele nasce em 6 chamadas de `trap_end` (linhas 2854 índice, 5556 `anytype`, 5951 divisão, 6087 índice, 7129 e 7502 `unhandled`) e uma de assert/raised (5356). O verificador **decide o mesmo fato de novo**, à parte, em `check.c` (`note_panic`: linhas 6973, 7467, 12020, 13271, 13277, 13317, 13712; mais 1026 e 4001). Dois lugares decidem «aqui pode parar», e a mão os mantém iguais.

A posição do trap está **dentro dos bytes da mensagem**: `lower.c` formata `"%s:%d:%d"` (`path:linha:coluna`) em 6 lugares (2848, 5353, 5551, 5941, 6062, 7495) e põe o texto em `MirString`. É a causa de a posição entrar na chave do cache (§1 do plano: «a chave do cache leva linha e coluna»). São 7 números de panic (`cx.h:920-926`).

**A forma de hoje não é SSA** (medido, aproximado). Em `--mir -b native` dos 130 programas de `examples/run/`, depois da otimização: 1.275 funções, 28.902 instruções, 8.321 slots definidos, dos quais **3.493 (42,0%) têm mais de uma definição** estática. O script só reconhece as definições que o texto de `--mir` mostra (CONST, COPY, LOAD, STR, GLOAD, GADDR, ADDR, DESC, NEG, NOT, NORM e `sN = op`), e a reutilização de slots como temporários infla o número. Não vale como «taxa de phi» futura: é só a distância até o SSA. Os 130 programas têm 2.042 rótulos e 2.405 desvios. O `ADDR` aparece 1.379 vezes (4,8% das instruções), `MOVE`+`LOADN`+`ZERO` 340 (1,2%): é o quanto de memória-no-quadro o SSA tem que tratar como objeto, e não como valor.

#### 4.10.2 A métrica «lugares por instrução», hoje contra a meta

Repita com `bash work-mir/count.sh` (grep de `\bMIR_X\b` em `src/`, em todos os arquivos; «arquivos» inclui `mir.h`, `tools/experiments/affine.h` e `tests/run.sh` quando citam a instrução).

| | Arquivos | Linhas | Linhas `case MIR_X` |
|---|---:|---:|---:|
| Média das 26 | **6,8** (176/26) | **39,5** (1.026/26) | **14,0** (364/26) |
| `MIR_MOVE` (repete a conta do plano) | 7 | 37 | 14 |
| Maior | BIN: 8 arquivos, 71 linhas | | BIN, BINI: 24 |
| Menor | DESC: 5 arquivos, 11 linhas | | JUMP: 4 |

A tabela completa das 26 está no relatório (`step2/mir.md`). **Meta: 1** (a linha da instrução na tabela de §4.10.4). Definição precisa da métrica, para não haver trapaça: *lugares que nomeiam a instrução fora da tabela, nos consumidores* (interpretador, fold, ficha, stencil, alocador, imprimir, serializar). A meta é **0 fora da tabela**. Quem **produz** a instrução (o construtor que emite um `Load`) usa o nome, e isso não conta: usar não é definir. Regras de reescrita específicas (por exemplo o `div_magic` do emissor, `emit.c:1170`) são tabela à parte de **regras**, e a métrica as lista separada, sem escondê-las.

**Como medir na v3:** o mesmo `count.sh`, na árvore da v3; passa se, para toda instrução, `grep` fora de `mir/inst.modal` e dos produtores der 0 linhas de `case`. Vai para a CI. **Quando desistir:** se depois da fase 3 a média de linhas por instrução fora da tabela e dos produtores for maior que 3, a derivação não está fechando (alguma instrução precisa de código à mão em demasia). Então a tabela vira só documentação e a ficha volta a ser escrita à mão.

#### 4.10.3 O formato: SSA com parâmetros de bloco (desenho)

**Escolha: parâmetros de bloco, não `phi`.** Construção direta da árvore, pelo algoritmo de Braun et al. (E4, já no plano): quando um bloco é selado e um valor tem que vir de vários predecessores, a variável vira um parâmetro do bloco, e cada desvio que chega lista o valor.

Por que parâmetros de bloco:

1. **O desvio é auto-contido.** Em `phi`, o significado depende da ordem dos predecessores; quem remove ou reordena um predecessor (o inline, a poda do `shake`) tem que reescrever todos os phis do destino. Com parâmetros, o desvio carrega seus argumentos e mais nada.
2. **Cabe no modelo de uma instrução = uma função.** `jump(b, args…)` é uma atribuição paralela, e o interpretador a faz sem tabela de predecessores. Um `phi` precisa de «de onde vim», um estado a mais no interpretador, no fold e na ficha.
3. **Já é o que o alocador faz.** Hoje as cópias de fim de bloco entram como `COPY` antes do `JUMP` (`copy` é a instrução mais frequente, 4.545 de 28.902 no corpus). Com argumentos, a cópia é parte do desvio, e o alocador decide se ela existe.
4. **Chave de cache estável.** Sem `phi`, nada na chave depende da numeração dos predecessores.

Contra: um bloco com muitos parâmetros e muitos predecessores repete valores nos desvios. É o mesmo tamanho do `phi`; a diferença é onde fica escrito. O Cranelift faz o mesmo: «Cranelift does not have phi instructions but uses BB parameters instead» (`cranelift/docs/ir.md` no repositório do wasmtime, conferido em 17/12). O `mir.h` já cita Cranelift e QBE como forma de referência (`mir.h:3-4`).

**O que o SSA cobre e o que fica de fora (desenho).**

- **Valores** são escalares de um slot (64 bits, com a variante `u8..i64` no tipo). Definidos uma vez, usados dominados.
- **Objetos de quadro** (o que tem `ADDR`, ou ocupa mais de um slot: struct, array, janela de chamada) ficam como objetos nomeados com `load`/`store`/`copia de bloco`, e não viram valores na construção. Um objeto que nunca tem o endereço tomado e cabe em registradores é promovido por um passo próprio (SROA), que é **proposta a medir**, com o corpus acima como entrada: 4,8% de `ADDR` e 1,2% de blocos dizem quanto sobra.
- **A janela de chamada** (`frame_size + i`, resultado no slot 0) deixa de ser um número de slot: `call` tem uma lista de argumentos e uma lista de resultados (várias palavras para struct). O backend refaz a janela.
- **Os traps de fork, o `GUARD` e o `TAIL`** são formas de `call` e de `trap` (§4.10.5), não instruções novas.

**Quantas classes (conta, de 26 para 19):** tira `COPY` e `LABEL` (viram renomear e cabeçalho de bloco): 24. `BINI` vira `BIN` com um operando constante (a escolha de «imediato de 16 bits» é do emissor): 23. `JZ`/`JNZ` viram um `br` com dois alvos: 22. `MOVE` e `LOADN` viram uma cópia de bloco, com a origem em objeto ou em endereço: 21. `NEG`, `NOT`, `NORM` viram `un` com o `sub`: 19. As 19 classes: `const`, `un`, `bin`, `load`, `store`, `copia`, `zera`, `objeto` (o que é o `ADDR`), `gload`, `gstore`, `gaddr`, `str`, `desc`, `jump`, `br`, `ret`, `call`, `write`, `trap`. É desenho: a fusão só vale se cada uma das 19 couber numa definição (§4.10.4).

#### 4.10.4 O que cada instrução declara, num só lugar

Uma instrução é uma **linha de tabela mais uma função Modal**. A tabela só tem o que a função não diz:

| Campo | Vem de onde | Já existe hoje? |
|---|---|---|
| nome, classe | a linha | sim (`MirOp`) |
| operandos: valor, imediato (buraco do stencil), bloco, símbolo, texto; quantos resultados | a linha | não: está espalhado nos 19 auxiliares de §4.10.1 |
| **tipo** do resultado e dos operandos | a assinatura da função | sim: o compilador checa a função |
| **semântica** | o corpo da função | não: hoje é um `case` em `comptime.c`, outro no emissor C (que sai com a v3) e uma cópia em `mir_compute` |
| **efeito** (puro, lê global, escreve, saída, desvia) | **derivado do corpo**, pelo verificador | em parte: `--audit` já lista as escritas (`system interface (write)`) e `comptime_fold_call` já recusa chamada com efeito |
| **trap** (quais panics, entre os 7) | **derivado do corpo** | em parte: `--audit` lista «can stop at run time (…)» a partir da MIR |
| **custo** (passos de comptime; bytes e ciclos estimados) | a linha | hoje é 1 passo por instrução, igual para todas (`comptime.c:836`, `FOLD_STEPS` 20.000 por chamada, `comptime.c:1925`) |

**Medido, com programa que compila hoje** (`work-mir/inst.modal`, `-b native --run` e `-b c --run`, saída e status iguais: 205032704, true, 3 e depois `division by zero`, status 1). Três instruções como funções comuns, e a mesma função usada por quem executa (`run2`, com `f: function(...)` dado em compilação, sem chamada em execução):

```
add_u32(a, b: u32): u32 { return a + b }
div_u32(a, b: u32): u32 { return a / b }
lt_u32(a, b: u32): bool { return a < b }
run2(f: function(u32, u32): u32, a, b: u32): u32 { return f(a, b) }
```

O que isso prova, e o que não prova:

- **Prova:** a semântica do inteiro (envolve em `u32`: 4.000.000.000 + 500.000.000 = 205.032.704) sai da função. O tipo do resultado é parte da definição: escrever `lt_u32` com resultado `u32` dá o erro `the result should be u32, as the function declares, but it is bool` (`inst.modal:6:26`).
- **Prova:** `--audit` deriva o trap da função: `can stop at run time (1 guard…)`, `division by zero (in div_u32)`; e para `load_u8(p: []u8, i: u64): u8 { return p[i] }` (`inst2.modal`), `index out of range (past the string's end)`. Efeito e trap saem do corpo, sem tabela.
- **Não prova:** `load`, `store`, `objeto`, `gload`: o que lê um endereço bruto. Nesta sessão não achei como escrevê-los como função Modal sem uma primitiva; o `std/type.modal` usa `load(member, ptr, offset)`, e o `field` de §4.1, que roda nos dois backends, passa por ela. A decisão está em §8.2, item 8.
- **Problema achado:** a posição do trap sai da **definição** (`inst.modal:4:36`, onde está o `/` de `div_u32`), e não de quem usou a instrução. Em v3, a posição do trap na MIR é a do programa do usuário, então a definição da instrução só pode dizer o **tipo de panic**; o lugar vem da tabela de §4.10.5. Isso é a razão técnica de a tabela de traps ficar no contrato.

**Quem lê a mesma definição (desenho):**

| Consumidor | O que lê | O que deixa de existir |
|---|---|---|
| Interpretador (comptime) | chama a função da linha; conta `custo` do orçamento | `run()` com 26 `case` (`comptime.c:845`) |
| Fold | se todos os operandos são constantes, efeito é puro e a função não dispara trap, avalia a função; senão deixa | `fold()` e `mir_compute` (`opt.c:429`, `lower.c:2353`) |
| Ficha de efeitos | efeito e trap derivados do corpo, compostos sobre o corpo da função | `note_panic` em 7 lugares de `check.c` (mais 2 diretos), que repetem o que o lowering decide |
| Stencil | a função compilada pelo nativo; os operandos `imediato` viram buracos | `stencils.c` à mão (942 linhas, 802 stencils gerados) |
| Alocador, vivacidade, reframe, imprimir | os tipos de operando e resultado da linha | os 19 auxiliares de §4.10.1 |
| Cache (serializar) | os mesmos tipos de operando | `mir_clause_export` por instrução |

**Freio:** a derivação não pode gerar stencil mais lento que o escrito à mão (§2.1, já no plano). Medir: o `fib` e o laço de `reached` no nível quente. **Falta medir** a viabilidade do stencil gerado da função de instrução, e é a decisão que o §6 deve checar na fase 1.

#### 4.10.5 A tabela de traps e as posições fora da chave

**O que é (desenho).** Cada função da MIR tem uma tabela `traps[]` fora do corpo: `{tipo de panic, texto fixo, arquivo, posição em bytes}`. A instrução `trap` leva só o **índice** `site` (1 imediato) e o tipo. Ela substitui o `MirString` com `path:linha:col` que o lowering monta hoje (6 lugares).

**Por quê (medido + conta).** A posição dentro dos bytes é a causa de 4.096 de 4.096 funções serem regeneradas por uma linha de comentário (§1). Os `TRAP` são 554 das 28.902 instruções do corpus (1,9%, conta) e todos carregam hoje uma mensagem própria.

| Parte | Dentro da chave | Fora da chave (tabela, relocada no link) |
|---|---|---|
| Quais traps existem, em que ordem, de que tipo | sim | |
| O índice `site` de cada `trap` | sim | |
| Arquivo, posição, texto «division by zero» etc. | | sim |
| Partes dinâmicas da mensagem (`assert`, `raised`, `fork`) | sim (como instruções `trap_part`) | |

**Regras.**

1. A ordem dos índices é a ordem dos `trap` no corpo. Um comentário não cria nem tira `trap`: os índices e a chave não mudam; só a tabela muda, e a tabela é produto de outra chave (arquivo + deslocamento).
2. O texto final da mensagem é montado da tabela, no panic, e o formato bate byte a byte com o de hoje (o 1 pra 1). `known_bounds` e as outras provas só tiram `trap` do corpo; a tabela fica com a entrada, que não pesa em execução.
3. **A ficha de efeitos** lê os tipos de panic dos `trap` do corpo, e V6 do §5.3.1 compara tabela com tabela. Isso substitui os 7 lugares de `note_panic`: um fato, uma fonte.
4. **Inline:** o `trap` copiado guarda a entrada da função original (a posição que a v2 imprime hoje).

**Como medir.** (a) Uma linha de comentário no topo de um programa de 4.096 funções: o número de funções regeneradas (hoje 4.096 de 4.096, do §1); meta 0. (b) O tamanho do executável do `big` do `bench.sh` com e sem a tabela; meta: não maior. (c) A saída de **todos** os traps do corpus igual em texto. **Quando desistir:** se (c) falhar por mensagens que têm pedaços construídos em execução (`trap_part`, `FORK_MADE`) e a tabela não os cobrir, a tabela só cobre os traps estáticos e os dinâmicos ficam como hoje; o ganho cai para o que (a) medir.

#### 4.10.6 Ordem de entrega

| Passo | O quê | Verificação |
|---|---|---|
| 1 | `count.sh` na CI da v2 como linha de base (26 instruções, 176 arquivos-instrução, 1.026 linhas, 364 `case`) | os números de §4.10.2 reproduzidos |
| 2 | Definição das 19 classes como funções Modal, só as que compilam hoje (valor puro, controle, saída) | `-b native --run` e `-b c --run` iguais |
| 3 | Tabela de traps com índice, ainda na v2, atrás de uma opção | (a), (b), (c) acima |
| 4 | Memória e quadro, sobre a primitiva `load` (§8.2, item 8) | corpus de 130 programas pelo interpretador |

---

## 5. Os seis eixos

### 5.1 Desempenho

| Medida | v2 hoje | Meta da v3 | Referência externa medida |
|---|---|---|---|
| Build de `big` (16.384 funções, gerador do §7.2) | 234 ms | Abaixo de 100 ms antes de paralelismo (meta escolhida, sem cálculo); com 4 núcleos, ver §4.9 | `gcc -O2` reduz o mesmo programa a 480 B |
| Custo por função pequena, da árvore aos bytes | 3,85 µs | Até 2,5 µs no nível quente (§4.2) | TPDE: de 8 a 24 vezes mais rápido que o `-O0` do LLVM, só no back-end; de ponta a ponta, 17% em média (arXiv 2505.22610) |
| `fib(35)` | De 1,7 a 2,0 vezes o `gcc -O3` do C equivalente, conforme a carga (78,8 contra 39,3 ms; 64,2 contra 37,2 ms em outra sessão) | Até 1,5 vez (meta escolhida, sem cálculo); passar o GCC não está garantido | `gcc -O3` |
| Laço `ikj`, n = 256, `u64` | De 29 a 33 instruções por elemento, conforme o fonte; 2,7 vezes o tempo do `gcc -O3` | Até 8 instruções e até 1,5 vez o tempo | `gcc -O3` escalar: 6 instruções |
| Edição de um corpo | 14,1 ms com 4.096 funções | Menos de 1 ms até o executável (L2; meta escolhida, sem cálculo) | Zig 0.14: 63 ms de reanálise num código de 500 mil linhas, só análise semântica e sem gerar binário (`-Dno-bin`; 14 s no build limpo) |

**Onde a v3 pode passar o `-O3`:** onde o Modal sabe o que o C não deixa provar (programa inteiro, posse, ficha de efeitos, limites provados) e onde o assentamento escolhe o que a heurística fixa não escolhe. Medido: a ordem escolhida por medida, o alias dado pela posse e a convenção de chamada do programa inteiro. **Onde não pode:** no laço escalar simples o piso é o do GCC (6 instruções), e X7 é o caminho. A vetorização ampla depende de despacho em execução, e o AVX2 não tem multiplicação de `u64`.

### 5.2 Reprodutibilidade

- **Todo insumo é explícito:** fonte, versão do compilador (o executável na chave, R112), alvo, perfil de CPU, plano do assentamento e cache. Sem plano, o executável é o de base, byte a byte.
- **O bootstrap tem ponto fixo:** os estágios 2 e 3 dão bytes iguais.
- **O cache nunca muda o resultado:** quente ou frio, o executável é o mesmo (já provado na v2 em 934 edições). `MODAL_CACHE_VERIFY` vira modo de CI.

### 5.3 Extensibilidade

Uma extensão é código Modal em comptime que lê e produz produtos por uma API versionada: árvore, tipos, MIR e fichas. Ela nunca toca estado global. Três garantias:

1. **A extensão tem ficha de efeitos.** Ela não lê relógio, rede nem arquivo fora do que declara, então o produto dela entra no cache como qualquer outro.
2. **A saída de uma extensão passa pelo mesmo verificador** que o código escrito à mão: tipos, posse, efeitos e limites. Uma extensão não consegue gerar código que o núcleo não aceitaria.
3. **O que uma extensão otimiza vem com certificado.** O núcleo confere o certificado sem confiar na transformação que o gerou. No Exo 2 (ASPLOS 2025) as primitivas de escalonamento são o núcleo confiável, e cada uma verifica a equivalência, no estilo LCF; não há certificado externo. O certificado de §5.3.1 é desenho próprio, mais perto da validação de tradução do Alive2 (PLDI 2021), que confere o resultado depois da otimização.

Os passes do otimizador, os escalonamentos de H1 e as DSLs usam esse mecanismo, sem plugin binário.

#### 5.3.1 Certificados: extensões que geram código para o núcleo (decisão 4)

**O que a extensão entrega:**

- a referência, que é o hash da função que o programador escreveu;
- a MIR candidata;
- um **roteiro** com os passos, tirados de um catálogo que é do núcleo (`interchange`, `tile`, `slice`...);
- as fichas que ela declara;
- o mapa de posições dos traps.

**O que o núcleo confere, sem confiar em nada disso:**

| Passo | Conferência |
|---|---|
| V1 | A MIR está bem formada |
| V2 | Tipos e posse sobre a MIR |
| V3 | Recalcula a ficha de efeitos e exige os mesmos efeitos observáveis da referência |
| V4 | Recalcula os limites (`known_bounds`, que hoje roda dentro de `mir/opt.c` e vira produto próprio) |
| V5 | Reexecuta o roteiro sobre a referência, com reescritas próprias e cada uma com pré-condição, e exige o mesmo hash canônico da candidata. Isso dispensa um provador geral |
| V6 | Nenhum trap muda de mensagem nem de posição |

Se a extensão não usa o catálogo, a candidata entra como código novo, sem equivalência, e passa por V1 a V4 como código escrito à mão. Falha, estouro de orçamento ou erro da extensão dão «não provado», e o build segue com a referência.

**Trocar a ordem dos laços (H1) é legal quando:**

- os limites são invariantes e não há saída antecipada;
- nenhum trap é possível, o que é provado antes do laço, ou uma guarda no começo manda para a referência;
- o corpo não tem efeito observável;
- o destino não tem alias com as leituras;
- a redução é só da forma `c = c + e`.

Conferido no compilador em 17/12, no C e no nativo: todo inteiro do Modal dá a volta. O máximo mais 1 dá `-128`, `-32768`, `-2147483648` e `-9223372036854775808` de `i8` a `i64`, e `0` de `u8` a `u64`. Então a associatividade vale para todos os inteiros. A linguagem não tem ponto flutuante (`f64` é tipo desconhecido), e a regra de ponto flutuante não se aplica hoje.

**A equivalência é um produto** com chave de conteúdo, sempre contra a referência. O assentamento só escolhe entre versões com esse produto válido, e a colheita grava a escolha com a chave da referência, do plano e da CPU.

**Nunca é aceito:**

- leitura de relógio, ambiente ou rede;
- efeito a mais, a menos ou em outra ordem, incluindo a leitura de dispositivo;
- trap novo, perdido ou em outra posição;
- escrita além da região da referência;
- autoridade além do domínio;
- passo de catálogo registrado pela própria extensão.

**Sem sintaxe nova (decisão 1):**

- o limite ou o alias não provados viram guarda com a referência como saída;
- a redução reconhecida é só a dos operadores inteiros nativos;
- o vínculo entre a extensão e a função é uma chamada comum de comptime, num enunciado de nível de módulo: `build.versao(matmul, ikj(matmul))` (opção (a) de §8.3, decidida pelo dono).

**Depende de:**

- a ficha de efeitos no cache (CACHE-02). Ela pode ser recusada: a R111 registra 32 fichas recusadas. Sem ficha, V3 não confere, e a candidata dá «não provado»;
- a tabela de traps com posições no contrato da MIR;
- a segunda metade de G1 (escrita em partes provadamente separadas), para o passo `slice` e o seletor por fatia.

**Falta medir:** quantos núcleos reais passam nas regras, o custo de V1 a V6 por função, e o fuzz com defeito injetado no catálogo, que deve dar sempre «recusado».

### 5.4 Leveza

- **Memória:** uma arena por fase, sem `free`, descartada inteira no fim da fase. É o desenho de §9.4.1, e na v2 já vale para o checker.
- **Pico de memória:** 49 MB em `big` hoje. Meta a medir: crescer com o maior arquivo, e não com o programa inteiro, porque o resto é produto em disco.
- **Executáveis:** sem libc nem loader; código frio em stencils só onde a colheita mostrar que não roda.
- **Alvos pequenos:** o perfil de placa (`MachineTarget`) continua sendo uma descrição, e não um `#ifdef`.

### 5.5 Segurança e os nove noves (decisão 2: os dois)

«Nove noves» são duas metas diferentes, e as duas valem.

**Do compilador: nenhum código errado, medido em três níveis.**

1. **A referência não é o C.** O backend C da v2 emite da árvore, e por isso é hoje o único oráculo independente de `lower.c` e `opt.c`. Na v3, que não tem C, há duas referências, e elas não podem compartilhar o lowering:
   - **o interpretador da MIR** (`sema/comptime.c`, 2.052 linhas na v2), que cobre o que os backends e o otimizador fazem. Hoje ele roda 61 dos 130 programas de `run/` inteiros (60 com a saída igual ao `.expected`; `euler` não tem `.expected`, nem `compiled_value` e `compile_print`). Faltam variáveis mutáveis de módulo, memória real, `sys.call` e a saída e o status do programa num trap;
   - **um avaliador de árvore pequeno,** escrito à parte, que cobre o que o interpretador da MIR herda do lowering.

   A v2 congelada, com o C, é o árbitro do corpus até a v3 igualar o registro de todo programa.
2. **O oráculo é 1 pra 1** (decisão 1). Para cada programa do corpus, a v2 congelada grava um registro, e a v3 tem de igualá-lo byte a byte. O registro tem:
   - a aceitação e a lista completa de diagnósticos, normalizando só o caminho;
   - `--ast`, `--syms`, `--sig` e `--audit`;
   - a saída e o status por backend;
   - o executável frio igual ao quente.

   A MIR da v3 é SSA e não se compara em texto com a da v2. Compara-se o lowering normalizado, sem otimização, e a execução. Uma diferença só passa se estiver em `divergencias.md`, aprovada pelo dono. O corpus:
   - os 283 exemplos (189 aceitos, 93 rejeitados e `slow_ct`, que estoura o tempo), a std, as 51 provas do estudo e o fuzz com semente fixa;
   - mutantes de token, que testam a rejeição: o `fuzz.py` de hoje só gera programas válidos;
   - os limites do estudo;
   - por fim, o fonte da própria v3.
3. **A meta é uma escada com número** (regra do três, 95% de confiança):

   | Onde | Programas sem diferença | Garantia |
   |---|---|---|
   | Por CI | Pelo menos 10⁴ | p < 3·10⁻⁴ |
   | Por semana, com o fuzz em processo (supõe 10³ programas por segundo, hipótese da fase 1) | Pelo menos 6·10⁸ | p < 5·10⁻⁹ |

   Nove noves por programa pediriam 3·10⁹ amostras. Com a vazão de hoje, cerca de 7 programas por segundo com os 4 backends (uma execução: 162 programas testados em 28 s), seriam 13,6 anos num núcleo, e a contagem recomeça a cada mudança do compilador. Por isso o nono nove não vem de estatística. Vem da **validação de todo produto:** o certificado de §5.3.1 confere a MIR contra o avaliador independente e o código emitido contra a MIR.

   **A validação roda em lotes** (decisão do dono, 17/12), num ciclo:
   1. o validador pega um lote de produtos ainda não validados;
   2. valida o lote;
   3. grava o relatório do lote;
   4. libera toda a memória do lote;
   5. pega o lote seguinte.

   O que isso garante:
   - **Não segura o build.** «Validado» é um campo do produto no grafo, e o validador não fica residente.
   - **Memória com teto:** o tamanho do lote. Um lote é uma arena, descartada inteira no passo 4.
   - **Uso por tipo de build:** o build de desenvolvimento pode usar produtos ainda não validados. O build de distribuição só sai com todos os produtos validados.
   - **Falha:** um produto que falha na validação é apagado do cache e refeito pelo caminho de referência, sem otimizar. O relatório diz qual produto, qual passo (V1 a V6) e qual entrada.
   - **Cache:** um produto validado continua validado enquanto a chave não muda. O cache, então, também poupa validação.

   **A medir na fase 4:** o custo por produto e o tamanho de lote que mantém o pico de memória do compilador. **Desistir ou rever se** a fila de produtos não validados crescer sem parar no ritmo normal de edição, ou se o build de distribuição esperar a validação mais que o próprio build. A confiança vale para a distribuição do gerador, que é versionado e declara o que cobre, e nunca para «todo programa».

**Dos programas: disponibilidade, ou seja, o serviço continua apesar das falhas.**

- **A meta:** 10⁻⁹ do ano são 31,56 ms de indisponibilidade por ano. A condição é λ × T_r ≤ 31,56 ms, em que λ é o número de falhas por ano e T_r a indisponibilidade por falha (trabalho perdido mais o mecanismo).
- **Só a fronteira dentro do processo chega lá.** Os mecanismos medidos e o teto de falhas por ano de cada um:

  | Mecanismo | Custo | Falhas por ano possíveis |
  |---|---|---|
  | Fronteira de função (`n, e := f()`) | Cerca de 4 ns | O trabalho perdido domina |
  | Falha por sinal (página de guarda) | De 1,06 a 1,52 µs | De 21.000 a 30.000 |
  | Processo reiniciado por fora | De 201 a 211 µs com `fork`+`exec` de um nativo de 234 a 246 B, sem estado a recarregar (116 µs com `vfork`) | 150 |

- **O reinício só é limpo se a função não escreveu estado de módulo nem saída antes do trap.** A memória não vaza, mas um efeito já feito não se desfaz.
- **O compilador lista, por função** (hoje o `--audit` lista por programa):
  - os pontos de falha e o motivo de não terem sido provados (hoje o `--audit` lista os pontos sem o motivo, e em `examples/run/panics.modal` a seção `boundaries (n, e := f(): …)` diz `none`);
  - o supervisor em cada caminho, ou «nenhum»;
  - as escritas em estado de módulo e a saída;
  - a constante do mecanismo.

  A taxa λ é medida na operação. Um limite de reinícios por intervalo, que segura o pedido venenoso, é código da std ou do usuário.
- **Fora da conta:** corrupção silenciosa, hardware e kernel. O compilador é o outro nove.
- **Desistir:** se a lista por função não trouxer as escritas em estado de módulo, o reinício não vale como promessa, e os nove noves valem só para funções sem escrita.

### 5.6 Controle do desenvolvedor

- O escalonamento (H1) e o `for lanes` (H2) dão ao programador a decisão. O compilador confere a decisão e recusa a que mudaria o resultado, mostrando o motivo.
- `--plan` mostra e fixa o que o assentamento escolheu.
- `--sig`, `--audit` e a lista de pontos de falha mostram custo, efeito e falha olhando o fonte, sem desmontar.

---

## 6. Fases da refatoração

A v2 não é jogada fora. Ela é o estágio 0 e o árbitro até a v3 igualar o registro de todo programa do corpus. Cada fase tem uma saída medida e um critério de desistência. A ordem segue as decisões do dono: o grafo de produtos vem antes do frontend, e é feito já na v3 (§8.1).

| Fase | O que entrega | Sai quando | Desistir ou rever se |
|---:|---|---|---|
| 0 | **Experimentos decisivos na v2**, sem reescrever nada: a instrução como função Modal com 4 instruções nos 4 consumidores (§2.1); o seletor por fatia no nativo; a sonda de cache de instruções (§4.4); E9, E8 e X0; Braun no lowering; o tempo do link incremental (§4.5). Também a correção de um defeito: tirar linha e coluna da chave do cache, que hoje fazem uma linha de comentário regenerar 4.096 de 4.096 funções. E os três consertos do nativo que a std da fase 1 pede (§4.1.1, §8.2, item 18): divisão por constante grande, constante de laço em registrador e inline de função pequena que devolve struct. Mais três linhas de base: `count.sh` dos lugares por instrução no CI (§4.10.2), a divisão do custo por fase com `rdtsc`, melhor de N (§4.2), e a cobertura de diagnósticos do corpus de rejeição, hoje 55% (§2.3) | Cada experimento tem número no estudo; um comentário no topo reaproveita todas as funções | A instrução como função gerar stencil pior que o escrito à mão; Braun não cortar 20% de lowering e otimização |
| 1 | **A base em Modal,** sem mudar a linguagem (§4.1). Na std, com os protótipos de §4.1.1 já compilando: `hash`, `names`, `arena`, `file` com `save`, `append` e `replace`, `args`, `fmt` e `u128`. Na implementação: `field` por lado, variável de módulo com inicializador de execução, função como valor em execução, array de módulo e as primitivas `view` e `pages` de §4.1.2, na v2. Também: o interpretador da MIR rodando programas inteiros, o avaliador de árvore, o fuzz diferencial em processo (meta de 10³ programas por segundo por núcleo, a medir) e o nativo como padrão da v2 | Os itens da std com testes no nativo; o interpretador roda os 130 programas de `run/`; a vazão do fuzz medida | A tabela hash e o hash de conteúdo em Modal ficarem mais de 1,2 vez mais lentos que os equivalentes em C da v2 |
| 2 | **Grafo de produtos, a primeira peça da v3 em Modal.** Inclui: a chave de conteúdo sem posição nem SymId, o log validado (o desenho do F2), o orçamento e o log de acréscimo de §3.1, o campo «validado» e a fila de lotes do validador (§5.5), o formato de §3.2 (registro, hash M de 128 bits, log com dois slots de cabeçalho, compactação com dois gatilhos), o pool de threads com caixas de correio e o teste de determinismo com `--jobs` 1 a 7 (§4.9). Os primeiros produtos: `check(função)`, que não depende do alvo, e o código por grupo | Build frio, quente e com edição dão o mesmo resultado; ler um produto custa no máximo o que custa na v2 (0,11 µs + 6,3 ns por byte); a simulação de corte de energia sem nenhum aceite errado; o arquivo dentro do teto depois de 934 edições | Chavear custar mais de 10% do build frio da v3; os critérios de §3.1 |
| 3 | **Frontend v3 em Modal, sobre o grafo:** scanner, parser, checagem e MIR em SSA com parâmetros de bloco (§4.10); diagnóstico como valor e ordem canônica (§2.3); o LSP como primeiro cliente do `check`; P2, a checagem em vários núcleos (§4.9) | O scanner igual ao da v2 em tokens, erros, tempo e RAM; o registro 1 pra 1 de §5.5 igual ao da v2 em todo o corpus, com o corpus dourado de diagnósticos; a latência do editor de §2.3 (p95 até 1 ms num arquivo de 2.000 linhas) | O scanner em Modal ficar mais de 1,2 vez mais lento que o de C; o frontend sem otimizar passar de 1,0 vez o da v2 (223 ms em `reached`) |
| 4 | **Backend v3:** otimizar ao construir, emitir no lugar final, dois níveis, stencils gerados pelo nível quente, codificador como tabela; os seis alvos com corredor (§4.8); P1, a cadeia por função em vários núcleos (§4.9) | O registro 1 pra 1 em saída e status; as metas de §4.2 e §5.1; o custo do validador por compilação medido; o bare metal não maior que a v2 (964 B em `blink` no x86-64); P1 com pelo menos 1,4 vez em 4 núcleos | Ficar mais lento que a v2 em qualquer programa de `bench.sh`; os critérios de §4.4 |
| 5 | **Self-hosting e semente** (§4.7) | Estágios 2 e 3 iguais byte a byte em dois hosts; semente conferida por DDC; clang fora do `makefile` | Qualquer diferença entre os estágios 2 e 3 bloqueia |
| 6 | **Compilação assentada e layout estável** como parte do compilador e da std | Seletor no nativo com custo abaixo de 1%; colheita reproduzível com `--plan`; link incremental 3 vezes mais rápido que o cheio | Os critérios de §3, §3.1 e §4.5 |
| 7 | **Extensões e nove noves:** API de produtos versionada, certificados (§5.3.1), supervisão no runtime e lista de pontos de falha por função | Uma DSL real e um serviço com reinício supervisionado medidos | Os critérios de §5.5 |

**Paralelismo entre fases:** a fase 0 roda junto com a 1. A fase 2 (o grafo) depende da std da fase 1. O frontend (fase 3) só começa quando o grafo sair, como pede a decisão 3. A fase 4 depende da 3.

---

## 7. O que não fazer

- **Reescrever tudo de uma vez.** A v2 é a referência que diz se a v3 está certa. Sem ela, uma diferença não tem com quem ser comparada.
- **JIT no processo.** O assentamento escolhe entre versões provadas e não gera código. A3 (fatos de fase), que remendaria stencils na execução, fica opcional e só entra com um programa que mostre ganho. Pela decisão 1, ela não pode pedir anotação: o compilador teria de derivar sozinho que um valor fica fixo depois da inicialização.
- **Backend C** (decisão 5). Ele fica só na v2, como estágio 0 e árbitro.
- **Guardar tudo no cache.** Um produto que custa menos de 3 vezes a leitura para refazer não vai ao disco (§3.1).
- **Mudar a linguagem por conveniência do compilador.** Toda falta é resolvida na std ou na implementação (§4.1).
- **Grafo de nós no lugar da MIR linear.** O V8 fez o caminho oposto: o Turboshaft troca o Sea of Nodes por um grafo de fluxo de controle com blocos (os builtins ainda usam o Sea of Nodes).
- **Ordem de funções por perfil.** Foi medida sem ganho na v2 até 1,2 MB (R94).
- **Prometer número de artigo.** Só o que for medido aqui decide.
- **Identidade por ordem de declaração** em qualquer coisa que chegue aos bytes, como o número de erro pelo SymId (§4.5).

---

## 8. Decisões

### 8.1 Tomadas pelo dono (17/12/2026)

**Primeira rodada.** As cinco estão no topo deste documento: mesma linguagem 1 pra 1; nove noves para o compilador e para os programas; o grafo antes do frontend; extensões geram código para o núcleo com certificado; sem backend C.

**Segunda rodada:**

1. **O teto do cache foi aprovado:** 64 KiB + 400 B por função por programa, 50 MB por pasta, e o log de acréscimo, que muda o formato do arquivo (§3.1).
2. **O grafo de produtos passa para a v3.** O critério de custo já falhava na v2, porque a estrutura dela anota as chamadas na checagem e reescreve o arquivo inteiro. Por isso o grafo não é enxertado na v2: é a primeira peça da v3 escrita em Modal (fase 2), e o frontend vem por cima dele. O critério de 10% passa a valer para a v3. Na v2 fica só a correção da chave com posição, que é um defeito (fase 0).
3. **Quem aprova `divergencias.md`:** o compiler-designer, com os gates de revisão, política e segurança. Cada divergência aprovada entra no estudo como «decidido por Claude, à espera do dono».
4. **O validador roda em lotes:** valida um lote, reporta, libera os recursos e pega o próximo (§5.5).

**Terceira rodada (17/12):**

5. **Alvos da fase 4: os seis da v2, e cada um só conta se for provado** (§4.8.3). Provado é rodar o corpus num corredor (direto no host, emulador ou `elfrun`) com saída e status iguais aos do interpretador da MIR. Um alvo só gerado aparece como «gerado, não provado» no `--help` e na documentação, e não como coberto. O 32 bits por acidente do backend C e o segundo compilador independente saem com o C.
6. **A vista tipada sobre bytes é uma primitiva do núcleo** (§4.1.2). Ela substitui o `.at` atribuído na std: a vista sai já checada, e nenhum código da std forja endereço.
7. **§8.2, itens 1 e 2, aprovados como estão:** o orçamento de comptime conta passos da MIR da v2, e a v2 congelada com o backend C fica como árbitro e oráculo de CI até a v3 igualar o registro de todo programa.

### 8.2 Tomadas por Claude, à espera de revisão

1. **(Aprovada pelo dono em 17/12.)** **O orçamento de comptime conta passos da MIR da v2,** por uma tabela de custo calibrada no corpus. Assim um estouro acontece no mesmo ponto nas duas versões, como pede o 1 pra 1. A alternativa, contar os passos da v3, mudaria em que programa o erro de orçamento aparece.
2. **(Aprovada pelo dono em 17/12.)** **A v2 congelada, com o backend C, fica como árbitro e oráculo de CI** até a v3 igualar o registro de todo programa. Ela não é parte da v3.
3. **O catálogo de passos de certificado tem só primitivas do núcleo** na fase 7. Passos escritos em Modal entram depois, conferidos por V1 a V6 e por fuzz.
4. **A página de guarda só entra** se ganhar em tamanho de código, em PERF-09 ou na pilha por tarefa (§4.6).
5. **A meta de emissão foi reescrita** como «até 2,5 µs por função pequena no nível quente». A meta antiga, de menos de 1 µs, só vale para o nível frio e fora do lowering.

**Da segunda etapa (17/12), cada uma com a opção recomendada pelo engenheiro da área:**

6. **Compactação com dois gatilhos** (§3.2.4): 50% de mortos ou 0,9 vez o teto, o que vier antes. Assim o teto aprovado pelo dono vale sempre; as alternativas eram subir o teto para 800 B por função ou cortar a 30%, que ainda passa de 400 B.
7. **Chave de conteúdo de 128 bits** (§3.2.2), com 8 B a mais por registro. Com 64 bits, um cache compartilhado entre máquinas não teria margem.
8. **Instrução de memória como função Modal** usa a primitiva `load(T, endereço, deslocamento)` que já existe (`std/type.modal:33,39`, conferida pelo `field` em §4.1). Ela é a única exceção à regra «toda instrução é função» e fica na lista de confiança do núcleo (§4.10).
9. **Efeito e trap de cada instrução declarados na linha da tabela** (§4.10), com um teste que compara o declarado com o derivado do corpo a cada build. Derivar sem declarar fica para quando o teste não falhar por um ciclo inteiro.
10. **A fusão de 26 instruções em 19 entra em `divergencias.md` como uma linha só,** com a tabela de mapeamento da v2 para a v3.
11. **O LSP entra na fase 3,** como primeiro cliente do `check` por função; a latência de §2.3 vira critério de saída da fase.
12. **O editor mostra o mesmo que a v2** enquanto o 1 pra 1 vale. Um superconjunto (os erros de funções inteiras num arquivo quebrado) vem depois, com corpus próprio.
13. **O pool do compilador começa com caixas de correio e `futex`** (§4.9), sem operação atômica. A atômica só entra se o tamanho de lote deixar a curva abaixo de 85% do teto de Amdahl, e aí vai ao dono, porque é uma primitiva nova.
14. **O compilador usa todos os núcleos por padrão,** com `--jobs N` para fixar, inclusive 1. O resultado é o mesmo byte a byte, e o teste de determinismo de §4.9 garante isso.
15. **No build de distribuição, o validador usa todos os núcleos** depois do último lote de build; o limite fica como parâmetro.
16. **Bare metal no nível quente** (§4.8): no `none` o flash manda, e o frio cresce o código 2,09 vezes em `reached`.
17. **O hash de conteúdo é escrito em Modal, só com `+ - * /`** (§3.2.2, §4.1.1). Medido em 14.890 identificadores e 2.001 corpos reais, `h * K + b` com o primo do FNV deu 0 colisões em 64 bits, como o FNV-1a com `xor`, e no mesmo tempo em C (1,13 contra 1,15 ns/B). Nos 16 e 20 bits baixos, os hashes sem `xor` ocupam tantas posições quanto chaves aleatórias. Não entra primitiva nova. O formato usa o misturador M de §3.2.2; a tabela de nomes usa o hash por palavras de §4.1.1.
18. **O critério de 1,2 vez da fase 1 fica.** Ele já dispara no nativo de hoje (de 1,31 vez no hash grande a 12,2 no 128 bits), mas no backend C o hash e a tabela cumprem. Os bloqueios são do código gerado, e não da std, e os três consertos entram na fase 0, na v2, porque valem para todo programa: divisão por constante a partir de 65.536 (`lower.c:5900`, `opt.c:457`), constante de laço mantida em registrador, e inline de função pequena que devolve struct.
19. **Argumentos e ambiente pelos dois caminhos:** `/proc/self/cmdline` e `/proc/self/environ` já na fase 1, no Linux, sem tocar no runtime; o início do processo guardando `argc`, `argv` e `envp` para a std ler, antes do macOS (fase 5).

### 8.3 Respondidas depois (17/12/2026)

1. **Como uma extensão diz qual função ela substitui: opção (a), decidida pelo dono.**

   Uma extensão é código Modal que roda no compilador e gera uma versão alternativa de uma função escrita pelo programador. Por exemplo, a partir do `matmul` escrito na ordem `ijk`, ela gera um `matmul` na ordem `ikj`. O núcleo confere o certificado e depois precisa saber duas coisas: que aquela candidata é uma versão do `matmul`, e que pode entrar no assentamento. A linguagem não ganha sintaxe nova (decisão 1), e há três formas de dizer isso:

   - **(a) Uma chamada comum, numa posição de comptime.** Exemplo: um enunciado no nível do módulo, como `assert` já é, que chama uma função da std, `build.versao(matmul, ikj(matmul))`. Isso é explícito e fica no fonte, ao lado da função. Depende de «função como valor», que já está na lista da fase 1.
   - **(b) Pelo nome, na configuração do build.** O `build.modal` ou o `mod.modal` lista quais funções a extensão pode versionar, por exemplo `versoes: "matmul"`. A função fica sem nada perto dela, e a decisão fica com quem monta o build.
   - **(c) A extensão não escolhe.** Ela só gera versões onde o programador já escreveu um escalonamento (H1). Isso dá o controle máximo ao programador, mas a extensão não alcança código que não foi preparado para ela.

   **O dono escolheu (a).** O vínculo é uma chamada comum de uma função da std num enunciado de nível de módulo, fica visível no fonte e o `--sig` o mostra. Isso põe «função como valor» no caminho crítico da fase 1.

Depois da terceira rodada (§8.1, itens 5 a 7), nenhuma decisão do plano está aberta. Os nomes `view`, `pages` e `pages_grow` de §4.1.2 são proposta de Claude e mudam sem custo até a fase 1.

---

## 9. Rodada do swarm de 17/12/2026

Oito engenheiros contribuíram, cada um na sua área, só com leitura da árvore principal e medidas em cópias. Os relatórios completos estão na pasta de rascunho da sessão (`scratchpad/v3/*.md`).

| Engenheiro | Contribuição | Seção |
|---|---|---|
| Cache incremental | Tamanho do cache, ler contra refazer, orçamento, a chave com posição, os produtos do grafo | §3.1, §6 |
| Backend | Custo por fase dos dois níveis, o custo das versões, stencils sem clang, metas de código | §4.2, §4.4, §5.1 |
| Frontend | O oráculo 1 pra 1, o que falta para o compilador em Modal, o perfil do frontend, o comptime a reproduzir | §1, §4.1, §5.5, §6 |
| Semântica e tipos | O formato do certificado, as regras da troca de laços, o que nunca é aceito | §5.3.1 |
| Runtime | A conta dos nove noves dos programas, a guarda no nativo, a tabela do assentamento | §4.6, §5.5 |
| Conformidade | A linha de base, a cobertura do interpretador, a escada de confiança, o risco sem o C | §5.5 |
| Linker | O layout por páginas pelo hash do nome, a correção dos 14%, o link incremental | §4.5 |
| Toolchain e self-hosting | A cadeia de estágios, a semente e o DDC, o tamanho do binário, stencils em duas gerações | §4.7 |

### 9.1 Conferência individual (17/12/2026)

Antes de acrescentar algo ao plano, cada afirmação dele foi conferida sozinha, por dez agentes de escopo pequeno, contra uma fonte escrita, o código, um programa mínimo compilado ou a fonte primária externa. Os relatórios, com arquivo e linha ou comando e saída de cada afirmação, estão em `ledger/` na pasta de notas da sessão.

| Área | Afirmações | Confirmadas | A ajustar | Sem fonte | Erradas |
|---|---:|---:|---:|---:|---:|
| §1 e §5.1, números | 45 | 38 | 3 | 4 | 0 |
| §3, assentamento | 19 | 19 | 0 | 0 | 0 |
| §3.1 e §5.2, cache | 26 | 23 | 1 | 2 | 0 |
| §4.1, linguagem (um programa por item) | 22 | 18 | 3 | 1 | 0 |
| §4.2 a §4.4, backend | 13 | 13 | 0 | 0 | 0 |
| §4.5, link | 20 | 16 | 3 | 1 | 0 |
| §4.6 e §5.5, runtime | 21 | 18 | 2 | 1 | 0 |
| §4.7, bootstrap | 7 | 6 | 1 | 0 | 0 |
| §5.3 a §5.5 e §9, conformidade | 21 | 17 | 3 | 1 | 0 |
| Referências externas | 10 | 8 | 2 | 0 | 0 |

A contagem é mecânica, sobre a coluna de veredito de cada relatório; «confirmado com ressalva» conta como confirmado. As ressalvas, e os ajustes de redação que os relatórios pediram fora da tabela (por exemplo, separar «medido» de «desenho» no §3), também foram aplicados. A única parte errada achada está dentro de um «a ajustar»: o Go não aplica regras ao construir.

Todos os ajustes já estão no texto acima. O que mais mudou:

- **Três faltas da linguagem já existem em parte** (§4.1): `field` sobre uniões, inicializador de módulo calculado pelo compilador, e função como alias e parâmetro. As faltas reais ficaram escritas com o erro de hoje.
- **O assentamento tem parentes que medem:** FFTW, ATLAS e o `lib/raid6` do Linux. O §3 diz agora o que difere.
- **O Go não aplica regras ao construir.** A referência errada saiu do §4.2.
- **«Medido» e «desenho» separados:** a tabela de escolhas, o `mprotect`, a regra de custo do cache e os critérios de desistência são propostas, e o texto diz isso.
- **Dois `big`:** o do estudo, com 16.384 funções, e o do `bench.sh`, com 54.000.
- **Sem fonte que continuam assim:** as metas de `big` abaixo de 100 ms, edição abaixo de 1 ms e `fib` até 1,5 vez são escolhas; o 6·10⁸ por semana depende de uma vazão de fuzz ainda hipotética; as aprovações do dono de 17/12 só estão registradas neste plano, e não em `docs/` da árvore principal.

### 9.2 Achados que corrigem o estudo

A registrar em `study.md` e `issues.md` por uma sessão que possa escrever na árvore principal:

- §8.4: a emissão por stencils cai 2,0 vezes, e não 5. A divisão por fase dos spans não bate com a sonda `rdtsc` do §7.2; só a soma bate.
- PERF-13 e X1: o ganho foi medido só no backend C; no nativo, tirar a checagem do `fib(35)` não ganha nada.
- §8.5: os 14% de chamadas a remendar eram artefato da simulação.
- Cache: a chave leva linha e coluna (`place_of`, `sema/cache.c`), e trocar `--target` regenera tudo. `--cache` sem `-o` não varre os produtos de funções apagadas.
- `development.md` §9.4 está desatualizado (comparação de strings, struct dentro de struct, memória atrás da arena).
- `examples/errors/slow_ct/main.modal` roda mais de 2 minutos de CPU com o orçamento padrão de comptime.
- `fuzz.py` não gera entrada inválida, e por isso não testa a rejeição.
- O `--audit` de `examples/run/panics.modal` mostra a seção `boundaries (n, e := f(): …)` com `none`, apesar do `a, e :=`. `catches` aparece em «run only while compiling», o que apoia a hipótese de que ele roda em comptime; não foi testado.
- X7: falta fixar em `docs/` o fonte do `ikj` que dá 29 instruções; outro fonte deu 33.
- O corpus de rejeição alcança 227 das 414 chamadas de diagnóstico do frontend (55%, por gcov numa cópia). 19 diagnósticos só existem no backend e não aparecem na checagem.
- Na checagem de `reached` com uma função editada, `--cache` fica 1,6 vez mais lento que sem cache (263,6 contra 163,2 ms), porque regrava o arquivo inteiro.
- 14 dos 79 arquivos de `examples/errors/` com erro imprimem as mensagens fora da ordem de posição; a saída é determinística.
- `source_pos` guarda estado em `static`, e por isso não serve a um servidor com mais de um arquivo ou thread.
- O backend C recusa `--target`, e `stack` do `build.modal` é ignorado no C (`stack_small` dá status 0 no C e 1 no nativo, como o teste exige).
- `clone` só por `sys.call` quebra nos dois backends; o `futex` funciona.
- Não há `%`, operador de bits nem deslocamento na linguagem (decisão de [guide.md](guide.md):322), nem operação atômica na std.
- Cache: a busca de um produto é por `(caminho, número de nó)` (`ProductHead.id`, `CacheRef.id`), então uma declaração nova acima renumera tudo e a busca falha mesmo com a chave igual. O manifesto leva caminho absoluto e `getcwd()` (`run_key`, `cache.c:3501`); os produtos sobrevivem a mover a pasta, o manifesto não.
- Std e linguagem (achados ao escrever a std da fase 1): `write` não pode ser nome de função; `&data[at]` num `[]u8` por valor falha no nativo («this unary operator is not supported yet»); `xs.(take(a, 1000))` dá «no argument gives T», e a forma de método funciona; `T, nil` chamado por membro de módulo falha; uma fatia inclusiva vazia (`s[i..i+n-1]` com `n = 0`) dá erro; `-b c -o` grava o fonte C, e não um executável.
- Parser: `0..(n / 4)` não compila (o fim do intervalo não aceita parênteses), e `t[..]` também não, embora `t[0..]` compile.

### 9.3 Segunda etapa: sete lacunas, um engenheiro por lacuna (17/12/2026)

Depois da conferência individual (§9.1), cada lacuna do plano foi dada a um engenheiro, com a mesma regra: todo número com fonte, todo exemplo de código compilado hoje nos dois backends, e «medido», «conta» e «desenho» separados. Os relatórios completos, com a tabela de evidências, estão em `step2/` na pasta de notas.

| Lacuna | Engenheiro | Seção | O que mais pesou |
|---|---|---|---|
| Alvos sem o C | Embarcado | §4.8 | Nenhum alvo depende do C; dois dos seis nunca rodaram aqui |
| Std da fase 1 | Std | §4.1.1 | Os sete itens se escrevem hoje; o nativo fica acima de 1,2 vez por três defeitos do código gerado |
| Diagnósticos e LSP | Diagnósticos | §2.3 | O corpus de rejeição cobre 55% das mensagens; não há checagem incremental |
| Contrato da MIR | Frontend | §4.10 | 26 instruções em 6,8 arquivos cada; 42% dos slots têm mais de uma definição |
| Produto e arquivo | Cache incremental | §3.2 | O teto fura só com o gatilho de 50%; hash sem `xor` em Modal |
| Vários núcleos | Runtime | §4.9 | Teto de 1,64 vez sem paralelizar a checagem; o `clone` por `sys.call` quebra |
| Operadores de bits | Conferido à parte | §4.1 | A linguagem não tem `%` nem operador de bits; codificação e hash cabem na aritmética |
