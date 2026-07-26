# Manual da linguagem CDOD

Referência prática para quem *escreve* `.cdod` — sintaxe + exemplos
mínimos por funcionalidade, cada seção apontando pro(s) arquivo(s) em
`tests/cases/` que mostram o caso completo, já testado de ponta a ponta
(parseado, transpilado, compilado e — na maioria dos casos — executado).

Este documento descreve o **comportamento real implementado** em
`src/codegen.c`. Quando ele diverge da intenção original de
`docs/specs.md` (uma decisão tomada durante a implementação), a
divergência está anotada explicitamente — `specs.md` continua sendo o
documento de design/motivação, este aqui é o que o compilador realmente
faz. Para a gramática formal completa, ver `docs/grammar.ebnf`.

## 1. Filosofia: parser de ilhas

CDOD não é uma linguagem nova com seu próprio compilador completo — é um
punhado de extensões *reconhecidas em cima de* C. Qualquer coisa que não
seja uma dessas extensões é C puro e passa direto pro C23 de saída, byte
a byte, **em qualquer lugar do arquivo**, inclusive aninhado dentro de
`if`/`while`/`for`/`switch`/`do` comuns:

```c
if (alguma_condicao) {
    for (int i = 0; i < n; i++) {
        buffer f32 scratch = alloc(&a, f32, 16);   // CDOD reconhecido aqui dentro, normalmente
        // ...
    }
}
```

O transpilador não entende `if`/`for`/`switch` — só trata `{` como
delimitador universal de bloco (reabre recursivamente) e fica de olho,
token a token, por gatilhos inequívocos de CDOD (palavra reservada, `?`
de ternário, `identificador[`, `){` de lambda, `identificador.identificador(`).
Ver `tests/cases/12_xor_neural_net.cdod` para um programa real que
mistura as duas coisas o tempo todo.

Toda linha de código gerada a partir de um construto CDOD (ou ilha de C
puro) carrega uma diretiva `#line` de volta pro `.cdod` original — erros
de compilação do `gcc`/`clang` e sessões de `gdb` apontam pro arquivo que
você escreveu, não pro C gerado.

## 2. Tipos primitivos

| CDOD | C | CDOD | C |
| :---: | :---: | :---: | :---: |
| `i8` | `int8_t` | `ui8` | `uint8_t` |
| `i16` | `int16_t` | `ui16` | `uint16_t` |
| `i32` | `int32_t` | `ui32` | `uint32_t` |
| `i64` | `int64_t` | `ui64` | `uint64_t` |
| `i128` | `_BitInt(128)` | `ui128` | `unsigned _BitInt(128)` |
| `f16` | `_Float16` | `f128` | `_Float128` |
| `f32` | **`float`** | `f64` | **`double`** |

**Divergência em relação ao rascunho original de `specs.md`**: `f32`/`f64`
viram `float`/`double`, não `_Float32`/`_Float64` — decisão tomada durante
a implementação do codegen pra ter compatibilidade direta com `<math.h>`
(`sqrtf`, `expf`, ...) e `printf` sem conversões extras. Ver
`codegen_design.md §8`.

Um `i32`/`f32`/etc. sozinho, sem nenhum modificador, transpila pro tipo C
direto — nenhum `typedef` é gerado (`tests/cases/03_types_tuples.cdod`).

## 3. Modificadores de tipo

`error`, `optional`, `soa`, `buffer(N)`, `slice(N)` são **modificadores
ortogonais** — combinam em qualquer ordem sobre um `ElementType` (tipo
nominal, `map`, `string`, tupla ou tipo C cru). A ordem no código-fonte
não importa: `error buffer soa Particle` e `soa buffer error Particle`
geram exatamente o mesmo tipo. Cada combinação usada gera, sob demanda e
memoizado, um `typedef struct { ... } cdod_<nome_canônico>;` — ver
`tests/cases/03_types_tuples.cdod` e `11_soa.cdod`.

### `error T` / `optional T`

```c
error i32 safe_div_result;              // cdod_err_i32 { bool is_err; union { int32_t value; CdodError error; }; }
optional f32 maybe_value_result;        // cdod_opt_f32 { bool has_value; float value; }
error optional ui64 risky_lookup;       // cdod_erropt_ui64 { bool is_err; union { struct{bool has_value; uint64_t value;} ok; CdodError error; } as; }
```

Ver §6 para como construir/desempacotar esses valores.

### `buffer(N) T` / `slice(N) T`

