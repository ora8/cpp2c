// Visitors over the AST and TIR node families (visitor pattern).
//
// The nodes are deliberately "wide": one struct per family with a kind field and the
// fields of all variants (see ast.hpp, tir.hpp). The classic visitor pattern needs a
// class per node type and a virtual `accept()`; here the kind field takes the place of
// the dynamic type. The visitor bases are CRTP templates in the style of Clang's
// `StmtVisitor`: `visit_<family>()` switches on the kind and calls the matching handler
// of the derived class. Dispatch is static – no virtual calls, and the node layout
// stays as it is.
//
//   struct Printer : ast::ExprVisitor<Printer, std::string> {
//       std::string expr_int(const ast::Expr& e) { return std::to_string(e.ival); }
//       std::string expr_default(const ast::Expr&) { return "?"; }
//   };
//   Printer{}.visit_expr(e);
//
// Rules:
//  * A derived class defines a handler `<family>_<kind>()` for each kind it handles.
//  * Every kind without a handler goes to `<family>_default()`. A visitor that handles
//    all kinds needs no default; if a kind is missing and there is no default, the
//    program does not compile.
//  * Extra arguments (`Args...`) are passed through to every handler, e.g. the output
//    list of statements or the destination of an initialization.
//  * Handlers may be private if the derived class befriends its visitor base.
//  * Handler names carry the family prefix (`expr_`, `stmt_`, `texpr_`, `tstmt_`,
//    `var_init_`), so one class can be the visitor of several families.
//
// The dispatch switches have no `default:` label: with -Wall (-Wswitch) a new kind
// that is missing here is reported by the compiler.
#pragma once

#include <cstdlib>

#include "ast.hpp"
#include "tir.hpp"

namespace cpp2c {

namespace detail {
/// Reached only for a kind value outside its enumeration (corrupt node).
[[noreturn]] inline void bad_kind() { std::abort(); }
}  // namespace detail

namespace ast {

/// Visitor over expressions (`EK`). Handlers: `expr_<kind>(const Expr&, Args...)`.
template <class Derived, class R = void, class... Args>
class ExprVisitor {
public:
    R visit_expr(const Expr& e, Args... args) {
        Derived& d = static_cast<Derived&>(*this);
        switch (e.kind) {
            case EK::Int: return d.expr_int(e, args...);
            case EK::Float: return d.expr_float(e, args...);
            case EK::Char: return d.expr_char(e, args...);
            case EK::Str: return d.expr_str(e, args...);
            case EK::Bool: return d.expr_bool(e, args...);
            case EK::Null: return d.expr_null(e, args...);
            case EK::This: return d.expr_this(e, args...);
            case EK::Name: return d.expr_name(e, args...);
            case EK::Scoped: return d.expr_scoped(e, args...);
            case EK::Construct: return d.expr_construct(e, args...);
            case EK::Call: return d.expr_call(e, args...);
            case EK::Member: return d.expr_member(e, args...);
            case EK::Index: return d.expr_index(e, args...);
            case EK::Unary: return d.expr_unary(e, args...);
            case EK::Binary: return d.expr_binary(e, args...);
            case EK::Assign: return d.expr_assign(e, args...);
            case EK::Cond: return d.expr_cond(e, args...);
            case EK::Cast: return d.expr_cast(e, args...);
            case EK::New: return d.expr_new(e, args...);
            case EK::Delete: return d.expr_delete(e, args...);
            case EK::PackExpand: return d.expr_pack_expand(e, args...);
            case EK::Fold: return d.expr_fold(e, args...);
            case EK::SizeofPack: return d.expr_sizeof_pack(e, args...);
            case EK::Comma: return d.expr_comma(e, args...);
        }
        detail::bad_kind();
    }

