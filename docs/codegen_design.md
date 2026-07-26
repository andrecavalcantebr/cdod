# Geração de Código (codegen) — CDOD → C23

> Documento interno do compilador (como cada construto vira C23). Para
> escrever `.cdod`, ver [`MANUAL.md`](MANUAL.md).

Este documento desenha a etapa `Ast* -> C23` do pipeline (ver
`architecture.md`). **Implementado em `src/codegen.c`**, cobrindo os 11
arquivos de `tests/cases/*.cdod` (`cdod -S arquivo.cdod` gera o C23; os 11
casos foram verificados de ponta a ponta — `-S` seguido de compilação real
com `gcc -std=c2x` e execução do binário, exceto o teste 02, que referencia
símbolos externos fictícios (`raylib`/`matlab`) só verificados por inspeção
textual). Duas diferenças em relação ao desenho original, decididas durante
a implementação, estão registradas nas seções 2 e 5.8 abaixo. `driver.c`
(orquestração do backend para `-c`/build completo) também está
implementado — ver `architecture.md`.

## 1. Estratégia geral

`codegen(Ast *ast) -> Buffer` gera C23 em **duas passagens** sobre os
`TopLevelItem`:

- **Passagem 1 (coleta, sem emitir texto)**: registra `import`/`import_c`
  (para `#include` deduplicado e mangling de módulo), `extern{}` (nomes que
  não devem ser mangled), `variant` (tipos/casos), assinaturas de função
  (para resolver overload), e `struct Ident {...}` reconhecidos dentro de
  ilhas C (necessário para `soa` e `alloc`).
- **Passagem 2 (emissão, ordem-fonte)**: escreve em 3 buffers concatenados
  no fim — `prologue_buf` (`#include`s + `typedef`/`struct`/`union` gerados,
  emitidos sob demanda e memoizados por nome mangled), `protos_buf` (funções
  `static` hoisted: lambdas nomeadas, cleanups de `defer`/`spawn` — sempre
  antes de quem as usa), `body_buf` (corpo principal com `#line`
  intercalado).

O codegen mantém sua própria **pilha de escopos leve**
(`Vec<Map<Str,TypeNode*>>`), empilhada/desempilhada por `Block`. Não é
análise semântica completa — é o mínimo para resolver overload (09),
dispatch de `alloc` (05/07/11), shape de `matrix[...]` (07), decidir se um
`foreach`/`?:` opera sobre coleção `soa` (11), e variáveis livres capturadas
por `defer`/`spawn` (05).

## 2. Runtime C de suporte

**Desvio da implementação original desta seção**: o `Makefile` compila
`src/*.c` (wildcard plano) direto no binário do *compilador* `cdod` — se o
runtime dos programas *gerados* ficasse solto em `src/` como texto puro
propunha originalmente, `Arena`/`arena_alloc` colidiriam em nome com os
mesmos símbolos que `src/core.h`/`core.c` já usam internamente no próprio
compilador (mesmo processo de build). Layout real, decidido com o usuário:

```plain
inc/cdod.h                    - header publico UNICO: Arena, init_arena,
                                 reset_arena, arena_alloc, CdodError,
                                 alias "arena" (typedef Arena arena;)
src/runtime/cdod_runtime.c    - implementacao, compilada separada do
                                 compilador via Makefile (obj/runtime/),
                                 empacotada em libcdod.a (`ar rcs`)
```

Programas gerados fazem `#include "cdod.h"` no prólogo; compilação manual
(antes de `driver.c` existir): `gcc -std=c2x -I inc saida.c -L. -lcdod -lm
-o prog` (mais `-lpthread`/`-fopenmp` quando `spawn`/`parallel` aparecem).

```c
typedef struct ArenaBlock { unsigned char *base; size_t cap; size_t used; struct ArenaBlock *next; } ArenaBlock;
typedef struct Arena { ArenaBlock *head; ArenaBlock *tail; } Arena;
typedef Arena arena;   /* alias minúsculo: `arena` no .cdod é C_Type puro, zero lógica extra no parser */

void  init_arena(Arena *a);
void  reset_arena(Arena *a);   /* memset [base,base+used) de cada bloco; libera todos exceto head; head->used=0 */
void *arena_alloc(Arena *a, size_t size, size_t align);   /* bump pointer; encadeia novo bloco (malloc) se estourar — nunca realloc, ponteiros ficam estáveis */
```

**Decisão-chave**: o dispatch "inteligente" de `alloc(&a, Tipo, dims...)`
(buffer simples vs matriz vs soa vs map) vive inteiramente no *codegen*, não
na runtime — `arena_alloc` é só um primitivo bump-allocator burro. Bate com
a spec: *"não existem alloc_soa/alloc_matrix/alloc_map... o transpilador
sabe qual metadado inicializar só olhando o tipo declarado"*.

**Sem containers genéricos void\*/macro**: cada instanciação concreta
(`buffer f32`, `map i32,f32`, `soa Particle`...) gera seu próprio
struct/typedef monomorfizado, memoizado por nome mangled. Mais código C
gerado, mas tipagem forte real e nada de macro X-macro — coerente com o
objetivo educacional do projeto.

Fora de escopo (sem teste que exercite): runtime para `push`/`pop`/
`resize`/`reserve`/`clear`/`swap_remove`/`concat`/`fmt`/`c_str`.

## 3. Name mangling — esquema único

Uma primitiva `mangle_type(TypeNode) -> Str`, reusada por overload/import/
variant/tipos compostos. Ordem canônica fixa de modificadores (independente
da ordem no source, já que são ortogonais):
`error → optional → soa (fundido com buffer|slice) → elemento`.

