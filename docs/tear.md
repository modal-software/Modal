# Tear: a biblioteca

`src/tear` é um projeto à parte: não inclui nada do Modal, e `make tear` falha se um dia incluir. Tem o motor que divide o
trabalho entre os núcleos, os strands e o keeper em cima dele, e o caminho da tape até o executável. Falta a prova (J5).
Tudo aqui não depende de qual linguagem está sendo lida. O desenho está em [jacquard.md](jacquard.md) §8.

**O nome é só tear.** «Ziss» foi o nome de um desenho do dono, e entrou aqui.

## 1. O que existe hoje

O motor (`tear.c`, `grow.c`, `green.c`) tem três formas de trabalho. A v3 usa as três:

| Forma | Quando serve | Espera? | Na v3, uma unidade é |
|---|---|---|---|
| `tear_run`, a rodada | as obras são conhecidas antes | nunca | um corpo |
| `tear_grow`, obras que acham obras | uma leva a outras | nunca | uma função alcançada |
| `tear_green`, tarefas verdes | depende do disco ou do que ainda não chegou | sim, sem parar o núcleo | um arquivo |

| Chamada das tarefas verdes | O que faz |
|---|---|
| `tear_spawn` | cria o que alguém vai esperar |
| `tear_ahead` | cria um palpite; começa depois, e pode ser jogado fora |
| `tear_wait`, `tear_fill` | esperar uma célula; preenchê-la, uma vez |
| `tear_block` | a chamada que bloqueia vai para uma thread à parte |
| `tear_drop` | larga os palpites que sobraram |

## 2. Strands, signals e keeper

Em `src/tear/work`, para a v4 (J1, 30/12). Um **strand** passa por até seis etapas, e o que cada etapa faz é publicado uma
vez, inteiro. Quem usa a biblioteca escreve uma função, `step`, e chama:

| Chamada | O que faz |
|---|---|
| `tear_strands` | roda N strands e os que nascerem deles; a memória toda volta em `tear_strands_free` |
| `tear_ask` | o que a etapa de outro fez. Se ainda não há, quem pergunta faz ali mesmo |
| `tear_child` | o strand com este nome: um só por nome, para as cópias especializadas |
| `tear_need`, `tear_load` | esperar o disco; pedir adiantado |
| `tear_fail`, `tear_tick` | uma conferência não valeu; mais tantas linhas foram feitas, para o limite |
| `tear_keep_bytes`, `tear_temp_bytes` | memória que fica se a etapa for publicada; memória até o fim da etapa |
| `tell` (de quem usa) | cada strand é dito uma vez, na ordem do texto, assim que ele e os de antes acabaram |
| `tear_reports` | tudo o que falhou, em ordem: quem, em que etapa, por quê, e se foi refeito |
| `tear_keeper` | no começo de `main`: um acesso proibido recomeça o processo, com aquela etapa na rota simples |

| Arquivo | O que responde |
|---|---|
| `strand.c` | o que esta etapa deste strand fez? |
| `load.c` | o disco já respondeu? quem é avisado? |
| `keeper.c` | que etapa caiu, e como o trabalho continua? |
| `arena.c` | onde estão os próximos bytes, e como voltar atrás? |

**Por que dá sempre o mesmo resultado.** Uma etapa só depende do seu strand e do que pergunta. Então tanto faz quem a faz,
quando, ou quantas vezes. Vale também para o círculo e para a falha, que são respostas como as outras.

**Quanto custa** (54 mil strands que não fazem nada, tudo contado):

| | 1 operário | 4 operários |
|---|---|---|
| strand de uma etapa | 36 a 40 ns | 12 a 21 ns |
| strand de três etapas | 89 a 94 ns | 26 a 38 ns |
| tarefa verde, para comparar | 78 ns | 93 ns |
| obra nua do motor, para comparar | 2 a 3 ns | 2 a 3 ns |

Uma rodada com um strand só custa de 5 a 7 µs. `make tear-bench` repete a conta.

**O que ainda não faz:** guardar strands de uma edição para a outra (J8), e recomeçar o processo fora do Linux.

### Da tape ao executável

Para a v4 (J2, 30/12). Quem lê a linguagem chama o gate; o resto é da biblioteca. O cabeçalho de cada arquivo diz o que ele faz.

