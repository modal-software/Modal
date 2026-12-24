# Provas executáveis de docs/study.md

Gerado por `make study MD=docs/study-proofs.md`. Não edite à mão: rode de novo.

Execução: bee852d (compiler modified), Linux x86_64, backends: gcc, clang, elf.

Cada prova roda os programas descritos no estudo com o compilador desta árvore e compara o que o estudo registrou (*esperado*) com o que o compilador fez (*observado*). Tempos são checados só pela razão de crescimento quando a entrada quadruplica; contagens, saídas e tamanhos são checados exatamente. Os programas fixos estão em `src/v2/tests/study/`; as famílias geradas estão em `proofs.py`.

| Prova | Seção | Estado | Afirmação |
|---|---|---|---|
| [`stages`](#stages) | §1.1 | confirmada | Um estágio alimenta, sequencia ou continua um braço conforme a forma do que está nele. |
| [`arms`](#arms) | §1.2 | confirmada | Braços agrupados e encadeados, braço como instrução e como expressão, `x.(x + 2)` e `x.(-2)`: mesma saída em GCC, Clang e ELF. |
| [`proposals`](#proposals) | §1.2, §1.6 | confirmada | `.(+ 2)` e `else:` foram implementados. Um estágio que começa por operador binário sem forma prefixa recebe à esquerda o valor que chega, avaliado uma vez; `x.(-2)` continua −2. `else:` é o último braço, agrupado ou encadeado, em pipe ou em bloco de `if`, e um braço depois dele aponta a linha do `else:`. `.(par campo: f)` (§1.6) continua rejeitado. |
| [`eval-order`](#eval-order) | §1.3 | confirmada | Uma chamada avalia os argumentos da esquerda para a direita em todos os backends. Antes da correção, o C emitido deixava a ordem ao compilador C, e o GCC avaliava da direita para a esquerda. |
| [`arms-count`](#arms-count) | §1.4 | confirmada | Um estágio depois de um grupo de vários braços é recusado para qualquer número de braços. Antes da correção, a contagem ficava em 8 bits: com 256 braços o estágio consumia o match inteiro e com 257 continuava só o último, a cada 256. |
| [`arms-quadratic`](#arms-quadratic) | §1.4 | confirmada | Uma cadeia de N estágios de um braço custa o mesmo que uma lista de N braços: os braços de todos os estágios são juntados e dispostos uma vez. Antes da correção, cada estágio copiava a lista anterior e o parser crescia com N². |
| [`captures`](#captures) | §2.5 | confirmada | A assinatura, cada chamada e o lowering leem a mesma lista completa de capturas de um literal, em todos os backends, e o nativo passa quantos valores a chamada tiver: argumentos e capturas vão em vetores do tamanho da chamada. Antes, os consumidores copiavam no máximo 64 capturas (com 65, o C não compilava: `v_v64`), e depois o nativo recusava a chamada que passasse mais de 256 valores. |
| [`generic-arity`](#generic-arity) | §3.4 | confirmada | Uma função toma quantos parâmetros conhecidos em compilação precisar: tipos, valores, funções e comprimentos. A especialização guarda as ligações em vetores do seu tamanho, e um `function(...)` tipa quantos parâmetros tiver. Antes, `SPEC_MAX_BOUND` limitava as ligações a 8 (o nono era recusado ou virava `unknown type`), e um literal só recebia os tipos dos 16 primeiros parâmetros. |
| [`unit-ceiling`](#unit-ceiling) | §3.3 | confirmada | O build carrega quantos arquivos tiver, até 1.048.576 (ids de 20 bits num `Symbol` de 24 bytes): 70.000 imports, 70.000 pastas e uma cadeia de 20.000 imports compilam e rodam. A tabela de arquivos é espaço reservado, tocado só à medida que eles carregam, e os índices de arquivos, inodes, domínios e do cache crescem com o build. A fase `link` cresce linearmente. Antes, o teto era 1.024 arquivos e 256 pastas, com buscas que percorriam todas as unidades (4× mais arquivos custavam 11× em `link`); depois, 16.384, com ids de 16 bits. |
| [`vm-descriptors`](#vm-descriptors) | §4.2 | confirmada | A tabela de descritores da VM de comptime cresce, com índice hash por tipo: 256 e 3.000 structs consultadas em comptime passam. Antes da correção, ela guardava 256 descritores (`CT_DESCS`), um deles o de `u32`, e a 256ª struct falhava. |
| [`vm-retry-output`](#vm-retry-output) | §4.2 | confirmada | Quando a pilha da VM cresce, `evaluate_value` repete a avaliação, e a saída da tentativa abandonada é descartada: `evaluation` sai uma vez em qualquer profundidade, inclusive quando a tentativa final termina em erro. Antes da correção, a saída da tentativa anterior já tinha sido publicada, e a linha saía duas vezes a partir da profundidade 255. |
| [`interner-lengths`](#interner-lengths) | Apêndice: trabalho superlinear | confirmada | O hash do interner mistura `(kind, ref, len)`, os mesmos campos que a igualdade compara: arrays do mesmo elemento com comprimentos distintos se espalham pela tabela, e a checagem cresce com N. Antes da correção, `type_slot` ignorava `len`, todos caíam no mesmo bucket e a checagem crescia com N². |
| [`cache-kinds`](#cache-kinds) | §2.1 | confirmada | `--cache --sig` mostra o motivo `run time (prints, ...)` também nas execuções quentes: enquanto os fatos de efeito não são guardados no cache, `--sig` e `--audit` checam todos os corpos. Antes da correção, o acerto pulava os corpos e o motivo sumia. |
| [`cache-stale-comptime`](#cache-stale-comptime) | §2.1 | confirmada | A chave de cache de um arquivo inclui o fonte inteiro do que ele importa, direta ou indiretamente: editar só o corpo de uma dependência, ou de uma dependência dela, faz o build quente checar de novo e encontrar a divisão por zero em comptime. Sem edição, o cache ainda acerta. Antes da correção, a chave via só as declarações dos outros, e o build quente aceitava o erro. |
| [`cache-unrelated-edit`](#cache-unrelated-edit) | §3.3 | confirmada | A chave de um arquivo cobre o que ele importa, direta ou indiretamente, e o `mod.modal` do seu domínio: uma árvore de Merkle sobre o grafo de imports, com um ciclo como um nó só. Editar um arquivo de que `heavy.modal` não depende deixa `heavy` em cache. Editar um arquivo de um ciclo checa o ciclo e quem o importa, e o cache volta a acertar em seguida. Antes, a chave cobria todos os outros arquivos, e qualquer edição checava tudo de novo. |
| [`cache-warm-linear`](#cache-warm-linear) | §2.1, §6 (etapa B) | confirmada | No build quente, a fase `check` cresce linearmente com o número de arquivos: as chaves saem de uma passada só pelo grafo de imports (componentes de Tarjan, de baixo para cima), e a entrada do cache é achada por índice. Antes, cada chave percorria todos os outros arquivos e cada busca, todas as entradas (no máximo 4.096): 1.023 imports gastavam ~25 ms de `check` com tudo em cache. |
| [`par-serial`](#par-serial) | §1.6 | confirmada | A referência serial da pipe paralela roda igual nos três caminhos; duas referências alcançam a mesma célula; `par` já é um nome válido de função. |
| [`callback-producer`](#callback-producer) | §2.4 | confirmada | Um produtor com callback que interrompe o percurso: imprime 4, 9 e a contagem 2. |
| [`junction`](#junction) | §5.9 | confirmada | A junção de `choose` dá `9 4` em todos os caminhos; o ELF tem 930 bytes com registradores e 1.286 com stencils; com um efeito por braço sai `9 1`, depois `4 11`. |
| [`reentry`](#reentry) | §5.10 | confirmada | Reentrar no mesmo produtor preserva a captura de cada ativação: outer 97 → inner 105 → outer 98 → inner 105. |
| [`method-receiver`](#method-receiver) | §5.11 (consolidação) | confirmada | Uma struct global é um bloco com o layout da struct e tem endereço em todos os backends: um método altera a global ou o campo de uma struct local que o chama, inlinado ou não, e um método que também usa a global pelo nome vê as duas escritas (111). `&g.corner` alcança a própria global. Antes, o nativo guardava um slot por campo, sem endereço: o método recebia uma cópia, as escritas se perdiam e um método grande demais para inline terminava em segfault. |
| [`native-sizes`](#native-sizes) | §5.7 | confirmada | Tamanho do ELF completo de quatro exemplos com registradores e com stencils. Os três executáveis concordam com a saída esperada. |
| [`effect-card`](#effect-card) | §2.1, §6 (etapa C) | confirmada | Cada função e cada especialização tem uma ficha de efeitos (imprime, dispositivo, global mutável, erro, para o programa, aloca), calculada sempre. Em cada exemplo, o que C, ELF e VM observam está na ficha. |
| [`effect-limit`](#effect-limit) | §2.1, §6 (etapa C: C2, C3) | confirmada | Um build.modal ao lado da entrada, em Modal, declara o limite de efeitos de um domínio (`build.domain("net").allow("prints")`). Uma chamada de fora do domínio a uma função cuja ficha tem um efeito fora do limite é erro, no limite, com a cadeia até o efeito. Sem limite, nada quebra e o `--audit` mostra o que o domínio traz. Nada do build.modal vai para o binário. |
| [`build-settings`](#build-settings) | §6 (etapa C: C2) | confirmada | As configurações do build (orçamentos, pilha, saída, mapa de memória, orçamentos de comptime) saem do mod.modal para o build.modal, como valores calculados em Modal. O mod.modal que traz uma delas é recusado com a indicação de onde ela vai. |
| [`optional-result`](#optional-result) | §6 (uniões gerais: U1) | confirmada | Um resultado `F, nil` diz que a função dá um valor ou nada. `return nil` é o lado nil; onde a função é chamada, um estágio toma os lados (`u64:`, `nil:`, `_:`) e o nil tem de ser tomado; `return find(k)` passa os dois lados adiante. Mesma saída em GCC, Clang, ELF (registradores e stencils) e na VM de compilação; o nil esquecido é erro de compilação. |
| [`cache-body-product`](#cache-body-product) | §3.3, §6 (etapa F: F1) | confirmada | O cache guarda por produto: a chave de um arquivo cobre as declarações do que ele importa, e a entrada guarda o hash de cada corpo de outro arquivo que ele alcança por chamadas (dos seus corpos e dos valores de módulo do que importa). Editar um corpo que nenhum cliente alcança deixa o cliente em cache; editar um corpo alcançado, direto, por outra função ou por um valor de módulo, faz checar de novo e achar o erro. Antes, qualquer edição na dependência checava o cliente de novo. |
| [`cache-relocate-size`](#cache-relocate-size) | §6 (etapa F: F3, F4) | confirmada | O cache não guarda caminhos absolutos: um projeto copiado para outra pasta junto com o seu `.modal-cache` continua acertando. O cache tem tamanho máximo de 50 MB: ao salvar, se os arquivos da pasta passam disso, saem os usados há mais tempo, e o do programa fica. Entradas de arquivos que o programa não carrega mais saem do seu arquivo de cache. |
| [`cache-code`](#cache-code) | §5.3, §6 (etapa F: F2) | confirmada | Com `--cache` e `-o` (ou `--run`) no backend nativo, o código de máquina de cada função é um produto no mesmo arquivo `.cache` do programa, com a chave `codegen(função, alvo, perfil)`: a função, o que ela alcança no grafo de chamadas e o build. Cada produto traz também o que a função perguntou ao programa inteiro (slot de global, código de trap, valor de constante, número de erro, layout, corpo inline) e só é usado se cada pergunta der a mesma resposta. Especializações com tipos, comprimentos e callbacks nomeados têm produtos distintos mesmo quando muda a ordem das chamadas. Quente, nenhuma função passa pelo lowering, pelo otimizador nem pela emissão, e o executável é idêntico, byte a byte, ao de um build sem cache. Editar o corpo de uma função gera de novo só ela e quem a alcança. Linhas deslocadas e um erro novo no topo continuam dando o executável de um build sem cache. Um arquivo danificado ou cortado só custa gerar de novo. |
| [`cache-publish`](#cache-publish) | §5.12 (START-02) | confirmada | Um build com `--cache` que reaproveita tudo não regrava o arquivo: o grafo de chamadas tem uma soma, gravada no fim, e quando ela, as entradas e os produtos são os mesmos não há o que publicar. O arquivo continua renovando a data de uso. Na sequência A, A, B, C, A, com uma dependência que muda sem mudar os bytes de máquina e com uma chamada trocada por outra igual, cada executável é o de um build sem cache, e a edição seguinte à repetição pulada ainda é vista. Dois builds ao mesmo tempo e um build morto no meio deixam um arquivo que serve. |
| [`cache-program`](#cache-program) | §5.12 (START-03) | confirmada | Um build com `--cache` e `-o` igual ao anterior não faz nada: o cache guarda, antes dos produtos, o que o build leu (cada arquivo com a soma do que tinha, cada caminho procurado e não achado), a linha de comando, o compilador e o ambiente, e o executável pela soma do que o build escreveu. Basta conferir isso e o executável no disco. Qualquer diferença, ou um build que imprimiu algo além da última linha (aviso, saída de uma avaliação, erro), e o build é feito inteiro. Em cada passo o executável, a saída e o status são os de um build sem cache. Dois builds de programas diferentes ao mesmo tempo no mesmo `-o` não deixam o build seguinte aceitar o executável do outro. |
| [`cache-comptime`](#cache-comptime) | §5.3, §6 (etapa F: F1) | confirmada | Com `--cache` e `-o`, um valor de módulo calculado em compile-time é o produto `comptime(declaração)` no mesmo `.cache`: o valor, o log do que a avaliação perguntou ao programa e os corpos que ela deixou para inline. Quente, a avaliação não roda. A chave do código de máquina de uma função leva os valores que ela pode ler, e não o que os calculou (corte antecipado): editar o corpo da função que calcula um valor sem mudar o valor calcula de novo só o valor e gera de novo só a função editada. Um valor novo dá o executável de um build sem cache. A saída acompanha o valor. O número de um tipo (`typeof(T).id`) continua fora do cache. |
| [`cache-output`](#cache-output) | §4.2, §5.3 (CACHE-01) | confirmada | Uma checagem que pula arquivos reproduz os bytes de comptime na ordem da avaliação. Um build nativo reaproveita a saída de valores persistíveis. A tentativa abandonada da VM não imprime, e a tentativa final imprime uma vez, inclusive em caso de erro. |
| [`cache-measure`](#cache-measure) | §6 (etapa F: F5) | confirmada | Medição do cache num projeto montado com os programas de `examples/run` e uma cópia da std. Quente, nenhum programa checa o próprio arquivo de novo. Uma edição de corpo na std faz checar de novo só os programas que alcançam aquele corpo (antes: todos os que carregam a std); uma declaração nova num arquivo da std, todos os que o carregam. |
| [`type-each`](#type-each) | §4.3, §6 (etapa E: E2) | confirmada | `type.each(point, F: regra)` no nível de módulo é uma struct com os campos de `point`, na ordem, com os nomes e a mutabilidade deles; o tipo de cada um é o corpo da regra com F no lugar do tipo do campo (aqui `F`, `u64` e `[]u8`; `F: [N]F`, a prova `array-field`). Funciona com `point` de outro arquivo, por um nome importado, e sobre outra struct feita assim; um método se prende à struct feita. Mesma saída em GCC, Clang e ELF (registradores e stencils). Um campo imutável continua imutável; sobre algo que não é struct, sobre um bloco de registradores e dentro de um corpo é erro. Com `--cache`, tirar um campo de `point` faz o arquivo da ligação checar de novo e achar o erro. |
| [`array-field`](#array-field) | §4.3, §6 (etapa E: E2) | confirmada | Um campo array numa struct roda nos backends: ler e escrever `g.x[i]` (por `*grid`, por `self` e numa variável de módulo também), um array de structs como campo (`g.ps[i].y`), um campo array dentro de outro campo, o literal que recebe um array (de um local, de um parâmetro, de uma chamada, de outro campo), a struct passada e devolvida por valor e o campo como valor (ligado, devolvido, passado, `.len`). O exemplo da decisão E2, `type.each(point, F: [1024]F)`, roda. Mesma saída em GCC, Clang e ELF (registradores e stencils). Antes, ler o campo era recusado nos backends e escrever nele, na checagem; um campo imutável continua imutável. |
| [`sys-call`](#sys-call) | §2.1, §6 (etapa G: G5, o pré-requisito) | confirmada | Código Modal faz uma chamada de sistema do Linux: `call := import("std").sys.call`, `call(n, a, ...)` com até seis argumentos (números, referências, `[]u8`) e um i64 de volta (negativo: -errno). `write`, `getpid`, um `close` que falha, um `pipe` que o sistema escreve por `&fds` e um `read` para `&buf` dão a mesma saída em GCC, Clang, ELF e stencils, sem a biblioteca C; o que o programa imprimiu antes sai antes. A ficha diz `system`; um limite de domínio sem `allow("system")` a recusa. Não roda em compilação, nem num ramo de garfo, nem num alvo que não é Linux. |
| [`file-read`](#file-read) | Decisões do dono (Arquivos), §6 (etapa G: G5, o pré-requisito) | confirmada | `file := import("std").io.file` lê um arquivo enquanto o programa roda: `n, e := file.read(path, &buf)` põe em `buf` (um array de bytes) os primeiros bytes do arquivo, quantos couberem, e dá quantos. É Modal sobre `std.sys.call` (openat, read, close), sem a biblioteca C; do compilador, só `&buf[at]` no backend nativo. Os números das chamadas vêm de um `if target.arch` em nível de módulo. Um arquivo que não existe dá `file.missing`, um nome longo demais `file.too_long`, uma pasta `file.failed`, um arquivo vazio 0. `file.read(path, &buf, from)` lê a partir do byte `from` (pread64): do 6, o resto a partir dali; perto do fim, só o que sobra; depois do fim, 0. A mesma saída em GCC, Clang, ELF e stencils. A ficha de quem lê diz `system`, e um alvo que não é Linux é recusado na chamada de sistema do arquivo. Um buffer que não é de bytes (`[4]u32`) é erro de compilação na chamada: o `assert(sizeof(B) == 1)` de `read` é constante para cada tipo, e falso para u32 (R27). |
| [`domain-face-call`](#domain-face-call) | §2.1, §6 (etapa C: C3) | confirmada | Uma função que o `mod.modal` de um domínio liga a um nome (`say := import("./say").say`), chamada pelo domínio (`io.say(3)`), é essa função: roda em GCC, Clang, ELF e stencils, entra na ficha de quem a chama e um limite de domínio a vê. Antes, a checagem aceitava a chamada sem olhar a função: a ficha de `main` dizia `none`, o limite não a via e os backends recusavam (`calling something that is not a Modal function`). |
| [`struct-result`](#struct-result) | §1.3 (paridade entre backends) | confirmada | Uma função cujo resultado é uma struct de mais de um slot, copiada de memória a que um parâmetro leva (`return xs[1]`, `return b.corner` por valor ou por `*box`, e a genérica `T first(xs: []T): xs[0]` de examples/run/type_vars.modal), dá o mesmo valor em GCC, Clang, ELF e stencils. Antes, o nativo escrevia o primeiro campo por cima do endereço de onde lia os seguintes e caía (segfault); `type_vars` só escapava porque o `y` de `point` não era lido, e a struct ficava com um slot. |
| [`imported-constants`](#imported-constants) | §1.3 (paridade entre backends), §6 (etapa E) | confirmada | Um arquivo importado tem constantes sem tipo (`limit := 5`, `neg := -100`), uma constante que um `if` em nível de módulo escolhe pelo alvo (`n := if target.arch { "arm64": 63, _: 7 }`) e erros que as suas funções devolvem (`return bad`): a mesma saída em GCC, Clang, ELF e stencils, e o erro chega a quem chama pelo nome (`util.bad:`). Antes, o C recusava qualquer valor de nível de módulo num arquivo importado e escrevia o erro como uma variável que não existe (`g_bad`), e a constante do `if` era recusada como `too large for any integer type`. |
| [`comptime-budget-where`](#comptime-budget-where) | §4.2, §6 (etapa E: E4) | confirmada | Quando um orçamento do comptime acaba (`comptime_steps`, `comptime_depth` no `build.modal`), o erro diz onde estava o trabalho: a função que rodava e as chamadas em curso até ela, a mais interna primeiro, uma sequência de chamadas da mesma função contada uma vez. Antes, o erro só apontava a ligação de módulo. |
| [`comptime-inputs`](#comptime-inputs) | §4.2, §4.4, §6 (etapa E: E1, E3) | confirmada | `config := embed("data/a.txt")` no nível de módulo é uma string com os bytes do arquivo, lida enquanto compila, só de uma pasta que o `build.modal` declara (`data := build.read("data")`); um caminho fora dela, absoluto ou com `..`, sem `build.modal`, ou a chamada num corpo são erros. Mesma saída em GCC, Clang e ELF. O que a avaliação leu entra na chave de cache do arquivo: editar um arquivo da pasta que ninguém leu deixa tudo no cache; editar o lido faz checar de novo e o `assert` de módulo acha a mudança; editar o `build.modal` checa tudo de novo. Antes, com um `build.modal`, o cache desligava. |
| [`fork-struct`](#fork-struct) | §1.6, §6 (etapa G: G7, G4, G6) | confirmada | O garfo em struct, `bytes.resumo{ primeiro, ultimo: ultimo }`: cada campo é um estágio do valor (um nome sozinho é a função que recebe o valor, outra expressão é calculada como escrita), e o resultado é a struct. O primeiro passo roda em série, na ordem do código, e dá a saída da referência serial (`par16.modal`) em GCC, Clang e ELF (registradores e stencils); `nome:` dentro do garfo é campo. Um nome que é método do valor (`self: T`) é esse método sobre o valor. Sem o tipo (`text.{ size, first }`), o garfo faz a struct do lugar para onde vai: o tipo da declaração, do resultado, da atribuição ou do campo. Sem tipo conhecido, com um tipo que não é struct, ou sobre algo que não é um nome, é erro. |
| [`fork-reads`](#fork-reads) | §1.6, §6 (etapa G: G1) | confirmada | Os ramos de um garfo só leem o que compartilham. O checker anota, para cada função, os parâmetros pelos quais ela escreve memória de quem a chamou (um campo de `self`, um elemento ou campo atrás de um ponteiro), também pelas funções que ela chama e pelos locais que apontam para o mesmo lugar, e as variáveis de módulo que ela escreve. Um ramo que escreve no valor do garfo, ou numa variável de módulo, é erro, com o lugar da escrita. Ler (o ponteiro, uma variável de módulo) e escrever na própria cópia (um parâmetro por valor) continuam valendo. Com `--cache`, o erro aparece igual nas execuções quentes: o corpo de um arquivo que o cache pulou é checado quando um ramo o alcança. |
| [`cache-late-errors`](#cache-late-errors) | §2.1, §6 (etapa F: F1) | confirmada | Um erro que o checker só acha depois de checar todos os corpos (um `if e` que não toma todo o conjunto de erros da chamada, um garfo cujo ramo escreve) aparece também na segunda execução com `--cache`. Antes, o arquivo era guardado como limpo antes desse erro, e a execução quente dizia `ok`. |
| [`cache-cards`](#cache-cards) | §2.1, §6 (etapas C e F: CACHE-02) | confirmada | Com `--cache`, a ficha de cada função de um arquivo pulado (o que ela faz, os erros que dá, o que escreve, guarda e devolve, e suas chamadas) fica no cache, uma por especialização. O limite do `build.modal`, um `if e` e um empréstimo são conferidos contra ela. Mudar um corpo de leitura para escrita, parada, erro novo ou guarda do parâmetro dá o mesmo erro, no mesmo lugar, de uma execução sem cache, com os outros arquivos pulados. Um valor do `build.modal` calculado por função de outro arquivo entra na chave. |
| [`cache-bodies`](#cache-bodies) | §5.3, §6 (etapa F: CACHE-03) | confirmada | No build nativo com `--cache`, o corpo de uma função cujo produto vale não é lido: sua ficha e seu código são repostos, e o checker não passa por ele (`--stats` conta os corpos checados e os repostos). Depois de editar um corpo, deslocar linhas ou mover a pasta, o executável, o mapa de traps, o status e os diagnósticos são iguais aos de um build sem cache. Um erro faz o programa ser compilado de novo com todos os corpos checados, e o cache fica como estava. |
| [`cache-made`](#cache-made) | §5.3, §6 (etapa F: CACHE-04) | confirmada | No build nativo com `--cache`, uma função que usa uma struct feita por função de tipo (`vec([]u8)`) ou uma união sem nome, e uma função escrita por cláusulas, também são repostas. A struct é pedida de novo pela função de tipo e pelos tipos dados, e não pela ordem em que foi feita. Uma cláusula editada é juntada de novo com a seguinte. O executável, o mapa de traps e os erros são os de um build sem cache. |
| [`cache-literals`](#cache-literals) | §5.3, §6 (etapa F: CACHE-04) | confirmada | No build nativo com `--cache`, uma função com literais de função volta do cache com eles e com o que foi especializado para eles. O nome do literal é a função que o contém e a ordem dele nela. A função e o que foi feito para os literais dela voltam juntos; se uma parte não vale mais (o número de uma guarda mudou), o programa é compilado de novo com os corpos que têm literais lidos, e os outros repostos. Uma função de uma linha com literal é sempre lida. O executável, o mapa de traps e os erros são os de um build sem cache. |
| [`cache-traps`](#cache-traps) | §5.3, §6 (etapa F: CACHE-04) | confirmada | Uma função com mais de 64 guardas, reposta do cache, tem todas no mapa `.traps`. |

<a id="stages"></a>

## `stages` (§1.1): confirmada

Um estágio alimenta, sequencia ou continua um braço conforme a forma do que está nele.

Reproduzir: `make study P=stages`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| feed, sequence, open(5), open(6), closed(5), closed(6), gcc | left f 3 left f 2 f 20 f 20 f 99 4 3 21 99 21 100 | left f 3 left f 2 f 20 f 20 f 99 4 3 21 99 21 100 | ok |
| feed, sequence, open(5), open(6), closed(5), closed(6), clang | left f 3 left f 2 f 20 f 20 f 99 4 3 21 99 21 100 | left f 3 left f 2 f 20 f 20 f 99 4 3 21 99 21 100 | ok |
| feed, sequence, open(5), open(6), closed(5), closed(6), elf | left f 3 left f 2 f 20 f 20 f 99 4 3 21 99 21 100 | left f 3 left f 2 f 20 f 20 f 99 4 3 21 99 21 100 | ok |

<a id="arms"></a>

## `arms` (§1.2): confirmada

Braços agrupados e encadeados, braço como instrução e como expressão, `x.(x + 2)` e `x.(-2)`: mesma saída em GCC, Clang e ELF.

Reproduzir: `make study P=arms`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| arms12.modal, gcc | é dois nunca foi dois só o dois 10 21 11 21 7 3 5 -2 | é dois nunca foi dois só o dois 10 21 11 21 7 3 5 -2 | ok |
| arms12.modal, clang | é dois nunca foi dois só o dois 10 21 11 21 7 3 5 -2 | é dois nunca foi dois só o dois 10 21 11 21 7 3 5 -2 | ok |
| arms12.modal, elf | é dois nunca foi dois só o dois 10 21 11 21 7 3 5 -2 | é dois nunca foi dois só o dois 10 21 11 21 7 3 5 -2 | ok |

<a id="proposals"></a>

## `proposals` (§1.2, §1.6): confirmada

`.(+ 2)` e `else:` foram implementados. Um estágio que começa por operador binário sem forma prefixa recebe à esquerda o valor que chega, avaliado uma vez; `x.(-2)` continua −2. `else:` é o último braço, agrupado ou encadeado, em pipe ou em bloco de `if`, e um braço depois dele aponta a linha do `else:`. `.(par campo: f)` (§1.6) continua rejeitado.

Reproduzir: `make study P=proposals`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| f(1), g(3), h() (ler roda uma vez), 1+2*3, 3+1>4, 4+1>4, arm(2), arm(3), -2, gcc | 3 8 ler 10 7 false true 8 3 -2 | 3 8 ler 10 7 false true 8 3 -2 | ok |
| f(1), g(3), h() (ler roda uma vez), 1+2*3, 3+1>4, 4+1>4, arm(2), arm(3), -2, clang | 3 8 ler 10 7 false true 8 3 -2 | 3 8 ler 10 7 false true 8 3 -2 | ok |
| f(1), g(3), h() (ler roda uma vez), 1+2*3, 3+1>4, 4+1>4, arm(2), arm(3), -2, elf | 3 8 ler 10 7 false true 8 3 -2 | 3 8 ler 10 7 false true 8 3 -2 | ok |
| grupo, cadeia, valor, bloco if, if dentro de braço, gcc | a b c d 7 9 um outro e f | a b c d 7 9 um outro e f | ok |
| grupo, cadeia, valor, bloco if, if dentro de braço, clang | a b c d 7 9 um outro e f | a b c d 7 9 um outro e f | ok |
| grupo, cadeia, valor, bloco if, if dentro de braço, elf | a b c d 7 9 um outro e f | a b c d 7 9 um outro e f | ok |
| braço depois de else: | this arm never runs: the arm at line 5 (`else:`) takes every value | this arm never runs: the arm at line 5 (`else:`) takes every value. Move it above that arm, or remove it | ok |
| rejected/par.modal | expected ')' after the stage | expected ')' after the stage | ok |

<a id="eval-order"></a>

## `eval-order` (§1.3): confirmada

Uma chamada avalia os argumentos da esquerda para a direita em todos os backends. Antes da correção, o C emitido deixava a ordem ao compilador C, e o GCC avaliava da direita para a esquerda.

Reproduzir: `make study P=eval-order`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| pair(left(), right()) e pair(pair(left(), right()), right()), gcc | left right 5 left right right 8 | left right 5 left right right 8 | ok |
| pair(left(), right()) e pair(pair(left(), right()), right()), clang | left right 5 left right right 8 | left right 5 left right right 8 | ok |
| pair(left(), right()) e pair(pair(left(), right()), right()), elf | left right 5 left right right 8 | left right 5 left right right 8 | ok |
| pair(p.v, change(&p)), gcc | 12 | 12 | ok |
| pair(p.v, change(&p)), clang | 12 | 12 | ok |
| pair(p.v, change(&p)), elf | 12 | 12 | ok |

<a id="arms-count"></a>

## `arms-count` (§1.4): confirmada

Um estágio depois de um grupo de vários braços é recusado para qualquer número de braços. Antes da correção, a contagem ficava em 8 bits: com 256 braços o estágio consumia o match inteiro e com 257 continuava só o último, a cada 256.

Reproduzir: `make study P=arms-count`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| 2 braços | this stage would continue several arms | this stage would continue several arms: put it inside the arm it is for | ok |
| 255 braços | this stage would continue several arms | this stage would continue several arms: put it inside the arm it is for | ok |
| 256 braços | this stage would continue several arms | this stage would continue several arms: put it inside the arm it is for | ok |
| 257 braços | this stage would continue several arms | this stage would continue several arms: put it inside the arm it is for | ok |
| 258 braços | this stage would continue several arms | this stage would continue several arms: put it inside the arm it is for | ok |
| 512 braços | this stage would continue several arms | this stage would continue several arms: put it inside the arm it is for | ok |
| 513 braços | this stage would continue several arms | this stage would continue several arms: put it inside the arm it is for | ok |
| 299 braços e depois `_` sozinho, gcc | 10 57 | 10 57 | ok |
| 299 braços e depois `_` sozinho, clang | 10 57 | 10 57 | ok |
| 299 braços e depois `_` sozinho, elf | 10 57 | 10 57 | ok |

<a id="arms-quadratic"></a>

## `arms-quadratic` (§1.4): confirmada

Uma cadeia de N estágios de um braço custa o mesmo que uma lista de N braços: os braços de todos os estágios são juntados e dispostos uma vez. Antes da correção, cada estágio copiava a lista anterior e o parser crescia com N².

Reproduzir: `make study P=arms-quadratic`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| pico de nós, lista, 4096 braços | — | 1055 KB | info |
| pico de nós, lista, 4096/1024 | <= 5x | 4.4x | ok |
| fase parse, lista, 4096/1024 | <= 8x | 3.9x | ok |
| pico de nós, cadeia, 4096 braços | — | 1119 KB | info |
| pico de nós, cadeia, 4096/1024 | <= 5x | 4.4x | ok |
| fase parse, cadeia, 4096/1024 | <= 8x | 3.1x | ok |
| 300 braços, lista, gcc | 3 | 3 | ok |
| 300 braços, lista, clang | 3 | 3 | ok |
| 300 braços, lista, elf | 3 | 3 | ok |
| 300 braços, cadeia, gcc | 3 | 3 | ok |
| 300 braços, cadeia, clang | 3 | 3 | ok |
| 300 braços, cadeia, elf | 3 | 3 | ok |

<a id="captures"></a>

## `captures` (§2.5): confirmada

A assinatura, cada chamada e o lowering leem a mesma lista completa de capturas de um literal, em todos os backends, e o nativo passa quantos valores a chamada tiver: argumentos e capturas vão em vetores do tamanho da chamada. Antes, os consumidores copiavam no máximo 64 capturas (com 65, o C não compilava: `v_v64`), e depois o nativo recusava a chamada que passasse mais de 256 valores.

Reproduzir: `make study P=captures`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| 2 capturas, gcc | 2 | 2 | ok |
| 2 capturas, clang | 2 | 2 | ok |
| 2 capturas, elf | 2 | 2 | ok |
| 63 capturas, gcc | 63 | 63 | ok |
| 63 capturas, clang | 63 | 63 | ok |
| 63 capturas, elf | 63 | 63 | ok |
| 64 capturas, gcc | 64 | 64 | ok |
| 64 capturas, clang | 64 | 64 | ok |
| 64 capturas, elf | 64 | 64 | ok |
| 65 capturas, gcc | 65 | 65 | ok |
| 65 capturas, clang | 65 | 65 | ok |
| 65 capturas, elf | 65 | 65 | ok |
| 66 capturas, gcc | 66 | 66 | ok |
| 66 capturas, clang | 66 | 66 | ok |
| 66 capturas, elf | 66 | 66 | ok |
| 200 capturas, gcc | 200 | 200 | ok |
| 200 capturas, clang | 200 | 200 | ok |
| 200 capturas, elf | 200 | 200 | ok |
| callback especializado com 70 capturas, gcc | 150 | 150 | ok |
| callback especializado com 70 capturas, clang | 150 | 150 | ok |
| callback especializado com 70 capturas, elf | 150 | 150 | ok |
| callback especializado com 70 capturas, elf stencils | 150 | 150 | ok |
| callback especializado com 300 capturas, gcc | 610 | 610 | ok |
| callback especializado com 300 capturas, elf | 610 | 610 | ok |
| callback especializado com 300 capturas, elf stencils | 610 | 610 | ok |
| 300 capturas, gcc | 300 | 300 | ok |
| 300 capturas, elf | 300 | 300 | ok |
| 300 capturas, elf stencils | 300 | 300 | ok |
| 1.000 capturas, elf | 1000 | 1000 | ok |
| 300 argumentos (inline e chamada), gcc | 449 10262810309099456774 | 449 10262810309099456774 | ok |
| 300 argumentos (inline e chamada), clang | 449 10262810309099456774 | 449 10262810309099456774 | ok |
| 300 argumentos (inline e chamada), elf | 449 10262810309099456774 | 449 10262810309099456774 | ok |
| 300 argumentos (inline e chamada), elf stencils | 449 10262810309099456774 | 449 10262810309099456774 | ok |

<a id="generic-arity"></a>

## `generic-arity` (§3.4): confirmada

Uma função toma quantos parâmetros conhecidos em compilação precisar: tipos, valores, funções e comprimentos. A especialização guarda as ligações em vetores do seu tamanho, e um `function(...)` tipa quantos parâmetros tiver. Antes, `SPEC_MAX_BOUND` limitava as ligações a 8 (o nono era recusado ou virava `unknown type`), e um literal só recebia os tipos dos 16 primeiros parâmetros.

Reproduzir: `make study P=generic-arity`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| 8 tipos formais e 8 valores, gcc | 9 | 9 | ok |
| 8 tipos formais e 8 valores, clang | 9 | 9 | ok |
| 8 tipos formais e 8 valores, elf | 9 | 9 | ok |
| 9 tipos formais e 9 valores, gcc | 10 | 10 | ok |
| 9 tipos formais e 9 valores, clang | 10 | 10 | ok |
| 9 tipos formais e 9 valores, elf | 10 | 10 | ok |
| 26 tipos formais e 26 valores, gcc | 27 | 27 | ok |
| 26 tipos formais e 26 valores, clang | 27 | 27 | ok |
| 26 tipos formais e 26 valores, elf | 27 | 27 | ok |
| 100 tipos formais e 100 valores, gcc | 101 | 101 | ok |
| 100 tipos formais e 100 valores, clang | 101 | 101 | ok |
| 100 tipos formais e 100 valores, elf | 101 | 101 | ok |
| 100 tipos formais e 100 valores, elf stencils | 101 | 101 | ok |
| 12 funções e 12 comprimentos, gcc | 572 24 | 572 24 | ok |
| 12 funções e 12 comprimentos, clang | 572 24 | 572 24 | ok |
| 12 funções e 12 comprimentos, elf | 572 24 | 572 24 | ok |
| 12 funções e 12 comprimentos, elf stencils | 572 24 | 572 24 | ok |
| um literal de 20 parâmetros sem tipo, gcc | 19 | 19 | ok |
| um literal de 20 parâmetros sem tipo, clang | 19 | 19 | ok |
| um literal de 20 parâmetros sem tipo, elf | 19 | 19 | ok |
| um literal de 20 parâmetros sem tipo, elf stencils | 19 | 19 | ok |

<a id="unit-ceiling"></a>

## `unit-ceiling` (§3.3): confirmada

O build carrega quantos arquivos tiver, até 1.048.576 (ids de 20 bits num `Symbol` de 24 bytes): 70.000 imports, 70.000 pastas e uma cadeia de 20.000 imports compilam e rodam. A tabela de arquivos é espaço reservado, tocado só à medida que eles carregam, e os índices de arquivos, inodes, domínios e do cache crescem com o build. A fase `link` cresce linearmente. Antes, o teto era 1.024 arquivos e 256 pastas, com buscas que percorriam todas as unidades (4× mais arquivos custavam 11× em `link`); depois, 16.384, com ids de 16 bits.

Reproduzir: `make study P=unit-ceiling`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| 70.000 imports: status | 0 | 0 | ok |
| 70.000 imports: arquivos | 70001 files | ok: /tmp/modal-study-n41ch68k/imports70000/main.modal: 70001 files, 140002 declarations, 3 invocations and 70002 names resolved  | ok |
| 70.000 imports, C | 70000 3 | 70000 3 | ok |
| 70.000 imports, elf | 70000 3 | 70000 3 | ok |
| 70.000 pastas (um domínio cada), C | 70000 3 | 70000 3 | ok |
| uma cadeia de 20.000 imports, C | 2 | 2 | ok |
| fase link, 4.081 arquivos | — | 9.471 ms | info |
| fase link, 4.080/1.020 imports | <= 6x | 4.0x | ok |

<a id="vm-descriptors"></a>

## `vm-descriptors` (§4.2): confirmada

A tabela de descritores da VM de comptime cresce, com índice hash por tipo: 256 e 3.000 structs consultadas em comptime passam. Antes da correção, ela guardava 256 descritores (`CT_DESCS`), um deles o de `u32`, e a 256ª struct falhava.

Reproduzir: `make study P=vm-descriptors`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| 255 structs, gcc | 4 4 | 4 4 | ok |
| 255 structs, clang | 4 4 | 4 4 | ok |
| 255 structs, elf | 4 4 | 4 4 | ok |
| 256 structs, gcc | 4 4 | 4 4 | ok |
| 256 structs, clang | 4 4 | 4 4 | ok |
| 256 structs, elf | 4 4 | 4 4 | ok |
| 3000 structs, gcc | 4 4 | 4 4 | ok |
| 3000 structs, clang | 4 4 | 4 4 | ok |
| 3000 structs, elf | 4 4 | 4 4 | ok |
| 3.000 structs com --repeat 3 (tabela refeita a cada compilação): status | 0 | 0 | ok |

<a id="vm-retry-output"></a>

## `vm-retry-output` (§4.2): confirmada

Quando a pilha da VM cresce, `evaluate_value` repete a avaliação, e a saída da tentativa abandonada é descartada: `evaluation` sai uma vez em qualquer profundidade, inclusive quando a tentativa final termina em erro. Antes da correção, a saída da tentativa anterior já tinha sido publicada, e a linha saía duas vezes a partir da profundidade 255.

Reproduzir: `make study P=vm-retry-output`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| profundidade 254: linhas `evaluation` no build | 1 | 1 | ok |
| profundidade 254: valor no programa | 254 | 254 | ok |
| profundidade 255: linhas `evaluation` no build | 1 | 1 | ok |
| profundidade 255: valor no programa | 255 | 255 | ok |
| profundidade 999: linhas `evaluation` no build | 1 | 1 | ok |
| profundidade 999: valor no programa | 999 | 999 | ok |
| profundidade 1000 (acima de comptime_depth): linhas `evaluation` | 1 | 1 | ok |
| profundidade 1000: erro | calls nest deeper than comptime_depth | 'value' cannot be computed by the compiler: calls nest deeper than comptime_depth = 1000 (build.modal) allows: it was in 'deep', which called itself 999 times in a row | ok |

<a id="interner-lengths"></a>

## `interner-lengths` (Apêndice: trabalho superlinear): confirmada

O hash do interner mistura `(kind, ref, len)`, os mesmos campos que a igualdade compara: arrays do mesmo elemento com comprimentos distintos se espalham pela tabela, e a checagem cresce com N. Antes da correção, `type_slot` ignorava `len`, todos caíam no mesmo bucket e a checagem crescia com N².

Reproduzir: `make study P=interner-lengths`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| fase check, mesmo comprimento, 4096 structs | — | 0.662 ms | info |
| fase check, mesmo comprimento, 4096/1024 | <= 8x | 4.4x | ok |
| fase check, comprimentos distintos, 4096 structs | — | 0.998 ms | info |
| fase check, comprimentos distintos, 4096/1024 | <= 8x | 4.8x | ok |
| fase check com 4096 structs, distintos/mesmo comprimento | <= 3x | 1.5x | ok |

<a id="cache-kinds"></a>

## `cache-kinds` (§2.1): confirmada

`--cache --sig` mostra o motivo `run time (prints, ...)` também nas execuções quentes: enquanto os fatos de efeito não são guardados no cache, `--sig` e `--audit` checam todos os corpos. Antes da correção, o acerto pulava os corpos e o motivo sumia.

Reproduzir: `make study P=cache-kinds`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| execução fria: motivo de main | run time  (prints, main.modal:2) | run time  (prints, main.modal:2) | ok |
| execução quente: motivo de main | run time  (prints, main.modal:2) | run time  (prints, main.modal:2) | ok |
| execução quente: motivo de main | run time  (prints, main.modal:2) | run time  (prints, main.modal:2) | ok |

<a id="cache-stale-comptime"></a>

## `cache-stale-comptime` (§2.1): confirmada

A chave de cache de um arquivo inclui o fonte inteiro do que ele importa, direta ou indiretamente: editar só o corpo de uma dependência, ou de uma dependência dela, faz o build quente checar de novo e encontrar a divisão por zero em comptime. Sem edição, o cache ainda acerta. Antes da correção, a chave via só as declarações dos outros, e o build quente aceitava o erro.

Reproduzir: `make study P=cache-stale-comptime`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| antes da edição, cache frio: status | 0 | 0 | ok |
| sem edição, cache quente: status | 0 | 0 | ok |
| sem edição, cache quente: fase check frio/quente | >= 10x | 44.0x | ok |
| depois da edição, cache quente: status | 1 | 1 | ok |
| depois da edição, cache quente: erro | 'k' divides by zero | 'v' cannot be computed by the compiler: 'k' divides by zero | ok |
| depois da edição, sem cache: status | 1 | 1 | ok |
| transitiva, sem edição: status | 0 | 0 | ok |
| transitiva, depois de editar o arquivo que mid importa: status | 1 | 1 | ok |
| transitiva: erro | 'k' divides by zero | 'v' cannot be computed by the compiler: 'k' divides by zero | ok |

<a id="cache-unrelated-edit"></a>

## `cache-unrelated-edit` (§3.3): confirmada

A chave de um arquivo cobre o que ele importa, direta ou indiretamente, e o `mod.modal` do seu domínio: uma árvore de Merkle sobre o grafo de imports, com um ciclo como um nó só. Editar um arquivo de que `heavy.modal` não depende deixa `heavy` em cache. Editar um arquivo de um ciclo checa o ciclo e quem o importa, e o cache volta a acertar em seguida. Antes, a chave cobria todos os outros arquivos, e qualquer edição checava tudo de novo.

Reproduzir: `make study P=cache-unrelated-edit`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| frio: status | 0 | 0 | ok |
| check frio | — | 3.349 ms | info |
| light editado: status | 0 | 0 | ok |
| check depois de editar light | — | 0.195 ms | info |
| light editado: check frio/depois da edição (heavy fica em cache) | >= 5x | 17.2x | ok |
| light editado: o cache volta a acertar | >= 5x | 41.9x | ok |
| y (num ciclo com x) editado: status | 0 | 0 | ok |
| y editado: check frio/depois da edição | >= 5x | 7.9x | ok |
| y editado: o cache volta a acertar | >= 5x | 52.3x | ok |
| mod.modal com implicit_self: status | 0 | 0 | ok |
| implicit_self desligado no mod.modal, cache quente: status | 1 | 1 | ok |

<a id="cache-warm-linear"></a>

## `cache-warm-linear` (§2.1, §6 (etapa B)): confirmada

No build quente, a fase `check` cresce linearmente com o número de arquivos: as chaves saem de uma passada só pelo grafo de imports (componentes de Tarjan, de baixo para cima), e a entrada do cache é achada por índice. Antes, cada chave percorria todos os outros arquivos e cada busca, todas as entradas (no máximo 4.096): 1.023 imports gastavam ~25 ms de `check` com tudo em cache.

Reproduzir: `make study P=cache-warm-linear`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| check quente, 1101 arquivos | — | 0.319 ms | info |
| check quente, 4401 arquivos | — | 1.526 ms | info |
| check quente, 4400/1100 arquivos | <= 6x | 4.8x | ok |

<a id="par-serial"></a>

## `par-serial` (§1.6): confirmada

A referência serial da pipe paralela roda igual nos três caminhos; duas referências alcançam a mesma célula; `par` já é um nome válido de função.

Reproduzir: `make study P=par-serial`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| par16.modal, gcc | 3 9 11 3 | 3 9 11 3 | ok |
| par16.modal, clang | 3 9 11 3 | 3 9 11 3 | ok |
| par16.modal, elf | 3 9 11 3 | 3 9 11 3 | ok |

<a id="callback-producer"></a>

## `callback-producer` (§2.4): confirmada

Um produtor com callback que interrompe o percurso: imprime 4, 9 e a contagem 2.

Reproduzir: `make study P=callback-producer`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| visitar.modal, gcc | 4 9 2 | 4 9 2 | ok |
| visitar.modal, clang | 4 9 2 | 4 9 2 | ok |
| visitar.modal, elf | 4 9 2 | 4 9 2 | ok |

<a id="junction"></a>

## `junction` (§5.9): confirmada

A junção de `choose` dá `9 4` em todos os caminhos; o ELF tem 930 bytes com registradores e 1.286 com stencils; com um efeito por braço sai `9 1`, depois `4 11`.

Reproduzir: `make study P=junction`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| choose.modal, gcc | 9 4 | 9 4 | ok |
| choose.modal, clang | 9 4 | 9 4 | ok |
| choose.modal, elf | 9 4 | 9 4 | ok |
| choose.modal, elf stencils | 9 4 | 9 4 | ok |
| visits.modal, gcc | 9 1 4 11 | 9 1 4 11 | ok |
| visits.modal, clang | 9 1 4 11 | 9 1 4 11 | ok |
| visits.modal, elf | 9 1 4 11 | 9 1 4 11 | ok |
| visits.modal, elf stencils | 9 1 4 11 | 9 1 4 11 | ok |
| bytes do ELF, registradores | 930 | 930 | ok |
| bytes do ELF, stencils | 1286 | 1286 | ok |

<a id="reentry"></a>

## `reentry` (§5.10): confirmada

Reentrar no mesmo produtor preserva a captura de cada ativação: outer 97 → inner 105 → outer 98 → inner 105.

Reproduzir: `make study P=reentry`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| reentry.modal, gcc | outer 97 inner 105 outer 98 inner 105 | outer 97 inner 105 outer 98 inner 105 | ok |
| reentry.modal, clang | outer 97 inner 105 outer 98 inner 105 | outer 97 inner 105 outer 98 inner 105 | ok |
| reentry.modal, elf | outer 97 inner 105 outer 98 inner 105 | outer 97 inner 105 outer 98 inner 105 | ok |
| reentry.modal, elf stencils | outer 97 inner 105 outer 98 inner 105 | outer 97 inner 105 outer 98 inner 105 | ok |
| ELF arm64 é gerado | sim | sim | ok |

<a id="method-receiver"></a>

## `method-receiver` (§5.11 (consolidação)): confirmada

Uma struct global é um bloco com o layout da struct e tem endereço em todos os backends: um método altera a global ou o campo de uma struct local que o chama, inlinado ou não, e um método que também usa a global pelo nome vê as duas escritas (111). `&g.corner` alcança a própria global. Antes, o nativo guardava um slot por campo, sem endereço: o método recebia uma cópia, as escritas se perdiam e um método grande demais para inline terminava em segfault.

Reproduzir: `make study P=method-receiver`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| receiver.modal, gcc | 17 17 7 1 7 237 | 17 17 7 1 7 237 | ok |
| receiver.modal, clang | 17 17 7 1 7 237 | 17 17 7 1 7 237 | ok |
| receiver.modal, elf | 17 17 7 1 7 237 | 17 17 7 1 7 237 | ok |
| receiver.modal, elf stencils | 17 17 7 1 7 237 | 17 17 7 1 7 237 | ok |
| método sem inline (80 instruções), gcc | 17 17 | 17 17 | ok |
| método sem inline (80 instruções), clang | 17 17 | 17 17 | ok |
| método sem inline (80 instruções), elf | 17 17 | 17 17 | ok |
| método sem inline (80 instruções), elf stencils | 17 17 | 17 17 | ok |
| método que usa a global pelo nome, gcc | 111 | 111 | ok |
| método que usa a global pelo nome, clang | 111 | 111 | ok |
| método que usa a global pelo nome, elf | 111 | 111 | ok |
| método que usa a global pelo nome, elf stencils | 111 | 111 | ok |
| globals.modal, gcc | 7 4 5 8 -3 1 84 13 84 13 8 -4 84 | 7 4 5 8 -3 1 84 13 84 13 8 -4 84 | ok |
| globals.modal, clang | 7 4 5 8 -3 1 84 13 84 13 8 -4 84 | 7 4 5 8 -3 1 84 13 84 13 8 -4 84 | ok |
| globals.modal, elf | 7 4 5 8 -3 1 84 13 84 13 8 -4 84 | 7 4 5 8 -3 1 84 13 84 13 8 -4 84 | ok |
| globals.modal, elf stencils | 7 4 5 8 -3 1 84 13 84 13 8 -4 84 | 7 4 5 8 -3 1 84 13 84 13 8 -4 84 | ok |

<a id="native-sizes"></a>

## `native-sizes` (§5.7): confirmada

Tamanho do ELF completo de quatro exemplos com registradores e com stencils. Os três executáveis concordam com a saída esperada.

Reproduzir: `make study P=native-sizes`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| generic_loop, bytes registradores | 850 | 850 | ok |
| generic_loop, bytes stencils | 1042 | 1042 | ok |
| generic_loop, bytes C (gcc -O2, depende da toolchain) | — | 16224 | info |
| generic_loop, executáveis concordam | sim | sim | ok |
| generic_loop, saída igual à fixture | sim | sim | ok |
| loops, bytes registradores | 1398 | 1398 | ok |
| loops, bytes stencils | 1902 | 1902 | ok |
| loops, bytes C (gcc -O2, depende da toolchain) | — | 16192 | info |
| loops, executáveis concordam | sim | sim | ok |
| loops, saída igual à fixture | sim | sim | ok |
| map_fold, bytes registradores | 2662 | 2662 | ok |
| map_fold, bytes stencils | 5306 | 5306 | ok |
| map_fold, bytes C (gcc -O2, depende da toolchain) | — | 16632 | info |
| map_fold, executáveis concordam | sim | sim | ok |
| map_fold, saída igual à fixture | sim | sim | ok |
| matching, bytes registradores | 4622 | 4622 | ok |
| matching, bytes stencils | 7774 | 7774 | ok |
| matching, bytes C (gcc -O2, depende da toolchain) | — | 20408 | info |
| matching, executáveis concordam | sim | sim | ok |
| matching, saída igual à fixture | sim | sim | ok |

<a id="effect-card"></a>

## `effect-card` (§2.1, §6 (etapa C)): confirmada

Cada função e cada especialização tem uma ficha de efeitos (imprime, dispositivo, global mutável, erro, para o programa, aloca), calculada sempre. Em cada exemplo, o que C, ELF e VM observam está na ficha.

Reproduzir: `make study P=effect-card`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| none: ficha de f | none | none | ok |
| none: ficha de main | none | none | ok |
| none: gcc imprime / para | - / não | - / não | ok |
| none: gcc mostra | — | — | ok |
| none: clang imprime / para | - / não | - / não | ok |
| none: clang mostra | — | — | ok |
| none: elf imprime / para | - / não | - / não | ok |
| none: elf mostra | — | — | ok |
| none: elf stencils imprime / para | - / não | - / não | ok |
| none: elf stencils mostra | — | — | ok |
| prints: ficha de f | prints | prints | ok |
| prints: ficha de main | prints | prints | ok |
| prints: gcc imprime / para | f 1 / não | f 1 / não | ok |
| prints: gcc mostra | f 1 | f 1 | ok |
| prints: clang imprime / para | f 1 / não | f 1 / não | ok |
| prints: clang mostra | f 1 | f 1 | ok |
| prints: elf imprime / para | f 1 / não | f 1 / não | ok |
| prints: elf mostra | f 1 | f 1 | ok |
| prints: elf stencils imprime / para | f 1 / não | f 1 / não | ok |
| prints: elf stencils mostra | f 1 | f 1 | ok |
| stops: ficha de f | stops | stops | ok |
| stops: ficha de main | stops | stops | ok |
| stops: gcc imprime / para | - / sim | - / sim | ok |
| stops: gcc mostra | — | — | ok |
| stops: clang imprime / para | - / sim | - / sim | ok |
| stops: clang mostra | — | — | ok |
| stops: elf imprime / para | - / sim | - / sim | ok |
| stops: elf mostra | — | — | ok |
| stops: elf stencils imprime / para | - / sim | - / sim | ok |
| stops: elf stencils mostra | — | — | ok |
| error: ficha de f | error | error | ok |
| error: ficha de main | prints | prints | ok |
| error: gcc imprime / para | 1 / não | 1 / não | ok |
| error: gcc mostra | 1 | 1 | ok |
| error: clang imprime / para | 1 / não | 1 / não | ok |
| error: clang mostra | 1 | 1 | ok |
| error: elf imprime / para | 1 / não | 1 / não | ok |
| error: elf mostra | 1 | 1 | ok |
| error: elf stencils imprime / para | 1 / não | 1 / não | ok |
| error: elf stencils mostra | 1 | 1 | ok |
| global: ficha de f | global | global | ok |
| global: ficha de main | prints, global | prints, global | ok |
| global: gcc imprime / para | 2 / não | 2 / não | ok |
| global: gcc mostra | 2 | 2 | ok |
| global: clang imprime / para | 2 / não | 2 / não | ok |
| global: clang mostra | 2 | 2 | ok |
| global: elf imprime / para | 2 / não | 2 / não | ok |
| global: elf mostra | 2 | 2 | ok |
| global: elf stencils imprime / para | 2 / não | 2 / não | ok |
| global: elf stencils mostra | 2 | 2 | ok |
| allocates: ficha de f | allocates | allocates | ok |
| allocates: ficha de main | prints, allocates | prints, allocates | ok |
| allocates: gcc imprime / para | 16 / não | 16 / não | ok |
| allocates: gcc mostra | 16 | 16 | ok |
| allocates: clang imprime / para | 16 / não | 16 / não | ok |
| allocates: clang mostra | 16 | 16 | ok |
| allocates: elf imprime / para | 16 / não | 16 / não | ok |
| allocates: elf mostra | 16 | 16 | ok |
| allocates: elf stencils imprime / para | 16 / não | 16 / não | ok |
| allocates: elf stencils mostra | 16 | 16 | ok |
| prints: VM, o build mostra | f 7 | f 7 | ok |
| prints: VM, ficha de f | prints | prints | ok |
| stops: VM, o build mostra | fails | fails | ok |
| none: VM, o build mostra | — | — | ok |
| none: VM, ficha de f | none | none | ok |
| especialização com loud | prints | prints | ok |
| especialização com quiet | none | none | ok |
| panic por braço: ficha de main | stops | prints, stops | ok |
| panic por braço: gcc para, e a ficha diz | stops | prints, stops | ok |
| panic por braço: clang para, e a ficha diz | stops | prints, stops | ok |
| panic por braço: elf para, e a ficha diz | stops | prints, stops | ok |
| panic por braço: elf stencils para, e a ficha diz | stops | prints, stops | ok |
| panic por cláusula: ficha de main | stops | prints, stops | ok |
| device: ficha de send | device | device | ok |
| execuções de examples/run comparadas | >= 100 | 516.0 | ok |
| execuções em que main faz algo fora da ficha | — | — | ok |

<a id="effect-limit"></a>

## `effect-limit` (§2.1, §6 (etapa C: C2, C3)): confirmada

Um build.modal ao lado da entrada, em Modal, declara o limite de efeitos de um domínio (`build.domain("net").allow("prints")`). Uma chamada de fora do domínio a uma função cuja ficha tem um efeito fora do limite é erro, no limite, com a cadeia até o efeito. Sem limite, nada quebra e o `--audit` mostra o que o domínio traz. Nada do build.modal vai para o binário.

Reproduzir: `make study P=effect-limit`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| o limite cobre o que net faz | (0, 'ok') | (0, 'ok') | ok |
| com build.modal, o programa, gcc | send 3 3 25 | send 3 3 25 | ok |
| com build.modal, o programa, clang | send 3 3 25 | send 3 3 25 | ok |
| com build.modal, o programa, elf | send 3 3 25 | send 3 3 25 | ok |
| o C emitido não tem nada do build.modal | não | não | ok |
| efeito novo na dependência: o build com limite quebra | 1 | 1 | ok |
| o erro, no limite | build.modal:2:1: the limit of 'net' does not allow global: 'half', called by 'main' (main.modal), has it (a mutable module variable, wire.modal:9) | build.modal:2:1: the limit of 'net' does not allow global: 'half', called by 'main' (main.modal), has it (a mutable module variable, wire.modal:9) | ok |
| com --cache, a segunda vez também | (1, "build.modal:2:1: the limit of 'net' does not allow global: 'half', called by 'main' (main.modal), has it (a mutable module variable, wire.modal:9)") | (1, "build.modal:2:1: the limit of 'net' does not allow global: 'half', called by 'main' (main.modal), has it (a mutable module variable, wire.modal:9)") | ok |
| o mesmo efeito sem limite: nada quebra | (0, 'ok') | (0, 'ok') | ok |
| sem limite, o --audit mostra o que net traz | net: prints, global, stops  (no limit) | net: prints, global, stops  (no limit) | ok |
| a cadeia até o efeito | build.modal:2:1: the limit of 'net' does not allow prints: 'send', called by 'main' (main.modal), has it (prints, through 'say', log.modal:3) | build.modal:2:1: the limit of 'net' does not allow prints: 'send', called by 'main' (main.modal), has it (prints, through 'say', log.modal:3) | ok |
| stops fora do limite | build.modal:2:1: the limit of 'net' does not allow stops: 'half', called by 'main' (main.modal), has it (a panic can stop the program, wire.modal:6) | build.modal:2:1: the limit of 'net' does not allow stops: 'half', called by 'main' (main.modal), has it (a panic can stop the program, wire.modal:6) | ok |
| um efeito que não existe | 'print' is not an effect (prints, device, global, error, stops, allocates, system) | build.modal:2:1: 'net' cannot be computed by the compiler: 'allow' fails at build.modal:2:28: allow("print"): 'print' is not an effect (prints, device, global, error, stops, allocates, system) | ok |
| um domínio que não está no build | (1, "build.modal:2:1: no domain named 'nett' is part of this build: the limit would hold nothing") | (1, "build.modal:2:1: no domain named 'nett' is part of this build: the limit would hold nothing") | ok |

<a id="build-settings"></a>

## `build-settings` (§6 (etapa C: C2)): confirmada

As configurações do build (orçamentos, pilha, saída, mapa de memória, orçamentos de comptime) saem do mod.modal para o build.modal, como valores calculados em Modal. O mod.modal que traz uma delas é recusado com a indicação de onde ela vai.

Reproduzir: `make study P=build-settings`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| comptime_depth calculado no build.modal | calls nest deeper than comptime_depth = 5 (build.modal) allows | main.modal:3:1: 'x' cannot be computed by the compiler: calls nest deeper than comptime_depth = 5 (build.modal) allows: it was in 'down', which called itself 4 times in a row | ok |
| sem build.modal, o padrão, gcc | — | — | ok |
| sem build.modal, o padrão, clang | — | — | ok |
| sem build.modal, o padrão, elf | — | — | ok |
| no mod.modal, recusado | mod.modal:1:1: 'max_ram' is the build's, not the domain's: write it in build.modal, beside the entry file | ./mod.modal:1:1: 'max_ram' is the build's, not the domain's: write it in build.modal, beside the entry file | ok |
| um nome que não é configuração do build | build.modal:1:1: 'max_rom' is neither a setting of the build | build.modal:1:1: 'max_rom' is neither a setting of the build (max_code, max_ram, stack, output_buffer, fork_message, comptime_steps, comptime_depth, flash_origin, flash_size, ram_origin, ram_size), a limit (build.domain(...)) nor a folder read (build.read(...)); a value used to compute them is written as a function | ok |
| max_code calculado, no nativo | over max_code = 20 (build.modal) |  error [main.modal:2:1]: the program's code is 58 bytes, over max_code = 20 (build.modal)    2 \| main(): u8 {      \| ^  1 error  | ok |

<a id="optional-result"></a>

## `optional-result` (§6 (uniões gerais: U1)): confirmada

Um resultado `F, nil` diz que a função dá um valor ou nada. `return nil` é o lado nil; onde a função é chamada, um estágio toma os lados (`u64:`, `nil:`, `_:`) e o nil tem de ser tomado; `return find(k)` passa os dois lados adiante. Mesma saída em GCC, Clang, ELF (registradores e stencils) e na VM de compilação; o nil esquecido é erro de compilação.

Reproduzir: `make study P=optional-result`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| valor, nil, passado adiante, struct, na compilação, gcc | 12 9 8 1 7 8 5 | 12 9 8 1 7 8 5 | ok |
| valor, nil, passado adiante, struct, na compilação, clang | 12 9 8 1 7 8 5 | 12 9 8 1 7 8 5 | ok |
| valor, nil, passado adiante, struct, na compilação, elf | 12 9 8 1 7 8 5 | 12 9 8 1 7 8 5 | ok |
| valor, nil, passado adiante, struct, na compilação, elf stencils | 12 9 8 1 7 8 5 | 12 9 8 1 7 8 5 | ok |
| nil-sem-braco | 'find' can give nil, and no arm takes it | main.modal:8:18: 'find' can give nil, and no arm takes it: add `nil: ...` (or `_: ...`) | ok |
| nil-sem-estagio | 'find' gives a value or nil, and nothing here takes its nil | main.modal:8:10: 'find' gives a value or nil, and nothing here takes its nil: take it where it is called, `find(...).(nil: ...)`, or return it from a function that says `, nil` too | ok |
| braco-de-erro | 'find' gives a value or nil, never an error | main.modal:8:19: 'find' gives a value or nil, never an error: its other side is `nil:` | ok |
| fronteira | 'find' gives a value or nil, not an error | main.modal:8:8: 'find' gives a value or nil, not an error: `, e` would be nothing to take. Take its nil where it is called, `find(...).(nil: ...)` | ok |

<a id="cache-body-product"></a>

## `cache-body-product` (§3.3, §6 (etapa F: F1)): confirmada

O cache guarda por produto: a chave de um arquivo cobre as declarações do que ele importa, e a entrada guarda o hash de cada corpo de outro arquivo que ele alcança por chamadas (dos seus corpos e dos valores de módulo do que importa). Editar um corpo que nenhum cliente alcança deixa o cliente em cache; editar um corpo alcançado, direto, por outra função ou por um valor de módulo, faz checar de novo e achar o erro. Antes, qualquer edição na dependência checava o cliente de novo.

Reproduzir: `make study P=cache-body-product`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| frio: status | 0 | 0 | ok |
| quente, sem edição: check frio/quente | >= 5x | 54.7x | ok |
| corpo que main não alcança editado: status | 0 | 0 | ok |
| corpo que main não alcança editado: main fica em cache (frio/depois) | >= 5x | 15.3x | ok |
| corpo alcançado por outra função (used -> helper) editado: status | 1 | 1 | ok |
| used -> helper: o erro aparece | divides by zero | 'v' cannot be computed by the compiler: 'helper' divides by zero | ok |
| de volta: status | 0 | 0 | ok |
| corpo alcançado por um valor de módulo (k := calc()) editado: status | 0 | 0 | ok |
| k := calc(): main é checado de novo (frio/depois) | <= 3x | 1.0x | ok |

<a id="cache-relocate-size"></a>

## `cache-relocate-size` (§6 (etapa F: F3, F4)): confirmada

O cache não guarda caminhos absolutos: um projeto copiado para outra pasta junto com o seu `.modal-cache` continua acertando. O cache tem tamanho máximo de 50 MB: ao salvar, se os arquivos da pasta passam disso, saem os usados há mais tempo, e o do programa fica. Entradas de arquivos que o programa não carrega mais saem do seu arquivo de cache.

Reproduzir: `make study P=cache-relocate-size`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| no lugar, quente: arquivos pulados | 2 of 2 | 2 of 2 | ok |
| copiado: status | 0 | 0 | ok |
| copiado com o cache: arquivos pulados | 2 of 2 | 2 of 2 | ok |
| tamanho da pasta depois de salvar (MB) | <= 50 | 40.1 | ok |
| o arquivo do programa fica | True | True | ok |
| os mais antigos saem primeiro | True | True | ok |

<a id="cache-code"></a>

## `cache-code` (§5.3, §6 (etapa F: F2)): confirmada

Com `--cache` e `-o` (ou `--run`) no backend nativo, o código de máquina de cada função é um produto no mesmo arquivo `.cache` do programa, com a chave `codegen(função, alvo, perfil)`: a função, o que ela alcança no grafo de chamadas e o build. Cada produto traz também o que a função perguntou ao programa inteiro (slot de global, código de trap, valor de constante, número de erro, layout, corpo inline) e só é usado se cada pergunta der a mesma resposta. Especializações com tipos, comprimentos e callbacks nomeados têm produtos distintos mesmo quando muda a ordem das chamadas. Quente, nenhuma função passa pelo lowering, pelo otimizador nem pela emissão, e o executável é idêntico, byte a byte, ao de um build sem cache. Editar o corpo de uma função gera de novo só ela e quem a alcança. Linhas deslocadas e um erro novo no topo continuam dando o executável de um build sem cache. Um arquivo danificado ou cortado só custa gerar de novo.

Reproduzir: `make study P=cache-code`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| frio: status | 0 | 0 | ok |
| frio: funções geradas e guardadas (as que o main alcança) | True | True | ok |
| quente: nenhuma função gerada de novo | 0 | 0 | ok |
| quente: funções reaproveitadas | 300 | 300 | ok |
| quente: o executável é idêntico ao de um build sem cache | True | True | ok |
| quente: a saída | t 1025150  | t 1025150  | ok |
| MODAL_CACHE_VERIFY=1: cada produto igual ao gerado de novo (status) | 0 | 0 | ok |
| MODAL_CACHE_VERIFY=1: nenhuma diferença relatada | False | False | ok |
| um arquivo de cache por programa (o mesmo do --cache sem -o) | 1 | 1 | ok |
| editado: status | 0 | 0 | ok |
| editado: só a função editada e quem a alcança são geradas de novo | True | True | ok |
| editado: o executável é idêntico ao de um build sem cache | True | True | ok |
| editado: a saída muda | True | True | ok |
| linhas deslocadas: o executável é idêntico ao de um build sem cache | True | True | ok |
| um erro novo no topo: o executável é idêntico ao de um build sem cache | True | True | ok |
| danificado: status | 0 | 0 | ok |
| danificado: o executável é idêntico ao de um build sem cache | True | True | ok |
| cortado: status | 0 | 0 | ok |
| cortado: o executável é idêntico ao de um build sem cache | True | True | ok |
| dobra: a chamada é calculada pelo compilador | 1 calls computed by the compiler | memory    code 74 B, ram 64 B: value stack 0 B (0 slots, exact), output 0 B, 0 nested calls 0 B, runtime 0 B, entry 64 B functions 3 with registers, 0 folded into an identical one, 1 calls computed by the compiler files 2  source 1211 B  tokens 41  nodes kept 19  symbols 5 code cache: 0 functions reused, 2 generated and kept, 0 generated (not kept) check: 3 function bodies checked, 0 put back without being read value cache: 0 module values reused, 0 computed and kept, 0 computed (not kept) memory: 93.9 KB in use, 100.0 KB taken from the system at peak   arena              44.0 KB peak       40.0 KB resident   tokens             15.3 KB peak        8.0 KB resident   nodes              20.1 KB peak        8.0 KB resident   symbols             1.5 KB peak        4.0 KB resident   types               0.8 KB peak        4.0 KB resident   scopes              0.5 KB peak        4.0 KB resident   names               2.0 KB peak        4.0 KB resident   symbol names        0.2 KB peak        4.0 KB resident   code                0.5 KB peak  in the shared page   mir                 5.6 KB peak        8.0 KB resident   fn ranges           3.5 KB peak        4.0 KB resident   runtime calls       1.0 KB peak  in the shared page   lib calls           1.0 KB peak  in the shared page   list stage          1.0 KB peak  in the shared page   shared page        16.0 KB size       12.0 KB resident ok: main.modal -> a (backend native)  | ok |
| dobra: corpo da chamada editado, o executável é o de um build sem cache | True | True | ok |
| structs: quente, nenhuma função gerada de novo | 0 generated and kept | memory    code 5274 B, ram 1040 B: value stack 184 B (23 slots, exact), output 488 B, 1 nested calls 32 B, runtime 224 B, entry 96 B functions 5 with registers, 0 folded into an identical one, 0 calls computed by the compiler files 1  source 1371 B  tokens 184  nodes kept 100  symbols 17 code cache: 4 functions reused, 0 generated and kept, 0 generated (not kept) check: 1 function bodies checked, 4 put back without being read value cache: 3 module values reused, 0 computed and kept, 0 computed (not kept) memory: 72.7 KB in use, 124.0 KB taken from the system at peak   arena              32.5 KB peak       36.0 KB resident   tokens              8.5 KB peak        8.0 KB resident   nodes              10.0 KB peak        4.0 KB resident   symbols             1.5 KB peak        4.0 KB resident   types               0.8 KB peak        4.0 KB resident   scopes              0.5 KB peak        4.0 KB resident   names               1.0 KB peak        4.0 KB resident   symbol names        0.2 KB peak        4.0 KB resident   code                6.5 KB peak        8.0 KB resident   mir                25.4 KB peak       28.0 KB resident   fn ranges           3.5 KB peak        4.0 KB resident   calls               1.0 KB peak  in the shared page   runtime calls       1.0 KB peak  in the shared page   lib calls           1.0 KB peak  in the shared page   list stage          1.0 KB peak  in the shared page   shared page        16.0 KB size       16.0 KB resident ok: p.modal -> b (backend native)  | ok |
| especializações: build frio | 0 | 0 | ok |
| quente: tipos, comprimentos e callbacks reutilizados | True | True | ok |
| quente: binário das especializações idêntico ao sem cache | True | True | ok |
| ordem inversa: tipos, comprimentos e callbacks reutilizados | True | True | ok |
| ordem inversa: binário das especializações idêntico ao sem cache | True | True | ok |
| corpo editado: recompila | True | True | ok |
| corpo editado: binário das especializações idêntico ao sem cache | True | True | ok |
| callback editado: recompila | True | True | ok |
| callback editado: binário das especializações idêntico ao sem cache | True | True | ok |

<a id="cache-publish"></a>

## `cache-publish` (§5.12 (START-02)): confirmada

Um build com `--cache` que reaproveita tudo não regrava o arquivo: o grafo de chamadas tem uma soma, gravada no fim, e quando ela, as entradas e os produtos são os mesmos não há o que publicar. O arquivo continua renovando a data de uso. Na sequência A, A, B, C, A, com uma dependência que muda sem mudar os bytes de máquina e com uma chamada trocada por outra igual, cada executável é o de um build sem cache, e a edição seguinte à repetição pulada ainda é vista. Dois builds ao mesmo tempo e um build morto no meio deixam um arquivo que serve.

Reproduzir: `make study P=cache-publish`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| A: o executável é o de um build sem cache | (0, True) | (0, True) | ok |
| A de novo: o executável é o de um build sem cache | (0, True) | (0, True) | ok |
| A de novo: nenhuma função gerada | 0 | 0 | ok |
| A de novo: o arquivo não é substituído | True | True | ok |
| B: o executável é o de um build sem cache | (0, True) | (0, True) | ok |
| B (a folha muda): funções geradas | >= 2 | 2.0 | ok |
| B: o arquivo é substituído | True | True | ok |
| B de novo: o executável é o de um build sem cache | (0, True) | (0, True) | ok |
| B de novo: o arquivo não é substituído | True | True | ok |
| C (a mesma conta por outra função): o executável é o de um build sem cache | (0, True) | (0, True) | ok |
| C com a folha escrita de outro modo: o executável é o de um build sem cache | (0, True) | (0, True) | ok |
| C de novo: o executável é o de um build sem cache | (0, True) | (0, True) | ok |
| D (a folha que ninguém alcança muda): o executável é o de um build sem cache | (0, True) | (0, True) | ok |
| E (a chamada volta): o executável é o de um build sem cache | (0, True) | (0, True) | ok |
| A no fim: o executável é o de um build sem cache | (0, True) | (0, True) | ok |
| A no fim, de novo: o executável é o de um build sem cache | (0, True) | (0, True) | ok |
| A no fim, de novo: nenhuma função gerada | 0 | 0 | ok |
| depois de dois builds ao mesmo tempo: o executável é o de um build sem cache | (0, True) | (0, True) | ok |
| dois builds ao mesmo tempo: nenhuma função gerada depois | 0 | 0 | ok |
| depois de builds mortos no meio: o executável é o de um build sem cache | (0, True) | (0, True) | ok |
| e mais uma vez: o executável é o de um build sem cache | (0, True) | (0, True) | ok |
| depois de builds mortos, de novo: nenhuma função gerada | 0 | 0 | ok |

<a id="cache-program"></a>

## `cache-program` (§5.12 (START-03)): confirmada

Um build com `--cache` e `-o` igual ao anterior não faz nada: o cache guarda, antes dos produtos, o que o build leu (cada arquivo com a soma do que tinha, cada caminho procurado e não achado), a linha de comando, o compilador e o ambiente, e o executável pela soma do que o build escreveu. Basta conferir isso e o executável no disco. Qualquer diferença, ou um build que imprimiu algo além da última linha (aviso, saída de uma avaliação, erro), e o build é feito inteiro. Em cada passo o executável, a saída e o status são os de um build sem cache. Dois builds de programas diferentes ao mesmo tempo no mesmo `-o` não deixam o build seguinte aceitar o executável do outro.

Reproduzir: `make study P=cache-program`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| primeiro build: (pulado, igual a um build sem cache) | (False, True) | (False, True) | ok |
| de novo: (pulado, igual a um build sem cache) | (True, True) | (True, True) | ok |
| e de novo: (pulado, igual a um build sem cache) | (True, True) | (True, True) | ok |
| dependência editada: (pulado, igual a um build sem cache) | (False, True) | (False, True) | ok |
| de novo: (pulado, igual a um build sem cache) | (True, True) | (True, True) | ok |
| dependência com outra data e os mesmos bytes: (pulado, igual a um build sem cache) | (True, True) | (True, True) | ok |
| executável apagado: (pulado, igual a um build sem cache) | (False, True) | (False, True) | ok |
| executável alterado: (pulado, igual a um build sem cache) | (False, True) | (False, True) | ok |
| executável sem permissão de execução: (pulado, igual a um build sem cache) | (False, True) | (False, True) | ok |
| de novo: (pulado, igual a um build sem cache) | (True, True) | (True, True) | ok |
| outro -o: (pulado, igual a um build sem cache) | (False, True) | (False, True) | ok |
| outra opção (--eager): (pulado, igual a um build sem cache) | (False, True) | (False, True) | ok |
| o -o de antes: (pulado, igual a um build sem cache) | (False, True) | (False, True) | ok |
| MODAL_REGS=0: (pulado, igual a um build sem cache) | (False, True) | (False, True) | ok |
| de novo com ele: (pulado, igual a um build sem cache) | (True, True) | (True, True) | ok |
| sem ele: (pulado, igual a um build sem cache) | (False, True) | (False, True) | ok |
| build que confere o cache (MODAL_CACHE_VERIFY): (pulado, igual a um build sem cache) | (False, True) | (False, True) | ok |
| import achado na pasta de cima: (pulado, igual a um build sem cache) | (False, True) | (False, True) | ok |
| de novo: (pulado, igual a um build sem cache) | (True, True) | (True, True) | ok |
| aparece um lib.modal mais perto: (pulado, igual a um build sem cache) | (False, True) | (False, True) | ok |
| de novo: (pulado, igual a um build sem cache) | (True, True) | (True, True) | ok |
| ele some: (pulado, igual a um build sem cache) | (False, True) | (False, True) | ok |
| impressão em compile-time: (pulado, igual a um build sem cache) | (False, True) | (False, True) | ok |
| de novo: imprime de novo: (pulado, igual a um build sem cache) | (False, True) | (False, True) | ok |
| aviso com --warn: (pulado, igual a um build sem cache) | (False, True) | (False, True) | ok |
| de novo: avisa de novo: (pulado, igual a um build sem cache) | (False, True) | (False, True) | ok |
| aviso só contado: (pulado, igual a um build sem cache) | (False, True) | (False, True) | ok |
| de novo: (pulado, igual a um build sem cache) | (False, True) | (False, True) | ok |
| erro: (pulado, igual a um build sem cache) | (False, True) | (False, True) | ok |
| de novo: o mesmo erro: (pulado, igual a um build sem cache) | (False, True) | (False, True) | ok |
| embed: (pulado, igual a um build sem cache) | (False, True) | (False, True) | ok |
| de novo: (pulado, igual a um build sem cache) | (True, True) | (True, True) | ok |
| arquivo lido por embed editado: (pulado, igual a um build sem cache) | (False, True) | (False, True) | ok |
| de novo: (pulado, igual a um build sem cache) | (True, True) | (True, True) | ok |
| build.modal editado: (pulado, igual a um build sem cache) | (False, True) | (False, True) | ok |
| de novo: (pulado, igual a um build sem cache) | (True, True) | (True, True) | ok |
| registro danificado: (pulado, igual a um build sem cache) | (False, True) | (False, True) | ok |
| de novo: (pulado, igual a um build sem cache) | (True, True) | (True, True) | ok |
| dois programas no mesmo -o ao mesmo tempo, 10 vezes: executáveis errados depois | 0 | 0 | ok |
| 2.000 funções: repetição pulada contra a que reaproveita cada função | >= 3x | 13.5x | ok |

<a id="cache-comptime"></a>

## `cache-comptime` (§5.3, §6 (etapa F: F1)): confirmada

Com `--cache` e `-o`, um valor de módulo calculado em compile-time é o produto `comptime(declaração)` no mesmo `.cache`: o valor, o log do que a avaliação perguntou ao programa e os corpos que ela deixou para inline. Quente, a avaliação não roda. A chave do código de máquina de uma função leva os valores que ela pode ler, e não o que os calculou (corte antecipado): editar o corpo da função que calcula um valor sem mudar o valor calcula de novo só o valor e gera de novo só a função editada. Um valor novo dá o executável de um build sem cache. A saída acompanha o valor. O número de um tipo (`typeof(T).id`) continua fora do cache.

Reproduzir: `make study P=cache-comptime`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| frio: status | 0 | 0 | ok |
| frio, limit e print guardados | (0, 2, 0) | (0, 2, 0) | ok |
| quente, limit e print reaproveitados | (2, 0, 0) | (2, 0, 0) | ok |
| quente, uma única impressão | 1 | 1 | ok |
| quente: nenhuma função gerada de novo | 0 | 0 | ok |
| build frio | — | 23.3 ms | info |
| build quente (a avaliação não roda) | — | 1.6 ms | info |
| quente: o executável é idêntico ao de um build sem cache | True | True | ok |
| MODAL_CACHE_VERIFY=1, uma única impressão | 1 | 1 | ok |
| MODAL_CACHE_VERIFY=1: nenhuma diferença | False | False | ok |
| corpo editado, mesmo valor, módulo recalculado | (0, 2, 0) | (0, 2, 0) | ok |
| corpo editado, mesmo valor: só heavy é gerada de novo | 1 | 1 | ok |
| corpo editado, mesmo valor: o executável é o de um build sem cache | True | True | ok |
| valor novo: o executável é o de um build sem cache | True | True | ok |
| valor novo: a saída muda | True | True | ok |
| typeof(T).id: quente, o executável é o de um build sem cache | True | True | ok |

<a id="cache-output"></a>

## `cache-output` (§4.2, §5.3 (CACHE-01)): confirmada

Uma checagem que pula arquivos reproduz os bytes de comptime na ordem da avaliação. Um build nativo reaproveita a saída de valores persistíveis. A tentativa abandonada da VM não imprime, e a tentativa final imprime uma vez, inclusive em caso de erro.

Reproduzir: `make study P=cache-output`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| checagem, limpo | True | True | ok |
| checagem, frio | True | True | ok |
| checagem, quente | True | True | ok |
| --backend native --run, limpo | True | True | ok |
| --backend native --run, frio | True | True | ok |
| --backend native --run, quente | True | True | ok |
| --backend c --run, limpo | True | True | ok |
| --backend c --run, frio | True | True | ok |
| --backend c --run, quente | True | True | ok |
| --backend native -o app, limpo | True | True | ok |
| --backend native -o app, frio | True | True | ok |
| --backend native -o app, quente | True | True | ok |
| --backend c -o app.c, limpo | True | True | ok |
| --backend c -o app.c, frio | True | True | ok |
| --backend c -o app.c, quente | True | True | ok |
| a checagem reutiliza o arquivo que imprime | True | True | ok |
| first na checagem | True | True | ok |
| first no build | True | True | ok |
| changed na checagem | True | True | ok |
| changed no build | True | True | ok |
| escrita parcial 1 | (0, 'partial\n') | (0, 'partial\n') | ok |
| escrita parcial 2 | (0, 'partial\n') | (0, 'partial\n') | ok |
| projeto e cache movidos | (0, 'entry\nchanged\nlast\nruntime\n') | (0, 'entry\nchanged\nlast\nruntime\n') | ok |
| VM 999, checagem | True | True | ok |
| VM 999, build | True | True | ok |
| VM 1000, checagem | True | True | ok |
| VM 1000, build | True | True | ok |

<a id="cache-measure"></a>

## `cache-measure` (§6 (etapa F: F5)): confirmada

Medição do cache num projeto montado com os programas de `examples/run` e uma cópia da std. Quente, nenhum programa checa o próprio arquivo de novo. Uma edição de corpo na std faz checar de novo só os programas que alcançam aquele corpo (antes: todos os que carregam a std); uma declaração nova num arquivo da std, todos os que o carregam.

Reproduzir: `make study P=cache-measure`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| programas medidos (checam e dizem o que o cache pulou) | 130 | 130 | ok |
| programas que carregam a std | — | 54 | info |
| frio: check somado | — | 28.3 ms | info |
| quente: programas checados de novo | 0 | 0 | ok |
| quente: check somado | — | 2.0 ms | info |
| corpo de fold (genérico) editado: checados de novo | — | 8 de 54 (check 3.9 ms) | info |
| corpo de fold editado: fração dos que carregam a std | <= 0.5 | 0.1 | ok |
| corpo de assert editado (type.at o chama): checados de novo | — | 53 de 54 (check 9.1 ms) | info |
| programas que carregam a std sem carregar o arquivo editado | <= 2 | 1.0 | ok |
| declaração nova na std: todos os que carregam o arquivo checam de novo | 53 | 53 | ok |

<a id="type-each"></a>

## `type-each` (§4.3, §6 (etapa E: E2)): confirmada

`type.each(point, F: regra)` no nível de módulo é uma struct com os campos de `point`, na ordem, com os nomes e a mutabilidade deles; o tipo de cada um é o corpo da regra com F no lugar do tipo do campo (aqui `F`, `u64` e `[]u8`; `F: [N]F`, a prova `array-field`). Funciona com `point` de outro arquivo, por um nome importado, e sobre outra struct feita assim; um método se prende à struct feita. Mesma saída em GCC, Clang e ELF (registradores e stencils). Um campo imutável continua imutável; sobre algo que não é struct, sobre um bloco de registradores e dentro de um corpo é erro. Com `--cache`, tirar um campo de `point` faz o arquivo da ligação checar de novo e achar o erro.

Reproduzir: `make study P=type-each`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| mesmo arquivo, importada, encadeada, com método, gcc | -4 9 142 why 255 true 32 4 | -4 9 142 why 255 true 32 4 | ok |
| mesmo arquivo, importada, encadeada, com método, clang | -4 9 142 why 255 true 32 4 | -4 9 142 why 255 true 32 4 | ok |
| mesmo arquivo, importada, encadeada, com método, elf | -4 9 142 why 255 true 32 4 | -4 9 142 why 255 true 32 4 | ok |
| mesmo arquivo, importada, encadeada, com método, elf stencils | -4 9 142 why 255 true 32 4 | -4 9 142 why 255 true 32 4 | ok |
| imutavel | 'label' is immutable (declared `label: T`) | main.modal:6:13: 'label' is immutable (declared `label: T`). Declare it type-first, `T label`, to assign to it | ok |
| nao-struct | type.each makes a struct from a struct: 'u64' is not one | main.modal:3:16: type.each makes a struct from a struct: 'u64' is not one | ok |
| registradores | type.each over a register block | main.modal:4:16: type.each over a register block: its fields are at fixed offsets, a rule cannot keep them | ok |
| num-corpo | type.each makes a struct while compiling: bind it at module level | main.modal:4:15: type.each makes a struct while compiling: bind it at module level, `grid := type.each(point, F: [1024]F)`, and use `grid` as a type | ok |
| --cache, quente: status | 0 | 0 | ok |
| --cache, x tirado de point | 'names' has no member 'x' | 'names' has no member 'x' | ok |

<a id="array-field"></a>

## `array-field` (§4.3, §6 (etapa E: E2)): confirmada

Um campo array numa struct roda nos backends: ler e escrever `g.x[i]` (por `*grid`, por `self` e numa variável de módulo também), um array de structs como campo (`g.ps[i].y`), um campo array dentro de outro campo, o literal que recebe um array (de um local, de um parâmetro, de uma chamada, de outro campo), a struct passada e devolvida por valor e o campo como valor (ligado, devolvido, passado, `.len`). O exemplo da decisão E2, `type.each(point, F: [1024]F)`, roda. Mesma saída em GCC, Clang e ELF (registradores e stencils). Antes, ler o campo era recusado nos backends e escrever nele, na checagem; um campo imutável continua imutável.

Reproduzir: `make study P=array-field`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| struct com campos array, gcc | 0 320 20 50 4 70 5 99 1 4 50 50 4 300 8 7 9 2 | 0 320 20 50 4 70 5 99 1 4 50 50 4 300 8 7 9 2 | ok |
| struct com campos array, clang | 0 320 20 50 4 70 5 99 1 4 50 50 4 300 8 7 9 2 | 0 320 20 50 4 70 5 99 1 4 50 50 4 300 8 7 9 2 | ok |
| struct com campos array, elf | 0 320 20 50 4 70 5 99 1 4 50 50 4 300 8 7 9 2 | 0 320 20 50 4 70 5 99 1 4 50 50 4 300 8 7 9 2 | ok |
| struct com campos array, elf stencils | 0 320 20 50 4 70 5 99 1 4 50 50 4 300 8 7 9 2 | 0 320 20 50 4 70 5 99 1 4 50 50 4 300 8 7 9 2 | ok |
| o exemplo de E2, type.each(point, F: [1024]F), gcc | -2 1021 253 11253 0 21504 | -2 1021 253 11253 0 21504 | ok |
| o exemplo de E2, type.each(point, F: [1024]F), clang | -2 1021 253 11253 0 21504 | -2 1021 253 11253 0 21504 | ok |
| o exemplo de E2, type.each(point, F: [1024]F), elf | -2 1021 253 11253 0 21504 | -2 1021 253 11253 0 21504 | ok |
| o exemplo de E2, type.each(point, F: [1024]F), elf stencils | -2 1021 253 11253 0 21504 | -2 1021 253 11253 0 21504 | ok |
| campo imutável | 'x' is immutable (declared `x: T`) | main.modal:4:12: 'x' is immutable (declared `x: T`). Declare it type-first, `T x`, to assign to its elements | ok |

<a id="sys-call"></a>

## `sys-call` (§2.1, §6 (etapa G: G5, o pré-requisito)): confirmada

Código Modal faz uma chamada de sistema do Linux: `call := import("std").sys.call`, `call(n, a, ...)` com até seis argumentos (números, referências, `[]u8`) e um i64 de volta (negativo: -errno). `write`, `getpid`, um `close` que falha, um `pipe` que o sistema escreve por `&fds` e um `read` para `&buf` dão a mesma saída em GCC, Clang, ELF e stencils, sem a biblioteca C; o que o programa imprimiu antes sai antes. A ficha diz `system`; um limite de domínio sem `allow("system")` a recusa. Não roda em compilação, nem num ramo de garfo, nem num alvo que não é Linux.

Reproduzir: `make study P=sys-call`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| write, getpid, close que falha, pipe, read, gcc | first hi 3 true -9 0 3 3 97 99 0 | first hi 3 true -9 0 3 3 97 99 0 | ok |
| write, getpid, close que falha, pipe, read, clang | first hi 3 true -9 0 3 3 97 99 0 | first hi 3 true -9 0 3 3 97 99 0 | ok |
| write, getpid, close que falha, pipe, read, elf | first hi 3 true -9 0 3 3 97 99 0 | first hi 3 true -9 0 3 3 97 99 0 | ok |
| write, getpid, close que falha, pipe, read, elf stencils | first hi 3 true -9 0 3 3 97 99 0 | first hi 3 true -9 0 3 3 97 99 0 | ok |
| a ficha de say e de main | ['effects: system', 'effects: prints, system'] | ['effects: system', 'effects: prints, system'] | ok |
| macos | std.sys.call makes a Linux system call, and the target is x86_64-macos: macOS keeps its system-call numbers private | main.modal:4:15: std.sys.call makes a Linux system call, and the target is x86_64-macos: macOS keeps its system-call numbers private | ok |
| bare | the target is x86_64-none: bare metal has no system | main.modal:4:15: std.sys.call makes a Linux system call, and the target is x86_64-none: bare metal has no system | ok |
| comptime | 'k' cannot be computed by the compiler: 'pid' makes a system call (std.sys.call), which the compiler does not make | main.modal:4:1: 'k' cannot be computed by the compiler: 'pid' makes a system call (std.sys.call), which the compiler does not make | ok |
| garfo | a system call is made in an order, and this one is in a branch of a fork: make it before or after the fork | main.modal:7:21: a system call is made in an order, and this one is in a branch of a fork: make it before or after the fork | ok |
| garfo-funcao | a system call is made in an order, and 'pid_of' makes one in a branch of a fork (main.modal:5): make it before or after the fork | main.modal:8:21: a system call is made in an order, and 'pid_of' makes one in a branch of a fork (main.modal:5): make it before or after the fork | ok |
| argumento | a system call takes numbers, references (`&buf`) and []u8, not point | main.modal:6:13: a system call takes numbers, references (`&buf`) and []u8, not point | ok |
| aridade | std.sys.call takes the call's number and up to six arguments | main.modal:4:5: std.sys.call takes the call's number and up to six arguments: call(n, a, b, ...) | ok |
| limite sem system | build.modal:2:1: the limit of 'io' does not allow system: 'pid', called by 'main' (main.modal), has it (a system call, pid.modal:2) | build.modal:2:1: the limit of 'io' does not allow system: 'pid', called by 'main' (main.modal), has it (a system call, pid.modal:2) | ok |
| limite com system | (0, 'ok') | (0, 'ok') | ok |

<a id="file-read"></a>

## `file-read` (Decisões do dono (Arquivos), §6 (etapa G: G5, o pré-requisito)): confirmada

`file := import("std").io.file` lê um arquivo enquanto o programa roda: `n, e := file.read(path, &buf)` põe em `buf` (um array de bytes) os primeiros bytes do arquivo, quantos couberem, e dá quantos. É Modal sobre `std.sys.call` (openat, read, close), sem a biblioteca C; do compilador, só `&buf[at]` no backend nativo. Os números das chamadas vêm de um `if target.arch` em nível de módulo. Um arquivo que não existe dá `file.missing`, um nome longo demais `file.too_long`, uma pasta `file.failed`, um arquivo vazio 0. `file.read(path, &buf, from)` lê a partir do byte `from` (pread64): do 6, o resto a partir dali; perto do fim, só o que sobra; depois do fim, 0. A mesma saída em GCC, Clang, ELF e stencils. A ficha de quem lê diz `system`, e um alvo que não é Linux é recusado na chamada de sistema do arquivo. Um buffer que não é de bytes (`[4]u32`) é erro de compilação na chamada: o `assert(sizeof(B) == 1)` de `read` é constante para cada tipo, e falso para u32 (R27).

Reproduzir: `make study P=file-read`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| 8 bytes, 64 bytes, nenhum arquivo, vazio, pasta, nome longo; do byte 6, do 18 e do 500, gcc | ok ok missing ok failed too_long ok ok ok 8 111 110 20 10 0 0 8 102 2 0 | ok ok missing ok failed too_long ok ok ok 8 111 110 20 10 0 0 8 102 2 0 | ok |
| 8 bytes, 64 bytes, nenhum arquivo, vazio, pasta, nome longo; do byte 6, do 18 e do 500, clang | ok ok missing ok failed too_long ok ok ok 8 111 110 20 10 0 0 8 102 2 0 | ok ok missing ok failed too_long ok ok ok 8 111 110 20 10 0 0 8 102 2 0 | ok |
| 8 bytes, 64 bytes, nenhum arquivo, vazio, pasta, nome longo; do byte 6, do 18 e do 500, elf | ok ok missing ok failed too_long ok ok ok 8 111 110 20 10 0 0 8 102 2 0 | ok ok missing ok failed too_long ok ok ok 8 111 110 20 10 0 0 8 102 2 0 | ok |
| 8 bytes, 64 bytes, nenhum arquivo, vazio, pasta, nome longo; do byte 6, do 18 e do 500, elf stencils | ok ok missing ok failed too_long ok ok ok 8 111 110 20 10 0 0 8 102 2 0 | ok ok missing ok failed too_long ok ok ok 8 111 110 20 10 0 0 8 102 2 0 | ok |
| a ficha de main | effects: prints, stops, system | effects: prints, stops, system | ok |
| alvo macOS | file.modal:36:11: std.sys.call makes a Linux system call, and the target is x86_64-macos | /home/zero/Projects/Modal/std/file.modal:36:11: std.sys.call makes a Linux system call, and the target is x86_64-macos: macOS keeps its system-call numbers private | ok |
| um buffer de u32: erro de compilação na chamada | main.modal:5:18: 'read' asserts `sizeof(B) == 1`, which is false for this call: B is u32 | main.modal:5:18: 'read' asserts `sizeof(B) == 1`, which is false for this call: B is u32 (/home/zero/Projects/Modal/std/file.modal:30) | ok |

<a id="domain-face-call"></a>

## `domain-face-call` (§2.1, §6 (etapa C: C3)): confirmada

Uma função que o `mod.modal` de um domínio liga a um nome (`say := import("./say").say`), chamada pelo domínio (`io.say(3)`), é essa função: roda em GCC, Clang, ELF e stencils, entra na ficha de quem a chama e um limite de domínio a vê. Antes, a checagem aceitava a chamada sem olhar a função: a ficha de `main` dizia `none`, o limite não a via e os backends recusavam (`calling something that is not a Modal function`).

Reproduzir: `make study P=domain-face-call`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| io.say(3), gcc | say 3 | say 3 | ok |
| io.say(3), clang | say 3 | say 3 | ok |
| io.say(3), elf | say 3 | say 3 | ok |
| io.say(3), elf stencils | say 3 | say 3 | ok |
| a ficha de main | effects: prints | effects: prints | ok |
| o limite vê a chamada | build.modal:2:1: the limit of 'io' does not allow prints: 'say', called by 'main' (main.modal), has it (prints, say.modal:3) | build.modal:2:1: the limit of 'io' does not allow prints: 'say', called by 'main' (main.modal), has it (prints, say.modal:3) | ok |

<a id="struct-result"></a>

## `struct-result` (§1.3 (paridade entre backends)): confirmada

Uma função cujo resultado é uma struct de mais de um slot, copiada de memória a que um parâmetro leva (`return xs[1]`, `return b.corner` por valor ou por `*box`, e a genérica `T first(xs: []T): xs[0]` de examples/run/type_vars.modal), dá o mesmo valor em GCC, Clang, ELF e stencils. Antes, o nativo escrevia o primeiro campo por cima do endereço de onde lia os seguintes e caía (segfault); `type_vars` só escapava porque o `y` de `point` não era lido, e a struct ficava com um slot.

Reproduzir: `make study P=struct-result`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| campo, elemento e genérica, por valor e por referência, gcc | 7 8 7 8 5 6 30 4 1 | 7 8 7 8 5 6 30 4 1 | ok |
| campo, elemento e genérica, por valor e por referência, clang | 7 8 7 8 5 6 30 4 1 | 7 8 7 8 5 6 30 4 1 | ok |
| campo, elemento e genérica, por valor e por referência, elf | 7 8 7 8 5 6 30 4 1 | 7 8 7 8 5 6 30 4 1 | ok |
| campo, elemento e genérica, por valor e por referência, elf stencils | 7 8 7 8 5 6 30 4 1 | 7 8 7 8 5 6 30 4 1 | ok |

<a id="imported-constants"></a>

## `imported-constants` (§1.3 (paridade entre backends), §6 (etapa E)): confirmada

Um arquivo importado tem constantes sem tipo (`limit := 5`, `neg := -100`), uma constante que um `if` em nível de módulo escolhe pelo alvo (`n := if target.arch { "arm64": 63, _: 7 }`) e erros que as suas funções devolvem (`return bad`): a mesma saída em GCC, Clang, ELF e stencils, e o erro chega a quem chama pelo nome (`util.bad:`). Antes, o C recusava qualquer valor de nível de módulo num arquivo importado e escrevia o erro como uma variável que não existe (`g_bad`), e a constante do `if` era recusada como `too large for any integer type`.

Reproduzir: `make study P=imported-constants`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| constantes, constante por alvo e erro de um arquivo importado, gcc | bad 0 15 5 -100 7 | bad 0 15 5 -100 7 | ok |
| constantes, constante por alvo e erro de um arquivo importado, clang | bad 0 15 5 -100 7 | bad 0 15 5 -100 7 | ok |
| constantes, constante por alvo e erro de um arquivo importado, elf | bad 0 15 5 -100 7 | bad 0 15 5 -100 7 | ok |
| constantes, constante por alvo e erro de um arquivo importado, elf stencils | bad 0 15 5 -100 7 | bad 0 15 5 -100 7 | ok |

<a id="comptime-budget-where"></a>

## `comptime-budget-where` (§4.2, §6 (etapa E: E4)): confirmada

Quando um orçamento do comptime acaba (`comptime_steps`, `comptime_depth` no `build.modal`), o erro diz onde estava o trabalho: a função que rodava e as chamadas em curso até ela, a mais interna primeiro, uma sequência de chamadas da mesma função contada uma vez. Antes, o erro só apontava a ligação de módulo.

Reproduzir: `make study P=comptime-budget-where`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| passos | takes more steps than comptime_steps = 1000 (build.modal) allows: it was in 'spin', which called itself 142 times in a row, called by 'outer' | main.modal:4:1: 'big' cannot be computed by the compiler: takes more steps than comptime_steps = 1000 (build.modal) allows: it was in 'spin', which called itself 142 times in a row, called by 'outer' | ok |
| profundidade | calls nest deeper than comptime_depth = 50 (build.modal) allows: it was in 'spin', which called itself 48 times in a row, called by 'outer' | main.modal:4:1: 'big' cannot be computed by the compiler: calls nest deeper than comptime_depth = 50 (build.modal) allows: it was in 'spin', which called itself 48 times in a row, called by 'outer' | ok |

<a id="comptime-inputs"></a>

## `comptime-inputs` (§4.2, §4.4, §6 (etapa E: E1, E3)): confirmada

`config := embed("data/a.txt")` no nível de módulo é uma string com os bytes do arquivo, lida enquanto compila, só de uma pasta que o `build.modal` declara (`data := build.read("data")`); um caminho fora dela, absoluto ou com `..`, sem `build.modal`, ou a chamada num corpo são erros. Mesma saída em GCC, Clang e ELF. O que a avaliação leu entra na chave de cache do arquivo: editar um arquivo da pasta que ninguém leu deixa tudo no cache; editar o lido faz checar de novo e o `assert` de módulo acha a mudança; editar o `build.modal` checa tudo de novo. Antes, com um `build.modal`, o cache desligava.

Reproduzir: `make study P=comptime-inputs`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| os bytes do arquivo, gcc | hello "world" line2 tab\ 25 | hello "world" line2 tab\ 25 | ok |
| os bytes do arquivo, clang | hello "world" line2 tab\ 25 | hello "world" line2 tab\ 25 | ok |
| os bytes do arquivo, elf | hello "world" line2 tab\ 25 | hello "world" line2 tab\ 25 | ok |
| fora | the build does not read 'top.txt' | main.modal:2:12: the build does not read 'top.txt': declare its folder or the file in build.modal, `data := build.read("top.txt")` | ok |
| ponto-ponto | not absolute, without `.` or `..` | main.modal:2:12: embed reads a file of the project: a path from the build.modal's folder, not absolute, without `.` or `..` | ok |
| absoluto | not absolute, without `.` or `..` | main.modal:2:12: embed reads a file of the project: a path from the build.modal's folder, not absolute, without `.` or `..` | ok |
| num-corpo | embed reads a file while compiling: bind it at module level | main.modal:3:10: embed reads a file while compiling: bind it at module level, `config := embed("data/config.json")`, and use `config` | ok |
| sem build.modal | the build does not read 'a.txt' | main.modal:2:12: the build does not read 'a.txt': declare its folder or the file in build.modal, `data := build.read("a.txt")` | ok |
| quente: só o build.modal checa de novo | 5 | 5 | ok |
| b.txt (não lido) editado: os mesmos pulados | 5 | 5 | ok |
| a.txt (lido) editado: main checa de novo | 4 | 4 | ok |
| e o assert de módulo acha a mudança | assert(config.len == 25) is false (6 == 25) | assert(config.len == 25) is false (6 == 25) | ok |
| build.modal editado: nada pulado | 0 | 0 | ok |

<a id="fork-struct"></a>

## `fork-struct` (§1.6, §6 (etapa G: G7, G4, G6)): confirmada

O garfo em struct, `bytes.resumo{ primeiro, ultimo: ultimo }`: cada campo é um estágio do valor (um nome sozinho é a função que recebe o valor, outra expressão é calculada como escrita), e o resultado é a struct. O primeiro passo roda em série, na ordem do código, e dá a saída da referência serial (`par16.modal`) em GCC, Clang e ELF (registradores e stencils); `nome:` dentro do garfo é campo. Um nome que é método do valor (`self: T`) é esse método sobre o valor. Sem o tipo (`text.{ size, first }`), o garfo faz a struct do lugar para onde vai: o tipo da declaração, do resultado, da atribuição ou do campo. Sem tipo conhecido, com um tipo que não é struct, ou sobre algo que não é um nome, é erro.

Reproduzir: `make study P=fork-struct`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| fork16.modal = par16.modal, gcc | 3 9 11 3 | 3 9 11 3 | ok |
| fork16.modal = par16.modal, clang | 3 9 11 3 | 3 9 11 3 | ok |
| fork16.modal = par16.modal, elf | 3 9 11 3 | 3 9 11 3 | ok |
| fork16.modal = par16.modal, elf stencils | 3 9 11 3 | 3 9 11 3 | ok |
| nome sozinho, nome: e expressão, gcc | 14 3 28 | 14 3 28 | ok |
| nome sozinho, nome: e expressão, clang | 14 3 28 | 14 3 28 | ok |
| nome sozinho, nome: e expressão, elf | 14 3 28 | 14 3 28 | ok |
| nome sozinho, nome: e expressão, elf stencils | 14 3 28 | 14 3 28 | ok |
| um nome que é método do valor (`lx(self: point)`), gcc | 3 8 | 3 8 | ok |
| um nome que é método do valor (`lx(self: point)`), clang | 3 8 | 3 8 | ok |
| um nome que é método do valor (`lx(self: point)`), elf | 3 8 | 3 8 | ok |
| um nome que é método do valor (`lx(self: point)`), elf stencils | 3 8 | 3 8 | ok |
| sem o tipo, o da declaração, do resultado, da atribuição e do campo, gcc | 3 97 97 97 3 97 | 3 97 97 97 3 97 | ok |
| sem o tipo, o da declaração, do resultado, da atribuição e do campo, clang | 3 97 97 97 3 97 | 3 97 97 97 3 97 | ok |
| sem o tipo, o da declaração, do resultado, da atribuição e do campo, elf | 3 97 97 97 3 97 | 3 97 97 97 3 97 | ok |
| sem o tipo, o da declaração, do resultado, da atribuição e do campo, elf stencils | 3 97 97 97 3 97 | 3 97 97 97 3 97 | ok |
| sem-tipo-nenhum | this fork has no struct to make | main.modal:5:12: this fork has no struct to make: it makes the struct of the place it goes, and no type is known here. Give one, `summary s = bytes.{ ... }`, or write it, `bytes.summary{ ... }` | ok |
| sem-tipo-nao-struct | this fork makes the struct of the place it goes, and that is u64 here | main.modal:5:15: this fork makes the struct of the place it goes, and that is u64 here, not a struct: write the struct, `bytes.summary{ ... }` | ok |
| sem-nome | a fork starts from a name | main.modal:4:15: a fork starts from a name: bind the value first, `b := ...` then `b.summary{ crc: crc32 }` | ok |

<a id="fork-reads"></a>

## `fork-reads` (§1.6, §6 (etapa G: G1)): confirmada

Os ramos de um garfo só leem o que compartilham. O checker anota, para cada função, os parâmetros pelos quais ela escreve memória de quem a chamou (um campo de `self`, um elemento ou campo atrás de um ponteiro), também pelas funções que ela chama e pelos locais que apontam para o mesmo lugar, e as variáveis de módulo que ela escreve. Um ramo que escreve no valor do garfo, ou numa variável de módulo, é erro, com o lugar da escrita. Ler (o ponteiro, uma variável de módulo) e escrever na própria cópia (um parâmetro por valor) continuam valendo. Com `--cache`, o erro aparece igual nas execuções quentes: o corpo de um arquivo que o cache pulou é checado quando um ramo o alcança.

Reproduzir: `make study P=fork-reads`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| ponteiro | (1, "main.modal:26:22: the branches of a fork only read what they share, and 'escreve' writes through 'q' (its parameter 'p', util.modal:2): give this branch a copy of its own, or write after the fork") | (1, "main.modal:26:22: the branches of a fork only read what they share, and 'escreve' writes through 'q' (its parameter 'p', util.modal:2): give this branch a copy of its own, or write after the fork") | ok |
| cadeia | (1, "main.modal:26:34: the branches of a fork only read what they share, and 'cadeia' writes through 'q' (its parameter 'p', through 'ajuda', util.modal:6): give this branch a copy of its own, or write after the fork") | (1, "main.modal:26:34: the branches of a fork only read what they share, and 'cadeia' writes through 'q' (its parameter 'p', through 'ajuda', util.modal:6): give this branch a copy of its own, or write after the fork") | ok |
| self | (1, "main.modal:26:22: the branches of a fork only read what they share, and 'setx' writes through 'v' (its parameter 'self', main.modal:6): give this branch a copy of its own, or write after the fork") | (1, "main.modal:26:22: the branches of a fork only read what they share, and 'setx' writes through 'v' (its parameter 'self', main.modal:6): give this branch a copy of its own, or write after the fork") | ok |
| modulo | (1, "main.modal:26:20: the branches of a fork only read what they share, and 'conta' writes a module variable (main.modal:16): write it after the fork") | (1, "main.modal:26:20: the branches of a fork only read what they share, and 'conta' writes a module variable (main.modal:16): write it after the fork") | ok |
| ramos que leem, e um que escreve na própria cópia, gcc | 1 7 1 1 | 1 7 1 1 | ok |
| ramos que leem, e um que escreve na própria cópia, clang | 1 7 1 1 | 1 7 1 1 | ok |
| ramos que leem, e um que escreve na própria cópia, elf | 1 7 1 1 | 1 7 1 1 | ok |
| ramos que leem, e um que escreve na própria cópia, elf stencils | 1 7 1 1 | 1 7 1 1 | ok |
| --cache, quente | (1, "main.modal:26:22: the branches of a fork only read what they share, and 'escreve' writes through 'q' (its parameter 'p', util.modal:2): give this branch a copy of its own, or write after the fork") | (1, "main.modal:26:22: the branches of a fork only read what they share, and 'escreve' writes through 'q' (its parameter 'p', util.modal:2): give this branch a copy of its own, or write after the fork") | ok |
| --cache, main.modal editado: util.modal pulado | cache: 1 of 2 files skipped |  error [main.modal:26:22]: the branches of a fork only read what they share, and 'escreve' writes through 'q' (its parameter 'p', util.modal:2): give this branch a copy of its own, or write after the fork   26 \|     r := q.par{ a: u.escreve(q), b: u.le(q) }      \|                      ^  1 error files 2  source 740 B  tokens 148  nodes kept 90  symbols 19 cache: 1 of 2 files skipped (unchanged, and so is what they reach) memory: 23.7 KB in use, 48.0 KB taken from the system at peak   arena               6.6 KB peak        8.0 KB resident   tokens              6.2 KB peak        8.0 KB resident   nodes               7.5 KB peak        8.0 KB resident   symbols             1.5 KB peak        4.0 KB resident   types               0.8 KB peak        4.0 KB resident   scopes              0.5 KB peak        4.0 KB resident   names               1.0 KB peak        4.0 KB resident   symbol names        0.2 KB peak        4.0 KB resident   list stage          1.0 KB peak  in the shared page   shared page        16.0 KB size        4.0 KB resident  | ok |
| --cache, main.modal editado: o mesmo erro | (1, "main.modal:26:22: the branches of a fork only read what they share, and 'escreve' writes through 'q' (its parameter 'p', util.modal:2): give this branch a copy of its own, or write after the fork") | (1, "main.modal:26:22: the branches of a fork only read what they share, and 'escreve' writes through 'q' (its parameter 'p', util.modal:2): give this branch a copy of its own, or write after the fork") | ok |

<a id="cache-late-errors"></a>

## `cache-late-errors` (§2.1, §6 (etapa F: F1)): confirmada

Um erro que o checker só acha depois de checar todos os corpos (um `if e` que não toma todo o conjunto de erros da chamada, um garfo cujo ramo escreve) aparece também na segunda execução com `--cache`. Antes, o arquivo era guardado como limpo antes desse erro, e a execução quente dizia `ok`.

Reproduzir: `make study P=cache-late-errors`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| sem cache | (1, "main.modal:12:15: 'parse' can also give too_big: add arms for them, or end with `_: ...`") | (1, "main.modal:12:15: 'parse' can also give too_big: add arms for them, or end with `_: ...`") | ok |
| --cache, fria | (1, "main.modal:12:15: 'parse' can also give too_big: add arms for them, or end with `_: ...`") | (1, "main.modal:12:15: 'parse' can also give too_big: add arms for them, or end with `_: ...`") | ok |
| --cache, quente | (1, "main.modal:12:15: 'parse' can also give too_big: add arms for them, or end with `_: ...`") | (1, "main.modal:12:15: 'parse' can also give too_big: add arms for them, or end with `_: ...`") | ok |
| saída antes do erro tardio | (1, 1) | (1, 1) | ok |
| saída e diagnóstico com cache, tentativa 1 | True | True | ok |
| saída e diagnóstico com cache, tentativa 2 | True | True | ok |

<a id="cache-cards"></a>

## `cache-cards` (§2.1, §6 (etapas C e F: CACHE-02)): confirmada

Com `--cache`, a ficha de cada função de um arquivo pulado (o que ela faz, os erros que dá, o que escreve, guarda e devolve, e suas chamadas) fica no cache, uma por especialização. O limite do `build.modal`, um `if e` e um empréstimo são conferidos contra ela. Mudar um corpo de leitura para escrita, parada, erro novo ou guarda do parâmetro dá o mesmo erro, no mesmo lugar, de uma execução sem cache, com os outros arquivos pulados. Um valor do `build.modal` calculado por função de outro arquivo entra na chave.

Reproduzir: `make study P=cache-cards`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| primeira vez: igual a sem cache | True | True | ok |
| o programa está dentro do limite | 0 | 0 | ok |
| leitura vira escrita, por uma especialização: igual a sem cache | True | True | ok |
| leitura vira escrita, por uma especialização: é erro | 1 | 1 | ok |
| leitura vira escrita, por uma especialização: o erro | does not allow global: 'twice' |  error [build.modal:7:1]: the limit of 'net' does not allow global: 'twice', called by 'up' (a.modal), has it (a mutable module variable, wire.modal:27)    7 \| net := mine("net")      \| ^  1 error  | ok |
| leitura vira escrita, por uma especialização: os outros arquivos são pulados | True | True | ok |
| leitura vira escrita, por uma especialização, desfeito: igual a sem cache | True | True | ok |
| leitura vira escrita, por uma especialização, desfeito: compila | 0 | 0 | ok |
| pode parar, dentro de um ciclo de chamadas: igual a sem cache | True | True | ok |
| pode parar, dentro de um ciclo de chamadas: é erro | 1 | 1 | ok |
| pode parar, dentro de um ciclo de chamadas: o erro | does not allow stops: 'ping' |  error [build.modal:7:1]: the limit of 'net' does not allow stops: 'ping', called by 'up' (a.modal), has it (a panic can stop the program, through 'half', wire.modal:16)    7 \| net := mine("net")      \| ^  1 error  | ok |
| pode parar, dentro de um ciclo de chamadas: os outros arquivos são pulados | True | True | ok |
| pode parar, dentro de um ciclo de chamadas, desfeito: igual a sem cache | True | True | ok |
| pode parar, dentro de um ciclo de chamadas, desfeito: compila | 0 | 0 | ok |
| um erro a mais: igual a sem cache | True | True | ok |
| um erro a mais: é erro | 1 | 1 | ok |
| um erro a mais: o erro | 'take' can also give worse |  error [./a.modal:9:17]: 'take' can also give worse: add arms for them, or end with `_: ...`    9 \|     return if e { nil: k, w.bad: 1 }      \|                 ^  1 error  | ok |
| um erro a mais: os outros arquivos são pulados | True | True | ok |
| um erro a mais, desfeito: igual a sem cache | True | True | ok |
| um erro a mais, desfeito: compila | 0 | 0 | ok |
| passa a guardar o que recebe: igual a sem cache | True | True | ok |
| passa a guardar o que recebe: é erro | 1 | 1 | ok |
| passa a guardar o que recebe: o erro | keeps its parameter 's' in a module's variable |  error [./a.modal:5:19]: 'xs' is an array local to this function: its memory ends when the function returns, but 'look' keeps its parameter 's' in a module's variable, which outlives it. Give 'look' something declared after 'xs' (it ends with it), or memory that lives on (a copy, std's vec)    5 \|     return w.look(xs)      \|                   ^  error [build.modal:7:1]: the limit of 'net' does not allow global: 'look', called by 'lent' (a.modal), has it (a mutable module variable, wire.modal:24)    7 \| net := mine("net")      \| ^  2 errors  | ok |
| passa a guardar o que recebe: os outros arquivos são pulados | True | True | ok |
| passa a guardar o que recebe, desfeito: igual a sem cache | True | True | ok |
| passa a guardar o que recebe, desfeito: compila | 0 | 0 | ok |
| passa a alocar: igual a sem cache | True | True | ok |
| passa a alocar: é erro | 1 | 1 | ok |
| passa a alocar: o erro | does not allow allocates: 'look' |  error [build.modal:7:1]: the limit of 'net' does not allow allocates: 'look', called by 'lent' (a.modal), has it (takes the arena, through 'put', wire.modal:13)    7 \| net := mine("net")      \| ^  1 error  | ok |
| passa a alocar: os outros arquivos são pulados | True | True | ok |
| passa a alocar, desfeito: igual a sem cache | True | True | ok |
| passa a alocar, desfeito: compila | 0 | 0 | ok |
| uma função que o build.modal chama: igual a sem cache | True | True | ok |
| uma função que o build.modal chama: é erro | 1 | 1 | ok |
| uma função que o build.modal chama: o erro | does not allow error: 'take' |  error [build.modal:7:1]: the limit of 'net' does not allow error: 'take', called by 'read' (a.modal), has it (an error can come back, wire.modal:17)    7 \| net := mine("net")      \| ^  1 error  | ok |
| uma função que o build.modal chama: os outros arquivos são pulados | True | True | ok |
| uma função que o build.modal chama, desfeito: igual a sem cache | True | True | ok |
| uma função que o build.modal chama, desfeito: compila | 0 | 0 | ok |

<a id="cache-bodies"></a>

## `cache-bodies` (§5.3, §6 (etapa F: CACHE-03)): confirmada

No build nativo com `--cache`, o corpo de uma função cujo produto vale não é lido: sua ficha e seu código são repostos, e o checker não passa por ele (`--stats` conta os corpos checados e os repostos). Depois de editar um corpo, deslocar linhas ou mover a pasta, o executável, o mapa de traps, o status e os diagnósticos são iguais aos de um build sem cache. Um erro faz o programa ser compilado de novo com todos os corpos checados, e o cache fica como estava.

Reproduzir: `make study P=cache-bodies`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| frio: executável, traps, status e erros iguais | True | True | ok |
| frio: nenhum corpo reposto | 0 | 0 | ok |
| sem edição: executável, traps, status e erros iguais | True | True | ok |
| sem edição: só o main e o que não tem produto é checado | True | True | ok |
| main editado: executável, traps, status e erros iguais | True | True | ok |
| main editado: os mesmos corpos repostos | (3, 17) | (3, 17) | ok |
| leitura vira escrita, por uma especialização: executável, traps, status e erros iguais | True | True | ok |
| leitura vira escrita, por uma especialização: é erro | 1 | 1 | ok |
| leitura vira escrita, por uma especialização, desfeito: executável, traps, status e erros iguais | True | True | ok |
| leitura vira escrita, por uma especialização, desfeito: o cache não se perdeu | True | True | ok |
| pode parar, dentro de um ciclo de chamadas: executável, traps, status e erros iguais | True | True | ok |
| pode parar, dentro de um ciclo de chamadas: é erro | 1 | 1 | ok |
| pode parar, dentro de um ciclo de chamadas, desfeito: executável, traps, status e erros iguais | True | True | ok |
| pode parar, dentro de um ciclo de chamadas, desfeito: o cache não se perdeu | True | True | ok |
| um erro a mais: executável, traps, status e erros iguais | True | True | ok |
| um erro a mais: é erro | 1 | 1 | ok |
| um erro a mais, desfeito: executável, traps, status e erros iguais | True | True | ok |
| um erro a mais, desfeito: o cache não se perdeu | True | True | ok |
| passa a guardar o que recebe: executável, traps, status e erros iguais | True | True | ok |
| passa a guardar o que recebe: é erro | 1 | 1 | ok |
| passa a guardar o que recebe, desfeito: executável, traps, status e erros iguais | True | True | ok |
| passa a guardar o que recebe, desfeito: o cache não se perdeu | True | True | ok |
| passa a alocar: executável, traps, status e erros iguais | True | True | ok |
| passa a alocar: é erro | 1 | 1 | ok |
| passa a alocar, desfeito: executável, traps, status e erros iguais | True | True | ok |
| passa a alocar, desfeito: o cache não se perdeu | True | True | ok |
| uma função que o build.modal chama: executável, traps, status e erros iguais | True | True | ok |
| uma função que o build.modal chama: é erro | 1 | 1 | ok |
| uma função que o build.modal chama, desfeito: executável, traps, status e erros iguais | True | True | ok |
| uma função que o build.modal chama, desfeito: o cache não se perdeu | True | True | ok |
| linhas deslocadas: executável, traps, status e erros iguais | True | True | ok |
| MODAL_CACHE_VERIFY: fichas e código iguais aos feitos de novo | 0 | 0 | ok |
| pasta movida: executável, traps, status e erros iguais | True | True | ok |
| pasta movida: corpos repostos | 17 | 17 | ok |

<a id="cache-made"></a>

## `cache-made` (§5.3, §6 (etapa F: CACHE-04)): confirmada

No build nativo com `--cache`, uma função que usa uma struct feita por função de tipo (`vec([]u8)`) ou uma união sem nome, e uma função escrita por cláusulas, também são repostas. A struct é pedida de novo pela função de tipo e pelos tipos dados, e não pela ordem em que foi feita. Uma cláusula editada é juntada de novo com a seguinte. O executável, o mapa de traps e os erros são os de um build sem cache.

Reproduzir: `make study P=cache-made`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| frio: executável, traps, status e erros iguais | True | True | ok |
| frio: compila | 0 | 0 | ok |
| sem edição: executável, traps, status e erros iguais | True | True | ok |
| sem edição: só o main e o corpo que avisa são checados (checados, repostos) | (2, 40) | (2, 40) | ok |
| ordem dos imports trocada: as structs são feitas noutra ordem: executável, traps, status e erros iguais | True | True | ok |
| ordem dos imports trocada: as structs são feitas noutra ordem: compila, e há corpos repostos | True | True | ok |
| ordem dos imports trocada: as structs são feitas noutra ordem, desfeito: executável, traps, status e erros iguais | True | True | ok |
| campo novo na struct da função de tipo: executável, traps, status e erros iguais | True | True | ok |
| campo novo na struct da função de tipo: compila, e há corpos repostos | True | True | ok |
| campo novo na struct da função de tipo, desfeito: executável, traps, status e erros iguais | True | True | ok |
| outro tipo dado, antes dos outros: executável, traps, status e erros iguais | True | True | ok |
| outro tipo dado, antes dos outros: compila, e há corpos repostos | True | True | ok |
| outro tipo dado, antes dos outros, desfeito: executável, traps, status e erros iguais | True | True | ok |
| um lado a mais usado na união: executável, traps, status e erros iguais | True | True | ok |
| um lado a mais usado na união: compila, e há corpos repostos | True | True | ok |
| um lado a mais usado na união, desfeito: executável, traps, status e erros iguais | True | True | ok |
| primeira cláusula editada: executável, traps, status e erros iguais | True | True | ok |
| primeira cláusula editada: compila, e há corpos repostos | True | True | ok |
| primeira cláusula editada, desfeito: executável, traps, status e erros iguais | True | True | ok |
| última cláusula editada: executável, traps, status e erros iguais | True | True | ok |
| última cláusula editada: compila, e há corpos repostos | True | True | ok |
| última cláusula editada, desfeito: executável, traps, status e erros iguais | True | True | ok |
| cláusula do meio editada, feita por tamanho: executável, traps, status e erros iguais | True | True | ok |
| cláusula do meio editada, feita por tamanho: compila, e há corpos repostos | True | True | ok |
| cláusula do meio editada, feita por tamanho, desfeito: executável, traps, status e erros iguais | True | True | ok |
| cláusula nova no meio: executável, traps, status e erros iguais | True | True | ok |
| cláusula nova no meio: compila, e há corpos repostos | True | True | ok |
| cláusula nova no meio, desfeito: executável, traps, status e erros iguais | True | True | ok |
| um trap novo antes das cláusulas: os números mudam: executável, traps, status e erros iguais | True | True | ok |
| um trap novo antes das cláusulas: os números mudam: compila, e há corpos repostos | True | True | ok |
| um trap novo antes das cláusulas: os números mudam, desfeito: executável, traps, status e erros iguais | True | True | ok |
| MODAL_CACHE_VERIFY: fichas e código iguais aos feitos de novo | 0 | 0 | ok |

<a id="cache-literals"></a>

## `cache-literals` (§5.3, §6 (etapa F: CACHE-04)): confirmada

No build nativo com `--cache`, uma função com literais de função volta do cache com eles e com o que foi especializado para eles. O nome do literal é a função que o contém e a ordem dele nela. A função e o que foi feito para os literais dela voltam juntos; se uma parte não vale mais (o número de uma guarda mudou), o programa é compilado de novo com os corpos que têm literais lidos, e os outros repostos. Uma função de uma linha com literal é sempre lida. O executável, o mapa de traps e os erros são os de um build sem cache.

Reproduzir: `make study P=cache-literals`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| frio: executável, traps, status e erros iguais | True | True | ok |
| frio: compila | 0 | 0 | ok |
| sem edição: executável, traps, status e erros iguais | True | True | ok |
| sem edição: só o main e a função de uma linha são checados (checados, repostos) | (2, 9) | (2, 9) | ok |
| o corpo do literal: executável, traps, status e erros iguais | True | True | ok |
| o corpo do literal: compila | 0 | 0 | ok |
| o corpo do literal: corpos repostos | >= 5x | 5.0x | ok |
| o corpo do literal, desfeito: executável, traps, status e erros iguais | True | True | ok |
| um literal antes de outro: executável, traps, status e erros iguais | True | True | ok |
| um literal antes de outro: compila | 0 | 0 | ok |
| um literal antes de outro: corpos repostos | >= 1x | 1.0x | ok |
| um literal antes de outro, desfeito: executável, traps, status e erros iguais | True | True | ok |
| o que o literal captura: executável, traps, status e erros iguais | True | True | ok |
| o que o literal captura: compila | 0 | 0 | ok |
| o que o literal captura: corpos repostos | >= 5x | 5.0x | ok |
| o que o literal captura, desfeito: executável, traps, status e erros iguais | True | True | ok |
| um literal aninhado: executável, traps, status e erros iguais | True | True | ok |
| um literal aninhado: compila | 0 | 0 | ok |
| um literal aninhado: corpos repostos | >= 8x | 8.0x | ok |
| um literal aninhado, desfeito: executável, traps, status e erros iguais | True | True | ok |
| a função que recebe o literal: executável, traps, status e erros iguais | True | True | ok |
| a função que recebe o literal: compila | 0 | 0 | ok |
| a função que recebe o literal: corpos repostos | >= 0x | 0.0x | ok |
| a função que recebe o literal, desfeito: executável, traps, status e erros iguais | True | True | ok |
| as linhas deslocadas: executável, traps, status e erros iguais | True | True | ok |
| as linhas deslocadas: compila | 0 | 0 | ok |
| as linhas deslocadas: corpos repostos | >= 0x | 0.0x | ok |
| as linhas deslocadas, desfeito: executável, traps, status e erros iguais | True | True | ok |
| uma guarda nova antes das outras: executável, traps, status e erros iguais | True | True | ok |
| uma guarda nova antes das outras: compila | 0 | 0 | ok |
| uma guarda nova antes das outras: corpos repostos | >= 3x | 3.0x | ok |
| uma guarda nova antes das outras, desfeito: executável, traps, status e erros iguais | True | True | ok |
| só o main editado: executável, traps, status e erros iguais | True | True | ok |
| só o main editado: as funções com literais voltam (checados, repostos) | (2, 9) | (2, 9) | ok |
| MODAL_CACHE_VERIFY: fichas e código iguais aos feitos de novo | 0 | 0 | ok |

<a id="cache-traps"></a>

## `cache-traps` (§5.3, §6 (etapa F: CACHE-04)): confirmada

Uma função com mais de 64 guardas, reposta do cache, tem todas no mapa `.traps`.

Reproduzir: `make study P=cache-traps`

| Verificação | Esperado | Observado | |
|---|---|---|---|
| o programa tem mais de 64 guardas | True | True | ok |
| frio: executável e traps iguais | True | True | ok |
| quente: executável e traps iguais | True | True | ok |
| quente: a função foi reposta | 1 | 1 | ok |
