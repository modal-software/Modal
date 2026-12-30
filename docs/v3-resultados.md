# v3: o registro das rodadas

O que cada rodada construiu, os testes que passaram e as decisões dos agentes, na ordem em que aconteceu. O estado de
hoje e o que vem a seguir estão em [v3.md](v3.md). **Rodada nova se escreve aqui, no fim.**

Este texto era a segunda metade do `v3.md`, e não foi mudado. Por isso:

- os números das seções continuam 6, 7 e 8; as citações a §3, §4 e §5 são do [v3.md](v3.md), que guardou esses números;
- cada seção vale para o seu dia. Uma frase como «ainda falta» pode já ter sido resolvida numa seção mais abaixo;
- os resultados desde 22/12/2026 estão, na maior parte, em [tear.md](tear.md) e [tear-arquitetura.md](tear-arquitetura.md).

## 6. Resultados

### X1: uma instrução escrita uma vez (2026-12-17, backend-optimizer, revisado por Claude)

Feito: `src/v3/defs/mir.def` com `const`, `move`, `add`, `load`, `br_if` e `sub`. Dele saem o
interpretador, o fold + DCE, a emissão C (`static inline` por instrução) e os stencils x86-64
(`src/v3/tools/mirgen.c` → clang → header, cópia-e-remendo em memória). `make v3-x1` roda 5
programas por 6 caminhos (cada um dos 4 consumidores, com e sem fold) e todos dão o mesmo
resultado (conferido por Claude depois do merge).

- **A métrica de §9.4.1:** acrescentar `sub` foi **1 linha** em mir.def e 0 nos consumidores.
  Na v2, `MIR_MOVE` está em 7 arquivos e 29 lugares. Meta atingida para instruções de valor e de desvio.
- **Medidas** (Ryzen 3 3200G, melhor de 5, laço de 1.000 iterações × 20.000): o interpretador custa
  ~1,9 ns por instrução; o stencil, 2,29 ns por iteração do laço, 6,2× o `gcc -O2` (0,37 ns, que
  vetoriza). A emissão por stencil custa ~0,17 µs para uma função de 9 instruções, na mesma ordem
  dos 0,45 µs por função da v2 em `reached`.
- **A tabela não perdeu velocidade, mas o stencil é de quadro simples:** cada registro virtual vive
  num slot da pilha, sem o `acc` da v2. A velocidade do código vem da alocação de registradores
  (etapa 5, X0), não da tabela.

**O que ainda não foi testado, em ordem de risco:**
1. `store` (escreve memória, sem resultado e sem desvio): deve pedir um 3º tipo na tabela e um
   molde por consumidor. É o próximo teste da tabela.
2. Imediatos de 32 bits só positivos no stencil x86-64 (o clang escolhe `R_X86_64_32S` ou `32`); um
   deslocamento negativo é recusado. A constante de 64 bits usa dois buracos (`mov; shl; or`).
3. O fold de um `br_if` sempre tomado pede `jump` e um passe de código inalcançável (E9).
4. arm64 não foi tentado.

Decisões do agente (decididas sem o dono, aceitas por Claude): r0 é o resultado e r1..rN os
argumentos; o gerador de stencils da v3 lê o ELF sozinho, sem usar o `stencilgen` da v2; `V3_SRCS`
deixa de fora `tools/`, `tests/` e o C gerado dos stencils.

### X2: store, jump e imediatos negativos (2026-12-18, backend-optimizer, revisado por Claude)

Responde os itens 1-3 de «O que ainda não foi testado» do X1. `make v3-x1`: 8 programas, 12 casos, 6
caminhos, todos iguais; ASan e UBSan limpos (conferido por Claude depois do merge).

| Instrução | mir.def | Fora de mir.def |
|---|---|---|
| `store` | 1 linha | 15 linhas, **uma vez**, para o novo tipo de linha `EFF` (sem resultado, sem desvio): mir.h 1, interp 2, fold 2, emit_c 6, mirgen 4. O próximo `EFF` custa 1 linha e 0 nos consumidores |
| `jump` | 1 linha | 0 por consumidor; fold.c +16/-3 para o passe de alcance |
| imediato negativo | 0 | stencil.c +11/-5, mirgen.c +19/-1 |

- **E9 no fold:** um `br_if` sempre tomado vira `jump`, e o código até o próximo alvo morre no mesmo
  passe. É conservador: um alvo que só código morto alcança ainda conta como alvo, e sobra um `jump`
  para a instrução seguinte (falta o peephole).
- O mirgen recusa no build um buraco de imediato que não seja `R_X86_64_32S`, para que nenhum
  imediato negativo seja aceito errado sem aviso.
- Bench (outro host, melhor de 5): interpretador 1,99 → 1,91 ns/instr; stencil 2,28 → 2,28 ns/iteração;
  a emissão por stencil passou de 17,5 para 19,2 ns/instr, provavelmente o teste de imediato por
  relocação. Não foi investigado.

Decisões do agente, aceitas por Claude: o tipo `EFF` é novo (em vez de `VAL` com destino vazio); o fold
cita `jump` pelo nome, como cita `const`. Ainda falta testar: o fold não rastreia memória (correto hoje
porque `load` nunca dobra), e o arm64.

### Etapa 1: scanner, parser e AST (2026-12-18, semantics-type-engineer, revisado por Claude)

`token.def` (palavras, operadores, precedência) e `ast.def` (nós e filhos: enum, struct, construtores,
percurso e impressor gerados). Os erros de parse viraram 109 linhas em `diag.def`, com `arquivo:linha:coluna`,
a linha da fonte e o caret. `src/v3/tests/ast_diff.sh`: **283 exemplos, 275 com a mesma árvore, 8 com a
mesma rejeição, 0 diferentes** (conferido por Claude depois do merge); 2.830 mutantes sem diferença;
ASan e UBSan limpos. Scan + parse empatam com a v2 (61 contra 62,5 ms em 6,66 MB): falta vencer.

**Decisões do agente, à espera do dono:**
- **O oráculo é a árvore logo depois do parse.** O `--ast` da v2 imprime a árvore depois do check, que a
  reescreve. O script compila uma cópia da v2 em /tmp com um gancho de 6 linhas; `src/v2` não muda.
- Um erro de parse sai com status 1, como na v2. Alguns textos foram reescritos para dizer o que
  escrever no lugar.
- O parse preguiçoso dos corpos da v2 (TOK_BODY) não veio: a v3 parseia tudo.

**Ponto aberto (Claude):** o parser em si é uma porta fiel da v2 e tem quase o mesmo tamanho (3.257 contra
3.606 linhas). O ganho de «cada fato uma vez» ficou no AST e no impressor. Encolher o parser fica para depois.

### Etapa 2: resolve com diagnósticos como dados (2026-12-18, semantics-type-engineer, revisado por Claude)

`src/v3/sema/` (scope, resolve, clause) é a porta de `sema_declare`: structs como domínio, métodos com
`self`, overloads, redeclarações, cadeias de cláusulas e o aviso de falta de cláusula que pega tudo.
São 12 linhas novas em `diag.def`, e nenhum texto de erro é montado à mão. `./modal3 --resolve`, e
`--warn` para os avisos. `src/v3/tests/resolve_diff.sh` compara com a v2 parada logo depois de
`sema_declare` por um gancho em /tmp (`src/v2` não muda). Resultado: **295 arquivos, 273 aceitos
pelas duas, 22 com a mesma rejeição, 0 diferentes**, e o mesmo com `ALL=1`, que compara todos os
relatos. ast_diff dá 0 diferentes. ASan e UBSan: 0 falhas nos 295 exemplos (conferido por Claude
depois do merge). O agente também rodou fuzz: 2.950 mutantes e 8.000 arquivos gerados, 0 diferentes.
Foram acrescentados 12 programas `examples/errors/resolve_*`: antes, só 3 exemplos chegavam a um erro
do passe de declaração.

- **Velocidade: empate, não ganho.** Em 100 mil declarações, 100 ms na v3 contra 96 ms na v2; em 90 mil
  cláusulas, 83 contra 69 ms. Por processo, a v3 parte ~0,4 ms acima de `/bin/true`, contra ~0,2 ms da
  v2. A causa ainda não foi medida (suspeita: a reserva das regiões). Isso precisa ser resolvido antes
  da etapa 7.
- **Quadrática da v2 corrigida na v3:** um struct com 100 mil métodos ligados de fora leva 3,9 s na v2
  e 62 ms na v3, porque o escopo cresce com os símbolos. A v2 tem o mesmo defeito: é uma correção
  candidata para a v2.
- **Tamanho:** 1.580 linhas contra as 1.010 de `resolve.c`. A v3 inclui os tipos de padrão (~200
  linhas que na v2 estão em check.c) e o escopo (~80 em symbol.c), mas mesmo assim não ficou menor.

**Decisões do agente, à espera do dono:**
- A ordem dos grupos de cláusulas de um mesmo nome é a do texto, não a do hash dos tipos. O primeiro
  erro passa a ser o primeiro do arquivo (§5.1).
- Sem `SymId`: só ponteiros para a arena.
- Ficam para a etapa de módulos: um alias de tipo importado usado num padrão, e o erro de `self: g`
  com `g := type.each(...)`. Hoje esses métodos são guardados sem erro.

### P1: a partida do modal3 (2026-12-18, frontend-optimizer, revisado por Claude)

A causa medida: o THP do host está em `always`, e a primeira escrita em cada região de 4 GB fazia o kernel
zerar uma página de 2 MB. Num arquivo pequeno eram 3 regiões, +6 MB de RSS e ~0,8 ms. A v2 já evitava isso
com `MADV_NOHUGEPAGE` em cx.c. Agora `region.c` reserva todas as regiões num mmap só e marca como páginas
pequenas os primeiros 2 MB de cada; o resto fica com o padrão do kernel, para que um arquivo grande ainda use
páginas de 2 MB. O makefile liga o `modal3` estático onde existe `libc.a`, como a v2.

| | /bin/true | modal3 antes | modal3 depois | v2 parada depois da declaração |
|---|---|---|---|---|
| hello `--resolve`, mínimo de 1.500 | 0,26 ms | 1,09 ms | **0,22 ms** | 0,51 ms |
| RSS hello | 2,0 MB | 8,0 MB | 2,0 MB | 2,7 MB |
| 295 exemplos, por arquivo (com fork) | ~0,53 ms | 1,69 ms | **0,55 ms** | 0,90 ms |
| 100 mil declarações | | 41–44 ms | 42–46 ms (ruído) | — |

Claude conferiu depois do merge com um oráculo próprio: resolve_diff e ast_diff dão 0 diferentes, e
x1 bate. Os «4 diferentes» do relatório vinham do oráculo compartilhado em /tmp, que o agente de
módulos tinha reconstruído com o gancho num ponto mais adiante. **Regra para os próximos briefs:** cada
agente usa um `ORACLE_DIR` próprio.

Decisões do agente, aceitas por Claude: as primeiras páginas de cada região são pequenas e o resto
segue o padrão do kernel; a ligação estática é o padrão. Risco: as regiões ocupam 20 GB contíguos de
espaço de endereço reservado, e um `ulimit -v` menor que isso derruba o compilador com status 70.

### Etapa 2b: módulos no passe de declaração (2026-12-18, semantics-type-engineer, revisado por Claude)

`src/v3/sema/module.c` (1.275 linhas): o conjunto de unidades (índice por caminho e por inode, domínios), o nome
canônico calculado num lugar só, os imports (arquivo, `pasta/mod.modal`, nome nu subindo pastas, `std`,
`target`, os namespaces do compilador), a regra de dentro e fora, a pasta interna, a configuração de
`mod.modal` e `build.modal`, e a face da std ligada por nome. São 12 linhas novas em `diag.def`. O gancho de
`resolve_diff.sh` passou para `link_modules`, depois que as unidades são carregadas e ligadas e antes dos
corpos: **296 arquivos, 262 aceitos, 34 com a mesma rejeição, 0 diferentes**, e o mesmo com `ALL=1`.
ast_diff dá 0 diferentes, e ASan e UBSan, 0 falhas (conferido por Claude depois do merge, com um oráculo
próprio). O agente fez fuzz com 3.900 árvores de imports: as únicas diferenças são um bug da v2 (abaixo).

- **Bugs da v2 achados** (candidatos a correção na v2):
  1. `import("std").sys` sozinho no topo, seguido de uma função ou cláusula, dá «'std' has no member 'sys'»;
     seguido de um struct, é aceito. `compiler_namespace` olha só os nós `import+1..+4`.
  2. Um alias de tipo importado (`num := import("./a").num`), usado em cláusulas com padrões que se
     sobrepõem, é aceito; com `num: u8` local, é rejeitado. A declaração roda antes da ligação dos imports.
     A v3 faz como a v2 (decisão do agente: detectar seria uma regra nova, do dono).
- Ficam para a etapa 3: a expansão de `type.each` e `chain_eval` dentro dos corpos.
- Risco: o oráculo usa `--eager`. Sem ele, a v2 só acha um import escrito dentro de um corpo quando checa
  esse corpo, e a v3 o acha no link. Um erro de módulo pode aparecer antes do que na v2.
- `make test` na v2: 1 FAIL («import alias», `--ast` de examples/main.modal). Já estava lá antes:
  `src/v2` e esse exemplo não mudaram desde 86e35fe.

## 7. A etapa 3 em partes (decidido por Claude, à espera do dono, 2026-12-18)

`check.c` da v2 tem 17.569 linhas em ~30 seções. O gate da tabela (`--sig` e `--audit` iguais) só pode
ser cobrado no fim: `--sig` imprime efeitos e conjuntos de erro, que saem da análise do grafo de chamadas,
e `--audit` imprime as guardas que o otimizador não provou e o que é alcançável a partir de `main`. Por isso
cada parte tem um gate intermediário: `check_diff.sh`, o mesmo molde de `resolve_diff.sh`, com a v2 parada
depois do check dos corpos. Ele compara o status e a linha do primeiro erro, e a linha de tipo do
`--sig` (sem efeitos) nos exemplos que a parte já cobre. A lista de exemplos cobertos cresce a cada parte.

| Parte | Conteúdo (seções de check.c) | Gate |
|---|---|---|
| 3a | tipos (types.c), layout, tipos das declarações, constantes (regra do Go), nomes, invocações, expressões e instruções, print | check_diff em todos os exemplos sem arms, uniões, views, literais de função e funções de tipo |
| 3b | arms, uniões (U2), cláusulas com padrões, placement (registradores, devices) | + esses exemplos |
| 3c | moves (R54), views (R69, R71), G1 (o que um corpo escreve, o garfo) | + `examples/errors/view_*`, moves, references |
| 3d | literais de função, capturas, `[.]T`, funções feitas por tipo, métodos de array | + esses exemplos |
| 3e | efeitos e conjuntos de erro, tipos de função (comptime.md §2), ordem dos corpos | `--sig` inteiro e `--audit` iguais |

**Comptime.** O desenho (§3, item 1) avalia comptime pelo interpretador gerado de `mir.def`. Isso pede que
o corpo de uma função de comptime já esteja em MIR enquanto o check roda. Decisão: na etapa 3, o check
dobra as constantes (a regra do Go). Avaliar uma chamada em comptime fica para quando a etapa 4 tiver o
lowering de um corpo para MIR: o check chama o lowering e o interpretador para aquela função. Até lá, um
exemplo que depende de comptime de chamada é contado à parte no `check_diff` («precisa de comptime»), como a
etapa 2 fez com módulos. Os cards do cache (R106) e o corpo restaurado do cache (CACHE-03) são da etapa 6.

## 8. Resultados da etapa 3

### 3a: tipos, layout, constantes, nomes, chamadas, expressões e instruções (2026-12-18, semantics-type-engineer, revisado por Claude)

`./modal3 --check`, `--sig` (só a linha de tipo) e `--classify`. Arquivos novos em `src/v3/sema`: types,
layout (x86-64 linux), decls, constant (exatas em 128 bits, com a regra do Go), check, sig e classify; ~80
linhas novas em `diag.def`. As informações de cada nó ficam numa tabela lateral (`NodeInfo`), sem mexer em
`ast.def`. `src/v3/tests/check_diff.sh` usa a v2 parada depois do check dos corpos. Resultado:
**296 arquivos: 82 cobertos (41 aceitos pelas duas, 41 com a mesma rejeição, 0 diferentes), 214 de fora
(arms 100, views/moves 69, clauses-patterns 19, fn-literals 11, type-functions 7, comptime-call 4,
placement 2, unions 2)**. resolve_diff e ast_diff dão 0 diferentes; ASan e UBSan, 0 falhas com `--check`
e `--sig` nos 296 (conferido por Claude depois do merge).

- **Classificação:** o checker marca uma construção que ainda não cobre (`ck_note_out`) e dá a ela o tipo
  `T_EXTERN`. Claude conferiu que toda marca depende da construção que aparece, nunca de um erro, então o
  gate não escolhe os próprios casos. Os nomes de algumas categorias estão errados: `panic`, `trap`,
  `load`, `typeof` e `std.sys.call` caem em «comptime-call», mas são funções embutidas ainda não portadas.
