// Visitors over the AST and TIR node families (visitor pattern).
//
// The nodes are deliberately "wide": one struct per family with a kind field and the
// fields of all variants (see ast.hpp, tir.hpp). The classic visitor pattern needs a
// class per node type and a virtual `accept()`; here the kind field takes the place of
// the dynamic type. The visitor bases are templates in the style of Clang's
// `StmtVisitor`: `visit_<family>()` switches on the kind and calls the matching handler
// of the derived class. Dispatch is static – no virtual calls, and the node layout
// stays as it is.
//
// The derived class is found with C++23 "deducing this" (`this auto&& self`): every
// member of the base takes the object as an explicit parameter whose type is deduced
// as the most derived class at the call site. This replaces the classic CRTP
// (`ExprVisitor<Printer, …>` plus `static_cast<Derived&>(*this)`), so the base needs no
// `Derived` parameter and cannot be instantiated with the wrong one.
//
//   struct Printer : ast::ExprVisitor<std::string> {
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
//  * `visit_<family>()` must be called on the derived object (inside the derived class
//    simply `visit_expr(e)`; a temporary works too: `Printer{}.visit_expr(e)`), not
//    through a reference to the base class.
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
template <typename R = void, typename... Args>
class ExprVisitor {
public:
    R visit_expr(this auto&& self, const Expr& e, Args... args) {
        switch (e.kind) {
            case EK::Int: return self.expr_int(e, args...);
            case EK::Float: return self.expr_float(e, args...);
            case EK::Char: return self.expr_char(e, args...);
            case EK::Str: return self.expr_str(e, args...);
            case EK::Bool: return self.expr_bool(e, args...);
            case EK::Null: return self.expr_null(e, args...);
            case EK::This: return self.expr_this(e, args...);
            case EK::Name: return self.expr_name(e, args...);
            case EK::Scoped: return self.expr_scoped(e, args...);
            case EK::Construct: return self.expr_construct(e, args...);
            case EK::Call: return self.expr_call(e, args...);
            case EK::Member: return self.expr_member(e, args...);
            case EK::Index: return self.expr_index(e, args...);
            case EK::Unary: return self.expr_unary(e, args...);
            case EK::Binary: return self.expr_binary(e, args...);
            case EK::Assign: return self.expr_assign(e, args...);
            case EK::Cond: return self.expr_cond(e, args...);
            case EK::Cast: return self.expr_cast(e, args...);
            case EK::New: return self.expr_new(e, args...);
            case EK::Delete: return self.expr_delete(e, args...);
            case EK::PackExpand: return self.expr_pack_expand(e, args...);
            case EK::Fold: return self.expr_fold(e, args...);
            case EK::SizeofPack: return self.expr_sizeof_pack(e, args...);
            case EK::Comma: return self.expr_comma(e, args...);
            case EK::Lambda: return self.expr_lambda(e, args...);
            case EK::Throw: return self.expr_throw(e, args...);
            case EK::BraceList: return self.expr_brace_list(e, args...);
            case EK::Sizeof: return self.expr_sizeof(e, args...);
            case EK::Typeid: return self.expr_typeid(e, args...);
            case EK::ConceptId: return self.expr_concept_id(e, args...);
            case EK::Requires: return self.expr_requires(e, args...);
            case EK::Trait: return self.expr_trait(e, args...);
            case EK::VarTemplateId: return self.expr_var_template_id(e, args...);
            case EK::PackIndex: return self.expr_pack_index(e, args...);
            case EK::Reflect: return self.expr_reflect(e, args...);
            case EK::Splice: return self.expr_splice(e, args...);
            case EK::MetaConst: return self.expr_meta_const(e, args...);
        }
        detail::bad_kind();
    }

