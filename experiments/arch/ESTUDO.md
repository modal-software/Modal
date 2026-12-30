# A arquitetura do Tear e do Modal

> **Substituído em 25/12/2026 por [docs/arquitetura.md](../../docs/arquitetura.md).** Fica aqui pelos detalhes que
> continuam valendo: quando um programa guardado ainda serve (§4.2), melhora de outro processo (§4.4), peça estrangeira
> (§5.3) e regiões (§6). Os vereditos de §7 sobre os itens 1 a 4 do plano mudaram.

Status: 24/12/2026. **Proposta.** Ela junta os estudos da v3 com o plano do dono de 24/12 (seis fases, da arena às
traps) numa arquitetura só. Nada aqui mudou `src/`: os números são de protótipos, em
[experiments/arch](README.md), e se repetem com os comandos de lá. O estado da v3 e as decisões do
dono estão em [v3.md](../../docs/v3.md); onde os dois disserem coisas diferentes, vale [v3.md](../../docs/v3.md).

As medidas são de um Ryzen 3 3200G, 4 núcleos. `reached` é um arquivo gerado de 3,4 MB e 54 mil funções de uma linha.
`K32` tem 9 mil funções de 32 variáveis.

## 1. A ideia

> **O Tear faz peças. Uma peça é o código de máquina de uma função, feito uma vez, por um operário, sem saber nada das
> outras. O que ela não sabe fica como lacuna. Quem preenche a lacuna, e quando, é a única diferença entre rodar,
> guardar, entregar, editar e melhorar um programa que já está rodando.**

LLVM, ligador, JIT, cache e recarga ao vivo costumam ser cinco máquinas. Aqui são cinco momentos da mesma tabela:

| Quando a lacuna é preenchida | Quem escreve | Onde ficam os bytes | O que é | Estado |
|---|---|---|---|---|
| antes de rodar | o compilador | memória | `--run` | existe |
| antes de rodar | o compilador | arquivo, com lugares fixos | **programa guardado**: roda de novo sem compilar | protótipo: `reached` em 1,5 ms, contra 132 a 166 |
| antes de rodar | o compilador | ELF ou Mach-O | o executável entregue | falta |
| entre duas execuções | o compilador aberto | a mesma memória | edição | existe para as chamadas: código pronto em 0,7 ms, resposta inteira em 5,4 a 5,6 |
| **com o programa rodando** | o compilador aberto, **de outro processo** | a mesma memória, que o programa só lê | **melhora ao vivo** | protótipo: chega ao tempo da versão rápida, sem contador no código |

Do plano, essa ideia absorve o cache, o remendo de chamadas, os stencils e o mapa duplo. As outras partes dele
(registradores, dobra de contas, modos de memória) são sobre **o que vai dentro da peça**, e estão em §5 e §6.

**Quatro respostas medidas**, que decidiram o desenho:

1. **O maior ganho que falta no código gerado está na chamada.** Manter valores em seis registradores através dela e
   passar argumentos em registradores roda de 1,2 a 2,7 vezes mais rápido que a v3 de hoje, num modelo em C (§5.1).
2. **Guardar o programa pronto funciona, e sem relocação.** Basta que ele more sempre no mesmo endereço (§4.2).
3. **O programa não precisa se remendar.** Outro processo troca a chamada com uma escrita de 4 bytes, e o programa
   continua sem poder escrever código (§4.4).
4. **A metade de máquina da v3 já é uma biblioteca.** Outra linguagem, com 113 linhas, roda nela sem nada do Modal (§3).

## 2. A estrutura

### 2.1 Três partes

Os nomes e o desenho são do estudo da travessia ([v3.md](../../docs/v3.md) §16, e mais completo em `docs/v3.md` §3 da branch
`claude/v3-travessia`). O compilador clássico corta o programa pela forma (fonte, meio, máquina), e em cada corte todas
as funções esperam por todas. Aqui o corte é pelo **alcance do saber**:

```
 URDIDURA                    TRAMA: uma obra por corpo              ARREMATE            DESTINO
 texto → árvore → faces ───┬ checar → rebaixar → código ┐                          ┌─ memória
        (seladas por nome) ├ checar → rebaixar → código ┼→ números → lugares → ────┼─ arquivo guardado
                           └ checar → rebaixar → código ┘        lacunas           ├─ executável
                                        │                                          └─ programa rodando
                                        └── uma peça: bytes + lacunas
```

| Parte | O que tem | Quem escreve | Quem lê |
|---|---|---|---|
| **Urdidura** (`warp`) | a face de cada declaração: assinatura, campos, valor de uma constante | a leitura e as declarações | todos. O que foi selado não muda |
| **Trama** (`weave`) | um corpo, do texto à peça | um operário | só ele |
| **Arremate** (`finish`) | o que só o conjunto sabe: números, lugares, lacunas | um passo curto, no fim | o destino |

**O dono respondeu em 24/12 que a travessia (checar, rebaixar e gerar num fôlego só) ainda não entra no código.** A
resposta está escrita na branch `claude/v3-travessia`; o [v3.md](../../docs/v3.md) desta ainda mostra a pergunta em aberto. Esta
arquitetura não depende da travessia. Precisa só de que o código saia em peças com lacunas, e a v3 já faz isso para as
chamadas. Se a travessia voltar, ela muda a ordem em que as peças ficam prontas, e nada do que está em §3 a §6.

### 2.2 A lacuna

```c
typedef struct { uint32_t at, kind, k; int32_t past; } Hole; // where in the code, which kind, whose, how far into it
typedef struct { const uint8_t *code; Hole *holes; uint32_t size, nholes, frame; } MirPiece;
```

Cada tipo de lacuna é uma linha de `defs/hole.def`, como cada instrução é uma linha de `mir.def`. À proposta que já
existia, com uma coluna por processador, este documento acrescenta a última: **pode ser trocada com o programa
rodando?**