| Combinação | Token | Exemplo |
| --- | --- | --- |
| primitivo | grafia CDOD | `i32`, `f32` |
| `error T` | `err_<T>` | `err_i32` |
| `optional T` | `opt_<T>` | `opt_f32` |
| `error optional T` | `erropt_<T>` | `erropt_ui64` |
| `buffer T` / `buffer(2) T` | `buf_<T>` / `buf2_<T>` | `buf_f32` |
| `slice T` / `slice(2) T` | `slice_<T>` / `slice2_<T>` | `slice_f32` |
| `soa`+`buffer` struct | `soabuf_<Struct>` | `soabuf_Particle` |
| `soa`+`slice` | `soaslice_<Struct>` | `soaslice_Particle` |
| `map K,V` | `map_<K>_<V>` | `map_i32_f32` |
| `(T1,T2)` | `tuple_<T1>_<T2>` | `tuple_f32_f32` |

Modificadores concatenam com `_` na ordem canônica: `error buffer soa
Particle` e `soa buffer error Particle` (qualquer permutação) →
sempre `err_soabuf_Particle`.

- **Import**: `<módulo>_<função>`, módulo = string literal de `import`
  (não o alias) sanitizada. `mat.filter(...)` → `matlab_filter(...)`.
- **Variant**: construtor `<Variant>_<Case>`, tag `<Variant>_Tag_<Case>`,
  payload `<Variant>_<Case>_Payload`.
- **Overload**: `<nome>_<mangle(p1)>_..._<mangle(pN)>`.
- **Lambda anônima**: `__cdod_lambda_<N>`, contador sequencial por unidade
  de tradução.
- **Namespace reservado**: todo identificador gerado usa prefixo
  `__cdod_`/`cdod_`; requisito cross-cutting sobre o léxico (fora deste
  documento, mas a registrar): identificadores de usuário não podem começar
  com `__`, para blindar o mangling contra colisão.

## 4. Injeção de `#line`

```pseudo
emit_item(item):
    if item é ilha C pura (C_TopLevel/C_Statement) e não reescrita:
        se item.line != last_line + 1: emitir "#line item.line \"<file>\""
        emitir texto bruto; last_line = item.line
    senão (qualquer açúcar CDOD — variant/error/defer/soa/ternário/foreach/...):
        emitir "#line item.line \"<file>\"" sempre (expande N linhas != 1)
        emitir código gerado
        forçar o PRÓXIMO item também a emitir #line (contagem diverge dali em diante)
```

Código C puro contíguo (teste 01) não ganha `#line` redundante linha a
linha; qualquer item de origem CDOD sempre ancora com `#line` antes de si e
força resync no item seguinte. Contrato de AST: todo `Statement`/
`TopLevelItem` carrega `int line` (1-based, linha inicial no `.cdod`).

## 5. Construtos, ordem 01→11

### 5.1 — `01_hello_c.cdod` (passthrough puro)

Nenhuma lógica além de §4. AST: `C_TopLevelNode{Str raw_text; int line}` —
o parser captura o span de bytes bruto (não retokeniza) para preservar
formatação exata.

```c
#line 1 "01_hello_c.cdod"
#include <stdio.h>
int main(void) {
    printf("hello from plain C23 island\n");
    return 0;
}
```

Runtime chamado: nenhum.

### 5.2 — `02_import_extern.cdod`

AST: `ImportDeclNode{Str module_lit, Str alias}`, `ImportCDeclNode{bool
angled, Str header}`, `ExternBlockNode{ExternItemNode[]}`,
`ExternItemNode{kind TYPE|FUNC, Str name, Str raw_sig}`. Requisito
adicional: `C_Expression` reconhece a forma pontual `Identifier "."
Identifier "(" args ")"` — o parser não trata toda expressão C como texto
opaco (mesmo requisito reaparece em 5.5 e 5.11).

Codegen:

- `import "matlab" as mat;` / `import_c <stdio.h>;` / `import_c
  "raylib.h";` → nenhum código emitido na posição original (viram registros
  na Passagem 1); `import_c` alimenta `#include <stdio.h>` /
  `#include "raylib.h"` no prólogo, deduplicados.
- `extern { type GLFWwindow; void glClear(...); int glfwInit(void); }` →
  zero código gerado; só popula o conjunto "não-mangle".
- `mat.filter(matrix, coef);` → lookup `mat` no import-table → módulo
  `matlab` → `matlab_filter(matrix, coef);` (mangling de §3).

Runtime chamado: nenhum.

### 5.3 — `03_types_tuples.cdod`

AST: `TypeNode{modifiers: bitset{ERROR,OPTIONAL,SOA,BUFFER,SLICE}, dim:int,
elem_kind: IDENT|MAP|STRING|TUPLE|C_TYPE, elem: union{...}}`.
`VarDeclNode{TypeNode*, bool is_ptr, Str name, Expr* init, int line}`.
`TupleDestructureNode{(TypeNode,Str)[] bindings, Expr* rhs, int line}`.

Tabela fixa de primitivos (substituição textual direta, sem struct
gerado):

| CDOD | C | CDOD | C |
| --- | --- | --- | --- |
| `i8..i64` | `int8_t..int64_t` | `ui8..ui64` | `uint8_t..uint64_t` |
| `i128`/`ui128` | `_BitInt(128)`/`unsigned _BitInt(128)` | `f16..f128` | `_Float16.._Float128` |

