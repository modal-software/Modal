# A nova arquitetura do Tear

Status: 28/12/2026, segunda versão do dia. É a arquitetura do Tear para o Modal: junta o que já valia
([tear-arquitetura.md](tear-arquitetura.md), [arquitetura.md](arquitetura.md), [vaivem.md](vaivem.md)) com as cinco ideias que o
dono mandou («CRMA v6»), e é julgada por três coisas: **memória, velocidade e tamanho do binário**. **É uma refatoração do Tear, e não um compilador
novo**: §2.1 diz o que cada arquivo de hoje vira. **V0, V1, V2 e V3 já estão em `src/v3`** (§8); o resto ainda não mudou `src/`.
Cada parte diz se roda na v3, se roda no protótipo ou se é só desenho. Onde este texto e [v3.md](v3.md) disserem coisas
diferentes, vale [v3.md](v3.md).

As medidas são de um Ryzen 3 3200G, 4 núcleos, Linux 7.4, gcc 16.2.1. As novas estão em
[criteria.txt](../experiments/shuttle/rivals/results/criteria.txt) e [size.txt](../experiments/shuttle/rivals/results/size.txt), as da
manhã em [claims.txt](../experiments/shuttle/rivals/results/claims.txt), e §11 diz como repetir.

## 1. Em uma página

> **Construir já é otimizar, e o que não se constrói não pesa.** O texto entra uma vez por um gate. Atrás dele há uma tape,
> lida na forward e na backward. O que uma função não sabe sozinha fica num hole, que alguém preenche. Não há fila de passes.

As três metas pedem a mesma coisa. O array que não se escreve não ocupa memória, não gasta tempo e não gera código. A função
que ninguém chama não vai para o arquivo. Por isso não há um modo «rápido» e um modo «pequeno»: há um gate que evita o trabalho.

**O que o protótipo já faz**, contra a v3 de hoje, a v2 nativa e o gcc:

| | Medida | Protótipo | v3 | v2 nativa | gcc |
|---|---|---|---|---|---|
| **velocidade** | `map, map, fold` da std, ms | **4,2** | 293 | 38 | 8,0 com `-O3`; 5,0 se alguém juntar os laços à mão |
| | função que escolhe por um argumento conhecido, ms | **40** | 253 | 78 | 0,36: ele resolve o laço por fórmula |
| | recursão (`fib`), ms | 164 a 184 | 219 | 293 | **55** |
| **memória** | compilar 54 mil funções até o executável, MB | **15 a 19** | 190 (roda, sem gravar) | não medi | não medi |
| | o programa `map, map, fold` rodando, MB | 0,3 | 2,0, com o compilador junto | 0,3 | 1,8, quase tudo da libc |
| | a pilha dele, bytes | **4.008**; sem juntar, 12.008 | não medi | não medi | não medi |
| **tamanho** | 34 programas, arquivo inteiro, bytes | **27.282** | não grava | 38.192 | cada um tem 16 mil (dinâmico) ou 820 mil (estático) |
| | só o código deles, bytes | 7.844 | | | **7.308** com `-Os`, 8.992 com `-O2` |

**Leia com três cuidados.** O protótipo só conhece o núcleo da linguagem (34 de 180 programas daqui passam por ele, e 31 desses
foram escritos para ele: 19 testes e 12 das medidas). Ele checa muito menos que a v3, então o tempo e a memória de compilar não são do mesmo trabalho. E o gcc ainda ganha em
`fib`, `coll`, `lift` e `nest`, de 1,2 a 3,3 vezes (§9).

**O que fica de cada ideia, e o que a melhora:**

| Ideia do dono | O que a medida mostrou | O que entra | Onde está |
|---|---|---|---|
| **1. Editor sem reler o texto** | o hash por bloco de 64 bytes marca **metade** dos blocos quando entra um byte | **a função é a unidade**: o editor manda a função e o texto novo dela (§3) | protótipo, sem a ligação com o editor |
| **2. Avaliar o que já se conhece** | 45% das chamadas dos exemplos dão algum número conhecido | **a cópia com argumento conhecido**, sem supercompilador: 155 → 40 ms, e o código **encolhe** (§4.1) | **protótipo, novo** |
| **3. Arena vira pilha sozinha** | a pilha custa o mesmo que uma região usada de novo: 32 ns | **o `--audit` mostra, o programa escreve**; e o array que não precisa existir não existe (§5) | parte no protótipo |
| **4. Juntar `map`, `fold` e garfos** | é o maior fator que falta, e o gcc não junta | **o promised array**, já em lanes de 128 bits: 293 → 4,2 ms (§4.2, §4.3) | **protótipo, novo** |
| **5. Programa que se adapta** | 12 KB de compilador seriam dez vezes o programa inteiro | **nada de compilador no entregue**: 195 bytes para sair com um número, 1.136 para `chain` (§6) | **protótipo, novo** |

## 2. As peças

```
          ┌────────────── the ENGINE: jobs, fixed order, who read what ──────────────┐
 text ─►  FACES ─►  FORWARD ─►│ GATE │─► tape ─►  BACKWARD ─► piece + holes ─►  FINISH
 or edit               │       folds                 │                         memory, file,
                       │       copies what is known  │                         executable, C
                       │       joins loops           └─ registers, lanes
                       └─ card ─►  CLOSING ─► effects, ownership, errors, parallel loops
```

