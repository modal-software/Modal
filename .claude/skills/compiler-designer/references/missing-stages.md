# Etapas faltantes do time original

O time pedido pelo dono (1–6) cobria link, análise, otimização frontend/backend, medição e
embarcado. Estes complementos foram criados para fechar o pipeline:

| Etapa | Agente | Criado |
|---|---|---|
| Verificação independente (gate de segurança) | `conformance-verifier` | 2026-12-17 |
| Cache incremental | `incremental-cache-engineer` | 2026-12-17 |
| Linguagem e sistema de tipos | `semantics-type-engineer` | 2026-12-17 |
| Runtime e concorrência (G5, garfo, panic) | `runtime-concurrency-engineer` | 2026-12-17 |
| Diagnósticos e ferramentas | `diagnostics-tooling-engineer` | 2026-12-17 |
| Biblioteca padrão | `stdlib-engineer` | 2026-12-17 |
| Independência da toolchain e self-hosting | `toolchain-selfhost-engineer` | 2026-12-17 |
| Registro de documentação | `docs-recorder` | 2026-12-17 |

## O que ainda pode virar agente

| Etapa | Quando criar |
|---|---|
| Scanner e parser (gramática, recuperação de erro, desempenho do frontend léxico) | Quando houver mudança de sintaxe grande; hoje fica com `semantics-type-engineer` |
| Segurança e fuzzing dirigido (fuzz por cobertura, parser e cache como superfície de ataque) | Se o fuzz aleatório de `conformance-verifier` parar de achar defeitos |
| Novo alvo (Windows, RISC-V, Cortex-M) | Quando um alvo entrar na fila; hoje dividido entre linker, backend e embarcado |

Para criar: copiar um arquivo de `.claude/agents/`, ajustar missão, arquivos e validação, e
acrescentar a linha em `roster.md`, na tabela de §1 do `SKILL.md` e aqui.
