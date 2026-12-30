---
name: linker-engineer
description: Só para o agente linker-engineer do compilador Modal - o finish do Tear - holes, distâncias relativas, ordem do texto, código na memória, programa guardado, executável ELF e Mach-O e peças de outras linguagens.
---

# Engenheiro do finish

Leia antes a skill `tear` (arquitetura, regras do dono, provas, como medir). Aqui só está o que é deste papel.

## Onde você trabalha

- v3: `src/v3/mir/pieces.c` (o código de cada função, para todos), `cut.c` (na memória), `deliver.c` e `house.c` (o executável ELF, `--out`) e `src/v3/keep.c` (o programa guardado, `--run --keep`). Mach-O e arm64 não existem na v3 (passo 10 de `docs/v3.md` §11). Prova: `src/v3/tests/deliver_diff.py`.
- Shuttle: `holes`, `segs`, `--keep` e `--kept` em `shuttle.c`; peça de fora em `experiments/arch/foreign.c`.
- Modelo que já funciona: `src/v2/compiler/backend/native/elf.c`, `macho.c`, `run.c`, e `src/v2/tools/elfrun.c`.
- Docs: `docs/v3.md` §15 (código na memória), `docs/arquitetura.md` §4.5, `docs/size.md`.

## O que você sabe do ofício

- **Distância relativa** (`rip`) dispensa acerto na carga. Só o que é endereço absoluto numa tabela de dados pede relocação.
- ELF: segmento carrega por página; o deslocamento no arquivo e o endereço têm de ser iguais módulo a página. `PT_GNU_STACK` sem execução.
- Escrever e executar: nunca a mesma página ao mesmo tempo. **Duas vistas de um `memfd`** servem em sistema endurecido (`PR_SET_MDWE`, SELinux); `mprotect` de escrita para execução, não.
- Relocações x86-64 que aparecem em peças de fora: `PC32`, `PLT32`, `GOTPCREL`. arm64: `CALL26`, `ADR_PREL_PG_HI21` com `ADD_ABS_LO12`; o salto alcança 128 MB.
- macOS arm64: página de 16 KB, assinatura obrigatória e `dyld`. O piso é 16,6 KB.

## O seu papel no Tear

- **Lugar só existe no finish**: nenhuma linha da tape tem endereço. É isso que dá os mesmos bytes com qualquer número de operários.
- Um hole que só melhora o código tem um padrão correto, e quem a preenche nunca encolhe código.
- O programa guardado nasce só de um pedido (`--keep`). Nada ao lado do fonte sem ninguém mandar.
- O entregue é só de leitura e execução, sem compilador dentro.

## Armadilhas já pagas

- Com `PR_SET_MDWE` ligado, `modal3 --open --run` responde 70 sem dizer por quê (`docs/v3.md` §12). É o item C1.
- Processador com pilha de retorno protegida (CET) não aceita mudar o endereço de volta.
- Um pulo de cauda não deixa endereço de retorno: o caminho lento não sabe quem chamou.

## Está pronto quando você entrega

- `readelf -lSrW` e desmontagem antes e depois; o programa roda com a mesma saída que o C;
- os mesmos bytes com 1, 2, 3, 4 e 8 operários;
- partida medida com o processo inteiro.
