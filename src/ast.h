#ifndef CDOD_AST_H
#define CDOD_AST_H

#include "core.h"

/* Nós alocados sobre uma Arena (ver core.h) - nunca liberados
 * individualmente, vivem e morrem junto da arena da compilação. Cada
 * família de nó (TopLevelItem/Stmt/Expr/TypeNode) é uma struct com tag
 * (`kind`) + `union` de sub-structs por variante - mesmo padrão tag+union
 * que docs/codegen_design.md já usa para transpilar `variant` do CDOD
 * para C. Todo nó carrega `int line` (1-based, linha no .cdod fonte),
 * usado depois pra injeção de `#line` no codegen. */

/* ======================================================================= *
 * TypeNode - CDoDType: bitset de modificadores + dim + elemento
 * ======================================================================= */

typedef enum {
    TMOD_ERROR = 1u << 0,
    TMOD_OPTIONAL = 1u << 1,
    TMOD_SOA = 1u << 2,
    TMOD_BUFFER = 1u << 3,
    TMOD_SLICE = 1u << 4,
} TypeModFlag;

typedef enum {
    ELEM_IDENT,  /* tipo nominal simples ou primitivo (i32, Particle...) */
    ELEM_MAP,    /* map K, V */
    ELEM_STRING, /* alias nativo p/ slice char - sem payload */
    ELEM_TUPLE,  /* (T1, T2, ...) */
    ELEM_C_TYPE, /* tipo C cru (int, FILE*...) */
} ElemKind;

typedef struct TypeNode TypeNode;
struct TypeNode {
    uint32_t modifiers; /* OR de TypeModFlag - flags ortogonais, ordem irrelevante */
    int dim;             /* DimSpec de buffer(N)/slice(N); 0 se ausente */
    ElemKind elem_kind;
    union {
        Str ident; /* ELEM_IDENT / ELEM_C_TYPE */
        struct {
            TypeNode *key;
            TypeNode *val;
        } map; /* ELEM_MAP */
        struct {
            TypeNode **items;
            size_t count;
        } tuple; /* ELEM_TUPLE */
    } as;
    int line;
};

/* Reaproveitado por VariantCase/LambdaExpr params/TupleBinding */
typedef struct {
    TypeNode *type;
    Str name;
} FieldNode;

/* ======================================================================= *
 * Forward decls das raízes taggeadas (referenciadas por vários nós antes
 * de suas definições completas, no fim deste arquivo)
 * ======================================================================= */

typedef struct Expr Expr;
typedef struct Stmt Stmt;
typedef struct Block Block;
typedef struct TopLevelItem TopLevelItem;

/* ======================================================================= *
 * Parallel / Foreach
 * ======================================================================= */

typedef struct {
    bool has_reduce;
    Str op;  /* "+", "-", "*", "&", "|", "^" */
    Str var; /* identificador da variável de redução */
} ParallelMod;

typedef enum { FE_SIMPLE, FE_TUPLE } ForeachBindingKind;

typedef struct {
    ForeachBindingKind kind;
    union {
        struct {
            TypeNode *type;
            bool is_ptr;
            Str name;
        } simple;
        struct {
            FieldNode *items;
            size_t count;
        } tuple;
    } as;
} ForeachBinding;

typedef struct {
    ParallelMod *parallel; /* nullable */
    ForeachBinding binding;
    Expr *collection;
    Block *body;
    int line;
} ForeachStmtNode;

/* ======================================================================= *
 * Variant (tagged union)
 * ======================================================================= */

typedef struct {
    Str name;
    FieldNode *fields; /* pode ser NULL/0 (ex: Empty()) */
    size_t field_count;
} VariantCaseNode;

typedef struct VariantDeclNode {
    Str name;
    VariantCaseNode *cases;
    size_t case_count;
    int line;
} VariantDeclNode;

/* ======================================================================= *
 * Extern block
 * ======================================================================= */

typedef enum { EXTERN_TYPE, EXTERN_FUNC } ExternItemKind;

typedef struct {
    ExternItemKind kind;
    Str name;
    Str raw_sig; /* assinatura C crua, só usada quando kind==EXTERN_FUNC */
} ExternItemNode;

