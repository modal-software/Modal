# A linguagem Modal

O que a linguagem é hoje, regra por regra. **A v4 aceita exatamente isto**, nem mais nem menos: a v2 é o juiz. Os programas
com saída ao lado foram rodados na v2 (C e nativo) e na v3 em 30/12/2026, e todos deram o que está escrito.
Palavra, sinal ou anotação nova é decisão do dono.

## 1. As quatro regras que explicam o resto

1. **A posição decide.** Onde o tipo está escrito diz se o valor muda. Onde o código está diz quando ele roda.
2. **Deduzido, nunca declarado.** Efeitos, erros possíveis, visibilidade e se uma função pode rodar na compilação saem do
   código. Não existem `mut`, `pub`, `const` nem `comptime`.
3. **O compilador só faz o que o Modal não consegue escrever.** O resto é a std, em Modal.
4. **Nada caro acontece escondido.** Memória, parada e cópia têm uma linha escrita, e o `--audit` mostra.

## 2. Nomes e valores

```modal
print := import("std").io.print

limit: u8 = 7          -- tipo depois: não muda
u8 hits                -- tipo antes: muda, e começa em zero
u64 total = 1000       -- tipo antes, com valor
n := 5                 -- ligado a um valor: não muda, e o tipo vem do valor

point: struct { i32 x, i32 y }

main(): u8 {
    origin: point = {}             -- {}: o valor zero do tipo
    hits = hits + 1
    total = total + u64(limit)
    u32 a, b                       -- dois que mudam, em zero
    a = 2
    print(hits, total, n, origin.x, a + b)
    return 0
}
```
```saida
1 1007 5 0 2
```

- A mesma regra vale para campo, parâmetro, local e método. `f(..): T` é definida uma vez; `T f(..)` pode ter várias versões.
- **Cada nome responde por si.** Um nome que não muda nunca recebe outro valor, e cada campo segue a própria declaração, não
  a de quem o guarda (R82).
- O elemento segue o array: com `a: [3]u32`, `a[0] = 1` é erro, e dar `&a` a quem escreve também.
- Um parâmetro pode ter valor padrão, que é um literal: `u64 i = 4`.
- Uma instrução acaba na linha, em `;` ou em `}`. Comentários: `-- linha` e `-{ bloco }-`.

## 3. Tipos

| Tipo | O que é |
|---|---|
| `u8 u16 u32 u64 i8 i16 i32 i64` | inteiros; `+ - *` dão a volta, `/` por zero para o programa |
| `int`, `bool`, `[]u8` | inteiro de 32 bits com sinal; verdadeiro ou falso; texto |
| `*T` | referência. `*p` lê o que ela aponta, `*p = v` escreve |
| `[N]T` | array de tamanho conhecido ao compilar; `N` pode ser uma conta (`[M * 2]u8`) |
| `[..]T`, `*[..]T` | fatia que lê, e fatia que escreve: endereço e tamanho |
| `[]T` | parâmetro com o tamanho do array que chegou; uma versão da função por tamanho |
| `[.]T` | só em resultado: o tamanho é o do array que o corpo devolve |
| `[n]T nome` | local de tamanho conhecido só ao rodar; a memória volta sozinha no fim do bloco |
| `struct`, união, `error`, `nil` | abaixo |

- **Não há conversão automática.** `u64(a)` é escrito. A exceção é comparar: dois inteiros de qualquer tamanho e sinal se
  comparam pelo valor.
- `texto: []u8` no topo do arquivo, sem valor, dá nome a um tipo.
- Dois textos se comparam com `==`. Duas structs também, quando os campos são números, `bool`, structs ou arrays deles.

## 4. Funções, cláusulas e braços

```modal
print := import("std").io.print

u64 fact(u64 0): 1                 -- cláusulas: tentadas em ordem
u64 fact(u64 n): n * fact(n - 1)

[]u8 size(u8 n) {                  -- braços: não se repetem, e todo valor tem de ser aceito
    0: "none"
    1..9: "small"
    _: "big"
}

u64 sum(u64 n, u64 acc) {
    (0, _): acc
    _: sum(n - 1, acc + n)         -- última ação: vira salto, a pilha não cresce
}

nil show(u8 n) { print("number", n) }
nil show([]u8 s) { print("text", s) }

main(): u8 {
    print(fact(5), size(4), sum(1000000, 0))
    show(u8(3))
    show("abc")
    word := if size(0).len { 4: "four", _: "other" }
    double := (v: u8) u8 { return v * 2 }
    print(word, double(21))
    if fact(3) > 5 print("above") else print("below")
    return 0
}
```
```saida
120 small 500000500000
number 3
text abc
four 42
above
```

- Um padrão é um número, um intervalo (`1..9`, `10..`), um texto, `true` ou `false`, `_`, um nome que já existe, ou uma
  condição (`n < 10: ...`).
