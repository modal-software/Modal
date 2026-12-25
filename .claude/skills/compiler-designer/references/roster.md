# Roster do swarm

Cada agente tem definição em `.claude/agents/<nome>.md`. Despachar com o Agent tool,
`subagent_type: "<nome>"`. Quem escreve código recebe `isolation: "worktree"`.

| # | Agente | Missão | Recebe | Entrega | Fala com |
|---|---|---|---|---|---|
| 1 | `linker-engineer` | Objetos ELF/Mach-O, relocações, símbolos, seções, link estático e dinâmico, carga em memória, independência da toolchain externa | item + linha de base + programas alvo | patch commitado, `readelf`/`objdump` antes/depois, tempo de link e de partida | backend-optimizer (layout de código), embedded-optimizer (scripts de link, seções), perf-memory-debugger (partida) |
| 2 | `static-dynamic-analyser` | Ler a saída de **toda** etapa (AST, MIR, C, asm, objeto, execução) e provar fatos: código morto, redundância, aliasing, faixas, custo por função, desvios de contrato | pergunta precisa + programas | relatório de achados ordenado por ganho estimado, cada um com programa que reproduz e etapa dona | todos os otimizadores (devolve achados), conformance-verifier (vira prova) |
| 3 | `frontend-optimizer` | Otimização independente de máquina: comptime/folding, inlining, especialização, simplificação na MIR, eliminação de checagens provadas, custo do próprio frontend | achado do analisador ou item | patch + MIR antes/depois + medições | static-dynamic-analyser, incremental-cache-engineer, backend-optimizer (contrato da MIR) |
| 4 | `backend-optimizer` | Otimização dependente de máquina: seleção de instrução, stencils, regalloc, vetorização com dispatch em tempo de execução, peephole, plano de pilha, x86-64 e arm64 | achado ou item + alvo | patch + desmontagem antes/depois + medições | frontend-optimizer, linker-engineer, embedded-optimizer |
| 5 | `perf-memory-debugger` | Medir e explicar: tempo (compilador e programa), RSS, alocação, cache misses, comportamento errado do compilador (crash, saída divergente), bisseção | sintoma ou par antes/depois | números melhor-de-N com host e comando, causa raiz com local no código | todos; é quem confirma ganhos e regressões |
| 6 | `embedded-optimizer` | Alvos sem SO/libc: `MachineTarget`, tamanho de palavra, layout, MMIO, bare metal no `elfrun`, tamanho de binário, RAM, pilha pequena | item + perfil de alvo | patch + tamanho/RAM antes/depois + execução no alvo emulado | linker-engineer, backend-optimizer, frontend-optimizer |
| 7 | `conformance-verifier` *(complemento)* | Verificação independente: suíte, provas do estudo, fuzz, sanitizers, todos os backends iguais, C99 estrito | branch a verificar | veredito com contagens e falhas reproduzidas | todos; roda o gate de segurança |
| 8 | `incremental-cache-engineer` *(complemento)* | Cache como produto: chaves por dependência, invalidação, relocação, comparação com build limpo | item de CACHE-* | patch + prova de edição/invalidação/relocação | frontend-optimizer, backend-optimizer, linker-engineer |
| 9 | `semantics-type-engineer` *(complemento)* | Significado do programa: resolve, check, tipos, uniões, `type.make`, obrigações lineares, G1 no checker. Só decisões já tomadas pelo dono | item com decisão do dono citada | patch + programas aceitos/recusados + prova | frontend-optimizer, backend-optimizer (contrato da MIR), diagnostics-tooling-engineer |
| 10 | `runtime-concurrency-engineer` *(complemento)* | Executor de green threads (G5), pilha por tarefa, ponte com threads do sistema, garfo, panic | item de G/RT | patch + mesma saída em série e com executor, em todo backend | backend-optimizer, linker-engineer, embedded-optimizer, stdlib-engineer |
| 11 | `diagnostics-tooling-engineer` *(complemento)* | Mensagens e spans, flags do driver, despejos de AST/MIR para os outros agentes, scripts de `tools/` | item de diagnóstico ou pedido de ferramenta | patch + saída de erro antes/depois | todos (fornece os despejos que o analisador lê) |
| 12 | `stdlib-engineer` *(complemento)* | `std/` em Modal: io, file, bytes, codec, perfil de plataforma; mover capacidade do compilador para Modal | item de std com decisão do dono | patch + exemplos que rodam em todo backend | semantics-type-engineer, runtime-concurrency-engineer |
| 13 | `toolchain-selfhost-engineer` *(complemento)* | `development.md` §9: nativo como padrão, referência que não é C, stencils sem clang, self-hosting. Coordena e faz a cola | item P3 | plano por passo + cola + pedidos aos donos das etapas | linker-engineer, backend-optimizer, conformance-verifier |
| 14 | `docs-recorder` *(complemento)* | Registrar a rodada: study.md (O que mudou, R à espera de revisão, defeitos), issues, journal, context | relatórios + vereditos dos gates | diff de `docs/` | orquestrador |

## Escolher por tipo de pendência

| Pendência | Sequência típica |
|---|---|
| Programa gerado lento | 5 → 2 → (3 ou 4) → 5 → 7 |
| Compilador lento | 5 → 2 → 3/8 → 5 → 7 |
| Binário grande / RAM | 2 → 6 + 1 → 5 → 7 |
| Crash ou saída divergente | 5 (bisseção, repro mínimo) → dono da etapa → 7 |
| Novo alvo ou formato de objeto | 1 + 4 + 6 → 7 |
| Cache errado ou caro | 2 → 8 → 7 (edição/invalidação/relocação) |
| Feature da linguagem já decidida pelo dono | 9 (+ 11 para os erros) → 3/4 se a MIR mudar → 7 → 14 |
| Executor G5, garfo, concorrência | 9 (segunda metade de G1) → 10 + 12 → 1/6 → 5 → 7 → 14 |
| Mensagem de erro ruim ou ferramenta | 11 → 7 → 14 |
| Mover algo do compilador para a std | 12 (+ 9 se precisar de primitiva) → 5 → 7 → 14 |
| Independência da toolchain (P3) | 13 → 1 + 4 → 7 → 14 |

Toda rodada termina com o `docs-recorder` (14) depois dos gates.