- `i32 count;` → `int32_t count;`
- `error i32 safe_div_result;` →
  
  ```c
  typedef struct { bool is_err; union { int32_t value; CdodError error; }; } cdod_err_i32;
  cdod_err_i32 safe_div_result;
  ```

- `optional f32 maybe_value_result;` →
  
  ```c
  typedef struct { bool has_value; float value; } cdod_opt_f32;
  ```

- `error optional ui64 risky_lookup_result;` (canônico `erropt_ui64`) →
  
  ```c
  typedef struct { bool is_err; union { struct { bool has_value; uint64_t value; } ok; CdodError error; } as; } cdod_erropt_ui64;
  ```

- `slice f32 samples;` →
  
  ```c
  typedef struct { float *ptr; size_t len; ptrdiff_t stride; } cdod_slice_f32;   /* stride=1 por padrão */
  ```

  (stride generalizado desde já — necessário em 5.7 para colunas de matriz
  não-contíguas.)
- `slice(2) f32 grid;` →
  
  ```c
  typedef struct { float *ptr; size_t len; size_t width; size_t height; size_t stride; } cdod_slice2_f32;
  ```

- `(f32, f32) origin;` → `typedef struct { float _0; float _1; } cdod_tuple_f32_f32; cdod_tuple_f32_f32 origin;`
- `map i32, f32 scores;` → `typedef struct { int32_t *keys; float *values; bool *occupied; size_t len; size_t cap; } cdod_map_i32_f32;`
- `(f32 ox, f32 oy) = origin;` (TupleDestructure) → `float ox = origin._0; float oy = origin._1;`
- `string` é açúcar resolvido, antes da geração de tipo, para `slice char`
  (dim=1); o codegen também emite, uma única vez,
  `typedef cdod_slice_char string;` no prólogo, para leitura amigável.

Runtime: nenhum ainda (só definição de tipos); `CdodError` vem de
`cdod_runtime.h`.

### 5.4 — `04_variant.cdod`

AST: `VariantDeclNode{Str name, VariantCaseNode[] cases, int line}`,
`VariantCaseNode{Str name, FieldNode[] fields}` (fields pode ser vazio,
caso `Empty()`).

```c
variant Shape { Circle(f32 radius); Rectangle(f32 width, f32 height); Triangle(f32 base, f32 height, f32 angle); Empty(); }
```

→

```c
typedef enum { Shape_Tag_Circle, Shape_Tag_Rectangle, Shape_Tag_Triangle, Shape_Tag_Empty } Shape_Tag;
typedef struct { float radius; } Shape_Circle_Payload;
typedef struct { float width; float height; } Shape_Rectangle_Payload;
typedef struct { float base; float height; float angle; } Shape_Triangle_Payload;
/* Empty: sem payload struct — 0 campos */
typedef struct {
    Shape_Tag tag;
    union { Shape_Circle_Payload Circle; Shape_Rectangle_Payload Rectangle; Shape_Triangle_Payload Triangle; } as;
} Shape;
static inline Shape Shape_Circle(float radius)              { return (Shape){.tag=Shape_Tag_Circle,    .as.Circle={radius}}; }
static inline Shape Shape_Rectangle(float width,float height){ return (Shape){.tag=Shape_Tag_Rectangle, .as.Rectangle={width,height}}; }
static inline Shape Shape_Triangle(float base,float height,float angle){ return (Shape){.tag=Shape_Tag_Triangle, .as.Triangle={base,height,angle}}; }
static inline Shape Shape_Empty(void)                        { return (Shape){.tag=Shape_Tag_Empty}; }
```

Nomes (enum tag / construtor / payload) seguem §3. Runtime: nenhum (structs
puros).

### 5.5 — `05_arena_defer_spawn.cdod`

AST adicional: `DeferStmtNode{Expr* tag_or_target (opcional), DeferBody
body, int line}` onde `DeferBody = Empty | Block | Statement`.
`SpawnStmtNode{Block body, int line}`. Requisito: o parser também expõe
referências a identificadores soltos dentro de ilhas `C_Statement`/
`C_Expression` (generalização do requisito de 5.2), necessário para o
codegen calcular variáveis livres capturadas por `defer`/`spawn`.

`arena`/`init_arena`/`reset_arena` **não são construtos CDOD especiais** —
`arena` é só `typedef Arena arena;` do runtime (§2), então passam por
`VarDecl`/`C_Statement` normal, sem lógica extra no codegen.

**`defer`, 3 formas — mecanismo: `__attribute__((cleanup()))`** (GCC/Clang),
não o truque clássico de `for`-macro (`for(int i=(init,0); !i;
(i+=1,cleanup))`), que não executa o cleanup em `return` antecipado — a
spec exige *"o código é injetado no momento do retorno da função"*, e
`cleanup` roda em qualquer saída de escopo, inclusive `return`.

Semântica de **snapshot**: valores capturados no ponto da declaração
`defer` (não relidos na hora do cleanup) — bate com *"o valor dos
ponteiros o será naquele momento"*.

- **Caso 1 — atalho `defer(&a);`** (`body` vazio, `tag_or_target` tem tipo
  `Arena*` resolvido pela tabela de símbolos do codegen):

  ```c
  static void __cdod_defer1_cleanup(Arena **p) { reset_arena(*p); }
  Arena *__cdod_defer1 __attribute__((cleanup(__cdod_defer1_cleanup))) = &a;
  ```