Os nomes são em inglês, iguais no código e aqui:

| Nome | O que é |
|---|---|
| **face** | o que os outros veem de uma função: nome, parâmetros, resultado |
| **forward** | a passada que lê o corpo do começo ao fim e escreve a tape |
| **gate** | por onde toda linha da tape entra: dobra, acha repetição, copia, guarda promises |
| **tape** | as linhas de uma função, lidas nos dois sentidos |
| **backward** | a passada que lê a tape do fim ao começo e escreve o código de máquina |
| **piece**, **hole** | o código de uma função, e os lugares dele que ainda faltam preencher |
| **card**, **closing** | o que uma função diz de si, e quem junta isso para o programa inteiro |
| **finish** | põe as pieces na ordem e preenche os holes: memória, arquivo ou executável |
| **promise** | um array que ainda não foi escrito, porque talvez ninguém precise dele |
| **lanes** | quatro contas numa instrução só |
| **engine**, **job** | quem reparte o trabalho entre os núcleos, e cada pedaço dele |

| Peça | Responde o que está | Lê | Escreve | Quem solta a memória | Onde está hoje |
|---|---|---|---|---|---|
| **faces** | na declaração | o texto | nome, parâmetros, resultado | quem troca o arquivo | v3 (`sema/`) e protótipo |
| **forward e gate** | no passado do corpo | o corpo, faces, tapes que se podem copiar | a tape e o card | o operário, ao passar à próxima função | dobra, repetição, cópia e saída de laço: protótipo. Argumento conhecido em função que pode parar, e promised array: protótipo, desde 28/12 |
| **backward** | no futuro do corpo, e no processador | a tape | os bytes e os holes | o operário | protótipo, com lanes de 128 bits |
| **closing** | no programa inteiro | só cards | as respostas | quem abriu o programa | v3, em vários arquivos; reunido: **desenho** |
| **finish** | na ordem do texto | as peças | lugares e distâncias | quem troca a peça | v3, desde 30/12: na memória, guardado e em executável |
| **motor** | em quem depende de quem | o que cada obra leu | a ordem do trabalho | quem troca o resultado | v3 (`src/tear`) |

**Como se decide onde uma otimização mora.** Pergunte onde está a resposta que falta. Está antes: é uma regra no gate. Está
depois, ou depende da máquina: é da backward. Está no laço: resolve-se quando ele fecha. Está em outras funções: é um campo do
card. Se não couber em nenhum, a ideia precisa de um passe, e então tem de provar que vale um.

### 2.1 É uma refatoração do Tear

O motor, as regras da checagem e os testes ficam. O que muda é o que está entre a checagem e o código de máquina, peça por peça, com a
antiga ao lado até a nova dar as mesmas respostas. O `shuttle.c` é a prova, e **não entra** em `src/`: dele vêm as regras e os testes.

| Hoje no Tear | Linhas | O que acontece | Passo |
|---|---|---|---|
| `src/tear`: obras, tarefas, filas | 1.341 | **fica como está** | |
| `sema/`: nomes, tipos, posse, garfos, erros | | **ficam as regras e as mensagens** | |
| `mir/lower.c` | 7.120 | fica; a dobra que fazia ao construir **saiu**, e o que ele escreve passa pelo gate logo depois. Só sairia na travessia, que você adiou | V2, feito; V5 |
| `mir/fold.c` | 497 | os passes **saíram**: a dobra é regra do gate (`mir/gate.c`, 2.196 linhas). Ficaram 141 linhas: a conta de cada instrução, que o interpretador também usa | V2, feito |
| `mir/regs.c` e `mir/x64.c` | 2.121 | **saíram**, trocados pela backward: `mir/backward.c` e o `mir/x64.c` novo, 2.771 linhas | V1, feito |
| `mir/ssa.c` | 499 | pode sair, se a backward ler os `phi` direto. Não provei: a backward de hoje lê a MIR sem eles | depois de V1 |
| `mir/cut.c` | 1.005 | **é o finish**: `pieces.c` (as peças, para os dois), `cut.c` (na memória), `deliver.c` e `house.c` (no arquivo) e `keep.c` (o guardado) | V3, feito |
| `effects.c`, `forks.c`, `views*.c`, `vterms.c` | 5.517 | reunidos no **card e no closing**, com as mesmas respostas | V4 |
| `mir/vm.c` e `sema/comptime.c` | 1.228 | ficam como estão. O gate roda chamadas por conta própria, em `mir/known.c`, 237 linhas (§8.1) | V2, feito |
| `sema/edit.c`, `again.c`, `reads.c` | 1.716 | ficam: a edição por função já é do Tear. Quem o gate leu está anotado, em `mir/lower.c` (V2, feito); falta o índice de nomes | 6e |
| `mir/emit_c.c` e `mir/stencil.c` | 2.263 | ficam: o C é o segundo juiz, o stencil é a rede | |

De V1 a V4 **a tape é a MIR de hoje** (`mir.h`, `mir.def`). As linhas de 16 bytes do protótipo só entram se medirem melhor dentro da v3.

## 3. A edição

**O que era bom na ideia:** o editor não deve mandar o arquivo de novo.

