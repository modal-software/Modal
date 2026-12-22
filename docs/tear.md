# Tear: o motor de obras

Tear é uma biblioteca separada (`src/tear`), sem nada do Modal. A v3 é hóspede: entrega obras e
recebe o resultado. `make tear` falha se um arquivo de `src/tear` incluir algo de fora da pasta, então
a separação é conferida por comando, e a pasta pode virar outro repositório quando o dono quiser.

## As três regras

1. **Uma obra escreve só no que é dela.** Uma faixa de obras `[a, b)` tem um dono só. Dividir é
   trocar `[a, b)` por `[a, k)` e `[k, b)`: é o valor linear do Par, usado uma vez.
2. **O que é de todos fica congelado durante a rodada.** Nenhuma obra espera outra, então não há trava.
3. **Número que depende da ordem é dado depois da rodada, na ordem das obras.** Durante a rodada cada
   obra usa números próprios. A união traduz.

Consequência: a saída tem os mesmos bytes com qualquer número de operários e em qualquer ordem.

## O que já é obra na v3

| Etapa | Obra | O que é da obra | União, em série |
|---|---|---|---|
| Ordem dos corpos | uma declaração | a lista do que ela chama | percurso em profundidade |
| Função feita por tipo? | uma função | a resposta no símbolo dela | as que são, uma a uma |
| Checagem | um corpo | fatos dos seus nós, tipos, chamadas, escritas, views | números de função, tipo e cadeia |
| Alcance | uma função | a lista do que ela chama | numeração por distância a `main` |
| Rebaixamento | uma função | MIR, textos, variáveis, mensagens | posições no programa |
| Escrita do C | uma função, um bloco de tabela | o seu pedaço de texto | gravar os pedaços em ordem |

Um corpo que precisa do que só um pode fazer (relatar um erro, criar uma função para um tipo,
carregar um arquivo da std, saber o que outro corpo devolve) **desiste**, e a união o checa na sua vez.
A desistência depende só do que estava congelado, então são sempre os mesmos corpos. Em `examples` e
nos programas de teste são cerca de 15% dos corpos (321 de 2.091).

Perguntar ao grafo de chamadas o que outra função pode fazer também é desistir (`fx_close`): o grafo
de uma obra só tem o corpo dela. Sem isso, `b, f := add(1, 2)` era tido como capaz de falhar.

## Como se prova

- `src/v3/tests/jobs_diff.sh REF`: o C gerado e o contrato (`--sig`) são iguais aos de um binário de referência com 1 operário,
  com 4 e com 4 em ordem sorteada (`TEAR_JITTER`).
- `TEAR_FREEZE=1`: a memória compartilhada fica só de leitura durante a rodada. Quem escreve onde não
  deve para na linha do erro.
- ThreadSanitizer com ordem sorteada. Ele não entende o `longjmp` da desistência e aborta: para o
  teste, compile com um `setjmp.h` que use `__builtin_setjmp` e `__builtin_longjmp`. Uma corrida plantada de propósito foi vista em 34 de 40
  programas, então o detector enxerga, mas não tudo. As duas provas se completam: ele achou o texto
  estático de `fn_name`; a memória congelada achou uma escrita na árvore que ele não viu.

## Processador

`src/tear/tools/cpu.c` lê os contadores do processador (`cpu -n 9 CMD` para totais, `cpu -e misses CMD`
por função). No perfil da v3, falta de cache custa muito mais que falta de página, e esta mais que
desvio mal previsto. O que saiu disso:

- fatos de um nó achados pela posição do nó, sem hash, e guardados na ordem em que são lidos;
- busca da linha de um erro sem desvio que dependa do dado;
- nome procurado com hash, tamanho e posição na própria entrada (antes, quatro ponteiros em cadeia);
- um resumo por função no lugar de seis leituras do código inteiro;
- cada operário escreve em memória e linhas de cache próprias.

## Medidas

22/12/2026, Ryzen 3 3200G (4 núcleos), `--emit-c` de um programa de 54.001 funções, mediana de 11
execuções intercaladas. A saída é a mesma em todas.

| | 1 operário | 2 | 3 | 4 | memória |
|---|---|---|---|---|---|
| v3 em série, só com as buscas corrigidas (`dafb42f`) | 783 ms | | | | 382 MB |
| alcance, rebaixamento e escrita em obras (`430ec0f`) | 584 ms | | | 344 ms | 160 MB |
| mais a checagem em obras (`2d3f69d`) | 608 ms | 384 ms | 347 ms | 302 ms | 178 MB |

A checagem em obras custa cerca de 4% com um operário e ganha cerca de 12% com quatro. Nesse programa nenhum
corpo desiste, então é o melhor caso.

### GPU

`experiments/tear/gpu.c`: o mesmo cálculo no processador e na GPU integrada (Vega 8), com o mesmo
resultado bit a bit. Tempo em ms, com as cópias de ida e volta na conta da GPU:

| elementos | passos por elemento | 1 núcleo | 4 núcleos | GPU com cópias |
|---|---|---|---|---|
| 65.536 | 256 | 4,3 | 1,7 | 2,2 |
| 1.048.576 | 16 | 4,1 | 1,4 | 3,7 |
| 1.048.576 | 256 | 68,4 | 23,8 | 25,3 |
| 4.194.304 | 16 | 16,5 | 7,3 | 12,4 |
| 4.194.304 | 256 | 319,6 | 83,0 | 76,4 |

Só no maior caso a GPU ganha dos 4 núcleos, por 8%. E é um cálculo uniforme, sem desvios nem
ponteiros, o contrário do trabalho de um compilador: nesta máquina não há ganho a buscar aí.

## O que falta

- **Leitura e análise dos arquivos** e a ligação dos módulos continuam em série.
- **O grafo de chamadas na escrita do C**: as suas componentes e o plano de pilha são em série.
- **Muitas especializações**: cada corpo que cria uma função para um tipo desiste.

## Proposto, à espera do dono

- Usar o Tear como executor do garfo da linguagem. O estudo (G5) desenha green threads com um
  operário e uma ponte na std. É outro mecanismo, então não foi começado.
