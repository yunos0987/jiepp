%skeleton "lalr1.cc"
%require "3.2"
%defines
%define api.namespace {cf}
%define api.parser.class {CfParser}
%define api.value.type variant
%parse-param {CfValue& result}

%code requires {
#include "constfold/constfold_internal.hpp"
}

%code top {
#include "env/issue.hpp"
#include "util/text.hpp"
#include <bit>
#include <cstdint>
}

%code {
CfValue cflval;  // global semantic value shared with flex scanner
// Whether the last token yylex() returned, and the one before it, can end
// an operand (a literal, an identifier, a bare type keyword, TRUE/FALSE or
// ')'). Maintained by yylex(), reset by evaluate().
bool cf_last_token_ends_operand = false;
bool cf_prev_token_ends_operand = false;
// C1: the code eval_const_expr() should raise for a parse failure, chosen by
// error() below at the moment bison detects the error, from the token
// before the offending one (the offending token is the lookahead, the last
// one read). After a token that ends an operand the parser wanted an
// operator, ')' or the end, so a complete operand is followed by something
// else: INVALID_EXPRESSION ("1 x", "(1 x)", "(1"). After an operator, '('
// or at the start it wanted an operand that is not there:
// MISSING_EXPRESSION ("1 +", "(1) +", "()"), which is what gcc ("operator
// '+' has no right operand") and clang ("expected value in expression")
// report whether or not a parenthesised operand came earlier. error()
// itself raises no diagnostic (see below), so eval_const_expr() is the
// single place a parse failure is reported, using this code.
Issue::Code cf_error_code = Issue::Code::MISSING_EXPRESSION;
// See cf_note_failure() (constfold_internal.hpp) and eval_const_value().
Issue::Code cf_failure_code = Issue::Code::SUCCESS;
// See cf_value_diag() (constfold_internal.hpp); lowered by the actions in
// and_expr/or_expr, reset by evaluate().
int cf_unevaluated_depth = 0;
// See zero_divisor() below; reset by evaluate().
bool cf_zero_divisor = false;
// The expression being evaluated, quoted by integer_overflow() below; set by
// evaluate() for the length of the parse.
const std::string* cf_expr_text = nullptr;

// The lexer keeps the spelling of a type keyword (for the -Wundef message);
// the cast rule compares an upper-cased copy.
static std::string ascii_upper(std::string s) {
    for (char& ch : s) {
        if (ch >= 'a' && ch <= 'z')
            ch = static_cast<char>(ch - 'a' + 'A');
    }
    return s;
}

// PP54 (-Wundef): an identifier (or a bare type keyword) that the evaluator
// turns into 0. Off unless Issue::enable() was called; the enabled check
// comes first so the default run copies no text.
static void warn_undefined(const std::string& name,
                           std::source_location loc = std::source_location::current()) {
    if (Issue::is_enabled(Issue::Code::UNDEFINED_IDENTIFIER))
        cf_value_diag(Issue::Code::UNDEFINED_IDENTIFIER, name, false, loc);
}

extern int cflex(void);

static int yylex(cf::CfParser::semantic_type* yylval) {
    int tok = cflex();
    cf_prev_token_ends_operand = cf_last_token_ends_operand;
    switch (tok) {
    case cf::CfParser::token::CF_INT:
    case cf::CfParser::token::CF_FLOAT:
    case cf::CfParser::token::CF_INT_MIN_MAG:
    case cf::CfParser::token::CF_IDENT:
    case cf::CfParser::token::CF_TYPE_KW:
    case cf::CfParser::token::CF_TRUE:
    case cf::CfParser::token::CF_FALSE:
    case cf::CfParser::token::CF_RPAREN:
        cf_last_token_ends_operand = true;
        break;
    default:
        cf_last_token_ends_operand = false;
        break;
    }
    switch (tok) {
    case cf::CfParser::token::CF_INT:
    case cf::CfParser::token::CF_FLOAT:
    case cf::CfParser::token::CF_TYPE_KW:
    case cf::CfParser::token::CF_IDENT:
    // H: CF_INT_MIN_MAG carries cflval.text (the original spelling) for the
    // "integer literal overflow" diagnostic in unary_expr; without this
    // case the variant's CfValue slot is never constructed and every rule
    // that reads $1/$2 for this token (including $1.text) is undefined
    // behavior.
    case cf::CfParser::token::CF_INT_MIN_MAG:
        yylval->emplace<CfValue>(cflval);
        break;
    default:
        break;
    }
    return tok;
}

static CfValue make_bitstring(std::uint64_t raw, BitKind kind) {
    return CfValue::bitstring_value(raw & bit_mask(kind), kind);
}

static CfValue cast_int_literal_to_dword(const CfValue& v) {
    if (v.kind == ValueKind::Int)
        return make_bitstring(static_cast<std::uint32_t>(v.ival), BitKind::DWORD);
    return v;
}

// Division or modulo by zero in an evaluated operand (SPEC 6.3): PP52, and,
// like clang, the whole expression is false -- an evaluation failure, like a
// type error, but the parse goes on (evaluate() drops the value). Nothing in
// an unevaluated operand (SPEC 6.4).
static void zero_divisor(const char* what,
                         std::source_location loc = std::source_location::current()) {
    if (cf_unevaluated_depth > 0 || cf_zero_divisor)
        return;
    cf_value_diag(Issue::Code::INVALID_EXPRESSION, what, true, loc);
    cf_zero_divisor = true;
}

[[noreturn]] static void type_error() {
    cf_note_failure(Issue::Code::EXPR_TYPE_ERROR);
    ISSUE(EXPR_TYPE_ERROR);
    // The usual path: EXPR_TYPE_ERROR (PP50) is not in the abort set
    // (Issue::aborts()), so Issue::happen() above returns after counting it
    // (or, if PP50 is ignored, without doing anything; only --error-limit's
    // PP65 throws Issue::Exception from there). CfTypeError (not
    // Issue::Exception) stops the parse, and eval_const_expr() recognizes it
    // and recovers instead of an unrelated exception type escaping uncaught.
    throw CfTypeError();
}

// A3: perform +, -, *, and unary negation via uint64_t so that wraparound on
// signed overflow (e.g. INT64_MIN - 1) is well-defined two's-complement
// arithmetic instead of undefined behavior.
static int64_t wrap_neg(int64_t a) {
    return static_cast<int64_t>(static_cast<std::uint64_t>(0) - static_cast<std::uint64_t>(a));
}

// PP55 (SPEC 6.3): an Int operation whose mathematical result is not an Int
// (or, for a shift, whose count is outside 0..63). The value is still the
// wrapped one, so this is a warning only, like clang's "integer overflow in
// preprocessor expression" (one per operation). Value dependent: nothing in
// an unevaluated operand or after a division by zero (cf_value_diag()),
// which is tested here first so the quoted text is built only when reported.
static void integer_overflow(std::source_location loc = std::source_location::current()) {
    if (cf_unevaluated_depth > 0 || cf_zero_divisor)
        return;
    cf_value_diag(Issue::Code::INTEGER_OVERFLOW,
                  cf_expr_text ? Util::diag_clip(Util::escape_line_breaks(*cf_expr_text))
                               : std::string(),
                  /*failure=*/false, loc);
}

// The checked Int operations: the two's-complement result (wrapped mod
// 2^64), and PP55 when it differs from the mathematical one. The overflow is
// detected with __builtin_{add,sub,mul}_overflow.
static int64_t checked_add(int64_t a, int64_t b) {
    int64_t r;
    if (__builtin_add_overflow(a, b, &r))
        integer_overflow();
    return r;
}

static int64_t checked_sub(int64_t a, int64_t b) {
    int64_t r;
    if (__builtin_sub_overflow(a, b, &r))
        integer_overflow();
    return r;
}

static int64_t checked_mul(int64_t a, int64_t b) {
    int64_t r;
    if (__builtin_mul_overflow(a, b, &r))
        integer_overflow();
    return r;
}

// Unary minus: only -INT64_MIN does not fit (it stays INT64_MIN).
static int64_t checked_neg(int64_t a) {
    if (a == INT64_MIN)
        integer_overflow();
    return wrap_neg(a);
}

// D: shift count n and left operand v/L for '<<'/'>>' in {#if}. "Out of
// range" means n < 0 or n >= 64 (checked without shifting by an
// out-of-range or negative amount, which is undefined behavior). Neither
// helper below can trigger undefined behavior for any int64_t input: every
// left shift is an unsigned shift by a count in [0,63], and the only right
// shift is of a plain (possibly negative) int64_t by a count in [0,63],
// which C++20 defines as arithmetic (floor division by 2^n).
//
// Int follows clang's PPExpressionEvaluator (SPEC §6.3, rev2/rev3
// decision): out of range, '<<' gives 0 and '>>' behaves like a shift by
// 63 (-1 for a negative value, 0 otherwise). In range, both are the
// ordinary C shift.
//
// PP55, like clang: a count out of range (either direction), and a '<<' that
// shifts out a bit other than a copy of the sign bit, i.e. whose result is
// not v * 2^n (1 << 63, 3 << 62; not -1 << 63).
static int64_t shift_int(int64_t v, int64_t n, bool left) {
    if (n < 0 || n >= 64) {
        integer_overflow();
        return left ? 0 : (v < 0 ? -1 : 0);
    }
    if (left) {
        const std::uint64_t u = static_cast<std::uint64_t>(v);
        // Bits that may be shifted out without changing the value: the run
        // of leading copies of the sign bit, less the sign bit itself.
        const int room = (v < 0 ? std::countl_one(u) : std::countl_zero(u)) - 1;
        if (n > room)
            integer_overflow();
        return static_cast<int64_t>(u << n);
    }
    return v >> n;
}

// Bitstring is not a C type: out of range gives 0 for every width and both
// directions (coordinator decision, rev3) -- unlike Int's '>>', which does
// not clamp. In range, both directions are the ordinary logical shift
// (masked to width by the caller via make_bitstring()). No PP55: a bit
// string shift (IEC SHL/SHR) drops the bits shifted out by definition.
static std::uint64_t shift_bits(std::uint64_t v, int64_t n, bool left) {
    if (n < 0 || n >= 64)
        return 0;
    return left ? (v << n) : (v >> n);
}

static CfValue cast_to_bool(const CfValue& v) {
    switch (v.kind) {
    case ValueKind::Bool:      return v;
    case ValueKind::Int:       return CfValue::bool_value(v.ival != 0);
    case ValueKind::Bitstring: return CfValue::bool_value(v.bits != 0);
    case ValueKind::Float:     type_error();
    }
    type_error();
}

static int64_t cast_scalar_to_int(const CfValue& v) {
    switch (v.kind) {
    case ValueKind::Bool:      return v.bval ? 1 : 0;
    case ValueKind::Int:       return v.ival;
    case ValueKind::Float: {
        // A6: the valid range is the half-open [-2^63, 2^63). INT64_MAX is
        // not representable as a double (it rounds up to exactly 2^63), so
        // an inclusive upper bound would let 2^63 reach the conversion below,
        // which is undefined behavior. The negated form also rejects NaN.
        if (!(v.fval >= -0x1p63 && v.fval < 0x1p63)) {
            // Value dependent: nothing (not even a failure) in an
            // unevaluated operand (SPEC 6.4).
            cf_value_diag(Issue::Code::INVALID_EXPRESSION, "float value out of integer range", true);
            return 0;
        }
        return static_cast<int64_t>(v.fval);
    }
    case ValueKind::Bitstring: return static_cast<int64_t>(v.bits);
    }
    return 0;
}

// The shift count of '<<' / '>>' (SPEC 6.3): an Int, or a Bitstring read as a
// signed 64-bit pattern. A Bool or a Float is a type error (PP50), unlike
// cast_scalar_to_int(), which type casts and unary minus still use.
static int64_t shift_count(const CfValue& v) {
    if (v.kind == ValueKind::Int) return v.ival;
    if (v.kind == ValueKind::Bitstring) return static_cast<int64_t>(v.bits);
    type_error();
}

static CfValue compare_eq(const CfValue& lhs, const CfValue& rhs, bool equal) {
    if (lhs.kind == ValueKind::Bool && rhs.kind == ValueKind::Bool)
        return CfValue::bool_value(equal ? (lhs.bval == rhs.bval) : (lhs.bval != rhs.bval));
    if (lhs.kind == ValueKind::Int && rhs.kind == ValueKind::Int)
        return CfValue::bool_value(equal ? (lhs.ival == rhs.ival) : (lhs.ival != rhs.ival));
    if (lhs.kind == ValueKind::Float && rhs.kind == ValueKind::Float)
        return CfValue::bool_value(equal ? (lhs.fval == rhs.fval) : (lhs.fval != rhs.fval));
    if (lhs.kind == ValueKind::Bitstring && rhs.kind == ValueKind::Bitstring && lhs.bit_kind == rhs.bit_kind)
        return CfValue::bool_value(equal ? (lhs.bits == rhs.bits) : (lhs.bits != rhs.bits));
    type_error();
}

enum class CompareOp { LT, LE, GT, GE };

static CfValue compare_ord(const CfValue& lhs, const CfValue& rhs, CompareOp op) {
    if (lhs.kind == ValueKind::Int && rhs.kind == ValueKind::Int) {
        bool r = false;
        switch (op) {
        case CompareOp::LT: r = lhs.ival < rhs.ival; break;
        case CompareOp::LE: r = lhs.ival <= rhs.ival; break;
        case CompareOp::GT: r = lhs.ival > rhs.ival; break;
        case CompareOp::GE: r = lhs.ival >= rhs.ival; break;
        }
        return CfValue::bool_value(r);
    }
    if (lhs.kind == ValueKind::Float && rhs.kind == ValueKind::Float) {
        bool r = false;
        switch (op) {
        case CompareOp::LT: r = lhs.fval < rhs.fval; break;
        case CompareOp::LE: r = lhs.fval <= rhs.fval; break;
        case CompareOp::GT: r = lhs.fval > rhs.fval; break;
        case CompareOp::GE: r = lhs.fval >= rhs.fval; break;
        }
        return CfValue::bool_value(r);
    }
    type_error();
}

void cf::CfParser::error(const std::string& msg) {
    // C1: record the code only; do not raise here. Raising both here (with
    // bison's own "syntax error" text, which never carries the offending
    // expression) and again in eval_const_expr() after parse() returns
    // non-zero (with the expression text) reported every malformed {#if}/
    // {#elif} condition twice. eval_const_expr() is now the single place
    // that raises, using the code chosen here.
    (void)msg;
    cf_error_code = cf_prev_token_ends_operand ? Issue::Code::INVALID_EXPRESSION
                                               : Issue::Code::MISSING_EXPRESSION;
}
}

