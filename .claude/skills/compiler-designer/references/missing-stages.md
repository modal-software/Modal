# Etapas ainda sem agente

O time cobre link, análise, otimização frontend/backend, medição, embarcado, verificação e cache.
Ficam de fora, para criar quando o trabalho pedir:

| Etapa | Por que pode virar agente | Quando criar |
|---|---|---|
| Linguagem e sistema de tipos (sema: resolve, check, types, uniões, `type.make`) | Itens E, U2, G1 mudam semântica, não desempenho; o otimizador frontend não deve decidir regra | Quando uma rodada tiver item de semântica |
| Runtime e concorrência (green threads, executor G5, panic/stack) | Atravessa backend, linker e embarcado | Quando G5 entrar na fila |
| Diagnósticos e ferramentas (mensagens, `--sig`, spans, LSP) | Qualidade de erro é contrato com o usuário | Quando houver pendência de diagnóstico |
| Biblioteca padrão (`std/`, codec, arrays) | Itens D e array da std esperam o dono | Depois da decisão do dono |
| Self-hosting / independência da toolchain (`development.md` §9) | Exige coordenar linker, backend e uma referência que não seja C | Quando a §9 for priorizada |
| Documentação e registro (study.md, journal, context) | Hoje feito pelo orquestrador | Se as rodadas ficarem grandes |

Para criar: copiar um arquivo de `.claude/agents/`, ajustar missão, arquivos e validação, e
acrescentar a linha em `roster.md`.
