# CDOD

CDOD é um transpilador de uma linguagem *Data-Oriented Design* estilo C
para C23. A linguagem-fonte **é C** — qualquer código C puro passa direto
pelo transpilador sem alterações — mas com um punhado de extensões
(arenas nativas, `error`/`optional`, `variant`, `soa`, `foreach`/`apply`
paralelo, lambdas, sobrecarga de função) pensadas pra deixar programas de
IA/científicos mais fáceis de escrever sem abrir mão do controle de
memória explícito que C oferece.

O `cdod` atua como um **"parser de ilhas"**: só reconhece as
palavras-chave/sintaxes da extensão; o resto do arquivo (`if`/`while`/
`for`/`switch`, structs, o que for) é C cru, reproduzido byte a byte no
C23 de saída — inclusive quando um construto CDOD aparece aninhado dentro
de controle de fluxo C comum. Diretivas `#line` mantêm mensagens de erro
do `gcc`/`clang` e sessões de `gdb` apontando pro `.cdod` original, não
pro C gerado.

Ver `docs/specs.md` para a motivação/design completo da linguagem.

## Build

```bash
make          # compila o binario ./cdod e a runtime ./libcdod.a
make dist     # empacota um pacote relocavel em dist/ (ver "Instalação" abaixo)
make clean    # remove tudo que os alvos acima geram (obj/, build/, dist/, ...)
```

Requer um `gcc`/`clang` com suporte a `-std=c2x` (C23). Sem dependências
externas além da libc.

Self-tests de desenvolvimento (não fazem parte da CLI documentada):

```bash
./cdod --core-selftest   # Arena/Str/Buffer (src/core.c)
./cdod --ast-selftest    # construtores da AST (src/ast.c)
```

## Uso

```
cdod [opções] arquivo.cdod
```

Uma letra maiúscula seleciona em qual estágio o pipeline deve parar (útil
pra depurar cada fase isoladamente); sem nenhuma, roda o pipeline
completo e gera um executável:

| Flag | Estágio | Saída |
| :---: | :--- | :--- |
| `-T` | Lexer | lista de tokens |
| `-A` | Parser | dump da AST |
| `-S` | Codegen | C23 gerado (texto, com `#line`) |
| `-c` | Backend | `.o` (via `cc`, sem linkar) |
| *(nenhuma)* | Completo | lexer → parser → codegen → backend → executável |

`-o <arquivo>` grava a saída (default: stdout nos estágios de debug, nome
derivado do input em `-c`/completo). Flags auxiliares: `-I <dir>`
(headers extras pra `import_c`/`extern`), `-v` (verbose), `--cc=<comando>`
(compilador backend, default `cc`), `-D...`/`-O...` (repassadas ao
backend). Ver `docs/architecture.md` para a referência completa da CLI.

Nos estágios `-c`/completo, o C gerado fica salvo em `build/<nome>.c` —
não é um arquivo temporário descartado, dá pra abrir e ler o que o
codegen produziu (e é exatamente esse arquivo que o backend compila).

### Exemplo rápido

```bash
./cdod -o main.c -S tests/cases/01_hello_c.cdod   # só transpila
./cdod tests/cases/00_hello.cdod -o /tmp/hello && /tmp/hello
```

### Demo: uma rede neural de verdade

`tests/cases/12_xor_neural_net.cdod` é um MLP 2-2-1 resolvendo XOR,
treinado com gradiente descendente manual — mistura C puro (laço de
época, `printf`) com CDOD de verdade (`arena`/`defer`, `buffer(2)` como
matriz de pesos, `variant`+`error` pro resultado do treino, `parallel
foreach`+`reduce`, `apply`). Compila com o backend real e **treina até
convergir**:

```bash
./cdod tests/cases/12_xor_neural_net.cdod -o /tmp/xornn && /tmp/xornn
```

## Instalação (`dist/`)

`make dist` gera um pacote relocável:

```
dist/
  bin/cdod          - o compilador
  include/cdod.h    - header do runtime dos programas GERADOS por cdod
  lib/libcdod.a     - implementação desse runtime (Arena/alloc)
  src/main.cdod     - hello-world pra testar a instalação
```

Copie a pasta `dist/` inteira pra onde quiser (outra máquina, `/opt/cdod`
etc.) e rode `dist/bin/cdod` direto — ele se localiza sozinho em runtime
(resolve `include/`/`lib/` relativos ao próprio caminho do binário, não
precisa reinstalar nem recompilar nada). Se preferir invocar só `cdod`
depois de adicionar `dist/bin` ao `$PATH` (em vez do caminho completo),
defina `CDOD_HOME` apontando pra `dist/` primeiro — nesse caso `argv[0]`
não carrega mais um caminho, então não tem como o binário se
autolocalizar:

```bash
export CDOD_HOME=/caminho/pra/dist
export PATH="$CDOD_HOME/bin:$PATH"
cdod dist/src/main.cdod -o /tmp/hello && /tmp/hello
```

## Documentação

| Arquivo | Conteúdo |
| --- | --- |
| `docs/specs.md` | visão geral e motivação de design da linguagem |
| `docs/MANUAL.md` | referência prática da linguagem — sintaxe + exemplos por feature |
| `docs/grammar.ebnf` | gramática formal (EBNF) |
| `docs/architecture.md` | pipeline do compilador e referência completa da CLI |
| `docs/codegen_design.md` | como cada construto vira C23 (internals do codegen) |
| `tests/README.md` | os arquivos de `tests/cases/*.cdod`, o que cada um exercita |

## Estrutura do repositório

```
src/            - o compilador (lexer/parser/AST/codegen/driver/CLI)
src/runtime/    - runtime C dos programas GERADOS por cdod (não do compilador)
inc/cdod.h      - header público desse runtime
tests/cases/    - programas .cdod de exemplo/teste
docs/           - specs, gramática, arquitetura, manual
build/          - C gerado pelos estágios -c/completo (fica visível, não é temp)
```

## Licença

MIT.