// The scanner (constfold.l) gives the older spellings \and\ / \or\ the same
// tokens as && / || (CF_LAND / CF_LOR), so both reach the same rules below.
%token CF_LNOT CF_LAND CF_LOR CF_LXOR
%token CF_TRUE CF_FALSE
%token CF_NOT CF_AND CF_OR CF_XOR CF_MOD
%token <CfValue> CF_TYPE_KW
%token <CfValue> CF_INT CF_FLOAT CF_INT_MIN_MAG
%token <CfValue> CF_IDENT
%token CF_LPAREN CF_RPAREN
%token CF_PLUS CF_MINUS CF_STAR CF_SLASH
%token CF_AMP CF_BANG CF_EQ CF_NE CF_LT CF_LE CF_GT CF_GE
%token CF_SHL CF_SHR
%token CF_HASH
%token CF_UNKNOWN
%token CF_END 0
// H: fails the build on any shift/reduce or reduce/reduce conflict,
// including in unary_expr/unary_core below (prototyped against bison 3.8.2:
// 0 conflicts for this split form; the naive "CF_MINUS unary_expr" + "CF_MINUS CF_INT_MIN_MAG" form
// gives 22 reduce/reduce conflicts).
%expect 0

%type <CfValue> expr or_expr and_expr xor_expr not_expr cmp_expr
%type <CfValue> shift_expr add_expr bor_expr bxor_expr band_expr mul_expr unary_expr unary_core primary
%type <CfValue> cast_value