/* ======================================================================= *
 * Ilhas de C: sequência de fragmentos + reconhecimento pontual
 *
 * Um C_TopLevelNode/C_StatementNode/C_ExpressionNode NÃO guarda mais um
 * único raw_text opaco - guarda uma sequência de Fragments. Isso é o que
 * permite ao parser "pegar" um construto CDOD (alloc, ?:, ident[...],
 * lambda, intrínseca) onde quer que ele apareça no meio de código C cru,
 * inclusive dentro de if/while/for/switch aninhados - sem o parser
 * precisar entender a sintaxe desses construtos de controle C: ele só
 * escaneia tokens, acumula um fragmento raw, e quando reconhece um
 * gatilho CDOD inequívoco (palavra reservada, "?" de ternário, "["
 * depois de identificador, "){" de lambda), interrompe o raw, resolve o
 * sub-construto estruturado, e retoma o raw dali. Um "{" também é
 * sempre um gatilho: reabre recursivamente como um Block (FRAG_BLOCK) -
 * é assim que um foreach/defer/alloc aninhado dentro de um if/while
 * (comuns em C, nunca reconhecidos estruturalmente por si só) continua
 * sendo capturado. Concatenar os fragments na ordem reconstrói o C
 * original byte a byte (raw preserva espaços/formatação via span de
 * fonte; blocos recursivos reconstroem via seus próprios fragments). */

typedef enum { FRAG_RAW, FRAG_EXPR, FRAG_BLOCK } FragmentKind;

typedef struct {
    FragmentKind kind;
    union {
        Str raw;      /* FRAG_RAW: span cru de tokens consecutivos */
        Expr *expr;   /* FRAG_EXPR: sub-construto CDOD reconhecido em meio ao raw */
        Block *block; /* FRAG_BLOCK: um "{ ... }" aninhado, re-escaneado recursivamente */
    } as;
} Fragment;

typedef struct {
    Str type;
    Str field;
} RecognizedStructFieldNode;

typedef struct {
    Str name;
    RecognizedStructFieldNode *fields;
    size_t field_count;
} RecognizedStructDeclNode;

typedef struct {
    Str object;
    Str member;
    Str raw_args;
} MemberCallNode; /* ex: mat.filter(matrix, coef) - "objeto.membro(...)", reconhecido
                      como gatilho de meio-de-escaneamento (igual alloc/intrínseca/
                      lambda) e envolvido como Expr (EXPR_MEMBER_CALL) dentro de um
                      FRAG_EXPR onde quer que apareça (não só como statement inteiro).
                      NÃO cobre acesso a campo via "->" em meio a expressão (ex: p->x
                      do soa, teste 11) - esse rewrite fica por conta do codegen,
                      operando direto sobre os fragments raw (ver codegen_design.md). */

typedef struct C_TopLevelNode {
    Fragment *fragments;
    size_t fragment_count;
    RecognizedStructDeclNode *rec_struct; /* nullable - só p/ "struct Nome {...};" reconhecido */
    int line;
} C_TopLevelNode;

typedef struct C_StatementNode {
    Fragment *fragments;
    size_t fragment_count;
    Str *free_idents; /* nullable - captura livre p/ defer/spawn; calculada pelo
                          codegen varrendo os fragments (ver codegen_design.md §5.5),
                          não pelo parser - fica NULL/0 aqui */
    size_t free_ident_count;
    int line;
} C_StatementNode;

typedef struct C_ExpressionNode {
    Fragment *fragments;
    size_t fragment_count;
    int line;
} C_ExpressionNode;

/* ======================================================================= *
 * VarDecl / TupleDestructure
 * ======================================================================= */

typedef struct VarDeclNode {
    TypeNode *type;
    bool is_ptr;
    Str name;
    Expr *init; /* nullable */
    int line;
} VarDeclNode;

typedef struct {
    FieldNode *bindings;
    size_t count;
    Expr *rhs;
    int line;
} TupleDestructureNode;

/* ======================================================================= *
 * Defer / Spawn
 * ======================================================================= */