- **Ponto aberto:** em 48 exemplos de fora, a v3 rejeita o que a v2 aceita. Isso aparece como aviso,
  porque o exemplo está fora. A causa provável é um valor de tipo `T_EXTERN` chegando a uma regra coberta.
  Esse número tem que chegar a 0 até a 3e.
- Os corpos da std não são checados: a v2 descarta os inalcançáveis, e as funções genéricas da std contam
  como «type-functions».
- O layout não descarta campos que ninguém lê: na v2 isso é um fato do programa inteiro. Por isso
  `sizeof`, `alignof` e `offsetof` de um struct ficam de fora. Onde esse fato vai viver é decisão da 3d.
- Linhas: check.c tem 2.509, mais 1.100 em decls, constant e types; layout tem 113 contra 923 na v2. A
  comparação ainda não vale, porque a v3 cobre menos.
- Tempo (dois exemplos, melhor de 5): `--check` leva 1,21 ms contra 1,53 ms da v2, e 1,35 contra 1,54.

### 3b: arms, uniões, padrões de cláusula, placement (2026-12-18, semantics-type-engineer, revisado por Claude)

Arquivos novos em `src/v3/sema`: arms (1.138 linhas), unions (449), clauses_check (308), placement (128),
results (77); ~85 linhas novas em `diag.def`. A AST não é reescrita como na v2: o que a v2 faz criando nós
novos vira fatos em `NodeInfo` (`side`, `open`, `ref`). check_diff com `ALL=1`: **301 arquivos, 120
cobertos (67 aceitos, 53 com a mesma rejeição, 0 diferentes), 181 de fora (views/moves 115, fn-literals 25,
type-functions 18, error-sets 11, comptime-call 10, result-arrays 2)**. Os avisos em exemplos de fora caíram
de 48 para 22, todos de partes que ainda faltam (3c e 3d); um deles é `examples/main.modal`, o mesmo do FAIL
«import alias» da v2. resolve_diff e ast_diff dão 0 diferentes; ASan e UBSan, 0 falhas (conferido por
Claude depois do merge, junto com a 4a). O agente rodou ~4.000 mutantes; as diferenças que sobraram vêm do
parser, que continua depois de `'{' is never closed`, e do limite de ~20 erros por arquivo da v2.

- Categoria nova **error-sets** (11 exemplos): diagnósticos que dependem do grafo de chamadas
  (`sema_error_set`). Ficam para a 3e.
- Pontos abertos: `xs.(each(f))` é reconhecido como função de array da std por uma lista fixa de 10 nomes,
  e isso deve sair na 3d. O check cria nós na região do parse (`check_side_call`).
- Tempo de `--check` (processo inteiro): arm_edges 0,50 contra 1,08 ms na v2; stack_arms 0,53 contra 1,11.

### 4a: lowering para MIR, fold na construção, backend C (2026-12-18, frontend-optimizer, revisado por Claude)

`src/v3/mir/lower.c` (2.113 linhas) e `src/v3/sema/typed.{c,h}`, a interface só de leitura do check.
Também `./modal3 --run` e `--emit-c`. O alcance a partir de `main` é decidido antes do lowering (E8).
`mir.def` ganhou 33 instruções em 46 linhas; as linhas fora da tabela são fixas (emit_c +133 para o
programa inteiro). Instruções que só fazem sentido com o programa inteiro (dados, chamada, trap, escrita)
ganharam o efeito `_RT`: só o emissor C as conhece. `src/v3/tests/run_diff.sh` compara stdout e status com
`./modal --backend c --run`. Depois do merge da 3b: **40 cobertos executáveis, 18 iguais, 0 diferentes, 22
sem suporte** (construções da 3b que o lowering ainda não faz, sobrecargas escolhidas pelos tipos), e 13
programas próprios iguais. Dá o mesmo com `--no-fold`. Num fuzz de ~2.000 programas aritméticos, a única
diferença achada foi corrigida.

- **Fold na construção:** de 6% a 30% menos instruções MIR (folding: 128 → 89; quotients: 351 → 283).
- **Compilar até o C:** a v3 leva 20–25% menos que a v2 (hello: 0,36 contra 0,50 ms; structs: 0,57 contra
  0,77). O C sai maior (22 KB contra 12,5 KB), porque o runtime vai inteiro.
- **O programa gerado roda 19% mais devagar que o da v2** (fib(38) mais um laço de 1e9: 1,255 contra 1,056 s).
  Hipótese: a chamada passa os argumentos por uma área global `m_ab[64]`, e cada valor é alargado a 64 bits
  com sext/zext. Isso fere a primeira prioridade de development.md §1 e é o próximo item (4b).
- Conferido por Claude: x1 bate, todos os diffs dão 0 diferentes, e no ASan e UBSan sobrou 1 falha:
  `memcmp` de ponteiro nulo ao procurar um texto vazio nos dados, corrigida em 143258e. `data_intern`
  procura o texto byte a byte nos dados já guardados, uma busca quadrática. Fica anotado.
- `typed.c` lê o resultado do check por um global (`ck_result`). O certo é `check_set` devolver o `Ck`,
  como o resto do desenho pede (sem estado global).

**Diverge do desenho, à espera do dono:** §3, item 6, diz que «o lowering produz SSA». O agente fez de
cada variável mutável um registrador mutável e limpa os fatos do fold em cada junção, em vez de SSA com
phi. Funciona e passa nos gates, mas a alocação de registradores por região (etapa 5, X0) é mais simples
em SSA. Até o dono decidir, a 4b não muda a representação. **O dono decidiu em 2026-12-19: SSA primeiro (§5, item 5; etapa 4j).**

### 3c: slices, moves, views e G1 decididos no corpo (2026-12-18, semantics-type-engineer, revisado por Claude)

Arquivos novos em `src/v3/sema`: slices (~230 linhas), moves (~190, R54), views (~370), places (~270); ~35
linhas novas em `diag.def`. A árvore não é reescrita (os fatos ficam em `NodeInfo.body` e em `Local`), com
uma exceção: `fork_method`, que reescreve a chamada no lugar, como faz a v2. check_diff com `ALL=1`: **302
arquivos, 179 cobertos (105 aceitos, 74 com a mesma rejeição, 0 diferentes), 123 de fora (fn-literals 36,
type-functions 35, comptime-call 34, error-sets 11, views/moves 5, result-arrays 2)**. Os avisos caíram de
22 para 16, nenhum de views/moves. run_diff: 65 cobertos executáveis, 19 iguais, 0 diferentes, 46 sem suporte
(sobe porque mais programas passam a ser cobertos). resolve_diff, ast_diff e x1 sem regressão; ASan e UBSan:
0 falhas com `--check`, `--sig` e `--run` em todos os exemplos (conferido por Claude depois do merge).

- **Lacuna do gate, confirmada por Claude:** o gancho do `check_diff` fica em `link_modules`, logo antes de
  `cache_note_begin(NULL, CACHE_BODIES)`, ou seja, **antes** de `sema_errors_finish`, `sema_forks_finish`
  (G1: o que uma função escreve pelos parâmetros), `sema_views_finish` (R69 e R71 fechados sobre as
  chamadas) e `build_limits`. Os erros que só esses passes dão não são vistos por nenhum gate das partes
  3a–3c. A v3 ainda não tem esses passes (~2.500 das ~3.500 linhas das seções da v2). O ponto onde vão
  ficar está marcado em `check_set`, depois do último corpo. **Próximo item (3f):** um segundo ponto de
  parada do oráculo depois de `build_limits` (`check_diff.sh --settle`) e a porta desses quatro passes.
  Ele vem antes da 3e, porque `sema_errors_finish` é a base de error-sets.
- `[n]T buf` com comprimento conhecido só na execução (5 exemplos) continua de fora: a v2 carrega
  `std/local.modal` sob demanda, e a v3 ainda não.
- **Achado na v2, decisão do dono:** com `import("std")....*` no arquivo, a v2 aceita a chamada a qualquer
  nome que não existe (`module_wildcard_provides`). Um erro de digitação passa sem aviso. A v3 faz igual,
  para concordar com o oráculo. Isso é o «import alias» de `examples/main.modal`.
- Tempo de `--check`: view_arms 1,46 contra 1,60 ms; slices_write 1,30 contra 1,48.

### 4b: chamadas C diretas, sem estado global, lowering de cláusulas e arms (2026-12-18, frontend-optimizer, revisado por Claude)

- **O programa gerado empata com o da v2.** A causa da perda de 19% não era a área `m_ab`: passar parâmetros
  de verdade não mudou nada. Era o `cc -O1`, que só faz inline de funções marcadas `inline`. A v2 marca as
  suas e emite cada recursão direta como um par de funções. Agora a v3 faz o mesmo: funções `static inline`,
  chamadas C diretas com parâmetros, e o par para recursão. fib(38) com um laço de 1e9: **332 contra 328 ms
  na v2** (medido por Claude: C de cada um, mesmo `cc -O1`, melhor de 5). Antes eram 471 ms. Pelo agente,
  fib(38) sozinho foi de 222 para 71 ms (v2: 68).
- `check_set` devolve o `Ck`, e `typed_open` o recebe: acabou o global `ck_result`.
- `data_intern` usa uma tabela hash na arena: 20 mil prints passaram de 9,9 s para 0,08 s. Só reaproveita
  textos iguais, não mais um texto que é pedaço de outro.
- Lowering novo: a chamada é escolhida por `NodeInfo.ref` (sobrecargas pelos tipos); cláusulas com padrões,
  em que um padrão que não casa chama a próxima cláusula; chamadas finais com `musttail` (só sem quadro e
  com o mesmo protótipo); u64 comparado com número com sinal; arms como valor e como instrução; método
  chamado pelo nome do struct. Cinco programas novos em `src/v3/tests/programs`.
- Gates na árvore com 3c e 4b juntas (conferidos por Claude): run_diff **65 cobertos executáveis, 32 iguais,
  0 diferentes, 33 sem suporte** (antes da 4b eram 19 iguais); também com `--no-fold`. Os 18 programas
  próprios dão iguais. check_diff 179 cobertos com 0 diferentes; resolve_diff, ast_diff e x1 sem regressão;
  ASan e UBSan: 0 falhas com `--check` e `--run` em todos.
- Ainda sem suporte, por grupo: `&` (13), nomes que o check não resolveu (`nil`, lados e erros como padrão:
  6), slice de slice (3), print num `out` do programa (3), resultado com lado de erro (2), e outros com 1
  cada. Uniões, `nil` e `error` pedem uma decisão de representação (os lados em registrador ou na memória):
  é a 4c.
- Riscos: falta o diagnóstico «the stack is full» da v2, e um programa que estoura a pilha morre com
  segfault. `static inline` em tudo pode deixar o `cc` mais lento em programas grandes (só foi medido em
  pequenos). `arg` e `call` continuam em `mir.def`, mas o emissor C os escreve à mão: para essas duas
  instruções, a tabela deixou de ser a fonte do texto emitido. Isso abre uma exceção à regra §3 item 1.

### 3f: o gate do check vê os passes de fim (2026-12-18, semantics-type-engineer) (parcial)

`check_diff.sh --settle` pára o oráculo v2 depois de `build_limits()` (um segundo gancho, em outro binário
do mesmo `ORACLE_DIR`, `modal-settle`): compara o status e todos os relatos (`ALL=1`) com `modal3 --check`,
sem o cache. Sem `--settle` o script é o de antes, e a v3 roda com `MODAL3_STOP_BEFORE_SETTLE=1`, que pula os
passes de fim (o oráculo sem `--settle` não os faz). **Tamanho da lacuna:** 8 dos 179 cobertos diferiam
com `--settle` (todos de views: immutable_relay e sete `view_*`).

- **Feito: o grafo de chamadas e os conjuntos de erro** (`src/v3/sema/effects.c`, 648 linhas, a v2 gasta
  ~800 nas mesmas partes). O grafo é construído uma vez (`Fx` em `Ck`): cada corpo anota suas chamadas
  (o que sobe por elas: erros, pânicos, pilha que cresce), os erros que devolve e os pânicos que pode dar;
  `fx_close` faz as listas por função (ordenação por contagem) e os fechos (uma worklist sobre os chamadores;
  Tarjan para as recursões), só quando houve fatos novos; `fx_error_set` e `fx_finish` os leem, e os passes
  de forks e views vão ler o mesmo grafo. `if e` sobre o erro de uma chamada é conferido contra o conjunto
  depois do último corpo, e o aviso «sempre nil» de `n, e := f()` também (22/12: antes saía no meio, com fatos
  parciais, como na v2; ver «Perguntas ao grafo de chamadas» em `docs/tear.md`). Junto: os
  fatos de braço que a v2 guarda (um valor que o braço tira o 0: sem pânico de divisão; abaixo de hi+1: sem
  pânico de índice), os pânicos 1 a 7 do std como ids de erro, `panic.division` marca a face do std, e
  `--sig` imprime o que um módulo dá (`division(error)`). **error-sets: 11 exemplos passam a cobertos**, e
  um ainda nota a categoria quando o conjunto depende de uma função do std (corpo não checado aqui).
- **Não feito (parcial): `sema_forks_finish` e `sema_views_finish`** (~500 e ~1.100 linhas da v2, com as
  ~1.500 do corpo que as alimentam: chaves/aliases de G1, termos e cadeias de R69/R71, relays de R74).
  Para o gate fechar sem esconder diferença, a v3 os trata como fora de alcance: uma vista de memória que
  acaba com a função (ou `&` de um imutável) dada a uma chamada que pode devolvê-la ou guardá-la
  (`view_flows`: o resultado carrega vista, ou o corpo guarda um valor que não é número nem texto fora de
  seus locais, ou repassa algo a outra função) é «views/moves», e uma chamada num ramo de garfo a uma
  função com corpo é a categoria nova «fork-calls». `ck_error_late` guarda o relato que a v2 só dá no fim
  (o gêmeo «place» do erro de uma vista).
- **`build_limits`:** os limites vêm de `build.modal` (`build.domain("net").allow(...)`), chamadas de
  comptime que a v3 ainda não faz: os programas que os usam já são «comptime-call», e nenhum coberto chega
  nos diagnósticos. Nada a portar até o comptime de chamada (4).
- Resultado (`ALL=1`): **304 arquivos, 181 cobertos (106 aceitos, 75 com a mesma rejeição, 0 diferentes)**
  com `--settle`, e 178 a 181 sem (mesmos números), 123 de fora (comptime-call 31, fn-literals 32, type-functions
  32, views/moves 25, fork-calls 1, result-arrays 2). run_diff 70 cobertos executáveis, 19 iguais, 0
  diferentes; programas 13/13; resolve_diff e ast_diff 0 diferentes; x1 concorda; ASan e UBSan 0 falhas
  (`--check`, `--sig` e `--run`, todos os exemplos).

**Conferido por Claude depois do merge da 3f (sobre 3c+4b):** check_diff com `ALL=1`, sem `--settle`: 304
arquivos, 181 cobertos (108/73/0); com `--settle`: 181 cobertos (106/75/0), **0 diferentes nos dois**.
run_diff: 70 cobertos executáveis, 32 iguais, 0 diferentes, 38 sem suporte. resolve_diff e ast_diff dão 0
diferentes, x1 bate, e ASan e UBSan dão 0 falhas com `--check`, `--sig` e `--run`. **Próximo item (3f-2):**
portar `sema_views_finish` e `sema_forks_finish`, que hoje tiram da cobertura 25 exemplos de views/moves
mais os de fork-calls. O gate é `--settle`, com os `view_*` e `immutable_*` passando a ser cobertos.

### 4c: referências, slices, resultados, uniões, o `out` do programa, a pilha cheia (2026-12-18, frontend-optimizer, revisado por Claude)

Lowering de `&` e `xs[a..]` com os traps da v2; resultados de duas palavras (`T, error`, `T, nil`, no mesmo
`{v, e}` do C da v2, devolvidos por um bloco do chamador); `n, e := f()` com setjmp/longjmp, em que um panic
volta em `e` e um `e` não lido vira `panic.unhandled`; uniões como na v2 (um struct com um campo por lado e a
palavra do lado), com seus matches; o `out` do programa; parâmetros de contexto; blocos de registradores;
corpo de struct; structs vazios; e o diagnóstico «the stack is full». A decisão da chamada final passou para
o lowering (`call.b = 1`). `mir.def` ganhou 10 instruções de uma linha cada. 7 programas novos.

**Conferido por Claude depois do merge (3f + 4c):** run_diff **70 cobertos executáveis, 67 iguais, 0
diferentes, 3 sem suporte** (um fato do alvo, que é comptime, e 2 «printing a value of this type»), também com
`--no-fold`; 25/25 programas próprios. check_diff com e sem `--settle`: 181 cobertos, 0 diferentes;
resolve_diff e ast_diff dão 0 diferentes; x1 bate; ASan e UBSan, 0 falhas.