%%

// The full typed value: eval_const_expr() takes its truth value for
// {#if}, eval_const_value() returns it as is.
start: expr { result = $1; }
     ;

expr: or_expr { $$ = $1; }
    ;

or_expr:
    and_expr                          { $$ = $1; }
  // The left operand is completely reduced before the first token of the
  // right one is shifted, so the mid-rule action below knows whether the
  // right operand is evaluated (SPEC 6.4). It must not throw: a Float left
  // operand counts as live and the final reduction reports PP50 as before.
  // The action's value is "the right operand is dead"; the final action
  // lowers the depth again before the unchanged cast_to_bool code.
  | or_expr CF_LOR <bool>{
        $$ = $1.kind != ValueKind::Float && $1.truthy();
        if ($$) ++cf_unevaluated_depth;
    } and_expr                        {
        if ($3) --cf_unevaluated_depth;
        CfValue lb = cast_to_bool($1), rb = cast_to_bool($4);
        $$ = CfValue::bool_value(lb.bval || rb.bval);
    }
  ;

and_expr:
    xor_expr                          { $$ = $1; }
  | and_expr CF_LAND <bool>{
        $$ = $1.kind != ValueKind::Float && !$1.truthy();
        if ($$) ++cf_unevaluated_depth;
    } xor_expr                        {
        if ($3) --cf_unevaluated_depth;
        CfValue lb = cast_to_bool($1), rb = cast_to_bool($4);
        $$ = CfValue::bool_value(lb.bval && rb.bval);
    }
  ;