`buffer` é dono da memória (`ptr`, `len`, `cap`); `slice` é uma visão
(`ptr`, `len`, `stride`), obtida por fatiamento em O(1), sem alocar. `(N)`
é o número de **dimensões** (opcional, default 1); `buffer(2)`/`slice(2)`
ligam metadados extras (`width`, `height`, `stride`) — os dados continuam
armazenados de forma contígua, só a indexação muda:

```c
buffer f32 data   = alloc(&a, f32, 1000);        // vetor 1D, dono
buffer(2) f32 mat = alloc(&a, f32, 10, 10);      // matriz 10x10, dono
slice f32 row     = mat[3, :];                   // linha inteira, visão O(1)
slice f32 col     = mat[:, 2];                   // coluna inteira, visão O(1)
f32 cell          = mat[3, 2];                   // indexação direta
slice f32 window  = mat[2:5, 0];                 // range [inicio,fim) num eixo + índice no outro
```

`tests/cases/07_matrix_slicing.cdod` cobre as 4 formas de indexação/
fatiamento 2D suportadas. Generalização pra N>2 dimensões está desenhada
mas não implementada (`codegen_design.md §7` pendência 4).

### `soa T`

Inverte *array of structs* → *struct of arrays* automaticamente. Duas
formas — sobre uma coleção alocada em arena, ou sobre um array de tamanho
fixo compile-time:

```c
struct Particle { f32 x, y; f32 vx, vy; };   // struct C comum, reconhecida pelo transpilador

buffer soa Particle particles = alloc(&a, Particle, n);   // dono, arrays paralelos x[]/y[]/vx[]/vy[]
slice soa Particle view = particles[0:50];                 // visão, fatiamento O(1)
soa Particle historico[100];                                // fixo, compile-time, sem arena
```

Em qualquer uma das formas, `foreach`/indexação usam só o tipo do
elemento (`Particle *p`) — `soa` não se repete no binding, já foi
capturado na declaração da coleção. Dentro do corpo do `foreach`, `p->x`
é reescrito automaticamente pro acesso ao array paralelo correto — você
escreve como se `p` fosse um `Particle*` normal. Ver
`tests/cases/11_soa.cdod` e `10_full_program.cdod`.

### `map K, V`

Dicionário "flat" (arrays paralelos `keys`/`values`/`occupied`, sem
listas ligadas), sem sintaxe de generics — `K`/`V` são `CDoDType` soltos,
separados por vírgula:

```c
map i32, f32 scores = alloc(&a, map i32, f32, 64);
foreach ((i32 key, f32 val) : scores) {
    printf("%d -> %f\n", key, val);
}
```

Ver `tests/cases/06_foreach_apply_parallel.cdod`.

### Tuplas e `string`

```c
(f32, f32) origin;                  // cdod_tuple_f32_f32 { float _0; float _1; }
(f32 ox, f32 oy) = origin;          // TupleDestructure: ox = origin._0; oy = origin._1;
```

`string` é só um alias nativo pra `slice char` (não tem tipo mágico
próprio) — construir/concatenar usa a arena explicitamente.

## 4. Arena e memória

Sem GC, sem `malloc` solto — toda alocação passa por uma arena:

```c
arena a;
init_arena(&a);
defer(&a);                 // atalho: reset_arena(&a) garantido no fim do escopo

buffer f32 data = alloc(&a, f32, 1000);   // dono: cdod_buf_f32
i32 *scratch    = alloc(&a, i32, 100);    // is_ptr: ponteiro cru simples (int32_t*), sem struct
```

`alloc(&arena, Tipo, dims...)` é **único** — não existem `alloc_soa`/
`alloc_matrix`/`alloc_map`. O `Tipo` já carrega os modificadores
(`soa`/`buffer(N)`/`slice(N)`/`map`), então o transpilador decide sozinho
que metadado inicializar só olhando o tipo declarado do lado esquerdo (e,
pra `soa`, os campos do `struct` C reconhecido). `dims...` tem um
argumento por dimensão do tipo (`buffer(2) f32 m = alloc(&a, f32, 10,
10);` para 10×10).

### `defer` — três formas

```c
defer(&a);                          // atalho: reset_arena(&a) no fim do escopo

defer(snapshot) {                   // bloco nomeado, variaveis livres capturadas por valor
    i32 *buf = alloc(pa, i32, 100);
    buf[0] = 42;
}

defer printf("cleanup de uma linha\n");   // statement unico
```