- **Caso 2 — `defer(snapshot) { bloco }`**: `snapshot` não resolve a
  símbolo declarado (lookup falha na tabela do codegen) → tratado como
  tag/rótulo só para nomear os símbolos gerados
  (`__cdod_defer_snapshot_N`), sem efeito de runtime. Variáveis livres do
  bloco (`pa`) são descobertas varrendo os identificadores referenciados
  dentro do `Block` e cruzando com a pilha de escopos ativa (§1):
  
  ```c
  typedef struct { Arena *pa; } __cdod_defer_snapshot_env;
  static void __cdod_defer_snapshot_cleanup(__cdod_defer_snapshot_env *e) {
      int32_t *buf = alloc(e->pa, i32, 100);   /* expandido normalmente pelas regras de alloc de 5.5/5.7 */
      buf[0] = 42;
  }
  __cdod_defer_snapshot_env __cdod_defer2_env = { .pa = pa };
  __cdod_defer_snapshot_env *__cdod_defer2 __attribute__((cleanup(__cdod_defer_snapshot_cleanup))) = &__cdod_defer2_env;
  ```

- **Caso 3 — `defer printf(...);`** (`DeferBody = Statement`, sem
  `tag_or_target`): mesmo mecanismo de captura de variáveis livres (aqui
  nenhuma), função estática mínima:
  
  ```c
  static void __cdod_defer3_cleanup(void *unused) { (void)unused; printf("cleanup simples de uma linha\n"); }
  int __cdod_defer3 __attribute__((cleanup(__cdod_defer3_cleanup))) = 0;
  ```

**Ordem LIFO**: garantida automaticamente por C — variáveis com `cleanup`
são destruídas em ordem reversa de declaração no mesmo bloco; como o
codegen emite a declaração de cleanup exatamente na posição textual do
`defer`, LIFO sai de graça.

**`spawn { bloco }`** → thread real via `<threads.h>` (C11/C23 padrão), não
placeholder síncrono:

```c
typedef struct { /* variáveis livres do bloco */ } __cdod_spawn1_env;
static int __cdod_spawn1(void *_arg) {
    __cdod_spawn1_env *e = (__cdod_spawn1_env*)_arg;
    printf("executando em uma tarefa spawned\n");
    free(e);
    return 0;
}
__cdod_spawn1_env *__cdod_spawn1_arg = malloc(sizeof(*__cdod_spawn1_arg));
*__cdod_spawn1_arg = (__cdod_spawn1_env){ /* captura por valor */ };
thrd_t __cdod_thread1;
thrd_create(&__cdod_thread1, __cdod_spawn1, __cdod_spawn1_arg);
thrd_detach(__cdod_thread1);
```

Captura vai para `malloc` (não arena/stack) porque a thread pode sobreviver
ao escopo que a criou; a própria função spawnada dá `free`.

**Pendência**: junção/erro estruturado de `spawn` (join points, propagação
de erro entre threads) não é definida pela spec nem exercitada em teste
algum — fora deste documento.

Runtime chamado: `init_arena`, `reset_arena` (arena.h),
`thrd_create`/`thrd_detach` (`<threads.h>` padrão).

### 5.6 — `06_foreach_apply_parallel.cdod`

AST: `ForeachStmtNode{ParallelModNode* opt, ForeachBindingNode binding,
Expr* collection, Block* body, int line}`; `ForeachBindingNode =
Simple{TypeNode*, bool is_ptr, Str name} | Tuple{(TypeNode*,Str)[]}`;
`ApplyStmtNode{ParallelModNode* opt, Expr* collection, LambdaExprNode
lambda, int line}`; `ParallelModNode{bool has_reduce, Str op, Str var}`.

`foreach (f32 x : data) { total = total + x; }` sobre `buffer f32 data` →

```c
for (size_t __i0 = 0; __i0 < data.len; __i0++) {
    float x = data.ptr[__i0];
    total = total + x;
}
```

Com `parallel(reduce: + total)` prefixado:

```c
#pragma omp parallel for reduction(+:total)
for (size_t __i0 = 0; __i0 < data.len; __i0++) {
    float x = data.ptr[__i0];
    total = total + x;
}
```

(`ParallelMod` sem `reduce` → só `#pragma omp parallel for` sem cláusula.)

`foreach ((i32 key, f32 val) : scores)` sobre `map i32, f32 scores` →

```c
for (size_t __i0 = 0; __i0 < scores.cap; __i0++) {
    if (!scores.occupied[__i0]) continue;
    int32_t key = scores.keys[__i0];
    float val = scores.values[__i0];
    printf("%d -> %f\n", key, val);
}
```

`apply(data, (f32 x){ return x*2.0f; });` → lambda hoisted (§5.9) + laço:

```c
static float __cdod_lambda_1(float x) { return x * 2.0f; }
for (size_t __i0=0; __i0<data.len; __i0++) { data.ptr[__i0] = __cdod_lambda_1(data.ptr[__i0]); }
```

`apply(data, (f32 x, i32 i){ return x + i; });` — aridade decide: 1 param =
mapeia elemento sobre si mesmo; 2 params = segundo é o índice `i32` (cast
de `__i0`):

```c
static float __cdod_lambda_2(float x, int32_t i) { return x + i; }
for (size_t __i0=0; __i0<data.len; __i0++) { data.ptr[__i0] = __cdod_lambda_2(data.ptr[__i0], (int32_t)__i0); }
```

Runtime: nenhuma função nova; usa campos já definidos em §5.3.

### 5.7 — `07_matrix_slicing.cdod`