xor_expr:
    not_expr                          { $$ = $1; }
  | xor_expr CF_LXOR not_expr         {
        CfValue lb = cast_to_bool($1), rb = cast_to_bool($3);
        $$ = CfValue::bool_value(lb.bval != rb.bval);
    }
  ;

not_expr:
    cmp_expr                          { $$ = $1; }
  | CF_LNOT not_expr                  {
        CfValue b = cast_to_bool($2);
        $$ = CfValue::bool_value(!b.bval);
    }
  ;

cmp_expr:
    shift_expr                        { $$ = $1; }
  | cmp_expr CF_EQ  shift_expr        { $$ = compare_eq($1, $3, true); }
  | cmp_expr CF_NE  shift_expr        { $$ = compare_eq($1, $3, false); }
  | cmp_expr CF_LT  shift_expr        { $$ = compare_ord($1, $3, CompareOp::LT); }
  | cmp_expr CF_LE  shift_expr        { $$ = compare_ord($1, $3, CompareOp::LE); }
  | cmp_expr CF_GT  shift_expr        { $$ = compare_ord($1, $3, CompareOp::GT); }
  | cmp_expr CF_GE  shift_expr        { $$ = compare_ord($1, $3, CompareOp::GE); }
  ;

shift_expr:
    add_expr                          { $$ = $1; }
  | shift_expr CF_SHL add_expr        {
        CfValue l = $1;
        int64_t n = shift_count($3);
        if (l.kind == ValueKind::Int) {
            $$ = CfValue::int_value(shift_int(l.ival, n, true));
        } else if (l.kind == ValueKind::Bitstring) {
            $$ = make_bitstring(shift_bits(l.bits, n, true), l.bit_kind);
        } else {
            type_error(); // a Bool or a Float left operand
        }
    }
  | shift_expr CF_SHR add_expr        {
        CfValue l = $1;
        int64_t n = shift_count($3);
        if (l.kind == ValueKind::Int) {
            $$ = CfValue::int_value(shift_int(l.ival, n, false));
        } else if (l.kind == ValueKind::Bitstring) {
            $$ = make_bitstring(shift_bits(l.bits, n, false), l.bit_kind);
        } else {
            type_error(); // a Bool or a Float left operand
        }
    }
  ;