As três viram `__attribute__((cleanup(...)))` do GCC/Clang — o cleanup
roda em **qualquer** saída de escopo, inclusive `return` antecipado, com
ordem **LIFO** garantida de graça pela própria semântica de C. Variáveis
livres referenciadas dentro do bloco/statement são capturadas por valor
no momento da declaração do `defer` (snapshot), não relidas na hora do
cleanup. Ver `tests/cases/05_arena_defer_spawn.cdod`.

### `spawn`

```c
spawn {
    printf("rodando numa thread separada\n");
}
```

Vira uma thread real via `<threads.h>` padrão (`thrd_create`+
`thrd_detach`), com as variáveis livres do bloco capturadas por valor
num `struct` alocado com `malloc` (sobrevive além do escopo que criou a
thread) e liberado pela própria função spawnada ao terminar. Junção/
propagação de erro entre threads não é coberta (pendência).

## 5. Coleções: `foreach`, `apply`, `parallel`

```c
f32 total = 0;
parallel(reduce: + total) foreach (f32 x : data) {
    total = total + x;
}

apply(data, (f32 x) { return x * 2.0f; });                 // elemento -> elemento
apply(data, (f32 x, i32 i) { return x + i; });              // 2o parametro = indice
```

`parallel` (com ou sem `reduce: <op> <var>`) vira `#pragma omp parallel
for [reduction(...)]` — paralelismo "invisível", sem `pthread`/mutex
manual. `foreach` desempacota bindings simples ou tupla (`(i32 k, f32 v)
: map_de_algo`) e sabe iterar sobre `buffer`/`slice` comuns, `map`
(pulando slots vazios) e coleções `soa` (gerando uma "view" por elemento
com um ponteiro por campo). `apply` reaproveita a sintaxe de lambda (§7),
aridade 1 = mapeia o elemento sobre si mesmo, aridade 2 = segundo
parâmetro recebe o índice. Ver `tests/cases/06_foreach_apply_parallel.cdod`
e `10_full_program.cdod`.

## 6. Erros e variantes

### `variant`

```c
variant Shape {
    Circle(f32 radius);
    Rectangle(f32 width, f32 height);
    Empty();
}
```

Vira `enum` (tag) + `struct` de payload por caso + `struct` externo
(`tag` + `union`) + um construtor `static inline` por caso
(`Shape_Circle(2.0f)`, `Shape_Empty()`). Casos sem campos não geram
`struct` de payload. Ver `tests/cases/04_variant.cdod` e o uso "de
verdade" (construtor chamado, não só declarado) em
`12_xor_neural_net.cdod`.

### `error T` / `optional T` como retorno

Dentro de uma função cujo retorno é `error T`/`optional T`, duas formas
de produzir o valor:

```c
error i32 safe_div(i32 a, i32 b) {
    if (b == 0) {
        error i32 result;      // sem inicializador + tipo já wrapped = caminho de erro
        return result;         // passa direto (ja e cdod_err_i32 com is_err=true)
    }
    return a / b;               // expressao crua = caminho de sucesso, embrulhada automaticamente
}
```

Regra: uma declaração `error T nome;`/`optional T nome;` **sem
inicializador** já constrói o caminho de erro/ausente
(`.is_err=true`/`.has_value=false`, payload de erro zerado). Um `return
<expr>;` cujo `<expr>` não é exatamente o tipo de retorno wrapped é
tratado como o caminho de sucesso e embrulhado automaticamente
(`.is_err=false, .value=<expr>`) — funciona tanto pra uma expressão crua
(`return a / b;`) quanto pra um valor de `variant` construído de verdade
(`TrainResult ok = TrainResult_Converged(...); return ok;`, ver
`12_xor_neural_net.cdod`). Essa regra é uma extensão sobre o design
original de `specs.md`, documentada em `codegen_design.md §5.8`/`§8`.

### Desempacotamento `?:` / `?`

```c
i32 x = safe_div(10, 2) ? : -1;     // erro -> usa -1; senao, valor de sucesso
i32 y = safe_div(10, 0) ?;          // desempacota ou propaga o erro
f32 v = maybe ? : 0.0f;             // 'maybe' e optional: maybe.has_value ? maybe.value : 0.0f
```

