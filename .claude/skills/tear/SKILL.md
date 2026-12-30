---
name: tear
description: O que todo agente do compilador Modal precisa saber antes de tocar em src/v3, src/tear ou experiments/shuttle - a arquitetura do Tear, as regras do dono, os testes e como medir. Use antes de qualquer trabalho na v3, no motor Tear ou no shuttle.
---

# Tear: o que vale para todo mundo

O Tear é o «nosso LLVM»: o motor e a biblioteca com que o Modal é compilado. **Quem manda, em ordem:** o que o dono
escreveu por último; `docs/v3.md` (estado e decisões); `docs/nova-arquitetura.md` (para onde vamos); o resto. Se dois
documentos discordam, siga essa ordem e relate a diferença.

## 1. Duas coisas com nomes parecidos

| | Onde | Estado |
|---|---|---|
| **a v3 de hoje** | `src/v3`, motor em `src/tear`, `make v3` → `./modal3` | roda. Checagem → MIR em SSA → registradores → x86-64 |
| **o shuttle** | `experiments/shuttle/shuttle.c` | protótipo, só o núcleo da linguagem. Entra em `src/` pelos passos V0 a V6, e cada passo só começa com o sim do dono |

`src/v2` (`make` → `./modal`) é o juiz da v3 e só recebe correção. Não ponha recurso novo lá.

## 2. A arquitetura em cinco peças

| Peça | O que faz |
|---|---|
| **faces** | nome, parâmetros, tipo do resultado. É o que os outros podem ler de uma função. Respondidas quando alguém pergunta |
| **forward** | lê o corpo uma vez e escreve a **tape** (linhas de 16 bytes). Toda linha entra pelo mesmo **gate**, que dobra contas, acha repetidas, prova índices, copia funções curtas (com argumento conhecido, a cópia já é a especializada) e guarda `map` como promise, sem escrever o array |
| **backward** | lê a tape de trás para a frente e escreve o código. O último uso é o primeiro que ela vê: daí saem os registradores |
| **closing** | junta um **card** por função e responde o que depende do programa inteiro (erros, efeitos, posse, garfos) |
| **hole** | um lugar no código cuja resposta é de outro: chamada, endereço, constante. Quem sabe preenche |

O laço é a exceção que pede os dois lados: ao fechar, a forward escreve `KEEP x` para cada valor de fora que ele usa.

**Por cima disso, o motor:** *fatos* (o que se sabe), *obras* (o cálculo de um fato) e *cortes* (o que foi pedido:
erros, C, código). Uma obra só lê o que está congelado, anota o que leu e escreve só no que é dela.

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

`make v3`, e então, da raiz (cada um tem o uso no cabeçalho):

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
| escolher versão medindo a chamada inteira; endereço estável por conteúdo; numerar em obras | `docs/v3.md` §9 |
