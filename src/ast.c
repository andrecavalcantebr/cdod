#include "ast.h"

/* ======================================================================= *
 * TypeNode
 * ======================================================================= */

TypeNode *ast_new_type_ident(Arena *a, uint32_t mods, int dim, Str ident, int line) {
    TypeNode *t = ARENA_NEW(a, TypeNode);
    *t = (TypeNode){.modifiers = mods, .dim = dim, .elem_kind = ELEM_IDENT, .line = line};
    t->as.ident = ident;
    return t;
}

TypeNode *ast_new_type_c(Arena *a, uint32_t mods, int dim, Str c_type, int line) {
    TypeNode *t = ARENA_NEW(a, TypeNode);
    *t = (TypeNode){.modifiers = mods, .dim = dim, .elem_kind = ELEM_C_TYPE, .line = line};
    t->as.ident = c_type;
    return t;
}

TypeNode *ast_new_type_string(Arena *a, uint32_t mods, int dim, int line) {
    TypeNode *t = ARENA_NEW(a, TypeNode);
    *t = (TypeNode){.modifiers = mods, .dim = dim, .elem_kind = ELEM_STRING, .line = line};
    return t;
}

TypeNode *ast_new_type_map(Arena *a, uint32_t mods, int dim, TypeNode *key, TypeNode *val, int line) {
    TypeNode *t = ARENA_NEW(a, TypeNode);
    *t = (TypeNode){.modifiers = mods, .dim = dim, .elem_kind = ELEM_MAP, .line = line};
    t->as.map.key = key;
    t->as.map.val = val;
    return t;
}

TypeNode *ast_new_type_tuple(Arena *a, uint32_t mods, int dim, TypeNode **items, size_t count, int line) {
    TypeNode *t = ARENA_NEW(a, TypeNode);
    *t = (TypeNode){.modifiers = mods, .dim = dim, .elem_kind = ELEM_TUPLE, .line = line};
    t->as.tuple.items = items;
    t->as.tuple.count = count;
    return t;
}

/* ======================================================================= *
 * Nós reaproveitáveis
 * ======================================================================= */

ParallelMod *ast_new_parallel_mod(Arena *a, bool has_reduce, Str op, Str var) {
    ParallelMod *p = ARENA_NEW(a, ParallelMod);
    *p = (ParallelMod){.has_reduce = has_reduce, .op = op, .var = var};
    return p;
}

Block *ast_new_block(Arena *a, Stmt **items, size_t count, int line) {
    Block *b = ARENA_NEW(a, Block);
    *b = (Block){.items = items, .count = count, .line = line};
    return b;
}

VarDeclNode *ast_new_var_decl(Arena *a, TypeNode *type, bool is_ptr, Str name, Expr *init, int line) {
    VarDeclNode *v = ARENA_NEW(a, VarDeclNode);
    *v = (VarDeclNode){.type = type, .is_ptr = is_ptr, .name = name, .init = init, .line = line};
    return v;
}

LambdaExprNode *ast_new_lambda_node(Arena *a, FieldNode *params, size_t count, Block *body, int line) {
    LambdaExprNode *l = ARENA_NEW(a, LambdaExprNode);
    *l = (LambdaExprNode){.params = params, .count = count, .body = body, .line = line};
    return l;
}

FunctionDeclNode *ast_new_function_decl(Arena *a, Str name, FieldNode *params, size_t param_count,
                                         TypeNode *ret, Block *body, int line) {
    FunctionDeclNode *f = ARENA_NEW(a, FunctionDeclNode);
    *f = (FunctionDeclNode){
        .name = name, .params = params, .param_count = param_count, .ret = ret, .body = body, .line = line};
    return f;
}

/* ======================================================================= *
 * Stmt
 * ======================================================================= */

static Stmt *new_stmt(Arena *a, StmtKind kind, int line) {
    Stmt *s = ARENA_NEW(a, Stmt);
    s->kind = kind;
    s->line = line;
    return s;
}

Stmt *ast_new_foreach(Arena *a, ParallelMod *pm, ForeachBinding binding, Expr *collection, Block *body, int line) {
    Stmt *s = new_stmt(a, STMT_FOREACH, line);
    s->as.foreach_stmt = (ForeachStmtNode){
        .parallel = pm, .binding = binding, .collection = collection, .body = body, .line = line};
    return s;
}

Stmt *ast_new_apply_stmt(Arena *a, ParallelMod *pm, Expr *collection, LambdaExprNode *lambda, int line) {
    Stmt *s = new_stmt(a, STMT_APPLY, line);
    s->as.apply_stmt = (ApplyStmtNode){.parallel = pm, .collection = collection, .lambda = lambda, .line = line};
    return s;
}