Decisão que generaliza o struct 1D de §5.3: `cdod_slice_T` sempre carrega
`stride` (default 1 quando contígua), mesmo para o caso "1D sem
`DimSpec`" — necessário porque uma fatia de **coluna** de uma matriz
(`matrix[:, 2]`) tem dimensão-de-tipo 1 (é só uma `slice f32`) mas não é
contígua (elementos espaçados por `matrix.stride`). Sem esse campo, colunas
não seriam representáveis pelo mesmo tipo `slice f32` que linhas.

```c
typedef struct { float *ptr; size_t len; ptrdiff_t stride; } cdod_slice_f32;   /* stride=1 por padrão */
typedef struct { float *ptr; size_t len; size_t cap; size_t width; size_t height; size_t stride; } cdod_buf2_f32;
```

(Generalização para `DimSpec` N>2: `shape[CDOD_MAX_DIMS]`/
`strides[CDOD_MAX_DIMS]` seguindo o mesmo padrão — não exercitado em nenhum
teste, fica como nota de extensão, não bloqueia N=2.)

`buffer(2) f32 matrix = alloc(&a, f32, 10, 10);` →

```c
cdod_buf2_f32 matrix;
matrix.ptr = (float*)arena_alloc(&a, sizeof(float)*10*10, alignof(float));
matrix.len = 100; matrix.cap = 100; matrix.width = 10; matrix.height = 10; matrix.stride = 10;
```

Indexação/fatiamento (todos O(1), sem alocar, computados inline — exige que
o codegen conheça o `TypeNode` de `matrix` via sua tabela de símbolos, §1):

| CDOD | C gerado |
| --- | --- |
| `matrix[3, 2]` | `matrix.ptr[3 * matrix.stride + 2]` |
| `matrix[3, :]` (linha) | `(cdod_slice_f32){ .ptr = &matrix.ptr[3*matrix.stride], .len = matrix.width, .stride = 1 }` |
| `matrix[:, 2]` (coluna) | `(cdod_slice_f32){ .ptr = &matrix.ptr[2], .len = matrix.height, .stride = matrix.stride }` |
| `matrix[2:5, 0]` (range dim0, índice dim1) | `(cdod_slice_f32){ .ptr = &matrix.ptr[2*matrix.stride + 0], .len = 5-2, .stride = matrix.stride }` |

AST: `SliceOrIndexExprNode{ Str base, DimAccess[] dims, int line }`,
`DimAccess = Index{Expr*} | Range{Expr* lo, Expr* hi} | Full{}` (`:`
sozinho).

Runtime: nenhum, só `arena_alloc`.

### 5.8 — `08_error_optional_ternary.cdod`

Mecanismo: **statement-expression GNU** (`({ ... })`, suportado por
GCC/Clang), incluindo `return` dentro dela — válido em GCC/Clang: um
`return` dentro de uma statement-expression retorna imediatamente da função
real, sem produzir valor. Isso unifica `? :` e `?` num único mecanismo.

AST: `TaggedTernaryExprNode{Expr* operand, Expr* success_opt (NULL =
propagação), Expr* fallback_opt, int line}`; `FunctionDeclNode` expõe
`TypeNode* return_type` para o codegen saber como construir o valor de
retorno na propagação.

Regra de emissão: se `operand` é um identificador simples já materializado
(ex: `maybe`), usa ternário C puro (sem side-effect duplicado); caso
contrário (chamada de função, expressão complexa) usa um temporário dentro
de `({...})` para não avaliar `operand` duas vezes.

```c
i32 x = safe_div(10, 2) ? : -1;
```

→

```c
int32_t x = ({ cdod_err_i32 __t1 = safe_div(10, 2); __t1.is_err ? -1 : __t1.value; });
```

```c
i32 y = safe_div(10, 0) ?;   /* propagação, sem : */
```

→ dentro de uma função com retorno `error T`:

```c
StepResult r = ({ cdod_err_StepResult __t3 = some_call(); if (__t3.is_err) return (cdod_err_StepResult){.is_err=true, .error=__t3.error}; __t3.value; });
```

```c
f32 v = maybe ? : 0.0f;   /* maybe é identificador simples: sem temporário */
```

→

```c
float v = maybe.has_value ? maybe.value : 0.0f;
```

**Convenção provisória explícita**: quando o `?` bare de propagação ocorre
dentro de uma função cujo retorno não é ele mesmo `error`/`optional` (como
`main() -> int`, caso do teste 08), não há um valor error-wrapped natural a
devolver — a spec não cobre esse caso. Decisão de MVP: gera `return -1;`
(convenção simples "código de erro genérico"), documentada como tal — não
uma lacuna aberta.

Runtime: nenhuma função nova, só os structs de §5.3.

**Extensão descoberta durante a implementação — `return` dentro de função
`error`/`optional`**: esta seção original só cobria o desempacotamento no
*chamador* (via `?:`/`?`); faltava a regra do lado de quem *produz* o
valor. `tests/cases/08_error_optional_ternary.cdod:4-10` (`safe_div`) e
`10_full_program.cdod:17-32` (`simulate`) usam um segundo padrão: declarar
a variável já com o tipo de retorno (`error i32 result;`, sem
inicializador) para o caminho de erro, e uma variável do tipo *desembrulhado*
(`StepResult ok_result;`) para o caminho de sucesso, ambas simplesmente
`return`adas. Regra implementada (`rewrite_return_if_wrapped` +
tratamento de `VarDecl` sem `init` em `codegen.c`):