    // Fallbacks: every handler the derived class does not define ends up in `expr_default`.
    R expr_int(this auto& self, const Expr& e, Args... a) { return self.expr_default(e, a...); }
    R expr_float(this auto& self, const Expr& e, Args... a) { return self.expr_default(e, a...); }
    R expr_char(this auto& self, const Expr& e, Args... a) { return self.expr_default(e, a...); }
    R expr_str(this auto& self, const Expr& e, Args... a) { return self.expr_default(e, a...); }
    R expr_bool(this auto& self, const Expr& e, Args... a) { return self.expr_default(e, a...); }
    R expr_null(this auto& self, const Expr& e, Args... a) { return self.expr_default(e, a...); }
    R expr_this(this auto& self, const Expr& e, Args... a) { return self.expr_default(e, a...); }
    R expr_name(this auto& self, const Expr& e, Args... a) { return self.expr_default(e, a...); }
    R expr_scoped(this auto& self, const Expr& e, Args... a) { return self.expr_default(e, a...); }
    R expr_construct(this auto& self, const Expr& e, Args... a) { return self.expr_default(e, a...); }
    R expr_call(this auto& self, const Expr& e, Args... a) { return self.expr_default(e, a...); }
    R expr_member(this auto& self, const Expr& e, Args... a) { return self.expr_default(e, a...); }
    R expr_index(this auto& self, const Expr& e, Args... a) { return self.expr_default(e, a...); }
    R expr_unary(this auto& self, const Expr& e, Args... a) { return self.expr_default(e, a...); }
    R expr_binary(this auto& self, const Expr& e, Args... a) { return self.expr_default(e, a...); }
    R expr_assign(this auto& self, const Expr& e, Args... a) { return self.expr_default(e, a...); }
    R expr_cond(this auto& self, const Expr& e, Args... a) { return self.expr_default(e, a...); }
    R expr_cast(this auto& self, const Expr& e, Args... a) { return self.expr_default(e, a...); }
    R expr_new(this auto& self, const Expr& e, Args... a) { return self.expr_default(e, a...); }
    R expr_delete(this auto& self, const Expr& e, Args... a) { return self.expr_default(e, a...); }
    R expr_pack_expand(this auto& self, const Expr& e, Args... a) { return self.expr_default(e, a...); }
    R expr_fold(this auto& self, const Expr& e, Args... a) { return self.expr_default(e, a...); }
    R expr_sizeof_pack(this auto& self, const Expr& e, Args... a) { return self.expr_default(e, a...); }
    R expr_comma(this auto& self, const Expr& e, Args... a) { return self.expr_default(e, a...); }
    R expr_lambda(this auto& self, const Expr& e, Args... a) { return self.expr_default(e, a...); }
    R expr_throw(this auto& self, const Expr& e, Args... a) { return self.expr_default(e, a...); }
    R expr_brace_list(this auto& self, const Expr& e, Args... a) { return self.expr_default(e, a...); }
    R expr_sizeof(this auto& self, const Expr& e, Args... a) { return self.expr_default(e, a...); }
    R expr_typeid(this auto& self, const Expr& e, Args... a) { return self.expr_default(e, a...); }
    R expr_concept_id(this auto& self, const Expr& e, Args... a) { return self.expr_default(e, a...); }
    R expr_requires(this auto& self, const Expr& e, Args... a) { return self.expr_default(e, a...); }
    R expr_trait(this auto& self, const Expr& e, Args... a) { return self.expr_default(e, a...); }
    R expr_var_template_id(this auto& self, const Expr& e, Args... a) { return self.expr_default(e, a...); }
    R expr_pack_index(this auto& self, const Expr& e, Args... a) { return self.expr_default(e, a...); }
    R expr_reflect(this auto& self, const Expr& e, Args... a) { return self.expr_default(e, a...); }
    R expr_splice(this auto& self, const Expr& e, Args... a) { return self.expr_default(e, a...); }
    R expr_meta_const(this auto& self, const Expr& e, Args... a) { return self.expr_default(e, a...); }
};