**O que não se sustenta:**

- «O(1)» não é possível em vetores compactos: inserir no meio empurra o que vem depois. No protótipo ninguém é empurrado,
  porque cada função tem o seu pedaço.
- Uma edição por símbolo (`INSERT_TOKEN`, `WRAP_EXPR`) obriga todo editor a conhecer a gramática do Modal, e as duas árvores
  a nunca discordarem. O que se pouparia é ler uma função. Ler **e** refazer leva, em média, de 1,6 a 16 µs, conforme o tamanho.
- O `IN_MODIFY` do Linux avisa que o arquivo mudou, e não onde. O arquivo é lido de novo de qualquer jeito.

**O que entra:**

| Quem mudou | O que chega | O que se faz | Medido no protótipo |
|---|---|---|---|
| o editor (**desenho**: o protótipo troca o texto dentro dele mesmo) | a função e o texto novo dela | refaz a função e quem a copiou; acerta os holes de quem a chama | **11 µs** entre 54 mil funções de uma linha; 34 µs com funções de 34. É a primeira edição, com o cache frio; as seguintes, 1,6 e 16 em média. Só medi trocar um número dentro de um corpo |
| outro programa (git, formatador) | só o aviso | lê o arquivo, compara pelas duas pontas, e vê quais funções o trecho toca | 0,27 ms de comparação em 3,4 MB |
| a face de uma função | o texto novo | refaz também quem perguntou por aquele nome | não existe: é o passo 6e de [v3.md](v3.md) |

O arquivo no disco vence quando os dois discordam. Para saber **se** discordam, a mensagem do editor levaria o tamanho e a hora
do arquivo que ele supõe, e o processo os conferiria com o sistema, sem ler nada. A versão antiga de cada peça é solta na linha que põe a
nova no lugar. O protótipo ainda não a solta.

**Memória compartilhada e `io_uring`:** ficam para depois. Com a mensagem do tamanho de uma função, um cano comum leva
poucos microssegundos, e ninguém percebe a diferença. É estimativa, não medi. Reabre se o transporte passar de um décimo do
tempo da edição.

## 4. O gate

Toda linha da tape entra por ele. As regras são poucas e só olham para trás:

1. dobra a conta de números conhecidos e acha a que já foi feita;
2. relê a memória só se nada pode ter escrito ali;
3. copia a função chamada, quando vale (§4.1);
4. guarda a promise de um array em vez de escrevê-lo (§4.2);
5. ao fechar um laço, tira dele o que não muda e escreve os `KEEP`.

### 4.1 Argumento conhecido

Copiar uma função é ler a tape dela de novo pelo gate, com os argumentos no lugar dos parâmetros. **Se um argumento é um
número, a cópia já é a versão especializada**: contas dobram, desvios somem, divisões deixam de poder parar. Não é preciso
um «supercompilador» ao lado.

```modal
pick(u64 kind, u64 x): u64 {
    if kind == 0 { return x + 1 }
    if kind == 1 { return x * 3 }
    return x / kind
}
-- t + pick(1, r) deve virar t + r * 3
```

Até hoje cedo o protótipo não copiava `pick`, porque ela pode parar na divisão. Agora copia, com três regras no gate:

- **a parada vai junto**, com o lugar de onde foi escrita: a mensagem diz a linha de `pick`, e não a de quem chamou;
- **a divisão por um número conhecido** deixa de poder parar, e a parada some;
- **o parâmetro que ninguém muda não vira variável**, e quando só uma saída é alcançada ela não vira desvio.

| ms | sem copiar | copiando | escrito à mão |
|---|---|---|---|
| protótipo | 155 | **40** | 40 |
| v3 | 252 | não faz | 51 |

O arquivo entregue foi de 898 para 546 bytes, porque `pick` deixou de existir. E compilar 54 mil funções leva o mesmo: 78 ms.
Conferido com 3.350 programas aleatórios contra a v3, 116 deles com parada (`known.py`).

O que falta: ele só copia corpos de menos de 240 letras (contando comentários, o que é um defeito) e 40 linhas de tape, sem laço dentro
e sem chamar outra.

Os limites abaixo são **desenho**: o protótipo só tem o tamanho máximo da função copiada.

| | No texto do dono | O que entra, e por quê |
|---|---|---|
| **limite de trabalho** | 256 passos | contado em **linhas copiadas** e em **voltas** de uma conta feita na compilação, com teto escrito no `build.modal`. 256 é pouco: a v2 usa 1 milhão. Nunca em tempo, porque a resposta tem de ser igual em toda máquina |
| **não parar nunca** | imersão homeomórfica: comparar cada estado com os anteriores | uma função não é copiada dentro da cópia dela mesma. Se todos os argumentos são conhecidos e ela é pura, roda-se a função. É mais simples, e perde só a recursão com parte dos argumentos conhecida |
| **código que cresce** | desistir acima de 1,5 vez, se não sumiu laço nem desvio | **fica como ele escreveu**, contado em linhas da tape. Desistir é voltar o fim da tape para onde estava |
| **quem depende de quem** | não dizia | a cópia anota de quem veio (decisão 18). Editar `pick` refaz quem a copiou |

**Quanto isso alcança.** Em 126 programas de `examples/run`, com 1.149 chamadas a funções do mesmo arquivo:

- 26% dão **todos** os argumentos conhecidos e 19%, alguns;
- pouco mais da metade dessas (293 de 520) vai para funções curtas, que a cópia alcança. As outras são funções que chamam
  outras ou têm laços;
- são exemplos escritos para mostrar a linguagem, com muitos números à vista. Num programa grande espero menos.

O cuidado com o tamanho é justificado. Os autores de um supercompilador recente do Haskell contam 8% de ganho com 1,8 vez mais código,
e que uma tentativa anterior [nunca pagou o código que gerou](https://arxiv.org/pdf/2410.02232).

### 4.2 O promised array

`ys := map(xs, f)` não escreve laço nenhum. O gate guarda uma **promise**: «`ys[i]` é `f(xs[i])`». Quando um `fold` ou outro
`map` lê `ys`, o gate escreve a conta de `f` ali.

```modal
ys := map(xs, x: x * 3 + 1)               -- promise: ys[i] = xs[i] * 3 + 1
zs := map(ys, y: y - 5)                   -- promise: zs[i] = ys[i] - 5
t := fold(zs, u64(0), (s, z): s + u64(z)) -- um laço só: s + ((xs[i] * 3 + 1) - 5)
```

**A promise é cumprida**, isto é, o laço que escreve o array aparece, na primeira vez que alguém:

- passa, devolve, imprime ou guarda o array, ou toma o endereço dele;
- escreve em `xs`, ou em algo que `f` lê: o array é escrito **antes** dessa linha;
- lê `ys[i]` à mão, mesmo num laço que anda de `0` ao fim. Reconhecer esse laço é possível, e fica para depois;
- entra num `if` ou num laço com a promise ainda aberta, porque o que está dentro pode não rodar, ou rodar várias vezes.

**E nem chega a existir promise** se:

- o nome aparece mais de uma vez depois. A forward já lê as palavras do corpo antes de escrever a tape, e conta;
- `f` escreve, imprime ou chama o sistema. O card de `f` diz;
- mais de uma das funções da cadeia pode parar. Junto, a ordem das paradas mudaria: a segunda função pararia no elemento 2
  antes de a primeira chegar ao 5. Com uma só, a mensagem é a mesma.

**Isto roda no protótipo desde hoje.** O texto de `f` é lido de novo no lugar em que o elemento é pedido, com `x` valendo aquele
elemento. Conferido com milhares de programas aleatórios contra a v3, parte deles também como C e como executável. O que se achou de errado está em §9. Compilar `reached`, que não usa
`map`, não mudou: 64,8 ms de checagem contra 64,7.

| `chain`, ms | v3 | v2 nativa | protótipo sem juntar | juntando | e em lanes |
|---|---|---|---|---|---|
| o programa inteiro | 293 | 38 | 29,9 | 14,5 | **4,2** |

O que ele não faz: `fold` de garfos no mesmo laço, e `map` de função que o programa só conhece ao rodar.

Essas regras são locais: não pedem análise do programa inteiro nem um passe sobre a tape. Um `filter`, que a std ainda não
tem, seria a mesma promise com um `if` em volta.

**Os garfos.** Dois ramos que são `fold` sobre o mesmo array podem dividir o laço, porque a checagem já prova que nenhum
escreve. Com 8 somas sobre o mesmo array, um laço em vez de oito leva 78 ms em vez de 150. Fica para depois da cadeia, que é
mais comum.

**O corte por número de registradores** (N − 2) não entra. No protótipo, 16 somas num laço só levam 145 ms e o melhor corte, 169;
com 24, 204 e 247. Nos outros a conta é outra: com 24 somas, laços de 12 ganharam 21% no gcc; na v3 de hoje, com 8 somas, laços
de 2 ganharam 36%. Mas uma soma por laço custa de 1,8 a 2,4 vezes mais no protótipo, e perto de 4 no gcc. A backward manda para a pilha o que não
coube, e pronto. Reabre se um programa real perder com isso.

Medir isto achou um defeito do protótipo: a partir de 14 somas, o tempo saltava. Um valor que ia para uma variável na
pilha passava por dois lugares. Com uma condição a menos na backward, 16 somas foram de 1.053 para 145 ms. O programa que o guarda é
[many_sums.modal](../experiments/shuttle/regress/many_sums.modal).

### 4.3 Lanes e núcleos

**Uma versão só, de 128 bits.** O texto do dono e a primeira versão deste documento pediam AVX2 com escolha na partida. São duas cópias
de cada laço e um teste. Mas todo x86-64 tem lanes de 128 bits (SSE2), sem perguntar nada. Nesta máquina a versão única chega perto da
larga: `chain` leva 4,2 ms no protótipo; o mesmo laço já juntado, no `gcc -O3 -march=native`, de 3,9 a 5,1 conforme o texto em C; e o
melhor que escrevi à mão com AVX2 daria 3,5. A versão única é uns 20% mais lenta nesse laço, o único que comparei, em troca de menos código em cada um.

- O custo é de 459 bytes em 34 programas, 6% do código. Quando a conta de voltas é múltipla de 4, o laço comum some.
- Este processador divide AVX2 em duas metades. Em um que não divide, a faixa larga pode dar até o dobro, e eu **não medi**. Por
  isso a versão larga fica como opção pedida, nunca de graça no arquivo.
- Hoje entram somas de `u32` e `i32`, para 32 ou 64 bits, e escrita elemento a elemento, com número de voltas conhecido.

Juntar os laços sem lanes pode até perder: com três laços simples, `gcc -O3` sem AVX2 põe cada um em lanes e leva 128 ms; o laço
único dele leva 150. Por isso as duas coisas andam juntas. O teto, escrito à mão em C com AVX2:

| ns por elemento | três laços | um laço | um laço em lanes | e 4 núcleos |
|---|---|---|---|---|
| 1.000 elementos | 1,02 | 0,47 | 0,18 | não vale: acordar threads custa mais |
| 300 mil | 1,19 | 0,46 | 0,18 | 0,05 |
| 8 milhões, fora do cache | 1,49 | 0,49 | 0,25 | 0,12 |

O laço que uma promise cria é independente **por construção**: cada volta escreve só o seu elemento, e o gate sabe disso
sem que ninguém diga. Ele pode ir para lanes sem forma nova na linguagem. O `fold` só pode se a conta aceitar trocar de
ordem, como a soma de inteiros. O laço escrito à mão com voltas independentes continua precisando de uma forma escrita, que é
decisão sua.

## 5. A memória

### 5.1 A do compilador

A regra: **a memória de compilar é uma conta que se escreve antes**, e não o que sobrou de estruturas guardadas.

| O que fica | Quanto | Por quê |
|---|---|---|
| o texto | o tamanho dele | as mensagens apontam para ele |
| cada função | **64 bytes**, uma linha de cache | eram 112. O tamanho é conferido na compilação do compilador |
| a tabela de nomes | 8 bytes por lugar, de 2 a 4 lugares por nome | eram 16. Guarda meio hash; o nome inteiro se confere uma vez |
| a tape de um corpo | uma por operário, usada de novo | nunca há tape do programa inteiro |
| a tape de função curta | até 40 linhas de 16 bytes | é o que os outros copiam |
| os holes, as paradas e as distâncias | de 4 a 12 bytes cada | são o que o finish preenche |
| onde está cada função, só com `--out` | 40 bytes | para levar só o que `main` alcança |
| os bytes de máquina | o tamanho deles | |

Outras duas regras saíram da medida. O que cresce **reserva endereço e só ocupa o que escreve**: a tabela de funções crescia
copiando a si mesma, e no pico havia mais de uma. E página de 2 MB só para quem vai enchê-la.

| MB no pico, um operário | protótipo antes | protótipo agora | v3 (`--run`) |
|---|---|---|---|
| 54 mil funções, 3,4 MB de texto, até o executável | 23,1 | **15 a 19** | 190 |
| 4 mil funções grandes, 3,9 MB, até o executável | 12,0 | **10,8** | 155 |

O tempo não piorou. O pico varia de uma rodada para outra porque o Linux dá páginas de 2 MB quando quer. Na v3 o que mais ajuda é não guardar a forma do programa: enquanto houver uma do programa inteiro, a
memória cresce com ele. O protótipo guarda menos fatos que a v3 precisa guardar, então 15 MB é o piso, e não a meta (§8).

### 5.2 A do programa

O promised array é o maior ganho: em `chain` a pilha cai de 12.008 para 4.008 bytes, porque dois dos três arrays não chegam a
existir. Isso não é limpeza calada: é um valor que ninguém lê, como uma conta que se dobra. O `--audit` deve mostrá-lo (**desenho**).

Já a arena que vira pilha sozinha não rende:

| ns para tomar 4 KB, usar e devolver | |
|---|---|
| pilha | 32 |
| uma região usada de novo | 32 |
| `malloc` | 51 |
| pedir ao sistema e devolver (`mmap`, `munmap`) | **2.512** |

O que custa é pedir ao sistema toda vez, e quem já tem uma região não paga isso. Promover a arena não ganha nada **sobre a
região usada de novo**, e traz três problemas:

- muda memória de lugar sem uma linha escrita, contra a sua regra;
- arena não é da linguagem: é uma struct que o programa escreve. O compilador teria de reconhecê-la pelo jeito;
- 4 KB não é um limite seguro em si. A L1 daqui tem 32 KB, e a pilha de uma placa pode ter 2.

**O que entra (desenho):** a mesma análise, a serviço de quem escreve. O `--audit` ganharia uma parte assim:

```
memory that never leaves its function
  main.modal:12  buf  at most 4096 bytes: `[4096]u8 buf` would do
```

O `--audit` conta e sugere, e mostra a pilha do caminho mais fundo até `main`, com um limite que você escreve no
`build.modal`. A std passa a receber a região em vez de pedir memória a cada `vec`.

## 6. O programa entregue

### 6.1 O tamanho

O protótipo grava um executável completo, sem ligador e sem libc (`--out`). O arquivo é uma soma de partes, e cada parte tem de se explicar:

| `chain`, 1.136 bytes | | A regra |
|---|---|---|
| cabeçalhos | 232 | três; dois quando o programa não imprime nem escreve em memória fixa |
| helpers da casa: imprimir, parar, sair | 500 | **só as que o programa usa**: `hello` leva 88; quem só imprime números, 227 |
| código | 370 | **só as funções a que `main` chega** |
| dados | 18 | zeros não vão para o arquivo |
| lugares que podem parar | 16 cada | posição, linha, coluna, tamanho do array. A frase é uma só |

O caminho do texto também vai no arquivo quando há mensagem a dar: compilar de outra pasta muda o tamanho em algumas letras.

Em 34 programas dá **27.282 bytes, contra 38.192 da v2 nativa (29% menos)**. O maior ganho é em `chain`, de 3.906 para 1.136. Cada um diz o
mesmo que rodando da memória, e o arquivo é igual com um ou três operários.

**A pilha.** Um processo recebe 8 MB. Se `main` alcança uma função que pode chamar a si mesma, ou quadros que somem mais de 4 MB, o
programa pede 64 ao começar e sabe dizer «the stack is full» com a linha da função. Custa 333 bytes, e só nesses: `fib` tem 894, e na v2, 1.038.
Os outros confiam nos 8 MB: com um `ulimit -s` muito menor, um array local de 2 MB derruba o programa sem mensagem.

**Copiar encolhe.** Copiar funções curtas parecia trocar tamanho por velocidade. Medido, o código vai de 8.472 para 7.844 bytes: a cópia
costuma ser menor que a chamada, e a função original some quando ninguém mais a chama.

**Onde perdemos.** O `gcc -Os` ainda faz o código 7% menor (7.308 bytes). E 7 dos 34 arquivos são maiores que os da v2, como `hello`, com 346 bytes contra
234. A v2 faz a conta inteira na compilação quando o programa não lê nada de fora, e grava só o texto pronto; e não junta a saída num
bloco antes de escrever. O tamanho citado no texto do dono, 234 bytes, é esse, e a v2 já chega nele. O protótipo não faz isso.

### 6.2 Sem compilador dentro

O micro-compilador de 12 KB contradiz a decisão 13 e seria dez vezes o arquivo de `chain`. E a correção proposta, trocar a
página de escrita para execução com `mprotect`, falha
justamente onde mais importa: com `PR_SET_MDWE` ligado, o Linux responde «Permission denied». Duas vistas da mesma memória
funcionam, mas isso serve ao desenvolvimento, e não ao entregue.

O bom da ideia é usar o que só se sabe ao rodar. Dá para ter quase tudo sem escrever código. As quatro linhas são **desenho**; o ganho foi medido em C, fora do protótipo:

| O que só se sabe ao rodar | O que entra | Medido |
|---|---|---|
| um divisor que não muda no laço | o gate prepara o inverso antes do laço. **Feito na v3 em 28/12, só sem sinal** | em C: 4,95 ns por divisão → **0,86**. Na v3, o laço inteiro: 7,5 → 1,8 ns por volta |
| o tamanho dos dados | duas versões prontas do laço, escolhidas por fatia | já aceito: [v3.md](v3.md) §9 e passo 9 |
| que processador é | uma versão só, de 128 bits. A larga, com escolha na partida, só a pedido | §4.3 |
| por onde o programa passa mais | perfil gravado **a pedido**, que você lê, e a próxima compilação usa | não medi com perfil. Escolhendo à mão a melhor opção de cada programa, a distância do `gcc -O2` cai de 1,4 para 1,2 vez |

O que se perde é o caso em que um valor lido ao começar simplifica o programa inteiro, como a tabela de um interpretador.
Aí um JIT ganha, e nós não. Reabre se aparecer um programa seu assim, e com o seu sim.

## 7. As leis

As sete de [arquitetura.md](arquitetura.md) §5.3 continuam. Entram seis:

| | Lei | Como se cobra |
|---|---|---|
| 8 | Toda otimização é uma regra no gate, uma escolha da backward, uma conta no fechamento do laço ou um campo do card | revisão: um passe novo tem de provar que vale |
| 9 | Desistir não deixa rastro: a tape volta ao tamanho de antes | a mesma saída com a tentativa ligada e desligada |
| 10 | Limite se conta em linhas e voltas, nunca em tempo | os mesmos bytes em outra máquina e com outro número de operários |
| 11 | A memória de compilar é uma conta escrita, a de §5.1. Do programa inteiro só ficam fichas e números, nunca a tape nem outra forma dele | `criteria.py`, pico em MB; o tamanho da ficha é conferido ao compilar |
| 12 | Só vai para o arquivo o que `main` alcança, e cada parte dele aparece no `--stats` | a soma das partes é o tamanho do arquivo |
| 13 | Uma segunda versão do mesmo código só a pedido | `size.py`, com e sem lanes |

## 8. O caminho

Os passos V0 a V6 são os de [arquitetura.md](arquitetura.md) §11. O que entra de novo está em negrito. Cada passo vale sozinho, e o
compilador de hoje nunca deixa de funcionar. As metas são para a v3, e são mais folgadas do que o protótipo já fez.

| | Passo | Fecha quando |
|---|---|---|
| **V0** | corrigir a cópia de um parâmetro que muda depois, que dava **conta errada** na v3 | **feito em 28/12**: v3 igual à v2 |
| **V1** | a backward no lugar de `regs.c` e `x64.c` | **feito em 28/12**: `calls` de 562 para 250 ms (até 270), sem programa diferente; gerar 4% a 6% mais lento (até 10%). As medidas estão em [v3.md](v3.md) §8, e as provas em [v3-resultados.md](v3-resultados.md), 5e |
| **V2** | o gate: dobra, repetição, prova, cópia, **argumento conhecido e divisor preparado** | **feito em 28/12**: `tiny` 206 ms (até 400), `known_argument` 52 (até 60), compilar não ficou mais lento (até +2%). As medidas estão em [v3.md](v3.md) §8, e as provas em [v3-resultados.md](v3-resultados.md), 5f |
| **V2b** | **o promised array** | **`chain` de 293 para até 25 ms; as mesmas mensagens em programas que param no meio. Provado: 14,5** |
| **V3** | o finish: programa guardado, **e o executável só com o que `main` alcança** | **feito em 30/12**: `reached` guardado em 1,75 ms no melhor caso, mediana de 1,8 a 3,0 (até 2); 147.594 bytes contra 632.146 da v2 em 241 programas, nenhum maior e um empate. As provas estão em [v3-resultados.md](v3-resultados.md), 5g |
| **V3b** | **lanes nos laços do gate** | **`chain` até 8 ms, uma versão só. Provado: 4,2** |
| **V4** | o card e o closing reunidos; **o `--audit` da memória** | menos linhas, e os furos de §13 de lá fechados |
| **V4b** | **a memória: ficha de 64 bytes, tabelas que não se copiam** | **`reached` de 190 para até 90 MB; é estimativa, porque a v3 ainda guarda a forma do programa inteiro** |
| **V5** | a forward escreve a tape direto. É a travessia, que você adiou | só com os números de V4 na mão |
| **V6** | arm64 | os testes do x86-64 |

A edição por função (§3) entra no processo aberto depois de V2, junto com o índice de nomes (6e).

### 8.1 O que ainda entra da CRMA, peça por peça

A primeira leitura deixou passar partes do texto do dono, ou as citou sem lhes dar um passo. As três primeiras entraram na v3
com o V2, em 28/12. As outras são **desenho**, nenhuma está no protótipo, e cada uma é uma mudança numa peça que o Tear já tem:

| Peça do Tear | O que entra | No lugar de quê | O que se sabe | Passo |
|---|---|---|---|---|
| **gate** | (ideia 2) **rodar a chamada na compilação** quando a função é pura e todos os argumentos são conhecidos, mesmo com laço e com chamadas dentro | da chamada. **Feito, por um caminho menor**: `mir/known.c`, e não o `vm.c`, que precisa do programa inteiro pronto. Só entra função que mexe apenas no que recebe e na memória dela. O limite conta linhas (2.048 por chamada, 8.192 por função compilada), e não segue o `build.modal` | em 142 de 1.149 chamadas dos exemplos (12%) tudo é conhecido e a cópia não alcança. É por fazer contas assim que a v2 ganha em 7 dos 34 arquivos. Na v3, nos programas de teste, das 1.010 chamadas que sobravam depois das cópias, 101 passaram a ser feitas na compilação | V2, feito |
| **gate** | (2) **a struct com um campo conhecido e a fatia de tamanho fixo**: dentro da cópia, cada campo é um valor | de tratar a struct como memória. **Feito para a struct**: zerar e copiar guardam o que se sabe de cada campo, e a que ninguém lê some. **A fatia, não** | na função principal de `known_fields.modal`, de 335 para 235 linhas de MIR | V2, a struct |
| **gate** | (3) **o array local pequeno, lido só por índices conhecidos, vira registradores** | do lugar dele na pilha. Nenhuma memória muda de dono. **Feito** | não medi o ganho em tempo | V2, feito |
| **gate** | (4) **os `fold` irmãos e os ramos do garfo num laço só** | de um laço para cada um | 8 somas: 150 → 78 ms, com o laço escrito à mão | V2b |
| **gate** | (4) **`filter`**: a mesma promise com um `if` em volta | de nada: a std não tem `filter`, e pôr é decisão do dono | não medi | depois de V2b |
| **closing** | (3) **o teto de pilha por caminho até `main`**, escrito no `build.modal`: quem passa dele não compila | da lista de recursões do `audit.c`, que não soma bytes | o protótipo já soma o caminho mais fundo ao gravar o executável | V4 |
| **faces** | (1) **um hash por função**: depois de um `git checkout`, só se refaz a função cujo texto mudou | de recomeçar do zero, que é o que o `again.c` faz hoje quando muda mais de um corpo; o protótipo compara o arquivo pelas duas pontas | nos últimos commits daqui, 95 arquivos: entre as pontas há 393 pedaços, e só 248 são novos. São 8 bytes por função | com 6e |
| **finish** | (5) **a versão pronta para um valor comum**, escolhida por um teste na entrada, a pedido e a partir do perfil | do JIT dentro do programa | não medi | depois de V3 |

O motor não muda em nenhuma. Continuam fora: o anel de memória e as edições por símbolo (§3), a comparação de estados (§4.1) e o corte em
N − 2 registradores (§4.2), a arena que muda de lugar sozinha (§5.2) e o compilador dentro do programa (§6.2).

**O que faria desistir:** o gate precisar olhar para a frente mais do que contar nomes, ou compilar `reached` ficar mais de 2% mais
lento. No protótipo nenhuma das duas aconteceu.

## 9. O que pode dar errado

- **O que a revisão achou.** Dois turnos de revisão, com programas dirigidos, tiraram do protótipo contas erradas que milhares de
  programas aleatórios não tinham mostrado. Nas lanes, o contador do laço somado como se fosse o mesmo número quatro vezes. Na
  promise, um `fold` cujo primeiro valor mudava o que ela ia ler. Na cópia, conversões perdidas. E uma divisão por 1 que apagava a proteção de outra,
  texto impresso fora de ordem, e o executável sem pilha para recursão funda. Tudo foi corrigido e virou programa em `regress/`, e os
  geradores aprenderam a escrever essas formas. O segundo turno ainda achou erro (`u32(u64(a + b))` de
  números de 8 bits), e não houve um terceiro: pode haver mais. **Espere o mesmo na v3**: a cópia e as lanes entram com gerador próprio, ou não entram.
- **O juiz também erra.** O código nativo da v2 perde o valor de uma função copiada com duas saídas
  ([two_ways_out.modal](../experiments/shuttle/defects/two_ways_out.modal) dá 7 em vez de 28). A v2 por C e a v3 acertam. Em `x := parâmetro` que muda depois, quem errava era a v3 (V0, corrigido em 28/12).
- **Onde o gcc ainda ganha.** `fib` 3,3 vezes (ele abre a recursão), `coll` 2,9, `lift` 1,6, `nest` 1,2, e `known_argument` por resolver a
  soma com uma fórmula. Nenhuma das cinco ideias toca nisso. É trabalho da backward, no passo V1 e depois dele.
- **A promise** foi provada só com números e arrays de tamanho fixo. Com structs, uniões e posse, a regra de quem escreve em `xs`
  por outro caminho é onde eu procuraria erro primeiro.
- **O executável gravado** é só para Linux em x86-64. O mesmo `fib` leva de 164 a 184 ms conforme onde a função cai no arquivo, e não achei
  alinhamento que resolva sempre.
- **A cópia de funções com laços** não existe no protótipo: só entram corpos curtos.
- **O fator de 70 vezes em `chain` é contra a v3, que ainda não tem as otimizações do meio.** Contra a v2 nativa são 9; contra o
  `gcc -O3`, 1,9; e contra ele com os laços juntados à mão, 1,2.
- **Os quatro núcleos** são C escrito à mão, e o ganho vai de 13 a 26 vezes conforme o tamanho do array.
- **O protótipo só tem o núcleo da linguagem.** Structs, uniões, posse e erros estão estudados em
  [arquitetura.md](arquitetura.md) §6, e não provados.
- **Nada disto é inédito.** Juntar `map` e `fold` existe em Haskell, Futhark e nos iteradores do Rust; cópia com argumento
  conhecido, em todo compilador grande. O que é nosso é caber num gate só, sem fila de passes, e valer também na edição.

## 10. À espera do dono

| | Pergunta | O que proponho |
|---|---|---|
| 1 | **Começo V0 e V1 na v3?** E V2? E V3? | respondido em 28 e 30/12: sim, aos quatro. Estão feitos |
| 2 | A arena segue sendo sua, com o `--audit` mostrando, em vez de virar pilha sozinha? | sim, pela regra de memória |
| 3 | O entregue segue sem compilador dentro? | sim, é a decisão 13 |
| 4 | Uma versão só das lanes, de 128 bits, com AVX2 a pedido? | sim: menos código em cada laço, e uns 20% mais lento no único laço comparado |
| 5 | A forma escrita do laço paralelo | pode esperar: os laços do gate não pedem forma nova |

## 11. Para repetir

De `experiments/shuttle`, com `modal` e `modal3` feitos na raiz:

```bash
gcc -O2 -std=gnu2x -pthread shuttle.c -o shuttle && gcc -O2 -std=gnu2x -pthread claims/claims.c -o claims/claims
```

```bash
claims/claims chain
```

`chain` pode ser trocado por `region`, `divide`, `seal` ou `text ARQUIVO`. Os outros:

```bash
python3 claims/fuse.py ./shuttle ../../modal3
```

```bash
python3 claims/std.py ../../modal ../../modal3
```

```bash
python3 claims/known.py ../../modal ../../examples/run/*.modal
```

```bash
python3 claims/touched.py
```

Os três critérios, lado a lado (o último argumento é a pasta onde `gen.py` escreveu `reached` e `k32`):

```bash
python3 criteria.py ../../modal3 ../../modal ./shuttle PASTA
```

```bash
OPTS=",--no-inline,--no-lanes" EACH=1 python3 size/size.py ../../modal ./shuttle ../../examples/run/*.modal ../../examples/*.modal ../../examples/budget/*.modal claims/*.modal programs/*.modal regress/*.modal
```

As provas, contra a v3:

```bash
python3 promise.py ../../modal3 ./shuttle 300
```

```bash
V2=../../modal python3 known.py ../../modal3 ./shuttle 500
```

Em `known.py` a v2, por C, decide quando a v3 fica sozinha: era o defeito do passo V0, corrigido em 28/12.

```bash
sh size/deliver.sh ./shuttle programs/*.modal regress/*.modal
```
