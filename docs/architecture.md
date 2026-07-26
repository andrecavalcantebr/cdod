# Arquitetura do CDOD — CLI e Pipeline

> Este documento cobre o pipeline/CLI do *compilador*. Para escrever
> `.cdod`, ver [`MANUAL.md`](MANUAL.md); para instalar/usar o binário, ver
> o [`README.md`](../README.md) na raiz do repositório.

## Interface de linha de comando

`cdod [opções] arquivo.cdod`

Segue a convenção gcc/clang: `-o` define a saída, e uma letra maiúscula
seleciona em qual estágio o pipeline deve parar (útil para depurar cada
fase isoladamente).

| Flag | Estágio | O que produz |
| :---: | :--- | :--- |
| `-T` | Lexer | Lista de tokens (tipo, lexema, linha:coluna) |
| `-A` | Parser | Dump da AST (árvore indentada ou s-expression) |
| `-S` | Codegen | Código C23 gerado (texto), com diretivas `#line` |
| `-c` | Backend | Delega ao `cc`/`clang` (via `system()`) para gerar `.o`, sem linkar |
| (nenhuma) | Completo | Lexer → Parser → Codegen → backend → executável |

Pra `-c`/build completo, o C gerado é gravado em `build/<nome>.c` antes de
chamar o backend — fica visível na árvore do projeto (não é um arquivo
temporário descartado), útil pra inspecionar o que o codegen produziu. O
backend é localizado via `-I <prefixo>/inc` e `-L <prefixo>` (link com
`libcdod.a`), onde `<prefixo>` é o diretório do projeto embutido em
build-time (`-DCDOD_PREFIX`, ver `Makefile`) — a ferramenta ainda não é
instalada em lugar nenhum, só roda a partir do próprio repositório.

`-o <arquivo>` grava a saída do estágio escolhido. Sem `-o`, cai em stdout
(estágios de debug) ou em nome derivado do input (build completo), igual
ao gcc.

Flags auxiliares para quando o essencial estiver funcionando: `-I <dir>`
(paths para headers usados em `import_c`/`extern`), `-v` (verbose, mostra
cada estágio rodando), `--cc=<clang|gcc>` (escolhe o compilador backend),
`-D`/`-O` repassados ao backend na etapa final.

Exemplos:

```bash
cdod -o tokens.txt -T main.cdod     # só lexer
cdod -o main.ast.txt -A main.cdod   # lexer + parser, dump da AST
cdod -o main.c -S main.cdod         # transpila, não compila
cdod -o main main.cdod              # pipeline completo -> binário "main"
```

## Pipeline (módulos)

Cada estágio é uma função pura que não conhece o estágio seguinte:

```plain
lexer:   char *fonte        -> Token[]
parser:  Token[]            -> Ast*     (não sabe nada de codegen)
codegen: Ast*               -> string C23 (+ #line)
driver:  decide onde parar, conforme a flag de estágio, e chama o
         compilador backend quando necessário
```

É essa separação estrita que viabiliza `-T`/`-A`/`-S`: cada flag apenas
executa até o estágio N e serializa a estrutura de dados daquele estágio.
Nenhum estágio deveria precisar importar o header do estágio seguinte.

## Estrutura de diretórios

```plain
cdod/
  docs/
    specs.md
    grammar.ebnf
    architecture.md
  src/
    core.h / core.c      - Arena/Str/Buffer, base de tudo (usado por todos os estágios)
    token.h              - enum TokenKind + struct Token (Token embute um Str de core.h)
    lexer.h / lexer.c    - tokenizer puro
    ast.h / ast.c        - nós da AST + construtores
    ast_dump.c           - serialização da AST p/ debug (-A), separado de ast.c
    parser.h / parser.c  - descida recursiva: Token[] -> Ast*
    codegen.h / codegen.c - Ast* -> C23 (implementado)
    diagnostics.h/.c     - erros com arquivo:linha:coluna, usado por todos
    driver.h / driver.c  - orquestra as flags de estágio e chama o backend
    main.c               - parsing de argv (CliOptions/parse_cli_args), chama driver_run
    runtime/
      cdod_runtime.c      - runtime C dos programas GERADOS (Arena/arena_alloc) -
                            unidade de build separada do compilador (evita colisão de
                            símbolos com core.c), empacotada em libcdod.a
  inc/
    cdod.h                - header público único do runtime acima (Arena, CdodError)
  tests/
    cases/*.cdod     - programas de teste
    README.md
  Makefile
  README.md
```

## Tipos básicos (linguagem e transpilador)

Os tipos que `specs.md` define pro programador CDOD (`arena`, `slice`,
`buffer`, `string` como alias de `slice char`) não são só pra quem
escreve `.cdod` — o **transpilador em si**, escrito em C, vai usar as
mesmas ideias por baixo, em vez do costume de `char*`/`malloc`/`realloc`/
`free` espalhado por `lexer.c`/`parser.c`/`ast.c`/`codegen.c`. Vivem
juntas em `src/core.h`/`core.c` — módulo mais de baixo nível que
`diagnostics.h/.c`, sem depender de token/AST/nada, pra todo o resto
poder depender dele. Um punhado de tipos pequenos e reaproveitados em
todo lugar (arena bump-allocator, view `{ptr,len}`, dono `{ptr,len,cap}`)
tende a simplificar
muito a geração de código — menos gerência de memória manual espalhada,
menos classe inteira de bug (use-after-free, double-free, `strlen()`
repetido) — e, como bônus, deixa aberto o caminho pra uma v2
auto-hospedada: reescrever o transpilador no próprio CDOD, já que ele
vai oferecer `arena`/`slice`/`buffer` nativamente.

```c
typedef struct {
    char  *base;
    size_t cap;
    size_t used;
} Arena;
/* bump allocator simples: alloc_arena() avança `used`, reset_arena()
   zera. Sem free() individual — mesmo modelo de specs.md. */

typedef struct {
    const char *ptr;
    size_t      len;
} Str;
/* view (slice de char) — não copia, não é dona. Usada no lugar de
   char*+strlen() em todo o lexer/parser: um Token, por exemplo, é uma
   Str com line/col grudados, apontando direto pro buffer fonte. */

typedef struct {
    char  *ptr;
    size_t len;
    size_t cap;
} Buffer;
/* dona da memória, alocada sobre uma Arena — usada no codegen pra
   montar a string C de saída sem realloc() manual. */
```

`Arena`/`Str`/`Buffer` acima são só a ideia — a definição exata vira
`src/core.h`/`core.c`. `token.h`, `ast.h` e os campos específicos de cada
nó (`ImportDecl`, `VariantDecl` etc., um por regra da `grammar.ebnf`)
ficam pra quando você escrever `src/` de fato — a partir daí o código é a
fonte de verdade, este documento não tenta mais acompanhar a definição
exata.

## Pendências conhecidas

- `IntrinsicCall`/`IntrinsicStmt` (`len`, `cap`, `width`, `height`,
  `stride`, `c_unpack`, `c_str`, `concat`, `fmt`, `print`, `clear`,
  `resize`, `reserve`, `push`, `push_str`, `pop`, `swap_remove`, em
  `grammar.ebnf`) ainda não têm nenhum caso em `tests/cases/`. Pode ficar
  pra quando fizer sentido gerar esses testes junto da implementação de
  cada `parse_X()` correspondente — não bloqueia o resto.