/// Visitor over statements (`SK`). Handlers: `stmt_<kind>(const Stmt&, Args...)`.
template <typename R = void, typename... Args>
class StmtVisitor {
public:
    R visit_stmt(this auto&& self, const Stmt& s, Args... args) {
        switch (s.kind) {
            case SK::Decl: return self.stmt_decl(s, args...);
            case SK::Expr: return self.stmt_expr(s, args...);
            case SK::If: return self.stmt_if(s, args...);
            case SK::While: return self.stmt_while(s, args...);
            case SK::DoWhile: return self.stmt_do_while(s, args...);
            case SK::For: return self.stmt_for(s, args...);
            case SK::ForRange: return self.stmt_for_range(s, args...);
            case SK::Block: return self.stmt_block(s, args...);
            case SK::Break: return self.stmt_break(s, args...);
            case SK::Continue: return self.stmt_continue(s, args...);
            case SK::Return: return self.stmt_return(s, args...);
            case SK::Empty: return self.stmt_empty(s, args...);
            case SK::Try: return self.stmt_try(s, args...);
            case SK::Switch: return self.stmt_switch(s, args...);
            case SK::Case: return self.stmt_case(s, args...);
            case SK::Goto: return self.stmt_goto(s, args...);
            case SK::Label: return self.stmt_label(s, args...);
            case SK::StaticAssert: return self.stmt_static_assert(s, args...);
            case SK::ContractAssert: return self.stmt_contract_assert(s, args...);
            case SK::CoYield: return self.stmt_co_yield(s, args...);
            case SK::CoReturn: return self.stmt_co_return(s, args...);
        }
        detail::bad_kind();
    }

    R stmt_decl(this auto& self, const Stmt& s, Args... a) { return self.stmt_default(s, a...); }
    R stmt_expr(this auto& self, const Stmt& s, Args... a) { return self.stmt_default(s, a...); }
    R stmt_if(this auto& self, const Stmt& s, Args... a) { return self.stmt_default(s, a...); }
    R stmt_while(this auto& self, const Stmt& s, Args... a) { return self.stmt_default(s, a...); }
    R stmt_do_while(this auto& self, const Stmt& s, Args... a) { return self.stmt_default(s, a...); }
    R stmt_for(this auto& self, const Stmt& s, Args... a) { return self.stmt_default(s, a...); }
    R stmt_for_range(this auto& self, const Stmt& s, Args... a) { return self.stmt_default(s, a...); }
    R stmt_block(this auto& self, const Stmt& s, Args... a) { return self.stmt_default(s, a...); }
    R stmt_break(this auto& self, const Stmt& s, Args... a) { return self.stmt_default(s, a...); }
    R stmt_continue(this auto& self, const Stmt& s, Args... a) { return self.stmt_default(s, a...); }
    R stmt_return(this auto& self, const Stmt& s, Args... a) { return self.stmt_default(s, a...); }
    R stmt_empty(this auto& self, const Stmt& s, Args... a) { return self.stmt_default(s, a...); }
    R stmt_try(this auto& self, const Stmt& s, Args... a) { return self.stmt_default(s, a...); }
    R stmt_switch(this auto& self, const Stmt& s, Args... a) { return self.stmt_default(s, a...); }
    R stmt_case(this auto& self, const Stmt& s, Args... a) { return self.stmt_default(s, a...); }
    R stmt_goto(this auto& self, const Stmt& s, Args... a) { return self.stmt_default(s, a...); }
    R stmt_label(this auto& self, const Stmt& s, Args... a) { return self.stmt_default(s, a...); }
    R stmt_static_assert(this auto& self, const Stmt& s, Args... a) { return self.stmt_default(s, a...); }
    R stmt_contract_assert(this auto& self, const Stmt& s, Args... a) { return self.stmt_default(s, a...); }
    R stmt_co_yield(this auto& self, const Stmt& s, Args... a) { return self.stmt_default(s, a...); }
    R stmt_co_return(this auto& self, const Stmt& s, Args... a) { return self.stmt_default(s, a...); }
};

}  // namespace ast