Problemas achados por Claude na junção, todos corrigidos:
1. `error_id` passou a receber o `Ck` na 3f, e a 4c o chamava sem ele. `typed_error_id` agora recebe o
   `Typed` (61fc2b4). Os pânicos da std ficam com os números 1 a 7, e os erros do programa a partir de 16.
2. **`stack_arms.modal` morria com SIGSEGV em vez de dizer «the stack is full»**, já na 4c sozinha. O quadro
   de 400 KB era reservado na entrada da função, e a proteção contra *stack clash* do gcc (ligada por padrão
   nesta distro) tocava as páginas dele antes da checagem. Agora, como a v2, o quadro grande é reservado
   depois da checagem com `alloca` (b13f265).
3. **A checagem de pilha deixava o programa gerado 10% mais lento** (362 contra 329 ms). Duas causas: a
   v3 lia o ponteiro de pilha com `__builtin_frame_address`, o que força um ponteiro de quadro; e a checagem
   ficava na entrada, então as folhas da recursão também pagavam. Agora o emissor lê o `rsp` (como a v2) e
   desce a checagem até a primeira chamada quando todo caminho até uma chamada passa por ela (a v2 faz uma
   análise mais completa, `stack_checks`). perf_fib_loop: **337 contra 323 ms na v2** (antes da checagem,
   332 contra 328). Os ~4% que faltam são o próximo ponto de velocidade do gerado.

Decisões do agente, aceitas por Claude: resultados de duas palavras devolvidos por bloco na memória (a v2
usa um struct em registrador; não foi medido em funções quentes); status 1 para um programa morto por
sinal em `--run`. União que também pode falhar (`A, B, error`) continua sem suporte; nenhum exemplo a usa.

### 3d, passo 1: literais de função e capturas (2026-12-19, semantics-type-engineer, revisado por Claude)

Um literal escrito num corpo é um Sym próprio (`SYM_F_LITERAL`, `src/v3/sema/fnlit.c`), checado onde é
escrito. Ler um local da função de fora é uma captura de um só slot. Um literal dentro de outro repassa a
captura. Atribuir ou mover um local capturado é erro. Capturar array é erro (regra da v2: número, bool,
`[]u8`, erro, referência ou struct). Também entraram: o literal com parâmetro só-padrão, que espera a primeira
chamada; o literal de uma linha sem tipo de retorno, que tira o tipo do corpo; a chamada de um local do tipo
função; e a chamada ligada a um nome (`a := f(x)`, `a()`), que guarda a chamada como a v2. São 6 diagnósticos
novos em `diag.def`.

**Conferido por Claude depois do merge sobre a 4c:**
- check_diff com e sem `--settle`: **189 cobertos** (eram 181), 0 diferentes; fn-literals fora 32 → 7.
  type-functions subiu de 32 para 41 porque exemplos que só tinham literais mostram agora o motivo seguinte.
- run_diff: 74 executáveis cobertos, 67 iguais, 0 diferentes, 7 sem suporte, sendo 4 deles `FnLit`, que o
  lowering ainda não faz. Também com `--no-fold`.
- resolve_diff e ast_diff, 0 diferentes; x1 bate; ASan e UBSan, 0 falhas.

Um falso positivo do ast_diff (`the oracle did not parse it`) veio do oráculo compartilhado em
`/tmp/modal3-oracle`, reconstruído por outro agente no meio da rodada. Rodando de novo, deu 0.

Pendente:
- Passo 2, a especialização de funções genéricas. Na v2 são cerca de 2.000 linhas de check.c e module.c. O
  agente deixou o desenho num commit de base que não foi mergeado (4376498, na branch do agente).
- Passos 3–5.
- O lowering de `FnLit`. As capturas passam como parâmetros depois dos declarados; o check deixa
  `NodeInfo.ref` e `Ck.captures` prontos.

À espera do dono: onde vive o fato «campo não lido é descartado». Na v2 é um fato do programa inteiro. A
proposta do agente é calculá-lo no fim de `check_set`, a partir do grafo de efeitos.

### 4d: lowering de literais de função e capturas (2026-12-19, frontend-optimizer, revisado por Claude)

Cada literal vira uma MirFunc própria, e só entra no programa se alguma chamada o alcança. Cada captura vira
um parâmetro depois dos declarados (um slot) e é lida pelo nome no chamador, no momento da chamada, como na
v2. Struct e `[]u8` capturados vão por cópia (`as_argument`). `x := (..): ..` só liga o nome ao literal, sem
emitir código. `mir.def` não mudou. O check ganhou o acessor `typed_capture`, só de leitura. Programa novo:
`tests/programs/captures.modal`.

**Conferido por Claude depois do merge:**
- run_diff: **74 executáveis cobertos, 70 iguais, 0 diferentes, 4 sem suporte**; também com `--no-fold`.
- 26/26 programas próprios.
- check_diff 189 cobertos, 0 diferentes; resolve_diff e ast_diff 0 diferentes; x1 bate; ASan e UBSan, 0
  falhas.
- perf_fib_loop sem mudança: o programa não tem literais.

Os 4 sem suporte:
- um fato do alvo, que é comptime;
- dois «printing a value of this type»;
- um **«an arena given back on an error»** (`examples/run/arena_errors.modal`). A v2 devolve a arena quando
  `n, e := f()` falha (`DEFINE_ROLLBACK`, `src/v2/compiler/sema/check.c:3190`), e o check da v3 ainda não
  decide isso. Para não dar saída errada, o lowering recusa a chamada de fronteira cuja função tem um
  parâmetro de contexto chamado `arena`. A recusa pelo nome é aproximada e conservadora: decidido por Claude,
  à espera do dono. Ela sai quando o check passar a decidir o rollback.

Ainda sem lowering: um literal passado como argumento, devolvido ou guardado em campo, e a chamada ligada
(`a := f(x); a()`). Nenhum exemplo coberto usa esses casos.
### 3f-2: os passes de fim de views e de forks sobre o grafo único (2026-12-19, semantics-type-engineer)

`vterms.c` (termos e cadeias de R69/R71 enquanto os corpos são checados), `views_finish.c` (as máscaras
fechadas por worklist sobre os fatos, e os erros), `forks.c` (G1: chaves, escritas e passagens por corpo,
fecho sobre as chamadas, forks, imutáveis dados a quem escreve, relays R73/R74) e `flow.h`. Tudo lê o `Fx`
de `effects.c` (uma função é um número lá); `fx_finish` chama `forks_finish` e `views_finish`. O fallback
`view_flows` e `OUT_FORK_CALLS` saíram. `ck_error` passou a contar sem imprimir depois de 20 erros (o
MAX_REPORTED da v2), que o gate vê em view_calls. Uma função sem corpo checado aqui (std) que decide um
erro faz o programa cair em «views/moves» (não se inventa um relato).
- **Fora, e por quê:** literais de função e capturas (3d); `[n]T buf` e `[N + 1]T` (classify marca todo
  comprimento que não é número; o std/local.modal é carregado pelo module.c, que não é desta parte);
  os erros de fork de dispositivo e de chamada de sistema (G1 por «efeitos de espécie»: etapa 3e).

### 3d, passo 2: funções feitas por tipo, parte 1 (2026-12-19, semantics-type-engineer)

`src/v3/sema/generic.c`. Uma função com parâmetro `T: type` que outro parâmetro ou o resultado usa como tipo, ou
com parâmetro `xs: []T` (T que não é u8: o comprimento do argumento), é feita uma vez por conjunto de tipos e
comprimentos que as chamadas dão (uma especialização: um Sym próprio, com `Sym.spec`, cópia do genérico). O
genérico nunca é checado; cada especialização é checada depois do último corpo e antes de `fx_finish`
(`specs_drain`), com `begin_unit` na unidade de origem e `Ck.spec_id` (as informações dos nós são por
(nó, especialização)). Os nomes ligados são lidos por `bound_type` em `resolve_type`; `sym_param_type` e
`fn_ret_type` ligam `Ck.binding` ao da função cujo tipo é lido. Tudo que `generic_of` não cobre (parâmetro
`function(...)`, variável de tipo da std, contexto, tipo escrito como valor, número que o corpo passa a um lugar
conhecido na compilação) continua anotado como «type-functions» como antes.

**Medido:** check_diff 189 → 199 cobertos (com e sem `--settle`), 0 diferentes; type-functions fora 41 → 21;
run_diff 67 iguais, 0 diferentes (as especializações ficam «sem suporte» no lowering: `typed_fn_is_generic` diz
sim para elas). ASan/UBSan, resolve_diff, ast_diff e x1 limpos.

O que resta em «type-functions» (21 exemplos), pelo ponto que anota: `AstTypeApply`/tipos feitos por função de tipo
(`vec(u8)`, 15), métodos de array `xs.f()` como `f(xs)` da std (variáveis de tipo `T`, `function(...)`, 8),
parâmetro `function(T): U` (fn-literals, passo 3), `type.each`. A restrição de `fnlit_expr` sobre
OUT_TYPEFNS/OUT_ARRAY_METHODS continua, pois esses ainda existem.

### 3e: efeitos de espécie, `--sig` inteiro (2026-12-19, semantics-type-engineer)

`effects.c` ganhou os efeitos de espécie no mesmo grafo (`FxFn.own`, `FxWhere`, `Fx.kfx` fechado por `close_over`
sobre as mesmas arestas): `fx_note` (imprime, dispositivo, variável de módulo, arena, chamada de sistema),
`fx_kinds`/`fx_effects`/`fx_names_of`, e `fx_reason` (a busca em largura de `effect_source` da v2). `sig.c` imprime
a espécie («both», «run time (...)», «compile time (declared in mod.modal)»), `effects:` e `errors:`, as
especializações sob o genérico (na ordem das cláusulas, como a v2 as faz) e os corpos do std (checados em silêncio só
com `--sig`, para as funções do std que a v2 lista). Os dois erros de fork da 3f-2 que faltavam
(`FORK_DEVICE_CALL`, `FORK_SYSTEM_CALL`) saem de `forks_report` lendo `fx_kinds`; programas em `examples/errors/`.
Pequenos: `panic.index` de `for x: xs` e de `xs[a..]` sobre fatia, `xs.len` de `xs: []T` é constante dentro da
especialização (`spec_bound_len`).

- **`src/v3/tests/sig_diff.sh`** compara o `--sig` inteiro (e `--audit`, com `--audit`) com a v2: 127 cobertos, 0
  diferentes. Um arquivo fica fora, **bug da v2**: `examples/run/closures.modal` imprime «through 'add'» onde o
  literal se chama `small` (`sema_effect_reason` lê o nome de um literal de um token que se foi com o corpo; o
  `pw_source` já trata isso com «a function literal»).
- **`--audit` não foi feito.** Três das suas seções vêm do MIR final depois do otimizador (guardas que ficaram,
  `MIR_WRITE` por função, chamadas que alcançam de `main`), e `lower_program` não dá a ligação função de MIR ->
  `Sym` nem as armadilhas por função. Sem isso nenhum arquivo bate (toda saída tem «system interface (write)»).
  Contrato que falta ao lowering (frontend-optimizer): por função lowered o `Sym`, as chamadas (destino, se é cauda),
  as armadilhas (texto, `sub` parte) e a contagem de escritas. As outras seções (dependências, efeitos por domínio
  com limites de build.modal, fronteiras, campos sem bytes, o que roda na compilação) pedem ainda os limites de
  domínio e o comptime.

### Conferido por Claude: 3f-2 (com a correção) e 3d passo 2 sobre a árvore integrada (2026-12-19)

O merge da 3f-2 sobre a 4c, a 3d passo 1 e a 4d deu **2 diferentes com `--settle`**: `view_literal` (R72
através de um literal) e `reference_escapes` (captura de `p`, e o define `v, e := f()`). Esses arquivos
estavam fora quando a 3f-2 rodou os gates, e a 3d passo 1 os trouxe para dentro. O agente corrigiu sobre a
árvore integrada (f8e792c): portou as capturas de literal nas views (`VwCapture`, `vw_captured`, `VwTerm.of`),
`pw_literal_end` em forks.c e `dies_bind`/`pw_bind` no define de dois resultados. **A frase da seção 3f-2
que diz que literais e capturas ficaram fora não vale mais.**

A 3d passo 2 cobre a especialização por `T: type` e por comprimento de array (`src/v3/sema/generic.c`). A
especialização é um Sym `SYM_F_SPEC` checado depois do último corpo, e o `NodeInfo` é chaveado por (nó,
spec). No merge, `vterms.c` passou a ler o tipo do parâmetro por `sym_param_type`, como os outros pontos.

Números da árvore integrada (9e61021):
- check_diff, 305 arquivos: **215 cobertos, 0 diferentes**, com e sem `--settle`.
- Fora: comptime-call 38–39, type-functions 24–26, fn-literals 12, views/moves 5–8, array-methods 6,
  result-arrays 2.
- run_diff: 86 executáveis cobertos, **74 iguais, 0 diferentes, 12 sem suporte**. São 8 especializações
  que o lowering ainda não gera, mais os 4 de antes. Também com `--no-fold`. 27/27 programas próprios.
- resolve_diff e ast_diff, 0 diferentes; x1 bate; ASan e UBSan, 0 falhas.

Decisões dos agentes, à espera do dono:
- o corte de 20 erros conta só os do check (a v2 conta também parse e resolve);
- `GEN_PARAMS = 8`: com mais parâmetros ligados, a função fica fora (a v2 não tem limite);
- um erro no corpo de um genérico sai uma vez por especialização (a v2 pode deduplicar; nenhum exemplo
  exercita isso).

### 4e: lowering de especializações (2026-12-19, frontend-optimizer)

Cada especialização alcançada (`Sym` com `SYM_F_SPEC`) vira uma MirFunc própria; o parâmetro `T: type` não é
passado (conhecido na compilação). `typed.{c,h}` ganhou `typed_enter`/`typed_leave` (põem `spec_id` e `binding`
enquanto o corpo é lido, e restauram), `typed_param_is_type` e `typed_bound` (o tipo que um nome `T` representa);
`typed_fn_is_generic` agora diz sim só para o genérico escrito. `T.size` vira constante pelo tipo ligado.
run_diff: **80 iguais, 0 diferentes, 6 sem suporte** (eram 74/12); também com `--no-fold`. Programa novo:
`tests/programs/generics.modal`. Faltam, e dependem do check: a próxima cláusula de uma especialização (o check
não faz a especialização das cláusulas seguintes: `clause_slices`, recusada) e `size_of(T: type): T.size`, onde
`T` não é usado como tipo por outro parâmetro nem pelo resultado (o check não a especializa: `generic_loop`).

**4e conferida por Claude depois do merge (2026-12-19):**
- run_diff: **86 executáveis cobertos, 80 iguais, 0 diferentes, 6 sem suporte**; também com `--no-fold`.
- 28/28 programas próprios; check_diff 215 cobertos, 0 diferentes, com e sem `--settle`.
- resolve_diff e ast_diff, 0 diferentes; x1 bate; ASan e UBSan, 0 falhas.
- perf_fib_loop: v3 340 ms contra v2 326 ms. É a mesma distância de ~4% que deixou a 4c.

Duas recusas conservadoras esperam o check:
- a cláusula seguinte de uma especialização (`clause_slices`);
- `size_of(T: type): T.size`, aceito sem especialização (`generic_loop`).

### 3d passo 3 e 4f, conferidos por Claude sobre a árvore integrada (2026-12-19)

**3d passo 3** (semantics-type-engineer):
- **Tipos feitos por função de tipo.** `pair(u8)` vira um Sym SYM_STRUCT próprio (`src/v3/sema/typefn.c`),
  com declaração sintética e os mesmos nós de membro. Não há unidade de texto nova como na v2: o `owner`
  leva o `T` dado.
- **Variáveis de tipo** (`T := import("std").T`) dos arquivos do usuário, inferidas pelo argumento.
- **Cláusulas seguintes** de uma especialização especializadas para os mesmos tipos.
- **`T: type` que a assinatura não usa** deixa a função fora, em vez de checar o corpo sem fatos.

**4f** (frontend-optimizer): `print` de um valor `error`, com `nil`, os 7 panics e os erros declarados pelo
nome simples; fora disso, `error N` (desde 23/12/2026, uma tabela do programa: tear-arquitetura.md §3). No merge, Claude tirou a duplicação dos nomes de panic (estavam em
`results.c` e em `lower.c`): agora são uma tabela, `src/v3/defs/panic.def`.

Números da árvore integrada:
- run_diff: **89 executáveis cobertos, 87 iguais, 0 diferentes, 2 sem suporte** (o fato do alvo, que é
  comptime, e a arena devolvida num erro); também com `--no-fold`. 29/29 programas próprios.
- check_diff: **218 cobertos, 0 diferentes**, com e sem `--settle`. Fora: comptime-call 39–41,
  type-functions 17–19, fn-literals 14, views/moves 5–9, array-methods 6, result-arrays 2.