    // Fallbacks: every handler the derived class does not define ends up in `expr_default`.
    R expr_int(const Expr& e, Args... a) { return fallback(e, a...); }
    R expr_float(const Expr& e, Args... a) { return fallback(e, a...); }
    R expr_char(const Expr& e, Args... a) { return fallback(e, a...); }
    R expr_str(const Expr& e, Args... a) { return fallback(e, a...); }
    R expr_bool(const Expr& e, Args... a) { return fallback(e, a...); }
    R expr_null(const Expr& e, Args... a) { return fallback(e, a...); }
    R expr_this(const Expr& e, Args... a) { return fallback(e, a...); }
    R expr_name(const Expr& e, Args... a) { return fallback(e, a...); }
    R expr_scoped(const Expr& e, Args... a) { return fallback(e, a...); }
    R expr_construct(const Expr& e, Args... a) { return fallback(e, a...); }
    R expr_call(const Expr& e, Args... a) { return fallback(e, a...); }
    R expr_member(const Expr& e, Args... a) { return fallback(e, a...); }
    R expr_index(const Expr& e, Args... a) { return fallback(e, a...); }
    R expr_unary(const Expr& e, Args... a) { return fallback(e, a...); }
    R expr_binary(const Expr& e, Args... a) { return fallback(e, a...); }
    R expr_assign(const Expr& e, Args... a) { return fallback(e, a...); }
    R expr_cond(const Expr& e, Args... a) { return fallback(e, a...); }
    R expr_cast(const Expr& e, Args... a) { return fallback(e, a...); }
    R expr_new(const Expr& e, Args... a) { return fallback(e, a...); }
    R expr_delete(const Expr& e, Args... a) { return fallback(e, a...); }
    R expr_pack_expand(const Expr& e, Args... a) { return fallback(e, a...); }
    R expr_fold(const Expr& e, Args... a) { return fallback(e, a...); }
    R expr_sizeof_pack(const Expr& e, Args... a) { return fallback(e, a...); }
    R expr_comma(const Expr& e, Args... a) { return fallback(e, a...); }

private:
    R fallback(const Expr& e, Args... a) { return static_cast<Derived&>(*this).expr_default(e, a...); }
};

/// Visitor over statements (`SK`). Handlers: `stmt_<kind>(const Stmt&, Args...)`.
template <class Derived, class R = void, class... Args>
class StmtVisitor {
public:
    R visit_stmt(const Stmt& s, Args... args) {
        Derived& d = static_cast<Derived&>(*this);
        switch (s.kind) {
            case SK::Decl: return d.stmt_decl(s, args...);
            case SK::Expr: return d.stmt_expr(s, args...);
            case SK::If: return d.stmt_if(s, args...);
            case SK::While: return d.stmt_while(s, args...);
            case SK::DoWhile: return d.stmt_do_while(s, args...);
            case SK::For: return d.stmt_for(s, args...);
            case SK::Block: return d.stmt_block(s, args...);
            case SK::Break: return d.stmt_break(s, args...);
            case SK::Continue: return d.stmt_continue(s, args...);
            case SK::Return: return d.stmt_return(s, args...);
            case SK::Empty: return d.stmt_empty(s, args...);
        }
        detail::bad_kind();
    }

