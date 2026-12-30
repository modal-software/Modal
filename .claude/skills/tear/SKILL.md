---
name: tear
description: O que todo agente do compilador Modal precisa saber antes de tocar em src/v4, src/tear ou experiments - a arquitetura Jacquard, as regras do dono, os testes e como medir. Use antes de qualquer trabalho na v4 ou na biblioteca tear.
---

# Tear: o que vale para todo mundo

**A v3 foi abandonada em 30/12/2026. O trabalho é na v4**, branch `v4`, com a arquitetura **Jacquard**: `docs/jacquard.md`.
O tear é a biblioteca em que ela se apoia. **Quem manda, em ordem:** o que o dono escreveu por último; `docs/decisoes.md`;
`docs/jacquard.md`; o resto. Se dois discordam, siga essa ordem e relate a diferença. Os documentos antigos estão só no git:
`git show 71e32ef:docs/NOME.md`.

## 1. O que é cada coisa

| | Onde | Estado |
|---|---|---|
| **a v4** | `src/v4`, sobre `src/tear` | existem o juiz (J0), strands e keeper em `src/tear/work` (J1), e o núcleo: `make v4` → `./modal4`, provado por `make v4-test` (J2). J3, a linguagem inteira, está começada: o que falta está em `docs/jacquard.md` §9. Etapas J4 a J9 em `docs/jacquard.md` §9; cada uma só começa com o sim do dono |
| **a v3** | `src/v3`, `make v3` → `./modal3` | parada. Fonte de peças: só entra na v4 o que passa nas provas. Não a mude |
| **a v2** | `src/v2`, `make` → `./modal` | o juiz. Só recebe correção pedida |
| **o shuttle** | `experiments/shuttle/shuttle.c` | protótipo do caminho de uma função, só o núcleo da linguagem. Não entra em `src/` |

As skills de cada papel citam arquivos da v3: é de lá que se tira a peça, e não onde se escreve.

## 2. A arquitetura em sete peças

| Peça | O que faz |
|---|---|
| **strand** | a vida de uma função no compilador, com um dono só. Não há fases do programa |
| **faces** | nome, parâmetros, tipo do resultado. É o que os outros podem ler de uma função |
| **forward** | lê o corpo uma vez e escreve a **tape** (linhas de 16 bytes). Toda linha entra pelo **gate**, que dobra contas, acha repetidas, prova índices, copia funções curtas e guarda `map` como promise |
| **backward** | lê a tape de trás para a frente e escreve o código. O último uso é o primeiro que ela vê: daí saem os registradores e os quadros de quem espera |
| **closing** | lê um **card** por função e responde o que depende do programa inteiro (erros, efeitos, posse, garfos, pilha) |
| **hole** e **finish** | o lugar no código cuja resposta é de outro, e quem o preenche |
| **keeper** e **witness** | o keeper refaz pela rota simples o strand que falhou, e avisa; o witness confere o que cada etapa afirma |

Um **signal** é um estado escrito uma vez, que acorda quem parou. O closing não usa signals: uma leitura só é mais rápida.
O laço é a exceção que pede os dois lados: ao fechar, a forward escreve `KEEP x` para cada valor de fora que ele usa.

**Pergunta a fazer antes de criar um passe:** a resposta está no passado (forward), no futuro (backward), no laço (ao fechar)
ou no programa inteiro (closing)? Se está num desses quatro, não é um passe novo.

## 3. As regras do dono

1. **Nada implícito na memória**, no compilador ou na linguagem. Sem coletor, contagem ou limpeza que começa sozinha.
   Toda memória tem dono e uma linha escrita que a solta.
2. **Código em inglês**: nomes, comentários, mensagens. Documentos e relatórios em português.
3. **Commits sem nenhuma linha de autoria de IA.** Commit só quando o item manda. Push, nunca.
4. **Fazer muito com pouco.** Prefira a mudança que tira estrutura. Um ganho pequeno com muito código volta.
5. **Construir como o estudo desenha.** Outro mecanismo, mesmo correto, é parar e relatar.
6. **Regra da linguagem é do dono**: sem palavra, sinal ou anotação nova.
7. **Nenhum compilador dentro do programa entregue** (decisão 13). O entregue não escreve código.
8. **Os mesmos bytes** com 1 ou N operários e em qualquer ordem. A edição dá a mesma saída que o zero.
9. AVX2 só com escolha ao rodar; o binário abre em qualquer x86-64.