Stmt *ast_new_spawn_stmt(Arena *a, Block *body, int line) {
    Stmt *s = new_stmt(a, STMT_SPAWN, line);
    s->as.spawn_stmt = (SpawnStmtNode){.body = body, .line = line};
    return s;
}

Stmt *ast_new_defer_empty(Arena *a, Expr *tag_or_target, int line) {
    Stmt *s = new_stmt(a, STMT_DEFER, line);
    s->as.defer_stmt = (DeferStmtNode){.tag_or_target = tag_or_target, .body_kind = DEFER_EMPTY, .line = line};
    return s;
}

Stmt *ast_new_defer_block(Arena *a, Expr *tag_or_target, Block *block, int line) {
    Stmt *s = new_stmt(a, STMT_DEFER, line);
    s->as.defer_stmt = (DeferStmtNode){.tag_or_target = tag_or_target, .body_kind = DEFER_BLOCK, .line = line};
    s->as.defer_stmt.body.block = block;
    return s;
}

Stmt *ast_new_defer_stmt_body(Arena *a, Expr *tag_or_target, Stmt *body_stmt, int line) {
    Stmt *s = new_stmt(a, STMT_DEFER, line);
    s->as.defer_stmt = (DeferStmtNode){.tag_or_target = tag_or_target, .body_kind = DEFER_STMT, .line = line};
    s->as.defer_stmt.body.stmt = body_stmt;
    return s;
}

Stmt *ast_new_tuple_destructure(Arena *a, FieldNode *bindings, size_t count, Expr *rhs, int line) {
    Stmt *s = new_stmt(a, STMT_TUPLE_DESTRUCTURE, line);
    s->as.tuple_destructure = (TupleDestructureNode){.bindings = bindings, .count = count, .rhs = rhs, .line = line};
    return s;
}

Stmt *ast_new_soa_array_stmt(Arena *a, Str type_name, Str name, int count, int line) {
    Stmt *s = new_stmt(a, STMT_SOA_ARRAY, line);
    s->as.soa_array = (SoaArrayNode){.type_name = type_name, .name = name, .count = count};
    return s;
}

Stmt *ast_new_var_decl_stmt(Arena *a, VarDeclNode *var_decl, int line) {
    Stmt *s = new_stmt(a, STMT_VAR_DECL, line);
    s->as.var_decl = var_decl;
    return s;
}

Stmt *ast_new_intrinsic_stmt(Arena *a, IntrinsicStmtKind kind, Str target, Str second, Expr *value, int line) {
    Stmt *s = new_stmt(a, STMT_INTRINSIC, line);
    s->as.intrinsic_stmt = (IntrinsicStmtNode){.kind = kind, .target = target, .second = second, .value = value, .line = line};
    return s;
}

Stmt *ast_new_c_stmt(Arena *a, Fragment *fragments, size_t fragment_count, int line) {
    C_StatementNode *c = ARENA_NEW(a, C_StatementNode);
    *c = (C_StatementNode){
        .fragments = fragments, .fragment_count = fragment_count,
        .free_idents = NULL, .free_ident_count = 0, .line = line};

    Stmt *s = new_stmt(a, STMT_C, line);
    s->as.c_stmt = c;
    return s;
}

Stmt *ast_new_block_stmt(Arena *a, Block *block, int line) {
    Stmt *s = new_stmt(a, STMT_BLOCK, line);
    s->as.nested_block = block;
    return s;
}

/* ======================================================================= *
 * Expr
 * ======================================================================= */

static Expr *new_expr(Arena *a, ExprKind kind, int line) {
    Expr *e = ARENA_NEW(a, Expr);
    e->kind = kind;
    e->line = line;
    return e;
}

Expr *ast_new_lambda_expr(Arena *a, LambdaExprNode *lambda, int line) {
    Expr *e = new_expr(a, EXPR_LAMBDA, line);
    e->as.lambda = lambda;
    return e;
}

Expr *ast_new_alloc(Arena *a, Expr *arena_expr, TypeNode *type, Expr **sizes, size_t size_count, int line) {
    Expr *e = new_expr(a, EXPR_ALLOC, line);
    e->as.alloc = (AllocExprNode){
        .arena_expr = arena_expr, .type = type, .sizes = sizes, .size_count = size_count, .line = line};
    return e;
}

Expr *ast_new_slice_or_index(Arena *a, Str base, DimAccess *dims, size_t count, int line) {
    Expr *e = new_expr(a, EXPR_SLICE_OR_INDEX, line);
    e->as.slice_or_index = (SliceOrIndexExprNode){.base = base, .dims = dims, .count = count, .line = line};
    return e;
}

