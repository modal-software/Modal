# Pendências

O que está aberto em 30/12/2026. **Todo furo daqui já é um programa do juiz** (`src/v4/tests`), menos o do processo aberto,
que é de J8: um defeito conhecido não pode nascer de novo.

## 1. Furos: o compilador aceita e não devia, ou o programa sai errado

Cada linha foi rodada em 30/12 nas duas versões, menos as três últimas, que vêm do registro da v3. Os programas estão em
[defects](../experiments/shuttle/defects).

| Caso | v2 | v3 | Etapa |
|---|---|---|---|
| **MEM-01:** ler uma vista depois do `free`, ou de um `push` que mudou o array de lugar | aceita, e o programa cai sem mensagem | igual | J4 |
| `v[grow(&v)] = 3` grava em memória já devolvida | cai sem mensagem | igual | J3 |
| `view_in_loop`, `view_in_literal`: vista de um quadro que já acabou chega a uma variável do módulo | aceita | aceita | J4 |
| `moved_in_literal`: um literal lê um dono que já foi dado e solto | aceita | aceita | J4 |
| `fork_write`: um ramo escreve no que o outro lê | aceita no C; o nativo não gera | aceita | J4 |
| `union_side`: dentro de um braço, a união troca de lado | aceita | aceita | J4 |
| `two_ways_out`: função copiada com duas saídas | nativo dá 7; o C, 28 | certo | J0 anota |
| `print(4294967295 * 4294967295)` | −8589934591, com aviso do `gcc` no C | 18446744065119617025, a conta certa em `u64` | o dono decide em J0 |
| `if a >= (a - 1) {` | recusa | recusa | J3 |
| `u64 f(T 0): 1`, padrão em parâmetro de tipo aberto | certo | não gera | J3 |
| método escrito dentro da struct de uma função de tipo | checa | não checa | J3 |
| `bool` e `error` dados como tipo | recusa | às vezes passa | J3 |
| `--open --run` num sistema endurecido | não tem | status 70, sem dizer por quê | J8 |

| biblioteca dada por caminho relativo (`MODAL_STD=std`) | recusa `io.file.read`: «unknown type 'B'» | certo | não se repete |
| nome trazido por lista ou por `.*` (`val (a as b): import(x)`) | a checagem aceita, e nada roda | igual | J3 |

A v3 está congelada: os defeitos dela não se consertam lá, e sim não se repetem na v4. A v2 recebe conserto se o dono pedir.

**Defeitos da v2 que o juiz precisa saber:** com `--eager` recusa `vec` de dois tipos no mesmo programa; `--sig` erra o nome
de função literal e escreve `[.]u32` como `[print]u32`; `import("std").sys` sozinho no topo é recusado em algumas posições;
cláusulas que se sobrepõem por um tipo importado são aceitas; `==` de struct que contém a si mesma derruba o compilador; nome
que não existe passa com `import("std").*`.

**Achado em J2 (30/12), onde a v4 e a v2 diferem de propósito:**

- Escrever em elemento de array do módulo: a checagem da v2 recusa, e a v4 recusa igual. Ler, a v4 lê; a v2 não gera código.
- `print(a, b / 0)`: a v2 em código de máquina para antes de escrever; a v2 em C e a v4 escrevem `a` e param.
- Parêntese ou bloco um dentro do outro: a v2 recusa a partir de 256; a v4, a partir de 2.000 (`unsupported:`). É um limite
  fixo, contra a lei 4: sem ele, um texto absurdo derrubava o compilador. Lista comprida de `else if` ou de `and` não conta.
- O programa da v4 roda com 64 MB de pilha, e o da v2, com 8.
- Número de mais de 64 bits: a v2 faz dele 0; a v4 diz que não lê.

**Achado em J3 (30/12):**

- A v4 aceita 7 programas que a v2 recusa: `moves_plain`, `view_keeps_deep`, `view_keeps_literal`, `view_keeps_many`,
  `fork_calls`, `fork_write` e `fork_writes`. Precisam do closing: são de J4.
- A v4 recusa como não lido (`unsupported:`) guardar o endereço do que pode acabar antes. A regra exata é de J4.
- `fatia que escreve` como variável (`*[..]u32 r = &a`) e `*p = 5` por referência devolvida: a v2 não faz, a v4 faz.
- Um número sem tipo, `x := 4`, é `int` nas mensagens da v2, distinto de `i32`. A v4 diz `int` e o trata como `i32`.
- A conta que passa de 63 bits, achada em J2, continua sem resposta.
- **Regra do juiz mudada, falta o dono dizer sim:** quando a v2 aponta vários erros, basta que o primeiro da v4 esteja em uma
  das linhas dela. Antes tinha de ser a primeira. Os erros da v4 ainda não saem na ordem do texto (V5).

## 2. O que a v3 não fazia

O juiz achou estes em 30/12, e os testes da v3 não os viam. São recursos que já funcionam na v2:

- `embed` de um arquivo lido na compilação, com `build.read`.
- O que se imprime na compilação sai em outra ordem quando há vários arquivos.
- `comptime_steps` e `comptime_depth` do `build.modal` não valem em todo caso, e uma opção que não existe lá passa calada.
- Função literal com mais de 16 parâmetros; certas capturas e certos resultados em código de máquina.
- `type.each` usado dentro de uma função passa, e é erro.

Já se sabia destes:

- `[n]T` e função cujo resultado depende do campo lido: sem código.
- Comparar duas referências; `fork_message` com `0` e `"all"`.
- Contas escritas no `build.modal` (`stack := 1000 + 1000`).
- Saber o maior valor de um parâmetro pelo tipo; divisor com sinal preparado; provar que um erro é sempre nil; tirar campo
  que ninguém lê; tratar como constante a variável que ninguém escreve.
- `fib` a 3 vezes do `gcc -O2`; alinhamento de funções (um programa ficou 13% mais lento só por mudar de lugar).

## 3. Da linguagem e da std

| | O que falta |
|---|---|
| MEM-03, MEM-04 | fechar obrigatório; `take`, `swap` e `replace` na std |
| FORK-02 | ramos que escrevem em partes separadas |
| FORK-03, FORK-04 | executor, canais, tarefas: J6 |
| TYPES-01 | percorrer, comparar e imprimir uma união |
| TYPES-02 | palavras que sobraram da v1 (`val`, `fun`, `test`, `defer`) ainda são reservadas |
| TYPES-03 | ponto flutuante, `%`, bits, `break`; função guardada em campo |
| STD-01 | ler e escrever formatos binários |
| STD-02 | escrever arquivo, argumentos do programa, status |
| STD-03 | tabela de nomes (*hash map*) |
| STD-04 | `print` em Modal, na mesma velocidade |
| META-01 | fazer um tipo a partir de um arquivo |
| ABI-02 | chamar C e ser chamado por C |
| DOMAIN-01 | descrição da face de um domínio que uma ferramenta possa ler |
| TOOLS-01 | servidor para editor, formatador, depurador |

## 4. Independência

- O compilador ainda precisa do `gcc` para ser construído. O caminho é um compilador escrito em Modal, com três estágios, em
  que o segundo e o terceiro são iguais byte a byte. Só depois de J9.
- Para isso o Modal precisa de: arquivos, argumentos, tabela de nomes e memória pedida por regiões.
- O primeiro teste honesto é o leitor de palavras do Modal escrito em Modal.

## 5. Como se fecha um item

1. Um programa pequeno que mostra o erro, com o resultado esperado vindo de outra fonte.
2. A versão de antes falha nele, e a nova passa.
3. O teste fica, e a linha daqui sai.
