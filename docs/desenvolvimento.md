# Trabalhar no compilador

## 1. O que é cada pasta

| Pasta | O que é | Mexe-se? |
|---|---|---|
| `src/v4` | o compilador novo, `./modal4`: o núcleo (J2) e parte da linguagem (J3, começada; [jacquard.md](jacquard.md) §9) | sim |
| `src/tear` | a biblioteca | sim |
| `src/v3` | fonte de peças: leitor, faces, regras, codificador x86-64, finish | não |
| `src/v2` | o juiz, `./modal` | só conserto que o dono pedir |
| `std` | a biblioteca do Modal, em Modal | sim |
| `examples` | programas que rodam (`run`), que têm de ser recusados (`errors`), para placas (`board`) | sim |
| `experiments` | medidas e protótipos. Nunca entram em `src` como estão | sim |

O trabalho da v4 é na branch `v4`. A `v3` fica onde está.

## 2. Construir

| Comando | O que faz |
|---|---|
| `make` | `./modal`, a v2 |
| `make v3` | `./modal3` |
| `make tear` | a biblioteca sozinha e os testes dela: motor, strands, keeper, tape e backward |
| `make v4` | `./modal4`: `--check`, `--run`, `--out ARQUIVO`, `--tape`, `--jobs N`, `--stats`, `--plain` (a rota simples) |
| `make tear-bench` | quanto custa um strand |
| `make asan` | `./modal-asan`, a v2 com detecção de erro de memória |
| `make stencils`, `make stencils-v3` | refaz os moldes; precisa do `clang`, e só quando eles mudam |

C17, `gcc`, sem gerenciador de pacotes. As fontes da v2 são listadas à mão no makefile. Código marcado para AVX2 só com escolha
ao rodar: o binário tem de abrir em qualquer x86-64. Não suba `modal`, `modal3`, `modal-asan` nem arquivos de rascunho.

## 3. Regras de código

- Nomes, comentários e mensagens em inglês. Comentário só diz o porquê.
- **Cada fato escrito uma vez.** Uma instrução, um erro, um tipo de nó: uma linha numa tabela, e o resto sai dela.
- **Toda memória tem dono e uma linha que a solta.** Nada de tabela estática que sobrevive a uma compilação sem alguém dizer.
- Nenhuma busca por função, chamada ou corpo pode percorrer uma tabela inteira. Teste com o programa quatro vezes maior.
- Um arquivo responde a uma pergunta. As leis estão em [jacquard.md](jacquard.md) §8.1.
- Recurso novo da linguagem: primeiro veja se é uma posição, um nome já declarado ou uma função da std. Senão, é com o dono.

## 4. Provar

**Vale para toda mudança:** a mesma saída, o mesmo status e o mesmo lugar do erro que a v2, e os mesmos bytes com qualquer
número de operários.

| Teste | O que compara |
|---|---|
| `make test`, `make fuzz N=200 SEED=7`, `make backends F=...` | a v2 e as suas saídas entre si |
| **`make judge`** | **o juiz da v4:** a v2 contra o seu registro, um programa por recurso, e as falhas plantadas. 10 s |
| `src/v4/tests/judge.py --as v3` | outro compilador contra o registro da v2 |
| **`make v4-test`** | a v4: `judge.py --as v4 --least N` (N programas certos, no mínimo: suba o N a cada construção nova), `small.py` e `drawn.py`, abaixo |
| `src/v4/tests/small.py` | 330 programas pequenos, uma pergunta da linguagem cada: a v4 contra a v2, até a primeira mensagem de erro |
| `src/v4/tests/drawn.py --of any`, `known`, `array` | programas sorteados: a v4 contra a v2, também sem otimizações e com três operários |
| `make study` | afirmações sobre a v2, cada uma por um programa |
| `make readme` | os programas do README, nas duas versões |
| `ast_diff.sh`, `resolve_diff.sh`, `check_diff.sh --settle` | árvore, nomes e erros, v3 contra v2 |
| `sig_diff.sh`, `sig_diff.sh --audit` | contratos |
| `run_diff.sh`, `cut_run_diff.sh` | saída, status e mensagem: pelo C e em código de máquina, com ordem sorteada |
| `deliver_diff.py ./modal3` | o executável e o programa guardado contra o `--run` |
| `kinds_diff.py`, `mistakes_diff.py` | aceitar ou recusar, cruzando formas ou pondo um erro pequeno |
| `regs_diff.py`, `copy_diff.py` | código contra o interpretador, com lixo em todo registrador a cada chamada |
| `edit_diff.py`, `keys_diff.py`, `facts_diff.py` | o processo aberto contra a compilação do zero |
| `jobs_diff.sh REF`, `names_diff.py REF`, `cut_diff.py REF`, `calls_diff.py REF` | a v3 contra um binário de antes |
| `errors_diff.py`, `circles_diff.py`, `error_names.py` | um risco de cada vez |
| `./shuttle --prove`, `fuzz.py`, `promise.py`, `known.py`, `criteria.py` | o protótipo, em `experiments/shuttle` |