- resolve_diff e ast_diff, 0 diferentes; x1 bate; ASan e UBSan, 0 falhas.

**Bug da v2, confirmado por Claude (à espera do dono).** Com `--eager`, a v2 rejeita um programa válido que
usa `vec(u32)` e `vec(u8)` juntos: dá «cannot assign u8 to u32» em `std/vec.modal:41`. Sem `--eager`, o
mesmo programa compila e roda (status 0). O corpo genérico da std é checado com o `T` do primeiro uso. O
oráculo do check_diff usa `--eager`, então structs da std feitas por função de tipo ficam fora até isso ser
decidido.

Falta:
- o `vec` da std;
- a cadeia de testes de `print(e)`, que é linear no número de erros (a v2 usa `switch` acima de 8).

### 3g: a arena devolvida num erro (2026-12-19)

`n, e := f()` em que `f` recebe o contexto `arena` devolve a arena ao estado de antes da chamada quando `e`
vem não-nil (o DEFINE_ROLLBACK da v2). A decisão é um fato do check: `results.c` anota a chamada (valor sem
referência, nenhum outro argumento referência ou str), e `effects.c` decide depois de fechar o grafo de
chamadas (nem `f` nem o que ela chama usa variável mutável de módulo, nem tem corpo desconhecido); fica em
`NodeInfo.rollback`, lido por `typed_rollback`. O lowering copia o struct da arena para um slot do quadro antes
da chamada e o restaura se `e != 0`. Saiu o stopgap «an arena given back on an error». `arena_errors` roda igual
à v2; `tests/programs/arena_rollback.modal` cobre dado-de-volta e mantido. run_diff 89 cobertos, 88 iguais, 0
diferentes, 1 unsupported.

**3g conferida por Claude depois do merge (7924cad):**
- run_diff: **89 executáveis cobertos, 88 iguais, 0 diferentes, 1 sem suporte** (o fato do alvo, que é
  comptime); também com `--no-fold`. 30/30 programas próprios.
- check_diff: 218 cobertos, 0 diferentes, com e sem `--settle`. resolve_diff e ast_diff, 0 diferentes;
  x1 bate; ASan e UBSan, 0 falhas.

Duas escolhas do agente, à espera do dono:
- um contexto `arena` passado explicitamente com outro nome não devolve a arena;
- quando várias especializações dividem o nó do define, a arena só é devolvida se todas concordam.

Com isso, tudo o que o check cobre roda igual à v2, menos o que pede comptime.

### 3d passo 4: métodos em structs feitas por função de tipo (2026-12-19)

`xs.push(v)` e `xs.(push: v)` sobre uma struct feita por função de tipo do usuário (`pair(u8)`) são a
chamada `push(&xs, v)` da função de mesmo nome **no arquivo que declara a função de tipo** (também
quando ele não é o do chamador). Se o 1º parâmetro é `*T` e o valor é um lugar (nome, campo, índice), vai
o endereço; senão, o valor.

Como: a AST fica como foi lida. A chamada, como se lê, é feita ao lado da árvore (`typefn.c`,
`stage_by_address`; `arms.c`, `stage_call`) e guardada no `NodeInfo` do nó escrito (`made`, por
especialização). O `&` dessa chamada é um nó seu, de token `TOK_SYNTH_AMP`; toda leitura de token passa
por `tok_at`. O lowering lê a chamada em `typed_made` (`callee_of`, `lower_call_fn`, `lower_match`, o
reach) e usa `tok_kind` onde lia `unit.toks[]` de um operador. Também as chamadas de estágio com função
comum (`q.(setx: 4)`) passam a ser feitas assim, e a v3 passa a aceitar o `&` automático que a v2 põe.

A **std fica fora**: as funções de tipo da std (`vec`) seguem anotadas OUT_TYPEFNS (bug da v2 com
`--eager`, acima). `typefn_function` devolve NULL para elas.

Programas: `examples/run/type_methods.modal` (cobre o check e roda igual à v2),
`src/v3/tests/programs/typefn_methods.modal`, e `examples/errors/generic_variables.modal`
(GENERIC_VARIABLE_DIFFERS e UNGIVEN; a v2 dá o mesmo relatório).

**3d passo 4 conferida por Claude depois do merge.** A primeira versão reescrevia a AST no lugar
(`push(&xs, v)`) e punha um token `&` depois do EOF, como a v2. Reprovou no gate de política (§3: fatos numa
tabela à parte). A versão refeita guarda a chamada derivada inteira em `NodeInfo.made`, por especialização, em
vez de flags. Claude aceitou essa troca: a AST fica como foi lida.

Números da árvore integrada:
- run_diff: **90 executáveis cobertos, 89 iguais, 0 diferentes, 1 sem suporte** (comptime); também com
  `--no-fold`. 31/31 programas próprios.
- check_diff (307 arquivos): **220 cobertos, 0 diferentes**, com e sem `--settle`.
- resolve_diff e ast_diff, 0 diferentes; x1 bate; ASan e UBSan, 0 falhas.

### 3i: `panic`, `trap`, `load` e `std.sys.call` conferidos (2026-12-19, parcial)

`check.c` confere os quatro como a v2 (`check_trap`, `check_load`, `check_sys_call`), com mensagens em
`diag.def` e o programa `examples/errors/builtin_calls.modal`. Os corpos da std passam a ser conferidos em
silêncio antes dos do programa (antes só com `--sig`, e depois), para que uma chamada de função da std já tenha
seus fatos (`panics.modal`). Um tipo variável da própria std (`buf: *[]B`) segue anotado `type-functions`.

Ainda falta (é do lowering/VM, não da conferência): descritores de tipo (`typeof(x).id`: `MIR_DESC` em
`lower.c`/`vm.c`), chamada ligada a um nome (`bound`), `==` entre views (`bytes_equal`), e corpos da std no
lowering do comptime (`build.domain().allow()`: `limits`).

### P2: o C gerado na velocidade da v2 (2026-12-19, backend-optimizer, conferido por Claude)

Só em `emit_c.c`, em quatro passos medidos um a um:
1. Registradores, parâmetros e retorno em `uint64_t`. Os `mir_op_*` religam `int64_t` por dentro, então
   a semântica de `mir.def` não muda. No gcc -O1, o tipo da assinatura mudava o desenrolar da recursão.
2. `if` estruturado no lugar de `br_ifz` mais rótulo, como a v2 escreve.
3. A checagem de pilha não conta tail calls (`call_is_tail`), que não fazem a pilha crescer: ela desce até
   a primeira chamada que cresce.
4. `aligned(32)` nas funções recursivas. Era o resto da distância: com `-falign-functions=32` nos dois
   lados, v2 e v3 empatam.

Medido por Claude depois do merge (perf_fib_loop, cc -O1, melhor de 15 intercalado): **v2 326 ms, v3 326
ms** (antes, 340). run_diff 89 de 90 iguais, 0 diferentes, também com `--no-fold`; `stack_arms` igual à v2;
x1 bate; ASan e UBSan, 0 falhas.

À espera do dono: o alinhamento de 32 bytes é um ajuste de layout que depende do gcc (até 31 bytes por
função recursiva). Os tempos do gerado variam até 15 ms entre execuções, então medir com melhor de 15
intercalado, não com melhor de 5.

**3e conferida por Claude depois do merge:**
- sig_diff `--sig`: **127 cobertos, 127 iguais, 0 diferentes**, e 1 bug conhecido da v2 contado à parte.
- check_diff (309 arquivos): 221 cobertos, 0 diferentes, com e sem `--settle`.
- run_diff: 89 de 90 iguais, 0 diferentes, também com `--no-fold`.
- resolve_diff e ast_diff, 0 diferentes; x1 bate; ASan e UBSan, 0 falhas.
- `--check` de closures e add: 1,6 e 1,8 ms.

O `--audit` fica para depois. Três seções dele vêm do MIR final, então o lowering precisa expor, para cada
função, o Sym, as chamadas (destino e se é cauda), as armadilhas que sobraram e as escritas. As seções de
domínio esperam `build.modal`, e as de compilação esperam o comptime.

**Possível bug da v2, à espera do dono.** `sema_effect_reason` (`src/v2/compiler/sema/check.c`, por volta da
linha 15393) lê o nome de um literal de função num token que já não existe. Em `examples/run/closures.modal`,
imprime «through 'add'» onde o literal é `small`. O `pw_source` da v2 já diz «a function literal» nesse caso.
Até o dono decidir, o arquivo fica em `KNOWN_V2_BUG` no `sig_diff.sh`.

Decisões do agente, à espera do dono:
- com `--sig`, os corpos da std são checados em silêncio para listar o que a v2 lista (`terminated`,
  `refused`);
- as especializações saem em ordem de cláusula, uma regra tirada da saída da v2.

### 3h: comptime de chamada pelo interpretador de MIR, conferido por Claude (2026-12-19)

Como o desenho pede (§3, item 1). A expressão de nível de módulo é baixada para MIR só no que alcança
(`lower_comptime`) e roda em `src/v3/mir/vm.c`, com os orçamentos `comptime_steps` e `comptime_depth`
do `build.modal`. `vm.c` usa os casos gerados de `mir.def` (`interp.c`) e escreve à mão só os `*_RT`
(chamada, dados, escrita), então não há dois interpretadores. O valor volta como fato constante
(`typed_const`). O alvo `--vm` roda um programa inteiro.

No merge, a 3h entrou em conflito com a 3d passo 4 em `lower_call_fn`; as duas mudanças foram mantidas. O gate
`--sig` da 3e deu então 14 diferentes nos arquivos que o comptime trouxe para dentro. O agente corrigiu três
coisas:
- a nota «ran while compiling, for a value…» no `--sig`;
- a saída de compilação, que passa a vir antes do contrato, como na v2;
- o `trap` do `assert` da std, que passa a registrar o panic.

Números da árvore integrada:
- check_diff (309 arquivos): **248 cobertos** (eram 221), 0 diferentes, com e sem `--settle`. Fora: type-functions
  17–19, comptime-call 13–15, fn-literals 14, views/moves 5–9, array-methods 6, result-arrays 2.
- sig_diff `--sig`: **144 cobertos, 144 iguais**, mais 1 bug conhecido da v2.
- run_diff: **107 executáveis cobertos, 103 iguais, 0 diferentes, 4 sem suporte**: `assert` em tempo de
  execução (2), um estágio que repassa o valor (1) e `==` entre views (1). Também com `--no-fold`. 31/31
  programas próprios.
- resolve_diff e ast_diff, 0 diferentes; x1 bate; ASan e UBSan, 0 falhas. perf_fib_loop: v2 321 ms, v3 320 ms.

Decisões do agente, à espera do dono:
- o comptime roda depois dos corpos checados, e não sob demanda durante o check;
- `assert` é intrínseco do lowering no modo comptime;
- o que o lowering não cobre conta como fora, e não como erro;
- a nota «ran while compiling» marca toda função alcançável pelo lowering da avaliação; a v2 marca só as que a
  execução chama.

Ainda falta:
- descritores de tipo (`typeof(x).id`);
- os builtins `panic`/`trap`/`load`/`std.sys.call`;
- corpos da std sob demanda (`build.domain()`);
- as notas DONE, BUDGET e REFUSED do fold de chamadas com argumentos conhecidos.

### 4g: o que restava sem suporte no lowering, conferido por Claude (2026-12-19)

- `assert` no corpo, em tempo de execução. A mensagem e o status são os da v2.
- `==`/`!=` entre views ou arrays, por comprimento e bytes. O braço de match por nome com sujeito view
  comparava endereços; agora compara bytes.
- Estágio com braço `_` sem guarda: o código que nunca roda não é mais recusado.
`mir.def` não mudou. Três programas novos.

**Marco: todo programa executável que o check cobre roda igual à v2.**
- run_diff: **108 executáveis cobertos, 108 iguais, 0 diferentes, 0 sem suporte**; também com `--no-fold`.
  34/34 programas próprios.
- check_diff (309 arquivos): 249 cobertos, 0 diferentes, com e sem `--settle`.
- sig_diff: 145/145 iguais. x1 bate; ASan e UBSan, 0 falhas. perf_fib_loop: v2 325 ms, v3 325 ms.

Decisão do agente, à espera do dono: o `assert` da std é intrínseco do lowering em qualquer modo, não só no
comptime (registrado na 3h). Isso evita a chamada com o contexto `site`. A comparação de views é byte a byte,
sem palavras; fica como otimização futura.

**3i conferida por Claude depois do merge:**
- check_diff (310 arquivos): **254 cobertos, 0 diferentes**, com e sem `--settle`. Fora: type-functions 27,
  comptime-call 9, fn-literals 7, array-methods 6, views/moves 5, result-arrays 2.
- sig_diff: 148/148 iguais.
- run_diff: 111 executáveis cobertos, **108 iguais, 0 diferentes, 3 sem suporte**. Os 3 são arquivos recém-cobertos.
- resolve_diff e ast_diff, 0 diferentes; x1 bate; ASan e UBSan, 0 falhas.

**Regressão de tempo do compilador.** Medida por Claude com `--check`, melhor de 5: closures foi de 1,26 ms
para 1,57 ms, e a v2 leva 1,41 ms; add foi de 1,75 ms para 1,90 ms, e a v2 leva 1,88 ms. A causa é que a 3i
confere todos os corpos da std em toda compilação, e não só com `--sig`. A correção, conferir só os corpos da
std que o programa alcança, foi despachada logo em seguida.

### 4h: `--audit` (2026-12-19, diagnostics-tooling-engineer) — parcial

`modal3 --audit FILE` imprime o relatório de `./modal --audit` (nove seções). `src/v3/sema/audit.c` lê o MIR final
de cada função depois do otimizador e os fatos do check. O contrato que o lowering dá é um campo:
`LowerStats.syms` (o `Sym` de cada função do programa; `lower_program` já tinha a lista, só não a devolvia). Daí vêm
as chamadas (`call`/`callg`, e se são de cauda por `mir_call_is_tail`, a regra do emissor de C), as armadilhas que
sobraram (`trap`, com o texto de `msgs`) e as escritas (`wr_*`). Nenhuma instrução nova; em `lower.c` só o vetor
`syms`. As funções saem na ordem em que seus corpos terminam de ser checados (`Ck.done`), que é a ordem em que a v2
as entrega ao backend.

Do check vêm: dependências entre domínios (`ModuleSet.uses`, anotado só com `--audit`, em `ck_note_use` e `may_see`),
efeitos que cada domínio traz (as arestas de `effects.c`), limites (sem `build.modal` com limites, os arquivos com
limite estão fora por `comptime-call`: sai sempre «(no limit)»), fronteiras `n, e := f()` (`fx_boundary`) e o que o
compilador rodou (`ct_ran_same`). Com `--audit` os corpos da std são checados em silêncio (`check_set(..., 2)`), como
a v2 faz (`!opt.audit` desliga a poda).

`sig_diff.sh --audit` compara seção por seção e classifica o arquivo:
- **same**: as nove iguais (33 de 108 cobertos);
- **different** (falha o gate): dependências, efeitos por domínio ou fronteiras diferem: **0**;
- **optimizer** (72): só diferem seções feitas do MIR final (não alcançadas, só na compilação, guardas, escritas,
  recursão). A v2 inline, dobra chamadas de argumentos conhecidos (`twice(21)` vira constante) e desenrola laços antes
  de contar; o lowering da v3 ainda não faz isso (é o que a 3h lista como falta: notas DONE, BUDGET e REFUSED). Uma
  mensagem `can stop` de v3 a mais é uma guarda que a v2 provou desnecessária (índice de laço, erro que é sempre nil);
- **field-use** (3): só difere «fields with no bytes»: a v2 tira o campo que ninguém lê pelos tokens do programa
  (`layout_field_use`, `sema/layout.c`); a v3 guarda todos os campos. Portar isso é a `scan_facts` inteira.
Por seção, em 108 cobertos: escritas 53 iguais, guardas 83, recursão 97, não alcançadas 105, só na compilação 106, campos 89; as outras três, todas. A contagem de escritas junta o texto fixo como a v2 (literal, espaços, newline e constantes são uma escrita só; uma string que não se conhece não conta).

**4h conferida por Claude depois do merge (sobre a 3i e a P3):**
- sig_diff `--audit`: 111 cobertos, **33 iguais, 0 diferentes**.
  - Os 78 restantes: 72 «optimizer», em que a v3 ainda não faz inline nem dobra chamadas; 3 «field-use»; 3
    «unsupported by the lowering».
  - A terceira categoria é de Claude: os 3 programas que o lowering ainda recusa não têm MIR para o audit e
    saíam como diferentes.
- sig_diff `--sig` 148/148; check_diff 254 cobertos, 0 diferentes; run_diff 108 iguais, 0 diferentes.
- resolve_diff e ast_diff, 0 diferentes; x1 bate; ASan e UBSan com `--audit` incluído, 0 falhas.