/// Visitor over TIR expressions (`TKind`). Handlers: `texpr_<kind>(const TExprP&, Args...)`.
/// The node is passed as `TExprP`, because handlers often hand it on as a pointer.
template <typename R = void, typename... Args>
class TExprVisitor {
public:
    R visit_texpr(this auto&& self, const TExprP& e, Args... args) {
        switch (e->kind) {
            case TKind::Lit: return self.texpr_lit(e, args...);
            case TKind::Var: return self.texpr_var(e, args...);
            case TKind::Deref: return self.texpr_deref(e, args...);
            case TKind::AddrOf: return self.texpr_addr_of(e, args...);
            case TKind::Field: return self.texpr_field(e, args...);
            case TKind::Index: return self.texpr_index(e, args...);
            case TKind::Unary: return self.texpr_unary(e, args...);
            case TKind::Postfix: return self.texpr_postfix(e, args...);
            case TKind::Binary: return self.texpr_binary(e, args...);
            case TKind::Logical: return self.texpr_logical(e, args...);
            case TKind::Assign: return self.texpr_assign(e, args...);
            case TKind::Cond: return self.texpr_cond(e, args...);
            case TKind::Cast: return self.texpr_cast(e, args...);
            case TKind::Call: return self.texpr_call(e, args...);
            case TKind::VCall: return self.texpr_vcall(e, args...);
            case TKind::Construct: return self.texpr_construct(e, args...);
            case TKind::New: return self.texpr_new(e, args...);
            case TKind::Delete: return self.texpr_delete(e, args...);
            case TKind::Print: return self.texpr_print(e, args...);
            case TKind::ClassAssign: return self.texpr_class_assign(e, args...);
            case TKind::Comma: return self.texpr_comma(e, args...);
            case TKind::InitList: return self.texpr_init_list(e, args...);
            case TKind::BraceArgs: return self.texpr_brace_args(e, args...);
            case TKind::Destroy: return self.texpr_destroy(e, args...);
            case TKind::SizeOf: return self.texpr_size_of(e, args...);
            case TKind::TypeId: return self.texpr_type_id(e, args...);
        }
        detail::bad_kind();
    }

    R texpr_lit(this auto& self, const TExprP& e, Args... a) { return self.texpr_default(e, a...); }
    R texpr_var(this auto& self, const TExprP& e, Args... a) { return self.texpr_default(e, a...); }
    R texpr_deref(this auto& self, const TExprP& e, Args... a) { return self.texpr_default(e, a...); }
    R texpr_addr_of(this auto& self, const TExprP& e, Args... a) { return self.texpr_default(e, a...); }
    R texpr_field(this auto& self, const TExprP& e, Args... a) { return self.texpr_default(e, a...); }
    R texpr_index(this auto& self, const TExprP& e, Args... a) { return self.texpr_default(e, a...); }
    R texpr_unary(this auto& self, const TExprP& e, Args... a) { return self.texpr_default(e, a...); }
    R texpr_postfix(this auto& self, const TExprP& e, Args... a) { return self.texpr_default(e, a...); }
    R texpr_binary(this auto& self, const TExprP& e, Args... a) { return self.texpr_default(e, a...); }
    R texpr_logical(this auto& self, const TExprP& e, Args... a) { return self.texpr_default(e, a...); }
    R texpr_assign(this auto& self, const TExprP& e, Args... a) { return self.texpr_default(e, a...); }
    R texpr_cond(this auto& self, const TExprP& e, Args... a) { return self.texpr_default(e, a...); }
    R texpr_cast(this auto& self, const TExprP& e, Args... a) { return self.texpr_default(e, a...); }
    R texpr_call(this auto& self, const TExprP& e, Args... a) { return self.texpr_default(e, a...); }
    R texpr_vcall(this auto& self, const TExprP& e, Args... a) { return self.texpr_default(e, a...); }
    R texpr_construct(this auto& self, const TExprP& e, Args... a) { return self.texpr_default(e, a...); }
    R texpr_new(this auto& self, const TExprP& e, Args... a) { return self.texpr_default(e, a...); }
    R texpr_delete(this auto& self, const TExprP& e, Args... a) { return self.texpr_default(e, a...); }
    R texpr_print(this auto& self, const TExprP& e, Args... a) { return self.texpr_default(e, a...); }
    R texpr_class_assign(this auto& self, const TExprP& e, Args... a) { return self.texpr_default(e, a...); }
    R texpr_comma(this auto& self, const TExprP& e, Args... a) { return self.texpr_default(e, a...); }
    R texpr_init_list(this auto& self, const TExprP& e, Args... a) { return self.texpr_default(e, a...); }
    R texpr_brace_args(this auto& self, const TExprP& e, Args... a) { return self.texpr_default(e, a...); }
    R texpr_destroy(this auto& self, const TExprP& e, Args... a) { return self.texpr_default(e, a...); }
    R texpr_size_of(this auto& self, const TExprP& e, Args... a) { return self.texpr_default(e, a...); }
    R texpr_type_id(this auto& self, const TExprP& e, Args... a) { return self.texpr_default(e, a...); }
};

