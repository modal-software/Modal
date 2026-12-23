# Tear: estudo da ordem

Três perguntas de quem implementa o motor, respondidas com medida. Tudo foi feito em cópias; nada de
`src/` mudou. Os protótipos estão em `experiments/tear/*.patch` e são para ler e medir, não para aplicar
como estão.

22/12/2026, Ryzen 3 3200G, 4 operários, `reached.modal` (um arquivo de 3,4 MB, 54.001 funções). Menor
tempo de cada etapa, versões em turnos. "Todos os programas" são os de `examples`, `src/v3/tests/programs`
e `src/v2/tests`, menos `slow_ct`, que é longo demais.

## Resumo

| Em série hoje | ms | Resposta | Depois, medido |
|---|---|---|---|
| ordem dos corpos | 6,5 | só quem desiste precisa dela | 1,1 a 2,2 |
| declarar um arquivo grande | 8,3 | declarar em partes; com erro, refazer em ordem | 3,6 |
| números depois da checagem | 3,0 | nome pelo conteúdo não ajuda: o custo não é o nome | não feito |
| numerar depois do rebaixamento | 4,2 | trocar o percurso por posição na declaração | não feito |

As duas primeiras, juntas, levaram o total de 162,5 para 154,5 ms (5%). O ganho das etapas é claro; o do
total é pequeno e perto do ruído da máquina. Ele cresce com mais núcleos, porque é tempo em série.

## 1. Um corpo precisa esperar os que ele chama?

**Não, se ele termina na rodada. Sim, se ele desiste.**

Na rodada nenhum corpo espera outro: se precisa do que outro descobre, desiste. Então a ordem só é usada
depois, por quem desistiu e é checado sozinho. O exemplo é `examples/errors/order.modal`: `main` pergunta
se `add` pode falhar, e a resposta só está certa se `add` já foi unido.

Prova, trocando a ordem da lista (escrita no arquivo, invertida, sorteada):

| | escrita | invertida | sorteada |
|---|---|---|---|
| `claude/tear-motor` (372 programas): C diferente | 0 | 0 | 0 |
| erros ou contrato com outro conteúdo | 1 | 5 | 4 |
| `claude/tear-nucleo` (382 programas): C diferente | 0 | 2 | 2 |

**Desenho.** A lista vai na ordem do arquivo. Depois da rodada, une-se primeiro tudo o que terminou. Só se
sobrar mais de um que desistiu calcula-se a ordem, e só eles a seguem.

- Em `claude/tear-motor`: C, erros (na mesma ordem) e contrato iguais nos 372 programas.
- Em `claude/tear-nucleo`, com as especializações em rodadas: iguais em 381 de 382, e iguais entre 1 e 4
  operários com ordem sorteada e `TEAR_FREEZE`. O que muda é `--sig` de `array_methods.modal`: as mesmas
  linhas, com duas especializações listadas em outra posição. A v2 lista na ordem antiga, então o
  `sig_diff.sh` acusaria. **Com `--sig` e `--audit`, manter a ordem de hoje.**

A ideia de o corpo esperar em tarefa verde não é necessária para isso. Ela só serviria para diminuir os que
desistem, e boa parte deles desiste para relatar um erro, o que espera nenhuma resolve.

Protótipo: `ordem-dos-corpos.patch`, sobre `e06a522`.

## 2. Declarar um arquivo grande em partes

**O primeiro erro não muda, porque a declaração em partes nunca relata erro.** Um arquivo com erro já é
refeito em ordem pela primeira tarefa. Basta a versão em partes acertar arquivos sem erro e dizer quando
não sabe.

1. **Por pedaço de 1.024 declarações**: cria os símbolos e manda cada um para uma de 16 partes da tabela,
   pelo hash do nome.
2. **Em série, curto**: declara as structs e dá a cada pedaço o seu primeiro número.
3. **Por parte da tabela**: um dono só. Lê os pedaços em ordem, então a primeira definição de um nome é a
   primeira escrita. Um nome repetido fica de lado.
4. **Em série, só o que sobrou**: nomes repetidos (sobrecargas e cláusulas) e métodos de struct, em ordem.
   Qualquer dúvida devolve "não sei", e o arquivo é refeito.

| Etapa | ms |
|---|---|
| achar os pedaços andando pela lista | 0,6 |
| símbolos, por pedaço | 1,9 |
| tabela, por parte | 1,1 |
| o que sobrou | 0,0 |

Os 0,6 somem se cada pedaço da análise guardar as suas declarações, o que ela já faz.

Prova: iguais ao original em todos os programas com pedaços de 1, 2 e 3 declarações; em 300 arquivos
sorteados com nomes repetidos, quase todos com erro; e em 300 válidos, com sobrecargas, métodos e
cláusulas, todos resolvidos em partes. Lendo os pedaços ao contrário de propósito, os 300 válidos passaram
a responder "não sei" e a saída continuou certa. **Falta**: um arquivo com muitos métodos de struct quase
não ganha, porque eles ficam no passo 4; e não rodei o ThreadSanitizer neste protótipo.

Protótipo: `declarar-em-partes.patch`, sobre `ac21ff1` (os dois remendos aplicam com `patch -p0`).

## 3. Trocar números por nomes tirados do conteúdo

**Não vale a pena para os tipos.** Separando os 3 ms da união da checagem, os tipos custam quase nada: quase
nenhum corpo cria um tipo. O que mais pesa é copiar as listas de chamadas e escritas e tocar no símbolo de
cada função. Um nome de conteúdo teria de ser de 64 bits, dobraria o que se guarda por nó, e a cópia
continuaria lá.

**Para funções existe algo melhor que o conteúdo: o lugar da declaração.** O módulo e a posição dela nele são
conhecidos antes da rodada e não dependem de quem roda primeiro. Dando os números assim, C, erros e
contrato ficaram iguais nos 371 programas. Perde-se a ordem de duas listas do `--audit` (2 programas), que
teria de ser refeita na hora de imprimir.

Só numerar antes não economiza: feito em série, custa 1,0 ms e devolve mais ou menos isso. O ganho vem de a
obra já escrever o número final, e a união virar uma soma de tamanhos e uma cópia em obras. Isso é
desenho, **não foi medido**.

**No rebaixamento**, o percurso que numera por distância a `main` leva cerca de 1,5 dos 4,2 ms, e é uma
cadeia: não se divide. Numerar as alcançadas na ordem de declaração troca o percurso por uma soma
acumulada, que se divide. O preço é o C gerado sair com as funções em outra ordem e com outros `f123`:
o resultado do programa não deveria mudar, mas a referência do `jobs_diff.sh` teria de ser refeita uma vez.
Também **não foi medido**.

## Ordem sugerida

1. A ordem dos corpos: poucas linhas em `jobs.c`, e a prova está pronta.
2. A declaração em partes.
3. A união da checagem como soma e cópia, com o número pelo lugar.
4. A numeração do rebaixamento, por mudar o C gerado de todos os programas.