O merge com a 3i e a P3 não precisou de ajuste: com `--audit` (`check_set(..., 2)`), toda a std é conferida,
como no `--sig`.

Custo no caminho normal, medido por Claude com melhor de 200 intercalado: o `--check` ficou ~40–50 µs mais lento
(closures 1,25 → 1,31 ms; john 1,47 → 1,52 ms). Claude passou a gravar `Ck.done` só com `--audit`. O resto
não foi localizado e fica anotado.

Por que o `--audit` não bate inteiro: a v2 dobra e faz inline antes de contar. Falta à v3:
- dobrar chamadas puras com argumentos constantes;
- inline de funções pequenas;
- provar que um erro é sempre nil, sem a guarda `panic.unhandled`;
- tirar guardas de índice pelos limites do laço (`loop_math`: 30 guardas contra 10);
- a armadilha «gets an error from a call, and nothing here handles it»;
- reconhecer alguns casos como recursão de cauda (`arm_return`, `matching`, `pipes`).

### 4i: os 3 sem suporte, descritores de tipo e corpos da std no comptime (2026-12-19, frontend-optimizer)

Só `lower.c`, mais uma linha em `types.c` e três instruções novas em `mir.def`.

- `panic(...)`/`trap(...)` com texto literal: o texto vira uma parada do tipo 6 (`panic.raised`), que o
  contorno `n, e := f()` recebe como erro. Com partes que só a execução conhece (um `site`, uma string que o
  chamador deu), a nova `MIR_trap_str` leva os pares (endereço, tamanho) em `arg`, como a chamada leva os
  argumentos, e o texto é `msgs[K]`, par 1, `msgs[K+1]`, par 2, ... `msgs[K+n]`.
- O contexto `site` (`site: site`) é preenchido pelo lowering com `caminho:linha:col: f(args)`, o mesmo texto de
  `sema_site_text` da v2; se o chamador já tem um `site`, passa o dele.
- `std.sys.call`: `MIR_sys` (a chamada de sistema; sete `arg`, o número primeiro; a saída pendente sai antes).
  O interpretador do compilador para (`MVM_UNKNOWN`): não há sistema para chamar em compilação.
- `xs.len = n` e `xs.at = p` onde `xs` é uma struct cujo corpo é uma fatia (`*[..]T`): uma palavra da fatia.
- `typeof(x)`: `.id`, `.size`, `.align` e `.fields` de um tipo conhecido são constantes; `typeof(x)` como valor é o
  descritor em memória do frame (cinco palavras e um par (deslocamento, descritor) por campo, o que `std.type` e
  `member` pedem; os tipos que os campos alcançam vão no mesmo bloco, com ciclos). O `id` é o próprio `TypeId`
  internado: um número por tipo nesta compilação, estável nela e só nela (`type_find` em `types.c` é a consulta
  sem criar). `*any`: o par (endereço, descritor) no frame de quem converte; `typeof(a)` lê a segunda palavra;
  `point(a)` compara o `id` e para com `panic.anytype` (tipo 4).
- Os corpos da std que o lowering do comptime alcança são baixados (a recusa «its body is not checked here» saiu).
  Resultado: `trap` com `site` e `effect` e `build.domain().allow()` rodam. Mesmo assim `limits/*` e
  `errors/limit/*` ficam fora da conferência (`comptime-call`): o limite precisa do que a v2 faz em
  `module.c:2458` (os módulos do domínio listados no contrato, os erros no limite), que ainda não foi portado.
  A conferência deixa de rodar um valor do tipo `limit` da std.
- Fora: `field(T, v, i): T.at(i).of` e `load(T.at(i).of, ...)`. O tipo de retorno é uma expressão de tipo
  (`AST_TypeExpr`) que depende de `i`: pede especializações por valor e um comptime que devolve um tipo (3d).

**4i conferida por Claude depois do merge:**
- run_diff: **113 executáveis cobertos, 113 iguais, 0 diferentes, 0 sem suporte**, também com `--no-fold`.
  39/39 programas próprios.
- check_diff (310 arquivos): **256 cobertos, 0 diferentes**, com e sem `--settle`.
  - Fora: type-functions 27, comptime-call 7, fn-literals 7, array-methods 6, views/moves 5, result-arrays 2.
- sig_diff: `--sig` 150/150; `--audit` 33 iguais, 0 diferentes (77 optimizer, 3 field-use).
- resolve_diff e ast_diff, 0 diferentes; x1 bate; ASan e UBSan com os quatro modos, 0 falhas.

Decisões do agente, à espera do dono:
- o `id` de `typeof` é o `TypeId` da v3, e não a ordem de uso como na v2 (as comparações batem; imprimir um
  id não);
- os descritores são montados no quadro a cada uso;
- valores do tipo `limit` da std ficam fora até se portarem os limites de domínio (`module.c:2458+` da v2).

O que ainda separa a cobertura do check de 100%, com o seu dono:
- **type-functions (27)**: o `vec` da std (bug da v2 com `--eager`, à espera do dono) e `T.at(i).of`
  (especialização por valor);
- **comptime-call (7)**: limites de domínio, chamada ligada a nome, literal de struct de outro tipo;
- **fn-literals (7)**, **array-methods (6)**, **views/moves (5)**: `[n]T` em tempo de execução
  (`std/local.modal`), métodos de array da std;
- **result-arrays (2)**.

### 3j: `[n]T` em tempo de execução, `[.]T` e o erro de método de array cru (2026-12-19, semantics-type-engineer)

- **`[n]T buf` e `[N + 1]T`.** `classify` deixou de marcar todo comprimento que não é número: a v3 diz o que é
  constante (`length_value`) e o que é de execução (`check_runtime_array`, que já existia, agora pronta para
  o caso aceito). O `std/local.modal` é carregado sob demanda por `module_std_file(ms, "local")` (module.c, a
  única mudança lá): a unidade é ligada e seus caminhos de módulo conferidos, e `check_set` declara e checa
  os corpos das unidades que chegam depois (`late_units`, em voz alta como a v2: o aviso de
  `std/local.modal:15` aparece), antes de `specs_drain` e de `fx_finish`. A função que declara o array ganha as
  arestas de `local_take`/`local_give` no grafo de efeitos. Os módulos do std que `late_units` checa não
  contam em `c->out`. `constant.c` ganhou o `if` de valores (`if target.arch { "arm64": 222, _: 9 }`,
  `exact_value` sobre `AST_Match` com assunto numérico ou texto de constante), que `std/local.modal` usa e
  a v2 já tinha; sem ele a v3 dava «too large for any integer type».
- **`[.]T`** (`src/v3/sema/resarr.c`): o comprimento é o array que o corpo devolve (local `[N]T nome`, parâmetro
  array, chamada com resultado array; uma chamada de si mesma não dá nada). Três erros novos em `diag.def`
  (`RESULT_ARRAY_TYPE`, `RESULT_ARRAY_LENGTH`, `RESULT_ARRAY_PLACE`), todos em `examples/errors/result_length.modal`.
  `sig.c` imprime `[.]T` como a v2: a v2 mostra ali o primeiro token do arquivo (`[print]u32`), e o `--ast` da v3
  já imitava isso.
- **`xs.each(...)` em array cru**: erro `ARRAY_RAW_METHOD` (`examples/errors/raw_array_method.modal`). A lista fixa
  de nomes da std saiu de `arms.c`: `std_stage_function` procura o nome em `std/array.modal` ou `std/bytes.modal`
  (carregados por `module_std_file`).
- **Fora (array-methods, 5):** `xs.(each(f))`, `xs.(map(f))`, `xs.(fold(...))` etc. chamam funções genéricas da std
  (`T`, `U`, `A` variáveis de tipo da std, `f: function(T): U` dado como literal, `[xs.len]U` no resultado) que a
  `generic.c` não especializa (parâmetro `function(...)` dado a uma função feita por tipo). `select_by_literals` (o
  `each` ou o `each_at` pelo número de parâmetros do literal) faz parte disso.

check_diff: 256 → 263 cobertos, 0 diferentes, com e sem `--settle` (fora: array-methods 5, comptime-call 7,
fn-literals 7, type-functions 28). sig_diff `--sig` 154/154, `--audit` 35 iguais, 0 diferentes; resolve_diff,
ast_diff e run_diff (117 cobertos, 116 iguais, 1 sem suporte: `[n]T` no lowering) sem diferença; x1 bate; ASan e
UBSan com `--check` e `--sig`, 0 falhas.

### 3k e 3j, conferidas por Claude depois do merge (2026-12-19)

**3k** (limites de domínio do `build.modal`):
- o limite é calculado pelo lowering e lido por `ct_limit`; `limits_finish` dá os erros no limite, com as
  mensagens e posições da v2;
- o contrato do domínio lista `module X` e mostra só `effects:`, como a v2;
- o `--audit` mostra `(limit: …)`.

**3j**:
- `[n]T` em tempo de execução, com `std/local.modal` carregada sob demanda (`module_std_file`);
- `[.]T` (`sema/resarr.c`);
- o erro de método em array cru;
- os nomes de estágio da std passam a vir de `std/array.modal` e `std/bytes.modal`, não de uma lista fixa.

Números da árvore integrada:
- check_diff (310 arquivos): **267 cobertos, 0 diferentes**, com e sem `--settle`. Fora: type-functions 28,
  fn-literals 7, array-methods 5, comptime-call 3.
- sig_diff: `--sig` 157/157; `--audit` 35 iguais, 0 diferentes (79 optimizer, 3 field-use, 1 sem suporte do
  lowering).
- run_diff: **118 executáveis cobertos, 117 iguais, 0 diferentes, 1 sem suporte**: `run/runtime_arrays`, cujo
  lowering precisa de `local_take`/`local_give` e de `*[..]T`. Também com `--no-fold`.
- resolve_diff e ast_diff, 0 diferentes; x1 bate; ASan e UBSan com os quatro modos, 0 falhas.

Tempo do `--check`: Claude mediu com `date` no shell e viu um aumento de ~5% com a 3j. A P4 mostrou que era
ruído do método, que inclui o custo do shell em cada execução. Medida por processo com `bestof`:
- closures: 345 µs antes da P3, 349 µs agora;
- john: 600 µs antes da P3, 530 µs agora.
Nenhuma fase cresceu (ver P4).

**P4** (cronômetro por fase, `MODAL3_PTIME=1`, sem custo medido quando desligado):
- closures: as fases somam 143 µs de ~340 µs; o resto é o custo de criar o processo (`/bin/true` leva
  266 µs nesta máquina);
- john: `link` (carregar e analisar a std) leva 194 de 315 µs, então é aí que ainda há trabalho;
- tentativas sem ganho acima do ruído, descartadas: região lazy, `readlink` no lugar de `realpath`,
  `MADV_POPULATE_*`;
- decidido por Claude, à espera do dono: o cronômetro fica no código.

Decisões do agente, à espera do dono:
- as unidades carregadas durante a checagem são checadas em voz alta, como na v2;
- o `--sig` imita o `[print]u32` da v2 para `[.]u32`. É um bug de exibição da v2: quando ela for corrigida,
  `ast/print.c` e `sema/sig.c` mudam juntos.

Fica: os 5 arquivos de array-methods precisam especializar uma função que recebe outra função como parâmetro
(`function(T): U`), com as variáveis de tipo da std.

### 3l: as funções de estágio de `std/array.modal` e `std/bytes.modal` (2026-12-19, semantics-type-engineer)

`generic.c`, `arms.c`, `check.c` (só `src/v3/sema`). Os 5 arquivos de array-methods (`array_methods`, `array_stages`,
`bytes_slices`, `byte_stages`, `stage_calls`) entram na checagem, com as mesmas respostas e mensagens da v2.

- **Parâmetro `f: function(T): U`** de uma função da std (`GenericInfo.nfn`, `fparam`, `findex`): a função é feita
  uma vez por função dada (`Spec.fns`, parte da chave de `spec_made`). Só as funções da std que têm um parâmetro
  de função são feitas assim (as outras variáveis de tipo da std, como `file.read`, ficam fora como antes); as do
  usuário seguem fora (fn-literals). `function_argument` (como a `function_argument_into` da v2) tipa os
  parâmetros do literal pela assinatura (`NodeInfo.type`, `v: v * 2` com T conhecido), dá os nomes ligados
  (`U`, pelo resultado) e confere parâmetros, quantidade e resultado; cinco erros novos em `diag.def`
  (`GENERIC_FUNCTION_*`), em `examples/errors/stage_function_given.modal` e `type_vars.modal`.
- **Tipo do parâmetro** na especialização: `param_type` dá `T_FUNC` da função dada (`spec_function_param`);
  o literal guarda onde o corpo foi escrito (`Sym.home_spec`), e `sym_param_type`/`fn_ret_type` leem o que ele
  sabe lá (as informações dos nós são por (nó, especialização)).
- **`[xs.len]U`** no resultado: `spec_bound_len` lê o comprimento também na assinatura, pela ligação da chamada.
- **`select_by_literals`** (`check.c`): `each` ou `each_at` pelo número de parâmetros do literal, como a v2.
- **Estágios** `xs.(each(f))`, `xs.(find: f)`: a chamada feita ao lado da árvore (`NodeInfo.made`), os argumentos
  escritos compartilhados; `.(nil: 0)` depois dela pega o `nil` do `find` (a chamada vira o assunto do match).
  O arquivo (`array` ou `bytes`) vem do tipo do valor, então só o necessário é carregado.
- **`fx_tail_jumps`**: uma chamada que leva captura (a própria função, ou uma função dada com captura) não é salto
  (`fn_takes_captures`), como a `takes_captures` da v2: `panic.stack` no cartão.
- Sem mexer em `mir/`. O lowering recusa (sem suporte, nunca diferença) as especializações com função dada: ele
  precisa do tipo de parâmetro `function` ligado à função dada (`Spec.fns`) e do resultado `[N]U`.

**3l conferida por Claude depois do merge (2026-12-19).** Números na árvore integrada, com oráculos refeitos
(311 arquivos):
- check_diff: **278 cobertos, 0 diferentes**, com e sem `--settle`. Fora: type-functions 22, fn-literals 5,
  comptime-call 4, type.each 2.
- sig_diff: `--sig` 166/166; `--audit` 35 iguais, 0 diferentes (79 optimizer, 3 field-use, 10 sem suporte
  do lowering).
- run_diff: 127 executáveis cobertos, 117 iguais, **0 diferentes**, 10 sem suporte. Os 9 novos são «a
  parameter type this stage does not cover», função dada a uma função da std. Também com `--no-fold`.
- resolve_diff e ast_diff, 0 diferentes; x1 bate; ASan e UBSan com os quatro modos, 0 falhas.

Os 10 sem suporte são trabalho do lowering, que espera a 4j (SSA) para não haver dois agentes em `lower.c`:
- parâmetro `function` ligado a `Spec.fns`, com as capturas do literal;
- resultado `[N]U`;
- `[n]T` com `local_take`/`local_give`.

À espera do dono:
- só as funções da std são especializadas por uma função dada;
- as variáveis de tipo da std valem só para a função que tem parâmetro de função;
- a contagem de «takes N parameters» copia um bug da v2 (`examples/errors/stage_function_given.modal`,
  linha 8). Corrigir muda as duas juntas.

**3m conferida por Claude depois do merge (2026-12-19).** A 3m trouxe:
- funções do usuário que recebem `function(...)`, feitas uma vez por função dada, como as da std;
- structs de `type.each`: o símbolo do binding vira a struct (`each_expand` em `module.c`), sem reescrever a AST.

Números na árvore integrada (314 arquivos):
- check_diff: **288 cobertos, 0 diferentes**, com e sem `--settle`. Fora: type-functions 22, comptime-call 4.
- sig_diff: `--sig` 171/171; `--audit` 35 iguais, 0 diferentes (80 optimizer, 4 field-use, 13 sem suporte).
- run_diff: 133 executáveis cobertos, 119 iguais, **0 diferentes**, 14 sem suporte. São 13 de «parâmetro
  function» e 1 de `[n]T`.
- resolve_diff e ast_diff, 0 diferentes; x1 bate; ASan e UBSan com os quatro modos, 0 falhas.

**Segundo bug de exibição da v2**, conferido por Claude: `examples/run/captures.modal`. No `--sig`, a v2 dá a um
literal passado para um genérico o nome de um token errado (`function )`, `function u64`). Ele entrou em
`KNOWN_V2_BUG` do sig_diff, ao lado de closures.modal. O caso mínimo está em `/tmp/modal3-check-3m/t2.modal`.
Espera o dono: corrigir a v2?

Os 4 de comptime-call são do lowering e esperam a 4j:
- `fork_message/main`, `run/bound`, `run/fold_kinds`, `run/fork_failures`;
- as causas são um literal de struct de outro tipo, uma chamada ligada a um nome e uma chamada a algo que
  não é função do programa.

`field_index` e `fields_each` esperam especialização por valor e `T.at(i).of`.

