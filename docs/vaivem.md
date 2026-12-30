# O shuttle por dentro, e ao lado do JIT, do AOT e do corte comum

Status: 28/12/2026. Resposta às perguntas do dono sobre o desenho de [arquitetura.md](arquitetura.md): como ele
funciona em detalhe, quanto é melhor que um JIT e que um compilador AOT, e no que supera a divisão em frente, meio e
fundo.

Tudo que é número daqui foi medido nesta máquina (Ryzen 3 3200G, 4 núcleos, Linux) e se repete com os comandos de §10.
O que veio de leitura tem o link. O shuttle medido é o **protótipo** de
[experiments/shuttle](../experiments/shuttle/README.md): números, laços, funções, arrays e moldes. Ele não tem
structs, uniões, posse, garfos nem erros, e **checa muito menos** que a v3, o gcc e o clang. O que isso muda na
comparação está dito em cada lugar, e reunido em §9.

## 1. A resposta curta

**São duas perguntas diferentes.** AOT e JIT dizem **quando** compilar: antes de entregar, ou durante a execução.
Frente, meio e fundo dizem **como dividir** o trabalho. Os dois mundos usam a mesma divisão por dentro: o clang (AOT)
e o V8 (JIT) leem o texto, passam por formas do meio e geram código.

O shuttle responde à segunda pergunta. Ao responder, muda a primeira: compilar uma função fica tão barato que não é
mais preciso escolher entre compilar antes ou compilar só o que esquenta. Compila-se tudo, toda vez, antes da primeira
chamada.

| | AOT com otimização | JIT | Shuttle |
|---|---|---|---|
| Do texto à resposta, programa pequeno | 47 ms (`gcc -O2`), 61 (`clang -O2`) | 2,9 (LuaJIT); 8,5 (Bun) e 32 (Node), em `coll` | **2,3 ms** |
| Do texto à resposta, 54 mil funções | 14 s (`clang -O2`), 9,3 s (`gcc -O2`) | 149, 570 e 880 ms | **82 ms**; 40 com 4 operários |
| Editar uma função de 54 mil, até o programa terminar | de 66 a 91 ms (`gcc -O2`, 540 arquivos) | de 157 a 832 ms, rodando tudo de novo | **2,5 ms** |
| Primeira chamada de uma função | na velocidade final | de 12 a 58 vezes mais lenta que a estável | na velocidade final, por construção |
| Tempo do código pronto (menor é melhor; shuttle = 1) | **0,73** (`gcc -O2`), **0,63** (`clang -O2`) | do texto: 3,5 (LuaJIT), 2,7 (Node), 2,6 (Bun) | 1; o `gcc -O1` dá 1,24 |
| Memória do processo, programa mínimo | 1,7 MB | 2,8, 30 e 42 MB | 1,7 MB |

Em uma frase para cada um:

- **Contra o JIT que parte do texto** (LuaJIT, JavaScript): ganha em quase tudo que medi. Não tem aquecimento, o
  código é mais rápido e gasta menos memória. Perde quando a informação só existe durante a execução (§6.3). Contra um
  bom JIT que recebe tipos prontos (wasm), a vantagem no código cai para perto de 1,3 vez. E, se o wasm já vem
  otimizado pelo clang, quem ganha é o JIT (§6.2).
- **Contra o AOT:** compila dezenas a centenas de vezes mais rápido, e o código fica **no nível do `gcc -O1`, abaixo
  do `-O2`**. Para a entrega que precisa do último pedaço de velocidade, a saída em C continua existindo.
- **Contra frente, meio e fundo:** escrevi o mesmo compilador dos dois jeitos e medi (§4.3). Com frente, meio e fundo ele
  leva **de 1,37 a 1,49 vez o tempo de compilar**. O programa pronto sai com a **mesma velocidade**, na média. Então a
  estrutura compra tempo de compilar e menos código, e não um programa mais rápido. O resto da distância para o gcc e o
  clang vem, acredito, do tamanho deles. Isso eu não isolei.

### Palavras usadas daqui em diante

| | |
|---|---|
| **tape** | a lista de instruções de uma função, em linhas de 16 bytes. É a única forma entre o texto e o código |
| **a forward**, **a backward** | escrever a tape lendo o texto; ler a tape de trás para a frente escrevendo o código |
| **face** | nome, parâmetros e resultado de uma função: o que as outras precisam saber dela |
| **operário** | uma thread do compilador |
| **molde** | função que se copia por tipo, como `max(T)` |
| **MIR**, **rebaixar** | a forma do meio da v3, e a tradução da árvore para ela |
| **passos V0 a V6** | o plano para levar isto à v3, em [arquitetura.md](arquitetura.md) §11 |

Os programas de medida são curtos, e cada um puxa por uma coisa:

| | |
|---|---|
| `fib` | recursão dupla |
| `nest` | um laço que chama uma função curta com um `if` |
| `calls` | o mesmo, com mais valores vivos ao mesmo tempo |
| `tiny` | funções de uma conta só, num laço |
| `coll` | a sequência de Collatz: recursão no fim da função e um desvio difícil de prever |
| `array` | percorrer 100 mil números com um `if` |
| `tail` | recursão no fim da função, 100 milhões de vezes |
| `lift` | dois laços, com contas que não mudam dentro deles |
| `reached`, `k32` | para o compilador: 54 mil funções de uma linha, e 4 mil de 32 variáveis |

## 2. O que AOT, JIT e o corte comum estão resolvendo

### 2.1 AOT e JIT são duas saídas para o mesmo problema

O problema é que compilar bem é caro. Aqui, uma função de 34 linhas custa, em tempo de processador:

| µs por função | de 1 linha | de 34 linhas |
|---|---|---|
| **shuttle** | 1,0 | 16,1 |
| v3 | 6,8 | 81,6 |
| `clang -O0` | 63,1 | 450 |
| Zig, depuração | 56,1 | 655 |
| `clang -O1` | 259 | 1965 |
| `clang -O2` | 293 | 2143 |
| Go | 267 | 1700 |
| `gcc -O0` | 304 | 2594 |
| `gcc -O1` | 773 | 5200 |
| `gcc -O2` | 840 | 5531 |

Com esses preços, sobram duas saídas:

- **AOT: pagar tudo antes.** Quem roda recebe o código pronto e rápido. Quem desenvolve espera. E o compilador não
  sabe nada do que vai acontecer na execução.
- **JIT: pagar só pelo que esquenta.** O programa começa num modo lento, conta quantas vezes cada função roda, e
  compila as mais usadas enquanto anda. Em troca, carrega o compilador junto, gasta memória, e demora a chegar na
  velocidade final.

Quase toda a maquinaria de um JIT existe por um destes dois motivos: **compilar é caro** ou **os tipos não são
conhecidos**.

