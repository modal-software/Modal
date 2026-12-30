# Cem vezes melhor, e se o shuttle muda o mercado

Status: 28/12/2026. Resposta às duas perguntas do dono: o que ainda pode melhorar o shuttle em 100 vezes, e se ele é a
arquitetura de compilador que vai revolucionar o mercado. O desenho está em [arquitetura.md](arquitetura.md); como funciona
por dentro e as comparações, em [vaivem.md](vaivem.md). O que saiu deste estudo e das ideias seguintes está em
[nova-arquitetura.md](nova-arquitetura.md).

O que é número daqui foi medido nesta máquina (Ryzen 3 3200G, 4 núcleos) com o protótipo de
[experiments/shuttle](../experiments/shuttle/README.md), que só tem o núcleo da linguagem. O que saiu está em
[hundred.txt](../experiments/shuttle/rivals/results/hundred.txt). O que veio de fora tem o link, e foi conferido na página
por uma segunda leitura feita para derrubar.

## 1. A resposta curta

**Cem vezes existe, mas não em tudo:**

| | Cem vezes? | Hoje | Até onde vai |
|---|---|---|---|
| Editar uma função num programa aberto | **sim, no protótipo**, quando o editor diz qual função mudou: 200 vezes com funções de uma linha, 55 com as de 34 | perto de 2 ms, relendo o arquivo | de **11 a 34 µs** a primeira, conforme o tamanho da função; de 1,6 a 16 µs em média, com tudo já na memória rápida |
| Compilar tudo, contra o gcc e o clang `-O2` | já tinha, no núcleo da linguagem | 114 e 174 vezes, medido em 25/12. Eles checam muito mais, e o código deles é melhor | contra o LuaJIT é só 1,8 vez |
| Compilar tudo, contra o shuttle de hoje | **não sei como** | 79 ms | estimo 2 vezes |
| O programa pronto, código comum | **não** | 1,4 vez mais lento que o `gcc -O2` | 1,3 com duas decisões novas. Pela saída em C, que já existe, o código passa a ser o do gcc, e o tempo de compilar também: uns 45 ms num programa pequeno, e segundos num de 54 mil funções |
| O programa pronto, laços sobre dados | não nesta máquina, mas é onde há mais | uma conta por vez | num núcleo, de 1 a 10 vezes além do que o `gcc -O3` acha sozinho, com os dados no cache; de 1 a 4, lendo da memória |

**Revolucionar o mercado: a arquitetura sozinha, não.** O único caso que achei em que o desenho interno pesou foi o LLVM, e
pelo que ele deixa os outros fazerem, não por compilar rápido. E as peças centrais do shuttle já existem no LuaJIT. O que ele
nos dá é um compilador pequeno, rápido e nosso. É uma boa base para um produto, e não o produto (§3).

### Palavras usadas aqui

| | |
|---|---|
| **tape**, **a forward**, **a backward** | a lista de instruções de uma função; escrevê-la lendo o texto; lê-la de trás para a frente escrevendo o código |
| **face** | nome, parâmetros e resultado de uma função |
| **operário** | uma thread do compilador |
| **perfil** | anotação feita rodando o programa uma vez: por onde ele passou, e quantas vezes |
| **faixa** | instrução que faz a mesma conta em 8, 16 ou 32 números de uma vez (AVX2) |
| **garfo** | o trecho do Modal em que dois ramos rodam ao mesmo tempo |
| **V0 a V6** | os passos para levar o shuttle à v3, em [arquitetura.md](arquitetura.md) §11 |

## 2. Onde estão as cem vezes

### 2.1 Compilar do zero: não sei como

Medi um programa que lê o mesmo texto **sem entender nada dele** ([floor.c](../experiments/shuttle/floor.c)):

| ms, um núcleo | `reached`, 3,4 MB | `k32`, 3,9 MB |
|---|---|---|
| abrir o arquivo | 0,11 | 0,13 |
| achar onde cada palavra começa e anotar | 1,20 | 1,77 |
| escrever tantos bytes quantos tem o código | 0,29 | 0,37 |
| **soma** | **1,6** | **2,3** |
| o shuttle | 79 | 67 |

Cem vezes seria 0,79 ms, metade do que esse programa leva, e ele não liga nomes, não confere tipos e não escolhe
instruções. Mesmo ele só é 49 e 30 vezes mais rápido. Com mais núcleos a conta melhora, mas a do shuttle também. O que dá
para fazer é menor:

| Opção | Ganho | De onde vem o número |
|---|---|---|
| compilar o compilador com um perfil (PGO do gcc) | de **1,2 a 1,3 vez**, sem mudar uma linha | medido, treinando com um arquivo e medindo no outro |
| ler as faces em paralelo: 11 dos 34 ms, com 4 operários, ainda são de um só | perto de 1,3 com 4 operários | estimado |
| ler as palavras em lanes | no máximo 1,3 | ler palavras é 15 dos 79 ms, e dos 67 em `k32`. Um leitor desses para Zig ficou [2,75 vezes mais rápido](https://validark.dev/posts/deus-lex-machina/), com AVX-512, que esta máquina não tem |
| fazer só o que é chamado | menos de 20%, e pode custar metade a mais | medido antes: [arquitetura.md](arquitetura.md) §4.3 |
| compilar na placa de vídeo | não agora | seria outro compilador, para uma placa. Uma [frente em GPU](https://theses.liacs.nl/pdf/2020-2021-VoetterRobin.pdf) lê 183 MB em 0,39 s, com uma RTX 3090 |
| guardar o programa pronto | **50 vezes**, se nada mudou | medido antes: 1,5 ms contra 80 |

Juntas, as três primeiras dariam perto de 2 vezes. E a linguagem inteira vai puxar para o outro lado.

### 2.2 Editar: aqui havia cem vezes

Dos 2,2 ms de uma edição em `reached`, só 0,08 eram refazer a função e acertar quem a chama. O resto era ler o arquivo de
novo e procurar o que mudou. Num programa que fica aberto, isso não é preciso. A opção `--edits` faz assim:

- quem edita diz qual função mudou e entrega o texto novo dela;
- o texto novo é um pedaço à parte, então ninguém mais muda de lugar;
- quem chama e quem copiou cada função são listas prontas, e não uma busca.

| até poder rodar, µs | uma edição só, fria | média de 20 mil seguidas | 99 de cada 100 | a pior |
|---|---|---|---|---|
| `reached`, funções de uma linha, entre 54 mil | **11** | 1,6 | 3,5 | 180 |
| `k32`, funções de 34 linhas, entre 4 mil | **34** | 16 | 19 | 194 |

**De onde vem o ganho, que em `reached` é de 200 vezes e em `k32` fica perto de 55:** no primeiro, 27 vezes são de não
reler nem procurar, e 7, de fazer o mesmo trabalho com menos. Depois das 20 mil edições, o programa deu a mesma resposta que o texto final compilado do zero, pelo protótipo e pela v3.

Os cuidados:

- As listas se montam uma vez, ao abrir, em 1 a 3 ms, que não estão na tabela.
- Só medi mudar um número dentro de um corpo. Mudar a face, criar ou apagar função não está feito.
- Uma função copiada por 20 mil ainda leva de 9 a 11 ms.
- **O protótipo não solta a versão antiga** da função. São uns 240 bytes por edição em `reached` e 1,4 KB em `k32`, e contra a
  nossa regra: na v3 precisa de uma linha escrita que a devolva.
- **Ninguém sente a diferença entre 2 ms e 11 µs.** A v3 já leva 0,7 ms, com a linguagem inteira.

### 2.3 O programa pronto: duas decisões novas, e nenhuma passada a mais

Tentei as duas que [vaivem.md](vaivem.md) §5.3 dizia caber na ideia. Couberam, na forward, e não custam tempo de compilar que
eu consiga medir (78,9 ms nos dois casos; 67,2 também):

- **`--again`**: `return f(...)` dentro da própria `f` vira «os parâmetros mudam e o corpo recomeça», sem sair e entrar.
- **`--select`**: `if c { x = v }`, com poucas contas, vira uma escolha sem desvio.

| ms, o processo inteiro | `fib` | `nest` | `calls` | `tiny` | `coll` | `array` | média |
|---|---|---|---|---|---|---|---|
| shuttle, como era | 176 | 52,8 | 184 | 212 | 96,3 | 9,3 | 1,00 |
| com as duas | 176 | 52,8 | 184 | 212 | **43,4** | **13,3** | 0,94 |
| a melhor em cada programa | 176 | 52,8 | 184 | 212 | 43,4 | 9,3 | **0,88** |
| `gcc -O2` | 74,3 | 54,9 | 211 | 210 | 51,3 | 5,3 | 0,73 |
| `clang -O2` | 134 | 45,1 | 207 | 79,4 | 39,9 | 5,0 | 0,62 |

`coll` ficou 2,2 vezes mais rápido e passou o `gcc -O2`. Com as duas ligadas, a distância média para o gcc cai de 1,4 para
1,3 vez. Mas `array` ficou **mais lento**, porque ali o processador já acertava o desvio. **A mesma decisão ganha num programa
e perde no outro, e pelo texto não dá para saber qual.** Quem sabe é um perfil. Escolhendo certo em cada programa, a distância
seria 1,2.

O teto aqui é baixo para todo mundo. Em 18 programas do SPEC, a diferença entre `-O2` e `-O3` do LLVM [não se distinguia do
ruído](https://people.cs.umass.edu/~emery/pubs/stabilizer-asplos13.pdf). E uma década de LLVM deu
[de 10 a 15%](https://zeux.io/2022/01/08/on-proebstings-law/) numa biblioteca real, com mais que o dobro do tempo de
compilar.

### 2.4 Laços sobre dados: onde estão os fatores grandes

Escrevi em C os mesmos laços de quatro jeitos ([lanes.c](../experiments/shuttle/lanes.c)). Quantas vezes mais rápido que uma
conta por vez:

| | `gcc -O3` sozinho | lanes escritas à mão | à mão, com 4 núcleos |
|---|---|---|---|
| contar bytes acima de um limite | 2,3 | **24** | de 28 a 38 |
| somar `u32` acima de um limite | 1,8 | 4,5 | de 7 a 10 |
| `y = a x + y` | 3,6 | 3,9 | de 6 a 9 |
| mandelbrot | 1,0 | **6,9** | de 12 a 18 |
| os três primeiros, com os dados fora do cache | 2,3; 1,7; 1,3 | 9,7; 2,3; 1,3 | até 17; 4,6; 1,6 |

Isso é o que a **máquina** dá, e não o que o shuttle faz: ele não tem lanes. Parte do ganho um bom compilador acha sem
ninguém dizer nada. O que sobra, de 1 a 10 vezes, pede que o programa **diga** que as voltas são independentes, o que combina
com a regra de nada implícito. Lendo da memória é de 1 a 4. A coluna de 4 núcleos varia de uma rodada para outra. O [ispc](https://ispc.github.io/perf.html), que faz isso, mediu de 3,6 a 8,5 vezes num núcleo,
contra um gcc antigo. Uma conta famosa chega a
[1.300 vezes do C simples ao melhor](https://www.microsoft.com/en-us/research/uploads/prod/2020/11/Leiserson-et-al-Theres-plenty-of-room-at-the-top.pdf),
mas é uma multiplicação de matrizes em 18 núcleos.

## 3. Vai revolucionar o mercado?

### 3.1 O desenho não é inédito

| Peça | Quem já faz |
|---|---|
| dobrar e achar repetidas ao escrever a tape | [LuaJIT](https://raw.githubusercontent.com/LuaJIT/LuaJIT/v2.1/src/lj_opt_fold.c) |
| ler a tape de trás para a frente, com registradores e código na mesma leitura | [LuaJIT](https://raw.githubusercontent.com/LuaJIT/LuaJIT/v2.1/src/lj_asm.c); a técnica também tem [texto próprio](https://mattkeeter.com/blog/2022-10-04-ssra) |
| gerar código muito rápido | [TPDE](https://arxiv.org/html/2505.22610): de 8 a 24 vezes mais rápido que o fundo do LLVM `-O0`. O [TCC](https://bellard.org/tcc/) já compilava 860 mil linhas por segundo num Pentium 4 |
| linguagem explícita que compila rápido | Zig, e a [Pomar](https://bbodi.github.io/pomarlang/), mostrada ao público em dezembro de 2026 |

O que não achei em ninguém: as duas leituras juntas **do texto ao executável, para programas inteiros**, com tipos e cópia de
funções na forward, laços pela linha `KEEP`, e os mesmos bytes com qualquer número de operários. Foram poucas buscas, então isso
não prova que não exista. E, no nosso próprio teste, a estrutura sozinha vale de 1,3 a 1,45 vez no tempo de compilar, e nada no programa pronto.

### 3.2 O que decidiu quando algo venceu

| Caso | O que pesou |
|---|---|
| [estudo com mais de 200 mil projetos](https://lmeyerov.github.io/projects/socioplt/papers/oopsla2013.pdf) | bibliotecas prontas, código que já existe, experiência da equipe. Velocidade de compilar nem está na lista. É de 2013 |
| [LLVM](https://aosabook.org/en/v1/llvm.html) | uma forma do meio completa, e ser feito de bibliotecas que outros usam |
| [TypeScript 7](https://devblogs.microsoft.com/TypeScript/announcing-TypeScript-7-0/) | de 8 a 12 vezes mais rápido **para quem já usava**, sem mudar a linguagem |
| [Turbo Pascal](https://en.wikipedia.org/wiki/Turbo_Pascal) | o melhor caso a nosso favor: uma passada, em memória. Mas também 50 dólares e o editor junto |
| [Rust](https://blog.rust-lang.org/2025/09/10/rust-compiler-performance-survey-2025-results) | cresceu com a compilação lenta; 45% dos que saíram a citam entre os motivos |
| [Mojo](https://itdaily.com/blogs/software/qualcomm-modular-mojo-3-9-billion/) | a empresa foi vendida por bilhões pelo que faz com chips de IA, e não por compilar rápido |

Dois sinais contra nós, que é melhor saber agora:

- O [Bun trocou o Zig pelo Rust](https://bun.com/blog/bun-in-rust) em 2026, por erros de memória na limpeza feita à mão. A
  nossa regra de memória explícita precisa vir com a checagem que pega esses erros. A posse da v2 e da v3 é a resposta, e
  §13 de [arquitetura.md](arquitetura.md) mostra furos nela.
- **Compilar mais rápido quase não acelera um agente de IA** em tarefas pequenas: num teste, compilar era
  [0,5% do tempo](https://jackpal.github.io/2026/12/12/Advent_of_Code_2026_with_Coding_Agents.html). E uma linguagem nova
  sofre por não ter exemplos: num estudo com modelos mais antigos, [menos de um
  em dez](https://arxiv.org/html/2606.16827v1) programas saía certo. Com documentação e o compilador respondendo, outro foi
  [de 45 a 82%](https://arxiv.org/html/2602.06976).

### 3.3 Então, o que ele é

Uma boa base técnica: código no nível do `gcc -O1` com duas leituras, e pequeno. É uma vantagem para **nós**, que podemos
manter e mudar tudo. Para o mercado, vira vantagem só se permitir algo que os outros não fazem.

## 4. Onde eu apostaria

Nenhuma destas é uma revolução garantida. São as que sobraram depois de tentar derrubar todas:

| | O que seria | O que já sei | O que falta saber |
|---|---|---|---|
| **1. Laço paralelo escrito** | uma forma de dizer «estas voltas não dependem uma da outra», que vira lanes e núcleos. A checagem dos garfos já sabe parte disso | num núcleo, de 1 a 10 vezes além do `gcc -O3` com os dados no cache, e de 1 a 4 lendo da memória (§2.4) | a forma escrita, que é decisão sua; a backward gerar AVX2; e a checagem provar os casos comuns |
| **2. Programa sempre aberto** | editar e ver o resultado no programa que está rodando, por função | o protótipo leva de 11 a 34 µs, e a v3, 0,7 ms | o que fazer quando muda a face ou um dado, e soltar a versão antiga |
| **3. Perfil a pedido** | rodar uma vez, gravar num arquivo que você lê, e a forward usar isso para escolher entre desvio e conta | a escolha certa leva a distância do `gcc -O2` de 1,3 para 1,2 | se em programas de verdade rende mais que isso |
| **4. O Tear para os outros** | uma biblioteca pequena que recebe a tape e devolve código, para bancos de dados, jogos e outras linguagens. É o seu «nosso LLVM» | é o caminho pelo qual o LLVM venceu, e o motor já é separado | uma porta estável, arm64, números quebrados. O TPDE e o Cranelift já estão nesse lugar |

**Duas ideias que eu tinha e caíram na revisão:**

- **Tentar versões e medir, na entrega.** Com 4 opções e 8 programas ([tune.py](../experiments/shuttle/tune.py)), ganha 10% na
  média, mas quase tudo é um programa só, `coll`, e por causa de uma otimização que faltava. Com as 162 opções do gcc, um estudo
  achou [1,26 vez sobre o `-O3`](https://arxiv.org/html/2612.17810), com quase duas horas por programa. Um perfil responde a
  mesma pergunta com uma rodada.
- **Testar os testes**, trocando uma conta de cada vez para ver se algum teste percebe. Parecia o lugar certo para uma troca de
  1,6 µs, mas ferramentas de hoje já [põem todas as trocas no código e compilam uma vez
  só](https://stryker-mutator.io/blog/announcing-stryker-4-mutation-switching/).

**A ordem que proponho.** V0 a V2 continuam na frente, porque sem a linguagem inteira nada disto é produto. A prova da 1 cabe
no protótipo antes disso, e é ela que diz se há um fator grande que seja nosso. A 4 só com arm64 pronto.

**O que me faria desistir da 1:** a prova render menos de 2 vezes sobre o `gcc -O3` em laços comuns, ou a checagem não
conseguir provar os casos comuns sem mais anotação.

## 5. À espera do dono

| | Pergunta | O que proponho |
|---|---|---|
| 1 | Faço a prova do laço paralelo no protótipo? | sim. A forma escrita fica provisória até você escolher |
| 2 | `--again` e `--select` entram no desenho? | `--again` sim, a v3 já faz algo parecido. `--select` só com perfil, porque às vezes perde |
| 3 | A edição por função vira a do processo aberto da v3? | sim, depois de V2, com a versão antiga solta por uma linha escrita |

## 6. O que não sei

- **O tempo com a linguagem inteira.** Tudo aqui é do núcleo. Ele vai subir.
- **O TCC.** Não está instalado aqui, e é o rival mais parecido (o Go está medido em [vaivem.md](vaivem.md) §5.1). Até medi-lo, não dá para dizer que somos o mais rápido.
- **Programas de verdade.** São oito programas pequenos e dois textos gerados por script.
- **Se o resto do trabalho de uma linguagem** (bibliotecas, C por perto, mensagens, editor) cabe numa equipe pequena.
  O [Zig](https://ziglang.org/news/2025-financials/) viveu em 2024 com 670 mil dólares de doações.
- **Se há outro erro no protótipo.** Duas revisões acharam **onze erros** que o teste aleatório não via, a maioria conta
  errada sem aviso, e quase todos sem opção nenhuma ligada (§6.1). Estão corrigidos, e o teste mudou. Depois: 699 programas e
  4.170 edições iguais à v3, e 468 textos deixados por 40 edições. Um ficou sem comparar, porque a v3 passou do tempo. As
  correções custam uns 3% do tempo de compilar.

### 6.1 O que as revisões acharam

Cada um tem um programa pequeno em [regress](../experiments/shuttle/regress).

| Programa | O que dava errado |
|---|---|
| `narrow_shift` | **conta errada**: uma soma de `u8` ou `u16` que passou do tipo, dividida por potência de dois |
| `bool_copied` | **conta errada**: copiar uma função curta que devolve `a and b` estragava uma variável de quem chama |
| `way_out_saved` | **conta errada**: uma saída logo no começo, com muitos valores, usava um registrador de quem chamou sem guardar |
| `way_out_frame` | **o programa caía**: o mesmo caso, com mais valores, escrevia por cima do endereço de volta |
| `module_array` | **conta errada**: ler de novo um array do módulo depois de escrever nele dava o valor antigo. A v3 recusa essa escrita |
| `range_below_zero`, `big_numbers`, `below_zero`, `too_big` | números escritos abaixo de zero ou perto de 64 bits: laço que não rodava, ou número impresso errado; e `true` e `false` eram recusados |
| `swap_in_frame` | **conta errada**, só com `--again`: parâmetros trocados de lugar, quando estão na pilha |

**A lição vale mais que os erros.** O teste aleatório tinha passado em mais de 30 mil programas porque nunca escrevia essas
formas. Agora escreve: no protótipo de antes das últimas correções, 27 de 40 programas saem errados. Para V1, o teste precisa
gerar cada forma que a gramática permite, e não só as que eu lembrei.

## 7. Para repetir

O que saiu está em [hundred.txt](../experiments/shuttle/rivals/results/hundred.txt).

```bash
gcc -O2 -std=gnu2x -pthread experiments/shuttle/shuttle.c -o shuttle
```

```bash
mkdir -p /tmp/big && python3 experiments/shuttle/gen.py /tmp/big && ./shuttle --stats --edits=20000 /tmp/big/reached.modal
```

```bash
gcc -O2 experiments/shuttle/floor.c -o floor && ./floor /tmp/big/reached.modal 1081344
```

```bash
gcc -O2 -std=gnu2x -pthread -ffp-contract=off experiments/shuttle/lanes.c -o lanes && ./lanes
```

```bash
python3 experiments/shuttle/options.py ./shuttle && python3 experiments/shuttle/tune.py ./shuttle
```

O compilador feito com um perfil do outro arquivo:

```bash
gcc -O2 -std=gnu2x -pthread -fprofile-generate experiments/shuttle/shuttle.c -o tuned && ./tuned /tmp/big/k32.modal && gcc -O2 -std=gnu2x -pthread -fprofile-use -fprofile-partial-training experiments/shuttle/shuttle.c -o tuned && ./tuned --stats /tmp/big/reached.modal
```