Decisões do agente, à espera do dono:
- a struct de `type.each` é o próprio Sym do binding convertido no lugar;
- um binding `type.each` bem formado nunca é checado como valor, para não dar erros em cascata, como na v2.

**3n conferida por Claude depois do merge (2026-12-19).** A 3n trouxe:
- variáveis de tipo da std feitas uma vez por tipo, e `vec(u8)` da std;
- `T: type` usado só pelo corpo é um valor (descritor);
- lados de uniões de resultado pelo tipo resolvido;
- `union_field` pelo decl;
- valor dado a uma união só move se o lado possui memória;
- R73 em `vw_dst`;
- `ASSERT_FALSE_CALL`.

Números na árvore integrada (314 arquivos):
- check_diff: **301 cobertos, 0 diferentes**, com e sem `--settle`. Fora: type-functions 8, comptime-call 5.
- sig_diff: `--sig` 177/177; `--audit` 37 iguais, 0 diferentes (81 optimizer, 4 field-use, 16 sem suporte).
- run_diff: 139 executáveis cobertos, 122 iguais, **0 diferentes**, 17 sem suporte, também com `--no-fold`.
- resolve_diff e ast_diff, 0 diferentes; x1 bate; ASan e UBSan com os quatro modos, 0 falhas.
- perf_fib_loop: v2 320 ms, v3 320 ms.

**Segundo caso do bug da v2 com `--eager`**, reproduzido por Claude em
`/tmp/claude-1000/s/844124847983/scratchpad/u2.modal`. A função é
`either(v: T, k: u64): T, text`, feita para `i32` e para `bool`. Com `--eager`, a v2 recusa: «'result' is T or
text, and this value is T, text». Sem `--eager`, aceita. É a mesma família do `vec.modal:41`.

Por causa disso, 6 arquivos ficam fora: assign_place, type_first_apply, vec_calls, vec, vec_moves e
union_results. Os dois pontos marcados «v2 (--eager, the oracle)» em `generic.c` e `unions.c` os mantêm
fora. Se a v2 for corrigida, basta apagá-los. Espera o dono.

Os outros 7 fora:
- field_index e fields_each: especialização por valor e `T.at(i).of` avaliados no comptime;
- types e os 4 de comptime-call: lowering.

Todos os 17 sem suporte são do lowering, que espera a 4j (SSA):
- parâmetro `function`;
- nome de tipo dado a um parâmetro `type`;
- `[n]T`;
- `const` de módulo com valor de tipo;
- chamada ligada a um nome.

Decisões do agente, à espera do dono:
- exceções conservadoras em OUT_TYPEFNS, em vez de usar `KNOWN_V2_BUG` no check_diff;
- `MODAL3_OUT_WHY` fica no código.

### 4j: o lowering em SSA (2026-12-19, frontend-optimizer)

`src/v3/mir/*`, `defs/mir.def`, `tests/*` e este arquivo; nada em `sema/`. §5, item 5, como o dono decidiu:
Braun et al. (2013) durante o lowering, sem árvore de dominância, com blocos selados e remoção de phi trivial.

**O que mudou**
- **`mir.def`**: a linha `phi` (VAL, `NONE_RT`). Fica fora do interpretador, do vm, dos stencils (`stencils_v3.c`
  não muda) e da emissão C (`emit_c.c` só não escreve a função `mir_op_phi`). Os operandos moram em
  `MirFunc.phi_ops`: em `k` da instrução, `[n, pc, reg, pc, reg, ...]`, um par por salto ou ramo (o `pc` dele) que
  leva uma aresta ao bloco do phi. `MirFunc.ssa` diz que o código está em SSA.
- **`ssa.c`, `mir_ssa_exit`**: cada grupo de phis vira cópias paralelas (o ciclo `a, b = b, a` usa um registrador
  a mais). A aresta de um `jump` leva as cópias antes dele; a aresta de um ramo é crítica, então as cópias ficam
  num bloco próprio posto logo antes do alvo, e o ramo vai para lá. Quando o valor copiado tem uma só leitura e a
  instrução que o escreveu está no mesmo bloco, ela escreve o registrador do phi (nenhuma cópia). Uma chamada fica
  de fora: a tail call do `emit_c.c` é `call d` e `move 0, d`. Depois: saltos e ramos para a instrução seguinte
  saem, o `move 0, s` do resultado vira o registrador `s` ser r0 (`result_into_r0`), e `mir_regs_compact`
  renumera. Interpretador, vm, emissão C e stencils não mudam.
- **`lower.c`**: blocos (onde começam, arestas de entrada, selados ou não), `read_var`/`write_var` por bloco,
  phis com remoção de trivial. O `emit` traduz: um operando que é variável é lido no bloco atual (`use`), uma
  escrita num registrador que já foi escrito vira um registrador novo (`def`). Então os ~100 pontos do lowering
  que escrevem `res`, `out`, `i`, `idx` não mudaram, e um registrador escrito uma segunda vez sem `reg_mut` vira
  variável sozinho. `assign` não gera código (a variável passa a ser o registrador de `src`). Cada ramo
  condicional abre um bloco; `place` abre um bloco se algum salto chega, e o caminho de cima entra por um `jump`
  explícito (`ssa.c` o tira se for o seguinte). Cabeça de laço fica aberta até `seal_label` (`lower_for`, a
  comparação de views). Um salto para trás a um rótulo que não está aberto dá «unsupported» em vez de código errado.
  O `mut` de `RegInfo` e a limpeza de fatos em `place_as` saíram.
- **Fatos através das junções**: os fatos são do registrador SSA (`known`/`val`). Um phi cujos operandos têm todos a
  mesma constante é constante (`phi_trivial`), e um phi trivial é o valor. É o que R100 pede de
  `loop_constants`: a constante que ninguém escreve no laço fica conhecida nele.
- **`fold.c`, `mir_fold` e `mir_dce` com `f->ssa`**, antes da saída: o que se sabe de um registrador vale em todo
  lugar e nada se limpa num alvo; um phi de um valor é o valor, um `move` é cópia (os leitores leem a origem);
  um ramo que nunca é tomado sai com os operandos que ele dava aos phis (`mir_compact` os segue); o DCE marca
  desde as instruções com efeito e o resultado, então um ciclo de phis não se segura lendo a si mesmo.
  As rodadas do fold só se repetem se algo pode mudar o que uma instrução anterior viu (ramo apagado, ou um fato
  novo depois de um phi lido por aresta de volta).
- **r0 fica fora do SSA** (decidido por mim, ver abaixo): é escrito onde a função retorna, uma vez por retorno.
  Assim `call d; move 0, d; jump fim` continua sendo o que o `emit_c.c` reconhece como tail call, e `deep_tail`
  (um milhão de voltas em uma pilha) passa, com e sem `--no-fold`.
- **Teste em `mir_x1`**: três programas escritos com phi (losango, laço com saída por ramo, troca de dois valores
  num laço) passam pela saída e dão o mesmo resultado no interpretador, no C emitido e nos stencils, com o
  tamanho que a passagem promete. `src/v3/tests/programs/ssa_joins.modal` (40ª): junções, trocas, anel de três,
  Fibonacci, laços aninhados, retorno antecipado, parâmetro escrito; igual à v2.

**Evidência** (host: esta máquina; binário base = `3ed259c`, novo = o da 4j)
- Instruções MIR de `--emit-c --stats`, 169 arquivos (examples e `tests/programs`, sem `slow_ct`):
  **32.970 antes, 32.070 depois** (−2,7%). 141 arquivos ficam menores, 23 iguais, 5 maiores. Com
  `--no-fold`: 36.194 e 34.963; só a construção (`--build-fold`): 34.950 e 33.681; só o fim (`--post-fold`):
  33.862 e 32.365.
- Os 5 maiores: `loop_constants` 324→354, `loop_math` 508→511, `bools` 184→185, `perf_fib_loop` 42→44,
  `ssa_joins` 385→398. São laços (aninhados, ou com saída por ramo) em que o phi da saída vira um `move` num bloco
  de cópia mais um `jump`, onde antes um registrador mutável servia aos dois (falta coalescência de registradores;
  o cc -O1 desfaz isso).
- C emitido, soma de `--emit-c` dos 171 arquivos: **4.794.303 antes, 4.696.234 bytes depois** (−2,0%).
- perf_fib_loop, `./modal3 --emit-c` contra `./modal --backend c`, `cc -O1`, melhor de 15 intercalado: **v2 318–320 ms,
  v3 319–320 ms** (três rodadas); o binário base dá v2 320, v3 320.
- `--check`, melhor de 301 por processo (`bestof`), mínimo de 8 rodadas: closures 0,345 → 0,346 ms, john 0,510 →
  0,518 ms. A mudança não está no caminho do `--check`; com `MODAL3_PTIME` (john, a melhor de 6 de cada) as fases
  ficam onde estavam: `link` 215 contra 241 µs, `bodies` 33 contra 37 µs, `load` 51 nos dois (ruído do host).
- **Custo no lowering** (`--emit-c`, melhor de 101, mínimo de 5): `eval_order` 0,98 → 1,08 ms numa medida e
  1,18 → 1,08 noutra (o host varia 20% entre rodadas), `loop_constants` 0,60 → 0,69, `ssa_joins` 0,60 → 0,67,
  `perf_fib_loop` 0,35 → 0,37 (de 5% a 16% mais). Uma função sintética de 27.000 instruções e 3.000 ramos com 30 variáveis: 33 → 65 ms; com 20.000
  ramos e 40 variáveis, 0,35 → 0,67 s, sem recursão funda (uma cadeia de blocos de um só predecessor é percorrida
  num laço). Medido por fase em `finish` (descartado), para as 28 funções de `eval_order`: montar o código com os phis 17 µs, fold e DCE
  50, saída do SSA 36, DCE final e renumeração 26.
- Gates (oráculos em `/tmp/modal3-*-4j`): run_diff 139 cobertos, 122 iguais, **0 diferentes**, 17 sem suporte, e
  40 de `tests/programs` iguais, também com `--no-fold`; check_diff ALL=1 301 cobertos, 0 diferentes, com e sem
  `--settle`; sig_diff `--sig` 177/177; `--audit` **36 iguais** (eram 37), 0 diferentes; resolve_diff e ast_diff,
  0 diferentes; x1 bate; ASan e UBSan com `--check`, `--sig`, `--audit` e `--run` sobre 352 arquivos, 0
  falhas. Fuzz de 1.500 programas aritméticos com ifs, laços e retornos antecipados (u64): `--vm` do binário base,
  do novo e do novo com `--no-fold` iguais; 60 deles, o C gerado contra a v2, iguais.
- O `--audit` que passou de «iguais» a «optimizer»: `zero_places`, seção 9 (escritas): 22 na v2 e antes, 19 agora.
  O fold com fatos através de junções apagou um caminho que não pode ser tomado (o run_diff dá a mesma saída). Não é
  diferença; é a categoria que o gate já separa.

**Riscos**
- Sem coalescência de registradores além de renomear a definição: as cópias dos phis ficam (5 arquivos maiores,
  C um pouco mais longo em laços aninhados). O cc as tira; o backend nativo, que escreve um stencil por
  instrução, não.
- A saída do SSA roda dentro de `finish`, logo depois do fold. A alocação por região da etapa 5 tem de entrar
  entre `mir_dce` e `mir_ssa_exit` (é o ponto marcado em `finish`); `lower_comptime` usa o mesmo caminho.
- O lowering ficou um pouco mais lento (de 5% a 16% nos programas pequenos). O `--check` não mudou.
- A identificação do bloco de um phi é pelo `pc` do salto que leva a aresta: `mir_compact` e a saída a mantêm, mas
  qualquer passo novo que apague ou mova saltos antes da saída tem de passar por `mir_compact`.

**Decisões do agente, à espera do dono**
- r0 fora do SSA (acima). A alternativa, o resultado como variável e um `move` no fim, tirou a tail call (a trap
  fica entre a chamada e o fim) e deu `deep_tail` com pilha cheia.
- O operando de um phi nomeia a aresta pelo `pc` do salto (`phi_ops` ao lado do código), em vez de uma lista de
  predecessores por bloco: a MIR continua sendo um vetor plano, sem blocos explícitos.
- Um phi em uma aresta que sai de ramo condicional ganha um bloco de cópias antes do alvo; se o bloco de cima cai
  no alvo, um `jump` o contorna (um por grupo).
- `mir_compact` (de `fold.c`) e `mir_regs_compact` entram em `mir.h`.
- `ssa_joins.modal` entra em `tests/programs`.

### 5a: o quadro em registradores e PERF-13 no C da v3 (2026-12-20, backend-optimizer)

Só `src/v3/mir/emit_c.c`, `tests/run_diff.sh` e este arquivo. A MIR, o vm e os stencils não mudam.

**B: PERF-13 em `emit_c.c`** (a mesma regra, o mesmo handler, a mesma mensagem e a mesma regra de nome da v2).
- `stack_growers` guarda as arestas de chamada; `stack_plan_of` estima o que cada função usa até a próxima
  checagem (`512 + 8 × instruções + 2 × nframe + 512 por fronteira`, mais as chamadas sem checagem) e tira o
  `M_STACK` da que cresce a pilha e precisa de no máximo 256 KB. `twin` e `inline` ficam (sem checagem as duas cópias
  são uma recursão só para o compilador de C). Quadro de 256 B ou mais sem checagem: `M_PROBE(min(nframe, 32768))`.
- Com alguma função sem checagem: `M_FN` (seção `m_fn`) em todas, a tabela `m_fns` (endereço e texto de `the stack is
  full`), o handler de `SIGSEGV`/`SIGBUS` em `sigaltstack` (`SA_NODEFER`, o `longjmp` do garfo continua valendo) e a
  posição do código achada na tabela; fora das funções, `the stack is full` sem lugar.
- Nome: a regra fixada na integração (issues.md PERF-13): uma função sem checagem própria leva o nome da primeira
  função que checa no plano nativo (o destino de uma chamada que não é tail dentro de um ciclo) e a alcança por
  chamadas sem checagem; se nenhuma, o seu. `examples/stack_names` dá `main.modal:13:1: the stack is full` nos dois
  backends da v2 e na v3, e saiu de `KNOWN_SPLIT` (a lista ficou vazia).

**A: o quadro em pedaços** (`frame_plan`). Os registradores já eram locais de C; o que ficava em `fr[]` é a memória
da função (arrays, structs, o que tem endereço). O quadro vira um objeto por `addi fp, K` (o lowering só toma o
quadro assim). Um objeto cujo endereço só é lido ou escrito em deslocamento constante (`load`/`store`, `zero`,
`copy`, com os `add`/`addi`/`sub`/`move` de constantes que o derivam) vira locais de C, um por (deslocamento, largura);
`zero` e `copy` entre locais viram atribuições, e `copy` para memória ladrilha o intervalo (sem lacunas: uma
lacuna pode ser um byte só repassado). Os outros objetos são arrays próprios (`o<K>`), com o acesso de lugar conhecido
nomeando o array: um endereço passado a uma chamada (631 dos 877 casos nos exemplos), guardado em memória (106), indexado
por valor (85) ou copiado com lacuna (85) só põe esse objeto na memória, não o quadro todo. Fica o quadro único `fr[]`
onde o `callg` está (o `setjmp` não guarda locais mudados depois dele), no quadro grande tomado depois da checagem
(`late`) e em `mir_emit_c` (X1). Um acesso que sai do seu objeto desfaz o plano da função.

**Evidência** (host: esta máquina, x86-64, gcc 16.2.1, clang 23; 151 arquivos de `examples/run` e `tests/programs`
que a v2 e a v3 compilam, sem `slow_ct`; `size.sh` conta `.text*`)
- **O `size.sh` não conta a seção `m_fn`**, onde a PERF-13 põe as funções da v2 (e agora da v3). A coluna da v2 perdeu
  esse texto e a comparação só vale contando-a (corrigido: `n == "m_fn"` em `objsize`, `src/v2/tools/size.sh`; as duas colunas passam a contar o mesmo). Soma de
  text a `-O2`, bytes:

  | | v2 | v3 antes (`154c7f5`) | v3 agora |
  |---|---:|---:|---:|
  | `.text*` + `m_fn` | 361.046 | 310.846 | 355.103 (0,984 da v2) |
  | `.text*` só (o `size.sh` antes da correção) | 229.793 | 310.846 | 239.195 (1,041) |
  | `-O1`, `.text*` + `m_fn` | 337.646 | 257.473 | 299.752 |
  | `-Os`, `.text*` + `m_fn` | 150.512 | 178.768 | 179.028 |

  Contando `m_fn` a v3 já está abaixo da v2 a `-O2` e `-O1` (a meta cumprida); pela soma do `size.sh` de hoje, 4,1% acima:
  a v3 passou 44 KB de `.text` para `m_fn` (a tabela toma o endereço de toda função, que então existe fora de linha, como
  na v2) e o quadro em pedaços tirou 7 KB de `.text` (246.374 → 239.195, só a parte B contra A). O texto cresceu 14%
  contra o da v3 antes: o custo da tabela, a mesma da v2.