- `error T nome;` / `optional T nome;` **sem inicializador** → o próprio
  `VarDecl` já constrói o caminho de erro/ausente:
  `cdod_err_T nome = (cdod_err_T){.is_err=true};` (`.has_value=false` no
  caso `optional`-puro; payload de erro fica zerado — nenhum teste
  constrói uma `CdodError` real).
- `return <expr>;` dentro do corpo: se `<expr>` já tem exatamente o tipo
  de retorno da função (caso acima), passa direto; senão (identificador do
  tipo desembrulhado, ou qualquer expressão crua como `return a / b;`) é
  tratado como o caminho de sucesso e reescrito pra
  `return (cdod_err_T){.is_err=false, .value=<expr>};`.
- `return` dentro de função com retorno simples (`main`, ou qualquer
  `FunctionDecl` sem `error`/`optional`) nunca é tocado — passa cru, sem
  interferir na convenção provisória acima.

(`10_full_program.cdod:26` tinha `StepResult err_result;` sem o modificador
`error`, idêntico em tipo a `ok_result` — ambíguo por tipo puro. Corrigido
pra `error StepResult err_result;`, mesmo padrão de `08`.)

**Correção de mangling não coberta pelo mangling puro**: `TaggedTernaryExprNode.operand`
sempre chega ao codegen como texto cru (`C_Expr`, um só fragmento) — o tipo
do operando é inferido (`infer_operand_type`) só nos dois formatos que os
11 testes exercitam: identificador simples já na tabela de escopos, ou
`nome_de_funcao(args)` onde `nome_de_funcao` tem exatamente 1 assinatura
registrada (sem overload). Caso mais geral (overload no operando do `?`)
não é coberto.

**Pendência** (fora deste documento): interação `parallel` + `?:`/`?`
usando `stdatomic.h` para propagar erro sem quebrar a região OpenMP
(mencionada na spec) não é exercitada por nenhum dos 11 testes.

### 5.9 — `09_lambda_overload.cdod`

AST: `LambdaExprNode{FieldNode[] params, Block* body, int line}` (sem
sintaxe de captura — `LambdaExpr` na EBNF não tem clausura, então não há
problema de variável livre aqui, diferente de `defer`/`spawn`).
`FunctionDeclNode{Str name, ParamNode[] params, TypeNode* ret, Block*
body}` com registro em `Map<Str,FunctionSig[]>` na Passagem 1 (§1).

**Lambdas** são sempre hoisted para `protos_buf` como função `static`
nomeada `__cdod_lambda_N`, e o local de uso vira o ponteiro de função:

```c
i32 (*fn)(i32, i32) = (i32 a, i32 b){ return a * b; };
```

→ (em `protos_buf`) `static int32_t __cdod_lambda_1(int32_t a, int32_t b) { return a * b; }`
→ (em `body_buf`) `int32_t (*fn)(int32_t, int32_t) = __cdod_lambda_1;`

**Overload** — mangling de §3 aplicado a cada `FunctionDecl`:

```c
i32 add(i32 a, i32 b) { return a + b; }
f32 add(f32 a, f32 b) { return a + b; }
i32 add(i32 a, i32 b, i32 c) { return a + b + c; }
```

→

```c
static int32_t add_i32_i32(int32_t a, int32_t b) { return a + b; }
static float   add_f32_f32(float a, float b) { return a + b; }
static int32_t add_i32_i32_i32(int32_t a, int32_t b, int32_t c) { return a + b + c; }
```

**Resolução no call-site** — reusa a tabela de símbolos do codegen (§1) +
regra de inferência de literal:

| forma do literal | tipo inferido |
| --- | --- |
| `123` | `i32` |
| `123L`/`123l` | `i64` |
| `1.0` (sem sufixo) | `f64` |
| `1.0f`/`1.0F` | `f32` |
| identificador | tipo já conhecido pela tabela de escopos |

`add(1, 2)` → arity 2, args `(i32,i32)` → `add_i32_i32(1, 2)`. `add(1.0f,
2.0f)` → `add_f32_f32(1.0f, 2.0f)`. `add(1, 2, 3)` → arity 3, único
candidato → `add_i32_i32_i32(1, 2, 3)`. Ambiguidade/nenhum candidato → erro
de diagnóstico (via `diagnostics.h`, fora do escopo do codegen em si, mas o
codegen deve chamar o reportador em vez de silenciosamente escolher um).

Runtime: nenhum.

### 5.10 — `10_full_program.cdod` (integração)

Confirma que nenhuma regra nova é necessária — só a composição das
anteriores, na ordem: `import_c` (§5.2) → `struct Particle` registrado no
pré-passe (§5.11) → `variant StepResult` (§5.4) → `error StepResult`
combinando §5.3 (`cdod_err_StepResult` envolvendo o tipo `StepResult`
gerado por §5.4, não um primitivo) → `arena`/`defer(&a)` (§5.5) →
`parallel(reduce: + total_speed) foreach (Particle *p : particles)` sobre
`buffer soa Particle` (§5.6 + §5.11, view SoA) → `simulate(...) ? :
(StepResult){0}` (§5.8; aqui `operand` é uma chamada, não identificador
simples, então usa temporário `({...})`; o fallback `(StepResult){0}` é um
compound literal, passa direto no ramo `:`).

Único ponto de atenção: `error T` deve ser genérico sobre `T` (primitivo
OU tipo composto gerado como `StepResult`) — `mangle_type`/geração de
`cdod_err_<T>` é recursiva sobre `TypeNode`, então funciona igual para
`TypeNode{elem_kind=IDENT, elem.ident="StepResult"}` e para `i32`, sem
mudança adicional.

