// Semantikanalyse: Namensauflösung, Klassenlayout, vtables, Überladung,
// Typprüfung und Absenkung in die TIR.
//
// Ablauf:
//  1. alle Klassennamen registrieren,
//  2. Deklarationen in Quelltextreihenfolge verarbeiten (Klassen mit Feldern,
//     Methoden und vtable; freie Funktionen; Definitionen ausserhalb der
//     Klasse an ihre Deklaration hängen),
//  3. C-Namen vergeben (Name-Mangling bei Überladung),
//  4. alle Funktionsrümpfe prüfen und in TIR übersetzen.
//
// Die Implementierung ist auf sema.cpp (Deklarationen), sema_expr.cpp
// (Ausdrücke, Überladung) und sema_stmt.cpp (Anweisungen, Rümpfe) verteilt.
#pragma once

#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "ast.hpp"
#include "tir.hpp"

namespace cpp2c {

/// Führt die ganze Semantikanalyse durch. Wirft `CompileError`.
TProgram analyze(const ast::Program& program);

namespace sema {

using ast::Access;
using FnId = std::size_t;

/// Macht einen C++-Bezeichner als C-Bezeichner sicher.
std::string c_safe(const std::string& name);
std::string op_word(const std::string& sym, bool unary);

struct FieldInfo {
    std::string name, c_name;
    Type ty;
    bool konst = false;
    Access access = Access::Public;
    const ast::Init* init = nullptr;  // Standard-Initialisierer im Klassenrumpf
    Span span;
};

struct StaticInfo {
    std::string name, c_name;
    Type ty;
    bool konst = false;
    Access access = Access::Public;
    const ast::Init* init = nullptr;
    bool defined = false;
    Span span;
};

struct Slot {
    std::string name;
    std::vector<Type> params;
    bool is_const = false;
    Type ret;
    ClassId introducer = 0;
    std::optional<FnId> imp;
    std::string field;
    bool is_dtor = false;
};

/// Wert eines Template-Arguments.
struct TemplateValue {
    bool is_type = true;
    Type type;
    int64_t value = 0;
    bool is_pack = false;               // Parameterpack: `elems` enthält die Werte
    std::vector<TemplateValue> elems;
};

/// Packs am Ende einer Argumentliste auflösen: `<int, Pack{double, char}>` → `<int, double, char>`.
inline std::vector<TemplateValue> flatten(const std::vector<TemplateValue>& vals) {
    std::vector<TemplateValue> out;
    for (const auto& v : vals) {
        if (v.is_pack) out.insert(out.end(), v.elems.begin(), v.elems.end());
        else out.push_back(v);
    }
    return out;
}

struct PartialSpec {
    const ast::ClassDecl* decl = nullptr;                     // mit `spec_args` als Muster
    const std::vector<ast::TemplateParam>* params = nullptr;  // eigene Parameter
};

struct ClassTemplate {
    const ast::ClassDecl* decl = nullptr;  // primäres Template
    const std::vector<ast::TemplateParam>* params = nullptr;
    std::vector<const ast::Item*> members;     // Definitionen ausserhalb der Klasse
    std::map<std::string, ClassId> instances;  // Schlüssel: kodierte Argumente
    std::vector<PartialSpec> partials;                          // `template <class T> class K<T*>`
    std::map<std::string, const ast::ClassDecl*> explicit_specs;  // `template <> class K<int>`
    std::vector<std::pair<std::string, const ast::Item*>> member_specs;  // `template <> void K<int>::f()`
};

struct FuncTemplate {
    const ast::FuncDecl* decl = nullptr;
    const std::vector<ast::TemplateParam>* params = nullptr;
    std::map<std::string, FnId> instances;
    std::map<std::string, const ast::FuncDecl*> explicit_specs;  // `template <> f<int>(...)`
};

/// Member-Template einer Klasse (Methode oder Konstruktor).
struct MemberTemplate {
    std::string name;  // Methodenname bzw. Klassenname bei Konstruktoren
    bool is_ctor = false;
    Access access = Access::Public;
    const ast::FuncDecl* func = nullptr;   // Deklaration (Methode)
    const ast::CtorDecl* ctor = nullptr;   // Deklaration (Konstruktor)
    const std::vector<ast::TemplateParam>* params = nullptr;
    // Definition ausserhalb der Klasse (eigene Parameternamen)
    const ast::FuncDecl* def_func = nullptr;
    const ast::CtorDecl* def_ctor = nullptr;
    const std::vector<ast::TemplateParam>* def_params = nullptr;
    std::map<std::string, FnId> instances;
};

struct Class {
    std::string name;    // für Meldungen, bei Instanzen z. B. `Stapel<int>`
    std::string c_name;  // Name in C, z. B. `Stapel_i`
    std::string key;     // Schlüssel in `class_ids_`, z. B. `Aussen::Innen` oder `Liste_i::Knoten`
    std::optional<ClassId> outer;       // verschachtelt in dieser Klasse
    Access member_access = Access::Public;
    std::optional<std::string> tmpl;   // Instanz dieses Klassentemplates
    std::vector<TemplateValue> targs;
    bool from_primary = true;          // aus dem primären Template (nicht aus einer Spezialisierung)
    bool explicit_spec = false;        // aus einer expliziten Spezialisierung
    bool defined = false;
    Span span;
    std::optional<ClassId> base;
    std::vector<FieldInfo> fields;
    std::vector<StaticInfo> statics;
    std::vector<FnId> methods, ctors;
    std::optional<FnId> default_ctor, copy_ctor, dtor, assign;
    bool has_user_ctor = false;
    bool owns_vptr = false, polymorphic = false, is_abstract = false;
    std::vector<Slot> vtable;
    std::vector<MemberTemplate> member_templates;
    std::vector<std::string> friends, friend_classes;
    bool trivial_dtor = false, trivial_copy = false, trivial_default = false,
         trivial_assign = false, aggregate = false;
};

enum class FnKind { Free, Method, Ctor, Dtor };
enum class Implicit { DefaultCtor, CopyCtor, Assign, Dtor };

struct Body {
    const std::vector<ast::MemInit>* inits = nullptr;  // nur Konstruktoren
    const ast::Block* block = nullptr;
};

struct Param {
    std::optional<std::string> name;
    Type ty;
    bool konst = false;
    const ast::Expr* def = nullptr;
    Span span;
};

struct Func {
    std::string name;  // Name im Quelltext: `flaeche`, `operator+`, `Punkt`, `~Punkt`
    std::string c_name;
    FnKind kind = FnKind::Free;
    std::optional<ClassId> cls;
    std::optional<ClassId> self_class;  // Klasse des C-`this` (bei virtuellen: einführende Klasse)
    std::vector<Param> params;
    Type ret;
    bool is_static = false, is_const = false, is_virtual = false, is_pure = false,
         is_override = false;
    Access access = Access::Public;
    std::optional<size_t> slot;
    std::optional<Body> body;
    std::optional<Implicit> implicit;
    bool builtin = false, variadic = false;
    bool from_template = false;  // Instanz eines Funktionstemplates
    bool from_variadic = false;  // ... eines variadischen Funktionstemplates
    bool auto_ret = false;       // Rückgabetyp `auto`: wird aus dem ersten `return` abgeleitet
    bool ret_deducing = false;
    bool lazy = false;           // nur übersetzen, wenn benutzt (Template-Instanzen)
    bool used = false;
    std::string context;         // Zusatz für Fehlermeldungen, z. B. "bei der Instanziierung von ..."
    Span span;