| Pasta | O que responde |
|---|---|
| `tape` | o que uma função faz, em linhas de 16 bytes; o gate, que simplifica cada linha antes de escrevê-la, copia função curta, junta laços (promise) e faz quatro de uma vez (lanes); e o interpretador (`walk.c`), que faz as contas na compilação e é a segunda opinião |
| `back` | a tape lida para trás: que registrador guarda cada valor, e os bytes de x86-64 |
| `finish` | o que `main` alcança, em que lugar fica, e o arquivo ELF, sem linker |

## 3. As regras

1. **Uma obra escreve só no que é dela.** Gravar o mesmo valor também é escrever: `x += 0` apaga o que outro escreveu no meio.
2. **O que é de todos está congelado durante a rodada.** Ninguém espera, então não há trava.
3. **Número que depende da ordem é dado depois**, na ordem das obras.
4. **O que uma obra cria é dela até a união**, que adota o novo e troca o repetido pelo que ficou.
5. **Uma obra começa sem nada da anterior.** De uma para outra só passa memória a reusar, nunca um valor.
6. **Uma obra não pergunta o que depende das outras: anota a pergunta.** Responde a etapa seguinte.

Das tarefas verdes: a célula é escrita uma vez; a tarefa termina no operário em que começou; quem precisa da ordem é quem a
garante; o que foi feito adiante é palpite, e quem pede confere.

**Consequência:** os mesmos bytes com qualquer número de operários e em qualquer ordem.

**Quando duas obras querem a mesma coisa:** se ela já tem nome, quem marca primeiro a faz. Se o nome nasce na obra, cada uma
faz a sua, e a união fica com a primeira na ordem do texto.

## 4. O que muda com o Jacquard

| Hoje | Na v4 |
|---|---|
| rodadas com paredes entre checar, rebaixar e gerar | um strand vai do texto aos bytes; as paredes que sobram são o começo do finish e a leitura do closing |
| obra que desiste é refeita em série, na sua vez | quem pergunta responde: o strand calcula o que falta e publica, e nunca espera outro; um erro sai assim que tudo antes dele no texto foi conferido |
| falha interna derruba o processo | o keeper refaz aquele strand |
| o motor não sabe em que estado está cada obra | uma palavra de estado por strand, lida por quem quiser |

Em 24/12, com 4 operários, 13 dos 125 ms de um arquivo de 54 mil funções tinham um núcleo só trabalhando. É o piso da v3.

## 5. Como se prova

- `make tear`: os testes do motor, dos strands e da tape. O da tape (`tests/tape.c`) sorteia programas, e compara o código
  de máquina com o interpretador, com cada otimização ligada e desligada. O dos strands sorteia grafos com círculos, falhas, limites,
  disco e filhos. Uma thread só, que não usa o motor, diz antes o que tem de sair, e tudo é comparado: valor, círculo,
  relatório, ordem. Depois ele mesmo acessa memória proibida, chama `abort` e estoura a pilha, e a saída tem de ser a mesma.
- `TEAR_FAULT=N`: uma etapa em N falha pela primeira rota. Serve para o compilador inteiro, quando houver um.
- `TEAR_JITTER=N`: ordem sorteada, e todo arquivo cortado em pedaços de 16 a 512 bytes.
- `TEAR_FREEZE=1`: a memória de todos fica só de leitura durante a rodada. Quem escreve onde não deve para na linha do erro.
- ThreadSanitizer, com a troca de pilha avisada a ele. Ele não vê tudo: uma corrida plantada apareceu em 34 de 40 programas.
- Falhas plantadas de propósito, para saber se o teste enxerga. Em 30/12, vinte no código dos strands, e as vinte foram vistas.
- `tear_watch`: obras feitas, obras que mudaram de operário, esperas, bloqueios. Desligado, custa 0,02% de instruções.

## 6. Quem já faz parecido

- **[Vx](https://arxiv.org/html/2611.32217)** checa corpos em paralelo sobre tabela congelada, com união em ordem. Lá é
  opcional, e as declarações e o fundo são em série.
- **[rustc](https://rustc-dev-guide.rust-lang.org/parallel-rustc.html)** faz perguntas sob demanda, e uma thread espera a
  outra no meio. Teve impasses. Aqui ninguém espera no meio de uma obra.
- **[LVars](https://www.cl.cam.ac.uk/~nk480/lvish-popl.pdf)** dá a teoria: memória que só cresce, resultado que não depende
  da ordem.

Congelar e unir em ordem não é ideia nossa.
