# Quem chamar

A especialidade de cada um está em `.claude/skills/<agente>/SKILL.md`; a definição, em `.claude/agents/<agente>.md`; o
que ele aprendeu, em `.claude/agent-memory/<agente>/MEMORY.md`.

| Agente | Em uma linha | Escreve código |
|---|---|---|
| `frontend-optimizer` | a forward: gate, dobra, cópia, junção de laços, contas na compilação, `lower.c` | sim |
| `backend-optimizer` | a backward: registradores, lanes, bytes de x86-64 e arm64, C | sim |
| `semantics-type-engineer` | faces e closing: tipos, posse, efeitos, laço paralelo aceito ou não | sim |
| `incremental-cache-engineer` | edição: processo aberto, o que foi lido, editor | sim |
| `linker-engineer` | holes, carga, programa guardado, executável | sim |
| `runtime-concurrency-engineer` | motor Tear, garfo, regiões, paradas | sim |
| `embedded-optimizer` | alvos pequenos, pilha contada, tamanho | sim |
| `diagnostics-tooling-engineer` | mensagens, opções, `--audit`, lado do editor | sim |
| `stdlib-engineer` | `std/` em Modal | sim |
| `toolchain-selfhost-engineer` | sem ferramenta de fora, o Tear como biblioteca | sim |
| `static-dynamic-analyser` | acha o custo e prova o teto do ganho | só provas |
| `perf-memory-debugger` | mede e acha a causa | só provas |
| `conformance-verifier` | refaz as provas e tenta derrubar | só provas |
| `docs-recorder` | documentos | só `docs/` |

| O que apareceu | Sequência |
|---|---|
| programa gerado lento | analista → forward ou backward → medidor → verificador |
| compilador lento | medidor → analista → dono da peça → medidor → verificador |
| conta errada ou queda | medidor (menor programa, qual peça) → dono → verificador |
| programa errado aceito | semântica → verificador |
| edição lenta ou diferente do zero | edição → verificador |
| laço paralelo escrito | semântica (aceitar) → forward (marcar) → backward (lanes) → motor (núcleos) → verificador |
| `map` e `fold` lentos | std (forma) → forward (junção) → medidor → verificador |
| executável, alvo novo | finish → backward → alvos pequenos → verificador |
| mensagem ruim | mensagens → verificador |

Toda rodada termina no `docs-recorder`.
