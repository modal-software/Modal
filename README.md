# Modal

Modal é uma linguagem de sistemas: compila para código de máquina, sem coletor de lixo, sem libc e com
poucas palavras reservadas. A ideia central (GEP, *General Ecosystem Platform*) é dar controle de baixo
nível sem abrir mão de abstração. O que custa caro aparece no texto do programa ou no contrato que o
compilador deduz.

O compilador é escrito em C, sem dependências. Há três versões:

| | Comando | Estado |
|---|---|---|
| **v2** (`src/v2`) | `./modal` | A versão em uso. Gera C, x86-64 e arm64. É o juiz das outras. |
| **v3** (`src/v3`) | `./modal3` | Reescrita parada em 30/12/2026. Ficou como fonte de peças já provadas. |
| **v4** (`src/v4`) | `make v4`: o núcleo, literais, structs, textos e fatias; faltam std, pastas, erros e uniões | A próxima, com a arquitetura **Jacquard**, desenhada em [docs/jacquard.md](docs/jacquard.md). |

- [Começar](#começar)
- [A linguagem em seis programas](#a-linguagem-em-seis-programas)
- [Conceitos](#conceitos)
- [Como um programa Modal é compilado](#como-um-programa-modal-é-compilado)
- [Jacquard, a arquitetura da v4](#jacquard-a-arquitetura-da-v4)
- [Tear, a biblioteca](#tear-a-biblioteca)
- [Como o próprio Modal é compilado](#como-o-próprio-modal-é-compilado)
- [O que funciona hoje](#o-que-funciona-hoje)
- [Rumo](#rumo)
- [Mapa do repositório](#mapa-do-repositório)

## Começar

Precisa de `gcc` e `make`. O `clang` só é usado quando os moldes de código de máquina mudam.

```bash
make            # ./modal  (v2)
make v3         # ./modal3 (v3)
```

```bash
./modal arquivo.modal                               # só confere: erros, ou uma linha com o que foi verificado
./modal --run arquivo.modal                         # gera C, chama o cc e roda
./modal --backend native --run arquivo.modal        # código de máquina direto na memória, sem cc
./modal --backend native -o prog arquivo.modal      # um executável, sem montador nem ligador
./modal --target arm64-linux -o prog arquivo.modal  # para outra máquina
./modal --sig arquivo.modal                         # o contrato deduzido de cada função
./modal3 --run arquivo.modal                        # pela v3: código de máquina na memória
./modal3 --backend c --run arquivo.modal            # pela v3 e pelo cc: demora a montar, roda mais rápido
```

`./modal --help` lista o resto. A biblioteca padrão é achada ao lado do executável; `MODAL_STD` aponta
para outra.

## A linguagem em seis programas

Todos os programas desta página são extraídos e rodados por `make readme`, na v2 e na v3, em C e em
código de máquina, e a saída é comparada com a que está escrita aqui.

**1. A posição decide.** O tipo antes do nome diz que o valor muda; depois do nome, que não muda. Fora de
função, quem calcula é o compilador.

```modal
print := import("std").io.print

u64 fact(u64 0): 1                      -- cláusulas: vale a primeira que aceita o valor
u64 fact(u64 n): n * fact(n - 1)

limit: u64 = fact(10)                   -- calculado na compilação

size(n: u64): []u8 {                    -- braços: todo valor tem de ser aceito
    0: "nada"
    1..9: "pouco"
    _: "muito"
}

main(): u8 {
    u64 total = 40                      -- muda
    step: u64 = 2                       -- não muda
    total = total + step
    print(limit, total, size(total))
    return 0                            -- o status do processo
}
```
```saida
3628800 42 muito
```

**2. Tipos são valores da compilação.** Uma função pode receber um tipo e devolver uma struct. Não há
sintaxe à parte para genéricos.

```modal
print := import("std").io.print
type := import("std").type

pair(T: type): struct { T a, T b }

swap(p: pair(u8)): pair(u8) { return pair(u8){ a: p.b, b: p.a } }

main(): u8 {
    p := swap(pair(u8){ a: 3, b: 4 })
    print(p.a, p.b, sizeof(pair(u8)), sizeof(pair(u64)))
    return 0
}
```
```saida
4 3 2 16
```

**3. Falhar e não ter valor fazem parte do resultado.** `T, error` pode falhar; `T, nil` pode não ter
valor. Quem chama tem de tratar o `nil`. Um erro sobe sozinho por uma função que também diz `error`; nas
outras tem de ser tratado. Um pânico (divisão por zero,
índice fora do limite, `assert`) também volta como erro a quem o recebe com `valor, erro := f()`.

```modal
print := import("std").io.print
panic := import("std").panic

empty: error

first(text: []u8): u8, error {
    if text.len { 0: return empty, _: return text[0] }
}
half(n: u64): u64, nil {
    if n { 0..1: return nil, _: return n / 2 }
}
div(a: u64, b: u64): u64 { return a / b }

main(): u8 {
    c, e := first("")
    print(e.(nil: "ok", empty: "texto vazio", _: "outro"))
    print(half(8).(nil: 0), half(1).(nil: 0))
    q, why := div(1, half(1).(nil: 0))
    print(why.(nil: "ok", panic.division: "divisão por zero", _: "outro"))
    return 0
}
```
```saida
texto vazio
4 0
divisão por zero
```

**4. O garfo: vários cálculos sobre um valor.** `v.T{ a: f, b: g }` calcula cada campo a partir de `v`. Os
ramos só leem o que compartilham, e o compilador confere. Se um falha, os outros rodam mesmo assim, e a
primeira falha do texto segue. Hoje roda em série; um executor paralelo só poderá mudar o tempo.

```modal
print := import("std").io.print

summary: struct { u64 size, u64 spaces, u64 twice }

size(text: []u8): u64 { return text.len }
spaces(text: []u8): u64 {
    u64 n = 0
    for c: text { if c == 32 { n = n + 1 } }
    return n
}

main(): u8 {
    text := "um dois tres"
    s := text.summary{ size, spaces, twice: size(text) * 2 }
    print(s.size, s.spaces, s.twice)
    return 0
}
```
```saida
12 2 24
```

**5. Funções dadas a funções.** A função dada é conhecida na compilação: não há ponteiro nem objeto de
fechamento. O que ela captura (`base`) vai como argumento.

```modal
print := import("std").io.print
map := import("std").map
fold := import("std").fold

main(): u8 {
    u64 base = 10
    [4]u64 xs = {}
    for i: 0..3 { xs[i] = i + 1 }
    ys := map(xs, x: x * base)
    print(ys[0], ys[3], fold(ys, u64(0), (acc, y): acc + y))
    return 0
}
```
```saida
10 40 100
```

**6. O contrato é deduzido, não declarado.** Nada no texto diz que uma função imprime, falha ou usa
variável global. O compilador deduz isso de cada função e das que ela chama:

```modal
print := import("std").io.print

u64 count = 0

double(n: u64): u64 { return n * 2 }
share(n: u64, parts: u64): u64 { return n / parts }
nil tick() { count = count + 1 }

main(): u8 {
    tick()
    print(double(4), share(9, 3), count)
    return 0
}
```
```saida
8 3 1
```
```contrato
  double(n: u64): u64                   both
      effects: none
  share(n: u64, parts: u64): u64        both
      effects: stops
      errors: panic.division
  nil tick()                            run time  (a mutable module variable, programa.modal:7)
      effects: global
  main(): u8                            run time  (prints, programa.modal:11)
      effects: prints, global, stops
      errors: panic.division
```

`both` é a função que também roda dentro do compilador. O `build.modal` de um projeto pode limitar os
efeitos de cada pasta: `net := build.domain("net").allow("prints")`.

O resto da linguagem está em [docs/linguagem.md](docs/linguagem.md).

## Conceitos

- **A posição decide.** Onde o tipo é escrito diz se o valor muda. Onde o código está diz quando ele roda:
  fora de função, na compilação; dentro, no programa. Não existem `mut`, `pub`, `const` nem `comptime`.
- **Deduzido, nunca declarado.** Efeitos, erros possíveis, visibilidade e se uma função pode rodar na
  compilação saem do código. `--sig` mostra o contrato e `--audit` mostra do que o programa depende, onde
  ele pode parar e que recursões crescem a pilha.
- **Uma pasta é um domínio.** O `mod.modal` é a face pública. Visível fora é o que ele liga.
- **O que falta vem do contexto.** Um parâmetro com o nome do próprio tipo (`out: out`, `arena: arena`) é
  preenchido por quem chama. É assim que `print` escreve numa UART numa placa sem sistema operacional.
- **O núcleo é pequeno.** O compilador só tem o que Modal não consegue expressar (`sizeof`, conversões,
  `trap`, `site`, `write`). `assert`, `map`, `fold`, `vec`, `any` e a leitura de arquivos são Modal, em `std/`.
- **Memória explícita.** Structs vão por valor, uma referência guardada que escreve é recusada, e um valor
  que tem dono muda de dono. Nada é liberado por um coletor.
- **Uma saída só.** Otimizar nunca muda o que o programa faz: todos os backends dão os mesmos bytes e o
  mesmo status.

## Como um programa Modal é compilado

O caminho da v2:

| Etapa | O que acontece |
|---|---|
| Leitura | O texto vira tokens de 12 bytes. O corpo de cada função é guardado inteiro e só é analisado se for preciso. |
| Análise | Árvore de nós de 16 bytes, ligados por índice. |
| Declaração e ligação | Símbolos de cada arquivo, imports, domínios e configuração. |
| Checagem | Nomes, tipos, chamadas, posse, efeitos. Uma função genérica é feita uma vez por tipo. |
| Compilação como máquina | Um interpretador calcula os valores de fora das funções, com limite de passos. |
| MIR | Representação intermediária, uma função por vez, já com funções pequenas embutidas. |
| Otimização | Constantes, junção de saídas, escritas mortas, campos que viram registradores. |
| Geração | **C**, ou **código de máquina** por cópia e remendo de moldes prontos, com alocação de registradores. O executável ELF ou Mach-O é escrito direto. |

O *olá, mundo* nativo para Linux tem 234 bytes em x86-64 e 240 em arm64. Compilar e rodar esse programa na
memória leva 0,6 ms no total (Ryzen 3 3200G, o menor de 40).

A v3 faz o mesmo percurso com três mudanças:

- **Cada fato é escrito uma vez.** Uma instrução é uma linha de `mir.def`, e dela saem o interpretador, as
  contas feitas na compilação e a geração de C. O código de máquina dela é escrito à parte (`mir/x64.c`), com os
  valores em registradores. O mesmo vale para a árvore (`ast.def`) e para os erros (`diag.def`).
- **A MIR nasce em SSA**, então as contas são simplificadas enquanto o código é construído, e só é gerado o
  que `main` alcança.
- **As etapas são obras do Tear**, feitas em paralelo.

## Jacquard, a arquitetura da v4

Os compiladores comuns dividem o trabalho em fases: o programa inteiro é lido, depois transformado, depois vira código. Na
v4 não há fases do programa. **Cada função é um fio com vida própria:** é lida para a frente uma vez, para trás uma vez, e
sai pronta e já otimizada. O que ela promete às outras fica num cartão. O que ela não sabe fica num buraco, que alguém
preenche. Quem vigia refaz uma função que falhou sem parar as outras. O mesmo modelo serve às tarefas do seu programa, que
esperam sem precisar de um runtime.

É desenho. O que já foi medido, o que falta provar e o caminho em dez etapas estão em [docs/jacquard.md](docs/jacquard.md).

## Tear, a biblioteca

Hoje ele é o motor da v3. O Tear divide o trabalho do compilador entre os núcleos **sem travas e sem mudar o resultado**. A saída tem
os mesmos bytes com 1 ou 4 operários, em qualquer ordem. São quatro regras:

1. Uma obra escreve só no que é dela.
2. O que é de todos fica congelado durante a rodada.
3. Número que depende da ordem é dado depois da rodada, na ordem das obras.
4. O que uma obra cria é dela até a união, que adota o que é novo e troca o que já existia.

| Etapa da v3 | Uma obra é |
|---|---|
| Ler e analisar os arquivos | um arquivo (tarefas verdes, que esperam o disco sem prender um núcleo) |
| Checar | um corpo; as especializações que ele cria são as obras da rodada seguinte |
| Achar o que `main` alcança | uma função |
| Rebaixar para MIR | uma função |
| Escrever o C | uma função |

O que precisa de ordem, como relatar um erro, desiste da obra e é refeito em série, na sua vez.

O Tear é um projeto separado, que não inclui nada do Modal: `make tear` compila e testa o motor sozinho e
falha se ele passar a depender do compilador. Congelar e unir em ordem não é ideia nova;
[docs/tear.md](docs/tear.md) diz quem mais faz assim, as provas e as medidas.

```bash
MODAL_JOBS=1 ./modal3 --emit-c arquivo.modal     # um operário
MODAL3_PTIME=1 ./modal3 --emit-c arquivo.modal   # o tempo de cada etapa
TEAR_JITTER=7 ./modal3 --emit-c arquivo.modal    # obras em ordem sorteada: a saída não muda
```

## Como o próprio Modal é compilado

| Comando | O que faz |
|---|---|
| `make` | `./modal`: a v2 inteira numa chamada do `gcc -O2 -flto`, ligada estática no Linux |
| `make v3` | `./modal3`: v3 e Tear, com todo aviso tratado como erro |
| `make tear` | a biblioteca sozinha e os testes dela |
| `make stencils` | refaz os moldes de código de máquina: o `clang` compila `stencils.c` e `stencilgen` recorta as instruções para um header. O header fica na árvore |
| `make stencils-v3` | o mesmo, com os moldes tirados de `mir.def` |
| `make asan` | `./modal-asan`, com detecção de erros de memória |

| Conferir | O que faz |
|---|---|
| `make test` | a suíte da v2 |
| `make readme` | os programas desta página nos três caminhos |
| `make study` | afirmações sobre a v2, cada uma provada por um programa |
| `make fuzz` | programas aleatórios em todos os backends; a saída tem de ser a mesma |
| `make bench` | tempos, tamanhos e memória |
| `src/v3/tests/check_diff.sh`, `sig_diff.sh`, `run_diff.sh` | v3 contra v2: erros, contratos e execução |
| `src/v3/tests/jobs_diff.sh REF` | a v3 com 1 e 4 operários, em ordem normal e sorteada |

Um programa Modal já não precisa de um compilador C: o backend nativo escreve o executável sozinho. O
compilador ainda precisa, para ser construído. O plano para sair disso está em
[docs/pendencias.md](docs/pendencias.md) §4.

## O que funciona hoje

| | v2 | v3 |
|---|---|---|
| C | sim (padrão) | sim |
| Executável em código de máquina | x86-64 e arm64: Linux, macOS e placa sem sistema | x86-64 Linux |
| Rodar na memória, sem `cc` | sim | sim, no Linux x86-64 |
| Resultados guardados entre compilações | `--cache`, em disco | num processo aberto (`--open`), ou o programa inteiro (`--keep`) |
| Compilação paralela | não | sim |

**Linguagem:** inteiros de 8 a 64 bits, `bool`, textos, structs, métodos, arrays de tamanho fixo, fatias,
referências, uniões, cláusulas, braços, `for`, recursão de cauda sem crescer a pilha, funções de tipo,
literais de função com captura, erros, `nil`, garfo, reflexão, cálculo na compilação, `embed` de arquivos,
registradores de dispositivo e chamadas de sistema do Linux.

**v3 contra v2, em 30/12/2026:** a v3 confere 309 dos 317 programas de teste e dá
os mesmos erros da v2 em todos. O contrato é igual nos 184 comparáveis. Dos 154 que rodam, 152 dão a mesma
saída e 2 a v3 ainda não gera.

**Lacunas conhecidas:**

- Não há ponto flutuante, `%`, operadores de bits, `break` nem laço por condição (usa-se `for`, `return`
  dentro dele ou recursão de cauda).
- Um número não muda de tamanho sozinho: `u64(a)` é escrito.
- Não há array de arrays.
- Uma função não pode ser guardada em campo nem devolvida.
- Leitura de arquivos e chamadas de sistema: só no Linux.
- Comparar duas referências com `==`: só na v2 em C.
- A v3 ainda não gera array de tamanho conhecido só na execução (`[n]T`), função cujo tipo do resultado depende
  do campo lido, nem os modos `0` e `"all"` de `fork_message`. Nesses casos ela para com `unsupported: ...`.
- Não há formatador, servidor de linguagem nem depurador.

## Rumo

**v4:** o juiz está pronto: guarda o que a v2 responde de 785 programas, com pelo menos um para cada recurso da linguagem
(`make judge`). O núcleo também: números, funções, laços e arrays, do texto ao executável (`make v4`). Depois vem a
linguagem inteira. As etapas estão em [docs/jacquard.md](docs/jacquard.md) §9.

**Ideias e metas do projeto:**

- [ ] Terminar os alocadores de arena
- [ ] Interoperar com C, C++, Objective-C, Rust e até Zig
- [ ] Logs decentes
- [ ] Limpeza de memória com modos que se trocam: verificador de empréstimos, coletor ou controle manual
- [ ] Biblioteca padrão completa
- Poucas palavras reservadas, definições parametrizadas e metaprogramação sem sacrificar a experiência de
  quem programa
- Construção pensada para o longo prazo

**Decisões em aberto:**

- Gerenciador de pacotes ou bibliotecas?
- Como manter constância e evitar mudanças que quebram programas, o que ajuda a atrair gente nova

## Mapa do repositório

| Pasta | O que tem |
|---|---|
| `src/v2` | o compilador em uso, com testes e ferramentas |
| `src/v3` | a reescrita parada, fonte de peças |
| `src/tear` | a biblioteca |
| `std` | a biblioteca padrão, em Modal |
| `examples` | programas que rodam (`run`), que devem ser recusados (`errors`) e para placas (`board`) |
| `experiments` | medições e protótipos |

| Documento | Assunto |
|---|---|
| [jacquard.md](docs/jacquard.md) | **a arquitetura da v4** |
| [linguagem.md](docs/linguagem.md) | a linguagem, regra por regra, e o que falta |
| [decisoes.md](docs/decisoes.md) | o que já foi decidido, e o que está em aberto |
| [tear.md](docs/tear.md) | a biblioteca |
| [medidas.md](docs/medidas.md) | desempenho, memória, tamanho, e o que não deu certo |
| [estudo.md](docs/estudo.md) | o que outras linguagens e compiladores ensinam |
| [pendencias.md](docs/pendencias.md) | defeitos conhecidos e o que falta |
| [desenvolvimento.md](docs/desenvolvimento.md) | como construir, provar e medir |