```c
//    name   who answers  x86-64  arm64        when
HOLE( call,  PLACE,       REL32,  BRANCH26,    LIVE   ) // aligned: one store changes it
HOLE( tail,  PLACE,       REL32,  BRANCH26,    LIVE   )
HOLE( text,  PLACE,       ABS64,  PAGE21_LO12, BEFORE )
HOLE( var,   PLACE,       ABS64,  PAGE21_LO12, BEFORE )
HOLE( msg,   NUMBER,      IMM32,  MOVZ_MOVK,   BEFORE )
HOLE( value, COMPTIME,    IMM64,  MOVZ_MOVK,   BEFORE )
HOLE( help,  HOST,        ABS64,  PAGE21_LO12, BEFORE ) // something the language does at run time (3.2)
HOLE( run,   HOST,        ABS64,  PAGE21_LO12, BEFORE ) // what those helps know of the program
HOLE( limit, PLACE,       ABS64,  PAGE21_LO12, BEFORE ) // the end of the memory for frames
```

As três últimas são novas. Hoje esses endereços vão direto no código, porque ele só roda dentro do compilador que o fez.
Um executável não se preenche sem elas. A lacuna `stack`, o número da mensagem de pilha cheia, uma por função, pode
sumir: quem escreve a mensagem já acha a função pelo endereço. São três em cada dez.

### 2.3 As leis

As quatro primeiras vêm do estudo da travessia. As três últimas são novas, e saem do plano.

| | Lei | O que proíbe | Como se cobra |
|---|---|---|---|
| 1 | Cada pergunta se faz uma vez | uma etapa perguntar de novo o que a anterior achou | contar as perguntas por função |
| 2 | A demanda escolhe os corpos, e o texto escolhe a ordem | gerar o que `main` não alcança | contar os corpos |
| 3 | Forma intermediária não se guarda, fora a oferta (§4.3) | a MIR do programa inteiro na memória | pico de memória |
| 4 | Número e lugar só existem no arremate | um corpo perguntar «qual é o meu número?» | os mesmos bytes com qualquer número de operários e ordem sorteada |
| **5** | **Quem roda não escreve código.** O programa vê o código dele para ler e executar, sempre | um programa que se remenda; página que se escreve e se executa | o programa roda com `PR_SET_MDWE`, e a segunda vista de escrita é recusada |
| **6** | **O que melhora nunca é necessário.** A primeira versão é completa e certa | um programa que precise do compilador, de perfil ou de permissão para rodar | rodar com o `perf` bloqueado e sem compilador aberto: a mesma saída |
| **7** | **Nada aparece sozinho.** Arquivo, limpeza, coleta e troca de código têm uma opção ou uma linha escrita | cache que surge ao lado do fonte; coleta que começa sozinha | rodar e comparar a pasta e a memória |

As leis 5 e 6 deixam a decisão 13 («nenhum compilador dentro do programa entregue») valer também com melhora ao vivo. A
7 é a decisão 11 estendida a arquivos.

## 3. O Tear como biblioteca

### 3.1 As camadas

O Tear de hoje é o motor de obras (`src/tear`, sem nada do Modal). A proposta é que ele passe a ter também a metade de
máquina:

| Camada | O que faz | Onde está | O que falta |
|---|---|---|---|
| **motor** | obras, operários, ordem, união | `src/tear` | nada |
| **forma** | a MIR: 60 instruções, uma linha cada | `mir/mir.c`, `fold.c`, `ssa.c`, `defs/mir.def` | separar as instruções da máquina das do Modal (§3.2) |
| **peça** | registradores e código | `mir/regs.c`, `x64.c` | a convenção de chamada (§5.1); arm64 |
| **arremate** | números, lugares, lacunas, destinos | `mir/cut.c`, e o fim de `mir/lower.c` | a tabela de lacunas; destino em arquivo |
| **reservas** | interpretador, C, stencil | `mir/vm.c`, `emit_c.c`, `stencil.c` | o stencil como rede e o interpretador em cauda ([v3.md](../../docs/v3.md) §15.6) |

O Modal fica como hóspede: `syntax/`, `sema/` e `mir/lower.c`, que transforma a árvore em MIR.

**A separação já existe no código.** Fora `lower.c` e o cabeçalho dele, nenhum arquivo de `mir/` usa a árvore ou a
checagem: só `base/` (regiões, blocos, saída, cronômetro) e `src/tear`. A prova é [lang.c](lang.c),
uma linguagem de listas com 113 linhas. Ela se liga a 15 arquivos `.c` (9.022 linhas, com os cabeçalhos deles e
`mir.def`), roda `fib(35)` em 52 ms com a compilação dentro, e o mesmo programa sai também pelo C.

### 3.2 A fronteira

Das 60 instruções, 21 têm uma ajuda em `cut.c`, e quase todas são do que o Modal faz ao rodar: escrever um número,
guardar um erro, parar com mensagem. Uma segunda linguagem não quer essas, e quer outras. Elas viram uma **tabela do
hóspede**, uma linha por ajuda:

```c
typedef struct              // something the language does at run time and the machine does not
{
    const char *name;       // "wr_uint"
    void (*fn)(void);       // called from the code; its address is a hole, never written by hand
    uint8_t args, gives;    // how many values go in, and whether one comes out
    uint8_t leaves;         // which registers are as they were when it comes back
} TearHelp;

int tear_make(TearMaker *, const MirFunc *, TearPiece *);        // one function, alone, by any worker
int tear_finish(TearBook *, const TearPiece *, uint32_t, TearTo); // numbers, places, holes, into a destination
int tear_again(TearBook *, uint32_t fn, const TearPiece *);      // one piece changed: only the holes that point to it
```

É um esboço, para mostrar o tamanho da porta: três verbos e duas tabelas. `cut.c` já faz o trabalho dos três, mas junto:
`mir_cut_run` gera, arremata e roda, e `mir_cut_again` gera de novo antes de trocar. Separar isso é parte de T1. O
esboço ainda não cobre as três ajudas de argumentos variáveis (`trap_str`, `hold_str`, `sys`).

