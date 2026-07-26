#include "ast_dump.h"

static void ind(Buffer *out, int depth) {
    for (int i = 0; i < depth; i++) buffer_append_cstr(out, "  ");
}

static void line_str(Buffer *out, int depth, const char *label, Str s) {
    ind(out, depth);
    buffer_append_cstr(out, label);
    buffer_append_cstr(out, ": \"");
    buffer_append_str(out, s);
    buffer_append_cstr(out, "\"\n");
}

static void line_cstr(Buffer *out, int depth, const char *s) {
    ind(out, depth);
    buffer_append_cstr(out, s);
    buffer_append_cstr(out, "\n");
}

static void dump_type(Buffer *out, int depth, const TypeNode *t);
static void dump_expr(Buffer *out, int depth, const Expr *e);
static void dump_stmt(Buffer *out, int depth, const Stmt *s);
static void dump_block(Buffer *out, int depth, const Block *b);
static void dump_fragments(Buffer *out, int depth, const Fragment *frags, size_t count);
static void dump_toplevel(Buffer *out, int depth, const TopLevelItem *item);

static void dump_field_list(Buffer *out, int depth, const FieldNode *fields, size_t count) {
    for (size_t i = 0; i < count; i++) {
        ind(out, depth);
        buffer_appendf(out, "field " STR_FMT "\n", STR_ARG(fields[i].name));
        dump_type(out, depth + 1, fields[i].type);
    }
}

static void dump_type(Buffer *out, int depth, const TypeNode *t) {
    if (!t) {
        line_cstr(out, depth, "Type <null>");
        return;
    }
    ind(out, depth);
    buffer_append_cstr(out, "Type mods=[");
    if (t->modifiers & TMOD_ERROR) buffer_append_cstr(out, "error ");
    if (t->modifiers & TMOD_OPTIONAL) buffer_append_cstr(out, "optional ");
    if (t->modifiers & TMOD_SOA) buffer_append_cstr(out, "soa ");
    if (t->modifiers & TMOD_BUFFER) buffer_append_cstr(out, "buffer ");
    if (t->modifiers & TMOD_SLICE) buffer_append_cstr(out, "slice ");
    buffer_appendf(out, "] dim=%d ", t->dim);

    switch (t->elem_kind) {
        case ELEM_IDENT:
            buffer_appendf(out, "ident=" STR_FMT "\n", STR_ARG(t->as.ident));
            break;
        case ELEM_C_TYPE:
            buffer_appendf(out, "c_type=" STR_FMT "\n", STR_ARG(t->as.ident));
            break;
        case ELEM_STRING:
            buffer_append_cstr(out, "string\n");
            break;
        case ELEM_MAP:
            buffer_append_cstr(out, "map\n");
            dump_type(out, depth + 1, t->as.map.key);
            dump_type(out, depth + 1, t->as.map.val);
            break;
        case ELEM_TUPLE:
            buffer_append_cstr(out, "tuple\n");
            for (size_t i = 0; i < t->as.tuple.count; i++) dump_type(out, depth + 1, t->as.tuple.items[i]);
            break;
    }
}

static void dump_fragments(Buffer *out, int depth, const Fragment *frags, size_t count) {
    for (size_t i = 0; i < count; i++) {
        const Fragment *f = &frags[i];
        switch (f->kind) {
            case FRAG_RAW:
                line_str(out, depth, "raw", f->as.raw);
                break;
            case FRAG_EXPR:
                line_cstr(out, depth, "frag-expr");
                dump_expr(out, depth + 1, f->as.expr);
                break;
            case FRAG_BLOCK:
                line_cstr(out, depth, "frag-block");
                dump_block(out, depth + 1, f->as.block);
                break;
        }
    }
}

static void dump_dim_access(Buffer *out, int depth, const DimAccess *d) {
    switch (d->kind) {
        case DA_INDEX:
            line_cstr(out, depth, "index");
            dump_expr(out, depth + 1, d->lo);
            break;
        case DA_RANGE:
            line_cstr(out, depth, "range");
            if (d->lo) dump_expr(out, depth + 1, d->lo);
            else line_cstr(out, depth + 1, "<aberto>");
            if (d->hi) dump_expr(out, depth + 1, d->hi);
            else line_cstr(out, depth + 1, "<aberto>");
            break;
        case DA_FULL:
            line_cstr(out, depth, "full (:)");
            break;
    }
}