    R stmt_decl(const Stmt& s, Args... a) { return fallback(s, a...); }
    R stmt_expr(const Stmt& s, Args... a) { return fallback(s, a...); }
    R stmt_if(const Stmt& s, Args... a) { return fallback(s, a...); }
    R stmt_while(const Stmt& s, Args... a) { return fallback(s, a...); }
    R stmt_do_while(const Stmt& s, Args... a) { return fallback(s, a...); }
    R stmt_for(const Stmt& s, Args... a) { return fallback(s, a...); }
    R stmt_block(const Stmt& s, Args... a) { return fallback(s, a...); }
    R stmt_break(const Stmt& s, Args... a) { return fallback(s, a...); }
    R stmt_continue(const Stmt& s, Args... a) { return fallback(s, a...); }
    R stmt_return(const Stmt& s, Args... a) { return fallback(s, a...); }
    R stmt_empty(const Stmt& s, Args... a) { return fallback(s, a...); }

private:
    R fallback(const Stmt& s, Args... a) { return static_cast<Derived&>(*this).stmt_default(s, a...); }
};

}  // namespace ast

/// Visitor over TIR expressions (`TKind`). Handlers: `texpr_<kind>(const TExprP&, Args...)`.
/// The node is passed as `TExprP`, because handlers often hand it on as a pointer.
template <class Derived, class R = void, class... Args>
class TExprVisitor {
public:
    R visit_texpr(const TExprP& e, Args... args) {
        Derived& d = static_cast<Derived&>(*this);
        switch (e->kind) {
            case TKind::Lit: return d.texpr_lit(e, args...);
            case TKind::Var: return d.texpr_var(e, args...);
            case TKind::Deref: return d.texpr_deref(e, args...);
            case TKind::AddrOf: return d.texpr_addr_of(e, args...);
            case TKind::Field: return d.texpr_field(e, args...);
            case TKind::Index: return d.texpr_index(e, args...);
            case TKind::Unary: return d.texpr_unary(e, args...);
            case TKind::Postfix: return d.texpr_postfix(e, args...);
            case TKind::Binary: return d.texpr_binary(e, args...);
            case TKind::Logical: return d.texpr_logical(e, args...);
            case TKind::Assign: return d.texpr_assign(e, args...);
            case TKind::Cond: return d.texpr_cond(e, args...);
            case TKind::Cast: return d.texpr_cast(e, args...);
            case TKind::Call: return d.texpr_call(e, args...);
            case TKind::VCall: return d.texpr_vcall(e, args...);
            case TKind::Construct: return d.texpr_construct(e, args...);
            case TKind::New: return d.texpr_new(e, args...);
            case TKind::Delete: return d.texpr_delete(e, args...);
            case TKind::Print: return d.texpr_print(e, args...);
            case TKind::ClassAssign: return d.texpr_class_assign(e, args...);
            case TKind::Comma: return d.texpr_comma(e, args...);
        }
        detail::bad_kind();
    }

    R texpr_lit(const TExprP& e, Args... a) { return fallback(e, a...); }
    R texpr_var(const TExprP& e, Args... a) { return fallback(e, a...); }
    R texpr_deref(const TExprP& e, Args... a) { return fallback(e, a...); }
    R texpr_addr_of(const TExprP& e, Args... a) { return fallback(e, a...); }
    R texpr_field(const TExprP& e, Args... a) { return fallback(e, a...); }
    R texpr_index(const TExprP& e, Args... a) { return fallback(e, a...); }
    R texpr_unary(const TExprP& e, Args... a) { return fallback(e, a...); }
    R texpr_postfix(const TExprP& e, Args... a) { return fallback(e, a...); }
    R texpr_binary(const TExprP& e, Args... a) { return fallback(e, a...); }
    R texpr_logical(const TExprP& e, Args... a) { return fallback(e, a...); }
    R texpr_assign(const TExprP& e, Args... a) { return fallback(e, a...); }
    R texpr_cond(const TExprP& e, Args... a) { return fallback(e, a...); }
    R texpr_cast(const TExprP& e, Args... a) { return fallback(e, a...); }
    R texpr_call(const TExprP& e, Args... a) { return fallback(e, a...); }
    R texpr_vcall(const TExprP& e, Args... a) { return fallback(e, a...); }
    R texpr_construct(const TExprP& e, Args... a) { return fallback(e, a...); }
    R texpr_new(const TExprP& e, Args... a) { return fallback(e, a...); }
    R texpr_delete(const TExprP& e, Args... a) { return fallback(e, a...); }
    R texpr_print(const TExprP& e, Args... a) { return fallback(e, a...); }
    R texpr_class_assign(const TExprP& e, Args... a) { return fallback(e, a...); }
    R texpr_comma(const TExprP& e, Args... a) { return fallback(e, a...); }

private:
    R fallback(const TExprP& e, Args... a) { return static_cast<Derived&>(*this).texpr_default(e, a...); }
};

/// Visitor over TIR statements (`TSK`). Handlers: `tstmt_<kind>(const TStmt&, Args...)`.
template <class Derived, class R = void, class... Args>
class TStmtVisitor {
public:
    R visit_tstmt(const TStmt& s, Args... args) {
        Derived& d = static_cast<Derived&>(*this);
        switch (s.kind) {
            case TSK::Expr: return d.tstmt_expr(s, args...);
            case TSK::Decl: return d.tstmt_decl(s, args...);
            case TSK::Init: return d.tstmt_init(s, args...);
            case TSK::SetVptr: return d.tstmt_set_vptr(s, args...);
            case TSK::Destroy: return d.tstmt_destroy(s, args...);
            case TSK::If: return d.tstmt_if(s, args...);
            case TSK::While: return d.tstmt_while(s, args...);
            case TSK::DoWhile: return d.tstmt_do_while(s, args...);
            case TSK::For: return d.tstmt_for(s, args...);
            case TSK::Block: return d.tstmt_block(s, args...);
            case TSK::Break: return d.tstmt_break(s, args...);
            case TSK::Continue: return d.tstmt_continue(s, args...);
            case TSK::Return: return d.tstmt_return(s, args...);
            case TSK::ReturnClass: return d.tstmt_return_class(s, args...);
        }
        detail::bad_kind();
    }