### 3.3 No que ele é diferente do LLVM

| | LLVM | Tear |
|---|---|---|
| A unidade | o módulo | a função: uma peça e suas lacunas |
| Otimizar o programa inteiro | passes sobre o módulo | tecer de novo os corpos que ganham (§4.3) |
| O resultado | um objeto, que um ligador junta | o programa no lugar. O arremate é o ligador |
| Depois de pronto | não se mexe | cada peça continua trocável, e quem aponta para ela é conhecido |
| Paralelismo | por módulo | por função, com os mesmos bytes em qualquer ordem |
| O que ele não tem | | dezenas de alvos, vetorização, os anos de prova. **Não é substituto do LLVM para código máximo**: nos laços, a v3 fica entre 1,1 e 1,5 vez o `gcc -O1` |

## 4. Os destinos

### 4.1 Memória selada

Hoje `--run` escreve o código e muda a página para executável. O estudo de 24/12 ([v3.md](../../docs/v3.md) §15) já propôs o que o
plano pede na fase 1, e um passo mais forte: **o mapa duplo entre dois processos**. O código mora num `memfd`; o
compilador tem a vista de escrita; o programa, em outro processo, só tem a de leitura e execução; o arquivo é selado.

Conferido em [outside.c](outside.c): o filho não consegue abrir uma segunda vista de escrita, nem
tornar executável uma página gravável.

Duas partes da fase 1 do plano ficam de fora, por conta:

- **Alinhar cada função a 64 bytes.** A v3 já alinha a 16. Passar a 64 gasta mais 24 bytes por função, em média. Uma
  função tem 303 bytes nos testes e uns 96 em `reached`: 8% e 25% a mais de código. O que precisa de alinhamento é só o
  campo da chamada (§4.4), a 1,5 byte cada.
- **Reservar 4 GB com `PROT_NONE` em volta** para tirar o teste de índice. Só vale para índice de 32 bits, e os do Modal
  são de 64. Onde vale (num array de `u32` são 16 GB), o ganho medido foi de 0,38 para 0,33 ns por acesso, e só com o
  laço alinhado.

### 4.2 Arquivo: o programa guardado

É o item 4 do plano, e o de maior ganho. O protótipo ([kept.patch](kept.patch)) grava código, dados
e tabelas num arquivo, e uma segunda execução só o mapeia:

| | Compilar e rodar | Rodar o guardado |
|---|---|---|
| `hello` | 0,38 ms | 0,22 (um programa C vazio: 0,17 a 0,21) |
| `reached` | 132 a 166 ms | **1,5 ms**, dos quais 1,25 é o próprio programa |

**Uma mudança no desenho: lugar fixo no lugar da tabela de relocações.** O programa é mapeado sempre no mesmo endereço,
acima de 4 GB, com `MAP_FIXED_NOREPLACE`. Assim não há o que relocar, e as páginas continuam limpas e divididas entre
processos. A tabela seria difícil: o gerador soma deslocamentos a um endereço antes de escrevê-lo, então o que está no
código nem sempre é o endereço. Se o lugar estiver ocupado, compila-se. O preço é que o endereço do código deixa de ser
sorteado; para o entregue, isso é escolha do dono (§9).

**Não é «0,0 ms».** Criar um processo custa 0,17 a 0,21 ms, e o guardado soma cerca de 0,03.

**O que ele precisa conferir antes de usar o arquivo:**

| | Por quê |
|---|---|
| o compilador que o fez | o código chama ajudas dele, pelo endereço |
| cada arquivo lido, e **cada caminho tentado que não existia** | um módulo novo, criado num caminho procurado antes, muda o programa |
| opções e ambiente que mudam o resultado, e o processador | |
| primeiro tamanho e data; em dúvida, o nome do conteúdo | perguntar por 1 arquivo custa 3 µs; por 100, 47; ler e dar nome a 3,4 MB, 1,1 ms |

**O que o protótipo mostrou que falta:** um programa que imprime **durante a compilação** não imprime de novo quando sai
do arquivo. Foram 3 dos 211 comparados; em 207, saída, mensagens e status são iguais. O arquivo tem de levar essa saída.

**Pela lei 7, o arquivo só nasce de um pedido.** Sugestão: `--keep ARQ` grava e `modal ARQ` roda. O `.modal.cache` que
surge ao lado do fonte fica de fora, a não ser que o dono queira. O arquivo é código: quem o roda confia nele como num
executável.

**Guardar e entregar são o mesmo passo.** Um executável é o programa guardado com um cabeçalho ELF e com as ajudas
dentro. Fazer o primeiro paga quase todo o segundo.

### 4.3 Entrega: a segunda volta

Otimizar com o programa inteiro é tecer de novo, com uma urdidura mais rica, só os corpos que ganham com isso. É desenho
do estudo da travessia, e fica como está: uma volta para rodar e editar, duas para entregar. A **oferta** é a MIR de uma
função curta que não chama ninguém, guardada para que outra a copie. Nos testes, 37% das chamadas vão para funções
assim, e copiar todas não aumenta o programa.

### 4.4 Programa rodando: a melhora ao vivo

É o item 2 do plano, «zero contadores de software», com outro autor da escrita. No plano, a chamada se sobrescreve por
dentro do programa. Isso exige página gravável e executável, ou uma segunda vista de escrita ao alcance do programa.
**Quem tem a vista de escrita já é o compilador aberto, e ele está em outro processo.** Então:

1. O programa roda, completo, com o código da primeira volta.
2. O compilador tira amostras do processo filho com `perf_event_open`. O contador é do processador: nenhum `if`, nenhuma
   instrução a mais no código.