static void dump_expr(Buffer *out, int depth, const Expr *e) {
    if (!e) {
        line_cstr(out, depth, "Expr <null>");
        return;
    }
    switch (e->kind) {
        case EXPR_LAMBDA: {
            ind(out, depth);
            buffer_appendf(out, "LambdaExpr params=%zu line=%d\n", e->as.lambda->count, e->line);
            dump_field_list(out, depth + 1, e->as.lambda->params, e->as.lambda->count);
            dump_block(out, depth + 1, e->as.lambda->body);
            break;
        }
        case EXPR_ALLOC: {
            ind(out, depth);
            buffer_appendf(out, "AllocExpr sizes=%zu line=%d\n", e->as.alloc.size_count, e->line);
            line_cstr(out, depth + 1, "arena:");
            dump_expr(out, depth + 2, e->as.alloc.arena_expr);
            line_cstr(out, depth + 1, "type:");
            dump_type(out, depth + 2, e->as.alloc.type);
            for (size_t i = 0; i < e->as.alloc.size_count; i++) dump_expr(out, depth + 1, e->as.alloc.sizes[i]);
            break;
        }
        case EXPR_SLICE_OR_INDEX: {
            ind(out, depth);
            buffer_appendf(out, "SliceOrIndex base=" STR_FMT " dims=%zu line=%d\n",
                            STR_ARG(e->as.slice_or_index.base), e->as.slice_or_index.count, e->line);
            for (size_t i = 0; i < e->as.slice_or_index.count; i++)
                dump_dim_access(out, depth + 1, &e->as.slice_or_index.dims[i]);
            break;
        }
        case EXPR_TAGGED_TERNARY: {
            ind(out, depth);
            buffer_appendf(out, "TaggedTernary line=%d\n", e->line);
            line_cstr(out, depth + 1, "operand:");
            dump_expr(out, depth + 2, e->as.tagged_ternary.operand);
            if (e->as.tagged_ternary.success) {
                line_cstr(out, depth + 1, "success:");
                dump_expr(out, depth + 2, e->as.tagged_ternary.success);
            } else {
                line_cstr(out, depth + 1, "success: <propagacao>");
            }
            if (e->as.tagged_ternary.fallback) {
                line_cstr(out, depth + 1, "fallback:");
                dump_expr(out, depth + 2, e->as.tagged_ternary.fallback);
            } else {
                line_cstr(out, depth + 1, "fallback: <ausente>");
            }
            break;
        }
        case EXPR_INTRINSIC_CALL: {
            ind(out, depth);
            buffer_appendf(out, "IntrinsicCall kind=%d args=%zu line=%d\n", (int)e->as.intrinsic_call.kind,
                            e->as.intrinsic_call.count, e->line);
            if (e->as.intrinsic_call.str_lit.len) line_str(out, depth + 1, "str_lit", e->as.intrinsic_call.str_lit);
            for (size_t i = 0; i < e->as.intrinsic_call.count; i++)
                dump_expr(out, depth + 1, e->as.intrinsic_call.args[i]);
            break;
        }
        case EXPR_C: {
            ind(out, depth);
            buffer_appendf(out, "C_Expr fragments=%zu line=%d\n", e->as.c_expr->fragment_count, e->line);
            dump_fragments(out, depth + 1, e->as.c_expr->fragments, e->as.c_expr->fragment_count);
            break;
        }
        case EXPR_MEMBER_CALL: {
            ind(out, depth);
            buffer_appendf(out, "MemberCall " STR_FMT "." STR_FMT "(" STR_FMT ") line=%d\n",
                            STR_ARG(e->as.member_call.object), STR_ARG(e->as.member_call.member),
                            STR_ARG(e->as.member_call.raw_args), e->line);
            break;
        }
    }
}

static void dump_parallel_mod(Buffer *out, int depth, const ParallelMod *pm) {
    if (!pm) return;
    ind(out, depth);
    if (pm->has_reduce)
        buffer_appendf(out, "parallel reduce(" STR_FMT ":" STR_FMT ")\n", STR_ARG(pm->op), STR_ARG(pm->var));
    else
        buffer_append_cstr(out, "parallel\n");
}

