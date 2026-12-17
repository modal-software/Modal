# Modal · Pendências

Em 14/12/2026, na árvore local de `study/proofs` sobre `f84b22c`, **38 das 50 pendências iniciais seguem abertas**. EXP-04 e EXP-05 acrescentam duas investigações, e PERF-07, de 15/12, outra. Fecharam no mesmo dia PERF-06 e QA-05 (R87), FORK-01 (R88) e EVAL-01 (R89), e em 16/12 MEM-02 (R91), START-01 (R92), START-02 (R93), PERF-01 (R97), START-03 (R102), CACHE-02 (R106) e CACHE-03 (R107). Um furo achado no mesmo dia, MEM-05, também fechou (R108). A [validação local](#validação-local) reúne os outros cinco itens até que haja um commit para ligar ao estudo.

**Retomada (15/12):** [o que falta e o que o dono precisa revisar](#retomada-em-15122026).

**Próximo passo técnico: CACHE-05.** CACHE-02, CACHE-03 e CACHE-04 fecharam (R106, R107, R110 e R111): uma edição no build nativo só lê o corpo editado, e com 4.096 funções caiu de 26,4 para 14,1 ms. PERF-03 fechou no x86-64 (R99), e a lista de ganhos pequenos da R94 também (R100). RT-01 está na validação local. MEM-01 aguarda a decisão sobre as vistas.

- [P0. Correção e segurança](#p0-correção-e-segurança) · 1 item
- [P1. Partida e custo por execução](#p1-partida-e-custo-por-execução) · 2 itens
- [P1. Cache, escala e integração](#p1-cache-escala-e-integração) · 12 itens
- [P2. Linguagem, biblioteca e execução](#p2-linguagem-biblioteca-e-execução) · 17 itens
- [P3. Independência da toolchain e pesquisa](#p3-independência-da-toolchain-e-pesquisa) · 8 itens

Este arquivo responde **o que falta e como verificar**. O [estudo](study.md) guarda decisões, propostas e medições. As [provas](study-proofs.md) registram o que os testes realmente cobrem. Ao fechar um item, mover a evidência para o estudo, ligar o teste e o commit e retirar a linha daqui. Conservar os identificadores nas referências históricas.

A classificação é uma recomendação de execução. A ordem de produto aprovada continua em [Decisões do dono](study.md#decisões-do-dono). P0 trata divergências observáveis e riscos de memória. P1 prepara o próximo ciclo. P2 exige projeto ou decisão. P3 é pesquisa sem compromisso de entrega. **Verificar** indica hipótese ou relato histórico a reproduzir antes de corrigir. **Decidir** exige escolha de linguagem ou de produto. Os demais itens têm ação técnica definida. R, C, F, E e G nas origens remetem ao estudo.

A seção indica a prioridade. A coluna **Depende de** registra pré-requisitos explícitos para concluir o item. Um traço indica que a fila não estabelece nenhum. Uma dependência já validada localmente pode ser usada nesta árvore. Referências a outras etapas na coluna **Origem** servem para consulta.

## Retomada em 15/12/2026

O dono commitou R78 a R105 (`bee852d`). R106 a R111 estão na árvore de `study/proofs`, sem commit, assim como este arquivo e [compilation-experiments.md](compilation-experiments.md).

**Onde parou (17/12).** O dono aprovou a identidade dos literais de função, e ela está pronta (R111): uma função com literais e o que é especializado para eles voltam do cache. Com isso CACHE-04 fechou. Suíte e asan com 947 ok, fuzz sem diferença, 51 de 51 provas. Não há código pela metade.

**Por onde continuar: CACHE-05.** O que sobra sem chave estável em CACHE-04 é pouco e fica sempre gerado de novo: descritores, reflexão, `local_take` e corpos que carregam arquivo ou avisam.

**Achado em 17/12, sem correção (QA).** No modo só de checagem, `--cache` às vezes diz um nome resolvido a mais no resumo (`109 names resolved` em vez de 108) depois de várias edições. Status e erros são iguais. Já era assim em `bee852d`.

**Antes disso.** A primeira sessão de continuação foi interrompida às 22h05 de 15/12, antes de atualizar os documentos. Ela fechou o código de PERF-06, corrigiu dois defeitos achados pelo fuzz ou pelos testes novos (R86) e ensinou o fuzz a gerar uniões. Estava começando a ler FORK-01, sem escrever código dele.

**O que falta, em ordem**

QA-05, PERF-06, FORK-01, EVAL-01, a parte escalar de PERF-03, MEM-02, START-01 e START-02 fecharam na segunda sessão (R87 a R93). EXP-01 teve a primeira etapa (R94). START-03 fechou na terceira (R102), junto com o cache compactado (R101). Falta:

1. PERF-03 no arm64 e AVX2, quando houver máquina.
2. O resto de EXP-01: perfil só para o inline de corpos grandes, se o dono quiser.
3. TYPES-01 (`field(v, i)`, `==` e `print` de uniões) e PERF-07, sem posição marcada.
4. **Achado em 16/12, sem correção:** um nome ligado no nível de módulo a uma função do próprio programa (`pick := count`) passa na checagem, mas `pick(&h)` para nos dois backends com «not supported yet» (C: «a value of type external»; nativo: «calling something that is not a Modal function» ou «a struct with a field that has no layout yet»). Já era assim na R89 e na R100. A ligação a uma função da std (`print := import("std").io.print`) funciona.

**Respostas do dono (2026-12-16).** Entre aspas, o que ele escreveu.

| Linha | Resposta | O que fazer |
|---|---|---|
| R87 | «por enquanto 1024 inst parece me bastar mas voce deve me notificar caso nao» | **Feito em 16/12 (R97).** O custo quadrático saiu. Sem limite nenhum, o código dos exemplos e de seis funções de 4.000 blocos não muda: 1.024 instruções bastam. |
| R88 | «isso vai na hora do compilador quanto a compilacao vai armazenar no build.modal, igual no gcc que podemos produzir debug sem nenhum tipo de error limitando ou simplesmente nenhum debug»; depois, «pode implementar» | **Feito em 16/12 ([R105](study.md#decisões-de-claude-à-espera-de-revisão)).** `fork_message` no `build.modal`: um número de bytes (1.024 sem dizer nada), `0` ou `"all"`. |
| R89 | «vamos checkar o lugar antes» | **Feito em 16/12 ([R95](study.md#decisões-de-claude-à-espera-de-revisão)).** O lugar vem antes do valor, e é achado de novo se o valor pode mover o array. |
| R90 | «o fold passa a usar for x: xs»; sobre a inversão do teste, «vamo so perguntar o contrario para sair mais barato» | **Feito em 16/12 (R96).** A inversão fica. |
| R91 | «sim isso ta certo», «o funcionamento ja esta bom como funciona hoje»; vistos os casos, «temos que consertar esse problemas» | **Feito em 16/12 ([R104](study.md#decisões-de-claude-à-espera-de-revisão)).** Um parâmetro que a função não devolve não prende mais o resultado, também em braços e em cadeias longas de chamadas. |
| R92 | `--spans` pública não, «somente nessa versão do compilador que está sendo distribuida beta/nightly»; regravar o `modal` «e uma oportunidade boa» | **Feito em 16/12 (R98).** Ganho medido na partida: 6%. |
| R93 | «Precisamo melhorar e muito esse cache porque ele vai comeca a ocupar espaco a medida que o programa cresce e os ganhos tao sendo minusculos» | **Feito em 16/12 ([R101 e R102](study.md#decisões-de-claude-à-espera-de-revisão)).** O arquivo ficou de 8 a 22 vezes menor nos programas grandes e 2,5 vezes nos exemplos. O build igual ao anterior não checa nada: 0,39 ms contra 21,0 com 4.096 funções. A edição ainda checa tudo; o próximo passo para ela é CACHE-02 e CACHE-03, com teto medido de 8,4 ms em 24. |
| R94 | «da pra procurar uma estrategia que pelo menos podemos cubir um ganho minimo de 100%? tenho interesse em pequenos ganhos com pequenas features» | Procurar primeiro onde cabe um ganho de 2 vezes (a vetorização é a candidata medida) e listar ganhos pequenos de custo baixo. |

**R105, aprovada pelo dono em 16/12:** com `fork_message := 0` ficam só a primeira parte e a última do texto; o teto é 65.536 bytes; `"all"` é erro em bare metal e no nativo para macOS; se o sistema negar memória, fica o que já estava guardado.

**Ordem combinada:** R89, R90, R92 e R87 feitas. PERF-03 feita no x86-64 (R99). R94, a lista de ganhos pequenos, feita (R100). R93, o cache, feita (R101 e R102). R91, a correção das recusas, e R88, a opção do `build.modal`, feitas (R104 e R105). Regras de trabalho: nada é descartado nem commitado sem o dono pedir, as edições dele em `examples/run` (slices, vec_calls, type_function_uses, type_functions, zero_places_nostd, zero_values, euler) não são tocadas, e nada externo entra no compilador (LLVM, TPDE, outro otimizador). Cada item fecha com teste, C e nativo iguais com `MODAL_REGS` 0, 1 e 2, suíte, asan, fuzz, `make study` e os documentos em dia.

**Para o dono revisar** (detalhes em [Decisões de Claude](study.md#decisões-de-claude-à-espera-de-revisão))

- **R82:** sete decisões sobre a escrita em referências.
- **R84:** nove decisões sobre uniões. As principais: todo lado precisa ser tratado, mesmo em comando; um número que cabe em dois lados é erro; entregar o lado que é dono de memória move a união inteira.
- **R85:** quando uma chamada em cauda com locais vira salto.
- **R86:** um braço pode nomear o lado pelo alias do tipo, também em `T, nil` e `T, error`.
- **R88:** o contexto do programa ganhou uma palavra, 16 B de RAM em todo programa.
- **R104:** do 30º parâmetro em diante a análise ainda pode recusar um programa correto.
- **R89:** duas chamadas sozinhas numa conta ficam na ordem do GCC e do Clang.
- **R95:** o limite é conferido de novo só quando o valor pode mover o array; uma referência do lugar é lida uma vez, antes do valor.
- **R96:** uma função que encolhe pode passar a ser embutida e o programa crescer (`slices`, sem registradores, 6.114 → 7.754 B).
- **R100:** até 63 B antes de uma função para o laço curto dela caber numa linha de cache; `print` de número 16 B maior; desvio curto e alinhamento só no x86-64.
- **R101:** o cache é compactado em blocos de 256 KB, e não de uma vez (de 1 a 3% maior, 0,6 MB de memória a mais no máximo).
- **R111:** uma função de uma linha com literal é sempre lida; se algo feito para um literal não vale mais, o programa é compilado de novo; a edição sem literais ficou de 1% a 2% mais lenta.
- **R110:** uma struct feita por um método continua sem identidade; a cláusula que espera é guardada como MIR; o primeiro build descarta o cache anterior.
- **R108:** o compilador passa a recusar um array local inteiro dado a uma função que guarda ou devolve a fatia.
- **R107:** um erro depois de um corpo reposto faz o programa ser compilado de novo com tudo checado; um build com erro não grava o cache; o arquivo de cache ficou de 60 a 85% maior e o build frio de 4 a 9% mais lento.
- **R106:** `--warn` checa todos os arquivos; a linha `ok:` conta só o que está escrito no texto.
- **R102:** o build igual que não faz nada vale só no nativo com `-o`; opções que imprimem e `MODAL_CACHE_VERIFY` fazem o build inteiro; o executável é conferido pela soma do que o build escreveu; não esperou CACHE-02.
- **R99:** desenrolar por 2; AVX2 não feito porque nesta máquina não há ganho a medir; arm64 e bare metal ficam escalares.
- **R97:** no arm64, uma função acima de 50.000 instruções usa desvios longos, conferidos só pelo desmontador.
- **R91:** a regra de que uma referência não sobrevive ao local vale para todo local; um endereço convertido em número sai da análise. As recusas de programas corretos foram corrigidas na R104.
- **R98:** a versão é nightly ou estável por `MODAL_NIGHTLY`, ao lado do número da versão; hoje é nightly.
- **R93:** o cache mudou de formato; a escolha de quais produtos guardar não foi feita porque a conta não mostra ganho.
- **R94:** o inline maior vale no corpo de todo `for`, sem perfil; agrupar funções e ordenar ramos por perfil ficam descartados por falta de ganho medido. Decidir se a coleta de perfil ainda interessa para o inline de corpos grandes.
- **R83:** aceitar ou não as sobras de PERF-07.
- **Fora do repositório:** num teste anterior, Claude criou e apagou por engano `/home/zero/Projects/x.txt`.

## P0. Correção e segurança

| ID | Depende de | Ação e critério de fechamento | Origem |
|---|---|---|---|
| MEM-01 | Decisão sobre invalidação | **Decidir** quando `free`, crescimento de `vec` e mudança de dono encerram vistas. Impedir uso posterior de memória invalidada, inclusive por aliases. Mostrar criação, invalidação e uso no diagnóstico. Conservar como controle uma leitura válida antes da operação. Prova proposta `view-after-free`. | [Obrigações lineares](study.md#à-espera-do-dono-obrigações-lineares), §2.6, R60 |

## P1. Partida e custo por execução

O [estudo de partida](study.md#512-partida-fria-e-reutilização-de-código) define as comparações. O objetivo é reduzir tempo até trabalho útil, RAM, disco e esforço de configuração, mantendo o controle explícito.

| ID | Depende de | Ação e critério de fechamento | Origem |
|---|---|---|---|
| START-04 | START-01 para mudar o runtime | Comparar custo de preparar código em memória, cópia, relocação, permissões e thread com a partida do executável. Preservar separação entre escrita e execução, pilha, sinais, status e isolamento dos globais. Testar mudança apenas se START-01 identificar custo relevante. | [run.c](../src/v2/compiler/backend/native/run.c), [p §4.1](p.md) |
| START-05 | ABI-01, RT-01 e decisão do padrão | **Decidir** se o nativo vira o padrão de `--run` ou do compilador inteiro. Condicionar à paridade de ABI, falhas, alvos e desempenho sustentado. Manter escolha explícita do backend e forma de desativar persistência. | [development §9.1](development.md), R74, ABI-01, RT-01 |

## P1. Cache, escala e integração

| ID | Depende de | Ação e critério de fechamento | Origem |
|---|---|---|---|
| CACHE-05 | — | Validar formato, build do compilador, alvo, CPU, ABI, opções, std, entradas observadas e confiança local antes do reúso. Testar arquivo truncado, versão antiga, corrida entre processos, interrupção e troca da toolchain C. **Em parte (R101, R102):** arquivo cortado ou danificado, versão antiga, corrida e build morto no meio já têm prova (`cache-code`, `cache-publish`, `cache-program`); o compilador entra pela versão, data, tamanho e data do executável. Contabilizar separadamente `TMPDIR/modal-run` e `MODAL_CACHE`. Avaliar limite configurável e retenção conjunta sem duplicar código. | F3–F4, R8, R75, [contribuindo §25 e §29](contribuindo.md) |
| CACHE-06 | — | **Reproduzido em parte.** Com `MODAL_CACHE` vazio, duas checagens de `examples/run/compile_print.modal` com `--cache` contam 34 e 33 declarações. A saída é `11` em ambas. Distinguir declarações do fonte de símbolos materializados. Verificar dependências carregadas por estágio, custo da std e carga de arquivos por nome. Medir em `arms`, programa em `examples/` e projeto em outra pasta. Invalidar apenas o trabalho afetado sem perder diagnósticos. | R67, R70, R76 |
| PERF-02 | — | Remedir memória por função, corpos inline, faixas, `fn_at`, tokens, campos estreitos e slots mantidos em frames. Comparar C e nativo em `big`, `specs`, `wide`, `reached` e programa misto com structs, arrays, match, map/fold. Separar reserva virtual, uso do alocador e RSS. Revisitar metas de código, RAM e piso do Mach-O por alvo. | [development §9.4.2](development.md), [p §3–4](p.md), [context §70–71](context.md) |
| PERF-03 | Uma máquina arm64; um x86-64 com unidades de 256 bits | **Feita no x86-64 (R79, R90, R96, R99).** Falta: NEON no arm64 e executar lá as instruções novas, que só foram conferidas pelo desmontador; subir o limite de 4.096 slots do alocador no arm64; medir AVX2 numa máquina que o execute inteiro, com despacho em tempo de execução. Outros laços que hoje ficam escalares: gravar em outro array (`ys[i] = f(x)`), contar (`if x == k`), o maior e o menor, e produto. | [R99](study.md#decisões-de-claude-à-espera-de-revisão), [medidas](compilation-experiments.md#somas-com-vários-elementos-por-vez-r99), [context §28](context.md) |
| PERF-07 | — | **Sobras do custo de `panic.stack` no C (R83).** Contra o C sem checagem: hanoi no `gcc -O2` +23%; Ackermann no `clang -O3` +25%; fib no `gcc -O3` +8 a +11%; `deep` 16 → 30 ms; `three` no `gcc -O3` 22 → 93 ms. Nos dois últimos, o GCC apagava a recursão por saber que a função é pura. Reduzir sem perder a parada antes do estouro. | R83, [medições](compilation-experiments.md) |
| PERF-04 | — | Estabilizar testes de tempo sob carga. Medir viés de `--time`, repetir amostras curtas e publicar dispersão e razão N/4N com tamanhos explícitos. Separar custo de processo, compilação repetida e execução. | R68, [development §9.4.2](development.md), §5.4 |
| ABI-01 | — | Criar uma reprodução por recusa de lowering ou emissão que o checker aceita. **Achado em 16/12:** `*(&h.n) = 3`, quando nada mais grava em `h.n`, passa na checagem e falha nos dois backends (no C, um erro do compilador C), porque o campo é tratado como constante. `fold(*a, ...)` com `a: *[N]u64` também passa na checagem e falha nos dois. A colisão de nomes no C (`index` com o `m_index` do runtime) fechou na R103. **Achado pelo fuzz em 15/12:** um resultado `[N]T, nil` é recusado pelo C ("a value of type [3]u32 is not supported yet") e aceito pelo nativo. O fuzz evita esse caso até a correção. Verificar endereços de elementos, resultados struct/array em braços, cópia de array, callbacks, closures e recursão com agregados. Comparar C GCC/Clang, nativo com e sem registradores, VM no subconjunto aplicável e ELF. Confirmar arm64 em execução, alinhamento sem MMU e toolchain x86-64 de base. | [development §9.1](development.md), [context §64, §67](context.md), R61–74 |
| LANG-01 | — | **Verificar** estágio de erro em braço de uma linha, valores de módulo importados no C, padrões inválidos não usados, muitos defaults importados e especializações aninhadas com tokens densos. Contrastar R74 com `imported-constants`. Gerar diagnóstico estável para limites e testar `--repeat`, `--eager` e cache. | R36, R65, R71, R74, [provas](study-proofs.md#imported-constants) |
| LANG-02 | — | Alinhar mensagens de vistas com o suporte real a arrays no módulo. Decidir se `[2]u8 g` deve existir. Até lá recomendar somente formas válidas. Revisar mensagens sobre origem desconhecida, corpo adiado, aliases de import e erro de arquivo em alvo sem syscall. | R73–74, [guide §6](guide.md), [context §9](context.md) |
| QA-04 | — | Completar evidências de R77 com bench antes/depois, fuzz, sanitizers e paridade por backend. Registrar em [context](context.md) e [p](p.md) as medições feitas e lacunas. Conferir cache sob mudança do corpo do callback, retorno de tipos compostos e argumentos vindos de outro módulo. | [development §6–7](development.md), R77 |
| DOC-01 | — | Reconciliar [guide §6–7](guide.md), [comptime §5](comptime.md), [std](std.md), [guards](guards.md) e [development §4 e §9](development.md) com a árvore. Corrigir listas de lacunas já fechadas, comandos e exemplos. Atualizar o histórico após §71, manter o apêndice como snapshot e apontar decisões substituídas para a revisão que as fechou. | [contribuindo §1 e §9](contribuindo.md) |

## P2. Linguagem, biblioteca e execução

| ID | Depende de | Ação e critério de fechamento | Origem |
|---|---|---|---|
| TYPES-01 | — | **U2 feita (R84).** Falta percorrer os lados com `field(v, i)`, comparar e imprimir uma união, e sobrepor os lados na memória se a medição de tamanho justificar. | [R84](study.md#decisões-de-claude-à-espera-de-revisão), [guide §5c](guide.md) |
| TYPES-02 | Decisão sobre palavras reservadas | **Decidir** quais palavras herdadas de v1 ainda devem ser reservadas. `val(k: u64)` entra no parser de imports. Cobrir `val (...): import(...)`, nomes em contexto, `fun`, `test`, `defer` e compatibilidade dos exemplos. Registrar decisões remanescentes sobre aliases nominais, representação, construção privada e configuração de `self`. | [context §10 e §71](context.md), [scanner.c](../src/v2/compiler/syntax/scanner.c), §3.1 |
| TYPES-03 | — | **Verificar** limites reais de funções como valores, igualdade de agregados e ponteiros, caminhos pontuados, `T_EXTERN`, intervalos e palavras de C como campos. Reavaliar propostas de floats, operadores, controle de laço e padrões com testes mínimos antes de abrir mudanças de sintaxe. | [guide §6](guide.md), [context §9, §32–34](context.md), [std §8–9](std.md) |
| MEM-03 | Decisão sobre obrigações | **Decidir** donos afins ou obrigações lineares explícitas, tratamento no panic e forma de declarar consumo. Listar vazamentos com `--audit`, seguir obrigações em cada saída e impedir consumo duplo de capacidades, handles e dispositivos. Testar encerramento de leitor, encoder, tarefa e trava. | [study §2.6](study.md#26-linearidade-no-modal-modos-de-uso-fatos-e-custos), [p §5.1](p.md) |
| MEM-04 | MEM-03 | Levar leitura, escrita, movimento e consumo à interface e à invalidação por parâmetro. Definir `take`, `swap` e `replace` sem deixar buracos em arrays de donos. Medir último uso sem cópia, atualização no lugar e otimizações por ausência comprovada de alias. | R60, §2.6, F1, MEM-03 |
| DOMAIN-01 | — | Unificar o plano de chamada, resolução de pipes, contexto implícito, origem dos valores e interface exportada. Produzir descrição estruturada por domínio. Conferir alterações privadas, limites de autoridade, overloads, erros, reexportações, dependências ausentes, ciclos e invalidadores em `--sig`, `--audit`, C e MIR. | C, §2.1–2.4, §3.2–3.3, §6.2 |
| META-01 | — | Implementar `type.make(embed(...))` com produtor de campos em Modal. Resolver a ordem de checagem da std antes da geração. Preservar origem do esquema e da expansão. Testar mudança de entrada, nomes repetidos, erro de tipo, orçamento, cache e determinismo. | E2, R9–13, [comptime §3–5](comptime.md) |
| META-02 | — | Definir o contrato de observação da VM e revisar a leitura antecipada de `embed`. Separar reflexão lógica e layout físico. Bloquear endereços de scratch que escapam, verificar capacidades e efeitos no código gerado e cobrar o trabalho de todos os ramos. Distinguir valores não persistíveis de falhas reais. | E1, E3–4, R9, R76, §4, §6.1 |
| STD-01 | — | Escrever um codec binário com buffer do chamador, tipo nominal e perfil de plataforma. Provar ABI, endian, alinhamento, capacidade insuficiente, erro, replay e equivalência em desktop e firmware. Serve como integração de contratos, reflexão e posse. | D, §4.1, §6, [contribuindo §20](contribuindo.md) |
| STD-02 | — | Completar escrita de arquivos, handle, posição, fechamento e erros de I/O parcial. Definir argumentos do programa e acesso portátil a processos e status na std. Exercitar arquivo maior que o buffer e alvo sem sistema. Tratar rede como proposta sem data, separada das permissões de comptime. | [development §9](development.md), R23, R35, R74, [file.modal](../std/file.modal) |
| STD-03 | — | Criar hashmap em Modal com teste de colisões, crescimento, chaves de bytes e validade de referências. Exercitar alocação real, arenas, strings, slices, arrays de tamanho calculado e controle de cópia num scanner. Reproduzir limites de expressões com campos em `[EXPR]T`. | [development §9.4](development.md), [std §9](std.md), R42, R58, R60 |
| STD-04 | — | Medir formatação em lote com arrays, argumentos de tipos diferentes e contexto de saída do chamador. Migrar `print` e `write` para a std quando igualarem a referência em throughput, custo de chamada e tamanho acordado. Preservar falhas, ordem, dispositivo, escrita parcial e saída de comptime. | [std §4–7](std.md), [p §5.5](p.md), [contribuindo §20](contribuindo.md) |
| FORK-02 | — | Provar escrita em campos e intervalos disjuntos por ramo, distinguindo variáveis de módulo e origens indiretas. Testar `[0,k)` e `[k,n)`, sobreposição, contexto implícito, alias desconhecido e muitos parâmetros. Mostrar os dois caminhos conflitantes no erro. | G1, R16–18, §1.6 |
| FORK-03 | RT-01 | Implementar executor cooperativo de um trabalhador, política de pilha, ABI e publicação dos resultados, ponte com threads do SO e referência bare metal. Testar fila de capacidade 1, junção aninhada, erro duplo, saída e reutilização de trabalhador. Medir sobreposição real, latência e memória. | G5–G7, [study §6.1](study.md#61-especificações-que-faltam-para-compilar-a-mesma-pipe-em-todos-os-alvos) |
| FORK-04 | FORK-03, MEM-03 | Avaliar tarefas fora da junção e pipelines com fila limitada, backpressure e protocolo de encerramento. Exigir progresso com um trabalhador, liberação na falha e métricas de fila. | §1.6, §2.5–2.6 |
| TOOLS-01 | — | Integrar checker ao LSP com cancelamento e revisões. Criar formatter que preserve AST, agrupamento de pipes e comentários. Testar avisos já existentes, diagnósticos com código e `--explain`, teste de linguagem, símbolos de depuração e inspeção fonte → MIR → assembly. Decidir escopo do REPL. | [guide §6–7](guide.md), [p §5.2 e §5.6](p.md), §1.5 |
| ABI-02 | — | Projetar interoperabilidade com C em ambas as direções. Validar layout, passagem e retorno de agregados, header gerado e chamadas externas por alvo. Avaliar Cortex-M, perfis, interrupções, mapas de memória e camadas de sistema na std. Exigir evidência de execução distinta de emissão bem-sucedida. | [p §5.3–5.5](p.md), [guide §7](guide.md), [context §14](context.md) |

## P3. Independência da toolchain e pesquisa

| ID | Depende de | Ação e critério de fechamento | Origem |
|---|---|---|---|
| HOST-01 | — | Estender o interpretador MIR a programas inteiros com globais mutáveis, stdout do programa, status, traps e política própria de orçamento. Comparar com C e nativo antes de torná-lo referência do fuzz. Manter oráculos independentes para erros compartilhados. | [development §9.2](development.md), [contribuindo §28](contribuindo.md) |
| HOST-02 | STD-02 e STD-03 para o scanner completo | Construir o scanner do Modal em Modal e comparar tokens, locais de erro, tempo, RAM e disco com o scanner C. Registrar bloqueios reais de linguagem e biblioteca. Experimentar uma descrição de instruções compartilhada por VM, folding, emissão e stencils num subconjunto pequeno. | [development §9.4–9.4.1](development.md), STD-02/03 |
| HOST-03 | Estágio 0 preservado para validar o bootstrap | Planejar bootstrap reproduzível com estágio 0 preservado. Validar igualdade de bytes nos estágios 2 e 3 e desempenho no mesmo hardware antes da troca. Tornar ferramentas auxiliares opcionais ou hospedá-las em Modal. Avaliar geração própria de stencils e assembler validado. | [development §9.2–9.4](development.md), [p §5.4](p.md) |
| EXP-01 | PERF-03 para escolher os laços | **Laços (R79, R90) e o teto do perfil (R94) feitos.** Agrupar funções e ordenar ramos por perfil não rendeu até 1,2 MB de código: só retomar com um programa que mostre ganho. Sobra decidir por perfil o inline de corpos acima de 32 instruções, onde o teto medido é 17%. Comparar otimização seletiva da MIR por PGO próprio e especialização persistente F2 com AOT normal, JIT durante a execução e nativo direto. [Medidas do teto](compilation-experiments.md#o-teto-de-um-perfil-r94). Testar sem LLVM ou ferramentas externas. Medir amortização após edições com treino separado da avaliação. Priorizar laços com custo comprovado. Descartar perfis obsoletos e respeitar limites de CPU, RAM e disco. Não introduzir daemon obrigatório. | [study §5.12](study.md#512-partida-fria-e-reutilização-de-código), PERF-03 |
| EXP-02 | — | Avaliar emissão em paralelo com posição calculada por somas prefixadas, escrita única, interning concorrente e layout guiado por perfil. Medir determinismo, páginas tocadas e pico de memória antes de ampliar o compilador. Investigar esquema de compartilhamento entre especializações sem perder identidade nominal. | [p §5.4](p.md), §3.4, §5.6–5.11 |
| EXP-03 | STD-01 e proveniência das vistas | Avaliar DSLs importadas, handlers, composição por efeitos e metaprogramação mais ampla. Exigir caso real, orçamento, diagnóstico de origem, integração com editor e invalidação determinística. | §2.4–2.5, §4.3, §6.3 |
| EXP-04 | START-01 para medir a partida | Contar famílias que diferem só por constantes antes da emissão. Comparar reconhecimento e fusão no mesmo fonte, incluindo programas sem repetição, edição que separa a família, custo de chamada, RAM, ELF e paridade de diagnósticos. | [Ensaio com constantes](compilation-experiments.md), §5.12 |
| EXP-05 | START-01 para avaliar a partida | Acumulador x86-64 opcional medido em carga sintética. Medir cobertura e custo de rejeição em aplicações reais. Verificar operandos e spills, fallback por função, custos de build, primeira saída, RSS, tamanho e desempenho sustentado. | [Acumulador experimental](compilation-experiments.md#exp-05--acumulador-x86-64) |

## Validação local

Estes cinco itens P0 passaram na árvore de trabalho. [Causas e testes](study.md#validação-da-fila-em-14122026) · [Medições](context.md#73-regression-suite-and-compile-time-output-2026-12-14).

| ID | Depende de | Critério verificado | Origem |
|---|---|---|---|
| QA-01 | — | 37 falhas classificadas e reproduzidas. A suíte geral e as provas são contadas separadamente. | [development §4–6](development.md), R74–77 |
| QA-02 | QA-01 | Saída, status e localização conferidos nos exemplos. Acesso protegido e índice fora do limite têm programas distintos. | [run.sh](../src/v2/tests/run.sh), [contribuindo §28](contribuindo.md) |
| QA-03 | QA-01 | C99 estrito de `counter` e `device` em GCC e Clang. Registradores e UART executados com `elfrun` em Linux x86-64. | [emit.c](../src/v2/compiler/backend/c/emit.c), [development §6](development.md) |
| RT-01 | — | `panic.stack` antes do estouro, com e sem recuperação, recursão mútua, frames grandes, cauda como laço e `stack` pequeno. C, nativo em memória e ELF, com e sem registradores, e bare metal no `elfrun`. Arm64 só por desmontagem. | [R78](study.md#decisões-de-claude-à-espera-de-revisão), [stack_full](../examples/run/stack_full.modal), [stack_small](../examples/stack_small/main.modal), [context §74](context.md) |
| CACHE-01 | — | Saída de comptime preservada na checagem, no build e em `--run`. [Prova de reprodução](study-proofs.md#cache-output). | F1, R76, [context §52](context.md), [comptime §4](comptime.md) |

## Como encerrar uma pendência

- Reproduzir em um caso pequeno, escrever o resultado esperado por fonte independente e mostrar que a versão anterior falha. Uma expectativa alterada precisa de justificativa semântica.
- Seguir [development §6–7](development.md) e [contribuindo §26–30](contribuindo.md). Para mudanças no compilador, registrar suíte, provas, fuzz, sanitizers, alvos executados e medições antes/depois. Em cache, incluir edição, invalidação, relocação e comparação com build limpo.
- Para desempenho, relatar custos de preparação, execução e manutenção separadamente. Manter as garantias do programa, identificar regressões e documentar as opções de controle.
- Para decisões, registrar a escolha no [estudo](study.md) antes de transformar alternativas em requisitos. A tabela I1–I6 de iteração mantém sua numeração. Os itens HOST e TOOLS evitam reutilizá-la.
