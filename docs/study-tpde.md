# O TPDE por dentro, comparado com o backend nativo do Modal

Pesquisa de 15/12/2026 · Fluxo de referência · emissão direta da MIR (passo inspirado no TPDE)

O fluxo de referência pede uma emissão rápida direto da MIR, no estilo do TPDE, sem depender dele
nem do LLVM. Este estudo lê como o TPDE faz isso, mede onde vai o tempo do backend nativo do Modal
e separa o que vale trazer do que não serve aqui.

Resposta curta. O backend nativo do Modal já tem a forma do TPDE: lê uma IR só (a MIR), não monta
outra representação, escreve bytes direto num buffer e usa trechos de código gerados a partir de C
(os stencils, como os "snippet encoders" do TPDE). A diferença que pesa é a alocação de
registradores. A do Modal itera a vivacidade até um ponto fixo e faz um linear scan com
ordenação; a do TPDE passa uma vez, em tempo linear. No programa `reached`, o backend nativo é 23%
das instruções da compilação inteira, e a alocação de registradores é 39% do backend. É por aí que
o próximo ganho de emissão está.

## O que é o TPDE

TPDE é um framework de backend de compilador (Schwarz, Kamm, Engelke; artigo arXiv 2505.22610,
CGO 2026; código em github.com/tpde2/tpde). Ele se adapta a uma IR em SSA já existente e gera
código de qualidade próxima de `-O0` com latência baixa, para JITs de primeira camada e builds sem
otimização. O TPDE-LLVM, a versão para LLVM IR, tem estes números no artigo:

| medida | resultado do artigo |
|---|---|
| tempo de compilação contra LLVM `-O0` | 8 a 24x mais rápido (média geométrica 12,15x em x86-64, 18,96x em AArch64) |
| tempo de execução do código | dentro de ±9% do `-O0`; copy-and-patch ficou 2,38x mais lento |
| tamanho do código | +43% em x86-64, +49% em AArch64 (sobra de prólogo e epílogo) |
| compilação de ponta a ponta | a parte do backend cai de 15% para 2%, cerca de 17% mais rápido |
| entrada já otimizada (`-O1`) | 85,8x / 80,0x mais rápido que LLVM `-O1`; código 1,54x / 1,77x mais lento que `-O1` |

Os autores dizem onde ele perde: compila mais devagar que copy-and-patch, aloca registradores de
forma gulosa e local, faz pouca seleção de instruções, gera código maior e não trata tipos além de
i128, float, double e vetores, nem asm inline.

## Como o TPDE gera código, e o equivalente no Modal

O TPDE trabalha em três passadas por função: análise, atribuição de valores com alocação de
registradores durante a emissão, e o acabamento (prólogo, epílogo, informação de unwind).

| parte do TPDE | como funciona | no Modal |
|---|---|---|
| adaptador de IR | template C++ com handles; cada valor tem partes, tamanho, banco de registradores e um número único | não há: a MIR é a única IR, plana (`MirInst` de 24 bytes), com slots em vez de valores SSA |
| numeração e layout de blocos | ordem pós-reversa (RPO), com cada laço contíguo | blocos na ordem da MIR. Todo laço do Modal é uma função que chama a si mesma, que o lowering vira um salto para trás (`self_loops`): o corpo do laço já é uma faixa contígua |
| laços | análise de Wei et al. (inclui laços irredutíveis), árvore de laços de Kohn et al., a função inteira tratada como um laço | não existe como passo. A faixa de cada laço sai de graça do salto para trás (o novo `call_depths` em `registry.c` a calcula em tempo linear) |
| vivacidade | Kohn et al., tempo linear, com contagem de usos; cada valor tem um intervalo [bloco inicial, bloco final] e uma marca "termina dentro do último bloco"; viver através de um salto para trás vale o laço inteiro | `regalloc.c`: vivacidade por blocos iterada até um ponto fixo, depois "webs" (renomeia valores que morrem no bloco), depois a vivacidade de novo sobre os nomes, e um intervalo por nome |
| alocação | gulosa e local, durante a emissão: o registrador livre de menor número, senão despejo em rodízio. Valores de cabeçalho de laço podem ganhar um registrador callee-saved fixo. Sem estado por bloco: antes de um salto para um bloco com vários predecessores, tudo que não é fixo vai para a memória | linear scan de Poletto e Sarkar sobre a função inteira, antes de emitir: intervalos ordenados pelo início; sem registrador livre, fica na memória o intervalo que termina por último. Registradores preservados para o que cruza chamada, de rascunho para o resto |
| seleção de instruções | "snippet encoders": funções em C/C++ compiladas pelo Clang até o Machine IR do LLVM, de onde o `tpde-encodegen` gera codificadores com operandos parametrizados, imediatos e modos de endereço dobrados | dois caminhos. Stencils gerados de C pelo `stencilgen` com gcc (sem LLVM), copiados e remendados como em copy-and-patch, para chamadas, saída, traps e a divisão em x86-64. Para a função com registradores, `emit_regs` codifica cada operação à mão (uma a quatro instruções de máquina) |
| montador | próprio (o LLVM-MC era lento) | próprio: `put_bytes` direto no buffer, correções de chamadas no fim |
| prólogo | quadro com frame pointer sempre; o prólogo reserva o máximo de registradores salvos e é remendado no fim, com NOPs | os registradores já são conhecidos antes de emitir, então o prólogo sai certo da primeira vez, sem sobra |