- Referências à pilha (`objdump -d -j .text -j m_fn`, `-O2`): v2 5.377, v3 antes 9.172, v3 agora 10.673 (o texto
  agora tem mais funções fora de linha, 10.648); instruções 59.617, 48.462 e 62.218. O achado 1 de size.md (2,8 vezes) foi
  medido com o quadro único e todo o `.text`; hoje a v3 está em 2,0 vezes a v2 nas referências, em 1,04 no texto.
- **perf_fib_loop**, `cc -O1`, melhor de 15, intercalado (`gcc`, o C da v2 contra o da v3): v2 279,0 ms, v3 **270,4 ms**
  (antes da mudança, v3 318,8; v2 282,4 e v3 273,8 só com a parte B). Meta cumprida.
- fib, pure, hanoi, Ackermann (`p13/*.modal`: fib(35)?, `pure` com 200 voltas, melhor de 7, ms; v2 / v3 antes / v3 agora):

  | | gcc -O2 | gcc -O3 | clang -O2 | clang -O3 |
  |---|---|---|---|---|
  | fib | 0,50 / 16,1 / 0,35 | 0,52 / 15,5 / 0,35 | 1,47 / 27,4 / 28,4 | 1,42 / 27,5 / 27,9 |
  | pure | 2,84 / 268 / 1,36 | 2,33 / 264 / 1,31 | 0,50 / 2,85 / 2,86 | 0,50 / 2,83 / 2,88 |
  | hanoi | 0,35 / 87,9 / 0,51 | 0,35 / 86,8 / 0,40 | 4,09 / 7,0 / 7,5 | 4,11 / 7,0 / 7,5 |
  | Ackermann | 5,86 / 6,20 / 6,74 | 5,89 / 5,87 / 6,71 | 11,3 / 9,9 / 10,0 | 9,9 / 9,9 / 9,8 |

  No `gcc` a v3 iguala a v2 (a checagem era o que custava 16 a 270 vezes). No `clang` o `fib` e o `hanoi` continuam
  acima da v2 (as variáveis de módulo da v3 são bytes de `m_bss`, e o `clang` não vê a constante; a v2 usa
  variáveis de C) . `pure` com `clang -O2` tinha piorado (2,9 → 489 ms) com a tabela. A diferença para a v2: a v3 guardava a
  entrada (`f0`) e o init (`f2`) na tabela, então ficavam fora de linha, e o `clang` deixava de tirar a recursão
  do laço. Agora, no `clang` (`M_ENTRY`), a entrada e o init são `always_inline` em `main`, `main` fica na seção
  `m_fn` e a tabela nomeia `main` com o texto da entrada; no `gcc` eles seguem fora de linha e na tabela (inlinar
  no `gcc` custava 30 ms em perf_fib_loop: 270 → 301). Resultado: `pure` com `clang -O2` 2,86 ms. Os 0,50 da v2
  ainda não: a v2 tem `g_seed` como variável de C e a v3 lê bytes de `m_bss` escritos pelo init (trabalho do lowering).
- Gates (oráculos em `/tmp/modal3-*-5a`): run_diff 141 cobertos, 123 iguais (com `stack_names`), **0 diferentes**, 18 sem
  suporte, e 40 de `tests/programs` iguais, também com `--no-fold`; check_diff ALL=1 303 cobertos, 0 diferentes, com e
  sem `--settle`; sig_diff `--sig` 179/179, `--audit` 35 iguais, 0 diferentes; resolve_diff e ast_diff, 0 diferentes; x1
  bate; ASan e UBSan com `--check`, `--sig`, `--audit` e `--run` sobre `examples` e `tests/programs` (sem `slow_ct`), 0
  falhas. O C gerado com `-fsanitize=address,undefined` sobre os programas do run_diff: 0 falhas novas; as que
  sobram são da base: `examples/board/blink` e `examples/run/device` (endereços de dispositivo, segfault no
  host, a v2 também não os roda) e quatro programas cujo `--emit-c` escreve na saída o que o comptime imprime
  (`compile_print`, `equal_reprint`, `pipes`, `slow_ct`). O `memcpy` com ponteiro nulo de `m_write_str(NULL, 0)`, que o
  UBSan achava em `word_arrays`, saiu.

**Riscos**
- A tabela `m_fns` toma o endereço de toda função: cada uma existe fora de linha (+44 KB de texto sobre a v3 antes,
  como a v2). Uma
  alternativa é só listar as funções que podem ficar sem prova de que não abrem quadro; não feita, porque muda a mensagem
  quando a pilha acaba nelas.
- `frame_plan` desfaz-se (quadro único) se um acesso de lugar conhecido sai do seu objeto: nenhum caso nos 191
  programas, mas o lowering poderia um dia contar com o vizinho. `abort()` em `slot_find` se a análise e a emissão
  discordarem (nenhum caso).
- A estimativa de quadro da v3 (`8 × instruções`) não é a da v2 (`2 × texto`); só decide entre ter ou não a checagem.

**Decisões do agente, à espera do dono**
- Contar `m_fn` na comparação de tamanho (acima) em vez do `size.sh` de hoje.
- `copy` de um objeto com lacuna (um struct com preenchimento) para memória o deixa na memória: o preenchimento pode
  ser um byte só repassado, e perdê-lo mudaria o resultado de uma cópia seguinte.

**4j conferida por Claude depois do merge (2026-12-20).** A árvore integrada inclui também PERF-13 em C, o
item 7 de size.md, EXP-13 e EXP-15.

| Gate | Resultado |
|---|---|
| check_diff (316 arquivos) | 303 cobertos, 0 diferentes, com e sem `--settle` |
| sig_diff `--sig` | 179/179 |
| sig_diff `--audit` | 35 iguais, 0 diferentes (84 optimizer) |
| run_diff | 140 cobertos, 122 iguais, 0 diferentes, 18 sem suporte, 1 «known split»; tests/programs 40/40; também com `--no-fold` |
| resolve_diff, ast_diff | 0 diferentes |
| x1 | bate |
| ASan e UBSan, os quatro modos | 0 falhas |
| make test (v2) | 1 FAIL, o conhecido |
| make study | 51/51 |

- **Known split:** `examples/stack_names`. Os dois backends da v2 nomeiam funções diferentes quando a pilha acaba
  numa função sem checagem: o C diz `leaf` e o nativo `down`. A v3 diz `down`. O dono decidiu (20/12) fazer o
  merge do C e alinhar o nativo. Até lá, o run_diff conta esse arquivo à parte (`KNOWN_SPLIT`).
- **perf_fib_loop:** v2 282 ms, v3 323 ms. A v2 ficou mais rápida porque a PERF-13 tirou do C da v2 a checagem
  das funções recursivas pequenas. A v3 precisa da mesma mudança em emit_c.c, junto com levar o quadro `fr[]`
  para registradores (size.md, achado 1, que a SSA destrava).

**5a conferida por Claude depois do merge (2026-12-20).**

| Gate | Resultado |
|---|---|
| run_diff | 141 cobertos, **123 iguais** (stack_names incluído, sem divisão), 0 diferentes, 18 sem suporte; também com `--no-fold` |
| check_diff | 303/316, 0 diferentes, com e sem `--settle` |
| sig_diff | `--sig` 179/179; `--audit` 35 iguais, 0 diferentes |
| resolve_diff, ast_diff | 0 diferentes |
| x1 | bate |
| ASan e UBSan, os quatro modos | 0 falhas |
| make test (v2) | 1 FAIL, o conhecido |

Decisões do agente, à espera do dono:
- a entrada e o init são inlinados em `main` só com clang (`M_ENTRY`), porque no gcc custavam 30 ms no
  perf_fib_loop;
- a tabela `m_fns` fica completa, como na v2: +44 KB de texto sobre a v3 antes.

Vai para a 5b:
- o SEGV com clang em stack_full e stack_names (`setjmp` do `callg`);
- variáveis de módulo como variáveis de C.

### 5c: o que faltava rebaixar (2026-12-22, Claude, à espera de revisão)

Feito sobre o motor Tear ([tear.md](tear.md)). Passaram a ter código:

- **Funções que recebem funções**, inclusive com cláusulas e com capturas repassadas; tipos como valores; um
  estágio devolvido (`return xs.(f)`).
- **O garfo**, com ramos que param ou falham. Cada ramo roda até o fim ou até parar, o primeiro que falhou na
  ordem do texto é guardado num registro do quadro, e a falha segue depois do último (G2, G3). São quatro
  linhas novas em `mir.def`: `callf` (chamada que guarda a parada), `hold` e `hold_str` (o texto da parada) e
  `raise` (retomá-la).
- **Uniões que também falham** (`: u64, text, error`): a união e, depois dela, a palavra do erro.
- **União de resultado com variável de tipo** (`: T, text`): o tipo de cada lado é o gravado quando ela foi
  feita. Relido pelo nome, `T` não dizia nada fora da especialização.
- **Chamada presa a um nome** (`a := f(x)`, depois `a()`) e função impressa (`function sum(point, i32): i32`).
- **`load(T, p, n)`**.

**Defeito da v3 corrigido:** `sizeof(T)`, `alignof(T)` e `fieldsof(T)`, com `T` uma variável de tipo da std,
respondiam pela struct `type` da std (40 bytes). `file.read` era recusado sempre, e `vec` pedia 40 bytes por
elemento: sobrava para os pequenos, e com elementos de 64 bytes o programa quebrava. Nenhum programa de
`examples` percebia. O teste é `vec_large_elements.modal`.

**Defeitos da v2 achados:**

| Defeito | Estado |
|---|---|
| `pair(u8){ a: 3, b: 4 }`, literal de uma struct feita por função de tipo, gravava zeros | corrigido em `layout.c` (`scan_facts`), com o teste `examples/run/type_function_literal.modal` |
| Chamada presa a um literal com captura: o nativo lê 0 no lugar da captura, e o C não compila | aberto |
| Chamada presa a uma função que falha: o C não compila (o nativo acerta) | aberto |
| Função com `T: type` e cláusulas, e cláusulas que recebem função: o C não compila | aberto |
| `sizeof(T)` num método de uma struct feita por função de tipo: a v2 diz que `T` não foi declarado; a v3 aceita na checagem e para no rebaixamento | aberto nas duas |
| `import alias` em `make test` espera um nome que `examples/main.modal` não tem mais | aberto, é o teste |

**Ainda sem código:** array de tamanho conhecido só na execução (`runtime_arrays`), o tipo do resultado que
depende do campo (`fields_each`), comparar referências e `fork_message` com `0` ou `"all"`.

**Testes:** um programa de `src/v3/tests/programs` com um `.expected` ao lado é um em que a v2 não serve de
referência; as primeiras linhas dele dizem por quê. `make readme` roda os programas do README nos três
caminhos.

| Gate | Resultado |
|---|---|
| check_diff (317 arquivos) | 309 cobertos, 0 diferentes, com e sem `--settle` |
| sig_diff | `--sig` 184/184, 3 defeitos conhecidos da v2; `--audit` 35 iguais, 0 diferentes |
| run_diff | 147 cobertos, 146 iguais, 0 diferentes, 1 sem suporte; tests/programs 49/49 |
| jobs_diff (a v3 contra ela mesma, 1 e 4 operários, ordem sorteada) | 384 iguais, 0 diferentes, 1 longo demais |
| `TEAR_FREEZE` e ThreadSanitizer | 365 programas cada, 0 escritas proibidas, 0 corridas |
| x1, `make tear`, `make readme` | batem |
| make test (v2) | 1 FAIL, o conhecido (`import alias`) |

`vec_large_elements.modal` entrou depois da bateria e foi conferido à parte pelo run_diff.

**Resultado sem tipo escrito, em círculo (23/12/2026).** `fat := (k: u64): if k { 0: 1, _: k * fat(k - 1) }` é
recusado: o tipo dependeria dele mesmo. Escreve-se `u64 fat(u64 k): if k { ... }`, e a mensagem mostra essa forma
com o tipo sugerido. Em troca, funções sem tipo que se chamam sem fechar círculo compilam em qualquer ordem, entre
arquivos e entre métodos. A regra, a decisão do dono e a verificação estão em `docs/tear-study.md` §7.

### 5d: registradores no corte (2026-12-24, Claude, à espera de revisão)