    std::vector<Type> param_types() const {
        std::vector<Type> v;
        for (const auto& p : params) v.push_back(p.ty);
        return v;
    }
    bool is_defined() const { return body || implicit || builtin; }
};

struct GlobalVar {
    std::string c_name;
    Type ty;
    bool konst = false;
    const ast::Init* init = nullptr;
    Span span;
};

/// Wie eine lokale Variable im C-Code abgelegt ist.
enum class LocalMode {
    Direct,  // direkt
    Deref,   // als Zeiger (Referenzen, Klassenparameter als Wert)
};

struct Local {
    Type ty;
    bool konst = false;
    std::string c_name;
    LocalMode mode = LocalMode::Direct;
};

/// Kontext der gerade geprüften Funktion.
struct Ctx {
    std::optional<size_t> fid;  // geprüfte Funktion
    bool auto_ret = false;      // Rückgabetyp wird beim ersten `return` festgelegt
    std::optional<ClassId> cls;
    bool has_this = false;
    bool this_const = false;
    Type ret;
    std::vector<std::map<std::string, Local>> scopes{1};
    int loops = 0;
    std::string fn_name;
};

/// Ergebnis der Überladungsbewertung: Funktion und Rang je Argument.
struct Scored {
    FnId f;
    std::vector<int> ranks;
};

class Sema {
public:
    TProgram run(const ast::Program& program);

private:
    std::vector<Class> classes_;
    std::map<std::string, ClassId> class_ids_;
    std::vector<ClassId> class_order_;
    std::vector<Func> funcs_;
    std::map<std::string, std::vector<FnId>> free_fns_;
    std::map<std::string, GlobalVar> globals_;
    std::vector<std::string> global_order_;
    Ctx cx_;
    int tmp_counter_ = 0;
    std::map<std::string, ClassTemplate> class_templates_;
    std::map<std::string, std::vector<FuncTemplate>> fn_templates_;
    std::deque<std::unique_ptr<ast::Item>> owned_;  // instanziierte Syntaxbäume
    /// Methodenrümpfe von Klasseninstanzen, die noch nicht kopiert sind: Platzhalter-Block
    /// → Kopiervorgang. check_function füllt einen Rumpf erst, wenn er gebraucht wird.
    std::unordered_map<const ast::Block*, std::function<void()>> pending_bodies_;
    void fill_body(const ast::Block* b);
    bool declarations_done_ = false;