add_expr:
    bor_expr                          { $$ = $1; }
  | add_expr CF_PLUS  bor_expr        {
        if ($1.kind == ValueKind::Int && $3.kind == ValueKind::Int)
            $$ = CfValue::int_value(checked_add($1.ival, $3.ival));
        else type_error();
    }
  | add_expr CF_MINUS bor_expr        {
        if ($1.kind == ValueKind::Int && $3.kind == ValueKind::Int)
            $$ = CfValue::int_value(checked_sub($1.ival, $3.ival));
        else type_error();
    }
  ;

bor_expr:
    bxor_expr                         { $$ = $1; }
  | bor_expr CF_OR bxor_expr          {
        if ($1.kind == ValueKind::Bool && $3.kind == ValueKind::Bool) {
            $$ = CfValue::bool_value($1.bval || $3.bval);
        } else {
            CfValue l = cast_int_literal_to_dword($1);
            CfValue r = cast_int_literal_to_dword($3);
            if (l.kind == ValueKind::Bitstring && r.kind == ValueKind::Bitstring && l.bit_kind == r.bit_kind)
                $$ = make_bitstring(l.bits | r.bits, l.bit_kind);
            else type_error();
        }
    }
  ;

bxor_expr:
    band_expr                         { $$ = $1; }
  | bxor_expr CF_XOR band_expr        {
        if ($1.kind == ValueKind::Bool && $3.kind == ValueKind::Bool) {
            $$ = CfValue::bool_value($1.bval != $3.bval);
        } else {
            CfValue l = cast_int_literal_to_dword($1);
            CfValue r = cast_int_literal_to_dword($3);
            if (l.kind == ValueKind::Bitstring && r.kind == ValueKind::Bitstring && l.bit_kind == r.bit_kind)
                $$ = make_bitstring(l.bits ^ r.bits, l.bit_kind);
            else type_error();
        }
    }
  ;