### 5.11 — `11_soa.cdod`

O construto mais delicado.

**Pré-requisito de AST**: o parser deve, dentro de `C_TopLevel`, reconhecer
especificamente a forma `struct Ident { CampoTipo CampoNome; ... };` (sem
precisar entender C completo) e produzir, além do span bruto (para
passthrough em 5.1), um nó adicional `RecognizedStructDeclNode{Str name,
(Str type, Str field)[] fields}` registrado no pré-passe (§1). Sem isso o
codegen não sabe os campos de `Particle` para transpor em SoA. (Mesmo
padrão de "ilha com reconhecimento pontual" de §5.2/§5.5.)

**Struct SoA gerado** para `buffer soa Particle`:

```c
typedef struct { float *x; float *y; float *vx; float *vy; size_t len; size_t cap; } cdod_soabuf_Particle;
```

`slice soa Particle` (visão, sem `cap`):

```c
typedef struct { float *x; float *y; float *vx; float *vy; size_t len; } cdod_soaslice_Particle;
```

**Alocação** — uma única `arena_alloc` (evita fragmentação), campos
calculados por deslocamento estático (o codegen já sabe os 4 campos e seus
tamanhos vindos do `RecognizedStructDeclNode`):

```c
buffer soa Particle particles = alloc(&a, Particle, 100);
```

→

```c
cdod_soabuf_Particle particles;
{
    unsigned char *__base = (unsigned char*)arena_alloc(&a, 100*(sizeof(float)*4), alignof(float));
    particles.x  = (float*)(__base + 0*100*sizeof(float));
    particles.y  = (float*)(__base + 1*100*sizeof(float));
    particles.vx = (float*)(__base + 2*100*sizeof(float));
    particles.vy = (float*)(__base + 3*100*sizeof(float));
    particles.len = 100; particles.cap = 100;
}
```

**Fatiamento** `slice soa Particle view = particles[0:50];` →

```c
cdod_soaslice_Particle view = (cdod_soaslice_Particle){
    .x = particles.x + 0, .y = particles.y + 0, .vx = particles.vx + 0, .vy = particles.vy + 0, .len = 50 - 0
};
```

**`foreach (Particle *p : particles)` sobre coleção SoA** — struct "view"
por elemento, com um ponteiro por campo para o slot atual, e todo `p->campo`
do corpo do laço mecanicamente reescrito para `*p.campo` (o codegen detecta,
via sua tabela de escopos, que `p` está ligado a uma coleção `soa`, e faz
essa reescrita ao emitir o `Block` do foreach):

```c
typedef struct { float *x; float *y; float *vx; float *vy; } cdod_soaview_Particle;
```

```c
foreach (Particle *p : particles) {
    p->x = p->x + p->vx * dt;
    p->y = p->y + p->vy * dt;
}
```

→

```c
for (size_t __i0 = 0; __i0 < particles.len; __i0++) {
    cdod_soaview_Particle p = { .x=&particles.x[__i0], .y=&particles.y[__i0], .vx=&particles.vx[__i0], .vy=&particles.vy[__i0] };
    *p.x = *p.x + *p.vx * dt;
    *p.y = *p.y + *p.vy * dt;
}
```

(`p` é valor, não ponteiro — `p->campo` do C original é reescrito para
`*p.campo`, já que `campo` já é `float*`.)

**`soa Particle historico[100];`** (`SoaArrayDecl`, compile-time, sem
arena) — vira 4 arrays fixos nomeados com sufixo de campo:

```c
float historico_x[100];
float historico_y[100];
float historico_vx[100];
float historico_vy[100];
```

Se `historico` for depois usado em `foreach`, o mesmo mecanismo de
`cdod_soaview_Particle` se aplica, referenciando `&historico_x[i]` etc. —
codegen registra `historico` na tabela de símbolos como "array SoA fixo de
`Particle`, N=100", forma paralela à entrada de `buffer soa`.

**Canonicalização de ordem de modificadores** (reusa §3): `soa buffer
Particle` e `buffer soa Particle` geram o **mesmo** typedef
`cdod_soabuf_Particle` (memoizado por nome canônico, não pela grafia do
source). `error buffer soa Particle particulas_arriscadas;` → tipo
canônico `err_soabuf_Particle`:

```c
typedef struct { bool is_err; union { cdod_soabuf_Particle value; CdodError error; }; } cdod_err_soabuf_Particle;
cdod_err_soabuf_Particle particulas_arriscadas = (cdod_err_soabuf_Particle){.is_err=true};   /* ver regra unificada em §5.8 */
```

`optional soa buffer Particle particulas_talvez;` → análogo com
`cdod_opt_soabuf_Particle`.

Runtime chamado: só `arena_alloc`.

## 6. Resumo do contrato de AST (referência rápida)

| Necessidade | Onde é exigida | Nó/campo mínimo |
| --- | --- | --- |
| `int line` em todo `Statement`/`TopLevelItem` | §4 (`#line`) | universal |
| Span de texto bruto em ilhas C | 5.1 | `C_TopLevelNode.raw_text`, `C_StatementNode.raw_text` |
| Reconhecer `ident.ident(...)` dentro de C-expr | 5.2, 5.11 | nó `MemberCall`/`MemberAccess` mesmo dentro de "texto opaco" |
| Reconhecer identificadores livres dentro de C-stmt | 5.5 (defer/spawn) | mesma capacidade acima, generalizada |
| `TypeNode` com bitset de modificadores + dim | 5.3, 5.7, 5.11 | `{modifiers, dim, elem_kind, elem}` |
| Registro de `struct Ident{...}` mesmo sendo C puro | 5.5 (alloc por tipo), 5.11 (SoA) | `RecognizedStructDeclNode{name, fields[]}` |
| Registro de todas as assinaturas de função por nome | 5.9 | `Map<Str,FunctionSig[]>` (pré-passe) |
| `TypeNode* return_type` acessível durante emissão do corpo | 5.8 (propagação `?`) | contexto "função corrente" do codegen |