## 4. Provar

**O juiz da v4 é `make judge`** (`src/v4/tests`; `judge.py --as v4` compara): nada que a linguagem já faz se perde. Os testes da v3 servem para as peças dela. `make v3`, e então, da raiz (cada um tem o uso no cabeçalho):

| Mexeu em | Rode |
|---|---|
| parser, nomes | `ast_diff.sh`, `resolve_diff.sh`, `names_diff.py REF`, `cut_diff.py REF` |
| checagem | `check_diff.sh --settle`, `kinds_diff.py`, `mistakes_diff.py`, `sig_diff.sh` |
| efeitos, erros, tipos em círculo | `errors_diff.py`, `circles_diff.py`, `sig_diff.sh --audit` |
| rebaixamento, C | `run_diff.sh`, `calls_diff.py REF` |
| registradores, código | `cut_run_diff.sh`, `regs_diff.py` |
| obras, ordem, motor | `jobs_diff.sh REF`, `make tear`, e `TEAR_JITTER=N` |
| edição, o que foi lido | `edit_diff.py`, `keys_diff.py`, `facts_diff.py` |
| o shuttle | `./shuttle --prove`, `fuzz.py MODAL3 SHUTTLE N SEMENTE` (e com `MORE=1`, `CC=1`), `promise.py`, `known.py`, `size/deliver.sh`, `regress/`; velocidade, memória e tamanho: `criteria.py` |

Todos ficam em `src/v3/tests`, menos os do shuttle, em `experiments/shuttle`. `REF` é um `modal3` feito antes da mudança.
Use um `ORACLE_DIR` só seu.

- **Teto de memória em toda prova pesada**, senão a máquina (14 GB, 4 núcleos) cai:
  `systemd-run --user --scope -q -p MemoryMax=3G -p MemorySwapMax=0 -- COMANDO`. Saída de programa vai para arquivo com limite.
- **Um teste aleatório só acha o que ele escreve.** 30 mil programas passaram com onze erros no protótipo. Para cada
  forma nova, ensine o gerador a escrevê-la, e plante uma falha para ver se ele enxerga.
- Programa «recusado» esconde queda do compilador: olhe o sinal de saída. Diga sempre o que ficou de fora.

## 5. Medir

- Tempo de processador do processo inteiro, o menor de N rodadas **intercaladas**, máquina parada. Diga N, comando e máquina.
- Compare com um binário feito agora, do mesmo jeito e em caminho de mesmo comprimento: o caminho já deu 6 ms em 160.
- O mesmo código do compilador muda até 8% de tempo só pela arrumação que o gcc lhe dá. Menos que isso não é ganho.
- Compare com o rival **bem usado** (`-O2`, `-O3`, `-march=native`), e diga o que cada um deixa de fazer.
- Sem medida, não escreva «mais rápido». Estimativa é dita como estimativa.

## 6. Já medido: não tente de novo sem fato novo

| Ideia | Resultado |
|---|---|
| um vetor por campo na tape | de 1 a 4% mais lento: as duas passadas leem quase todos os campos |
| gerar só o que é chamado | poupa menos de 20%, pode custar metade a mais |
| fixar em código um valor lido na partida | não rendeu no GCC. Para divisor, o programa prepara o inverso e ganha o mesmo |
| cortar um laço junto pelo número de registradores | no shuttle, juntar tudo ganhou de todo corte com 16 e 24 somas. No gcc, com 24 somas, laços de 12 ganharam 21%; na v3 de hoje, com 8, laços de 2 ganharam 36%. Uma soma por laço custa de 1,9 a 4 vezes mais |
| hash de blocos de 64 bytes para achar o que mudou no texto | um byte inserido muda metade dos blocos; comparar pelas duas pontas leva 0,27 ms em 3,4 MB |
| página escrita que vira executável por `mprotect` | recusada em sistema endurecido; duas vistas (`memfd`) funcionam |
| escolher versão medindo a chamada inteira; endereço estável por conteúdo; numerar em obras | `docs/medidas.md` §5 |