    R tstmt_expr(const TStmt& s, Args... a) { return fallback(s, a...); }
    R tstmt_decl(const TStmt& s, Args... a) { return fallback(s, a...); }
    R tstmt_init(const TStmt& s, Args... a) { return fallback(s, a...); }
    R tstmt_set_vptr(const TStmt& s, Args... a) { return fallback(s, a...); }
    R tstmt_destroy(const TStmt& s, Args... a) { return fallback(s, a...); }
    R tstmt_if(const TStmt& s, Args... a) { return fallback(s, a...); }
    R tstmt_while(const TStmt& s, Args... a) { return fallback(s, a...); }
    R tstmt_do_while(const TStmt& s, Args... a) { return fallback(s, a...); }
    R tstmt_for(const TStmt& s, Args... a) { return fallback(s, a...); }
    R tstmt_block(const TStmt& s, Args... a) { return fallback(s, a...); }
    R tstmt_break(const TStmt& s, Args... a) { return fallback(s, a...); }
    R tstmt_continue(const TStmt& s, Args... a) { return fallback(s, a...); }
    R tstmt_return(const TStmt& s, Args... a) { return fallback(s, a...); }
    R tstmt_return_class(const TStmt& s, Args... a) { return fallback(s, a...); }

private:
    R fallback(const TStmt& s, Args... a) { return static_cast<Derived&>(*this).tstmt_default(s, a...); }
};

/// Visitor over object initializations (`VIK`). Handlers: `var_init_<kind>(const VarInit&, Args...)`.
template <class Derived, class R = void, class... Args>
class VarInitVisitor {
public:
    R visit_var_init(const VarInit& v, Args... args) {
        Derived& d = static_cast<Derived&>(*this);
        switch (v.kind) {
            case VIK::None: return d.var_init_none(v, args...);
            case VIK::Expr: return d.var_init_expr(v, args...);
            case VIK::Ctor: return d.var_init_ctor(v, args...);
            case VIK::Aggregate: return d.var_init_aggregate(v, args...);
            case VIK::Zero: return d.var_init_zero(v, args...);
            case VIK::Array: return d.var_init_array(v, args...);
            case VIK::Seq: return d.var_init_seq(v, args...);
            case VIK::Each: return d.var_init_each(v, args...);
            case VIK::Elements: return d.var_init_elements(v, args...);
            case VIK::AssignFrom: return d.var_init_assign_from(v, args...);
        }
        detail::bad_kind();
    }

    R var_init_none(const VarInit& v, Args... a) { return fallback(v, a...); }
    R var_init_expr(const VarInit& v, Args... a) { return fallback(v, a...); }
    R var_init_ctor(const VarInit& v, Args... a) { return fallback(v, a...); }
    R var_init_aggregate(const VarInit& v, Args... a) { return fallback(v, a...); }
    R var_init_zero(const VarInit& v, Args... a) { return fallback(v, a...); }
    R var_init_array(const VarInit& v, Args... a) { return fallback(v, a...); }
    R var_init_seq(const VarInit& v, Args... a) { return fallback(v, a...); }
    R var_init_each(const VarInit& v, Args... a) { return fallback(v, a...); }
    R var_init_elements(const VarInit& v, Args... a) { return fallback(v, a...); }
    R var_init_assign_from(const VarInit& v, Args... a) { return fallback(v, a...); }

private:
    R fallback(const VarInit& v, Args... a) { return static_cast<Derived&>(*this).var_init_default(v, a...); }
};

}  // namespace cpp2c