## 7. Pendências reais (fora do escopo decidido agora)

1. Runtime/codegen para `IntrinsicStmt`/`IntrinsicCall` (`push`, `pop`,
   `resize`, `clear`, `concat`, `fmt`, `c_str`, etc.) — sem caso de teste,
   já sinalizado como pendência pelo próprio `architecture.md`.
2. `parallel` + `?:`/`?` com `stdatomic.h` para propagação de erro
   lock-free dentro de região OpenMP — mencionado na spec, não exercitado
   por nenhum dos 11 arquivos.
3. Junção/erro estruturado de `spawn` (join, propagação de falha entre
   threads) — spec não detalha.
4. Generalização de `buffer(N)`/`slice(N)` para N>2 (`shape[]`/`strides[]`
   arrays) — o padrão está definido (§5.7) mas não testado, já que todos os
   casos usam N≤2.

## 8. Notas de implementação

Decisões tomadas durante o desenvolvimento, não previstas em detalhe pelas
seções acima:

- **`buffer T` 1D (dim<2, sem `soa`) não tinha struct definido em nenhum
  exemplo desta doc** (só `buffer(2)`/matriz e `soa buffer` tinham). Shape
  implementado, por analogia com o caso 2D descartando `width`/`height`/
  `stride`: `typedef struct { T *ptr; size_t len; size_t cap; } cdod_buf_T;`
  — usado por `06_foreach_apply_parallel.cdod` (`buffer f32 data`).
- **`alloc(&a, T, n)` quando o `VarDecl` tem `is_ptr=true` e o tipo NÃO tem
  nenhum modificador** (`i32 *buf = alloc(pa, i32, 100);`, teste 05) não é
  um `buffer` — vira um ponteiro cru simples:
  `int32_t *buf = (int32_t*)arena_alloc(pa, sizeof(int32_t)*(100),
  _Alignof(int32_t));`, e `buf[0] = 42;` indexa `buf` diretamente (sem
  `.ptr`/`.stride`), já que não há struct wrapper nesse caso.
- **Atributo `cleanup()` do GCC/Clang exige ponteiro pro TIPO DA VARIÁVEL
  GUARDADA, não pro tipo apontado** — como a variável é `env_t
  *__cdod_deferN`, a função de limpeza precisa receber `env_t **`, não
  `env_t *` (o exemplo original desta doc, §5.5 caso 2, estava com a
  assinatura errada — `gcc` rejeita com "incompatible pointer type").
  Implementado como `static void __cdod_deferN_cleanup(env_t **__pp) {
  env_t *e = *__pp; ... }`, preservando o resto do corpo igual ao
  desenhado (`e->campo`).
- **Identificadores livres de `defer`/`spawn` (§5.5) que só existem como
  texto cru** (ex: `arena *pa = &a;` nunca vira um `VarDecl` estruturado —
  cai em `C_Statement` puro, já que `TIPO *NOME =` não bate com nenhuma
  regra de `CDoDType`) não apareceriam na tabela de símbolos do codegen se
  nada fosse feito. Mitigado com um reconhecedor best-effort de padrão
  textual `IDENT ["*"] IDENT "="` aplicado a toda ilha C de statement
  única — registra `nome`/`tipo`/`is_ptr` na mesma tabela de símbolos
  usada pelo resto do codegen, o suficiente pros 11 testes.
- **Substituição de nomes primitivos (`i32`→`int32_t` etc.) também dentro
  de texto cru**, não só em `TypeNode` estruturado: `09_lambda_overload.cdod`
  tem `i32 (*fn)(i32, i32) = (lambda);` — a assinatura de ponteiro de
  função não bate com `CDoDType`/`FunctionDecl`, fica cru, mas contém
  nomes primitivos que precisam virar C real pra compilar. O mesmo scan
  que já reescrevia `p->campo` (SoA) e chamadas sobrecarregadas ganhou
  essa terceira reescrita.
- **Bug de parser encontrado por esta verificação** (não é do codegen):
  em `scan_block_level_fragments`/`scan_fragments_expr_level`
  (`src/parser.c`), ao tentar reconhecer um lambda especulativamente
  (`try_parse_lambda`), o fragmento raw *anterior* era fechado (`flush_raw`)
  usando a posição já avançada PELO lambda em caso de sucesso, duplicando
  o texto do lambda dentro do fragmento cru. Corrigido rebobinando a
  posição pro ponto antes da tentativa só para fechar o fragmento cru,
  depois retomando a posição real.
- **`FunctionDecl` sem corpo (protótipo, ex: `optional f32
  maybe_value(void);`)** precisa emitir ao menos a declaração
  (`cdod_opt_f32 maybe_value(void);`) — sem isso, qualquer chamador vira
  "função não declarada" em C23 (que removeu declaração implícita).
- Inferência de tipo de retorno de `LambdaExpr` (que não carrega tipo de
  retorno explícito na AST) usa o tipo do primeiro parâmetro como
  aproximação MVP — válido nos 3 usos de `09_lambda_overload.cdod`, mas
  não é inferência de tipo real.