/// Visitor over TIR statements (`TSK`). Handlers: `tstmt_<kind>(const TStmt&, Args...)`.
template <typename R = void, typename... Args>
class TStmtVisitor {
public:
    R visit_tstmt(this auto&& self, const TStmt& s, Args... args) {
        switch (s.kind) {
            case TSK::Expr: return self.tstmt_expr(s, args...);
            case TSK::Decl: return self.tstmt_decl(s, args...);
            case TSK::Init: return self.tstmt_init(s, args...);
            case TSK::SetVptr: return self.tstmt_set_vptr(s, args...);
            case TSK::Destroy: return self.tstmt_destroy(s, args...);
            case TSK::If: return self.tstmt_if(s, args...);
            case TSK::While: return self.tstmt_while(s, args...);
            case TSK::DoWhile: return self.tstmt_do_while(s, args...);
            case TSK::For: return self.tstmt_for(s, args...);
            case TSK::Block: return self.tstmt_block(s, args...);
            case TSK::Break: return self.tstmt_break(s, args...);
            case TSK::Continue: return self.tstmt_continue(s, args...);
            case TSK::Return: return self.tstmt_return(s, args...);
            case TSK::ReturnClass: return self.tstmt_return_class(s, args...);
            case TSK::Throw: return self.tstmt_throw(s, args...);
            case TSK::Try: return self.tstmt_try(s, args...);
            case TSK::Switch: return self.tstmt_switch(s, args...);
            case TSK::Case: return self.tstmt_case(s, args...);
            case TSK::Goto: return self.tstmt_goto(s, args...);
            case TSK::Label: return self.tstmt_label(s, args...);
            case TSK::Yield: return self.tstmt_yield(s, args...);
            case TSK::CoReturn: return self.tstmt_co_return(s, args...);
        }
        detail::bad_kind();
    }