## Onde vai o tempo no Modal

Medido com `valgrind --tool=callgrind` (instruções executadas, sem ruído de relógio) compilando
`reached` para x86-64: 54.001 funções baixadas, 50.221 alcançadas e geradas, 348.311 instruções
de MIR no total (6,5 por função em média). Total: 2,158 bilhões de instruções; o que falta nas
linhas abaixo é declaração, ligação entre módulos e o início do processo.

| fase | instruções | parte |
|---|---|---|
| ler e analisar o texto (`unit_load` mais os corpos lidos sob demanda) | 330 M | 15% |
| checagem semântica, sem a leitura dos corpos e sem a geração | 412 M | 19% |
| lowering para MIR e otimização (`mir_lower`) | 698 M | 32% |
| dos quais otimização (`opt.c`) | 152 M | 7% |
| guardar a MIR até o fim (`later_hold`) | 25 M | 1% |
| backend nativo por função (`native_function`) | 504 M | 23% |
| dos quais alocação de registradores (`regalloc`) | 195 M | 9% |
| dos quais vivacidade (`liveness`) | 44 M | 2% |
| dos quais codificação (`x_bin`, `x_op`, `x_store`, `x_slot`, `put_bytes` e outros) | cerca de 280 M | 13% |
| dos quais `frame_bytes`, recalculado a cada função | 27 M | 1% |
| fim do backend (`native_end`: shake, ICF, correções, arquivo) | 47 M | 2% |

São cerca de 10.000 instruções de backend por função, ou perto de 1.500 por instrução de MIR. A
maior parte do custo por função é fixa: preparar a vivacidade, os intervalos e os mapas de slots,
mesmo numa função de quatro instruções. Nenhuma linha isolada domina a alocação; o custo está
espalhado pelas várias passadas sobre a função.

## O que vale trazer do TPDE

1. **Vivacidade em uma passada.** A MIR do Modal tem uma vantagem que o TPDE não tem: os laços são
   faixas contíguas, conhecidas pelo salto para trás. Um valor vivo na entrada do laço e lido
   depois do salto vive pela faixa inteira, como na regra do TPDE. Com isso a vivacidade sai em
   tempo linear, sem ponto fixo, e o intervalo de cada valor é [primeira definição ou entrada do
   laço, último uso ou fim do laço].
2. **Contagem de usos e alocação gulosa durante a emissão.** Liberar o registrador no último uso
   dispensa a ordenação dos intervalos e uma das passadas sobre a função. O Modal pode manter o
   que já faz melhor que o TPDE: decidir os registradores salvos antes de emitir, para que o
   prólogo não precise de sobra.
3. **Custos fixos por função fora do laço.** `frame_bytes(&ST_call)` é recalculado a cada função
   (27 M instruções em `reached`); é um valor da arquitetura, que pode ser calculado uma vez.

Os três mexem em `emit.c` e `regalloc.c`. Ficam para um passo próprio, combinado com o trabalho
local de registradores (`MODAL_REGS=leaf`), que muda os mesmos arquivos.

## O que não serve aqui

- **O adaptador em template.** Existe para o TPDE servir a várias IRs. O Modal tem uma só.
- **O `tpde-encodegen`.** Gera os codificadores a partir do Machine IR do LLVM, o que seria uma
  dependência do LLVM no build. O `stencilgen` do Modal faz o papel equivalente com gcc e C puro.
- **Despejar tudo nos limites de bloco.** O TPDE faz isso porque aloca bloco a bloco. O Modal já
  aloca a função inteira e não precisa.
- **Prólogo remendado.** Custa ao TPDE 43% a mais de código. O Modal não paga isso.

## Relação com o fluxo de referência

Este estudo cobre a primeira linha do fluxo: a emissão rápida. A forma do backend já está certa. O
ganho que falta é baratear a alocação de registradores, e a medida acima diz quanto se pode ganhar
no máximo: a alocação inteira é 9% da compilação de `reached`.

O passo seguinte do fluxo, a ordem das funções pelo grafo de chamadas, está em
[study-order.md](study-order.md). Ele usa a mesma propriedade da MIR (laços contíguos) para pesar
as chamadas feitas dentro de laços.

## O que não foi verificado

- O código-fonte do TPDE não foi lido arquivo por arquivo. Este estudo usa o artigo e a estrutura
  do repositório.
- Os números do TPDE são do artigo, em outra máquina e outra IR. Não há comparação lado a lado.
- A divisão por fase é de instruções executadas (callgrind), não de tempo. Cache e previsão de
  desvios não entram.
