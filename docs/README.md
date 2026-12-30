# Documentos do Modal

Nove arquivos, um assunto em cada. Se dois discordarem, vale o que o dono disse por último, depois
[decisoes.md](decisoes.md), depois [jacquard.md](jacquard.md).

| Se você quer saber | Leia |
|---|---|
| **como a v4 vai ser** | [jacquard.md](jacquard.md) |
| o que já foi decidido, e o que espera o dono | [decisoes.md](decisoes.md) |
| o que a linguagem faz | [linguagem.md](linguagem.md) |
| o que é a biblioteca | [tear.md](tear.md) |
| quanto custa, e o que já não deu certo | [medidas.md](medidas.md) |
| o que se tirou das outras linguagens e compiladores | [estudo.md](estudo.md) |
| o que está quebrado ou falta | [pendencias.md](pendencias.md) |
| como construir, provar e medir | [desenvolvimento.md](desenvolvimento.md) |

## Onde foram parar os antigos

Eram 27 arquivos e 2,5 MB, com a mesma coisa dita em vários. Os originais estão no commit `71e32ef`. Comentários no código da
v2 e da v3, na std e nos exemplos ainda citam os nomes velhos:

```bash
git show 71e32ef:docs/study.md
```

| Antigo | Agora |
|---|---|
| `nova-arquitetura`, `arquitetura`, `tear-arquitetura`, `vaivem` | [jacquard.md](jacquard.md); os números, em [medidas.md](medidas.md) |
| `vaivem-100x` | [medidas.md](medidas.md), [estudo.md](estudo.md) §3 |
| `v3` | regras e decisões em [decisoes.md](decisoes.md), testes em [desenvolvimento.md](desenvolvimento.md), defeitos em [pendencias.md](pendencias.md) |
| `v3-resultados`, `context`, `journal` | registro do passado: só no git |
| `v3-selfhost` | a prova, em [jacquard.md](jacquard.md) §5; o resto, em [pendencias.md](pendencias.md) §4 |
| `tear`, `tear-study` | [tear.md](tear.md) |
| `study` | [decisoes.md](decisoes.md), [estudo.md](estudo.md) |
| `study-proofs` | gerado: `make study MD=ARQUIVO` |
| `guide`, `std`, `comptime`, `guards` | [linguagem.md](linguagem.md) |
| `development`, `contribuindo` | [desenvolvimento.md](desenvolvimento.md) |
| `issues` | [pendencias.md](pendencias.md) |
| `p`, `size`, `compilation-experiments` | [medidas.md](medidas.md) |
| `resolver`, `implementations`, `v2` | nada a guardar |