`operand ? : fallback` extrai o valor de sucesso ou usa `fallback` no
erro/ausência. `operand ?;` (sem `:`) propaga: se `operand` está sendo
usado dentro de uma função cujo próprio retorno é `error`/`optional`, o
erro é repassado pra cima (`return` antecipado com o mesmo erro); fora
desse contexto (ex: dentro de `main`), a convenção MVP é `return -1;` —
não existe um valor "error-wrapped" natural pra devolver (decisão
provisória documentada, não uma lacuna silenciosa). Quando `operand` é
uma chamada/expressão complexa (não um identificador simples já
materializado), o desempacotamento usa um temporário dentro de uma
statement-expression GNU (`({ ... })`) pra não avaliar `operand` duas
vezes. Ver `tests/cases/08_error_optional_ternary.cdod` e
`10_full_program.cdod`.

## 7. Funções e lambdas

### Sobrecarga

```c
i32 add(i32 a, i32 b) { return a + b; }
f32 add(f32 a, f32 b) { return a + b; }
i32 add(i32 a, i32 b, i32 c) { return a + b + c; }

i32 r1 = add(1, 2);        // -> add_i32_i32(1, 2)
f32 r2 = add(1.0f, 2.0f);  // -> add_f32_f32(1.0f, 2.0f)
```

Só funções com **mais de uma** assinatura registrada ganham mangling
(`nome_<tipo1>_<tipo2>...`) e viram `static`; uma função com assinatura
única mantém o nome exatamente como escrito. Resolução no call-site é por
aridade + tipo inferido de cada argumento (literal com sufixo `f`/`L` ou
identificador já conhecido na tabela de tipos). Ver
`tests/cases/09_lambda_overload.cdod`.

### Lambdas

Permitidas em qualquer posição de expressão:

```c
i32 (*fn)(i32, i32) = (i32 a, i32 b){ return a * b; };
```

São sempre içadas (`hoisted`) pra uma função `static` nomeada
(`__cdod_lambda_N`) antes do ponto de uso. **Atenção**: um lambda nunca
aparece logo depois de um identificador cru sem operador no meio —
`nome(Tipo campo){ corpo }` é sempre uma definição de função C comum
(mesmo formato de tokens, mas o transpilador desambigua olhando o que vem
antes do `(`). `apply` (§5) reaproveita essa mesma sintaxe de lambda.

## 8. Módulos e C-FFI

```c
import "matlab" as mat;
import_c <stdio.h>;
import_c "raylib.h";

extern {
    type GLFWwindow;
    void glClear(unsigned int mask);
}

mat.filter(matrix, coef);   // -> matlab_filter(matrix, coef);
```

`import` achata chamadas `objeto.metodo(...)` pro `<módulo>_<função>`
correspondente (name mangling amigável, sem namespaces C++). `import_c`
inclui um header nativo (`#include` deduplicado no C gerado). `extern {}`
ensina o transpilador a não mexer em assinaturas de bibliotecas legadas —
não gera nenhum código, só evita mangling indevido. Ver
`tests/cases/02_import_extern.cdod`.

## 9. Interoperabilidade com C puro

CDOD e C convivem no mesmo arquivo sem nenhuma sintaxe de "modo" — não
existe um jeito de dizer "a partir daqui é C" ou "a partir daqui é CDOD",
o transpilador simplesmente reconhece o que reconhece e deixa o resto
passar. `tests/cases/12_xor_neural_net.cdod` é a referência completa
disso: uma rede neural pequena (MLP 2-2-1) resolvendo XOR, com laço de
treino, função auxiliar e relatório de progresso em C puro, e arena,
matriz `buffer(2)`, `variant`+`error`, `parallel foreach`+`reduce` e
`apply` de verdade por dentro. Compila com um backend C real e **treina
até convergir**:

```bash
cdod tests/cases/12_xor_neural_net.cdod -o /tmp/xornn && /tmp/xornn
```

## 10. Pendências conhecidas

Sem implementação de codegen ainda (nenhum teste os exercita):

- `IntrinsicCall`/`IntrinsicStmt` — `len`/`cap`/`width`/`height`/`stride`/
  `c_unpack`/`c_str`/`concat`/`fmt`/`print`/`clear`/`resize`/`reserve`/
  `push`/`push_str`/`pop`/`swap_remove` (ver `grammar.ebnf`).
- `parallel` + `?:`/`?` usando `stdatomic.h` pra propagar erro sem
  quebrar a região OpenMP (mencionado em `specs.md`).
- Junção/propagação de erro estruturada entre threads de `spawn`.
- `buffer(N)`/`slice(N)` para N>2 dimensões (o padrão está desenhado,
  só não implementado — `codegen_design.md §7`).
- `-c`/build completo ainda dependem de um `cc`/`clang` real instalado no
  `$PATH` (ou apontado via `--cc=`); não há driver de link incremental.