static void dump_stmt(Buffer *out, int depth, const Stmt *s) {
    if (!s) {
        line_cstr(out, depth, "Stmt <null>");
        return;
    }
    switch (s->kind) {
        case STMT_FOREACH: {
            const ForeachStmtNode *f = &s->as.foreach_stmt;
            ind(out, depth);
            buffer_appendf(out, "ForeachStmt line=%d\n", s->line);
            dump_parallel_mod(out, depth + 1, f->parallel);
            if (f->binding.kind == FE_SIMPLE) {
                ind(out, depth + 1);
                buffer_appendf(out, "binding simple " STR_FMT " is_ptr=%d\n", STR_ARG(f->binding.as.simple.name),
                                f->binding.as.simple.is_ptr);
                dump_type(out, depth + 2, f->binding.as.simple.type);
            } else {
                line_cstr(out, depth + 1, "binding tuple");
                dump_field_list(out, depth + 2, f->binding.as.tuple.items, f->binding.as.tuple.count);
            }
            line_cstr(out, depth + 1, "collection:");
            dump_expr(out, depth + 2, f->collection);
            dump_block(out, depth + 1, f->body);
            break;
        }
        case STMT_APPLY: {
            const ApplyStmtNode *a = &s->as.apply_stmt;
            ind(out, depth);
            buffer_appendf(out, "ApplyStmt line=%d\n", s->line);
            dump_parallel_mod(out, depth + 1, a->parallel);
            line_cstr(out, depth + 1, "collection:");
            dump_expr(out, depth + 2, a->collection);
            ind(out, depth + 1);
            buffer_appendf(out, "lambda params=%zu\n", a->lambda->count);
            dump_field_list(out, depth + 2, a->lambda->params, a->lambda->count);
            dump_block(out, depth + 2, a->lambda->body);
            break;
        }
        case STMT_SPAWN:
            line_cstr(out, depth, "SpawnStmt");
            dump_block(out, depth + 1, s->as.spawn_stmt.body);
            break;
        case STMT_DEFER: {
            const DeferStmtNode *d = &s->as.defer_stmt;
            ind(out, depth);
            buffer_appendf(out, "DeferStmt line=%d\n", s->line);
            if (d->tag_or_target) {
                line_cstr(out, depth + 1, "target:");
                dump_expr(out, depth + 2, d->tag_or_target);
            }
            switch (d->body_kind) {
                case DEFER_EMPTY: line_cstr(out, depth + 1, "body: <atalho>"); break;
                case DEFER_BLOCK: dump_block(out, depth + 1, d->body.block); break;
                case DEFER_STMT: dump_stmt(out, depth + 1, d->body.stmt); break;
            }
            break;
        }
        case STMT_TUPLE_DESTRUCTURE: {
            const TupleDestructureNode *td = &s->as.tuple_destructure;
            ind(out, depth);
            buffer_appendf(out, "TupleDestructure line=%d\n", s->line);
            dump_field_list(out, depth + 1, td->bindings, td->count);
            line_cstr(out, depth + 1, "rhs:");
            dump_expr(out, depth + 2, td->rhs);
            break;
        }
        case STMT_SOA_ARRAY: {
            const SoaArrayNode *sa = &s->as.soa_array;
            ind(out, depth);
            buffer_appendf(out, "SoaArrayDecl " STR_FMT " " STR_FMT "[%d]\n", STR_ARG(sa->type_name),
                            STR_ARG(sa->name), sa->count);
            break;
        }
        case STMT_VAR_DECL: {
            const VarDeclNode *v = s->as.var_decl;
            ind(out, depth);
            buffer_appendf(out, "VarDecl " STR_FMT " is_ptr=%d line=%d\n", STR_ARG(v->name), v->is_ptr, v->line);
            dump_type(out, depth + 1, v->type);
            if (v->init) {
                line_cstr(out, depth + 1, "init:");
                dump_expr(out, depth + 2, v->init);
            }
            break;
        }
        case STMT_INTRINSIC: {
            const IntrinsicStmtNode *is = &s->as.intrinsic_stmt;
            ind(out, depth);
            buffer_appendf(out, "IntrinsicStmt kind=%d target=" STR_FMT "\n", (int)is->kind, STR_ARG(is->target));
            if (is->second.len) line_str(out, depth + 1, "second", is->second);
            if (is->value) dump_expr(out, depth + 1, is->value);
            break;
        }
        case STMT_C: {
            const C_StatementNode *c = s->as.c_stmt;
            ind(out, depth);
            buffer_appendf(out, "C_Statement fragments=%zu line=%d\n", c->fragment_count, s->line);
            dump_fragments(out, depth + 1, c->fragments, c->fragment_count);
            break;
        }
        case STMT_BLOCK:
            line_cstr(out, depth, "NestedBlock");
            dump_block(out, depth + 1, s->as.nested_block);
            break;
    }
}

static void dump_block(Buffer *out, int depth, const Block *b) {
    if (!b) {
        line_cstr(out, depth, "Block <null>");
        return;
    }
    ind(out, depth);
    buffer_appendf(out, "Block items=%zu line=%d\n", b->count, b->line);
    for (size_t i = 0; i < b->count; i++) dump_stmt(out, depth + 1, b->items[i]);
}