Expr *ast_new_tagged_ternary(Arena *a, Expr *operand, Expr *success, Expr *fallback, int line) {
    Expr *e = new_expr(a, EXPR_TAGGED_TERNARY, line);
    e->as.tagged_ternary = (TaggedTernaryExprNode){.operand = operand, .success = success, .fallback = fallback, .line = line};
    return e;
}

Expr *ast_new_intrinsic_call(Arena *a, IntrinsicKind kind, Expr **args, size_t count, Str str_lit, int line) {
    Expr *e = new_expr(a, EXPR_INTRINSIC_CALL, line);
    e->as.intrinsic_call = (IntrinsicCallNode){.kind = kind, .args = args, .count = count, .str_lit = str_lit, .line = line};
    return e;
}

Expr *ast_new_c_expr(Arena *a, Fragment *fragments, size_t fragment_count, int line) {
    C_ExpressionNode *c = ARENA_NEW(a, C_ExpressionNode);
    *c = (C_ExpressionNode){.fragments = fragments, .fragment_count = fragment_count, .line = line};

    Expr *e = new_expr(a, EXPR_C, line);
    e->as.c_expr = c;
    return e;
}

Expr *ast_new_member_call(Arena *a, Str object, Str member, Str raw_args, int line) {
    Expr *e = new_expr(a, EXPR_MEMBER_CALL, line);
    e->as.member_call = (MemberCallNode){.object = object, .member = member, .raw_args = raw_args};
    return e;
}

/* ======================================================================= *
 * TopLevelItem
 * ======================================================================= */

static TopLevelItem *new_top(Arena *a, TopLevelKind kind, int line) {
    TopLevelItem *t = ARENA_NEW(a, TopLevelItem);
    t->kind = kind;
    t->line = line;
    return t;
}

TopLevelItem *ast_new_import_decl(Arena *a, Str module_lit, Str alias, int line) {
    TopLevelItem *t = new_top(a, TL_IMPORT, line);
    t->as.import_decl.module_lit = module_lit;
    t->as.import_decl.alias = alias;
    return t;
}

TopLevelItem *ast_new_import_c(Arena *a, bool angled, Str header, int line) {
    TopLevelItem *t = new_top(a, TL_IMPORT_C, line);
    t->as.import_c.angled = angled;
    t->as.import_c.header = header;
    return t;
}

TopLevelItem *ast_new_extern_block(Arena *a, ExternItemNode *items, size_t count, int line) {
    TopLevelItem *t = new_top(a, TL_EXTERN_BLOCK, line);
    t->as.extern_block.items = items;
    t->as.extern_block.count = count;
    return t;
}

TopLevelItem *ast_new_variant(Arena *a, Str name, VariantCaseNode *cases, size_t count, int line) {
    VariantDeclNode *v = ARENA_NEW(a, VariantDeclNode);
    *v = (VariantDeclNode){.name = name, .cases = cases, .case_count = count, .line = line};

    TopLevelItem *t = new_top(a, TL_VARIANT, line);
    t->as.variant = v;
    return t;
}

TopLevelItem *ast_new_soa_array_top(Arena *a, Str type_name, Str name, int count, int line) {
    TopLevelItem *t = new_top(a, TL_SOA_ARRAY, line);
    t->as.soa_array = (SoaArrayNode){.type_name = type_name, .name = name, .count = count};
    return t;
}

TopLevelItem *ast_new_var_decl_top(Arena *a, VarDeclNode *var_decl, int line) {
    TopLevelItem *t = new_top(a, TL_VAR_DECL, line);
    t->as.var_decl = var_decl;
    return t;
}

TopLevelItem *ast_new_c_toplevel(Arena *a, Fragment *fragments, size_t fragment_count, int line) {
    C_TopLevelNode *c = ARENA_NEW(a, C_TopLevelNode);
    *c = (C_TopLevelNode){.fragments = fragments, .fragment_count = fragment_count, .rec_struct = NULL, .line = line};

    TopLevelItem *t = new_top(a, TL_C_TOPLEVEL, line);
    t->as.c_toplevel = c;
    return t;
}

TopLevelItem *ast_new_func_decl_top(Arena *a, FunctionDeclNode *fn, int line) {
    TopLevelItem *t = new_top(a, TL_FUNC_DECL, line);
    t->as.func_decl = fn;
    return t;
}

/* ======================================================================= *
 * Program
 * ======================================================================= */

Program *ast_new_program(Arena *a, TopLevelItem **items, size_t count) {
    Program *p = ARENA_NEW(a, Program);
    *p = (Program){.items = items, .count = count};
    return p;
}