    // ----- Fehlererholung -----
    Diagnostics diag_;
    /// Namen, deren Deklaration fehlschlug: Meldungen, die sie nennen, wären Folgefehler.
    std::set<std::string> poisoned_;
    /// Zusatz für Meldungen aus der gerade geprüften Funktion, z. B. „bei der Instanziierung von …“.
    std::string err_context_;
    /// Fehler merken statt abbrechen (Folgefehler werden verworfen).
    void report(const CompileError& e);
    /// Führt `f` aus; ein Fehler wird gemeldet und `false` geliefert.
    template <class F>
    bool guarded(F&& f) {
        try {
            f();
            return true;
        } catch (const CompileError& e) {
            report(e);
            return false;
        }
    }
    void poison_item(const ast::Item& item);

    // ----- sema_template.cpp: Templates --------------------------------------
    int const_depth_ = 0;
    /// Schon berechnete statische Konstanten `K::wert`, Schlüssel (Besitzer, Feldname).
    /// Ohne den Cache wird `Fib<N - 1>::wert + Fib<N - 2>::wert` exponentiell oft ausgewertet.
    std::map<std::pair<ClassId, std::string>, int64_t> static_values_;
    int64_t const_value(const ast::Expr& e);
    void declare_template_item(const ast::Item& item);
    void declare_function_spec(const ast::Item& item);
    void apply_member_spec(const ast::Item& item, ClassId inst);
    bool match_spec(const ast::AType& pat, const Type& t, const std::set<std::string>& names,
                    std::map<std::string, TemplateValue>& b, Span span);
    bool match_spec_arg(const ast::TemplateArg& pat, const TemplateValue& v, const std::set<std::string>& names,
                        std::map<std::string, TemplateValue>& b, Span span);
    bool match_spec_list(const std::vector<ast::TemplateArg>& pats, const std::vector<TemplateValue>& vals,
                         const std::set<std::string>& names, std::map<std::string, TemplateValue>& b, Span span);
    bool more_specialized(const PartialSpec& a, const PartialSpec& b);
    std::vector<TemplateValue> template_values(const std::vector<ast::TemplateParam>& params,
                                               const std::vector<ast::TemplateArg>& args, Span span,
                                               const std::string& what);
    std::string template_key(const std::vector<TemplateValue>& vals) const;
    std::string template_display(const std::string& name, const std::vector<TemplateValue>& vals) const;
    ClassId instantiate_class(const std::string& name, const std::vector<ast::TemplateArg>& args, Span span);
    void apply_template_member(const ast::Item& item, ClassId inst);
    FnId instantiate_function(const std::string& name, size_t index, const std::vector<TemplateValue>& vals,
                              Span span);
    std::optional<std::vector<TemplateValue>> deduce_args(const std::vector<ast::ParamDecl>& fparams,
                                                          const std::vector<ast::TemplateParam>& params, bool has_targs,
                                                          const std::vector<ast::TemplateArg>& targs,
                                                          const std::vector<TExprP>& args, Span span);
    FnId instantiate_member_template(ClassId c, size_t k, const std::vector<TemplateValue>& vals, Span span);
    void attach_member_template_def(ClassId c, const ast::Item& item, const std::vector<ast::TemplateParam>& params);
    /// Methoden und Methoden-Instanzen mit diesem Namen (Namensverdeckung wie bei `find_methods`).
    std::optional<std::vector<FnId>> method_candidates(ClassId cls, const std::string& name,
                                                       const std::vector<TExprP>& args, bool has_targs,
                                                       const std::vector<ast::TemplateArg>& targs, Span span);
    std::vector<FnId> ctor_template_candidates(ClassId c, const std::vector<TExprP>& args, Span span);
    std::vector<FnId> template_candidates(const std::string& name, bool has_targs,
                                          const std::vector<ast::TemplateArg>& targs,
                                          const std::vector<TExprP>& args, Span span);
    bool deduce(const ast::AType& pattern, const Type& arg, const std::set<std::string>& fixed,
                std::map<std::string, TemplateValue>& b, bool top) const;
    std::string short_name(ClassId c) const { return classes_[c].tmpl ? *classes_[c].tmpl : classes_[c].name; }
    void name_class(ClassId id);
    void name_late_free(FnId f);
    void check_class_complete(ClassId id) const;
    ClassId scoped_class(const ast::Expr& e);