band_expr:
    mul_expr                          { $$ = $1; }
  | band_expr CF_AND mul_expr         {
        if ($1.kind == ValueKind::Bool && $3.kind == ValueKind::Bool) {
            $$ = CfValue::bool_value($1.bval && $3.bval);
        } else {
            CfValue l = cast_int_literal_to_dword($1);
            CfValue r = cast_int_literal_to_dword($3);
            if (l.kind == ValueKind::Bitstring && r.kind == ValueKind::Bitstring && l.bit_kind == r.bit_kind)
                $$ = make_bitstring(l.bits & r.bits, l.bit_kind);
            else type_error();
        }
    }
  | band_expr CF_AMP mul_expr         {
        if ($1.kind == ValueKind::Bool && $3.kind == ValueKind::Bool) {
            $$ = CfValue::bool_value($1.bval && $3.bval);
        } else {
            CfValue l = cast_int_literal_to_dword($1);
            CfValue r = cast_int_literal_to_dword($3);
            if (l.kind == ValueKind::Bitstring && r.kind == ValueKind::Bitstring && l.bit_kind == r.bit_kind)
                $$ = make_bitstring(l.bits & r.bits, l.bit_kind);
            else type_error();
        }
    }
  ;

mul_expr:
    unary_expr                        { $$ = $1; }
  | mul_expr CF_STAR  unary_expr      {
        if ($1.kind == ValueKind::Int && $3.kind == ValueKind::Int)
            $$ = CfValue::int_value(checked_mul($1.ival, $3.ival));
        else type_error();
    }
  | mul_expr CF_SLASH unary_expr      {
        if ($1.kind == ValueKind::Int && $3.kind == ValueKind::Int) {
            if ($3.ival == 0) { zero_divisor("division by zero"); $$ = CfValue::int_value(0); }
            // A3: INT64_MIN / -1 overflows the quotient, which traps in
            // hardware (SIGFPE-style crash) even though two's-complement
            // wraparound defines the result as INT64_MIN itself. 2^63 is not
            // an Int: PP55, like clang (the remainder below is 0 and fits).
            else if ($3.ival == -1) $$ = CfValue::int_value(checked_neg($1.ival));
            else $$ = CfValue::int_value($1.ival / $3.ival);
        } else type_error();
    }
  | mul_expr CF_MOD   unary_expr      {
        if ($1.kind == ValueKind::Int && $3.kind == ValueKind::Int) {
            if ($3.ival == 0) { zero_divisor("modulo by zero"); $$ = CfValue::int_value(0); }
            // A3: same overflow trap as division by -1; the remainder is
            // mathematically 0 but the hardware idiv instruction used for
            // '%' still traps before producing it.
            else if ($3.ival == -1) $$ = CfValue::int_value(0);
            else $$ = CfValue::int_value($1.ival % $3.ival);
        } else type_error();
    }
  ;

// H: split so the grammar (not the lexer) decides which occurrences of '-'
// are unary and adjacent to CF_INT_MIN_MAG (the 2^63 magnitude,
// "9223372036854775808"). unary_core's closure after CF_MINUS does not
// contain "unary_expr -> . CF_INT_MIN_MAG", so "CF_MINUS CF_INT_MIN_MAG" is
// the only place that magnitude becomes INT64_MIN with no diagnostic;
// everywhere else (bare, after '(', after another '+'/'not', as a binary
// operand) reduces through unary_expr's own CF_INT_MIN_MAG rule below,
// which reports the same PP52 "integer literal overflow" as today.
unary_expr:
    unary_core                        { $$ = $1; }
  | CF_INT_MIN_MAG                    {
        // C3: 2^63 bare (no preceding unary minus) still reports the
        // overflow, but the value is INT64_MIN (its low 64 bits, same as
        // "CF_MINUS CF_INT_MIN_MAG" below), not 0 -- gcc/clang both keep
        // going with the value after warning/erroring.
        cf_note_failure(Issue::Code::INVALID_EXPRESSION);
        ISSUE(INVALID_EXPRESSION, "integer literal overflow: " + $1.text);
        $$ = CfValue::int_value(INT64_MIN);
    }
  ;

