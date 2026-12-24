# v3: como o código de máquina chega à memória

Estudo pedido pelo dono em 24/12/2026: um **sintetizador de stencils com mapa duplo e, de reserva, chamadas em cauda**,
para equilibrar a segurança W^X, um aquecimento quase nulo e uma velocidade de base previsível. Nada aqui mudou o
compilador: os números são de protótipos, em [experiments/codegen](../experiments/codegen/README.md).

W^X é a regra de que nenhuma página pode ser escrita e executada ao mesmo tempo.

## 1. O que fica e o que sai

| Peça da proposta | Para a v3 | Por quê |
|---|---|---|
| **Mapa duplo** | **Entra no processo aberto** (`--open`), entre dois processos | o compilador só escreve, o programa só executa, e a resposta a uma edição cai de 27% a 30% (§3) |
| Mapa duplo do zero (`--run`) | Só quando o sistema recusa o caminho de hoje | não ganha tempo |
| **Chamadas em cauda** | **Entram como reserva**, no lugar do `switch` do interpretador | 1,7 a 1,9 vez mais rápido que ele, sem memória executável e sem compilador C (§4) |
| **Stencil** | **Fica como rede**: a instrução nova que não tem código próprio usa o seu | volta a valer «uma instrução é uma linha», com seis instruções já provadas assim (§5) |
| Stencil como gerador principal | Não | o código fica 4,7 e 9 vezes mais lento que com registradores |
| Um stencil por combinação de registradores | Não | no trabalho original são 98.831 stencils e 17,5 MB para uma linguagem de alto nível |

**A velocidade de base já é previsível.** A v3 tem um nível só: a primeira volta de um laço roda o mesmo código que a
última. `hello` vai do arquivo à saída em 0,38 ms. Não há aquecimento a reduzir, e a proposta não deve criar um.

## 2. Como é hoje

`cut.c` escreve o código numa página comum e a torna executável com `mprotect` antes de rodar. No processo aberto, cada
resposta cria um processo filho com `fork`, e é nele que o `mprotect` acontece. Nenhuma página é gravável e executável
ao mesmo tempo, então a regra W^X já vale. Há dois problemas:

1. **A edição não termina quando o compilador termina.** Em `reached` (54 mil funções) o código novo fica pronto em
   0,7 ms, mas a resposta inteira leva 5,4 a 5,6. O filho copia as tabelas de memória de um compilador de 190 MB.
2. **Num sistema endurecido, falha.** O Linux pode proibir que uma página passe a ser executável (`PR_SET_MDWE`). Com
   isso ligado, `--run` cai no C e passa a precisar do `gcc`, sem avisar. E `--open --run` **responde com status 70,
   sem rodar o programa e sem dizer por quê**. Isso é um defeito.

## 3. Mapa duplo entre dois processos

O código mora num arquivo só de memória (`memfd_create`). O compilador o vê para escrever. O filho põe, **no mesmo
endereço**, uma vista só para ler e executar.