    R tstmt_expr(this auto& self, const TStmt& s, Args... a) { return self.tstmt_default(s, a...); }
    R tstmt_decl(this auto& self, const TStmt& s, Args... a) { return self.tstmt_default(s, a...); }
    R tstmt_init(this auto& self, const TStmt& s, Args... a) { return self.tstmt_default(s, a...); }
    R tstmt_set_vptr(this auto& self, const TStmt& s, Args... a) { return self.tstmt_default(s, a...); }
    R tstmt_destroy(this auto& self, const TStmt& s, Args... a) { return self.tstmt_default(s, a...); }
    R tstmt_if(this auto& self, const TStmt& s, Args... a) { return self.tstmt_default(s, a...); }
    R tstmt_while(this auto& self, const TStmt& s, Args... a) { return self.tstmt_default(s, a...); }
    R tstmt_do_while(this auto& self, const TStmt& s, Args... a) { return self.tstmt_default(s, a...); }
    R tstmt_for(this auto& self, const TStmt& s, Args... a) { return self.tstmt_default(s, a...); }
    R tstmt_block(this auto& self, const TStmt& s, Args... a) { return self.tstmt_default(s, a...); }
    R tstmt_break(this auto& self, const TStmt& s, Args... a) { return self.tstmt_default(s, a...); }
    R tstmt_continue(this auto& self, const TStmt& s, Args... a) { return self.tstmt_default(s, a...); }
    R tstmt_return(this auto& self, const TStmt& s, Args... a) { return self.tstmt_default(s, a...); }
    R tstmt_return_class(this auto& self, const TStmt& s, Args... a) { return self.tstmt_default(s, a...); }
    R tstmt_throw(this auto& self, const TStmt& s, Args... a) { return self.tstmt_default(s, a...); }
    R tstmt_try(this auto& self, const TStmt& s, Args... a) { return self.tstmt_default(s, a...); }
    R tstmt_switch(this auto& self, const TStmt& s, Args... a) { return self.tstmt_default(s, a...); }
    R tstmt_case(this auto& self, const TStmt& s, Args... a) { return self.tstmt_default(s, a...); }
    R tstmt_goto(this auto& self, const TStmt& s, Args... a) { return self.tstmt_default(s, a...); }
    R tstmt_label(this auto& self, const TStmt& s, Args... a) { return self.tstmt_default(s, a...); }
    R tstmt_yield(this auto& self, const TStmt& s, Args... a) { return self.tstmt_default(s, a...); }
    R tstmt_co_return(this auto& self, const TStmt& s, Args... a) { return self.tstmt_default(s, a...); }
};

/// Visitor over object initializations (`VIK`). Handlers: `var_init_<kind>(const VarInit&, Args...)`.
template <typename R = void, typename... Args>
class VarInitVisitor {
public:
    R visit_var_init(this auto&& self, const VarInit& v, Args... args) {
        switch (v.kind) {
            case VIK::None: return self.var_init_none(v, args...);
            case VIK::Expr: return self.var_init_expr(v, args...);
            case VIK::Ctor: return self.var_init_ctor(v, args...);
            case VIK::Aggregate: return self.var_init_aggregate(v, args...);
            case VIK::Zero: return self.var_init_zero(v, args...);
            case VIK::Array: return self.var_init_array(v, args...);
            case VIK::Seq: return self.var_init_seq(v, args...);
            case VIK::Each: return self.var_init_each(v, args...);
            case VIK::Elements: return self.var_init_elements(v, args...);
            case VIK::AssignFrom: return self.var_init_assign_from(v, args...);
        }
        detail::bad_kind();
    }

    R var_init_none(this auto& self, const VarInit& v, Args... a) { return self.var_init_default(v, a...); }
    R var_init_expr(this auto& self, const VarInit& v, Args... a) { return self.var_init_default(v, a...); }
    R var_init_ctor(this auto& self, const VarInit& v, Args... a) { return self.var_init_default(v, a...); }
    R var_init_aggregate(this auto& self, const VarInit& v, Args... a) {
        return self.var_init_default(v, a...);
    }
    R var_init_zero(this auto& self, const VarInit& v, Args... a) { return self.var_init_default(v, a...); }
    R var_init_array(this auto& self, const VarInit& v, Args... a) { return self.var_init_default(v, a...); }
    R var_init_seq(this auto& self, const VarInit& v, Args... a) { return self.var_init_default(v, a...); }
    R var_init_each(this auto& self, const VarInit& v, Args... a) { return self.var_init_default(v, a...); }
    R var_init_elements(this auto& self, const VarInit& v, Args... a) {
        return self.var_init_default(v, a...);
    }
    R var_init_assign_from(this auto& self, const VarInit& v, Args... a) {
        return self.var_init_default(v, a...);
    }
};

}  // namespace cpp2c