- `if valor { braços }` cobre tudo; `if condição ... else ...` é para condições.
- Entre versões da mesma função, vale a primeira, na ordem escrita, em que todos os argumentos cabem.
- `a := f(x)` guarda o resultado. Se o corpo depois escreve `a()`, então `a` guarda a chamada.

## 5. Estágios: `.( )`

```modal
print := import("std").io.print

double(n: u64): u64 { return n * 2 }

main(): u8 {
    x := u64(5).(double).(+ 2)                         -- f(x), e depois x + 2
    kind := x.(0..9: "low", 10..20: "mid", else: "high")
    print(x, kind)
    [4]u64 xs = {}
    for i: 0..3 { xs[i] = i + 1 }                      -- as duas pontas entram
    print(xs.(find: (v): v > 2).(nil: 0))
    return 0
}
```
```saida
12 mid
3
```

- Um estágio que é um nome chama a função com o valor. Um que são braços escolhe. Um que começa por operador faz a conta.
- O estágio é parcial: o que nenhum braço pega segue adiante.
- `xs.(push: v)` é `push(&xs, v)`. Arrays não têm métodos: as funções da std chegam a eles por estágio.

## 6. Structs, métodos e tipos que são valores

```modal
print := import("std").io.print
type := import("std").type
T: type

point: struct { i32 x, i32 y }

new(self: point, x: i32, y: i32): self {       -- construtor: self é o lugar novo
    self.x = x
    self.y = y
    return &self
}
i32 sum(self: point): self.x + self.y

pair(T: type): struct { T a, T b }              -- uma função que faz um tipo
T total(p: pair(T)): p.a + p.b                  -- T vem do argumento
max(a: T, b: T): T { return if a > b { true: a, false: b } }

main(): u8 {
    p := point.new(3, 4)
    q := pair(u8){ a: 1, b: 2 }
    print(p.sum(), total(q), max(u32(9), u32(4)), sizeof(pair(u64)))
    return 0
}
```
```saida
7 3 9 16
```

- Um literal dá todos os campos: `point{ x: 1, y: 2 }`, ou `point{ x, y }` com nomes iguais.
- **O uso decide o que é público.** Um membro usado por outra pasta fica público, e o `--syms` mostra.
- Um campo que ninguém lê não ocupa bytes. Quem pede o tamanho da struct (`sizeof`) mantém todos.
- Um campo sem nome é o corpo da struct: `bag: struct { *[..]u32, u64 cap }` deixa escrever `b[i]` e `b.len`.
- `type.each(point, F: [1024]F)` faz uma struct com os campos de outra, cada um com o tipo trocado pela regra.
- `typeof`, `alignof`, `offsetof`, `fieldsof` e `field(v, i)` respondem na compilação. `*any` leva o tipo junto e
  responde ao rodar.
- Um registrador de placa é uma struct com lugares: `uart: struct { u8 dr @ 0x00 }`, e `uart0: uart @ 0x0900_0000`.

## 7. Falhar, não ter valor, e uniões

```modal
print := import("std").io.print
panic := import("std").panic

empty: error                                    -- um erro é um nome
text: []u8
value: u64, text, nil                           -- uma união

first(s: []u8): u8, error {
    if s.len { 0: return empty, _: return s[0] }
}
half(n: u64): u64, nil {
    if n { 0..1: return nil, _: return n / 2 }
}
u64 weight(value v): if v {                     -- dentro do braço, v é aquele lado
    u64: v + 1
    text: v.len
    nil: 0
}
div(a: u64, b: u64): u64 { return a / b }

main(): u8 {
    c, e := first("")                           -- aqui a falha para de subir
    print(e.(nil: "ok", empty: "empty", _: "other"))
    print(half(8).(nil: 0), half(1).(nil: 0))
    value v = "abc"
    print(weight(v))
    q, why := div(1, half(1).(nil: 0))
    print(why.(nil: "ok", panic.division: "division by zero", _: "other"))
    return 0
}
```
```saida
empty
4 0
3
division by zero
```

- `T, error` pode falhar. Sem tratamento, o erro sobe, e a função que o deixa subir também escreve `error`. **Quais** erros
  é deduzido.
- `T, nil` pode não ter valor. O `nil` é tratado onde a função é chamada, senão não compila.
- **Pânico é defeito:** divisão por zero, índice fora, `assert`, pilha cheia. Não se declara. `n, e := f()` o recebe.
- Numa união todo lado é tratado, com um braço ou com `_`. O lado só existe dentro do braço.
- Uma atribuição acha o lugar antes de calcular o valor (R95).

## 8. Garfo

`v.T{ a: f, b: expr }` calcula cada campo a partir de `v`. Sem o tipo, `v.{ ... }` faz a struct do lugar para onde vai.
`v` é sempre um nome.

