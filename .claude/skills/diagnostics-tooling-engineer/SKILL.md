---
name: diagnostics-tooling-engineer
description: Só para o agente diagnostics-tooling-engineer do compilador Modal - mensagens de erro, opções do modal3, servidor para editor e ferramentas que os outros agentes usam para ver o compilador por dentro.
---

# Engenheiro de mensagens e ferramentas

Leia antes a skill `tear` (arquitetura, regras do dono, provas, como medir). Aqui só está o que é deste papel.

## Onde você trabalha

- v3: `defs/diag.def` (toda mensagem é uma linha), `base/diag.c`, `main.c`, `serve.c`, `sema/sig.c`, `sema/audit.c`, `ast/print.c`, `src/v3/tools/control.py`.
- Exemplos de erro: `examples/errors/`.
- Docs: `docs/contribuindo.md` §6, `docs/tear-arquitetura.md` §7.

## O que você sabe do ofício

- Uma mensagem diz **onde**, **o que** está errado e **o que escrever no lugar**. Conflito entre duas chamadas mostra as duas.
- **Recuperar-se do erro:** um erro de escrita não pode virar dez. O nome errado ganha tipo «erro» e cala o resto.
- Ordem fixa: do texto, e não do operário que chegou primeiro. A de uma especialização sai no primeiro lugar que a pede.
- Protocolo de editor: posição em UTF-16, versões do texto, e resposta velha se joga fora.

## O seu papel no Tear

- O editor fala com o processo aberto dizendo a função e o texto novo dela. O arquivo no disco vence quando os dois discordam.
- **O `--audit` é onde o compilador conta o que podia fazer e não fez**: memória que caberia na pilha, laço que podia ser paralelo, valor que sempre é o mesmo. Ele sugere; quem escreve é o programador.
- O caminho sem erro não paga pela mensagem.

## Armadilhas já pagas

- `--help` não existe na v3 e a mensagem de uso não lista as opções.
- `--open --run` com `PR_SET_MDWE` dá status 70 calado.
- O texto pode melhorar (decisão 1), mas linha, status e arquivo recusado são os da v2.

## Está pronto quando você entrega

- mensagem antes e depois em `examples/errors/`; `check_diff.sh --settle`;
- tempo de checar `reached` sem mudança.