O desenho e as medidas estão em [tear-arquitetura.md, seção 5](tear-arquitetura.md#5-o-corte-feito). Três arquivos:

- `mir/regs.c` decide onde fica cada valor. Não sabe nada de x86-64 além da lista de registradores que recebe.
- `mir/x64.c` escreve o código de uma função a partir do plano.
- `mir/cut.c` ficou com o que está em volta: a pilha, as paradas, a saída, e onde cada função é posta.

**Defeitos achados no caminho:**

| Defeito | Estado |
|---|---|
| O interpretador (`--vm`) devolvia como status do programa o resultado da última chamada de `main` | corrigido |
| `make v3-x1` não ligava desde 6a11903 (`blocks.c` fora da lista) | corrigido |
| Um valor escrito num rótulo tomava o registrador de outro antes de este ser recarregado para quem salta de fora | corrigido antes do commit; o juiz novo o vê |
| Uma saída própria (`put`) que imprime por ela mesma, sem fim, morria sem mensagem. No `--run` foi este passo que causou: o quadro encolheu, e a pilha da máquina acabava antes | corrigido; o teste é `sink_full.modal` |
| O mesmo no backend C, que não contava essa saída como chamada. A v2 tem o defeito no backend C | corrigido na v3 |
| O mesmo durante a compilação: um valor calculado por uma função assim derrubava o compilador, até com `--check` | corrigido: é um erro comum, com o lugar |

**A revisão.** Três leitores (Sonnet) procuraram defeitos no plano, no gerador e no código em volta, e um quarto tentou
derrubar o que eles achassem. O do plano escreveu um verificador que refaz as cargas de cada rótulo e acusa a leitura
de um registrador vencido; passou por 394 arquivos e cerca de 120 mil programas sorteados. Saiu um defeito, o primeiro
dos três últimos da tabela. Os outros dois apareceram ao consertá-lo.

**Os documentos contra o código (24/12, a pedido do dono).** Quatro leitores (Sonnet) compararam cada documento que
fala da v3 com o `v3.md` e com o código. As diferenças foram acertadas no `v3.md`, ou no outro quando ele estava certo.
A comparação achou dois defeitos, já corrigidos, e três que ficam abertos em `v3.md` §12.

| Defeito | Estado |
|---|---|
| `v[1] = many(&v, 5000)` gravava onde o array estava antes de crescer. `examples/run/assign_place` morria sem escrever nada, nos três caminhos | corrigido: o lugar é achado de novo antes de gravar, com os índices e as referências calculados uma vez só, como a v2 faz (R95) |
| `run_diff.sh` deixava de fora os programas em que o oráculo da **checagem** falha, e um deles era esse | corrigido: roda todo programa que a checagem aceita, 7 a mais |
| `modal3` não abria com `_FORTIFY_SOURCE` (`realpath` recebia menos espaço do que pede) | corrigido |
| `v[cresce(&v)] = 3`, a chamada no índice: as duas versões gravam em memória devolvida | aberto, é regra da linguagem |
| `stack` do `build.modal` ignorado; o C gerado morre com `clang` quando a pilha acaba (já anotado na 5a) | abertos |

| Teste, com as correções | Resultado |
|---|---|
| run_diff | 154 cobertos, 152 iguais, 0 diferentes, 2 sem suporte; tests/programs 53 de 53 |
| código de máquina contra o C, também com lixo nos registradores | 228 iguais, 0 diferentes |
| `regs_diff.py` | 1.360 programas sorteados, 0 diferentes |
| `edit_diff.py`, programas feitos e exemplos | 1.871 edições no lugar, 0 diferentes |
| ASan e UBSan no compilador, 397 arquivos; ASan no C de `assign_place` | 0 falhas |

**A revisão dessas correções (24/12).** Quatro leitores (Sonnet) tentaram refutar os documentos reescritos e as duas
correções de código. Dos programas que eles escreveram saíram falhas maiores que as procuradas, quase todas de um mesmo
tipo: a checagem da v3 aceitava em silêncio um programa errado, numa forma que nenhum exemplo do repositório tinha.

| Defeito | Estado |
|---|---|
| O lugar achado de novo exigia que nada fosse uma fatia nem uma referência guardada em campo, e recusava mais de 16 índices mesmo quando nada podia mudar de lugar | corrigido |
| O limite da recursão do interpretador era um número fixo, e passava da pilha com `ulimit -s` pequeno | corrigido: sai da pilha que existe |
| `x[i]` com `x` um struct de corpo (`vec`) era lido como elemento de `x`, e não do corpo: referência a algo que morre era aceita em `v[0] = &b`, e `return &v[1]` e `&b[..1]` eram recusados | corrigido |
| `f(x: nope)` não dizia nada, e o corpo não era checado | corrigido |
| `vec(u64) vistos = {}` no topo do arquivo era recusado | corrigido |
| Um nome que não existe num módulo, dentro de um corpo (`util.nope(1)`, `panic.nope`), não dizia nada; nem um import que o arquivo não pode fazer | corrigido |
| Um valor padrão que não cabe no parâmetro (`u8 x = 300`) não dizia nada | corrigido: dito onde está escrito |
| `s := (0..10) {…}` e `s(true)`: o padrão não era conferido com o tipo da primeira chamada | corrigido |
| Um argumento errado de uma função que lê o tamanho do array era dito duas vezes | corrigido |
| O `--check` não avisava que um programa usa o que ele não cobre | corrigido: «checked only in part» |
| O corpo de um método **dentro** do struct de uma função de tipo não é checado | aberto (`v3.md` §7) |
| Um padrão de um parâmetro de união (`f(v: value = 3)`) era recusado | corrigido |
| `n := import("./c").N + 1` no topo era recusado | corrigido |
| `g[0] = s.(text: f)`, com `f` mudando `g` de lugar: a gravação ia para a memória antiga | corrigido |
| `u64 f(T 0): 1`, padrão num parâmetro de tipo aberto, é recusado | aberto (`v3.md` §12) |

### 5e: V0 e V1, a passada backward (2026-12-28, Claude, à espera de revisão)

O dono pediu os passos V0 e V1 de [nova-arquitetura.md](nova-arquitetura.md) §8. Nada foi commitado.

**V0, uma conta errada.** `old: u64 = x`, com o parâmetro `x` mudado depois, seguia o parâmetro: `old` saía com o valor
novo. O registrador do parâmetro servia de nome da variável e de nome do primeiro valor dela. Agora um parâmetro que é
escrito ganha outro registrador ao entrar (`var_push`, em `mir/lower.c`). O C de todos os programas do repositório ficou
igual, menos o do teste novo, `param_copied.modal`.

**V1, o que mudou:**

- `mir/backward.c` lê a MIR uma vez para a frente (quem é escrito mais de uma vez, onde os laços fecham, quantas chamadas
  vêm antes de cada linha), e responde, na passada para trás, onde está cada valor. A primeira vez que um valor aparece
  é o último uso dele.
- `mir/x64.c` escreve o código da última instrução para a primeira. Um salto para baixo já sabe a distância. O que
  não se sabe ainda é um hole: o salto para cima, a chamada e a saída da função.
- O gerador antigo ficou ao lado (com a backward em `x64_back.c`) até as respostas serem as mesmas. O dono mandou apagá-lo
  no mesmo dia: `regs.c`, `regs.h` e o `x64.c` antigo saíram, e a backward ficou com o nome `x64.c`.

**O que mudou no combinado entre funções:**

| | Antes | Agora |
|---|---|---|
| Os cinco primeiros argumentos | na memória | em registradores (rsi, r8 a r11) |
| Seis registradores (rbx, rbp, r12 a r15) | ninguém devolvia | quem é chamado devolve como estavam |
| `rdi` | o começo do quadro, somado a cada chamada | o fim do quadro; função sem quadro não mexe nele |
| Uma parada que pula funções | nada estava em registrador | a função com a fronteira devolve os seis, e nela o que atravessa a chamada também está na memória |
| A conferência da pilha cheia | em toda função | só em quem chama alguém que volta |

A chamada de si mesma no fim continua um laço: volta ao começo da função, com os valores já nos registradores.
São duas passadas; o fim só preenche os holes. A condição de parar, precisar de uma terceira, não aconteceu.

**As medidas** estão em [v3.md](v3.md) §8. Contra as metas: `calls` 250 ms (até 270), `coll` igual (83,7), gerar 4% e 6% mais
lento (até 10%), nenhum programa diferente. A memória de compilar não mudou.

| Teste | Resultado |
|---|---|
| `cut_run_diff.sh`, contra o C, em três partes | 263 iguais, 0 diferentes, 172 recusados pela checagem, 1 longo demais |
| os mesmos programas com lixo nos registradores, e sem nenhum valor em registrador | iguais, menos os de `experiments/shuttle/defects` abaixo |
| `regs_diff.py`, sementes 31, 77 e 123 (e 32 sem registradores) | cerca de 2.100 programas que rodam, 0 diferentes |
| `known.py`, `fuzz.py` e `promise.py`, contra o protótipo e a v2 | 1.000, 30 (com 180 edições) e 100 programas; 0 diferentes |
| `edit_diff.py -m run` | 70 programas, 1.217 edições no lugar, 0 diferentes |
| `make v3-x1`, `readme.sh`, `sig_diff.sh --audit` nos exemplos | sem diferença |
| ASan e UBSan no gerador, nos dois modos | 0 falhas, depois de um conserto |
| falhas plantadas no gerador | 13; 8 vistas. Das outras 5, 4 só deixam o código mais lento ou igual, pela leitura do código, e uma (a conferência de que uma parte de um endereço não mudou) nenhum programa alcançou |

O gerador ainda mudou entre uma prova e outra. Na versão final rodaram de novo `cut_run_diff.sh` (204 programas), os dois modos
de conferência em todos os programas, `regs_diff.py` 123, `known.py` com 200, `promise.py` com 40, `edit_diff.py` com 30 e o ASan.

**Achados no caminho:**

| Defeito | Estado |
|---|---|
| `keep_bytes`, em `cut.c`, lia até 15 bytes depois do fim do código. Só o ASan viu | corrigido |
| `view_in_loop` e `view_in_literal` imprimem outra letra: leem o quadro de uma função que já acabou, e o quadro mudou de forma. A checagem é que deveria recusá-los | aberto, já estava na lista |
| `run_diff.sh` acusa `type_function_literal`: o `./modal` desta pasta é de 17/12, e a v2 do código de hoje dá a resposta da v3 | não é defeito; `make` resolve |

**O preço:** os arquivos novos somam 2.965 linhas, contra 2.316 dos antigos. O código não encolheu, como a arquitetura esperava.

**Depois de apagar o antigo**, o código de `reached`, `k32` e `many_values` ficou do mesmo tamanho, ao byte, e as provas
rodaram de novo: `cut_run_diff.sh` 235 iguais e 0 diferentes; `regs_diff.py` 201 e, sem registradores, 202, 0 diferentes;
`edit_diff.py` 249 edições no lugar, 0 diferentes; `make v3-x1` sem diferença.

**Falta:** arm64, que precisa da sua backward (V6). Os casos com mais valores
que registradores estão em `tests/programs/many_values.modal`.

### 5f: V2, o gate (2026-12-28, Claude, à espera de revisão)

O dono pediu o passo V2 de [nova-arquitetura.md](nova-arquitetura.md) §8. Nada foi commitado.

**O que mudou:**

- `mir/gate.c` lê a MIR em SSA uma vez, para a frente, e escreve outra. Cada linha passa pelas mesmas regras: o que é conhecido
  vira número, o que já foi feito não se refaz, a guarda provada some, o que não muda no laço vai para antes dele, e uma
  função curta é lida no lugar da chamada. O que vem depois só é perguntado num caso: o que um laço escreve.
- `mir/known.c` roda na compilação a chamada em que tudo é conhecido, se a função só mexe no que recebe e na memória dela.
  Rodam também os laços e as chamadas de dentro. Se parar, passar do limite de linhas ou tocar em algo de fora, a chamada fica.
- Um divisor sem sinal que não muda no laço ganha o inverso antes dele. São três instruções novas em `mir.def`:
  `inv`, `mulh` e `shru`.
- Um array pequeno lido por índices conhecidos, e uma struct zerada ou copiada, somem se só os valores deles forem usados.
- O rebaixamento não faz mais contas ao construir, e os passes de `fold.c` saíram. Ficou nele a conta de cada instrução.
- O gate é uma terceira rodada de obras, depois que todas as funções têm número. Cada função decide sozinha, lendo só a MIR que
  o rebaixamento deixou das outras. Por isso o código é o mesmo com qualquer número de operários.

**As medidas** estão em [v3.md](v3.md) §8. Contra as metas:

| Meta | Resultado |
|---|---|
| `tiny` até 400 ms | **206** |
| `known_argument` até 60 ms | **52** |
| compilar no máximo 2% mais lento | não ficou mais lento (de −0,6% a −2,0%) |
| os passes de `fold.c` saem | saíram |
| gerador próprio para a cópia | `copy_diff.py` |

**As provas**, na versão final:

| Teste | Resultado |
|---|---|
| `run_diff.sh`, contra a v2 | 152 exemplos e 63 programas próprios iguais, 0 diferentes, 2 sem código |
| `cut_run_diff.sh`, contra o C | 239 iguais, 0 diferentes, 1 longo demais |
| `jobs_diff.sh`, com 1 e 4 operários | 409 iguais, 0 diferentes, 1 longo demais |
| todos os programas contra a v3 de antes do gate, com lixo nos registradores | 277 iguais, 172 recusados pelos dois, 0 diferentes |
| `copy_diff.py`, sementes 60, 71 a 73, e 61 também pelo C | 763 programas que rodam, 0 diferentes |
| `regs_diff.py`, semente 62 | 224 que rodam, 0 diferentes |
| `edit_diff.py -m run` | 391 programas do repositório e 120 sorteados, 1.495 edições no lugar, 0 diferentes |
| `calls_diff.py`, `facts_diff.py`, `readme.sh`, `make v3-x1`, `make tear` | sem diferença |
| `sig_diff.sh --audit`, contra a v2 | 0 diferenças de análise |
| ASan e UBSan | 400 programas e 60 sorteados compilados, 0 falhas |

**Falhas plantadas.** No gate, 20 mudanças erradas: 16 vistas. Das quatro restantes, pela leitura do código, nenhuma muda uma resposta
nos programas que o rebaixamento sabe escrever. Em `known.c`, 11: 6 vistas. Das outras, quatro só fazem o compilador desistir de mais
chamadas, com a mesma resposta, e uma (devolver um endereço da memória da função) nenhum programa alcançou. No que uma edição refaz, 3 de 3 vistas.

**Achados no caminho, todos deste passo e corrigidos:**

| Defeito | Como apareceu |
|---|---|
| Uma edição que deixava uma função curta não refazia quem a chama: a resposta era certa, mas o código não era o do zero | lendo o código. **Nenhum teste via**: o `edit_diff.py` comparava a MIR de antes do gate. Agora compara a de depois |
| A lista de quem foi lido ficava na memória que `known.c` devolvia, e o processo aberto parava de responder | o gerador do `edit_diff.py`, depois de aprender a escrever funções que rodam na compilação |
| O acumulador de um laço ia para o registrador do resultado e voltava a cada volta (`lift`) | a medida do tempo |

**O preço:** `gate.c` e `known.c` somam 2.433 linhas, e de `fold.c` saíram 356. `lower.c` ficou do mesmo tamanho. A v3 cresceu. Compilar `reached` pede 4,2% mais memória, e `coll` ficou 3% mais lento; não procurei a causa.

**O que não foi feito:**

- divisor com sinal; e o maior valor de um parâmetro `u32`, que o gate não sabe, dá a forma mais comprida do divisor preparado;
- a fatia de tamanho fixo dentro da cópia;
- a chamada com fronteira (`n, e := f()`) nunca é copiada nem feita na compilação;
- os limites do `build.modal` (`comptime_steps`, `comptime_depth`) não valem para `known.c`, que tem os seus;
- arm64: `inv`, `mulh` e `shru` existem no C, no interpretador e no x86-64.

### 5g: V3, o finish (2026-12-30, Claude, à espera de revisão)

A v3 grava um programa que roda sozinho, e guarda um programa para rodar de novo sem compilar.

```
modal3 --out ARQUIVO prog.modal           um executável ELF, sem cc, ligador ou libc
modal3 --run --keep ARQUIVO prog.modal    guarda em ARQUIVO e roda; da próxima vez, só roda
```

Com `--stats`, os dois dizem de que é feito o arquivo.

**O que mudou no código.**

- `mir/x64.c`: nenhuma chamada tem mais endereço. Função e peça da casa são buracos preenchidos com uma distância. O mesmo código
  serve na memória e no arquivo.
- `mir/pieces.c` (novo): faz o código de cada função, para os dois. Saiu de `cut.c`.
- `mir/deliver.c` (novo): o arquivo. Entra só a função a que `main` chega, só a mensagem e o texto que elas citam, e só a peça da casa que
  usam. Zeros não vão para o arquivo.
- `mir/house.c` (novo): 43 peças pequenas escritas à mão (escrever, parar, sair, chamar o sistema).
- `keep.c` (novo): a nota no fim do arquivo guardado, e a pergunta «ainda serve?».
- **`stack` do `build.modal` vale** no código de máquina. Sem ele, são 64 MB para a recursão, na memória e no arquivo.

**O que o guardado confere:** o compilador, a pasta, o caminho pedido, a `std`, `--no-fold` e `--no-copy`, cada arquivo lido e **cada caminho
procurado que não existia**. O que o programa escreveu durante a compilação vai junto e é dito de novo. Um ARQUIVO que não foi escrito
por `--keep` não é gravado por cima, e `--out` recusa um arquivo do próprio programa.

**Contra as metas** (Ryzen 3 3200G, 30/12/2026):

| Meta | Deu |
|---|---|
| `reached` guardado em até 2 ms | **1,75 ms** no melhor de 60, com o processo inteiro. A mediana foi de 1,8 a 3,0 ms em quatro rodadas; o programa sozinho, sem a conferência, leva 1,5 no melhor e de 1,6 a 3,4 na mediana. Compilar e rodar: 125 |
| a soma menor que a da v2 | **147.594 bytes contra 632.146**, em 241 programas (77% menos). Nos 34 do protótipo: 14.247, contra 33.008 da v2 e 27.430 do protótipo. Sem as contas feitas na compilação, 29.382 |
| nenhum maior que o da v2 | **nenhum, com um empate**: `closures`, 1.138 nos dois. O caminho do fonte vai no arquivo: compilado por um caminho 6 letras maior, `closures` fica com 1.144. A v2 não põe caminho nem linha no arquivo, só `trap N` |
| mesmos bytes com 1 a 8 operários | sim, nos 265 programas que têm executável, com 1, 3 e 8 |

**As contas na compilação.** Com `--out`, um programa que não chama o sistema e acaba em até `comptime_steps` passos (um milhão) roda durante a
compilação, e o arquivo só escreve o que ele escreveu, inclusive a mensagem de uma parada. É de onde vem quase metade do ganho.
Um programa com `stack` escolhido não passa por aí.

**As provas.** `deliver_diff.py` (novo): 265 programas iguais ao `--run` em saída, erro e status, no executável e no guardado; 0 diferentes.
`run_diff` 152 de 154 e 66 de 66, `cut_run_diff` 0 diferentes, `edit_diff` 0 em 394 programas, `copy_diff`, `regs_diff`, `facts_diff`, `calls_diff`,
`names_diff`, `cut_diff`, `check_diff`, `sig_diff --audit`, `make readme`, `make tear`, `make v3-x1`: sem diferença. ASan e UBSan em 435 programas, com `--out` e
`--keep`: nada.

**Falhas plantadas:** 36; o teste vê 30. Duas só passaram a ser vistas com programas novos (`long_text.modal` e a pilha pequena). Das seis que
ele não vê, duas não mudam o que o programa faz (a conta dos 4 MB de quadros e o alinhamento da pilha), uma só muda o tamanho, e três são
proteções que nenhum programa alcançou: o texto lido do meio, a recursão que a MIR não vê e, neste Linux, o relógio de arquivos.

**Defeitos meus que os testes acharam no caminho:** a função que pergunta pela pilha era a errada em recursões com chamada de cauda
(morria em vez de parar; `stack_turns.modal`), e no processo aberto `stack` valia mais do que o pedido.

**O que ficou pior:** `fib.modal` na memória foi de 166 para 188 ms (13%). Parece ser o lugar da função no texto, e não a pergunta nova sobre
a pilha: com outra função antes dela, em oito tamanhos, `fib` deu o mesmo tempo antes e depois (127 ms com 37), e num laço em
assembly a pergunta nova custa o mesmo que a antiga e o lugar muda o tempo em até 25%. Não provei a causa no próprio `fib.modal`. Os outros oito programas ficaram iguais ou
mais rápidos (`tail`, de 79 para 53), menos `array`, que varia demais para dizer. Compilar `reached` não mudou (122 e 125 ms; 162 e 160 MB). A primeira vez com
`--keep` custa 16 ms a mais que `--run`.

**Limites, por escrito.** Só Linux x86-64. Até 1,5 GB de memória fixa. Quem não tem recursão confia nos 8 MB de pilha do processo. Uma falha de
memória acaba o arquivo por sinal (139); no `--run`, é status 1. O programa é inteiro refeito a cada mudança.

**Decidido por Claude, à espera do dono:** uma opção só, `--keep`, para guardar e para rodar o guardado (o protótipo tinha duas); o endereço fixo do
arquivo (sem sorteio de endereço pelo sistema); e rodar na compilação o programa que não pede nada ao sistema.