static void dump_extern_items(Buffer *out, int depth, const ExternItemNode *items, size_t count) {
    for (size_t i = 0; i < count; i++) {
        ind(out, depth);
        if (items[i].kind == EXTERN_TYPE)
            buffer_appendf(out, "extern type " STR_FMT "\n", STR_ARG(items[i].name));
        else
            buffer_appendf(out, "extern func " STR_FMT " sig=\"" STR_FMT "\"\n", STR_ARG(items[i].name),
                            STR_ARG(items[i].raw_sig));
    }
}

static void dump_toplevel(Buffer *out, int depth, const TopLevelItem *item) {
    if (!item) {
        line_cstr(out, depth, "TopLevelItem <null>");
        return;
    }
    switch (item->kind) {
        case TL_IMPORT:
            ind(out, depth);
            buffer_appendf(out, "ImportDecl module=\"" STR_FMT "\" alias=\"" STR_FMT "\" line=%d\n",
                            STR_ARG(item->as.import_decl.module_lit), STR_ARG(item->as.import_decl.alias),
                            item->line);
            break;
        case TL_IMPORT_C:
            ind(out, depth);
            buffer_appendf(out, "ImportCDecl angled=%d header=\"" STR_FMT "\" line=%d\n",
                            item->as.import_c.angled, STR_ARG(item->as.import_c.header), item->line);
            break;
        case TL_EXTERN_BLOCK:
            ind(out, depth);
            buffer_appendf(out, "ExternBlock items=%zu line=%d\n", item->as.extern_block.count, item->line);
            dump_extern_items(out, depth + 1, item->as.extern_block.items, item->as.extern_block.count);
            break;
        case TL_VARIANT: {
            const VariantDeclNode *v = item->as.variant;
            ind(out, depth);
            buffer_appendf(out, "VariantDecl " STR_FMT " cases=%zu line=%d\n", STR_ARG(v->name), v->case_count,
                            item->line);
            for (size_t i = 0; i < v->case_count; i++) {
                ind(out, depth + 1);
                buffer_appendf(out, "case " STR_FMT " fields=%zu\n", STR_ARG(v->cases[i].name),
                                v->cases[i].field_count);
                dump_field_list(out, depth + 2, v->cases[i].fields, v->cases[i].field_count);
            }
            break;
        }
        case TL_SOA_ARRAY: {
            const SoaArrayNode *sa = &item->as.soa_array;
            ind(out, depth);
            buffer_appendf(out, "SoaArrayDecl " STR_FMT " " STR_FMT "[%d] line=%d\n", STR_ARG(sa->type_name),
                            STR_ARG(sa->name), sa->count, item->line);
            break;
        }
        case TL_VAR_DECL: {
            const VarDeclNode *v = item->as.var_decl;
            ind(out, depth);
            buffer_appendf(out, "VarDecl " STR_FMT " is_ptr=%d line=%d\n", STR_ARG(v->name), v->is_ptr, v->line);
            dump_type(out, depth + 1, v->type);
            if (v->init) {
                line_cstr(out, depth + 1, "init:");
                dump_expr(out, depth + 2, v->init);
            }
            break;
        }
        case TL_C_TOPLEVEL: {
            const C_TopLevelNode *c = item->as.c_toplevel;
            ind(out, depth);
            buffer_appendf(out, "C_TopLevel fragments=%zu line=%d\n", c->fragment_count, item->line);
            if (c->rec_struct) {
                ind(out, depth + 1);
                buffer_appendf(out, "rec_struct " STR_FMT " fields=%zu\n", STR_ARG(c->rec_struct->name),
                                c->rec_struct->field_count);
                for (size_t i = 0; i < c->rec_struct->field_count; i++) {
                    ind(out, depth + 2);
                    buffer_appendf(out, STR_FMT " " STR_FMT "\n", STR_ARG(c->rec_struct->fields[i].type),
                                    STR_ARG(c->rec_struct->fields[i].field));
                }
            }
            dump_fragments(out, depth + 1, c->fragments, c->fragment_count);
            break;
        }
        case TL_FUNC_DECL: {
            const FunctionDeclNode *f = item->as.func_decl;
            ind(out, depth);
            buffer_appendf(out, "FunctionDecl " STR_FMT " params=%zu proto=%d line=%d\n", STR_ARG(f->name),
                            f->param_count, f->body == NULL, item->line);
            line_cstr(out, depth + 1, "ret:");
            dump_type(out, depth + 2, f->ret);
            dump_field_list(out, depth + 1, f->params, f->param_count);
            if (f->body) dump_block(out, depth + 1, f->body);
            break;
        }
    }
}

void ast_dump_program(const Program *prog, Buffer *out) {
    buffer_appendf(out, "Program items=%zu\n", prog->count);
    for (size_t i = 0; i < prog->count; i++) dump_toplevel(out, 1, prog->items[i]);
}
