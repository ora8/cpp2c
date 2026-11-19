// Typisierte Zwischendarstellung (TIR).
//
// Die Semantikanalyse löst alle C++-Konzepte auf: Namen, Überladungen,
// implizites `this`, Referenzen (werden zu Zeigern), virtuelle Aufrufe,
// Konstruktor- und Destruktoraufrufe. Übrig bleibt etwas, das nahe an C ist;
// die Codegenerierung muss nur noch die Lebensdauer von Objekten verwalten.
//
// Alle Typen in der TIR sind "abgesenkt": Es gibt keine Referenztypen mehr.
// Knoten sind unveränderlich und werden über `shared_ptr` geteilt.
#pragma once

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "arena.hpp"
#include "ref_count_ptr.hpp"
#include "types.hpp"

namespace cpp2c {

struct TExpr;
// TIR-Knoten liegen in der Arena von TProgram (arena.hpp). Mehrere Stellen
// dürfen auf denselben Knoten zeigen; ein Referenzzähler ist nicht nötig.
using TExprP = arena_ptr<TExpr>;
struct VarInit;
using VarInitP = arena_ptr<VarInit>;

/// Wie ein Argument übergeben wird.
enum class ArgK {
    Val,       // Skalar oder Zeiger als Wert
    ClassVal,  // Klasse als Wert: Aufrufer legt eine Kopie an, übergibt deren Adresse
    Ref,       // Referenz: Adresse des Objekts (temporäre Klassenobjekte werden angelegt)
    RefTemp,   // `const T&` auf einen Skalar, der erst umgewandelt werden muss
};

struct TArg {
    ArgK kind = ArgK::Val;
    TExprP e;
    ClassId cls = 0;  // ClassVal
    Type ty;          // RefTemp
};

enum class TKind {
    Lit,          // s = C-Text
    Var,          // s = Name
    Deref,        // *a
    AddrOf,       // &a (temporäre Klassenobjekte werden angelegt)
    Field,        // a.s (s = C-Pfad, z. B. `_base.x`)
    Index,        // a[b]
    Unary,        // s a
    Postfix,      // a s
    Binary,       // a s b
    Logical,      // a && b (flag) bzw. a || b
    Assign,       // a s= b (s leer bei `=`)
    Cond,         // a ? b : c
    Cast,         // (ty) a
    Call,         // s(this = a, args); flag = Klassenrückgabe über `_ret`
    VCall,        // virtuell: Objektzeiger a, Slot s, cls = statische Klasse, cls2 = this-Klasse
    Construct,    // temporäres Objekt der Klasse cls, init
    New,          // new (Typ = ty.elem()), init
    Delete,       // delete a; del = Art, s = Destruktor/Slot, cls/cls2 wie bei VCall
    Print,        // Stream a << ...; print = Art, s = Format/Text, b = Wert
    ClassAssign,  // a = b (implizit erzeugter Operator der Klasse cls)
    Comma,        // a, b (aus Fold-Ausdrücken)
};

enum class PrintK { Fmt, Str, Endl };
enum class DeleteK { Plain, Dtor, Virtual };

struct TExpr {
    TKind kind = TKind::Lit;
    Type ty;
    bool lvalue = false;
    bool konst = false;  // nur für die Semantikanalyse: Objekt ist `const`
    std::string s;
    TExprP a, b, c;
    bool flag = false;
    std::vector<TArg> args;
    ClassId cls = 0, cls2 = 0;
    VarInitP init;
    PrintK print = PrintK::Fmt;
    DeleteK del = DeleteK::Plain;
};

/// Wie ein Objekt initialisiert wird.
enum class VIK {
    None,       // uninitialisiert bzw. trivialer Standardkonstruktor
    Expr,       // Skalar: Zuweisung; Klasse: aus dem Ausdruck konstruieren
    Ctor,       // func(&ziel, args...)
    Aggregate,  // feldweise
    Zero,       // mit Nullen füllen (Wert-Initialisierung)
    Array,      // Skalar-Array aus Initialisierungsliste
    Seq,        // mehrere Schritte nacheinander
    Each,       // Objekt-Array: jedes Element mit seq[0] initialisieren
    Elements,   // Objekt-Array: Element k mit seq[k] initialisieren
    AssignFrom, // Zuweisung (keine Konstruktion) aus e – für Arrays in `operator=`
};

struct AggField {
    std::string path;
    Type ty;
    VarInitP init;
};

struct VarInit {
    VIK kind = VIK::None;
    TExprP e;
    std::string func;
    std::vector<TArg> args;
    std::vector<AggField> fields;
    std::vector<TExprP> items;
    std::vector<VarInitP> seq;
};

enum class TSK {
    Expr,         // e
    Decl,         // name, ty, init, destroy
    Init,         // e = Ziel, ty, init (Basis/Feld im Konstruktor)
    SetVptr,      // e = Objekt, cls
    Destroy,      // e = Objekt, cls
    If,           // e, body, els (has_else)
    While,        // e, body
    DoWhile,      // body, e
    For,          // init_stmts, e (kann fehlen), step, body
    Block,        // body
    Break,
    Continue,
    Return,       // e (kann fehlen)
    ReturnClass,  // e wird nach `*_ret` konstruiert
};

struct TStmt {
    TSK kind = TSK::Expr;
    TExprP e, step;
    std::string name;
    Type ty;
    VarInitP init;
    std::optional<ClassId> destroy;
    ClassId cls = 0;
    std::vector<TStmt> body, els, init_stmts;
    bool has_else = false;
};

struct VSlot {
    std::string field;          // Feldname in der vtable-Struktur
    Type ret;
    std::vector<Type> params;   // nach `this` (inkl. `_ret` bei Klassenrückgabe)
    ClassId self_class = 0;     // Klasse des `this`-Zeigers
    std::optional<std::string> imp;  // fehlt bei rein virtuellen Methoden
};

struct ClassLayout {
    std::string name;
    std::optional<ClassId> base;
    bool owns_vptr = false;
    std::vector<std::pair<std::string, Type>> fields;
    std::optional<std::vector<VSlot>> vtable;
    std::optional<std::string> copy;    // fehlt = trivial (Strukturzuweisung)
    std::optional<std::string> assign;  // implizite Zuweisung; fehlt = trivial
    std::optional<std::string> assign_any;  // irgendeine Zuweisung `T& operator=(const T&)`; fehlt = trivial
    std::optional<std::pair<std::string, ClassId>> dtor;  // fehlt = trivial
};

struct TGlobal {
    std::string c_name;
    Type ty;
    TExprP init;  // kann fehlen
};

struct TFunction {
    std::string c_name;
    Type ret;
    std::vector<std::pair<std::string, Type>> params;
    std::optional<ClassId> downcast_this;
    std::vector<TStmt> body;
    std::vector<TStmt> epilogue;  // läuft nach dem Rumpf, auch bei `return`
    bool sret = false;
    bool is_main = false;
};

struct TProgram {
    std::shared_ptr<Arena> arena;       // besitzt alle TExpr- und VarInit-Knoten; zuerst, damit zuletzt zerstört
    std::vector<ClassLayout> classes;   // indiziert mit ClassId
    std::vector<ClassId> class_order;   // Definitionsreihenfolge
    std::vector<TGlobal> globals;
    std::vector<TFunction> functions;
};

// ----- Bausteine -------------------------------------------------------------

inline TExprP mk(TKind k, Type ty) {
    auto e = make_arena_ptr<TExpr>();
    e->kind = k;
    e->ty = std::move(ty);
    return e;
}

inline TExprP mk_lv(TKind k, Type ty, bool konst) {
    auto e = mk(k, std::move(ty));
    e->lvalue = true;
    e->konst = konst;
    return e;
}

inline TExprP mk_text(TKind k, std::string s, Type ty) {
    auto e = mk(k, std::move(ty));
    e->s = std::move(s);
    return e;
}

inline VarInitP vi(VIK k) {
    auto v = make_arena_ptr<VarInit>();
    v->kind = k;
    return v;
}

inline VarInitP vi_expr(TExprP e) {
    auto v = vi(VIK::Expr);
    v->e = std::move(e);
    return v;
}

}  // namespace cpp2c