Os da v3 ficam em `src/v3/tests`, e o cabeçalho de cada um diz o uso.

**O juiz** (`src/v4/tests`) guarda o que a linguagem já faz, para a v4 não perder nada:

| Arquivo | O que é |
|---|---|
| `record.jsonl` | o que a v2 respondeu de 785 programas: aceito ou não, linha do erro, saída, status, onde parou, efeitos, erros, tamanho. Só `--record` o escreve |
| `rulings.tsv` | o que está certo onde a v2 erra, ou onde as duas saídas dela discordam. Vale mais que o registro |
| `features.tsv` | 152 recursos, e como cada um se escreve. Nenhum pode ficar sem programa |
| `accepted.cases`, `refused.cases`, `programs/` | os programas que faltavam nas outras pastas |
| `judge_test.py` | nove mentiras plantadas, que o juiz tem de pegar |

Recurso novo ou defeito consertado: um programa, uma linha em `features.tsv` ou `rulings.tsv`, e `--record`. O registro muda
num commit que diz por quê.

**O que o juiz não vê:** perto de 12% das linhas do checador da v2 não são alcançadas por nenhum programa. A maior parte é do
cache, e umas 50 são recusas sem teste. Ele também não roda arm64: só confere que o arquivo é feito.

**O que aprendemos do jeito difícil:**

1. **Teto de memória em prova pesada.** Um programa com defeito imprime sem fim e já derrubou a máquina duas vezes:

   ```bash
   systemd-run --user --scope -q -p MemoryMax=3G -p MemorySwapMax=0 -- COMANDO
   ```

2. **O sorteio só acha o que sabe escrever.** Para cada forma nova, ensine o gerador.
3. **Plante uma falha** para ver se o teste enxerga.
4. **«Recusado» pode esconder uma queda.** Olhe o sinal de saída, e diga o que ficou de fora.
5. **Duas saídas do mesmo compilador erram juntas.** Só outro compilador, ou um modelo à parte, pega isso.
6. Um exemplo com tudo constante não testa o que parece: o compilador faz a conta antes.

## 5. Medir

- Tempo de processador do processo inteiro, o menor de várias rodadas **intercaladas**, com a máquina parada.
- Compare com um binário feito agora e num caminho do mesmo tamanho. O caminho sozinho já deu 6 ms em 160.
- **Menos de 8% pode ser só arrumação do código.** Não chame de ganho.
- Compare com o rival bem usado: `gcc -O2` e `-O3`, `clang -O2`. Diga o que cada um deixa de fazer.
- Sem medida, não escreva «mais rápido». Estimativa se diz estimativa.
- `make bench` mede a v2; `cut_bench.py REF`, a v3; `experiments/shuttle/rivals`, os outros compiladores.

## 6. Fechar uma etapa

1. O critério de [jacquard.md](jacquard.md) §9 foi atingido, com o número. Se não foi, diga isso.
2. O teste novo falha na versão de antes.
3. O número entra em [medidas.md](medidas.md), a decisão em [decisoes.md](decisoes.md), e o que sobrou em
   [pendencias.md](pendencias.md). **Troca-se a linha velha; não se acrescenta um capítulo.** Foi assim que `docs/` chegou a
   2,5 MB.
4. Commit só quando o dono pede. Push, nunca.