typedef enum { DEFER_EMPTY, DEFER_BLOCK, DEFER_STMT } DeferBodyKind;

typedef struct {
    Expr *tag_or_target; /* nullable - "&a" no atalho, "snapshot" como tag */
    DeferBodyKind body_kind;
    union {
        Block *block; /* DEFER_BLOCK */
        Stmt *stmt;   /* DEFER_STMT */
    } body;
    int line;
} DeferStmtNode;

typedef struct {
    Block *body;
    int line;
} SpawnStmtNode;

/* ======================================================================= *
 * Lambda / Apply
 * ======================================================================= */

typedef struct LambdaExprNode {
    FieldNode *params; /* pode ser NULL/0 */
    size_t count;
    Block *body;
    int line;
} LambdaExprNode;

typedef struct {
    ParallelMod *parallel; /* nullable */
    Expr *collection;
    LambdaExprNode *lambda;
    int line;
} ApplyStmtNode;

/* ======================================================================= *
 * Alloc
 * ======================================================================= */

typedef struct {
    Expr *arena_expr;
    TypeNode *type;
    Expr **sizes; /* um por dimensão do tipo; pode ser 0 */
    size_t size_count;
    int line;
} AllocExprNode;

/* ======================================================================= *
 * Slice / Index N-dimensional
 * ======================================================================= */

typedef enum { DA_INDEX, DA_RANGE, DA_FULL } DimAccessKind;

typedef struct {
    DimAccessKind kind;
    Expr *lo; /* DA_INDEX: o índice; DA_RANGE: início (nullable = aberto) */
    Expr *hi; /* DA_RANGE: fim (nullable = aberto); não usado em INDEX/FULL */
} DimAccess;

typedef struct {
    Str base;
    DimAccess *dims;
    size_t count;
    int line;
} SliceOrIndexExprNode;

/* ======================================================================= *
 * Tagged ternary (desempacotamento de error/optional)
 * ======================================================================= */

typedef struct {
    Expr *operand;
    Expr *success;  /* NULL => propagação ("a ?;") */
    Expr *fallback; /* NULL => sem ramo ':' ("a ?") */
    int line;
} TaggedTernaryExprNode;

/* ======================================================================= *
 * Intrínsecas
 * ======================================================================= */

typedef enum {
    INTRINSIC_LEN,
    INTRINSIC_CAP,
    INTRINSIC_WIDTH,
    INTRINSIC_HEIGHT,
    INTRINSIC_STRIDE,
    INTRINSIC_C_UNPACK,
    INTRINSIC_C_STR,
    INTRINSIC_CONCAT,
    INTRINSIC_FMT,
    INTRINSIC_PRINT,
} IntrinsicKind;

typedef struct {
    IntrinsicKind kind;
    Expr **args;
    size_t count;
    Str str_lit; /* StringLiteral de fmt/print; vazio nos demais */
    int line;
} IntrinsicCallNode;

typedef enum {
    INTRINSIC_STMT_CLEAR,
    INTRINSIC_STMT_RESIZE,
    INTRINSIC_STMT_RESERVE,
    INTRINSIC_STMT_PUSH,
    INTRINSIC_STMT_PUSH_STR,
    INTRINSIC_STMT_POP,
    INTRINSIC_STMT_SWAP_REMOVE,
} IntrinsicStmtKind;

typedef struct {
    IntrinsicStmtKind kind;
    Str target;  /* primeiro &identificador */
    Str second;  /* segundo &identificador, quando existir; vazio senão */
    Expr *value; /* nullable */
    int line;
} IntrinsicStmtNode;

/* ======================================================================= *
 * Function decl (gancho p/ overload - teste 09)
 * ======================================================================= */

typedef struct FunctionDeclNode {
    Str name;
    FieldNode *params;
    size_t param_count;
    TypeNode *ret;
    Block *body;
    int line;
} FunctionDeclNode;

/* ======================================================================= *
 * SoaArrayDecl (soa T nome[N]; - compile-time, sem arena)
 * ======================================================================= */

typedef struct {
    Str type_name;
    Str name;
    int count;
} SoaArrayNode;