    // ----- sema.cpp: Deklarationen -------------------------------------------
    void add_builtins();
    Type resolve_type(const ast::AType& t, Span span);
    void require_complete(const Type& t, Span span) const;
    std::optional<std::string> base_path(ClassId d, ClassId b) const;
    bool is_derived(ClassId d, ClassId b) const { return base_path(d, b).has_value(); }
    std::vector<Param> resolve_params(const std::vector<ast::ParamDecl>& params);
    FnId add_func(Func f);
    void declare_item(const ast::Item& item);
    FnId declare_free(const ast::FuncDecl& f);
    void declare_class(const ast::ClassDecl& decl);
    ClassId register_nested(ClassId outer, const ast::ClassDecl& decl, Access access);
    bool is_nested_in(std::optional<ClassId> inner, ClassId outer) const;
    void declare_field(ClassId id, const ast::VarDecl& v, bool is_static, Access access);
    FnId declare_method(ClassId id, const ast::FuncDecl& f, Access access);
    void declare_ctor(ClassId id, const ast::CtorDecl& c, Access access);
    void add_implicit_members(ClassId id);
    void build_vtable(ClassId id);
    void compute_traits(ClassId id);
    void attach_out_of_line(const ast::Item& item, bool replace = false);
    std::string type_code(const Type& t) const;
    void assign_names(const std::vector<FnId>& ids, const std::function<std::string(const Func&)>& base);
    void finish_declarations();
    TProgram check_all();
    TExprP constant_init(const Type& ty, const ast::Init* init, bool konst, Span span);
    Type lower_param(const Type& t) const;
    Type lower_ret(const Type& t) const;
    ClassLayout layout(ClassId id) const;

public:
    std::string type_name(const Type& t) const;
    int64_t const_value_public(const ast::Expr& e) { return const_value(e); }

private:
    // ----- sema_expr.cpp: Ausdrücke ----------------------------------------
    const Local* lookup_local(const std::string& name) const;
    static TExprP local_expr(const Local& l);
    TExprP this_obj() const;
    bool find_field(ClassId cls, const std::string& name, ClassId& owner, FieldInfo& f, std::string& path) const;
    bool find_static(ClassId cls, const std::string& name, ClassId& owner, StaticInfo& s) const;
    std::optional<std::vector<FnId>> find_methods(ClassId cls, const std::string& name) const;
    bool is_friend(ClassId owner) const;
    void check_access(ClassId owner, Access access, const std::string& what, Span span) const;
    void require_defined(ClassId owner, const StaticInfo& st, Span span) const;
    std::optional<int> rank(const TExprP& e, const Type& to) const;
    TExprP convert(const TExprP& e, const Type& to, Span span);
    TExprP class_value(const TExprP& e, ClassId to, Span span) const;
    TArg convert_arg(const TExprP& e, const Type& to, Span span);
    std::optional<std::vector<int>> score(FnId f, const TExprP* obj, const std::vector<TExprP>& args) const;
    FnId pick(const std::vector<Scored>& cands, const std::string& what, const std::vector<TExprP>& args, Span span) const;
    FnId resolve(const std::vector<FnId>& cands, const TExprP* obj, const std::vector<TExprP>& args,
                 const std::string& what, Span span) const;
    std::vector<TArg> build_args(FnId f, const std::vector<TExprP>& args, Span span);
    TExprP make_call(FnId f, TExprP obj, const std::vector<TExprP>& args, bool qualified, Span span);
    std::optional<FnId> find_operator(const std::string& sym, const TExprP& l, const TExprP* r, Span span);
    TExprP operator_call(FnId f, const TExprP& l, const TExprP* r, Span span);
    TExprP overloaded(const std::string& sym, const TExprP& l, const TExprP* r, Span span);
    TExprP assign_class(const TExprP& dst, const TExprP& src, Span span);
    void require_concrete(ClassId c, Span span) const;
    VarInitP ctor_call(FnId f, const std::vector<TExprP>& args, Span span);
    VarInitP default_init(ClassId c, Span span);
    VarInitP ctor_init(ClassId c, std::vector<TExprP> args, bool brace, Span span);
    VarInitP aggregate_init(ClassId c, const std::vector<TExprP>& args, Span span);
    std::vector<TExprP> exprs(const std::vector<ast::ExprP>& list);
    VarInitP class_init(ClassId c, const ast::Init& init, Span span);
    VarInitP init_for(const Type& ty, const ast::Init& init, Span span);
    TExprP expr(const ast::Expr& e);
    TExprP cond(const ast::Expr& e);
    TExprP name_expr(const std::string& name, Span span);
    TExprP object_of(const ast::Expr& o, bool arrow, Span span);
    TExprP field_access(const TExprP& obj, const std::string& name, Span span);
    TExprP call_expr(const ast::Expr& callee, const std::vector<ast::ExprP>& args, Span span);
    TExprP unary(ast::UnOp op, const ast::Expr& x, Span span);
    TExprP binary(ast::BinOp op, const ast::Expr& l, const ast::Expr& r, Span span);
    TExprP builtin_binary(ast::BinOp op, const TExprP& l, const TExprP& r, Span span);
    TExprP assign(const ast::Expr& e);