```modal
print := import("std").io.print

summary: struct { u64 size, u64 spaces }

size(s: []u8): u64 { return s.len }
spaces(s: []u8): u64 {
    u64 n = 0
    for c: s { if c == 32 { n = n + 1 } }
    return n
}

main(): u8 {
    line := "um dois tres"
    s := line.summary{ size, spaces }
    print(s.size, s.spaces)
    return 0
}
```
```saida
12 2
```

- Os ramos **só leem** o que dividem. Escrever pelo valor, numa variável do módulo ou num dispositivo é erro, com o lugar.
- Se um falha, os outros rodam. Segue a falha do primeiro **no texto**. A saída sai na ordem do texto.
- O garfo nunca muda o resultado, só o tempo. Hoje roda em série.

## 9. Memória

```modal
print := import("std").io.print
vec := import("std").vec

main(): u8 {
    vec(u32) xs = {}               -- vazio, sem memória
    for i: 0..9 { xs.push(u32(i)) }
    part := xs[2..4]               -- vista, sem cópia; o fim entra
    print(part.len, part[0], xs.pop())
    vec(u32) ys = xs.copy()        -- cópia escrita
    print(ys.len)
    ys.free()
    xs.free()                      -- a linha que solta
    return 0
}
```
```saida
3 2 9
9
```

- Struct vai por valor. Com `&`, vai a referência.
- **Um dono tem um só dono.** É dona a struct que guarda `*[..]T`. Copiá-la **move**: o nome antigo não se lê mais (R60).
- **Uma vista não vive mais do que aquilo que ela vê.** Devolver ou guardar a vista de um local é erro.
- Nada é liberado sozinho, fora o `[n]T nome`, que termina no bloco. O que não é liberado hoje passa em silêncio.
- **Furo conhecido:** ler uma vista depois do `free` ainda é aceito ([pendencias.md](pendencias.md), MEM-01).

## 10. O que roda na compilação

```modal
print := import("std").io.print
assert := import("std").assert
target := import("target")

u64 fact(u64 0): 1
u64 fact(u64 n): n * fact(n - 1)

limit: u64 = fact(10)              -- o compilador calcula
assert(target.ptr_size == 8)       -- falso aqui é erro de compilação

main(): u8 {
    print(limit)
    return 0
}
```
```saida
3628800
```

- Fora de função, o compilador roda. Dentro, o programa. O que tem de rodar no programa (imprimir para ele, tocar um
  dispositivo, ler uma variável que muda) é recusado, com o caminho até lá.
- As entradas são declaradas: `build.read("data")` no `build.modal`, e `config := embed("data/config.json")`. Nada de
  relógio, ambiente ou rede. A mesma entrada dá os mesmos bytes.
- Há um limite de passos e de profundidade. Passar dele é erro, com a cadeia de chamadas.

## 11. Pastas, contexto e projeto

- `import("./util")` traz um arquivo. **Uma pasta é um domínio**, e o `mod.modal` é a face dela.
- **O que falta vem de quem chama:** um parâmetro com o nome do próprio tipo (`out: out`, `arena: arena`) é preenchido
  sozinho. Todo byte de `print` vai para o `out` que estiver à vista. `site: site` recebe o lugar da chamada.
- O `build.modal`, ao lado do arquivo de entrada, configura: `stack`, `max_code`, `max_ram`, `fork_message`, memória da
  placa, passos da compilação. Ele também limita efeitos: `net := build.domain("net").allow("prints")`.
- Os efeitos são sete: `prints`, `device`, `global`, `error`, `stops`, `allocates`, `system`. A v4 acrescenta `waits`.

## 12. O compilador e a std

| De quem | O que |
|---|---|
| **do compilador** | `sizeof` e as outras perguntas de tipo, conversões, `trap`, `site`, `write`, `print` (por enquanto), `sys.put`, `sys.call` |
| **da std, em Modal** | `assert`, `map`, `fold`, `each`, `find`, `walk`, `vec`, `any`, `type`, `panic`, `io.file`, `build`, `embed` |

- O compilador não precisa da std para ser construído, e a std não usa a libc.
- Uma primitiva nova precisa de um motivo escrito: o que o Modal não expressa sem ela. As três da v4 para tarefas estão em
  [jacquard.md](jacquard.md) §6.1.
- `print` só passa para Modal quando empatar em velocidade. Na última medida perdia por 2,1 vezes.
- A std é achada em `$MODAL_STD` ou na pasta `std/` ao lado do compilador.

## 13. O que falta

- Ponto flutuante, `%`, operadores de bits, `break` e laço por condição. Usa-se `for`, `return` dentro dele, ou recursão de
  cauda.
- Literal de array, e array de arrays.
- Guardar uma função num campo ou devolvê-la.
- Comparar ou imprimir uma união inteira.
- Escrever arquivos. Ler, só no Linux.
- Formatador, servidor para editor e depurador.