unary_core:
    primary                           { $$ = $1; }
  | CF_MINUS CF_INT_MIN_MAG           { $$ = CfValue::int_value(INT64_MIN); }
  | CF_PLUS  unary_expr               {
        if ($2.kind == ValueKind::Int || $2.kind == ValueKind::Float) $$ = $2;
        else type_error();
    }
  | CF_MINUS unary_core               {
        if ($2.kind == ValueKind::Int) $$ = CfValue::int_value(checked_neg($2.ival));
        else if ($2.kind == ValueKind::Float) $$ = CfValue::float_value(-$2.fval);
        else type_error();
    }
  | CF_NOT   unary_expr               {
        if ($2.kind == ValueKind::Bool) {
            $$ = CfValue::bool_value(!$2.bval);
        } else if ($2.kind == ValueKind::Bitstring) {
            $$ = make_bitstring(~$2.bits, $2.bit_kind);
        } else if ($2.kind == ValueKind::Int) {
            CfValue bit = cast_int_literal_to_dword($2);
            $$ = make_bitstring(~bit.bits, bit.bit_kind);
        } else {
            type_error();
        }
    }
    // C's "!": logical negation at unary precedence, unlike \not\.
  | CF_BANG  unary_expr               {
        CfValue b = cast_to_bool($2);
        $$ = CfValue::bool_value(!b.bval);
    }
  ;

primary:
    CF_INT                            { $$ = $1; }
  | CF_FLOAT                          { $$ = $1; }
  | CF_TRUE                           { $$ = CfValue::bool_value(true); }
  | CF_FALSE                          { $$ = CfValue::bool_value(false); }
  | CF_IDENT                          { warn_undefined($1.text); $$ = CfValue::int_value(0); }
  | CF_LPAREN expr CF_RPAREN          { $$ = $2; }
  | CF_TYPE_KW CF_HASH cast_value     {
        const std::string kw = ascii_upper($1.text);
        if (kw == "BOOL") {
            $$ = cast_to_bool($3);
        } else {
            // The scanner (constfold.l) returns CF_TYPE_KW only for BOOL,
            // BYTE, WORD, DWORD and LWORD.
            const BitKind kind = kw == "BYTE"    ? BitKind::BYTE
                                 : kw == "WORD"  ? BitKind::WORD
                                 : kw == "DWORD" ? BitKind::DWORD
                                                 : BitKind::LWORD;
            $$ = make_bitstring(static_cast<uint64_t>(cast_scalar_to_int($3)), kind);
        }
    }
  | CF_TYPE_KW                        { warn_undefined($1.text); $$ = CfValue::int_value(0); }
  ;

cast_value:
    CF_TRUE                           { $$ = CfValue::bool_value(true); }
  | CF_FALSE                          { $$ = CfValue::bool_value(false); }
  | CF_INT                            { $$ = $1; }
  // H: a typed literal accepts the 2^63 magnitude directly (no diagnostic):
  // LWORD#9223372036854775808 = LWORD#16#8000000000000000, since the bit
  // pattern fits; narrower widths mask it like any other large value
  // (BYTE#9223372036854775808 = BYTE#16#00). LWORD#-9223372036854775808
  // goes through CF_MINUS cast_value below (wrap_neg of INT64_MIN).
  | CF_INT_MIN_MAG                    { $$ = CfValue::int_value(INT64_MIN); }
  | CF_FLOAT                          { $$ = $1; }
  | CF_MINUS cast_value               {
        if ($2.kind == ValueKind::Int) $$ = CfValue::int_value(wrap_neg($2.ival));
        else if ($2.kind == ValueKind::Float) $$ = CfValue::float_value(-$2.fval);
        else $$ = CfValue::int_value(wrap_neg(cast_scalar_to_int($2)));
    }
  | CF_PLUS  cast_value               { $$ = $2; }
  ;

%%
