# C89 Compliance Status

Preprocessor excluded. Features are assessed against ANSI C89/ISO C90.

## Deliberate Deviations from C89

- **K&R (old-style) function definitions are not supported** — only ANSI prototype-style definitions are accepted.
- **`//` line comments are supported** — a C99/C++ extension not present in C89.
- **Implicit `int` return type is not allowed** — every function must explicitly state its return type.
- **Implicit function declarations are not allowed** — a function must be declared or defined before it is called.
- **Bit fields in structs are not supported** — the syntax `type name : width;` is not parsed. Bit fields are rarely used in practice and add significant complexity (platform-specific packing, masking, alignment) for minimal benefit on this target.
- **Declarations may appear anywhere in a block** — C99 extension. In C89, all declarations within a `{}` block must precede all statements. This compiler accepts declarations interleaved with statements (e.g. `int a=1; a++; int b=a*2;`). Note: a function's frame is allocated once by its `enter`, so a memory-resident variable's storage exists from function entry even if its declaration appears later in the source.
- **`for`-init declarations** — C99 extension. `for (int i = 0; i < n; i++)` is supported. The loop variable is scoped to the for statement (condition, increment, and body). Implemented by creating an implicit hidden scope for the init declaration (`ND_FORSTMT`'s `symtable`).

## Statements

| Feature | Status | Notes |
|---|---|---|
| `if` / `if-else` | ✅ | |
| `while` | ✅ | |
| `do-while` | ✅ | |
| `for` | ✅ | init/cond/inc all optional (ND_EMPTY for absent parts); init may be a declaration (C99) |
| `switch` / `case` / `default` | ✅ | fall-through supported; selector evaluated once; comparison chain, or a jump table when dense enough (`jt_min_cases`, `jt_density`) |
| `break` | ✅ | works inside `while`, `for`, `do-while`, `switch` |
| `continue` | ✅ | works inside `while`, `for`, `do-while` |
| `goto` | ✅ | function-scoped labels; forward and backward jumps |
| Labeled statements (`lbl:`) | ✅ | pre-scan assigns numeric label IDs before codegen |
| `return` | ✅ | Auto-casts to declared return type |
| Compound statement `{ }` | ✅ | |

## Expressions and Operators

| Feature | Status | Notes |
|---|---|---|
| Arithmetic `+ - * /` | ✅ | |
| Modulo `%` | ✅ | |
| Compound assignment `+= -= *= /= %= &= \|= ^= <<= >>=` | ✅ | `ND_COMPOUND_ASSIGN` node in codegen (not desugared); avoids double-evaluation of LHS (e.g. `a[i++] += 1`) |
| Ternary `? :` | ✅ | ND_TERNARY node; right-associative via `cond_expr()` |
| Comma operator `,` (in expressions) | ✅ | `expr()` loops on commas; function args use `assign_expr()` |
| `sizeof` | ⚠️ | `sizeof(type-name)` and `sizeof(ident)` work, including `sizeof(struct tag)` and `sizeof(enum tag)`; `sizeof` applied to any other expression (e.g. `sizeof(*p)`, `sizeof(a[0])`, `sizeof(s.x)`, `sizeof(a+b)`) is not supported, and is not diagnosed either: it compiles and can yield a wrong value |
| Pre/post `++ --` | ✅ | |
| Unary `+ - ~ !` | ✅ | |
| Address-of `&` | ✅ | |
| Dereference `*` | ✅ | |
| Relational `< <= > >= == !=` | ✅ | |
| Logical `&& \|\|` (short-circuit) | ✅ | |
| Bitwise `& \| ^ << >>` | ✅ | |
| Cast `(type)expr` | ✅ | |
| Array subscript `a[i]` | ✅ | Rewritten to pointer arithmetic |
| Struct member `.` | ✅ | Including nested structs |
| Pointer member `->` | ✅ | `ND_MEMBER` with `op_kind == TK_ARROW`; the pointer is dereferenced to find the struct type |
| Function call | ✅ | Including recursion; multiple args supported |
| Assignment `=` | ✅ | |

## Types

| Feature | Status | Notes |
|---|---|---|
| `char` / `unsigned char` | ✅ | 1 byte |
| `short` / `unsigned short` | ✅ | 2 bytes |
| `int` / `unsigned int` | ✅ | 4 bytes (ILP32) |
| `long` / `unsigned long` | ✅ | 4 bytes — same width as `int`, distinct as a C type |
| `float` | ✅ | 4-byte IEEE 754; arithmetic, comparisons, and int↔float casts work |
| `double` | ✅ | Treated identically to `float` (no 64-bit FP distinction on target) |
| `void` | ✅ | |
| Pointers | ✅ | Including pointer arithmetic |
| Arrays (1-D and N-D) | ✅ | An array-typed parameter (`int a[]`, `int m[][3]`) decays to a pointer; subscripting through a pointer to an array works |
| `struct` | ✅ | Including nested structs, correct member offsets, assignment (`s1 = s2`), and return by value (callee-local slot + immediate caller copy-out — see `abi.md` §4.4) |
| `union` | ✅ | All members at offset 0; `is_union` flag in Type sets size = max member size |
| `enum` | ✅ | Tagged and anonymous enums; implicit/explicit/negative values; enum variables; sizeof(enum); case labels with enum constants |
| `typedef` | ✅ | Scalar, pointer, struct/union aliases; lexical scoping with shadowing |
| Function pointers | ✅ | Declare, assign, call via `fp(args)`, `(*fp)(args)`, `arr[i](args)`, `s.fp(args)`, `s->fp(args)`; pass as arguments; use as parameters (`int (*f)(int)`) |
| Bit fields in structs | N/A | Deliberately not supported — see deviations |
| `const` / `volatile` qualifiers | ⚠️ | `volatile` is honoured: every access through a volatile object, struct member or pointee is a real load or store, in order, never merged, hoisted, narrowed or deleted, and a volatile local lives in memory. Not supported: a qualifier on the pointer itself (`int *volatile p`) and volatile parameters. `const` is stored but not enforced |

## Declarations and Linkage

| Feature | Status | Notes |
|---|---|---|
| Multiple declarators (`int a, b;`) | ✅ | |
| Scalar initializer (`int x = 5;`) | ✅ | |
| Array initializer (`int a[] = {1,2,3};`) | ✅ | Including multi-dim |
| Struct/union initializer | ✅ | Flat and nested; partial init zero-fills remainder; brace elision; a union initialises its first member |
| Static initialisers | ✅ | Any constant expression (integer, float, address of a static object or string); laid out by type for globals and static locals; a non-constant initialiser is an error. An address plus an offset (`&a[2]`) is not supported (compile error) |
| `typedef` declarations | ✅ | Stored in `NS_TYPEDEF` per scope; a typedef declaration generates no code or data |
| `auto` | ⚠️ | Parsed; no semantic difference from default local |
| `register` | ⚠️ | Parsed; ignored (the register allocator decides where every value lives) |
| `static` (file scope) | ✅ | Internal linkage: label mangled to `_s{tu_index}_{name}`; invisible to other TUs |
| `static` (local) | ✅ | Persistent storage in data section; label `_ls{id}`; constant-expression initializers only, laid out like globals; anything else is a compile error |
| `extern` | ✅ | Suppresses data allocation; real definition upgrades the symbol; cross-TU globals pre-populated automatically |
| Forward declarations | ✅ | Functions declared before their definition resolve correctly via label references in assembly |
| K&R (old-style) function definitions | N/A | Deliberately not supported; ANSI prototype style only |

## Literals and Constants

| Feature | Status | Notes |
|---|---|---|
| Decimal integer constants | ✅ | |
| Hex constants (`0x…`) | ✅ | |
| Octal constants (`0…`) | ✅ | |
| Integer suffixes `u/U`, `l/L`, `ul/UL` | ✅ | |
| Floating-point constants | ✅ | Parsed and emitted as IEEE 754 via `immw`/`immwh` pair |
| Character constants (`'a'`, escape sequences) | ✅ | |
| String literals (`"…"`) | ✅ | `TK_STRING` token; escape decoding; adjacent concatenation; `char*` type; data emitted after the functions; `char s[]`/`char s[N]` init; the assembler resolves labels in data directives; global arrays of string-literal pointers (including cast wrappers like `(unsigned char*)"str"`) emit `long label` per element |

## Functions and Calling Convention

| Feature | Status | Notes |
|---|---|---|
| Function definitions with prototypes | ✅ | `int f(void)` (no params) and `int f()` (treated as no params) both accepted; the distinction between "zero params" and "unspecified params" is not enforced |
| Parameter passing (value) — scalars | ✅ | |
| Parameter passing (value) — structs | ✅ | Hidden-copy ABI: caller allocates a copy buffer, copies the struct, passes a pointer; callee accesses transparently. `va_arg(ap, struct P)` not supported — see variadic row. |
| Return values | ✅ | |
| Recursion | ✅ | |
| Variadic functions (`...`) | ✅ | `va_list` (typedef'd to `int`), `va_start`, `va_arg`, `va_end`; `putchar` CPU builtin (the `putchar rd` instruction, F1b 0x3f) |
| `va_arg` with struct type | ❌ | `va_arg(ap, struct P)` is not supported; the `va_arg` implementation reads a fixed-size slot sized by `sizeof(type)` but struct args are passed as hidden pointers under the struct-by-value ABI, so the two mechanisms are incompatible. Pass a `struct P *` and dereference instead. |

## Type Conversion and Promotion

| Feature | Status | Notes |
|---|---|---|
| Integer promotions (char/short → int in expressions) | ✅ | Applied in `check_operands` and `check_unary_operand` for all binary and most unary ops |
| Usual arithmetic conversions (mixed-type operands) | ✅ | Full C89 rank hierarchy: float > ulong > long > uint > int |
| Pointer ↔ integer conversions | ✅ | Used in tests (e.g. `a = 0x2000`) |
| Floating-point conversions | ✅ | `itof`/`ftoi` opcodes; int→float sign-extends first |
| Function-to-pointer decay | ✅ | Function designators used as values or passed as arguments decay to pointer-sized (4 bytes) |

### Target-Dependent Arithmetic Notes (ILP32)

The compiler now uses the **ILP32** type model: `char` 1, `short` 2, `int`/`long`/pointer 4. All notes below describe behavior under that model. Under the previous LP32 layout (`int` 2, pointer 2) the rules were different — see git history for that variant if needed.

- **`unsigned short` promotes to `int`** — `int` is 4 bytes and can represent every `unsigned short` value, so C89 §3.2.1.1 promotes to plain `int`, not `unsigned int`.
- **`short → int` emits `sxw`** — 16-bit sign-extension to 32 bits. (Was a no-op on the old LP32 layout.)
- **`unsigned short → int` / `unsigned int` is `zxw`** — 16-bit zero-extension to 32 bits. (Was a no-op on the old LP32 layout.)
- **`unsigned char → int` is `zxb`** — 8-bit zero-extension to 32 bits.
- **`(int)ptr` and `(ptr)int` are no-ops** — both are 4 bytes (`sizeof(int) == sizeof(void*)`), so the cast is identity at the IR level.
- **Function argument slot widening is applied** — The call-site code compares each argument's type against the declared parameter's. When widening is needed (e.g. `short` arg to `long` param), the caller sign- or zero-extends before pushing. Stack slots are 4 bytes minimum (CPU4 ABI: pushr is 4-byte aligned).
- **`int` vs `unsigned int` arithmetic** — both are 4 bytes; only sign-interpretation differs (comparisons, right-shift, division). Mixed `int`/`uint` arithmetic converts to `uint` per the conversions; bit patterns are identical for `+`, `-`, `*`.
- **`long` is functionally a synonym for `int`** — both 4 bytes, same alignment, distinct as C types. `printf("%d")` and `printf("%ld")` read identical 4-byte slots. (On a future 64-bit target, `long` would widen and the distinction would matter again.)

## Summary

**Implemented and working**: basic scalar types, pointers, 1-D/N-D arrays, structs (including assignment, pass by value, return by value (callee-local + caller copy-out ABI, `abi.md` §4.4), and global initialization with pointer-to-global fields), unions, `float`/`double` (IEEE 754 arithmetic, comparisons, int↔float casts), `if`/`while`/`for`/`do-while`, `switch`/`case`/`default`, `break`, `continue`, `goto`, labeled statements, all arithmetic and bitwise operators including `%`, all comparison and logical operators, unary `+ - ~ ! &` and dereference `*`, pre/post-increment/decrement, struct/union member access (`.` and `->`), explicit casts, array subscripting, function definitions and calls (multi-arg, recursive, argument slot widening/narrowing at call sites), integer constants (decimal/hex/octal), floating-point constants, string literals, compound assignment (`+=` `-=` `*=` `/=` `%=` `&=` `|=` `^=` `<<=` `>>=`), ternary `?:`, comma operator, `sizeof(type)`/`sizeof(ident)`/`sizeof(struct tag)`/`sizeof(enum tag)`, `typedef` (scalar/pointer/struct aliases with lexical scoping), `enum` (tagged/anonymous, implicit/explicit/negative values, enum variables, enum constants in expressions and case labels), variadic functions (`va_list`/`va_start`/`va_arg`/`va_end`), function pointers (declare, assign, call via `fp(args)`, `(*fp)(args)`, `arr[i](args)`, `s.fp(args)`, `s->fp(args)`, pass as arguments and parameters), per-TU compilation with `static` internal linkage and cross-TU `extern` resolution, `static` local variables (persistent storage in data section, compile-time-constant initializers, independent between functions), global arrays of pointer-to-string-literal (e.g. `char *names[] = {"a", "b"}` and with casts like `(unsigned char *)"str"`).

**Partially working**: `const`/`volatile` (stored, not enforced), `auto`/`register` (parsed, ignored).

**Not yet implemented**: bit fields (deliberate), `sizeof` on non-trivial expressions, predefined macros (`__FILE__`, `__LINE__`, `__DATE__`, `__TIME__`, `__STDC__`), `#` / `##` preprocessor operators, `va_arg` with struct type (use `struct P *` instead). `#error` halts compilation with the message; other unknown directives are silently ignored.

**Extensions beyond C89**: `//` line comments; declarations anywhere in a block (C99); `for`-init declarations (C99).
