# Protocolo do swarm

## 1. Item (brief) que o orquestrador envia

```
ITEM <id> — <título curto>
Pendência: docs/issues.md <ID> · Estudo: docs/study.md §<seção>
Objetivo: <uma frase, verificável>
Arquivos/funções: <lista exata; só estes>
Fora do escopo: <o que não tocar, inclusive arquivos de outros agentes nesta rodada>
Reprodução: <programas .modal e comando>
Linha de base: make test FAIL=<n> · make study <ok/total> · bench <números se couber>
Passos:
  1. ...
  2. ...
Validação por passo: make && make test (FAIL não sobe) [+ make backends F=<prog>] [+ asan]
Parada: depois de 2 abordagens sem progresso, commitar o WIP na branch e relatar.
Relatório: formato §2.
```

## 2. Relatório que todo agente devolve

```
RELATÓRIO <id> — <agente>
Estado: concluído | parcial | bloqueado
Branch/commits: <branch> <sha curto: mensagem> ...
O que mudou: <2-5 linhas, por arquivo>
Evidência:
  - make test: FAIL antes → depois
  - make study: antes → depois
  - medições (melhor de N, host, comando): antes → depois
  - artefatos: MIR/asm/readelf antes/depois (caminhos)
Riscos e dúvidas: ...
Achados para outros agentes: <agente>: <achado com programa que reproduz>
Decisões tomadas sem o dono: ...
```

## 3. Handoff entre agentes

Agentes não conversam direto: o achado vai no relatório, seção «Achados para outros agentes»,
e o orquestrador decide se vira item. Assim nenhum agente começa trabalho fora da rodada.

O analisador (`static-dynamic-analyser`) devolve achados neste formato:

```
ACHADO <n> — etapa: <frontend|mir|backend|objeto|runtime> — dono: <agente>
Fato: <o que foi provado>
Reproduz: <programa + comando + saída relevante>
Ganho estimado: <tempo/tamanho/memória, com base>
Confiança: alta | média | baixa — <por quê>
```

## 4. Commits

- Um commit por passo validado, mensagem no estilo do repositório (`fix:`, `feat:`, `perf:` ...).
- Sem linha `Co-Authored-By`. Sem push.
- WIP commitado antes de parar por qualquer motivo.