    // ----- sema_stmt.cpp: Anweisungen und Rümpfe ---------------------------
    std::string declare_local(const std::string& name, Type ty, bool konst, LocalMode mode, Span span);
    std::string fresh_temp();
    std::vector<TStmt> block(const std::vector<ast::StmtP>& stmts);
    std::vector<TStmt> sub(const ast::Stmt& s);
    std::vector<TStmt> loop_body(const ast::Stmt& s);
    void stmt(const ast::Stmt& s, std::vector<TStmt>& out);
    void return_stmt(const ast::Stmt& s, std::vector<TStmt>& out);
    std::optional<ClassId> destroy_of(const Type& ty) const;
    void var_decl(const ast::VarDecl& d, std::vector<TStmt>& out);
    void ref_decl(const ast::VarDecl& d, const Type& t, bool c, std::vector<TStmt>& out);
    TFunction check_function(FnId fid);
    std::map<FnId, TFunction> prechecked_;  // für `auto`-Rückgabe vorab geprüfte Funktionen
    void ensure_return_type(FnId f, Span span);
    TExprP this_part(const std::string& path, const Type& ty) const;
    std::vector<TStmt> ctor_prologue(ClassId c, const std::vector<ast::MemInit>& inits, Span span);
    TExprP other_part(ClassId c, const std::string& path, const Type& ty) const;
    std::vector<TStmt> implicit_copy(ClassId c) const;
    std::vector<TStmt> implicit_assign(ClassId c, Span span);
    std::vector<TStmt> vptr_reset(ClassId c) const;
    std::vector<TStmt> dtor_epilogue(ClassId c) const;
};

}  // namespace sema
}  // namespace cpp2c