| Peça de um JIT | Por que existe | No Modal com o shuttle |
|---|---|---|
| interpretador ou primeiro nível | começar sem esperar o compilador bom | não precisa: o código sai antes da primeira chamada |
| contadores em cada função e laço | achar o que vale o preço de compilar bem | não precisa: compila-se tudo |
| trocar de código no meio de um laço | sair do modo lento sem esperar o laço acabar | não há modo lento |
| guardas e volta atrás | o tipo suposto pode estar errado | os tipos são escritos ou deduzidos antes |
| memória de código com descarte | guardar várias versões de cada função e o código que conta. O HotSpot [multiplica por 5](https://docs.oracle.com/en/java/javase/21/vm/java-hotspot-virtual-machine-performance-enhancements.html) a área reservada para código quando usa níveis | uma versão só |

Se compilar uma função de uma linha custa 1 a 1,5 µs, as duas saídas perdem o motivo. É a frase do item 4 do seu
plano, «velocidade de AOT puro com a capacidade dinâmica de JIT», e a medida mostra até onde ela é verdade: dinâmica
em desenvolvimento, sim; velocidade de AOT no nível `-O1`, sim; no nível `-O2`, ainda não.

### 2.2 Frente, meio e fundo resolvem outro problema

O corte foi feito para juntar muitas linguagens a muitas máquinas: com um meio comum, `N` linguagens e `M` máquinas
pedem `N + M` peças, e não `N × M`. Para quem tem isso, é a escolha certa, e é por isso que o LLVM existe.

O Modal tem uma linguagem e duas máquinas. Ele paga o preço do meio comum (converter, percorrer, perguntar de novo) e
não usa a vantagem. O estudo dessa conta na v3 está em [arquitetura.md](arquitetura.md) §2.

## 3. Por dentro: uma função do começo ao fim

Esta função é pequena e usa quase tudo:

```
side(k: u32): u32 { return k * 4 + 2 }
area(w: u32, h: u32): u32 { return w * h }
[8]u32 xs

demo(n: u32): u32 {
    u32 a = area(side(3), side(3))
    u32 t = 0
    for i: 0..7 { t = t + xs[i] * a + n * 6 }
    return t
}
```

### 3.1 A forward: do texto à tape

A forward lê as palavras da esquerda para a direita. Não monta árvore. Cada conta que ela termina de ler passa pela
**gate da tape**, uma função só (`op2`), que faz quatro perguntas nesta ordem e para na primeira que der certo:

1. Os dois lados são números? Então faz a conta agora. Nada é escrito.
2. É uma conta que não muda nada (`x + 0`, `x * 1`), ou tem uma forma mais barata (`x * 8` é deslocar 3)?
3. Uma das últimas linhas já é esta mesma conta? Então usa aquela.
4. Nada disso: escreve uma linha de 16 bytes.

Cada linha tem um número, e é por ele que as outras a usam. Abaixo, `L7` quer dizer «o resultado da linha 7».

O que acontece em `demo`, na ordem:

| O que a forward lê | O que ela faz | Linha escrita |
|---|---|---|
| `side(3)` | `side` é curta: relê a tape dela com `k = 3`. `3 * 4` é 12, `12 + 2` é 14 | nenhuma |
| `side(3)` | o mesmo | nenhuma |
| `area(14, 14)` | relê a tape de `area`: `14 * 14` é 196 | nenhuma |
| `u32 a =` | `a` nasce valendo 196 | 1 `SET a = 196` |
| `for i: 0..7` | anota que `i` nunca passa de 7 | 2 e 3 `SET`, 5 `HEAD`, 6 `TOP` |
| `xs[i]` | `i` vai até 7 e `xs` tem 8: o índice está provado | 7 `LDX xs i`, **sem o teste de limite** |
| `* a`, `t +` | contas comuns | 8 `MUL L7 a`, 9 a 11 |
| `n * 6` | conta comum | `MUL n 6` |
| `}` | o laço fechou. A forward olha as linhas dele outra vez: `n * 6` dá sempre o mesmo, então sobe para antes da entrada | ela vira a linha 4 |
| | e escreve o que o laço precisa manter, do menos para o mais usado | 13 a 17 `KEEP`, 18 `BACK` |

São três chamadas que sumiram, um teste de limite que sumiu e uma conta que saiu do laço, sem nenhum passe sobre a
função inteira. Nenhuma dessas coisas sabe das outras: a cópia de `side` só relê linhas pelo gate, e foi o gate que
fez a conta.

### 3.2 A backward: da tape ao código

A backward lê a tape da última linha para a primeira e escreve o código também de trás para a frente. Ela tem uma regra
só: **a primeira vez que vejo um valor é a última vez que ele é usado.** Nesse momento ele ganha um registrador.
Quando ela chega à linha onde ele nasceu, o registrador volta a ficar livre.

Isto é o que `steps.c` imprime para `demo`, com as linhas sem código juntas. Leia de cima para baixo, que é a ordem em
que a backward anda:

| Linha | Quem está em cada registrador | O que se escreve | O que foi decidido |
|---|---|---|---|
| 20 `RET t` | `rcx=t` | `mov rax, rcx` · `ret` | `t` é visto pela primeira vez: ganha `rcx` |
| 18 a 13 `BACK`, `KEEP` | `rcx=t rsi=i rdi=&xs r8=a r9=L4` | | **o laço ainda não foi escrito, e já se sabe o que ele mantém.** Os cinco ganham registrador aqui e não o perdem até a entrada |
| 12 `NEXT i 7` | os mesmos | `cmp rsi, 7` · `lea rsi, [rsi+1]` · `jne L` | |
| 11 `SET t = L10` | `L10` também em `rcx` | | a soma nasce já no lugar de `t`: nenhuma cópia |
| 10 `ADD L9 L4` | `L9` em `rcx` | `add ecx, r9d` | quem morre na conta dá o registrador ao resultado |
| 9 `ADD t L8` | mais `r10=L8` | `add ecx, r10d` | |
| 8 `MUL L7 a` | mais `r10=L7` | `imul r10d, r8d` | |
| 7 `LDX xs i` | os cinco | `mov r10d, [rdi+rsi*4]` | somar e multiplicar o endereço cabe na própria leitura |
| 4 `MUL n 6` | `r9=n` | `imul r9d, r9d, 6` | fora do laço |
| 3 a 1 `SET` | vão se esvaziando | `xor esi, esi` · `xor ecx, ecx` · `mov r8d, 196` | |

As perguntas «até quando `t` vive?», «em que registrador?», «dá para juntar estas duas contas?» e «alguém ainda usa
isto?» são respondidas na mesma leitura, porque ler para trás é saber o futuro.

### 3.3 Por que o laço não estraga a ideia

Num laço, a última linha volta para a primeira. Quem lê para trás encontra o fim do laço sem saber o que o começo dele
vai querer. O jeito comum é supor, percorrer, corrigir e repetir até parar de mudar.

Mas a forward **já passou** pelo laço inteiro quando o fecha. Ela sabe tudo que veio de fora e foi usado lá dentro. Então
deixa um bilhete, as linhas `KEEP`, na única posição em que a backward o lê antes de precisar dele. É uma informação que
nasce no sentido em que é de graça, e é gasta no outro. É a peça central, e é o item 1 do seu plano.

### 3.4 E o `if`? E a chamada?

São as duas objeções óbvias a «uma regra só». Esta função tem as duas (`half` tem um laço, então não é copiada):

```
pick(a: u64, b: u64): u64 {
    u64 r = b
    if a < b { r = half(a) + b }
    return r * a
}
```

| Linha | Quem está em cada registrador | O que se escreve |
|---|---|---|
| 11 `RET L10`, 10 `MUL r a` | `rbx=a rbp=r` | `mov rax, rbp` · `imul rax, rbx` · e a saída |
| 9 `LABEL` | os mesmos | nada: **aqui os dois caminhos se juntam** |
| 7 `ADD L6 b` | mais `r12=b` | `add rbp, r12` |
| 6 `CALL half` | os mesmos | `mov rdi, rbx` · `call half` · `mov rbp, rax` |
| 4 e 3 `if a < b` | os mesmos | `cmp rbx, r12` · `jae` até a linha 9 |
| 2 `SET r = b` | `rbx=a r12=b` | `mov rbp, r12` |

- **O `if` não pede acerto nenhum**, porque um valor tem um lugar só a vida inteira. Os dois caminhos chegam à junção
  com `r` em `rbp`, e não há o que conciliar. O preço: `r12` fica ocupado também no caminho que não usa `b`. Num
  compilador comum isso é um passe que junta os dois lados e outro que tira as cópias que sobraram.
- **A chamada também já é conhecida.** A forward anota em que linhas há chamadas. Quando a backward vê `a` pela primeira vez,
  sabe que ele nasceu antes de uma chamada que ainda vai ler, e já escolhe um registrador que a chamada não estraga.
- **Quando faltam registradores**, o valor mora na pilha a vida inteira. Só os laços emprestam: na entrada, o que o
  laço mais usa vai para um registrador, e na saída volta.
- **Quanto espaço a função usa na pilha** só se sabe no fim. Quando o palpite erra, a backward dessa função é feita outra
  vez. Aconteceu com uma função em três dos nove programas.

### 3.5 O hole: chamada, edição, constante e arquivo são a mesma peça

Quando a backward escreve uma chamada para uma função que ainda não tem lugar, deixa quatro bytes vazios e anota «aqui
falta a distância até tal função». Isso é um **hole**. Cada uso dela muda só **quem a preenche e quando**:

| Situação | Quem preenche | Quando |
|---|---|---|
| compilar com vários operários | o finish, que põe as peças na ordem do texto | uma vez: 0,95 ms para 54 mil funções |
| editar uma função | o finish, só nas chamadas que apontam para ela | 0,04 ms |
| constante que chama uma função | o caminho lento, na primeira chamada | durante a compilação |
| programa guardado | ninguém: as distâncias são relativas e continuam certas | no `mmap` |
| função de C ou de Rust (**desenho**, o protótipo não faz) | o finish, com a tabela de holes que o objeto dela já traz | ao juntar |

Num compilador comum são cinco programas: o ligador, o recarregador de edição, o interpretador de constantes, o
carregador e o ligador dinâmico.

### 3.6 O que cada parte custa

`reached`, 54 mil funções, um operário:

| | ms | por função |
|---|---|---|
| ler o arquivo e achar as faces | 11,3 | 0,21 µs |
| a forward | 50 | 0,93 µs |
| a backward | 12,5 | 0,23 µs |
| acertar as distâncias | 0,95 | 0,02 µs |

Para ver qualquer função por dentro:

```bash
gcc -O2 -std=gnu2x -pthread -w experiments/shuttle/steps.c -o steps && ./steps experiments/shuttle/programs/calls.modal work
```

### 3.7 A construção: o que cada peça promete às outras

O desenho só fica de pé porque cada peça promete pouca coisa, e as outras contam com isso. Estas são as promises do
protótipo, e o que acontece quando uma falha:

| Peça | Recebe | Entrega | A promise | Se falhar |
|---|---|---|---|---|
| **o gate** (`op2`) | a conta, o tipo, dois valores | um valor: número, linha ou variável | nada entra na tape sem passar por ela | uma conta boba fica na tape. Lento, mas certo |
| **a linha** | | 16 bytes: a conta, o tipo, e até dois valores que ela lê | uma linha só lê linhas de cima; o que muda é variável, com nome próprio | a backward não acha quem fez o valor. Código errado |
| **a face** | os parâmetros e o resultado | o que a chamada precisa | quem chama não lê o corpo, fora a cópia anotada (decisão 18) | uma edição deixa alguém velho |
| **`KEEP`** | o laço que fechou | o que ele mantém, o mais usado por último | a lista é completa, também com o que saiu de um laço de dentro | um valor some no meio do laço. Código errado |
| **a backward** | a tape | uma peça de código | um valor tem um lugar só, do último uso ao nascimento; `rax` e `rdx` são de rascunho e não guardam nada de uma linha para outra | código errado |
| **o hole** | «aqui falta tal função» | quatro bytes preenchidos | só o finish sabe endereços | os bytes passam a depender de qual operário chegou antes |

A linha, no código:

```c
typedef struct { u8 op, ty, imm, cc; u32 a; i64 b; } Node; // 16 bytes; imm: b is a number, not a reference
```

**As falhas que tive mostram o risco de cada estrutura.** Escrever o gêmeo e comparar os dois achou um erro em cada um:

- **No shuttle**, a última promise da backward não valia num canto. Uma função que pode sair cedo faz essa saída antes de
  salvar registradores. Se ali havia uma divisão e a função tinha três parâmetros, a divisão estragava o terceiro, que
  ainda estava em `rdx`. O resultado saía errado sem aviso, e mais de 30 mil programas aleatórios não o tinham mostrado.
  Está corrigido. É o risco de juntar decisões: escolher o registrador e escrever a instrução no mesmo momento exige que
  a regra valha **sempre**.
- **No gêmeo**, o passe que apaga contas mortas apagou o valor inicial de um laço, porque a linha que avança o laço lê a
  variável dela sem dizer. É o risco de separar: cada passe precisa conhecer as exceções de todas as linhas.

**Uma otimização nova, nos dois.** «Multiplicar por 8 é deslocar 3» é uma linha de código em qualquer um. A diferença é
**quando** ela roda. No gate não há quando: vale para o que se escreveu, para a função copiada, para o molde e para a
constante. No gêmeo ela tem de vir depois de copiar funções, e outra vez depois de achar contas repetidas, porque cada
passe cria trabalho para o outro. Ele repete os dois até parar, no máximo quatro vezes. O preço do gate: ela só vê o
passado. O que só se descobre depois fica para trás, e a lista está em §4.2.

**A ordem em que eu construiria**, com o teste que fecha cada degrau. É a ordem da v3 também (V1 é a backward, V2 é o gate):

| | Degrau | Fecha quando |
|---|---|---|
| 1 | a tabela de operações e o codificador que escreve para trás | cada conta, em cada tipo e forma, dá o mesmo que a tabela |
| 2 | a backward para código reto: último uso, registrador, pilha | programas sem desvio iguais à v3 |
| 3 | `if` e junções: um valor, um lugar | o mesmo, com desvios |
| 4 | chamadas: registradores que sobrevivem, holes, saída cedo | recursão; mais valores que registradores; divisão com três ou mais parâmetros |
| 5 | laços: `KEEP`, registradores presos | `calls` e `nest` no nível do `gcc -O1` |
| 6 | o gate: contas, repetidas, índices | desligar cada uma não muda a saída |
| 7 | cópia pela tape, com quem copiou anotado | editar a função copiada é igual a compilar do zero |
| 8 | operários e o finish | os mesmos bytes com 1 a 8 |
| 9 | structs, uniões, posse, erros e garfos | é o que ainda não está provado (§9) |

## 4. Contra frente, meio e fundo

### 4.1 A mesma função pelos dois caminhos

`sum`, um laço de uma linha (`s = s + i * i + 1`):

| | clang `-O1` | gcc `-O1` | Shuttle |
|---|---|---|---|
| formas entre o texto e o código | árvore, IR, grafo de seleção, instruções de máquina, instruções finais | árvore, GIMPLE, RTL, texto do assembler | a tape |
| tamanho em cada uma | 54 nós, 30 linhas de IR, 42 de instruções de máquina, 19 de assembler | 185 arquivos de despejo, 11.277 linhas | 18 linhas |
| passes | 106 rodadas de passes e 55 de análises na IR; mais 124 na geração de código | 228 ligados, de 394 | duas leituras; as linhas do laço são olhadas mais uma vez ao fechá-lo |
| o que saiu | **uma fórmula: o laço sumiu** | o laço | o laço, com 7 instruções |

A última linha é tão importante quanto as outras. O clang descobriu que a soma tem fórmula fechada e apagou o laço. O
shuttle não faz isso e não pretende fazer. Muito trabalho do corte comum é desperdício para uma função dessas; um
pedaço dele, não.

### 4.2 Onde mora cada otimização

| Otimização | No corte comum | No shuttle | O que se perde |
|---|---|---|---|
| conta entre constantes | um passe, repetido depois de cada outro que cria constantes | no gate, ao escrever a linha | a que fica numa variável que pode mudar (`u32 c = 3`), mesmo que não mude; e a que só se descobre juntando dois braços de um `if` |
| conta repetida | um passe com tabela | no gate: olha as 12 últimas linhas | a que está mais longe, em outro braço ou sobre variável que pode mudar; e toda divisão |
| copiar função | um passe, com nova rodada dos outros | reler a tape dela pelo gate | só copia função de até 40 linhas de tape, sem chamada, laço, array nem divisão que possa parar o programa |
| tirar do laço o que não muda | um passe, com análise de laços | ao fechar o laço, olhando só as linhas dele | laço escrito com condição (só olha o `for i: a..b`), leitura de array, laço de mais de 512 linhas ou com muitos valores |
| teste de índice | um passe de intervalos | na forward: o `for` já diz até onde vai | quase todo o resto: `xs[i + 1]`, `xs[7 - i]`, o que um `if` já garantiu, fim que só se conhece rodando |
| conta que ninguém usa | um passe | a backward não escreve o que ninguém pediu | variável de laço que só alimenta a si mesma |
| até quando cada valor vive | repetir até estabilizar | é a ordem da leitura, mais a linha `KEEP` | |
| registradores | grafo ou intervalos | o primeiro uso visto de trás para a frente | um valor tem um lugar só a vida inteira, fora a troca na entrada e na saída de um laço |
| juntar instruções | um passe de seleção | a backward, que vê quem usa antes de quem faz | combinações raras |
| reordenar instruções | um passe | não faz | pouco num processador que já reordena sozinho; mais num simples |
| vetorizar, desenrolar, achar fórmula | vários passes | não faz | a distância para o `-O2` está quase toda aqui e em trocar desvios por contas (§5.2) |

### 4.3 Quanto vale a divisão, isolada: o mesmo compilador dos dois jeitos

Comparar com o clang não responde à pergunta, porque o clang é pesado por muitos motivos. Então escrevi o mesmo
compilador **com o corte comum**: [stages.c](../experiments/shuttle/stages.c). Ele aceita os mesmos programas e faz as
mesmas otimizações. O leitor de palavras, a tabela de operações, a linha de 16 bytes, o codificador, os operários e o
fim são **os mesmos, do mesmo arquivo**. Só muda o que está no meio:

| | Shuttle | O gêmeo, com frente, meio e fundo |
|---|---|---|
| frente | a forward lê e já escreve a tape otimizada | monta a árvore; anota nomes e tipos nela; rebaixa a árvore para a tape |
| meio | não há | copiar funções, contas entre constantes, contas repetidas (e volta às constantes enquanto aparecerem novas), índices provados, contas mortas, o que sai do laço |
| fundo | a backward escolhe o registrador e escreve | blocos, vida dos valores até estabilizar, intervalos, registradores em ordem; e só então escreve |

Os dois passam nos mesmos testes: 469 mil contas do codificador sem erro, e programas aleatórios iguais aos da v3 (§9).

**Compilar**, ms no relógio, o menor de 9 rodadas alternadas:

| | Shuttle | Gêmeo | O gêmeo leva |
|---|---|---|---|
| `reached`, só as funções | 60,1 | 97,1 | **1,62 vez** |
| `reached`, tudo | 75,5 | 112,3 | **1,49** |
| `reached`, tudo, 4 operários | 33,8 | 45,4 | 1,34 |
| `k32`, só as funções | 59,5 | 83,3 | **1,40** |
| `k32`, tudo | 63,4 | 87,1 | **1,37** |
| `k32`, tudo, 4 operários | 19,4 | 25,7 | 1,33 |
| memória, `reached` e `k32` | 21,4 e 12,0 MB | 21,5 e 12,1 | igual |

«Tudo» inclui ler o arquivo, achar as faces e juntar as peças, que são o mesmo código nos dois.

**O programa pronto**, ms:

| | `array` | `calls` | `coll` | `fib` | `lift` | `nest` | `tail` | `tiny` | média |
|---|---|---|---|---|---|---|---|---|---|
| Shuttle | 8,4 | 180,9 | 94,2 | 173,7 | 49,3 | 51,3 | 51,6 | 208,8 | |
| Gêmeo | 7,9 | 233,2 | 80,8 | 162,5 | 49,3 | 59,0 | 51,7 | 208,9 | |
| Gêmeo ÷ shuttle | 0,94 | 1,29 | 0,86 | 0,94 | 1,00 | 1,15 | 1,00 | 1,00 | **1,01** |

**A conclusão tem duas metades:**

- **A estrutura compila mais rápido.** Com o corte comum, o mesmo trabalho leva de 1,37 a 1,49 vez o tempo com um
  operário.
- **A estrutura não faz o programa pronto mais rápido.** Na média é empate. Em `calls` vi o motivo da diferença: a backward
  soma no próprio lugar, porque já sabe quem usa o resultado, e o gêmeo copia para outro registrador e precisa salvar um
  a mais. Já em `coll` os dois escrevem quase as mesmas instruções, e mesmo assim há 14% de diferença, que só pode vir de
  onde elas caem na memória. Então diferenças desse tamanho, para um lado ou para o outro, não provam nada.

**Para onde vai o tempo do gêmeo**, em parte do tempo gasto nas funções:

| | Frente: árvore, nomes e tipos, rebaixar | Meio: os passes | Fundo: vida e registradores | Escrever o código |
|---|---|---|---|---|
| `reached` | 39% | 36% | 11% | 14% |
| `k32` | 56% | 22% | 12% | 10% |

Escrever o código é barato. O caro é passar várias vezes pela mesma função: o gêmeo anda por ela umas dez vezes, e o
shuttle, duas. A versão anterior deste texto estimava de 26 a 44% com sete passes que só perguntavam
([classic.c](../experiments/shuttle/classic.c)); o compilador inteiro confirma a ordem de grandeza, um pouco acima.

**O tamanho.** Sem contar espaços e comentários, a parte que muda tem 26 mil letras no shuttle e 33 mil no gêmeo: 1,3
vez.

E o outro lado, para não vender mais do que é: **a divisão não explica as cem vezes.** O gêmeo, com frente, meio e fundo,
também compila `reached` dezenas de vezes mais rápido que o clang `-O0`. O que afasta o LLVM e o gcc é, acredito, o
tamanho deles: formas que são objetos na memória, centenas de passes, muitas linguagens, muitas máquinas, e muito mais
coisa checada. E o gêmeo é meu: alguém melhor nisso talvez o fizesse mais rápido. Tirei dele o desperdício que achei, um
deles de 13% em `reached`.

**Depois das correções de 28/12** ([vaivem-100x.md](vaivem-100x.md) §6.1), nos dois, a diferença ficou de 1,31 a 1,45 vez para
compilar com um operário, e 1,02 no programa pronto ([structure-after.txt](../experiments/shuttle/rivals/results/structure-after.txt)).
Os outros números deste texto são de antes delas; elas custam uns 3% do tempo de compilar.

### 4.4 O que a divisão custa na v3, que é nossa

Aqui a conta é mais alta, porque a v3 converte de verdade entre formas. Por função de `reached`: 0,9 µs lendo, 1,6
checando, **3,4 rebaixando** e 0,6 no código. O rebaixamento pergunta de novo tipos e lugares que a checagem já sabia,
e apaga coisas que o fundo precisa outra vez. Um exemplo do nosso caso: a MIR não tem laços, só desvios. A v3 já gasta
uma passada para **reencontrar os laços** que o texto dizia com todas as letras (`src/v3/mir/regs.c`, até 28/12), e a backward
na v3 (passo V1, `src/v3/mir/backward.c`) ainda precisa dela.

Se o rebaixamento sumisse inteiro, a v3 iria de 6,5 para 3,1 µs por função: **2 vezes, e não 5**. É o que eu esperaria
com a linguagem inteira, e é a meta do passo V5.

### 4.5 O que ele dá além de tempo

- **Menos lugar para erro.** Uma otimização nova é uma pergunta a mais no gate ou na backward, e vale para o código
  escrito, para o copiado, para o molde e para a constante, sem saber deles. No corte comum ela é um passe, e alguém
  decide a ordem em que ele roda.
- **Menos código.** O protótipo tem 1,7 mil linhas, com o leitor, o gerador, a edição e o programa guardado. Na v3, só o
  rebaixamento tem 7.120. A comparação é torta, porque a v3 faz a linguagem toda; ela serve para o tamanho, não para a
  proporção.
- **Edição barata.** Uma função é uma tape e uma peça. Guarda-se pouco: as tapes das funções curtas e quem copiou cada
  uma. Mudar uma função comum refaz só ela. O pior caso que medi é uma função curta copiada por 20 mil: refazer todas
  leva de 9 a 11 ms.
- **Memória.** Uma tape por operário, usada de novo a cada função: 21 MB para 54 mil funções. A v3 usa
  168, o clang `-O0` 374, e o `gcc -O0` 1087.

### 4.6 Onde frente, meio e fundo são melhores

- **Muitas linguagens e muitas máquinas.** Um meio comum serve a todas. No shuttle, quem quer entrar usa o gate da
  tape e aceita as regras dela.
- **Otimização pesada.** Mais um passe é fácil de somar quando o tempo não importa. O shuttle só aceita o que cabe em
  duas leituras.
- **Trabalho em equipe.** Cada passe se testa sozinho, com uma forma na entrada e outra na saída. No shuttle, a forward
  junta leitura, tipos e otimização num lugar só. É o risco que mais me preocupa (§9).

## 5. Contra o AOT

### 5.1 O tempo de compilar

54 mil funções de uma linha, do texto à resposta:

|  | ms no relógio | vezes o shuttle | memória, MB |
|---|---|---|---|
| **shuttle** | 82 | 1,0 | 21 |
| **shuttle**, 4 operários | 40 | 0,5 | 20 |
| v3 | 386 | 4,7 | 168 |
| `clang -O0` | 3817 | 47 | 374 |
| `clang -O1` | 13.220 | 161 | 408 |
| `clang -O2` | 14.306 | 174 | 409 |
| `gcc -O0` | 18.715 | 228 | 1087 |
| `gcc -O1` | 7362 | 90 | 730 |
| `gcc -O2` | 9350 | 114 | 939 |
| Go | 12.949 | 158 | 1477 |
| Zig, depuração | 2294 | 28 | 416 |
| LuaJIT | 149 | 1,8 | 23 |
| V8 (Node), JavaScript | 570 | 7,0 | 122 |
| JavaScriptCore (Bun), JavaScript | 880 | 11 | 130 |
| V8, wasm | 251 | 3,1 | 86 |
| JavaScriptCore, wasm | 55 | 0,7 | 79 |

O protótipo e o C fazem aqui um trabalho parecido: números, funções e tipos simples. Por isso esta comparação é mais
justa que a do protótipo com a v3. Mesmo assim, o gcc e o clang carregam uma linguagem inteira, mensagens melhores e
informação para depurador, e checam muito mais. Um arquivo só com 54 mil funções também não é como as pessoas
escrevem; a tabela de §2.1 usa arquivos de mil. As linhas de wasm partem do arquivo já compilado pelo clang, e não do
texto: ali o JavaScriptCore é mais rápido que nós com um operário, porque quase não compila uma função que roda uma
vez só.

### 5.2 A velocidade do código

O processo inteiro, ms no relógio, com o programa já compilado. Para cada linguagem, o mesmo programa escrito do jeito
dela:

| ms | `hello` | `fib` | `nest` | `calls` | `tiny` | `coll` | `array` | `tail` | `lift` |
|---|---|---|---|---|---|---|---|---|---|
| **shuttle** | 2,3 | 175 | 53,7 | 183 | 210 | 96,7 | 11,2 | 54,0 | 51,7 |
| v3 | 2,4 | 220 | 164 | 567 | 2370 | 86,1 | 18,3 | 81,6 | 194 |
| `gcc -O0` | 2,0 | 300 | 221 | 757 | 1693 | 230 | 43,9 | - | 219 |
| `gcc -O1` | 2,3 | 235 | 55,8 | 209 | 208 | 192 | 12,7 | - | 39,0 |
| `gcc -O2` | 1,7 | 75,0 | 55,8 | 209 | 208 | 52,4 | 6,6 | 28,4 | 48,5 |
| `gcc -O3` | 2,1 | 63,0 | 47,8 | 183 | 209 | 61,6 | 7,1 | 28,2 | 22,8 |
| `clang -O2` | 2,0 | 135 | 46,4 | 205 | 80,6 | 40,9 | 6,7 | 2,5 | 2,5 |
| Rust `-O` | 1,9 | 141 | 57,1 | 209 | 209 | 41,0 | 6,6 | 2,4 | 20,4 |
| Zig, rápido | 1,6 | 134 | 60,8 | 195 | 209 | 32,3 | 16,3 | 2,1 | 2,4 |
| Zig, depuração | 1,8 | 534 | 770 | 2403 | 3214 | 514 | 50,7 | - | 1013 |
| Go | 2,8 | 215 | 68,6 | 238 | 316 | 74,5 | 14,6 | 55,2 | 134 |

Tirando o tempo de um programa vazio, e com o shuttle valendo 1 (**menor é mais rápido**):

|  | `fib` | `nest` | `calls` | `tiny` | `coll` | `array` | `tail` | `lift` | média |
|---|---|---|---|---|---|---|---|---|---|
| **shuttle** | 1,00 | 1,00 | 1,00 | 1,00 | 1,00 | 1,00 | 1,00 | 1,00 | **1,00** |
| v3 | 1,26 | 3,15 | 3,12 | 11,40 | 0,89 | 1,78 | 1,53 | 3,89 | **2,46** |
| `gcc -O0` | 1,72 | 4,26 | 4,17 | 8,14 | 2,41 | 4,68 | - | 4,39 | **3,76** |
| `gcc -O1` | 1,35 | 1,04 | 1,14 | 0,99 | 2,01 | 1,17 | - | 0,74 | **1,24** |
| `gcc -O2` | 0,42 | 1,05 | 1,15 | 0,99 | 0,54 | 0,55 | 0,52 | 0,95 | **0,73** |
| `gcc -O3` | 0,35 | 0,89 | 1,00 | 1,00 | 0,63 | 0,56 | 0,51 | 0,42 | **0,69** |
| `clang -O2` | 0,77 | 0,86 | 1,12 | 0,38 | 0,41 | 0,52 | 0,01 | 0,01 | **0,63** |
| Rust `-O` | 0,81 | 1,08 | 1,14 | 1,00 | 0,41 | 0,53 | 0,01 | 0,37 | **0,78** |
| Zig, rápido | 0,77 | 1,15 | 1,07 | 1,00 | 0,32 | 1,64 | 0,01 | 0,02 | **0,89** |
| Zig, depuração | 3,08 | 14,94 | 13,26 | 15,47 | 5,42 | 5,46 | - | 20,47 | **8,09** |
| Go | 1,23 | 1,28 | 1,30 | 1,51 | 0,76 | 1,32 | 1,01 | 2,66 | **1,21** |

A média é a geométrica de seis programas. `tail` e `lift` ficam fora dela porque vários compiladores os resolvem com
uma fórmula, e aí não se mede mais o código do laço.

**O que isso diz:**

- O shuttle fica **no nível do `gcc -O1`**: empata em `nest` e `tiny`, ganha em `fib`, `calls`, `coll` e `array`, perde
  em `lift`. Na média dos seis, o gcc leva 1,24 vez o tempo dele; contando `lift`, 1,15. É o melhor resultado do
  desenho: duas leituras chegam onde o gcc chega com 228 passes.
- O Go leva 1,21 vez, com uma ajuda: em `coll` o programa em Go usa um laço, porque ele não transforma recursão em
  salto. Com a mesma recursão do nosso ele leva 163 ms, e não 74,5, e a média sobe para perto de 1,4.
- Contra o `-O2` ele perde: é 1,4 vez mais lento que o gcc e 1,6 vez mais lento que o clang.
- A distância tem nome em cada programa. `fib`: o gcc abre a recursão em vários níveis. `coll`: o gcc e o clang trocam
  um desvio que o processador erra por uma conta que não desvia. `array`: os dois usam instruções vetoriais. `tiny`: o
  clang junta quatro voltas numa só. `lift` e `tail`: fórmula, no clang. Conferi cada um no código que eles escrevem.

### 5.3 O que dá para recuperar, e o que não dá

| Falta | Cabe na ideia? | Onde |
|---|---|---|
| recursão no fim da função (`coll`: 97 ms, contra 86 da v3). Ela já vira salto, mas passa pela entrada e salva os registradores a cada volta | **feito em 28/12**, com `--again` | forward |
| desvio que o processador erra vira conta (`coll`) | **feito em 28/12**, com `--select`. Com as duas, `coll` cai de 95 para 44 ms; `array` piora de 9 para 13 ([vaivem-100x.md](vaivem-100x.md) §2.3) | forward |
| somas e buscas em array com AVX2 | sim, para as formas que se reconhecem ao fechar o laço | forward, em §6.1 de [arquitetura.md](arquitetura.md) |
| desenrolar laços curtos | provável: é reler as linhas do laço pelo gate. Não testei | forward |
| fórmula no lugar do laço, vetorização geral, reordenar | não | é o trabalho do `-O2`: a saída em C continua para isso |

As duas primeiras são opções do protótipo, desligadas: as medidas deste texto são sem elas. As outras são o que eu
tentaria, e não uma promise.

### 5.4 O programa entregue

No desenho, a entrega do shuttle **é** AOT: o arquivo sai pronto, sem compilador dentro, e o código não muda enquanto
roda.

**No protótipo isso não está pronto.** Ele guarda o código compilado num arquivo (12 KB para `hello`), mas quem o
põe para rodar ainda é o próprio protótipo. E o programa guardado perde as mensagens de erro: um índice fora do
limite, que direto diz o arquivo e a linha, derruba o processo sem texto. O executável sozinho, com os erros, é o
passo V3. Por isso não comparo esses 12 KB com os executáveis dos outros: gcc 16 KB (usa a libc do sistema), Go
1787, Rust e Zig mais de 3 mil, com as opções comuns de cada um.

## 6. Contra o JIT

### 6.1 A primeira chamada

Um laço de mil voltas, chamado 6 mil vezes dentro de um processo, cada chamada medida. No wasm e no LuaJIT são as
contas de `nest` em 64 bits. No JavaScript é um laço da mesma forma em números comuns, com um resto a mais em cada
conta. Por isso só vale comparar a primeira chamada com a estável **da mesma linha**, e não uma linha com a outra:

| µs | primeira chamada | estável | quantas vezes mais lenta | estável a partir da chamada | a pior depois disso |
|---|---|---|---|---|---|
| V8, wasm | 59 | 2,5 | 24 | 305 | 150 |
| JavaScriptCore, wasm | 145 | 2,5 | 58 | 172 | 8 |
| LuaJIT | 184 | 15,5 | 12 | 34 | 32 |
| V8 (Node), JavaScript | 417 | 26,7 | 16 | 9 | 37 |
| JavaScriptCore (Bun), JavaScript | 448 | 13,3 | 34 | 251 | 35 |

No shuttle a primeira chamada e a milésima rodam as mesmas instruções. O que varia é o que varia em qualquer programa:
memória fria e o processador aprendendo os desvios. Não medi cada chamada dele, porque o protótipo não tem relógio na
linguagem.

O tempo total perdido é pequeno, poucos milissegundos. O que pesa é outra coisa: **num programa grande, quase todo
código roda poucas vezes, e nunca chega ao modo rápido**. E chegar lá não é garantido. Um estudo com sete máquinas
virtuais, entre elas V8, HotSpot e LuaJIT, viu no máximo [43,5% dos pares de máquina e
programa](https://arxiv.org/abs/1602.00602) chegarem sempre a um estado estável de velocidade máxima.

### 6.2 A velocidade depois de quente

| ms | `hello` | `fib` | `nest` | `calls` | `tiny` | `coll` | `array` | `tail` | `lift` |
|---|---|---|---|---|---|---|---|---|---|
| **shuttle** | 2,3 | 175 | 53,7 | 183 | 210 | 96,7 | 11,2 | 54,0 | 51,7 |
| LuaJIT | 2,4 | 321 | 539 | 1149 | 211 | 760 | 19,3 | 81,1 | 59,6 |
| V8 (Node), JavaScript | 33,8 | 448 | - | - | - | 322 | 56,7 | 213 | 98,8 |
| JavaScriptCore (Bun), JavaScript | 8,0 | 283 | - | - | - | 446 | 30,2 | 386 | 65,0 |
| V8, wasm |  | 137 | 170 | 422 | 275 | 170 | 57,5 | - | 34,1 |
| V8, wasm, só o melhor nível |  | 139 | 100 | 250 | 88,5 | 75,7 | 46,4 | - | 39,2 |
| JavaScriptCore, wasm |  | 125 | 80,5 | 254 | 67,4 | 61,7 | 23,0 | - | 14,0 |
| V8, wasm simples |  | 158 | 264 | 804 | 3155 | 234 | 75,7 | - | 106 |
| V8, wasm simples, só o melhor nível |  | 187 | 124 | 242 | 245 | 157 | 44,5 | - | 105 |
| JavaScriptCore, wasm simples |  | 152 | 66,8 | 220 | 224 | 191 | 28,6 | - | 182 |

Relativo ao shuttle (**menor é mais rápido**):

|  | `fib` | `nest` | `calls` | `tiny` | `coll` | `array` | `tail` | `lift` | média |
|---|---|---|---|---|---|---|---|---|---|
| **shuttle** | 1,00 | 1,00 | 1,00 | 1,00 | 1,00 | 1,00 | 1,00 | 1,00 | **1,00** |
| LuaJIT | 1,85 | 10,45 | 6,33 | 1,00 | 8,03 | 1,89 | 1,52 | 1,16 | **3,51** |
| V8 (Node), JavaScript | 2,40 | - | - | - | 3,05 | 2,56 | 3,46 | 1,32 | **2,66** (3 programas) |
| JavaScriptCore (Bun), JavaScript | 1,59 | - | - | - | 4,63 | 2,48 | 7,32 | 1,15 | **2,63** (3 programas) |
| V8, wasm | 0,60 | 2,65 | 2,14 | 1,16 | 1,44 | 2,65 | - | 0,01 | **1,57** |
| V8, wasm, só o melhor nível | 0,61 | 1,29 | 1,20 | 0,26 | 0,44 | 1,41 | - | 0,11 | **0,73** |
| JavaScriptCore, wasm | 0,68 | 1,41 | 1,36 | 0,29 | 0,57 | 1,68 | - | 0,12 | **0,84** |
| V8, wasm simples | 0,72 | 4,47 | 4,25 | 15,03 | 2,12 | 4,68 | - | 1,47 | **3,56** |
| V8, wasm simples, só o melhor nível | 0,90 | 1,82 | 1,17 | 1,03 | 1,31 | 1,50 | - | 1,50 | **1,25** |
| JavaScriptCore, wasm simples | 0,83 | 1,14 | 1,17 | 1,04 | 1,93 | 2,30 | - | 3,53 | **1,32** |

**Como ler, porque as linhas não medem a mesma coisa:**

- **LuaJIT e JavaScript** recebem o texto, como o shuttle. É a comparação de JIT mais direta. O JavaScript não tem
  inteiro de 64 bits rápido: em `nest`, `calls` e `tiny` ele teria de usar `BigInt`, e fica de 140 a 350 vezes mais
  lento que o shuttle. Deixei esses três fora, porque mediriam o `BigInt` e não o JIT. O LuaJIT tem um problema
  parecido e mais leve com os inteiros de 64 bits; só nos três programas do JavaScript, a média dele é 3,0, e não
  3,5.
- **wasm** tem os mesmos inteiros que nós, então mede só o motor. Mas o arquivo que ele recebe já passou pelo `clang
  -O2`, e é por isso que o JavaScriptCore (0,84) e o V8 no melhor nível (0,73) ganham de nós: quem otimizou foi
  o clang.
- **wasm simples** é quase sem otimização: o clang sem os passes do meio, só com as variáveis em registradores, e o
  gerador em `-O1`. É o mais perto que cheguei do que um compilador simples entregaria. Aí quem otimiza é o JIT, e é
  **a comparação mais justa entre o shuttle e um bom JIT com tipos conhecidos**. Ele fica 1,32 vez mais lento que o
  shuttle no JavaScriptCore, e 1,25 no V8 obrigado a usar o melhor nível.

O 3,6 do V8 no modo normal tem outra causa, e mostra o preço dos níveis. O programa chama uma função só, uma vez,
com um laço longo dentro, e o V8 não troca de nível no meio de um laço em wasm. Ele fica no primeiro nível até o fim:
`tiny` leva 3155 ms assim, e 245 no melhor nível. É o tipo de surpresa que não existe quando só há um
código. Num programa que chama a função muitas vezes, o V8 trocaria.

### 6.3 O que o JIT sabe e nós não

Há uma informação que só existe rodando: **qual função uma variável aponta, quase sempre**. 300 milhões de chamadas
por uma tabela que dá sempre a mesma função:

|  | ms |
|---|---|
| `gcc -O2` | 389 |
| `clang -O2` | 465 |
| `gcc -O2`, avisado por uma rodada anterior | 208 |
| LuaJIT | 1417 |
| V8 (Node), JavaScript | 252 |
| JavaScriptCore (Bun), JavaScript | 269 |

O V8 e o JavaScriptCore descobrem durante a execução que é sempre a mesma, copiam o corpo dela e ganham do `gcc -O2`.
Este é o caso em que o JIT é **de fato** melhor. Duas observações:

- A linha «avisado» é o gcc com um perfil gravado numa rodada anterior. Ele faz a mesma aposta sem JIT nenhum, e ganha
  de todos. Ou seja: o que vale é a informação, e ela pode ser **guardada** e usada na próxima compilação.
- Num programa Modal comum isso aparece menos que em JavaScript, onde quase toda operação tem tipo desconhecido. Não
  medi quanto.

O shuttle não faz nada disso hoje; o protótipo nem tem funções em variáveis. O lugar para isso, se um dia valer a pena,
é um perfil gravado a pedido e lido pela forward.

**O outro caso é o programa que cria código enquanto roda**: um banco de dados que compila consultas, um motor de
expressões regulares. A sua decisão 13 diz que não vai compilador dentro do programa entregue, então o Modal não faz
isso sozinho.

### 6.4 O que se deixa de carregar

| | JIT | Shuttle |
|---|---|---|
| Tamanho do que acompanha o programa | LuaJIT 0,9 MB; Node 59; Bun 89 | nada, no desenho; hoje, o protótipo (§5.4) |
| Memória de um programa mínimo | 2,8, 42 e 30 MB | 1,7 MB |
| Escreve código enquanto o programa roda | sim | só em desenvolvimento |
| Onde não pode rodar | sistemas que proíbem gerar código na execução | sem essa restrição na entrega |
| O mesmo programa dá o mesmo código | não: depende do que rodou | sim, com qualquer número de operários |

A terceira linha é segurança. A equipe do Edge, na Microsoft, contou em 2021 que cerca de [45% das falhas registradas
do V8](https://microsoftedge.github.io/edgevr/posts/Super-Duper-Secure-Mode/) desde 2019 vinham do JIT.

### 6.5 Os JITs de «copiar e colar»

O seu plano partia dos stencils, a técnica *copy-and-patch*: colar pedaços de código prontos. Em 24/12 você trocou
isso por escrever o código direto (decisão 14). As medidas dos outros mostram o que se ganha e o que se perde:

- É uma das formas mais rápidas que se conhece de gerar código. No [artigo
  original](https://arxiv.org/abs/2011.13127), com gerador próprio e consultas de banco de dados, ela gera perto de cem vezes
  mais rápido que o LLVM `-O0`, e o código ainda sai 14% mais rápido.
- A qualidade depende dos moldes. No [artigo do TPDE](https://arxiv.org/pdf/2505.22610), um compilador desses para a
  IR do LLVM compila 18,6 vezes mais rápido que o `-O0`, mas o código sai 2,38 vezes **mais lento**, porque os
  registradores são fixos e não se sabe até quando cada valor vive.
- O TPDE, que analisa numa passada e gera em outra, compila 12 vezes mais rápido e empata com o `-O0` em velocidade.

O shuttle está do lado do TPDE: sabe até quando cada valor vive antes de escrever. Nos meus programas o código do `gcc
-O0` ficou 3,8 vezes mais lento que o dele. São programas e referências diferentes dos artigos, então os números
não se multiplicam.

## 7. Quanto trabalho o programa precisa ter para o `-O2` compensar

Do texto à resposta, contando compilar, conforme o número de voltas. É a conta que decide na prática:

`nest`, ms no relógio:

|  | 1 | 100 mil | 1 milhão | 10 milhões | 100 milhões | 1 bilhão |
|---|---|---|---|---|---|---|
| **shuttle** | 2,3 | **2,3** | **4,0** | **19,1** | **174** | 1715 |
| v3 | **2,1** | 2,6 | 7,5 | 56,1 | 540 | 5423 |
| `gcc -O0` | 37,9 | 38,0 | 46,8 | 117 | 769 | 7334 |
| `gcc -O1` | 41,9 | 44,7 | 43,8 | 63,6 | 220 | 1823 |
| `gcc -O2` | 46,7 | 45,2 | 52,2 | 64,3 | 226 | 1846 |
| `clang -O2` | 61,4 | 58,4 | 69,5 | 73,0 | 211 | **1541** |
| Rust `-O` | 122 | 124 | 126 | 144 | 306 | 1963 |
| Zig, depuração | 400 | 399 | 430 | 653 | 2956 | 25.858 |
| Go | 96,2 | 102 | 96,3 | 117 | 309 | 2199 |
| LuaJIT | 2,9 | 4,3 | 20,3 | 179 | 1798 | 18.457 |

`coll`, ms no relógio:

|  | 1 | mil | 10 mil | 100 mil | 1 milhão | 5 milhões |
|---|---|---|---|---|---|---|
| **shuttle** | 2,1 | 2,5 | 4,4 | 30,5 | 352 | 1955 |
| v3 | **2,0** | **1,9** | **4,2** | **27,3** | 307 | 1710 |
| `gcc -O0` | 39,2 | 39,9 | 42,0 | 106 | 880 | 4822 |
| `gcc -O1` | 38,9 | 40,6 | 47,2 | 100 | 744 | 4020 |
| `gcc -O2` | 45,4 | 46,2 | 50,2 | 64,1 | 239 | 1030 |
| `clang -O2` | 58,3 | 59,8 | 57,7 | 76,4 | **208** | **857** |
| Rust `-O` | 122 | 119 | 119 | 128 | 265 | 916 |
| Zig, depuração | 409 | 398 | 412 | 544 | 2306 | 11.387 |
| Go | 95,6 | 94,9 | 98,6 | 125 | 350 | 1488 |
| LuaJIT | 2,3 | 4,1 | 26,4 | 228 | 2765 | 15.555 |
| V8 (Node), JavaScript | 32,4 | 35,1 | 35,6 | 60,1 | 1563 | 9817 |
| JavaScriptCore (Bun), JavaScript | 8,5 | 9,8 | 12,5 | 47,4 | 2579 | 16.944 |

- Em `nest`, o código do `gcc -O2` tem a mesma velocidade do nosso, então o tempo que ele leva compilando nunca volta.
  O do clang é 14% mais rápido e se paga depois de uns 250 milhões de voltas, que são 0,4 segundo de execução.
- Em `coll`, os dois se pagam com cerca de 300 mil, que é 0,1 segundo de execução. A partir daí o `-O2` ganha, e com 5
  milhões ele leva metade do tempo do shuttle. Até o Go passa na frente, com um laço no lugar da recursão; com a
  recursão ele leva 3,3 s.
- O LuaJIT só empata quando não há quase nada a fazer.

A regra prática: **se o programa calcula por menos de um décimo de segundo, o shuttle responde antes do gcc, do clang e
dos JITs**. Costuma ser o caso de testes, de ferramentas de linha de comando e das rodadas durante o
desenvolvimento. A v3 de hoje também está nessa faixa. Para um programa que calcula por minutos ou horas, o `-O2`
compensa, e a entrega dele deve sair em C.

**E a edição.** Os 2,5 ms de §1 são 1,9 para refazer a função e o resto para o programa rodar. O protótipo não
fica aberto esperando: ele compila o texto antigo, liga o relógio e aí faz a edição. A v3, que tem o processo aberto
de verdade, leva 0,7 ms até poder rodar e de 5,4 a 5,6 até o programa terminar ([v3.md](v3.md) §15). Do outro lado, um
JIT com troca de função num processo aberto (*hot reload*) também não rodaria tudo de novo; não medi nenhum.

## 8. O placar

| | Melhor | Por quanto |
|---|---|---|
| Compilar | **shuttle** | de 28 a 344 vezes contra gcc e clang, por função de 34 linhas, checando muito menos; a v3, que checa tudo, de 5 a 68 vezes |
| Editar e ver | até o programa terminar, **shuttle**, 2 vezes a v3 de hoje; até poder rodar, a **v3** (§7) | de 26 a 332 vezes contra o gcc em 540 arquivos e os JITs |
| Primeira resposta, programa pequeno | **shuttle e v3**, empatados | o LuaJIT chega perto; de 4 a 194 vezes contra os demais |
| Memória | empate entre o shuttle, a v3, o C e o Zig | de 1,5 a 1,9 MB; o LuaJIT perto de 3, os outros JITs de 30 a 51 |
| Código, contra JITs que partem do texto | **shuttle** | 3,5 vezes o LuaJIT; perto de 2,6 o JavaScript, em três programas |
| Código, contra JITs que recebem wasm | **shuttle** se o wasm vem simples; **JIT** se já vem otimizado | 1,25 a 1,32 num caso; 0,73 a 0,84 no outro, com o V8 no melhor nível (no modo normal, 1,57) |
| Código, contra `gcc -O1` e Go | **shuttle**, por pouco | 1,24 e 1,21 |
| Código, contra `-O2` | **AOT** | o código do gcc é 1,4 vez mais rápido; o do clang, 1,6 |
| Informação que só existe rodando | **JIT**, ou AOT com perfil | §6.3 |
| Muitas linguagens e máquinas | **frente, meio e fundo** | §4.6 |
| A mesma coisa, só mudando a estrutura | **shuttle** ao compilar; empate no programa pronto | 1,37 a 1,49 vez; 1,01 (§4.3) |

## 9. O que ainda não está provado

- **A linguagem inteira.** Tudo acima é do núcleo. Structs, uniões, posse, garfos e erros pedem mais perguntas na forward,
  e isso vai custar tempo de compilar. A v3, que faz tudo isso, gasta 81,6 µs na função de 34 linhas, contra
  16 do protótipo e 450 do `clang -O0`. Espero que o Modal inteiro fique entre a v3 e o protótipo. Mesmo
  se ficasse no da v3, ainda seria 5 vezes mais rápido que o `clang -O0`.
- **A versão simples do desenho já caiu uma vez.** Na linguagem inteira o texto não é lido uma vez só: as palavras de
  cada corpo são lidas antes de escrever a tape dele, as faces são respondidas quando alguém pergunta, e no fim há uma
  etapa que resolve o que depende do programa inteiro, como os erros que cada função devolve. De 61 respostas sobre as
  partes difíceis, 12 passaram inteiras, 36 em parte e 13 caíram ([arquitetura.md](arquitetura.md) §6).
- **A forward pode virar um monstro.** Ela junta leitura, tipos e otimização. É o motivo do critério de parada no passo
  V5.
- **Oito programas pequenos** não são o mundo. Mostram o que cada desenho faz com laços, chamadas e contas. Programas
  com muita memória, estruturas e texto podem dar outra ordem.
- **Erros e proteção no programa guardado** ainda não existem (§5.4).
- **Que não haja outro erro como o do terceiro parâmetro** (§3.7). Depois da correção, 2.263 programas aleatórios e 13.520
  edições deram o mesmo que a v3. No gêmeo foram 946 e 5.642. Seis e quatro programas ficaram sem comparar, porque a v3
  passou do tempo; e 230 do shuttle, porque parei o teste antes. **Havia:** no mesmo dia duas revisões acharam mais onze, já
  corrigidos ([vaivem-100x.md](vaivem-100x.md) §6.1).
- **Uma máquina só**, um Ryzen de 2019. O arm64 não existe no protótipo.
- **Não medi** o HotSpot, o GraalVM nem o TCC, que não estão instalados aqui. O TCC é o rival mais parecido em tempo
  de compilar: também faz uma passada só, sem otimizar.

## 10. Para repetir

As ferramentas que faltarem são puladas, menos o gcc e o clang.

```bash
gcc -O2 -std=gnu2x -pthread experiments/shuttle/shuttle.c -o shuttle
```

```bash
python3 -I experiments/shuttle/rivals/rivals.py ./modal ./modal3 ./shuttle speed 3
```

O que saiu nesta máquina está em [rivals/results](../experiments/shuttle/rivals/results).

Os dois jeitos de cortar o mesmo compilador (§4.3):

```bash
gcc -O2 -std=gnu2x -pthread experiments/shuttle/stages.c -o stages && gcc -O2 -std=gnu2x -pthread -DPHASES experiments/shuttle/stages.c -o phases
```

```bash
mkdir -p /tmp/big && python3 experiments/shuttle/gen.py /tmp/big && python3 experiments/shuttle/structure.py ./shuttle ./stages ./phases /tmp/big
```

No comando de cima, no lugar de `speed`: `total` (§7), `big` (§5.1), `each` (§2.1), `edit`, `first` (§6.1), `guess` (§6.3), `memory`.

```bash
gcc -O2 -std=gnu2x -pthread -w experiments/shuttle/classic.c -o classic && ./classic experiments/shuttle/programs/nest.modal 2000
```