/* ======================================================================= *
 * Stmt - raiz taggeada de <Statement>
 * ======================================================================= */

typedef enum {
    STMT_FOREACH,
    STMT_APPLY,
    STMT_SPAWN,
    STMT_DEFER,
    STMT_TUPLE_DESTRUCTURE,
    STMT_SOA_ARRAY,
    STMT_VAR_DECL,
    STMT_INTRINSIC,
    STMT_C,
    STMT_BLOCK, /* "{ ... }" aninhado dentro de C cru (corpo de if/while/for/
                   switch/do, ou um bloco solto) - reprocessado recursivamente
                   por parse_block, para pegar construtos CDOD em qualquer
                   profundidade de aninhamento dentro de controle de fluxo C */
} StmtKind;

struct Stmt {
    StmtKind kind;
    int line;
    union {
        ForeachStmtNode foreach_stmt;
        ApplyStmtNode apply_stmt;
        SpawnStmtNode spawn_stmt;
        DeferStmtNode defer_stmt;
        TupleDestructureNode tuple_destructure;
        SoaArrayNode soa_array;
        VarDeclNode *var_decl;
        IntrinsicStmtNode intrinsic_stmt;
        C_StatementNode *c_stmt;
        Block *nested_block; /* STMT_BLOCK */
    } as;
};

/* ======================================================================= *
 * Expr - raiz taggeada de <Expression>
 * ======================================================================= */

typedef enum {
    EXPR_LAMBDA,
    EXPR_ALLOC,
    EXPR_SLICE_OR_INDEX,
    EXPR_TAGGED_TERNARY,
    EXPR_INTRINSIC_CALL,
    EXPR_C,
    EXPR_MEMBER_CALL,
} ExprKind;

struct Expr {
    ExprKind kind;
    int line;
    union {
        LambdaExprNode *lambda;
        AllocExprNode alloc;
        SliceOrIndexExprNode slice_or_index;
        TaggedTernaryExprNode tagged_ternary;
        IntrinsicCallNode intrinsic_call;
        C_ExpressionNode *c_expr;
        MemberCallNode member_call;
    } as;
};

/* ======================================================================= *
 * Block
 * ======================================================================= */

struct Block {
    Stmt **items;
    size_t count;
    int line;
};

/* ======================================================================= *
 * TopLevelItem - raiz taggeada de <TopLevelItem>
 * ======================================================================= */

typedef enum {
    TL_IMPORT,
    TL_IMPORT_C,
    TL_EXTERN_BLOCK,
    TL_VARIANT,
    TL_SOA_ARRAY,
    TL_VAR_DECL,
    TL_C_TOPLEVEL,
    TL_FUNC_DECL,
} TopLevelKind;

struct TopLevelItem {
    TopLevelKind kind;
    int line;
    union {
        struct {
            Str module_lit;
            Str alias; /* alias.len==0 => sem "as" */
        } import_decl;
        struct {
            bool angled;
            Str header;
        } import_c;
        struct {
            ExternItemNode *items;
            size_t count;
        } extern_block;
        VariantDeclNode *variant;
        SoaArrayNode soa_array;
        VarDeclNode *var_decl;
        C_TopLevelNode *c_toplevel;
        FunctionDeclNode *func_decl;
    } as;
};

/* ======================================================================= *
 * Program - raiz da AST (Ast* no pipeline de architecture.md)
 * ======================================================================= */

typedef struct {
    TopLevelItem **items;
    size_t count;
} Program;

typedef Program Ast;

/* ======================================================================= *
 * Construtores - todos alocam sobre a Arena e retornam ponteiro estável
 * ======================================================================= */

/* -- TypeNode (um construtor por ElemKind, já que o payload varia) -- */
TypeNode *ast_new_type_ident(Arena *a, uint32_t mods, int dim, Str ident, int line);
TypeNode *ast_new_type_c(Arena *a, uint32_t mods, int dim, Str c_type, int line);
TypeNode *ast_new_type_string(Arena *a, uint32_t mods, int dim, int line);
TypeNode *ast_new_type_map(Arena *a, uint32_t mods, int dim, TypeNode *key, TypeNode *val, int line);
TypeNode *ast_new_type_tuple(Arena *a, uint32_t mods, int dim, TypeNode **items, size_t count, int line);

