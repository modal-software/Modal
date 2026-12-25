# Compilar uma família de funções uma vez

Pesquisa de 14/12/2026 · [Partida e reúso](study.md#512-partida-fria-e-reutilização-de-código) · [Fila](issues.md#p3-independência-da-toolchain-e-pesquisa)

**Aposta para o Modal.** Gerar uma implementação nativa compartilhada para uma família de funções que só diferem em dados. Especializar uma variante apenas quando a constante permitir uma otimização que pague o custo de separá-la. Isso muda a unidade de compilação e funciona tanto em memória quanto em ELF. Pode economizar trabalho inclusive no primeiro processo, com o disco vazio. A pergunta decisiva é quanto código real do Modal admite esse tratamento.

Hoje [fold_identical](../src/v2/compiler/backend/native/emit.c) compara funções já emitidas. Mesmo quando elimina uma cópia, o compilador já pagou sua geração. F2 reaproveita produtos de um build anterior. A proposta é reconhecer a forma **antes** de otimizar e emitir cada ocorrência, ainda no primeiro build. A checagem de cada corpo continua obrigatória.

## Quatro mecanismos que vale testar

| Trabalho | Evidência e limite | Ensaio no Modal |
|---|---|---|
| [LLVM GlobalMergeFunctions](https://llvm.org/docs/doxygen/GlobalMergeFunctions_8h_source.html) | Duas rodadas com hashes estáveis identificam diferenças entre constantes e permitem parametrizar funções. Há precedente para a fusão. | Registrar uma forma durante o lowering. Ao encontrar outra ocorrência, verificar igualdade estrutural integral. Comparar uma rodada com uma coleta prévia para evitar reemitir a primeira função. |
| [Palumbo et al., CGO 2026](https://2026.cgo.org/details/cgo-2026-papers/55/Practical-Are-Abstract-Interpreter-Baseline-JITs-Worth-It-An-Empirical-Evaluation-t) | Na VM Pharo, a interpretação abstrata durante a compilação reduziu o tamanho médio do código em 12% e aumentou a velocidade média de execução em 10% frente à tradução direta, sem aumento observado no custo de compilação JIT. | Na primeira passagem por blocos retos, manter para cada valor uma constante, registrador ou slot. Adiar movimentos até o uso. Medir contra o alocador atual e contra MODAL_REGS=0. Não somar esses percentuais aos ganhos locais. |
| [Titzer, interpretação no próprio formato](https://arxiv.org/abs/2205.01183) e [compilação em uma passagem](https://arxiv.org/abs/2305.13241) | O Wizard executa Wasm validado sem convertê-lo para outro bytecode. O trabalho seguinte integra um compilador simples. O fonte Modal ainda exige análise, tipos e lowering. | Com HOST-01, executar MIR já verificada de rotinas raras e emitir diretamente os laços. Medir RAM da MIR retida, pontes entre modos, primeira chamada e tempo total. Se a MIR custar mais que o código evitado, descartar. |
| [Weval, PLDI 2025](https://www.c1f.net/pubs/pldi2025_weval.pdf) | Avaliação parcial especializa um interpretador usando a parte conhecida da entrada e deixa um programa residual. A especialização também custa tempo e espaço. | Fazer o movimento inverso da fusão quando um parâmetro conhecido eliminar um ramo grande. Ensaiar um decodificador com formato fixo e bytes dinâmicos. Comparar com o folding de comptime existente e cobrar todo o tempo de especialização. |

O primeiro mecanismo diminui a quantidade de corpos. O segundo reduz o custo por corpo. O terceiro evita emitir parte deles. O quarto justifica gastar mais em poucos casos. Testar isoladamente antes de combiná-los.

## Experimento local com constantes

[Script reproduzível](../src/v2/tools/experiments/families.py). Linux x86-64, Ryzen 3 3200G, árvore local sobre f84b22c. Executar duas vezes na raiz após make.

```sh
taskset -c 2 python3 -I src/v2/tools/experiments/families.py -n 31
```

Cada função soma uma constante distinta a uma global mutável e aplica oito vezes a transformação inteira (3x + 7) / 2. Todos os corpos são chamados. O gerador calcula a soma esperada em Python e exige status zero e saída exata. Cada lote descarta uma rodada inicial e alterna as variantes em ordem pseudoaleatória. Cada amostra abre um processo novo, sem limpar o cache do SO. O tempo inclui a espera do processo e a leitura da saída.

| 512 variantes | Fonte em bytes | ELF em bytes | Comando completo p50 / p95 em ms, lotes 1 e 2 | ELF longo p50 / p95 em ms, lotes 1 e 2 |
|---|---:|---:|---|---|
| Um corpo por constante | 95.157 | 153.578 | 21,156 / 21,485 · 21,616 / 25,339 | 15,249 / 15,896 · 14,254 / 14,810 |
| Uma função intermediária por constante chama o corpo comum | 33.375 | 39.022 | 5,459 / 6,320 · 5,775 / 7,145 | 17,702 / 19,198 · 17,695 / 18,586 |
| Chamada direta ao corpo comum | 15.671 | 25.198 | 3,918 / 4,312 · 4,201 / 5,860 | 14,719 / 15,850 · 14,656 / 15,834 |

O comando completo usa `-b native --run` sem cache de produtos e uma rodada do programa. O teste longo executa o ELF pronto por 3.906 rodadas, 1.999.872 avaliações por processo. A geração dos fontes fica fora da medição. O binário compartilhado direto ficou **83,6% menor**. A vantagem de tempo no ELF longo mudou de sinal entre lotes. Com 32 variantes, a chamada compartilhada direta perdeu nos dois lotes (14,823 contra 14,307 ms e 14,941 contra 14,405 ms), com p95 de 49,686 ms no segundo lote compartilhado. A função intermediária perdeu nos dois tamanhos.

**Limite da evidência.** Trata-se de três programas equivalentes escritos de formas diferentes. A redução no fonte também barateia leitura, parsing e checagem. O ensaio mede a oportunidade de mudar a representação, sem isolar o ganho de um passe automático. Não mede tempo até o primeiro byte, RSS ou CPU. O conjunto foi construído para ter repetição máxima. Não extrapolar para aplicações comuns.

## Próximo experimento com o mesmo fonte

1. Contar em modo de observação as famílias em exemplos, std, programas gerados e uma aplicação real. Separar ocorrências por especialização genérica e por funções escritas à mão. Descontar as que o emissor já funde. Medir custo do reconhecimento inclusive quando nenhuma família existe.
2. Começar por folhas privadas de chamadas diretas, sem endereço observável, efeitos, traps, ponteiros, recursão ou ABI externa. Permitir apenas literais inteiros de dados de mesmo tipo. Manter iguais fluxo, largura, sinal, layout e operações. Recusar constantes que provam limites, definem tamanho, alteram divisão, selecionam instrução ou eliminam ramos. Uma colisão de hash só inicia a comparação.
3. Comparar no mesmo fonte o compilador atual, o contador e a transformação. Passar a constante diretamente no chamador. Recalcular janela, pilha e orçamento de RAM. Se a família mudar, invalidar também os chamadores afetados em F2. Testar edição que une e depois separa duas variantes, com build limpo como controle.
4. Medir separadamente tempo até a primeira saída, término, CPU, pico RSS, bytes emitidos, páginas, disco e execução longa. Para cada família, comparar o tempo poupado na geração com reconhecimento, reescrita e custo extra por chamada multiplicado pelo uso. Se a execução piorar, calcular quantas chamadas anulam a economia. Sem perfil, manter o caminho atual em casos incertos.
5. Exigir paridade com C, nativo em memória e ELF, diagnósticos e local de falha, fuzz, sanitizers e repetição em arm64. Não promover a padrão com base no caso sintético. Perfis opcionais podem orientar o próximo build sem exigir um serviço residente.

## Implementações recentes e critérios de confiança

AOT e JIT indicam quando o compilador trabalha. Para escolher uma técnica para o Modal, vale separar o algoritmo de emissão, o formato executado e a propriedade verificada. Os trabalhos abaixo usam cargas e controles diferentes. Nenhum demonstra superioridade simultânea em latência, execução, memória e correção sobre os dois modos.

### TPDE e a emissão a partir da IR existente

O [TPDE](https://docs.tpde.org/) oferece um adaptador para percorrer a representação intermediária do cliente. A implementação de [LingoDB, ADMS 2026](https://db.in.tum.de/~jungmair/papers/adms-2026-fast-compilation.pdf) usa trechos em C/C++ para produzir, durante a construção do compilador, funções que emitem instruções durante a compilação das consultas. O projeto TPDE-LLVM reporta geração 10–20 vezes mais rápida que LLVM -O0 com qualidade de código semelhante. O [rustc experimental](https://rustc-dev-guide.rust-lang.org/tpde/internals.html) prevê retorno ao LLVM para funcionalidade ausente. Nenhum desses números mede o Modal.

O [emissor nativo](../src/v2/compiler/backend/native/emit.c) já consome MIR e combina instruções diretas com stencils. A parte a testar é gerar **encoders** a partir da semântica de poucas operações. O encoder escolhe operandos e escreve instruções para os registradores disponíveis. Um stencil preexistente precisa das posições de remendo previstas no molde. Comparar custo de gerar e distribuir os encoders, tempo de emissão e qualidade do resultado. O caminho nativo permanece independente de LLVM e TPDE.

### Referência de produção para EXP-01 e EXP-05

Os [autores do TPDE](https://discourse.llvm.org/t/tpde-llvm-10-20x-faster-llvm-o0-back-end/86664) relatam vantagem de aproximadamente 2× em execução para os backends otimizadores do LLVM sobre IR otimizada. A [documentação do TPDE](https://docs.tpde.org/tpde-llvm-main.html) explicita limitações na geração vetorial. No [estudo do próprio Clang](https://github.com/llvm/llvm-project/blob/main/bolt/docs/OptimizingClang.md), o LLVM mostra ganho de até 15% com BOLT sobre PGO e LTO. As cargas diferem. Esses fatores não podem ser multiplicados para estimar a diferença no Modal.

Como benchmark externo opcional, comparar o ELF nativo do Modal ao mesmo programa pelo backend C com Clang -O3, depois com LTO, depois PGO e por fim BOLT, mantendo as etapas anteriores. Fixar CPU e recursos de ISA equivalentes. Usar entradas representativas de treinamento separadas das entradas de avaliação. Coletar o perfil BOLT no binário já otimizado com PGO. O caminho C mede a cadeia completa, incluindo diferenças de lowering. Uma comparação isolada de TPDE-LLVM exige a mesma IR de entrada para ambos os backends.

Registrar separadamente preparação, instrumentação, treinamento, reconstrução, pós-link, pico RSS, bytes de perfis, tamanho final, primeira resposta e vazão sustentada. Para uma carga fixa, dividir o custo adicional de preparação pelo tempo poupado por execução para estimar quantas execuções amortizam o investimento. Se não houver economia por execução, não há amortização por tempo. Repetir com perfil desatualizado e verificar saída, status e traps. Um ganho de emissão em EXP-05 sozinho não justifica trocar o caminho de produção.

### Compilação seletiva e layout incremental

**Decisão de arquitetura · 15/12/2026.** O Modal implementará as estratégias na própria MIR, no emissor nativo e na composição final dos fragmentos. TPDE, LLVM -O3, Propeller e BOLT são referências de projeto e controles externos opcionais. A compilação nativa e a execução devem funcionar sem LLVM IR, bibliotecas dessas ferramentas, otimizador externo ou segunda ABI. A combinação abaixo ainda é experimental.

| Estratégia | Aplicação proposta no Modal |
|---|---|
| Emissão rápida inspirada no TPDE | Gerar instruções diretamente da MIR verificada. Comparar encoders próprios com o caminho atual de registradores e stencils. Manter o emissor atual para operações sem suporte. |
| PGO próprio | Coletar por opção contagens de arestas, chamadas e retornos de laços com identificadores estáveis. Distinguir ordem de primeira chamada, frequência e custo observado. Sem perfil válido, usar a política de base. |
| Estratégias de -O3 | Estender o [otimizador MIR](../src/v2/compiler/mir/opt.c) com inlining seletivo, movimentação de operações invariantes e desenrolamento limitado. Começar por um laço de PERF-03. Só mover operações sem efeitos ou traps quando as dependências permitirem, inclusive se o laço executar zero vezes. Avaliar vetorização separadamente com prova de independência e despacho por CPU. |
| Especialização incremental persistente | Reusar o grafo e o log de consultas F2. Criar variantes apenas para regiões cujo ganho esperado pague o custo. Exigir prova ou guarda com caminho genérico para hipóteses sobre valores. |
| Layout inspirado no [Propeller](https://github.com/google/llvm-propeller/blob/main/Docs/OptimizeClangO3WithPropeller.md) | Agrupar funções chamadas em sequência na composição dos fragmentos relocáveis. Começar com funções inteiras. Separar blocos frios apenas quando houver metadados de arestas e relocações internas. |
| Ajustes finais inspirados no [BOLT](https://github.com/llvm/llvm-project/blob/main/bolt/README.md) | Com tamanhos e destinos conhecidos, avaliar inversão de desvios para favorecer o caminho frequente e remoção de saltos ao bloco seguinte. Usar os metadados do emissor antes de publicar a imagem. Recalcular deslocamentos, alinhamento e locais de traps após mudanças de tamanho. |

**Exemplo de edição.** Se apenas a frequência das chamadas mudar, tentar uma nova ordem dos fragmentos sem repetir o lowering. Se a ordem interna de blocos ou a especialização mudar, regenerar as regiões afetadas e revalidar os chamadores que incorporaram seus corpos. Manter a mesma convenção de chamada, pilha de valores e recuperação de panics em todas as variantes. O perfil orienta decisões de custo e jamais autoriza remover uma verificação de segurança.

**Orçamento.** Promover uma região quando o número esperado de chamadas até a próxima invalidação multiplicado pelo tempo poupado por chamada superar o custo de otimizar, validar, armazenar e recompor o programa. Incluir o custo da coleta no total do projeto. Impor limites independentes de RAM e disco.

**Persistência.** Separar identidade semântica, variante de código e layout final. Para variantes, incluir identidade do gerador, versão, alvo, ABI, recursos de CPU, opções, dependências e decisões de especialização. Se o perfil altera a geração, registrar seu conteúdo relevante ou as decisões completas que determinam os bytes. Associar perfis de endereços à imagem exata. Não aplicar offsets de um ELF antigo ao seguinte. Publicar apenas variantes validadas, com limite de versões e descarte por custo. Em caso de dúvida, regenerar pelo caminho de base.

**Comparação controlada.** Medir o nativo atual e depois cada estratégia isolada. Sobre a mesma MIR otimizada, comparar a ordem atual, o agrupamento global, os ajustes locais e ambos juntos. Cobrar a coleta e a persistência. Testar também um build sem perfil, sem cache e sem ferramentas externas instaladas. Manter treino separado da avaliação. Medir tempo até primeira saída, p95, vazão, CPU, pico RSS, bytes persistidos e custo total após editar uma folha fria, uma quente e uma dependência compartilhada. Conferir resultados, traps e diagnósticos contra build limpo. Preferir a alternativa mais simples quando a diferença ficar no ruído.

### O teto de um perfil (R94)

Um perfil só serve para escolher melhor. [layout.py](../src/v2/tools/experiments/layout.py) faz a escolha certa à mão, no fonte, e compara com a errada. Se a diferença for pequena, coletar o perfil não pode se pagar. A ordem das funções no ELF segue a do fonte, por isso o ensaio não precisa mudar o compilador.

```sh
taskset -c 2 python3 src/v2/tools/experiments/layout.py -n 31
```

Ryzen 3 3200G, 16/12/2026, ELF pronto, 31 rodadas intercaladas. São 4.096 funções diferentes, em cerca de 1,2 MB de código. As quentes rodam 4 milhões de vezes ao todo e as frias, uma vez cada. «Espalhadas» põe as frias entre as quentes e é a referência. Intervalos de 95% por reamostragem.

| Quentes | Contas do corpo | Espalhadas, ms p50 | Embaralhadas | Juntas |
|---:|---|---:|---:|---:|
| 16 | em cadeia | 84,93 | +0,3% | +0,1% |
| 64 | em cadeia | 84,32 | +0,1% | −0,1% |
| 256 | em cadeia | 84,18 | +0,1% | −0,2% |
| 512 | em cadeia | 84,11 | +0,1% | 0,0% |
| 16 | independentes | 40,61 | +0,3% | −0,1% |
| 64 | independentes | 39,84 | +0,2% | −0,3% |
| 256 | independentes | 39,88 | −0,3% | +4,3% (+4,0 a +4,5) |
| 512 | independentes | 39,58 | +0,5% | −0,2% |

| Escolha | Sem perfil, ms | Com a escolha certa, ms | Diferença |
|---|---:|---:|---:|
| Lado usual do teste primeiro (o outro, 1 em 1.024) | 20,82 | 21,00 | +0,9% (+0,8 a +1,0) |
| Chamada quente escrita no lugar (corpo acima de 32 instruções) | 42,49 | 35,17 | −17,2% (−17,4 a −17,1) |

**Conclusão.** Nesta máquina e até 1,2 MB de código, um perfil para agrupar funções ou ordenar ramos não se paga. A causa dos 4,3% não foi investigada. Código maior, outra CPU e partida com páginas frias não foram medidos. O que rende é o inline, e boa parte dele não precisa de perfil: basta saber que a chamada está num laço.

**O inline dentro do `for`.** O limite maior já existia para função que chama a si mesma. Com ele também no corpo do `for`, 20 milhões de voltas:

| Corpo chamado | Antes, ms | Depois, ms | ELF, B |
|---|---:|---:|---:|
| 6 contas (já entrava no limite) | 143,4 | 143,7 | 830 → 830 |
| 8 contas | 268,7 | 194,8 | 930 → 866 |
| 10 contas | 319,5 | 246,0 | 966 → 902 |

**O que sobra de EXP-01.** Corpos acima de 32 instruções chamados em laço: os 17% da tabela. Subir o limite para todos copia código também onde não há ganho, e é aí que um perfil poderia ajudar. Faltam ainda a coleta, a especialização guardada em F2 e a comparação com uma troca durante a execução.

### Wasmi 2.0 e o custo de cada instrução armazenada

No [relato de engenharia do Wasmi 2.0](https://wasmi-labs.github.io/blog/posts/wasmi-v2.0/), a versão nova atingiu média geométrica de 2,2 vezes a velocidade da anterior no Apple M2 Pro. Uma decisão interna mostra o preço da compactação. Guardar opcodes e consultar uma tabela de destinos economiza espaço na IR, mas perdeu cerca de 10–15% diante de guardar diretamente os endereços dos handlers. A IR do módulo pode ser compartilhada entre instâncias.

Aplicação possível em HOST-01 ou na VM de comptime. Comparar bytes por operação, pico de regiões, custo de preparar a tabela e execução de laços. Manter endereços de handlers restritos ao processo. Para programas executados uma única vez, cobrar a conversão da MIR para qualquer formato compacto. Se a conversão consumir a economia, conservar a MIR.

### SafeJIT e o que uma prova assegura

O [preprint de novembro de 2026](https://arxiv.org/abs/2611.28436) e a [prova navegável](https://microsoft.github.io/SafeJIT/index.html) descrevem um pequeno motor JavaScript com verificação em Lean 4. O teorema cobre ausência de crash para os binários x86-64 e RISC-V no modelo de processo Linux descrito. Essa propriedade por si só permite resultados numéricos incorretos. Não há base para atribuir uma aceleração ao uso de provas.

No Modal, começar com uma propriedade delimitada de RT-01. Para capacidade C em slots e topo T, provar T ≤ C antes de subtrair, depois exigir necessidade N ≤ C − T antes da primeira escrita da janela ou do frame. Incluir argumentos, retornos e temporários. Em falha, a captura deve restaurar o estado anterior. A pilha da máquina exige limite independente. Conferir também resultado e localização do erro por testes diferenciais. Uma prova do modelo aritmético ainda exige demonstrar que as instruções emitidas implementam o modelo.

## Controle local dos emissores

[emission.py](../src/v2/tools/experiments/emission.py) usa a forma separada do gerador acima. Rodar duas vezes após make, na mesma máquina do ensaio anterior.

```sh
taskset -c 2 python3 -I src/v2/tools/experiments/emission.py -n 31
```

Cada par recebe o mesmo fonte. MODAL_REGS=0 força stencils e MODAL_REGS=1 habilita o alocador habitual com fallback. Uma rodada descartada por modo e 31 medidas por lote, ordem pseudoaleatória, processos novos, sem F2, saída verificada pelo cálculo em Python. O comando curto inclui todo o processo nativo em memória com uma rodada. O ELF pronto executa cerca de dois milhões de avaliações. Cada célula de tempo registra p50/p95 em ms no primeiro e segundo lotes.

| Funções | Registradores | Comando curto | ELF longo | ELF em bytes | Pico de regiões do compilador em KiB | Orçamento de RAM do programa em bytes |
|---|---|---|---|---:|---:|---:|
| 32 | Desligados | 3,362/3,888 · 3,557/4,744 | 71,309/86,914 · 72,321/91,452 | 19.006 | 148 | 736 |
| 32 | Habilitados | 3,371/4,418 · 3,395/4,321 | 14,385/17,258 · 14,484/18,997 | 10.346 | 140 | 480 |
| 512 | Desligados | 20,885/21,506 · 21,125/26,081 | 169,490/178,046 · 170,487/191,964 | 287.806 | 1.288 | 736 |
| 512 | Habilitados | 21,239/22,531 · 21,448/30,566 | 14,220/14,719 · 14,313/24,018 | 153.578 | 1.164 | 480 |

O pico vem de regions_touched() no [driver](../src/v2/main.c) e o orçamento vem de --stats durante a geração do ELF longo. Nenhum dos dois mede RSS. A diferença entre modos inclui mudanças de seleção de instruções e movimentação de valores. Não isola o custo da alocação. A dispersão do p95 impede concluir que alterar o padrão melhoraria a partida.

**Decisão experimental.** Manter o padrão atual. O ganho pequeno de desligar registradores no comando curto de 512 funções veio com uma perda de quase 12 vezes no ELF longo. O próximo candidato precisa preservar esse desempenho com menos trabalho de emissão. Começar por folhas inteiras sem efeitos, com soma, subtração e multiplicação. Comparar os três caminhos sobre a mesma MIR e alocação quando aplicável. Conferir larguras, sinal, limites, sobreposição de operandos e spills com oráculo independente. Recusar função não suportada antes de emitir bytes. Exigir medição em aplicação real, CPU, RSS e primeira saída antes de ampliar a cobertura.

### EXP-05 · Acumulador x86-64

Em 15/12/2026, o [emissor](../src/v2/compiler/backend/native/emit.c) ganhou um caminho opcional com `MODAL_REGS=leaf`. Aceita um argumento e um retorno de um slot cada. A primeira instrução lê o slot zero, cada operação lê o resultado anterior e a última escreve no slot zero antes de retornar. Só aceita MIR_BINI de soma, subtração e multiplicação. Verifica a cadeia inteira antes de emitir, mantém o valor em RAX e normaliza a largura a cada operação. Reusa o encoder de imediatos do backend. Dispensa a alocação geral nesse caso. Para outras formas e para ARM64 segue o caminho habitual. O cache F2 distingue os modos. O contador `leaf emitted` em --stats só inclui emissões novas.

```sh
make
python3 -I src/v2/tools/experiments/leaf.py
MODAL_REGS=leaf sh src/v2/tests/run.sh
taskset -c 2 python3 -I src/v2/tools/experiments/emission.py --leaf -n 31
```

O [teste diferencial](../src/v2/tools/experiments/leaf.py) compara os três modos em ELF e --run com Python. Cobre mínimos, máximos, zero e um nos oito tipos inteiros com e sem sinal (8 a 64 bits), além de uma cadeia com divisão final que deve ser recusada. Exige oito emissões especializadas. Em ensaio separado com --cache, alternar padrão → leaf → leaf → padrão regenerou, regenerou, reutilizou e regenerou o fragmento, mantendo a saída 1152.

O novo gerador substitui a divisão por dois pela subtração de dois para exercitar o caminho elegível. Cada uma das N funções tem 25 operações e o ensaio exige N emissões especializadas no build longo. Comparar apenas dentro desta tabela. Dois lotes no Ryzen 3 3200G, Linux x86-64, 31 amostras por modo em cada lote, com o protocolo anterior. Tempos em ms, p50/p95.

| N | Modo | Comando curto, lotes 1 e 2 | ELF longo, lotes 1 e 2 | ELF em bytes | Pico de regiões em KiB |
|---:|---|---|---|---:|---:|
| 32 | Stencils | 3,632/4,861 · 3,079/3,471 | 20,187/25,638 · 16,545/19,950 | 11.550 | 140 |
| 32 | Padrão | 3,643/5,753 · 3,117/3,535 | 17,438/21,999 · 14,282/17,143 | 10.346 | 140 |
| 32 | leaf | 3,572/11,868 · 3,056/3,356 | 14,571/20,293 · 12,051/14,338 | 5.546 | 136 |
| 512 | Stencils | 18,683/18,809 · 18,715/19,295 | 16,564/17,540 · 16,264/16,592 | 168.510 | 1.172 |
| 512 | Padrão | 19,324/19,561 · 19,350/19,979 | 14,620/14,770 · 14,143/14,474 | 153.578 | 1.164 |
| 512 | leaf | 18,043/18,212 · 18,027/18,517 | 11,769/11,844 · 11,771/11,981 | 76.778 | 1.088 |

**Decisão.** Manter experimental. Com 512 funções o tempo mediano caiu 6,6–6,8% no comando curto e 16,8–19,5% no ELF longo. Com 32 funções o p95 do comando curto piorou no primeiro lote. A carga favorece o acumulador e combina mudanças de alocação e emissão. O próximo teste deve medir cobertura e custo de rejeição em programas reais, tempo até a primeira saída, CPU e RSS. Operações entre dois slots, valores simultaneamente vivos e spills continuam no caminho geral.

### Emissão direta e laços

Em 15/12/2026, três mudanças no caminho nativo habitual, medidas uma sobre a outra. Mesma máquina, ELF pronto, tempo de CPU do usuário em segundos, melhor de 15 execuções por rodada, duas rodadas. Os programas foram escritos para o ensaio e não representam uma aplicação.

| Versão | Soma de array | Aritmética pura | `map` e `fold` |
|---|---|---|---|
| Antes | 0,258 · 0,254 | 0,255 · 0,254 | 0,189 · 0,194 |
| Destino direto e argumentos no lugar | 0,206 · 0,210 | 0,203 · 0,202 | 0,120 · 0,116 |
| Mais o teste no fim da volta | 0,103 · 0,106 | 0,208 · 0,206 | 0,129 · 0,128 |
| C com `clang -O3` | 0,013 | 0,025 | abaixo da resolução |

1. **Destino direto** ([emit.c](../src/v2/compiler/backend/native/emit.c), `x_arith`). `d = a + b` era `mov rax,a; add rax,b; mov d,rax`. Agora a conta usa o registrador de `d`, com `lea` quando `a` continua vivo e instruções de 32 bits nos tipos estreitos. Só x86-64.
2. **Argumentos no lugar** ([lower.c](../src/v2/compiler/mir/lower.c), `settle_loop_args`). Cada volta calculava os argumentos numa janela e os copiava para os parâmetros. A conta passa a escrever no parâmetro onde está, ou desce até o fim da volta, conforme quem ainda lê o valor antigo. Vale para os dois alvos.
3. **Teste no fim** (`test_at_the_end`). O teste de até quatro operações é repetido no fim da volta, e cada volta faz um desvio em vez de dois. Custou cerca de 10% no `map` e `fold` e cortou a soma pela metade.

**Descartado.** Multiplicar por potência de dois com `mov` e `shl` em vez de `imul` piorou o `map` e `fold` de 0,115–0,118 para 0,142–0,145 s, nas duas rodadas, sem ganho nos outros. A causa não foi investigada.

**Custo.** No programa de 54.000 funções, a compilação ficou em 0,289–0,291 s contra 0,293–0,294 s, e o ELF caiu de 3.057.894 para 2.599.758 bytes. Nos exemplos, o total caiu de 213.718 para 210.862 bytes e um programa cresceu 4 bytes.

**Verificação.** 766 casos da suíte (773 com R80, também com ASan e UBSan) e 857 programas aleatórios sem divergência entre C, registradores e stencils. O exemplo [loop_args](../examples/run/loop_args.modal) cobre argumentos que dependem uns dos outros, conferido com um cálculo independente em Python. No arm64 só a emissão foi exercitada, sem execução.

**O que falta para o `clang -O3`.** A diferença ainda é de cerca de 8 vezes nos dois primeiros laços. Em ordem: endereçamento com índice na carga, remoção da segunda checagem de limite quando o teste do laço já a garante, contas invariantes fora do laço, desenrolamento e, à parte, vetorização com despacho por CPU. O perfil próprio, a ordem global das funções e o ajuste final de desvios não começaram.

### Segunda rodada (R90)

Em 15/12/2026, a parte escalar de PERF-03, na mesma máquina. Tempo de CPU do usuário, melhor de 9 execuções, ELF pronto.

| Laço | Antes (s) | Depois (s) | ELF antes → depois (B) | C com `gcc -O2` (s) |
|---|---:|---:|---:|---:|
| Soma de array com `for` | 0,058 | 0,029 | 1.194 → 1.150 | cerca de 0,009 |
| Soma por recursão em cauda | 0,084 | 0,022 | 1.422 → 1.270 | cerca de 0,009 |
| `map` e `fold` da std | não medido | 0,042 | não medido | cerca de 0,009 |
| Divisão com sinal por constante | 0,627 | 0,072 | 1.046 → 930 | 0,05 |

O "antes" da divisão foi medido no meio da rodada, já com as outras mudanças. Os programas foram escritos para o ensaio.

1. **Endereço na própria instrução.** `[base + i * 8]` substitui a multiplicação e a soma separadas, em x86-64 e arm64.
2. **Limite provado uma vez.** O teste do laço já garante `i < len`. O fato sobrevive à volta quando todo desvio que chega ao rótulo o prova, e a checagem do índice some.
3. **Divisão com sinal por constante** vira multiplicação pela parte alta e deslocamento.
4. **Desvios.** A comparação e o salto viram um só, e saltos para a linha seguinte e rótulos sem uso saem.

**Tamanho.** Num estado intermediário da rodada, os exemplos somavam 383.248 B contra 385.664 B com registradores, e 612.632 B contra 618.596 B sem eles.

**Tempo de compilação.** No programa gerado de 16.384 funções, do fonte ao ELF, o melhor de 60 execuções passou de 74,6 para 77,2 ms, cerca de 3% a mais, e o ELF de 290.638 para 289.870 B. Um `generic_loop` cresceu 8 B com registradores e 16 B sem eles.

**O que falta para o `gcc -O2`.** Cerca de 3 vezes nos laços de soma. O que sobra é processar vários elementos por instrução: SSE2 cabe no x86-64 básico, e AVX2 exige escolher a versão em tempo de execução.

### O `fold` da std (R96)

Em 16/12/2026, mesma máquina e método. 30.000 passadas por 4.096 elementos, com um callback que soma.

| Programa | Nativo (s) | Nativo, `MODAL_REGS=0` (s) | C com `gcc -O2` (s) | ELF (B) |
|---|---:|---:|---:|---:|
| `fold` de `[N]u64`, com índice | 0,094 | 0,531 | 0,017 | 1.750 |
| `fold` de `[N]u64`, com `for` | 0,063 | 0,356 | 0,014 | 1.570 |
| `fold` de `[]u8`, com índice | 0,363 | 0,615 | 0,096 | 1.598 |
| `fold` de `[]u8`, com `for` | 0,127 | 0,573 | 0,095 | 1.378 |

Tirar a checagem do índice no de `[]u8` não mudou o tempo (0,125 e 0,127 s: o processador acerta o desvio), só o tamanho, 1.490 → 1.378 B.

### Funções grandes (R97)

Em 16/12/2026, tempo de CPU do fonte ao ELF nativo, melhor de 3. Uma função com N blocos: `if` que escreve num array indexado, structs locais, `print` seguido de conta, e contas com checagem de divisão.

| N | `if` com índice, antes → depois | structs locais | `print` | contas |
|---:|---|---|---|---|
| 500 | 0,011 → 0,006 s | 0,856 → 0,009 s | 0,004 → 0,003 s | 0,005 → 0,005 s |
| 1.000 | 0,030 → 0,010 s | 3,30 → 0,021 s | 0,008 → 0,007 s | 0,011 → 0,007 s |
| 2.000 | 0,087 → 0,022 s | 13,1 → 0,026 s | 0,023 → 0,009 s | 0,039 → 0,012 s |
| 4.000 | 0,100 → 0,042 s | 50,8 → 0,051 s | 0,046 → 0,015 s | 0,097 → 0,031 s |
| 8.000 | 0,322 → 0,076 s | mais de 60 → 0,103 s | 0,038 → 0,031 s | 0,203 → 0,037 s |

| N | Memória, `if` com índice | Código, `if` com índice | Código, `print` |
|---:|---|---|---|
| 2.000 | 70 → 12 MB | 424.218 B, igual | 244.294 B, igual |
| 4.000 | 12 → 16 MB | 1.793.018 → 848.218 B | 488.294 B, igual |
| 8.000 | 23 → 31 MB | 3.585.018 → 1.696.218 B | 1.920.386 → 976.294 B |

Onde o "antes" parece melhorar com N (4.000 `if`, 8.000 `print`), o alocador de registradores tinha desistido da função: compilava depressa e gerava o dobro do código.

### Somas com vários elementos por vez (R99)

Em 16/12/2026, AMD Ryzen 3 3200G, tempo de CPU do usuário, melhor de 5. Cada programa soma um array de 4.096 elementos 60.000 vezes e muda um elemento a cada passada, para o compilador C não poder calcular a soma uma vez só. "Antes" é o estado depois da R95.

| Elementos → soma | Antes (s) | Depois (s) | `gcc -O2` (s) | ELF antes → depois (B) |
|---|---:|---:|---:|---:|
| `u64` → `u64` | 0,967 | 0,026 | 0,032 | 2.410 → 1.338 |
| `u32` → `u32` | 0,191 | 0,017 | 0,014 | 1.486 → 1.370 |
| `i32` → `i64` | 0,188 | 0,033 | 0,032 | 1.486 → 1.410 |
| `u32` → `u64` | 0,192 | 0,025 | 0,028 | 1.482 → 1.390 |
| `u8` → `u64` | 0,192 | 0,007 | 0,032 | 1.482 → 1.370 |
| `u64`, 12 elementos, 10 milhões de vezes | 0,106 | 0,085 | 0,077 | — |
| `u64`, 40 elementos, 5 milhões de vezes | 0,182 | 0,050 | 0,056 | 1.458 → 1.082 |
| `u64`, 400.000 elementos, 300 vezes | 0,471 | 0,016 | 0,018 | 2.718 → 1.466 |

Em `u64`, boa parte do ganho não é da vetorização: o array de 32 KB deixava a função inteira sem registradores.

Desenrolar por 1, 2 ou 4, com o ELF: `u32`, 0,032, 0,017 e 0,012 s, com 1.358, 1.370 e 1.390 B; `u32` → `u64`, 0,032, 0,025 e 0,024 s, com 1.366, 1.390 e 1.454 B; 40 elementos, 0,064, 0,050 e 0,056 s. Ficou 2.

`gcc -O3 -march=native`, que usa AVX2, deu 0,032 s em `u64`, 0,016 em `u32` e 0,043 em `u8`: nesta máquina, nenhum ganho sobre o SSE2.

### Ganhos pequenos (R100)

Em 16/12/2026, AMD Ryzen 3 3200G, tempo de CPU do usuário, melhor de 9. "Antes" é a R99. O `gcc` sem vetorizar é a comparação justa, porque nenhum destes laços é vetorizado no nativo.

| Programa | Antes (s) | Depois (s) | `gcc -O2` sem vetorizar (s) | `gcc -O2` (s) | ELF antes → depois (B) |
|---|---:|---:|---:|---:|---:|
| `dot`: produto de dois arrays, somado | 0,324 | 0,052 | 0,056 | 0,024 | 1.514 → 1.178 |
| `mat`: produto de matrizes 64 × 64 | 0,079 | 0,018 | 0,009 | 0,009 | 2.090 → 1.826 |
| `count`: quantos são iguais | 0,273 | 0,068 | 0,063 | 0,025 | 1.134 → 1.042 |
| `sieve`: crivo | 0,010 | 0,003 | 0,002 | 0,002 | 1.486 → 1.378 |
| `ints`: imprimir números | 0,093 | 0,051 | — | 0,030 | 798 → 802 |
| `fill`: gravar num array | 0,162 | 0,114 | 0,084 | 0,085 | 1.310 → 1.286 |
| `map`: um array calculado de outro | 0,082 | 0,064 | 0,059 | 0,017 | 1.202 → 1.130 |
| `collatz` | 0,244 | 0,227 | 0,165 | 0,167 | 878 → 842 |
| `max`: o maior | 0,071 | 0,071 | 0,061 | 0,063 | 1.086 → 1.022 |
| `hash` | 0,125 | 0,125 | 0,094 | 0,095 | 1.170 → 1.134 |
| `fib` recursivo | 0,264 | 0,265 | — | 0,075 | 1.066 → 1.074 |

Os exemplos do repositório, somados: 444.800 → 423.164 B com registradores, 712.828 → 703.612 B com stencils.

**O lugar do laço.** O mesmo código, deslocado de 4 em 4 bytes por 16 posições, dava de 0,067 a 0,101 s em `count` e de 0,069 a 0,102 s em `max`. O tempo alto só apareceu quando o laço curto atravessava uma linha de cache de 64 bytes. Daí o item 8. Encurtar os desvios, sozinho, não mudou o tempo: só o tamanho.

**O que não ajudou.** Não reler o ponteiro do buffer a cada `print` (0,095 → 0,094 s): o custo era a divisão.

### Checagem da pilha no C

Em 15/12/2026, o custo de `panic.stack` sobre o mesmo C sem checagem. Tempo de CPU do usuário, melhor de 9 execuções. Quatro programas feitos para o pior caso, com corpos quase vazios em que a chamada é quase todo o trabalho: `fib(40)`, Ackermann, duas funções que se chamam e `fib(39)` escrito com braços, em uma linha e com cláusulas.

| Compilador | Programa | Sem checagem (s) | R78 | R81 |
|---|---|---:|---:|---:|
| `gcc -O2` | `fib` | 0,172 | +152% | +10% |
| `gcc -O2` | Ackermann | 0,113 | +168% | +17% |
| `gcc -O2` | recursão mútua | 0,043 | +425% | +170% |
| `gcc -O2` | três estilos | 0,306 | +322% | +125% |
| `gcc -O3` | `fib` | 0,139 | +195% | +18% |
| `gcc -O3` | Ackermann | 0,112 | +207% | −13% |
| `gcc -O3` | recursão mútua | 0,043 | +465% | +32% |
| `gcc -O3` | três estilos | 0,286 | +387% | +46% |
| `clang -O2` | `fib` | 0,352 | +75% | +14% |
| `clang -O2` | Ackermann | 0,147 | +138% | +36% |
| `clang -O2` | recursão mútua | 0,194 | +27% | +2% |
| `clang -O2` | três estilos | 0,645 | +90% | +5% |

**Verificação.** 777 casos da suíte, também com ASan e UBSan, e as 44 provas do estudo. Nas sementes 909, 4141, 7 e 77 do fuzz, 1.680 programas, 3 divergências, todas a EVAL-01 de [issues](issues.md): a mesma divisão por zero com outra coluna, igual na versão anterior à R78.

**Por que custava.** A comparação em si é barata. O `asm volatile` e a chamada de erro em cada corpo impediam o GCC de fundir níveis da recursão. Em uma medição separada do `fib`, só mover o caminho raro para fora levou de 0,427 a 0,354 s, e checar depois do caso base levou a 0,190 s.

**O que sobra.** Onde o `gcc -O2` ainda perde muito, ele deixa de fundir níveis porque o corpo ficou maior. Uma página de guarda com tratamento do sinal evitaria a comparação, mas é outro mecanismo: depende do sistema, não existe em bare metal e voltar de um sinal para a fronteira exige regras próprias. Não foi feita, porque a escolha da R78 é comparar.

### Terceira rodada (R83)

Tempo de usuário, melhor de 9, contra o C sem checagem. "R81" é a versão anterior.

| Programa | gcc -O2: R81 → agora | gcc -O3 | clang -O2 | clang -O3 |
|---|---|---|---|---|
| fib(40) | +11% → −7% | +21% → +11% | +16% → −16% | +15% → −14% |
| Ackermann | +18% → +2% | −10% → −19% | +35% → 0% | +17% → +25% |
| recursão mútua | +171% → −5% | +28% → −5% | +1% → +1% | +1% → 0% |
| três estilos | +128% → −12% | +46% → −8% | +10% → −12% | +6% → −10% |
| hanoi | +126% → +23% | +117% → +6% | +16% → −59% | não medido |
| tak | +16% → −59% | +12% → −31% | +4% → −24% | não medido |

O que foi tentado e ficou de fora: `__builtin_stack_address()` no lugar do registrador global (fib
+77% no `gcc -O2`), o limite declarado `const` para o GCC juntar checagens (sem ganho), e a cópia com
chamada de cauda para si mesma (Ackermann três vezes mais lenta no clang). Uma função marcada `pure`
devolveria ao GCC a fusão de chamadas repetidas, mas ele poderia apagar uma chamada que falha.

## Sondagens de §7 (17/12/2026)

Medidas que apoiam o [§7 do estudo](study.md#7-desempenho-além-do--o3-emissão-link-mir-e-execução). A máquina é um AMD Ryzen 3 3200G com Linux x86-64, sobre a árvore local de `3f1cb4d` com R106 a R111 sem commit. Nada no compilador mudou: as sondas são cópias no scratchpad, e o ELF delas foi conferido igual byte a byte ao do compilador normal.

### Custo de cada regra na emissão de `big`

O programa tem 16.384 funções de 4 linhas, todas inline no `main`. Tempo por `__rdtsc()`, convertido pela frequência medida na mesma execução, que levou 206 ms no total:

| Parte | Total (ms) | Chamadas | Maior chamada (ms) |
|---|---:|---:|---:|
| `frame_fields` | 0,97 | 16.387 | 0,32 |
| `mark_addressed` | 2,93 | 49.161 | 0,47 |
| `known_bounds` | 4,47 | 16.387 | 1,22 |
| `fold` | 14,77 | 16.387 | 3,55 |
| `compact` | 3,33 | 49.161 | 0,45 |
| `expand_writes` | 1,12 | 16.387 | 0,33 |
| `merge_output` | 5,68 | 16.387 | 1,86 |
| `dead_stores` | 3,08 | 16.387 | 1,11 |
| `dce_unread` | 3,73 | 16.387 | 0,93 |
| `dce` | 3,79 | 16.387 | 1,06 |
| `settle_copies` | 1,28 | 16.387 | 0,47 |
| `regalloc` | 35,32 | 16.385 | 18,18 |
| `emit_regs` | 18,39 | 16.385 | 7,56 |
| `x_shorten` | 2,54 | 16.385 | 1,38 |
| `shake` | 0,97 | 1 | |
| `native_end` | 1,23 | 1 | |
| escritor do ELF | 0,15 | 1 | |
| `fold_identical` | 0,81 | 1 | |

A maior chamada de cada linha é a do `main`. Código emitido antes do `shake`: 1.456.060 B; depois: 686.781 B. `put_bytes`: 1.196.066 chamadas com 1.636.561 B. O encurtamento de desvios tirou 180.220 B. Em `bigx`, a mesma sonda mostra 32.769 chamadas de `mir_lower` para 16.385 funções (cada função baixada para a VM e de novo para o código), 198 ms em `fold`, dos quais 185 ms numa chamada só, e 2.080.118 B emitidos para 50 B mantidos.

### Execução: os programas e as variantes

Tempo de CPU (usuário mais sistema dos filhos, por `getrusage`), melhor de 5, com a saída de cada variante conferida igual. As variantes em C partem do C que o Modal gera. Nas marcadas «`volatile`», a semente vem de `static volatile uint64_t`, para o GCC não calcular o programa em compilação.

| Programa | Variante | ms |
|---|---|---:|
| `fib(35)` | nativo | 68,6 |
| | C, `gcc -O3` / `-O2` | 14,7 a 17,9 / 13,8 |
| | C, `gcc -O2 -fno-ipa-ra` | 13,7 |
| | C, `gcc -O2 -fno-inline` (com ou sem `-fno-ipa-ra`) | 44,2 a 44,7 |
| | C, `clang -O3` | 34,8 |
| | C sem checar a pilha, `gcc -O3` / `-O2` | 0,6 a 0,8 / 0,7 |
| | o mesmo, `-fno-ipa-pure-const` | 9,1 |
| | o mesmo, `-fno-inline` | 34,2 |
| | o mesmo, sem PRE, FRE e GCSE | 0,8 |
| | C sem checar a pilha, `clang -O3` | 1,4 |
| `pure` | nativo | 1.389 |
| | C, `gcc -O3` / `clang -O3` | 326 / 502 |
| | C sem checar a pilha | 78,2 / 0,6 |
| | C com `__attribute__((const))` nas funções puras | 148,3 / 0,6 |
| | C com `const` e sem checar a pilha | 15,6 / 0,6 |
| `map` | nativo, laço inline no `main` / numa função sem chamadas | 4.134 / 547 |
| | C, `gcc -O3` / `clang -O3` | 387 / 383 |
| | C com `restrict`, sem checagem de índice, ou os dois | igual a 387 |
| `soa` | nativo, inline no `main` / numa função sem chamadas | 806 / 90,7 |
| | C, `gcc -O3` | 31,2 |
| `aos` | nativo, inline no `main` / numa função sem chamadas | 816 / 197,8 |
| | C, `gcc -O3` | 186,9 a 194 |
| produto de matrizes 256 × 256 (`ijk`) | nativo / C, `gcc -O3` | 31,6 / 30,8 |

**Produto de matrizes 512 × 512 e 500 × 500, em C escrito à mão.** Com n = 512 e `gcc -O3`, `ijk` leva 734 ms. Sem vetorizar, 733,6 ms; com `-O2`, 731,2; com `-floop-interchange`, 729,7; com Graphite, 730,5. Nada muda a ordem do ninho. `ikj` leva 44,0 ms, e 44,9 sem vetorizar. Com n = 500, `ijk` leva 80,5 ms e `ikj` 42,2 (42,2 também sem vetorizar). A tabela por backend está no [estudo, H1](study.md#77-controle-do-hardware-pelo-programador).

**O laço inline sem registradores (X0).** A MIR do `main` de `soa` tem `frame 80`, e as variáveis do laço do `step` inline estão nos slots 84 a 96, na janela de chamada. O alocador recebeu 72 faixas, e nenhuma delas é desses slots. O laço de dentro tem 254 bytes. Por elemento, ele lê e grava o quadro cerca de 29 vezes e toca os arrays 3 vezes.

**O laço de dentro de `ikj` no nativo (X7).** São 118 bytes e 29 instruções por elemento: 4 `imul` (3 de valores que não mudam no laço e 1 por 8), 3 pares `cmp`/`jae` de checagem de índice e 6 leituras do quadro. O alocador tem 10 registradores no x86-64 (6 preservados e 4 de rascunho).

<details><summary>Fontes de <code>soa</code> e <code>pure</code></summary>

```modal
-- soa: cada campo num array próprio
print := import("std").io.print
u64 seed = 3

nil step(xs: *[..]u64, vxs: [..]u64) {
    for i, v: vxs {
        xs[i] = xs[i] + v
    }
}

main(): u8 {
    u64 n = 65533 + seed
    [n]u64 x
    [n]u64 y
    [n]u64 z
    [n]u64 vx
    [n]u64 vy
    [n]u64 vz
    [n]u64 mass
    [n]u64 id
    for i: 0..n - 1 {
        vx[i] = (i - (i / 5) * 5) + 1
        id[i] = i
        y[i] = i + 1
        z[i] = i + 2
        vy[i] = i + 3
        vz[i] = i + 4
        mass[i] = i + 5
    }
    for r: 1..2000 {     -- a variante «numa função sem chamadas» põe este laço em
        step(x, vx)      -- nil rounds(xs: *[..]u64, vxs: [..]u64, u64 m) e chama rounds(x, vx, 2000)
    }
    u64 t = 0
    for i, v: x {
        t = t + v + y[i] + z[i] + vx[i] + vy[i] + vz[i] + mass[i] + id[i]
    }
    print(t)
    return 0
}
```

```modal
-- pure: uma função pura chamada num laço com um argumento que não muda
print := import("std").io.print
u64 seed = 3

u64 weight(u64 k) {
    if k < 2 {
        return k + 1
    }
    return weight(k - 1) + weight(k - 2)
}

u64 total(xs: [..]u64, u64 k) {
    u64 s = 0
    for x: xs {
        s = s + x * weight(k)
    }
    return s
}

main(): u8 {
    u64 n = 1021 + seed
    [n]u64 a
    for i: 0..n - 1 {
        a[i] = i
    }
    u64 t = 0
    for r: 1..300 {
        t = t + total(a, 12 + seed)
    }
    print(t)
    return 0
}
```

</details>

## Sondagens de §7, segunda rodada (17/12/2026)

Todas numa cópia de estudo do compilador, fora do repositório, com `gcc -O2 -flto` e as fontes do `makefile`. Nenhuma mudança entrou no código.

**E9, protótipo.** Duas versões atrás de `MODAL_E9`:

- **`=1`:** no começo de cada `fold`, apaga o que vem depois de um `jump`, `ret` ou `trap` até o próximo label.
- **`=2`:** apaga no mesmo passe, com uma contagem de desvios vivos por label.

Os 130 programas de `examples/run` foram compilados nos dois modos e cada executável rodou nos dois. Saída, erro e status ficaram iguais em todos. A primeira tentativa apagava também o `ret` final e fez `guards` (694 → 1.146 B) e `field_use` (1.798 → 2.258 B) crescerem, porque `assert` deixou de entrar inline. A segunda tentativa não zerava o registro de `comes` de um label sem desvios, e `big` parava a 880 chamadas do começo. Corrigidos os dois, `big` vira um `print` de constante (ELF de 250 B, mesma saída, `8461520326788907008`).

**E2, sonda por forma de função.** O `rdtsc` foi posto em volta de `mir_lower` e de `emit_mir` em `registry.c`, e a forma foi classificada depois da otimização, fora do tempo medido. Os números absolutos por função vêm inflados pela sonda; as proporções são as do §7.4.

**E3, microbenchmark.** O laço escreve 1.196.066 pedaços (três de 1 B e um de 1 ou 4 B por grupo), de três jeitos:

| Escrita | ms |
|---|---:|
| `put_bytes` fora de linha | 2,85 |
| `put_bytes` em linha | 0,77 |
| Cursor | 0,57 |

No build, `put_bytes` aparece como função à parte (`put_bytes.constprop.0`).

**E10.** É o tempo da chamada mais externa de `const_value` em `lower.c`, sem as recursivas:

| Programa | Chamadas | Constantes |
|---|---:|---:|
| `examples/run` | 21.315 | 3.508 |
| `reached` | 654.485 | 108.002 |
| `big` | 507.908 | 65.537 |
| `bigx` | 2.555.908 | 278.529 |

**Pilha por página de guarda.** O protótipo parte do C que o Modal gera para `fib` e troca `M_STACK` por nada. Um construtor instala um handler de `SIGSEGV` com `SA_ONSTACK`, que procede assim:

1. confere se o endereço da falta está até 64 KB abaixo do limite da pilha (`RLIMIT_STACK` a partir do quadro do construtor);
2. acha a função pela tabela de endereços dos sítios;
3. escreve a mensagem e sai com status 1.

A compilação usou `-fstack-clash-protection`. A recursão funda foi `h = f(n - 1); return (h ^ (h >> 3)) * 31 + n`, com `n` perto de 10⁸.

**H1, varredura.** O C lê `n` da linha de comando. Para o nativo, cada `n` gerou um `.modal` com o valor no fonte. A versão com `n` constante no C usa `-DNFIX`. As saídas das sete variantes foram conferidas iguais em cada `n`.

**Stencils contra registradores em `reached`.** Com `MODAL_REGS=0`:

- `emit_stencils` leva 24,5 ms em 54.001 chamadas;
- o ELF tem 5.434.314 B.

Com `MODAL_REGS=2`:

- `regalloc` leva 121 a 130 ms e `emit_regs` 32 a 37 ms, os dois inflados pela sonda;
- o ELF tem 2.599.770 B.