3. Ele sabe que função mora em cada endereço. A que aparece muito ganha a segunda volta, num núcleo livre.
4. A peça nova vai para o fim do arquivo, e cada lacuna `call` que apontava para a velha recebe o endereço novo: uma
   escrita alinhada de 4 bytes. A tabela com o lugar de cada função, que a mensagem de pilha cheia e o `out` do programa
   consultam, hoje é memória do filho. Ela passa para a parte que os dois veem, e ganha a peça nova.

| Medido em [outside.c](outside.c) | |
|---|---|
| a versão lenta, a rápida | 825 a 847 ms, e 415 a 424 |
| **começando na lenta, melhorada de fora** | **412 a 421 ms**; a troca entrou de 3 a 19 ms depois do começo |
| só as amostras, 4.000 por segundo | some no ruído |
| trocar o destino enquanto o programa passa por ele | 134 milhões de trocas, 545 milhões de voltas, nenhuma errada |
| o mesmo com o campo entre duas linhas do cache | **o programa morre em menos de um segundo** |

A última linha dá a regra: **o campo de toda chamada fica alinhado a 4 bytes.** Hoje nada garante isso. Custa 1,5 byte
por chamada, perto de 0,75% do código (conta, não medida).

**Mudou também o que se escreve.** O plano põe o código embutido no lugar da chamada, com espaço reservado em `NOP`.
Aqui se troca só o destino: a função que chama é tecida de novo, com o corpo já copiado dentro, e quem muda é a chamada
a ela. Não há espaço reservado, nem instrução escrita pela metade.

**Os limites:**

- **Um laço que não chama ninguém não é trocado no meio.** Quem está dentro da versão velha termina nela.
- **O código velho fica até o programa acabar.** Ninguém sabe se há alguém dentro dele. Endereços de função guardados em
  variáveis também continuam nele.
- **A versão nova não pode mudar o formato dos dados**, porque os da velha já estão na memória.
- **Processador.** O manual da AMD permite trocar um desvio com uma escrita alinhada. O da Intel pede sincronização
  entre núcleos, que de fora não se faz; a HotSpot conta com a mesma escrita alinhada nos dois. Medi só no Ryzen. No
  arm64, a regra permite trocar `B` e `BL`.