/* -- nós reaproveitáveis -- */
ParallelMod *ast_new_parallel_mod(Arena *a, bool has_reduce, Str op, Str var);
Block       *ast_new_block(Arena *a, Stmt **items, size_t count, int line);
VarDeclNode *ast_new_var_decl(Arena *a, TypeNode *type, bool is_ptr, Str name, Expr *init, int line);
LambdaExprNode *ast_new_lambda_node(Arena *a, FieldNode *params, size_t count, Block *body, int line);
FunctionDeclNode *ast_new_function_decl(Arena *a, Str name, FieldNode *params, size_t param_count,
                                         TypeNode *ret, Block *body, int line);

/* -- Stmt -- */
Stmt *ast_new_foreach(Arena *a, ParallelMod *pm, ForeachBinding binding, Expr *collection, Block *body, int line);
Stmt *ast_new_apply_stmt(Arena *a, ParallelMod *pm, Expr *collection, LambdaExprNode *lambda, int line);
Stmt *ast_new_spawn_stmt(Arena *a, Block *body, int line);
Stmt *ast_new_defer_empty(Arena *a, Expr *tag_or_target, int line);
Stmt *ast_new_defer_block(Arena *a, Expr *tag_or_target, Block *block, int line);
Stmt *ast_new_defer_stmt_body(Arena *a, Expr *tag_or_target, Stmt *body_stmt, int line);
Stmt *ast_new_tuple_destructure(Arena *a, FieldNode *bindings, size_t count, Expr *rhs, int line);
Stmt *ast_new_soa_array_stmt(Arena *a, Str type_name, Str name, int count, int line);
Stmt *ast_new_var_decl_stmt(Arena *a, VarDeclNode *var_decl, int line);
Stmt *ast_new_intrinsic_stmt(Arena *a, IntrinsicStmtKind kind, Str target, Str second, Expr *value, int line);
Stmt *ast_new_c_stmt(Arena *a, Fragment *fragments, size_t fragment_count, int line);
Stmt *ast_new_block_stmt(Arena *a, Block *block, int line);

/* -- Expr -- */
Expr *ast_new_lambda_expr(Arena *a, LambdaExprNode *lambda, int line);
Expr *ast_new_alloc(Arena *a, Expr *arena_expr, TypeNode *type, Expr **sizes, size_t size_count, int line);
Expr *ast_new_slice_or_index(Arena *a, Str base, DimAccess *dims, size_t count, int line);
Expr *ast_new_tagged_ternary(Arena *a, Expr *operand, Expr *success, Expr *fallback, int line);
Expr *ast_new_intrinsic_call(Arena *a, IntrinsicKind kind, Expr **args, size_t count, Str str_lit, int line);
Expr *ast_new_c_expr(Arena *a, Fragment *fragments, size_t fragment_count, int line);
Expr *ast_new_member_call(Arena *a, Str object, Str member, Str raw_args, int line);

/* -- TopLevelItem -- */
TopLevelItem *ast_new_import_decl(Arena *a, Str module_lit, Str alias, int line);
TopLevelItem *ast_new_import_c(Arena *a, bool angled, Str header, int line);
TopLevelItem *ast_new_extern_block(Arena *a, ExternItemNode *items, size_t count, int line);
TopLevelItem *ast_new_variant(Arena *a, Str name, VariantCaseNode *cases, size_t count, int line);
TopLevelItem *ast_new_soa_array_top(Arena *a, Str type_name, Str name, int count, int line);
TopLevelItem *ast_new_var_decl_top(Arena *a, VarDeclNode *var_decl, int line);
TopLevelItem *ast_new_c_toplevel(Arena *a, Fragment *fragments, size_t fragment_count, int line);
TopLevelItem *ast_new_func_decl_top(Arena *a, FunctionDeclNode *fn, int line);

/* -- Program -- */
Program *ast_new_program(Arena *a, TopLevelItem **items, size_t count);

#endif /* CDOD_AST_H */
