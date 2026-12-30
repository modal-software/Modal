# O que os outros ensinam

Resumo de um estudo de 20 linguagens e de vários compiladores, lidos no código, e não só na documentação. Os textos
completos, com trecho e link de cada fonte, estão no git: `git show 71e32ef:docs/study.md`.

## 1. Linguagens

| Linguagem | O que tem de bom | O que o Modal toma | O que deixa |
|---|---|---|---|
| **Koru** | o consumidor dá um braço para cada evento do produtor; canal em que `ok` entrega o bloco e `full` o devolve | canal que só transfere a posse se deu certo; produtor especializado para quem consome | a notação própria |
| **Par** | cada valor linear é usado uma vez; a ligação entre processos é uma árvore, e por isso não trava | dividir trabalho entregando pedaços; provar que não há espera em círculo | escrever o protocolo em toda parte |
| **Roc** | a plataforma dá os efeitos; o programa só os pede | perfil de alvo que diz o que existe | plataforma obrigatória |
| **Koka** | efeitos no tipo; reaproveita memória quando o dono é único | efeitos deduzidos, na ficha; atualização no lugar | contagem de referências |
| **Jai** | roda qualquer código na compilação | comptime sem palavra especial | build que depende do relógio e da rede |
| **Bend / HVM** | divide a árvore de trabalho sozinho | garfo sobre dados que ninguém mais alcança | runtime que decide tudo |
| **Futhark** | junta `map`, `map`, `fold` num laço só | `promise` no gate | linguagem só de arrays |
| **Vale** | gerações para achar uso depois de solto | pesar isso só para pools de objetos | custo em todo acesso |
| **Effekt** | capacidades que não escapam do bloco | contexto que não sai da função que o recebeu | handlers gerais |
| **Nim** | regras de posse e limpeza deduzidas | decidir a posse antes do código | destruidor escondido |
| **Silk** | permissões dadas na entrada | limites por domínio no `build.modal` | anotação em cada função |
| **Kavach** | mostra o que não conseguiu verificar | `--audit` com o motivo | recusar o que não prova |
| **CleverLang** | publica o que foi verificado e de que depende | *claims* com o que cada um afirma | |
| **Ante** | efeitos e versões por tipo | estados de uma especialização: reservada, pronta, falhou | |
| **Carbon** | separa «serve para todo tipo» de «feito por tipo» | identidade do tipo separada do layout | |
| **Vx** | corpos em paralelo sobre tabela congelada | o mesmo | modo paralelo opcional |
| **Nax** | plano de chamada explícito por alvo | o alvo é uma descrição | |
| **Jacket** | mostra onde o compilador decide | relatório das escolhas | |
| **Revo** | estágios como casos definidos | regra por classe de estágio | |
| **Elixir / Erlang** | supervisão: recomeça a parte que caiu | o **keeper**, no compilador; `n, e := f()`, no programa | processos com memória dinâmica |

Lidos depois, para a concorrência: **[Embassy](https://docs.rs/embassy-executor)** (tarefas em memória fixa, sem heap),
**[Zig](https://kristoff.it/blog/zig-new-async-io/)** (I/O é um valor que o chamador passa) e **Go** (uma pilha que cresce por
tarefa, e um runtime). O Modal fica com as duas primeiras ideias.

## 2. Compiladores

| Quem | O que faz | O que nos ensina |
|---|---|---|
| **LLVM, GCC** | centenas de passes sobre formas que são objetos | o código é melhor que o nosso; o preço é dezenas a centenas de vezes no tempo |
| **Cranelift** | uma forma só para o meio, e um verificador do alocador de registradores | conferir o resultado sai mais simples que provar o alocador |
| **QBE** | poucas passadas, em C pequeno | muito pode sair de pouco |
| **TPDE** | uma leitura para analisar, outra para gerar | duas leituras bastam para empatar com `-O0`, 12 vezes mais rápido |
| **Umbra** | gera código direto, para consultas | a latência manda |
| **LuaJIT** | vetor de linhas, dobra ao escrever, código de trás para a frente | é o avô do gate, da tape e da backward |
| **copy-and-patch** | cola moldes prontos | rápido de gerar, mas registradores fixos custam caro |
| **Zig** | análise e geração por função, edição no lugar | por função funciona numa linguagem de verdade |
| **rustc** | perguntas com resposta guardada | serve à edição; esperar no meio trava |
| **Go** | compila depressa, um nível só | previsível vale mais que o máximo |
| **Alive2** | prova que uma troca de código está certa | provar cada resultado, em vez do programa inteiro |
| **V8, JavaScriptCore** | melhoram rodando | só ganham quando sabem algo que só existe rodando, e levam o compilador junto |
| **MLIR** | muitas formas, uma por domínio | é o contrário do que queremos: uma só |

## 3. O que nos diferencia, dito sem exagero

- **A função é a unidade de tudo:** paralelismo, falha, prova e edição.
- **O compilador e o programa usam o mesmo modelo** de tarefa, sinal e quadro.
- **Duas leituras, e nenhuma fila de passes.** Uma otimização é uma regra do gate, uma escolha da backward, uma conta ao
  fechar o laço ou um campo do card.
- **Nada do compilador vai no programa.**

O que o mercado faz melhor: vetorização geral, reordenação, fórmulas no lugar de laços, dezenas de alvos e trinta anos de
uso. Uma linguagem nova raramente venceu pela arquitetura do compilador. Venceu porque resolvia um problema de quem a usa.