A objeção conhecida ao mapa duplo é que a vista de escrita permite adulterar o código a qualquer momento, e que um
segundo endereço quebra as referências relativas ([discussão no
LLVM](https://lists.llvm.org/pipermail/llvm-commits/Week-of-Mon-20240909/1453624.html)). Com dois processos e o mesmo
endereço, as duas caem: quem roda não tem a vista de escrita. O selo `F_SEAL_FUTURE_WRITE` impede que ele abra outra.

| Tentativa de escrita, de dentro do programa | Resultado |
|---|---|
| `mprotect` para escrever | recusada |
| um segundo mapa do mesmo arquivo | recusado |
| `write` no arquivo | recusado |
| abrir o arquivo do pai por `/proc` | recusado |

O compilador continua escrevendo depois do selo, e tudo isso funciona também com `PR_SET_MDWE` ligado (`seal.c`).

**O tempo de uma edição em `reached`**, da gravação do arquivo ao status do programa, mediana de 60 edições, duas
rodadas:

| | resposta inteira | até poder rodar |
|---|---|---|
| hoje | 5,38 e 5,64 ms | 0,69 e 0,72 ms |
| só o mapa duplo | 5,22 e 5,22 | 0,70 e 0,75 |
| só tirar do filho a memória do compilador | 4,29 e 4,40 | 0,65 e 0,68 |
| **os dois** | **3,91 e 3,92** | 0,64 e 0,66 |

O maior ganho vem da segunda mudança, e não do mapa. É um `madvise(MADV_DONTFORK)` nas regiões que o programa não lê.
No que sobra, o programa leva cerca de 1 ms rodando, porque `reached` chama as 54 mil funções.

**A armadilha.** As duas primeiras versões do protótipo pareciam ainda mais rápidas, e estavam erradas: o programa
morria ao procurar o nome de um erro ou o texto de uma parada, que moram na memória da checagem. O `edit_diff.py` as
pegou. A versão da tabela deu 204 edições no lugar e 0 diferentes, em 24 programas sorteados. Para fazer direito, o
programa rebaixado tem de levar consigo tudo o que lê ao rodar. Isso também permite tirar do filho mais memória.

**Do zero, o mapa duplo não ganha.** No teste isolado, escrever e rodar 5,2 MB custou 1,9 ms com `mprotect` e 2,6 com
dois mapas. No compilador a diferença some no ruído. Por isso `--run` fica como está, e troca só se o `mprotect` for
recusado.

**Um passo além, se um dia fizer falta:** um processo pequeno, criado antes de o compilador encher a memória, que cria
os filhos. No teste isolado, criar o filho e saber o status custou 0,15 ms, contra 3,7 e 6,2 com um compilador de 95 e
190 MB. O preço é reservar todos os endereços na partida.

## 4. Chamadas em cauda, de reserva

Cada linha de `mir.def` vira uma função pequena que termina saltando para a da instrução seguinte (`musttail` e
`preserve_none`). Nada é gerado na hora: o código já vem no compilador. O `gcc` 16 e o `clang` 23 desta máquina
compilam as duas marcas, com o mesmo resultado.

| Tempo, ms | `switch` de hoje | **em cauda** | stencils | registradores (`--run`) | `gcc -O2` |
|---|---|---|---|---|---|
| Collatz até 100 mil | 400 | **241** | 168 | 36 | 9,3 |
| soma de 100 mil `u32`, 200 vezes | 368 | **196** | 61 | 6,8 | 6,7 |

As duas funções foram escritas à mão em MIR (`tail.c`), sem chamadas. São de comparar entre si, e não com a tabela de
[v3.md](v3.md) §8.

A ordem ao rodar um programa passa a ser:

1. registradores, com `mprotect`;
2. se o sistema recusar, registradores com o mapa duplo;
3. se recusar toda memória executável, chamadas em cauda. Fica de 7 a 29 vezes mais lento que o primeiro, mas roda, e
   dispensa o `gcc`.

O caso 3 é dos sistemas que proíbem gerar código. Ele não foi reproduzido aqui, só o 2.

O ganho maior é outro: o `switch` também avalia o que roda **durante a compilação**. Lá ele confere cada endereço e
conta os passos, o que o protótipo não faz. Quanto sobra do ganho com essas conferências está por medir.

## 5. O stencil como rede

Hoje uma instrução nova em `mir.def` sem código em `x64.c` é recusada pelo `--run`. O caminho pelo stencil já existe,
para uma instrução só: a divisão com sinal por uma variável. O protótipo o abriu para outras, uma de cada vez, contra
o interpretador:

| Instrução pelo stencil | Vezes que foi usada | Resultado, 41 programas |
|---|---|---|
| `zext`, `sext`, `mul`, `sub`, `divu`, `divs` | de 316 a 2.620 | 0 diferentes |
| `ld8u`, `ld32u` | 14 e 2 | 0 diferentes, mas é pouco para provar |
| `not` | 0 | não testada |
| `eq`, `ltu`, `load` | | **errado**, em 27 a 44 de 66 programas |

As três últimas erram porque o plano de registradores as junta com a instrução seguinte. Uma instrução nova não é
juntada com nada até alguém escrever isso, então a rede serve justamente para ela. O preço é visível: Collatz foi de
105 para 333 ms com `divu` pelo stencil, e para 188 com `mul`.

## 6. O que fazer, em ordem

| | Passo | Fecha quando |
|---|---|---|
| C1 | **`--open` num sistema endurecido:** dizer o motivo, em vez de status 70 mudo | um teste com `PR_SET_MDWE` |
| C2 | **O programa leva o que lê:** textos das paradas e nomes de erros na memória dele | `edit_diff.py` com a memória da checagem fora do filho: 0 diferentes |
| C3 | **Mapa duplo selado no processo aberto**, e fora do filho a memória do compilador | edição de `reached` em no máximo 4 ms (hoje 5,4 a 5,6), e C1 passa a rodar |
| C4 | **`--run` tenta o mapa duplo** quando o `mprotect` é recusado | os programas de `cut_run_diff.sh` com `PR_SET_MDWE`, iguais |
| C5 | **O stencil como rede** para toda instrução sem código próprio | uma instrução de teste com uma linha só, e uma conferência na compilação de que nenhuma ficou sem caminho |
| C6 | **Interpretador em cauda**, gerado de `mir.def` | com as conferências de hoje, 1,4 vez mais rápido que o `switch`; abaixo disso, não troca |

C1 a C4 são um trabalho só. C5 e C6 são independentes. O arm64 fica para quando houver gerador para ele.

## 7. O que os outros fazem

| Quem | O que faz |
|---|---|
| Android (ART) | mapa duplo por `memfd`, com a vista de escrita fora dos filhos (`MADV_DONTFORK`); sem `memfd`, só segue se puder ter página gravável e executável ([fonte](https://sources.debian.org/src/android-platform-art/14.0.0%2Br15-4/runtime/jit/jit_memory_region.cc)) |
| .NET 7 em diante | mapa duplo ligado por padrão, com 5% a 10% a mais na partida, segundo [um blog de terceiros](https://startdebugging.net/2026/09/what-is-the-w-xor-x-flag-in-dotnet-and-does-native-aot-need-it/) |
| Copy-and-Patch | um stencil por variante, com valores em registradores e a continuação em cauda; código 14% mais rápido que o `-O0` do LLVM ([Xu e Kjolstad](https://arxiv.org/abs/2011.13127)) |
| Python 3.14 | interpretador em cauda, de 3% a 5% mais rápido em média, só com `clang` 19 ou mais novo ([notas](https://docs.python.org/3/whatsnew/3.14.html)) |
| Deegen | interpretador em cauda e gerador saindo da mesma descrição, como aqui com `mir.def` ([texto](https://sillycross.github.io/2023/05/12/2023-05-12/)) |
| Linux | `PR_SET_MDWE` recusa que uma página passe a ser executável ([manual](https://man7.org/linux/man-pages/man2/PR_SET_MDWE.2const.html)) |

Nenhuma das peças é nova. Não procurei se alguém já usa as duas vistas em processos separados, no mesmo endereço, com o
programa sem acesso de escrita.