- **Permissão.** Contêineres e algumas distribuições bloqueiam o `perf`. Pela lei 6, nada muda além da velocidade.
- **É só do compilador aberto.** O programa entregue não tem nada disto. O que se aprendeu pode virar um arquivo pedido
  por opção e lido pela entrega como qualquer entrada, como o refluxo da Maré, no estudo das [estratégias de
  compilação](https://claude.ai/artifact/T3sNHgiwqionKrpYzcrix4): mesma entrada, mesmos bytes.

**Os stubs preguiçosos ficam de fora.** Eles serviriam para não gerar o que não roda. Como só se gera o que `main`
alcança, em 208 programas de teste 99,7% das funções geradas rodam. São programas pequenos; num grande, vale medir de
novo com `MODAL3_RAN=1`.

## 5. O que vai dentro da peça

### 5.1 Registradores: o que falta é a chamada

O item 1 e a fase 4 do plano pedem vida dos valores que enxergue laços, junção de registradores e valores de laço
presos. **A maior parte já existe** em `mir/regs.c`, sem repetir até estabilizar: uso em laço pesa 8 vezes por nível, o
resultado herda o registrador do operando que morre ali (a junção do plano, em `give_one`), e um laço sem chamada fica
entre 1,1 e 1,5 vez o `gcc -O1`.

O que falta está numa linha: `[MIR_call] = LEAVES_NONE`. **Nenhum valor passa por uma chamada num registrador**, e os
argumentos vão pela memória. Um modelo em C separou as duas coisas ([calls.sh](calls.sh)):

| ms | v3 hoje | modelo de hoje: args na memória, nenhum fica | args na memória, 6 ficam | args em registradores, nenhum fica | **args em registradores, 6 ficam** | args em registradores, nenhum fica, e quem chama lê o que a chamada estraga |
|---|---|---|---|---|---|---|
| `calls` | 557 | 721 | 388 | 559 | **207** | 207 |
| `nest` | 161 | 173 | 115 | 126 | **93** | 85 |
| `fib(38)` | 217 | 278 | 224 | 176 | **174** | 176 |

Dentro do modelo, as duas mudanças juntas valem 3,5, 1,9 e 1,6 vez. Sobre a v3 de hoje, 2,7, 1,7 e 1,2.

**A convenção proposta:**

- **Seis registradores atravessam a chamada:** `rbx`, `rbp`, `r12` a `r15`. No arm64 são dez, `x19` a `x28`. São os do
  plano, e os mesmos que o C preserva: chamar C não custa nada a mais.
- **Quem os usa os salva**, e só os que usa. O plano de registradores fica pronto antes do código, então o prólogo sai
  exato. O TPDE reserva espaço para todos, e atribui a isso a maior parte dos 43% de código a mais que o do LLVM `-O0`.
- **Ficam para valores que atravessam chamadas**, os de laço primeiro, pelo peso que já existe.
- **Os primeiros argumentos vão em registradores.** O resultado já volta em um.
- **Quem chama não lê o que a chamada estraga.** No lugar dos seis, isso ganha 9% em `nest` e nada nos outros; os dois
  juntos não foram medidos. Em troca, o código de uma função dependeria do corpo de outra, contra a decisão 13.

**O que a mudança toca**, visto no código:

| | Por quê |
|---|---|
| **o teste de pilha cheia** | é o mais sério. Hoje ele olha só os quadros, e a pilha do processador tem 4 vezes o tamanho deles. Com registradores salvos nela, e quadros menores, **ela acaba antes, e o programa morre sem mensagem**. O teste tem de olhar as duas, ou os registradores se salvam no quadro, e nenhum quadro fica menor que os 16 bytes de hoje. Proponho o quadro |
| a parada guardada (`callg`, `callf`) | volta por um salto, e hoje só restaura a pilha |
| o argumento (`arg`) | serve também às ajudas que leem do quadro (`trap_str`, `hold_str`, `sys`), e ao `out` do programa, que é chamado por C |
| o desvio de cauda | os registradores salvos voltam antes dele |
| o teste que põe lixo nos registradores | poupa os seis na chamada, e os argumentos na entrada |

É um modelo: o `gcc` fez o papel da v3. O número de verdade sai com a mudança feita (passo T2).

### 5.2 Contas com números e a leitura

| Do plano | Medido | Veredito |
|---|---|---|
| dobrar contas ao ler | 4,2% das 1.841 contas do repositório só têm números; em `reached`, nenhuma de 109.080 | **fica onde está**, no rebaixamento, que já dobra ao construir. Na leitura quebraria «a árvore fica como foi lida» |
| ler de 8 em 8 bytes (SWAR) | nada em `reached`, onde os tokens são 3,5% do tempo; em texto como o da std, os tokens saem 11% mais rápido | **fora** |
| fita plana | a MIR já é um vetor de instruções de 24 bytes | **feito** |
| um vetor por campo (SoA) | não medi | em aberto |
| assinatura de 64 bits para tipos e especializações | | **entra, como nome** (abaixo) |

O que rende na leitura é **não ler de novo**. Dar nome ao conteúdo custa 0,7 ms em `reached`, 20 vezes menos que achar
os tokens.

**Selar por nome.** Um tipo, uma especialização, uma mensagem e um arquivo passam a ter um nome de 64 bits tirado do
conteúdo, como os erros já têm (com 30). Quem cria não espera por um número, e dois operários que criam a mesma
especialização criam o mesmo nome. Com isso some a lacuna `type`. **O nome acha, e a chave inteira confere:** o `rustc`
passou o `TypeId` para 128 bits porque ali a soma era a única conferência. Em nomes que saem do programa e vão a outra
máquina, 128 bits.

### 5.3 A peça estrangeira

É a fase 3 do plano. Ela contradiz a decisão 14 se virar o gerador principal: o estudo mediu código 4,7 e 9 vezes mais
lento que com registradores. Mas a ideia boa dela cabe inteira na lacuna:

> Uma função compilada por C, Rust ou Zig, num `.o`, é uma peça como as outras. O código é o texto da seção, e cada
> relocação do ELF é uma lacuna com outro nome.

| Relocação | Lacuna |
|---|---|
| `R_X86_64_PLT32`, `PC32` para função | `call` |
| `R_X86_64_64` para dados | `text`, `var` |
| `R_X86_64_PC32` para dados | a mesma, contada em distância: uma coluna que falta |
| outra qualquer (GOT, TLS) | recusa, com o nome dela |

Três usos, todos sem ligador:

1. **As ajudas do hóspede**, escritas em C, entram no executável entregue como peças, e só as que o programa usa.
2. **Núcleos com AVX2.** Com `--run`, o arremate acontece na máquina que vai rodar: ele escolhe a peça pelo processador,
   sem teste no código. No entregue, o despacho continua ao rodar, como o `AGENTS.md` manda.
3. **O stencil como rede** (proposta de [v3.md](../../docs/v3.md) §15.6, C5), para a instrução nova que ainda não tem código
   próprio.

**Provado em [foreign.c](foreign.c).** Uma função em C chama `sum`, que não está no arquivo dela. A
lacuna foi respondida por C, por C com AVX2, por C++, por Rust e por Zig, com o resultado certo em todos, em menos de
0,1 ms e sem ligador. Se ninguém responde, a peça é recusada com o nome do que falta.

A peça se compila sem `red zone` e sem proteção de pilha. Como os seis registradores de §5.1 são os que o C preserva, as
duas convenções combinam. **O que se troca tem de ser uma função declarada, e não escrita no mesmo arquivo:** senão o
compilador a copia para dentro, ou conta com os registradores que ela não estraga. O protótipo lê ELF de x86-64. Mach-O
e PE são outra leitura para a mesma tabela, e não foram feitos. A convenção é uma coluna por sistema: System V aqui;
AAPCS64 com o arm64; a do Windows preserva outros registradores e pede 32 bytes livres na pilha. Objective-C depende da
biblioteca dele ao rodar, e fica para quando houver macOS.

### 5.4 `@reg`

O controle escrito do registrador contradiz a regra de 17/12 de que a linguagem é a mesma: «Nenhuma proposta deste plano
pode pedir anotação, palavra ou regra nova» ([v3-selfhost.md](../../docs/v3-selfhost.md), decisão 1). Com §5.1, o motivo de
velocidade quase some. Sobram dois usos reais: chamar o sistema e escrever em dispositivo. O que proponho no lugar é
**ver**: uma opção que mostra, ao lado de cada linha, em que registrador está cada valor e por que algum foi para a
memória. Se o dono quiser o controle, é uma mudança da linguagem, e não desta arquitetura.

«Zero derramamento» também não dá para prometer: quando vivem ao mesmo tempo mais valores que os 11 registradores, um
vai para a memória. O que se promete é quem ganha a disputa: o valor do laço mais interno.

### 5.5 Mensagens precisas

A fase 5 pede caminhos frios que não pesem no quente. As paradas já ficam no fim de cada função, com arquivo e linha. O
que muda: a mensagem se acha pelo **endereço de retorno** (o `__builtin_return_address(0)` do plano), numa tabela que
vai com o programa. O número sai do código, e com ele as lacunas `stack` e `msg`. A mesma tabela serve ao programa
guardado e às amostras de §4.4.

## 6. A memória do programa

É a fase 6 do plano: um modo por permissão de página, `PROT_NONE` para manual, `region_id` para empréstimo, `PROT_READ`
para coleta. As medidas mudam o desenho em dois pontos.

**Quem escolhe é a região, não o programa.** [p.md](../../docs/p.md) §5.1 já dizia: o alocador é o modelo de memória que se troca.
Num mesmo programa, um servidor pode ter uma arena por pedido e um grafo coletado. A linguagem não muda.

| Disciplina | O que o programa escreve | O que a garante | O que custa |
|---|---|---|---|
| **manual** | a linha que solta a região | **o endereço solto fica morto** | cerca de 1 µs a mais por região solta |
| **emprestada** | nada a mais | a checagem, quando a regra existir ([study.md](../../docs/study.md) §2.6, à espera do dono em MEM-01) | nada ao rodar |
| **coletada** | a linha que coleta (`heap.collect()`) | o coletador anda por essa região, e só quando a linha manda | uma marca por escrita na região |

### 6.1 Manual: o endereço morto

**O problema existe hoje, e é calado.** A checagem aceita uma vista usada depois de `free`. Se outro `vec` for criado no
meio, a vista lê os dados dele: [stale.modal](stale.modal) imprime `702` onde estava `2`, e termina
com status 0.

| Soltar uma região | 16 KB | 256 KB | Um ponteiro guardado lê |
|---|---|---|---|
| `munmap` | 1,5 µs | 8,1 | os bytes da próxima região, 400 vezes em 400 |
| `DONTNEED`, o que a v3 faz com as dela | 0,8 | 6,0 | zeros |
| `DONTNEED` e `PROT_NONE` | 1,9 | 7,3 | **para**, 400 em 400 |
| `MADV_GUARD_INSTALL`, Linux 6.13 | 1,0 | 7,1 | **para**, 400 em 400 |

A memória volta ao sistema nos quatro. **Usar depois de soltar vira parada, por cerca de 1 µs a mais por região**, até
256 KB. A trap não precisa de instrução nenhuma no código, e o endereço diz a região. Hoje um acesso inválido encerra o
programa sem mensagem. O tratador (`sigaction` com `SA_SIGINFO`, como no plano) recebe o endereço do dado e o do código,
e já pode dizer qual região e **em qual função**. Dizer a **linha** pede uma tabela nova, porque a MIR não guarda de
onde veio cada acesso.

Dois limites. É por região, e não por objeto: por objeto, o Oscar mediu 40% em média, quase tudo em programas que alocam
muito. E **endereço acaba**: a 1 MB por pedido e 100 mil pedidos por segundo, os 128 TB vão em cerca de 20 minutos. Por
isso um lugar solto volta a servir depois que uma quantidade escrita de memória passou por ele. Até lá a parada é certa;
depois, não é.

### 6.2 Coletada: a marca é do programa, não da página

`PROT_READ` como barreira ficou fora. A primeira escrita em cada página custa 4,4 µs com sinal, ou 0,46 com
`userfaultfd`; uma marca escrita pelo próprio código custa cerca de 0,5 ns. A página só empata depois de mil a nove mil
escritas nela, em cada coleta. E chamadas ao sistema que escrevem numa página protegida falham, em vez de parar. A
página serve a quem não pode mudar o compilador, e nós podemos.

**A regra do dono vale aqui:** nada de coletor que começa sozinho. A saída é que coletar seja uma linha escrita, sobre
uma região. Uma consequência boa: se a linha só pode estar onde não há referência viva para dentro da região, o coletor
não precisa procurar ponteiros na pilha (é o que faz o `gc-arena`, em Rust). Uma pergunta fica: **o que acontece quando
a região enche?** Go e D coletam escondido. A resposta que segue a regra é falhar como qualquer alocação, e o programa
decide.

Isto é biblioteca sobre `pages(n)` ([v3.md](../../docs/v3.md) §11, passo 6), mais uma instrução de marca. Se entra, quem decide é o
dono (§9).

## 7. O plano, item a item

| Do plano | Veredito | Onde |
|---|---|---|
| 1. Vida dos valores com laços, e junção | **já existe**; o ganho que falta é a chamada | §5.1 |
| 2. Chamada que se remenda, sem contadores | **entra**, com o compilador escrevendo de fora | §4.4 |
| 2. Stub preguiçoso; código embutido por cima da chamada | fora: 99,7% roda; troca-se o destino | §4.4 |
| 3. Dobrar contas ao ler | fora: 4,2% e 0% | §5.2 |
| 3. Assinatura de 64 bits | **entra**, com a chave inteira conferida | §5.2 |
| 4. Programa guardado | **entra**, com lugar fixo e só a pedido | §4.2 |
| Fase 1. Mapa duplo, `memfd` | **entra**, entre dois processos (já proposto como C3) | §4.1 |
| Fase 1. 64 bytes por função; guarda de 4 GB | fora: 8 a 25% de código; índices são de 64 bits | §4.1 |
| Fase 2. SWAR; vetor por campo (SoA) | fora; em aberto | §5.2 |
| Fase 3. Stencils, extraídos do objeto | **muda**: vira a peça estrangeira | §5.3 |
| Fase 3. Conferir a ABI: System V, Win64, AAPCS64 | uma coluna por sistema; só System V provado | §5.3 |
| Fase 3. C, C++, Rust, Zig; Obj-C | **entra**, provado nos quatro; Obj-C depois | §5.3 |
| Fase 4. Valores de laço presos, reúso destrutivo | reúso já existe; os presos são os seis de §5.1 | §5.1 |
| Fase 4. Emissor sem derramamento | vale para o laço de dentro; não se promete em geral | §5.4 |
| Fase 4. `@reg` | espera o dono; proposta: mostrar, não mandar | §5.4 |
| Fase 5. Chamadas que se remendam, mensagens | **entra**, dividido em dois | §4.4, §5.5 |
| Fase 6. `PROT_NONE` = manual | **entra**, por região | §6.1 |
| Fase 6. `sigaction` e `ucontext_t` | **entra**: diz a região e a função | §6.1 |
| Fase 6. `region_id` = empréstimo | **muda**: seria da checagem, sem custo ao rodar. A regra ainda não existe | §6 |
| Fase 6. `PROT_READ` = coleta | fora a página; a coleta espera o dono | §6.2 |
| Fase 6. Diretivas para o GEP | sem palavra nova na linguagem. O que a plataforma expõe são três portas: a **região** (§6), o **destino** (§4) e a **peça estrangeira** (§5.3) | |

**Os arquivos do plano no código de hoje.** Ele nomeia arquivos de `compiler/` que a v3 tem com outros nomes:

| No plano | Na v3 |
|---|---|
| `arena.c` | `base/region.c`, `base/blocks.c` |
| `tape.c` | `syntax/`, `ast/`, e a MIR (`defs/mir.def`) |
| `stencil_extractor.c`, `stencils_gen.h` | `tools/mirgen.c`, `mir/stencils_v3.h` |
| `emit.c` | `mir/regs.c`, `mir/x64.c` |
| `exec.c` | `mir/cut.c`, `serve.c` |
| `trap.c`, `mem_policy.c` | as paradas, em `mir/cut.c`; os modos de memória não existem |

**ZISS** não aparece no repositório nem nos estudos. Não supus o que é.

## 8. O caminho

Cada passo fecha com uma medida, e nenhum precisa da travessia. **Mas T3 e T5 são os passos W7 e W8 da lista dela**, que
o dono adiou junto: fazê-los fora dela pede um sim. A coluna do meio diz que passo da fila de [v3.md](../../docs/v3.md) §11 cada um
é ou ajuda; C1 a C4 são de §15.6.

| | Passo | Fila | Fecha quando |
|---|---|---|---|
| T0 | **Fechar o corpo em três passadas.** O patch existe na branch `claude/v3-travessia`, e no Ryzen tirou 11% de `reached` e 8% de `K32` com um operário, e 6 a 7% com quatro | 7 | o mesmo C emitido nos testes (já é), e os testes de §13 |
| T1 | **A biblioteca:** a tabela do hóspede, e `lang.c` como teste | novo | `make tear` monta e testa a metade de máquina sem `syntax/` nem `sema/`, com os mesmos bytes |
| T2 | **A convenção de chamada** (§5.1) | novo; ajuda o `fib` do 2 | `calls` em até 270 ms (hoje 557), `nest` em até 120 (hoje 161); `regs_diff.py` com 0 diferentes; recursão sem fim sempre com a mensagem; compilar no máximo 2% mais lento |
| T3 | **`hole.def`**, e o programa leva as tabelas dele | 3 (C2) | a memória preenche pela tabela, e a lacuna `stack` some |
| T4 | **Destinos:** memória selada, programa guardado, ELF | 3 (C1, C3, C4) e 10 | `hello` guardado em até 0,25 ms, `reached` em até 2; os programas de teste iguais, com a saída da compilação |
| T5 | **Segunda volta e oferta**, só na entrega | 2 | o `--audit` igual ao da v2 nos programas que diferem por fatos do programa inteiro |
| T6 | **Melhora ao vivo**, no `--open`, só a pedido | além do 8 | nenhum programa do `make bench` mais lento, um com o ganho da entrega sem recompilar, e a mesma saída com o `perf` bloqueado |
| T7 | **arm64**, uma coluna em `hole.def` e um gerador | 10 | os testes do x86-64, iguais |
| T8 | **Memória:** `pages`, o endereço morto e o tratador; a coletada, se aprovada | 6 | `stale.modal`, com o `vec` soltando assim, para e diz a função; a linha, quando a tabela dos acessos existir |

```
T0 ── T2 ───────── T5 ─┐
      T1 ── T3 ── T4 ──┴─ T6        T7 depois de T2 e T3        T8 depois de `pages`
```

**Eu começaria por T0 e T2.** T0 está pronto, falta aplicar. T2 é o maior ganho no programa que roda, e muda a convenção
que as peças estrangeiras, o ELF e o arm64 vão herdar: depois custa mais.

## 9. À espera do dono

| | Pergunta | O que proponho |
|---|---|---|
| 1 | **A metade de máquina muda para o Tear?** O estudo da travessia dizia que nenhuma pasta precisa mudar de nome | sim, em T1: é o que faz dele o nosso LLVM |
| 2 | **Melhora ao vivo.** Três regras de hoje dizem outra coisa: um nível só de código; no processo aberto, os bytes de cada função iguais aos do zero; e a proposta de remendar só entre uma execução e outra ([v3.md](../../docs/v3.md) §2, §12 e §15.1) | sim, só com um pedido (`--open --live`), e por último |
| 3 | **Programa guardado:** nome da opção, e se algum dia pode ser automático | `--keep`, nunca automático |
| 4 | **Endereço fixo** no executável entregue | não: fixo só no guardado; no entregue, relativo |
| 5 | **Região coletada** com a linha `collect()` | não agora. Cabe na regra se nada começar sozinho |
| 6 | **`@reg`**, contra a decisão de 17/12 | não; mostrar os registradores |
| 7 | **Tipo pelo nome** (já em [v3.md](../../docs/v3.md) §12) | sim, com 64 bits e a chave conferida |
| 8 | **T3 e T5 sem a travessia:** a tabela de lacunas e a segunda volta | sim: valem sozinhas |
| 9 | **Vista usada depois de `free`** (MEM-01): a regra na checagem, o endereço morto, ou os dois | os dois. O segundo pega o que a checagem não vê |
| 10 | **O que é ZISS?** | |

O item 4 tem um custo: com endereço relativo, os endereços que hoje vão inteiros no código viram `lea` com distância. É
uma coluna a mais em `hole.def`, e não foi medido.

## 10. O que não foi provado

- **§5.1 é um modelo em C.** O ganho pode ser menor na v3, que lê do quadro onde o `gcc` não lê.
- **A melhora ao vivo usou duas versões prontas e uma função só.** Falta fazer com um programa do Modal, e com ela
  escolhendo o que tecer. Duas execuções do mesmo programa podem então ter bytes diferentes na memória, conforme as
  amostras.
- **O programa guardado tem um defeito conhecido** (a saída da compilação) e outro do protótipo (o nome da função na
  mensagem de pilha cheia). A chave de validade foi medida, e não ligada a ele.
- **A tabela do hóspede e a região coletada são só desenho.** A peça estrangeira foi provada fora da v3.
- **Tudo é de uma máquina**, com Linux e AMD. Intel, arm64 e macOS não foram medidos.

## 11. O que os outros fazem

Procurei cada parte, e todas têm quem fez antes. Da soma, o mais perto é o ligador incremental do Zig: as mesmas
relocações escrevem o arquivo, a edição e o processo que está rodando. Não achei quem junte também o rodar direto da
memória e a melhora por amostras. A busca não esgota o assunto, então **não chamo isto de inédito**.

| Parte | Quem | O que muda aqui |
|---|---|---|
| Arquivo, edição e processo vivo pela mesma rotina | [Zig](https://www.jakubkonka.com/2022/03/16/hcs-zig.html), 2022. O [ORC, do LLVM](https://llvm.org/doxygen/classllvm_1_1orc_1_1ReOptimizeLayer.html), religa na memória e refaz função quente | o Zig passa a chamada por uma tabela de endereços; aqui ela é direta. O ORC conta chamadas dentro do programa |
| Melhorar de outro processo | [Protean Code](https://www.jasonmars.org/wp-content/uploads/2020/05/MICRO.2014.21.pdf), 2014: menos de 1% de custo. [OCOLOS](https://par.nsf.gov/servlets/purl/10471441), 2022: até 1,41 vez no MySQL, com 1,9 s de parada | o Protean passa as chamadas por uma tabela. Aqui elas são diretas, o arquivo é selado, e não há parada |
| JIT em outro processo, por segurança | [Edge](https://projectzero.google/2018/05/bypassing-mitigations-by-attacking-jit.html), 2018 | o aviso vale aqui: o que vem do programa não é de confiança |
| Trocar o destino com uma escrita alinhada | [HotSpot](https://raw.githubusercontent.com/openjdk/jdk/master/src/hotspot/cpu/x86/nativeInst_x86.cpp); [manual da AMD](http://kib.kiev.ua/x86docs/AMD/AMD64/24593_APM_v2-r3.46.pdf), §7.6.1 | lá quem escreve é o próprio processo |
| Código nativo guardado | [Java](https://openjdk.org/jeps/544), [Julia](https://julialang.org/blog/2023/04/julia-1.9-highlights/), [.NET](https://learn.microsoft.com/en-us/dotnet/core/deploying/ready-to-run): partes, com um JIT atrás. [`go run`](https://go.dev/doc/go1.24): o executável inteiro | como o Go, é o programa inteiro ou nada; mas só a pedido, e sem ligador |
| Lugar fixo ou relocação | o Emacs mediu [22 ms com o `unexec`, de lugar fixo, e 28 com o `pdumper`](https://lists.gnu.org/r/emacs-devel/2018-02/msg00347.html), que se carrega em qualquer lugar, e ficou com o segundo | lá o motivo era a manutenção |
| Conferir por data, e na dúvida por conteúdo | [Zig](https://codeberg.org/ziglang/zig/raw/branch/master/lib/std/Build/Cache.zig). O [ccache](https://ccache.dev/manual/latest.html) confere o conteúdo, e usa a data para não ler de novo | |
| Registradores presos em laço, em uma passada | [TPDE](https://arxiv.org/pdf/2505.22610), 2025 | ele reserva o prólogo inteiro; aqui o plano fica pronto antes |
| Argumentos em registradores | [Go 1.17](https://go.dev/doc/go1.17): 5% mais rápido, 2% menor | o Go não preserva registradores na chamada |
| Colar código compilado por outro | [Copy-and-patch](https://arxiv.org/pdf/2011.13127), 2021 | aqui não é o gerador principal |
| Lexer vetorial | num compilador rápido, um lexer [2,7 vezes mais rápido deu 5% no total](https://mastodon.social/@pervognsen/117668394962974183) | |
| Nome de tipo por soma | [`rustc`](https://github.com/rust-lang/compiler-team/issues/608) foi a 128 bits, por só ter a soma | aqui a chave é conferida |
| A região escolhe a disciplina | [Verona](https://arxiv.org/pdf/2309.02983), 2023 | lá não há o endereço morto |
| Coletar só na linha escrita | [gc-arena](https://raw.githubusercontent.com/kyren/gc-arena/master/README.md) | |
| Endereço morto por objeto | [Oscar](https://people.eecs.berkeley.edu/%7Edaw/papers/oscar-usenix17.pdf), 2017: 40% mais lento em média, 2,5% sem os seis programas que mais alocam | por região, cerca de 1 µs ao soltar |
| Página protegida contra marca | [Hosking e Moss](https://hosking.github.io/links/Hosking+1993SOSP.pdf), 1993: a marca ganhou | a medida de §6.2 diz o mesmo |

## 12. Onde está cada estudo

| Assunto | Documento |
|---|---|
| estado, decisões, fila | [v3.md](../../docs/v3.md) |
| o motor | [tear.md](../../docs/tear.md), [tear-study.md](../../docs/tear-study.md) |
| fatos, obras, processo aberto | [tear-arquitetura.md](../../docs/tear-arquitetura.md) |
| código na memória, mapa duplo, stencil | [v3.md](../../docs/v3.md) §15, [experiments/codegen](../codegen/README.md) |
| posse, empréstimo, linearidade | [study.md](../../docs/study.md) §2.6 |
| o desenho da urdidura, da trama e do arremate | [Urdidura, trama e arremate](https://claude.ai/artifact/T8W1vLVogZ5Gj71Adu7rmn), e a [revisão dele](https://claude.ai/artifact/UHMf6WBHSwP4XeVncFBnyP) |
| aprender com a execução (Maré) | [Estratégias de compilação](https://claude.ai/artifact/T3sNHgiwqionKrpYzcrix4) |
| as provas deste documento | [experiments/arch](README.md) |
