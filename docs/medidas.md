# Medidas

Tudo num Ryzen 3 3200G, 4 núcleos, 14 GB, Linux, salvo quando dito. **É uma máquina só.** Datas de dezembro de 2026. Como
medir está em [desenvolvimento.md](desenvolvimento.md) §5.

`reached` é um arquivo de 3,4 MB com 54.001 funções de uma linha. «Protótipo» é o
[shuttle](../experiments/shuttle/README.md), que só faz o núcleo da linguagem.

## 1. Compilar do zero

| `reached`, do texto ao programa pronto | ms | memória, MB |
|---|---|---|
| **protótipo**, 1 e 4 operários | **82 e 40** | 21 e 20 |
| **v4, o núcleo (J2, 30/12)**, 1 e 4 operários | **108 e 48** | 28 com 1 |
| v3, 1 e 4 operários (depois do gate) | 401 e 154 | 190 |
| LuaJIT | 149 | 23 |
| Zig, depuração | 2.294 | 416 |
| `clang -O0`, `-O2` | 3.817 e 14.306 | 374 e 409 |
| `gcc -O0`, `-O2` | 18.715 e 9.350 | 1.087 e 939 |
| Go | 12.949 | 1.477 |

O protótipo checa muito menos que a v3. A v4 checa o núcleo, com as mensagens da v2, e grava o executável; é a menor de 11
rodadas (a do meio: 109 e 59), com a máquina em uso. Um arquivo só com 54 mil funções também não é como as pessoas escrevem.

| Por função, na v3 | µs |
|---|---|
| ler e ligar nomes | 0,9 |
| checar | 1,6 |
| **rebaixar** | **3,4** |
| código de máquina | 0,6 |

Só checar, com um núcleo: v2 115 ms, v3 152. Com quatro, a v3 leva 62.

**A v4 com a J3 começada (30/12)**, a menor de 9 rodadas, intercalada com a v2, máquina em uso:

| ms | `reached`, 54 mil funções | `k32`, 4 mil funções compridas |
|---|---|---|
| checar: v2 | 114 | 83 |
| checar: v4, 1 e 4 operários | **100 e 43** | **101 e 34** |
| fazer o programa: v2 | 480 | 304 |
| fazer o programa: v4, 1 e 4 operários | 131 e 54 | 117 e 37 |

A leitura ficou mais cara que na J2 (fazer `reached` levava 108 ms). O tempo está espalhado pela leitura das expressões;
diminuir o valor de uma expressão de 96 para 80 bytes não mudou nada. Tamanho: nos 182 programas que as duas entregam,
313.328 bytes contra 340.032 da v2.

**A estrutura, isolada.** O mesmo compilador escrito com frente, meio e fundo leva de 1,31 a 1,49 vez o tempo do outro, e o
programa pronto sai igual (1,01).

## 2. Editar

| De salvar até poder rodar | |
|---|---|
| v2, com cache | 14,1 ms (4 mil funções) |
| v3, processo aberto | 0,7 ms (54 mil); 5,4 até a resposta inteira |
| protótipo | **11 a 34 µs** |
| nada mudou, programa guardado, v3 | 1,75 ms |

## 3. O programa pronto

| ms, processo inteiro | `fib` | `nest` | `calls` | `tiny` | `coll` | `array` |
|---|---|---|---|---|---|---|
| protótipo | 175 | 53,7 | 183 | 210 | 96,7 | 11,2 |
| v3, depois do gate | 164 | 52 | 208 | 206 | 86,3 | 11,1 |
| `gcc -O1` | 235 | 55,8 | 209 | 208 | 192 | 12,7 |
| `gcc -O2` | 75 | 55,8 | 209 | 208 | 52,4 | 6,6 |
| `clang -O2` | 135 | 46,4 | 205 | 80,6 | 40,9 | 6,7 |
| Go | 215 | 68,6 | 238 | 316 | 74,5 | 14,6 |
| LuaJIT | 321 | 539 | 1.149 | 211 | 760 | 19,3 |

As linhas da v3 são de outra bancada, em tempo de processador: servem de ordem de grandeza.

**A v4 em J2 (30/12), com os rivais medidos na mesma hora**, a menor de 7 rodadas:

| ms, processo inteiro | `fib` | `nest` | `calls` | `tiny` | `coll` | `array` | média, `gcc -O2` = 1 |
|---|---|---|---|---|---|---|---|
| **v4** | 118 | 51,6 | 180 | 208 | 42,4 | 3,0 | **0,98** |
| `gcc -O2` | 72,9 | 54,2 | 207 | 206 | 50,9 | 5,0 | 1 |
| `clang -O2` | 132 | 44,5 | 203 | 77,6 | 39,2 | 4,7 | 0,95 |
| protótipo | 180 | 51,4 | 181 | 210 | 89,3 | 8,5 | 1,46 |

A média esconde o `fib`: ali o `gcc -O2` ainda é 1,6 vez mais rápido. Em `tiny`, o `clang` é 2,7 vez.

**Tamanho:** 55 programas entregues pela v4 e pela v2: 48.832 e 48.038 bytes.

- **Em média, o protótipo fica no nível do `gcc -O1`.** O `gcc -O2` é 1,4 vez mais rápido, e o `clang -O2`, 1,6.
- De onde vem a distância: abrir a recursão (`fib`), trocar desvio por conta (`coll`), vetores (`array`).
- **Laços sobre arrays** (`map, map, fold`): protótipo com promise e lanes, 4,2 ms; `gcc -O3`, 8,0; v2, 38; v3, 293 antes do
  gate e 81 depois.

**Tamanho:** 241 programas entregues somam 147.594 bytes na v3 e 632.146 na v2. O `hello` tem 234 bytes na v2 nativa.

## 4. O que decidiu a v4 (30/12)

| Pergunta | Resposta | Fonte |
|---|---|---|
| fechar o programa inteiro por sinais? | não. 54 mil funções: uma leitura, de 0,7 a 1,0 ms; por sinais, de 1,0 a 1,9; com 4 operários, no melhor caso, empate | [signals.c](../experiments/jacquard/signals.c) |
| tarefa com quadro ou com pilha? | quadro: de 1,6 a 4 ns por vez e 32 bytes, contra 24 a 112 ns e 4 KB | [frames.c](../experiments/jacquard/frames.c) |
| quanto custa um strand? | uma etapa, de 36 a 40 ns com 1 operário e de 12 a 21 com 4; três etapas, de 89 a 94 e de 26 a 38. A meta era 100. Uma obra nua do motor custa de 2 a 3 ns, e uma tarefa verde, de 78 a 112 | `make tear-bench` |
| garfo recursivo precisa de quadro por ramo? | não. Junção na própria pilha: de 5 a 8 ns por garfo. Árvore de 67 milhões de folhas: de 237 a 296 ms em série, de 64 a 78 com 4 operários, e no máximo 4 KB de pilha em cada um | [joins.c](../experiments/jacquard/joins.c) |

## 5. Medido e abandonado

Para ninguém tentar de novo sem um fato novo.

| Ideia | O que deu |
|---|---|
| um vetor por campo na tape | de 1 a 4% mais lento |
| gerar só o que é chamado | poupa menos de 20%, e pode custar metade a mais |
| endereço estável tirado do conteúdo | de 34 a 55% do código vazio |
| escolher a versão de um laço medindo a chamada inteira | +14%. **Por fatia, dentro da chamada**, passou: +0,2%, e 0,9% gasto medindo |
| fixar em código um valor lido na partida | nada, no GCC |
| numerar funções em obras | de 4,2 para 8,1 ms, com 4 núcleos |
| `restrict` e checagem de limite apagada, no C | nada em `map` |
| agrupar funções quentes, ordenar ramos por perfil | no máximo 0,3%, e num caso piora 4,3% |
| stencil como gerador principal | código de 4,7 a 9 vezes mais lento que com registradores |
| achar por hash de blocos o que mudou no texto | um byte inserido muda metade; comparar pelas duas pontas leva 0,27 ms em 3,4 MB |
| avaliar a função para achar o tipo de um círculo | dá tipo errado sem aviso |
| GPU integrada | 8%, só no maior caso |

## 6. Provado, e não só medido

- Codificador x86-64 do protótipo: 469 mil contas, 0 erradas.
- Protótipo contra v3: 3.350 programas sorteados com argumento conhecido, 116 deles com parada, 0 diferentes. Mas antes 30
  mil sorteados tinham passado com onze erros escondidos: **o sorteio só acha o que ele sabe escrever.**
- v3 em `71e32ef`: 309 programas checados com 0 diferenças da v2; 152 e 66 rodados pelo C e 242 em código de máquina, 0
  diferentes; 265 entregues iguais ao `--run`, 44 sem suporte.
