# Taipan Core Language Specification
## Draft 0.1

Taipan은 Python과 유사한 표면 문법을 사용하는 정적 타입 네이티브 시스템 프로그래밍 언어다.

Python과의 소스 호환성, 런타임 호환성, Python 객체 모델 호환성은 목표가 아니다. Python 문법의 익숙함을 빌리되, 의미론은 정적 컴파일·명시적 타입·결정적 메모리 수명·저수준 제어를 중심으로 독자적으로 정의한다.

---

# 1. 설계 목표

Taipan의 핵심 목표는 다음과 같다.

- Python에 가까운 간결한 문법
- 정적 타입 시스템
- 네이티브 AOT 컴파일
- 시스템 프로그래밍 가능
- GC 없음
- 메모리 안전성
- 컴파일러 기반 자동 메모리 계획
- 낮은 추상화 비용
- 강한 C ABI 상호운용성
- 범용적인 `comptime` 메타프로그래밍
- 작은 수의 직교적인 언어 기능
- 명확하고 상세한 컴파일러 진단
- 향후 self-hosting 가능

Taipan은 C++처럼 많은 독립 기능을 추가하여 고수준/저수준 프로그래밍을 모두 지원하지 않는다.

가능하면 소수의 일반적인 기능을 조합한다.

---

# 2. 핵심 원칙

## 2.1 GC는 존재하지 않는다

Taipan 언어와 표준 런타임에는 tracing GC가 존재하지 않는다.

컴파일러가 안전한 메모리 계획을 결정할 수 없는 경우 숨겨진 GC로 후퇴해서는 안 된다.

다음과 같은 것도 안전 코드의 암묵적 fallback으로 사용하지 않는다.

- tracing GC
- hidden reference counting
- opaque managed heap ownership

컴파일러가 안전성을 증명할 수 없다면 컴파일 오류를 발생시킨다.

명시적인 `unsafe`만이 정적 안전성 증명의 일부를 프로그래머에게 이전할 수 있다.

---

## 2.2 논리적 수명과 물리적 배치를 분리한다

언어 의미론은 다음을 다룬다.

- ownership
- lifetime
- aliasing
- access mode
- escape

다음은 기본적으로 컴파일러의 물리적 구현 결정이다.

- register
- inline storage
- stack
- region
- owned heap
- 자동 indirection

즉 사용자는 일반적인 코드에서 “이 객체는 heap에 있어야 한다”를 일일이 지정하지 않는다.

컴파일러가 의미론적 요구사항을 만족하는 물리적 배치를 계획한다.

그러나 이 결정은 완전히 불투명해서는 안 된다.

Taipan의 원칙은 다음과 같다.

> Hidden by default, observable on demand, constrainable when required.

---

# 3. 기본 문법

Taipan은 indentation-sensitive syntax를 사용한다.

탭과 공백 모두 지원한다.

Lexer는 들여쓰기를 논리적 indentation level로 정규화하여 Parser에 다음 토큰을 제공한다.

- `INDENT`
- `DEDENT`
- `NEWLINE`

Python과 비슷한 블록 문법을 사용한다.

```python
def add(a: i32, b: i32) -> i32:
    return a + b
```

---

# 4. 타입 시스템

Taipan은 정적 타입 언어다.

이름을 가진 변수, 매개변수, 함수 반환형 등은 원칙적으로 명시적인 타입 정보를 가진다.

```python
x: i32 = 10

def add(a: i32, b: i32) -> i32:
    return a + b
```

표현식은 문맥을 통해 타입이 결정될 수 있다.

---

## 4.1 정수 리터럴의 contextual typing

정수 리터럴은 처음부터 `i32` 타입을 갖는 것이 아니다.

Semantic analysis 내부에서는 아직 concretize되지 않은 integer literal로 표현할 수 있다.

예:

```python
x: i64 = 10
```

여기서 `10`은 주변의 expected type에 의해 `i64`가 된다.

마찬가지로:

```python
foo(10)
```

에서 `foo`의 매개변수 타입이 `u32`라면 범위가 유효한 경우 `10`은 `u32`로 concretize된다.

암묵적인 일반 numeric widening은 기본적으로 허용하지 않는다.

예:

```python
a: i32 = ...
b: i64 = ...

a + b
```

는 자동으로 `i64`로 승격시키지 않는다.

명시적인 변환을 요구한다.

---

# 5. Concrete data type: `struct`

Taipan에는 class inheritance를 갖는 `class` 개념을 두지 않는다.

구체적인 nominal data type은 `struct`로 표현한다.

```python
struct Vec2:
    x: f32
    y: f32

    def length(self) -> f32:
        ...
```

`struct`는 다음 특성을 갖는다.

- concrete nominal type
- field를 가질 수 있음
- method를 가질 수 있음
- 실제 값을 생성할 수 있음
- 정적 layout을 가짐
- inheritance 없음

물리적인 storage location은 `struct` 자체의 의미론이 아니다.

---

# 6. Protocol system: `proto`

`proto`는 타입이 제공해야 하는 능력 또는 계약을 표현한다.

Rust의 `trait`, Swift의 `protocol`과 유사한 역할을 한다.

```python
proto Addable[Rhs]:
    type Output

    def add(self, rhs: Rhs) -> Output
```

`proto` 자체는 concrete data type이 아니다.

따라서:

- storage layout을 갖지 않는다.
- 직접 instantiate할 수 없다.
- generic constraint로 사용된다.
- required method를 선언할 수 있다.
- associated type을 가질 수 있다.
- 향후 associated constant를 가질 수 있다.
- default method를 지원할 수 있다.

기본적인 proto dispatch는 compile-time static dispatch다.

런타임 dynamic dispatch가 필요하면 향후 별도의 `dyn` 또는 existential mechanism으로 정의한다.

`proto` 자체가 자동으로 vtable 기반 타입을 의미하지 않는다.

---

# 7. Proto conformance: `@follows`

타입이 proto를 만족한다는 사실은 declaration attribute로 선언한다.

```python
@follows[Addable[Vec2]]
struct Vec2:
    x: f32
    y: f32

    type Output = Vec2

    def add(self, rhs: Vec2) -> Vec2:
        ...
```

`@follows`는 inheritance가 아니다.

데이터나 구현을 상속하지 않는다.

의미는 다음과 같다.

> 이 타입은 지정된 proto의 계약을 만족한다고 선언한다.

Semantic analyzer는 conformance를 검증한다.

내부적으로 conformance 관계는 concrete type 자체의 부모 관계가 아니라 별도의 semantic relation으로 다룬다.

개념적으로:

```cpp
struct ProtoConformance {
    TypeId type;
    ProtoId proto;
};
```

와 같은 관계다.

---

## 7.1 Proto refinement

Proto 역시 다른 proto를 요구할 수 있다.

```python
proto Eq:
    def eq(self, other: Self) -> bool


@follows[Eq]
proto Ord:
    def compare(self, other: Self) -> Ordering
```

이는:

> `Ord`를 만족하는 타입은 `Eq` 역시 만족해야 한다.

는 의미다.

---

# 8. Generics

Generic parameterization은 proto와 별개의 기능이다.

예:

```python
def identity[T](value: T) -> T:
    return value
```

Proto는 generic constraint로 사용될 수 있다.

```python
def combine[T: Addable[T]](
    a: T,
    b: T
) -> T:
    return a.add(b)
```

여기서:

- `T`는 generic parameter
- `Addable[T]`는 proto constraint
- `combine`은 generic function

이다.

Taipan은 C++ template와 별개의 추가 template 언어를 만들지 않는다.

Generic parameterization과 `comptime`으로 필요한 기능을 구성한다.

---

# 9. `comptime`

Taipan의 compile-time metaprogramming은 `comptime`을 중심으로 통합한다.

별도의 다음 시스템을 각각 만들지 않는 것을 원칙으로 한다.

- macro language
- template metaprogramming language
- constexpr language
- compile-time scripting language

대신 일반 Taipan 코드를 compile time에 실행한다.

개념적으로:

```python
comptime:
    ...
```

또는 compile-time expression/function 형태를 사용할 수 있다.

정확한 표면 문법은 아직 최종 확정하지 않는다.

그러나 다음 의미론은 고정한다.

- `comptime`은 evaluation stage다.
- `comptime`은 별도의 타입 종류가 아니다.
- `comptime`은 별도의 SymbolKind가 아니다.
- Runtime과 compile-time evaluation을 semantic system이 구분한다.

개념적으로:

```cpp
enum class EvaluationStage {
    Runtime,
    Comptime,
};
```

를 사용한다.

---

# 10. Attributes

Taipan에는 Python의 decorator 개념이 존재하지 않는다.

`@` 문법은 Taipan 고유의 declaration attribute syntax다.

```python
@attribute
def foo():
    ...
```

또는:

```python
@attribute[arguments]
struct Foo:
    ...
```

Attribute는 선언에 정적인 의미, 제약 또는 compiler metadata를 부여한다.

예:

```python
@follows[Serializable]
struct Packet:
    ...
```

```python
@no_alloc
def realtime_callback():
    ...
```

```python
@inline
def hot_path():
    ...
```

잠재적으로:

```python
@extern["C"]
def malloc(size: usize) -> ptr[void]:
    ...
```

가능한 의미:

- `follows` → type/proto system
- `no_alloc` → memory/effect system
- `inline` → optimizer/backend hint
- `extern` → FFI/ABI system

Syntax layer는 attribute를 일반적인 형태로 파싱한다.

특정 attribute의 의미는 Semantic 단계 이후에서 해석한다.

즉 Parser에 `follows`, `no_alloc`, `inline` 각각의 전용 문법을 만들지 않는다.

개념적 AST:

```cpp
struct AstAttribute {
    std::string name;
    std::vector<AstExprId> arguments;
    Span span;
};
```

---

# 11. Access contracts

Taipan은 값 또는 객체에 대한 접근 계약을 소수의 primitive로 표현한다.

현재 설계 후보는 다음 세 가지이며 이 세 역할 자체는 유지한다.

```text
let
inout
sink
```

## `let`

읽기 전용 접근.

일반적인 함수 입력의 기본 접근 방식이 될 가능성이 높다.

## `inout`

일시적이고 exclusive한 mutable access.

```python
def advance(inout iter: Iterator):
    ...
```

## `sink`

ownership transfer.

호출 대상이 해당 값의 소유권을 넘겨받음을 의미한다.

```python
def consume(sink value: Buffer):
    ...
```

### 아직 확정하지 않은 부분

다음은 아직 최종 명세가 아니다.

- call site에 `sink x`를 명시해야 하는가
- call site에 `inout x`를 명시해야 하는가
- 기본 매개변수에서 `let`을 생략할 것인가
- assignment 자체의 move/alias 규칙

이 항목은 별도 결정 전까지 compiler가 임의로 의미론을 고정해서는 안 된다.

---

# 12. Assignment semantics

Non-Copy value의 assignment semantics는 아직 확정하지 않는다.

검토 중인 주요 모델은 다음과 같다.

### 모델 A — Move assignment

```python
b = a
```

후 `a`가 invalidated된다.

명시적 복제는:

```python
b = a.copy()
```

형태.

### 모델 B — Logical alias binding

`a`와 `b`가 동일한 logical object를 가리키며 ownership consumption 시 alias set을 처리한다.

이 모델은 Python과 유사한 직관을 주지만 다음 문제가 있다.

- Copy 여부에 따라 assignment 의미가 달라질 수 있음
- alias analysis 의존도가 높아짐
- field/container storage에서 의미가 복잡해짐
- 오류가 먼 위치에서 발생할 가능성

따라서 현재는 **미확정**이다.

Codex는 이 부분을 임의로 구현해서는 안 된다.

---

# 13. Lifetime model

Taipan은 Rust의 `'a`와 같은 lifetime parameter syntax를 그대로 복제하지 않는 방향을 선호한다.

대신 반환값 등의 lifetime dependency가 어떤 입력에서 유래하는지를 명시하는 named lifetime anchor 모델을 검토한다.

예:

```python
def first(self: list[T]) -> let T:
    ...
```

입력이 하나라면 dependency source 생략 가능.

입력이 여러 개라면 향후 다음과 같은 문법을 고려한다.

```python
-> let T from a
```

또는:

```python
-> let T from a, b
```

정확한 문법은 아직 확정하지 않는다.

하지만 compiler architecture에는 lifetime dependency를 표현할 semantic slot이 처음부터 존재해야 한다.

---

# 14. Recursive types와 indirection

재귀적 타입은 compiler가 필요한 indirection을 자동으로 계획할 수 있다.

예:

```python
struct Node:
    value: i32
    next: Node?
```

무한 크기의 inline layout이 불가능하다면 compiler가 의미론적으로 안전한 indirection을 선택할 수 있다.

중요:

- indirection은 반드시 heap allocation을 의미하지 않는다.
- physical placement는 compiler memory planner가 결정한다.
- 사용자는 Hiss 또는 compiler diagnostics를 통해 memory plan을 관찰할 수 있어야 한다.

---

# 15. `unsafe`

`unsafe`는 GC나 메모리 관리 모드를 활성화하는 기능이 아니다.

`unsafe`는 일부 정적 안전성 증명의 책임을 프로그래머에게 넘긴다.

Safe code의 memory model 자체는 `unsafe`의 존재 여부와 무관하게 유지된다.

---

# 16. `@no_alloc`

`@no_alloc`은 `unsafe`와 완전히 다른 개념이다.

```python
@no_alloc
def realtime_tick():
    ...
```

의 의미는 해당 함수 또는 영역에서 compiler의 memory plan이 allocation을 요구해서는 안 된다는 것이다.

즉:

```text
unsafe
= safety proof responsibility 변경

@no_alloc
= 허용되는 memory plan 제한
```

이다.

실시간 코드, kernel code, embedded code 등에 사용한다.

---

# 17. FFI 및 ABI

C ABI는 Taipan 생태계의 핵심 상호운용 경계다.

목표:

- C 함수 호출이 거의 zero-friction
- C struct ABI 지원
- C header import 지원
- 향후 libclang 기반 header processing 가능
- Rust와는 `extern "C"` bridge 권장
- C++은 안정적인 C bridge를 우선 사용

Rust native ABI는 안정적이라고 가정하지 않는다.

C++ ABI 전체를 언어 차원에서 직접 복제하는 것은 초기 목표가 아니다.

---

# 18. Runtime

Taipan에는 Java, Go, Python과 같은 managed runtime이 존재하지 않는다.

필요한 경우 작은 low-level runtime support를 사용할 수 있다.

예:

- process startup
- panic / abort
- compiler builtins
- stack probing
- TLS
- platform glue
- allocator integration

Memory safety는 runtime에 의존해서는 안 된다.

Freestanding target에서는 hosted runtime, libc 등을 거의 또는 완전히 제거할 수 있어야 한다.

`runtime/`과 `std/`는 별개다.

```text
runtime/
    compiler/platform support

std/
    user-facing standard library
```

---

# 19. Toolchain

저수준 compiler driver:

```text
taipanc
```

통합 toolchain/package manager:

```text
hiss
```

Hiss의 목표:

```text
hiss build
hiss run
hiss test
hiss check
hiss fmt
hiss doc
hiss add
hiss remove
hiss update
```

추가적으로 Taipan 특화 기능을 제공할 수 있다.

- memory plan inspection
- allocation reporting
- lifetime/escape diagnostics
- ABI inspection
- C/Rust/C++ binding generation
- structured compiler diagnostics

---

# 20. Compiler diagnostics

Taipan compiler는 오류를 단순히 거부하는 도구가 아니라 이유를 설명해야 한다.

진단은 다음 정보를 가능한 한 제공한다.

- 정확한 source span
- 오류 종류
- 기대한 타입/실제 타입
- 왜 해당 memory plan이 불가능한지
- lifetime dependency
- alias conflict
- ownership consumption 위치
- relevant declaration
- 가능한 수정 방향

향후 structured JSON diagnostics를 지원한다.

---

# 21. Frontend architecture

Compiler frontend pipeline은 다음 구조를 유지한다.

```text
Source
  ↓
Lexer
  ↓
Parser
  ↓
AST
  ↓
Name Resolution
  ↓
Type Checking
  ↓
Proto / Generic Resolution
  ↓
Comptime Evaluation
  ↓
Typed HIR
```

AST에는 semantic 정보를 넣지 않는다.

AST는 오직 syntax를 표현한다.

---

# 22. AST

AST의 원칙:

- syntax only
- arena/vector storage
- strong IDs 사용
- backend 정보 없음
- ownership 분석 결과 없음
- physical memory placement 없음

주요 ID:

```text
AstExprId
AstStmtId
AstDeclId
AstFunctionId
```

Top-level은 함수만 담는 구조로 고정하지 않는다.

최종적으로 declaration 계층을 가진다.

개념적으로:

```cpp
using AstDeclKind = std::variant<
    AstFunctionDecl,
    AstStructDecl,
    AstProtoDecl
>;
```

모든 declaration은 attributes를 가질 수 있다.

---

# 23. Symbol system

주요 SymbolKind:

```text
Variable
Parameter

Function
Method

Struct
Proto

Field

GenericParameter
```

`Comptime`은 SymbolKind가 아니다.

Evaluation stage로 별도 관리한다.

Symbol resolution은 문자열 이름을 semantic ID로 변환한다.

예:

```text
AST:
NameExpr("value")

↓

HIR:
LocalExpr(SymbolId #12)
```

Scope는 계층적이다.

예:

```text
module
 ├─ function
 ├─ struct
 └─ proto

function
 ├─ generic parameters
 ├─ parameters
 └─ locals

struct
 ├─ fields
 └─ methods

proto
 ├─ associated declarations
 └─ method requirements
```

---

# 24. HIR

HIR은 semantic information이 붙은 high-level representation이다.

각 expression은 확정된 `TypeId`를 가진다.

Name은 이미 resolve된다.

예:

```text
AST
BinaryExpr
 ├─ NameExpr("a")
 └─ IntegerExpr(1)

↓

HIR
BinaryExpr : i64
 ├─ LocalExpr(SymbolId #3) : i64
 └─ IntegerExpr(1) : i64
```

HIR에서 다룰 것:

- resolved symbols
- concrete types
- generic substitutions
- proto conformances
- comptime results
- access contracts
- lifetime dependency metadata

---

# 25. TIR — Taipan IR

HIR 아래에는 Taipan 전용 IR인 TIR이 존재한다.

TIR은 처음부터 CFG 기반이다.

핵심 개념:

```text
BasicBlock
Instruction
Terminator

Value
Place
```

`Value`와 `Place`를 명확히 구분한다.

### Value

계산 결과.

예:

- 상수
- arithmetic result
- comparison result

### Place

논리적 저장 위치 또는 객체 identity.

예:

- local variable
- parameter storage
- field
- aggregate location

이 구분은 다음 분석에 필요하다.

- mutation
- aliasing
- ownership
- escape
- lifetime
- `inout`
- `sink`

---

# 26. Memory analysis

Memory analysis는 단순 optimizer가 아니라 정식 compiler stage다.

TIR 이후 다음 분석을 수행한다.

```text
Effect Analysis
Alias Analysis
Escape Analysis
Ownership Analysis
Lifetime Analysis
```

분석 결과는 가능한 한 IR node를 계속 변형하기보다 ID 기반 side table로 관리한다.

예:

```text
OwnershipInfo[PlaceId]
LifetimeInfo[PlaceId]
AliasInfo[PlaceId]
EscapeInfo[PlaceId]
```

---

# 27. Memory Planner

분석 결과를 바탕으로 Memory Planner가 실제 storage 전략을 선택한다.

후보:

```text
register
inline
stack
region
owned heap
indirect representation
```

GC는 후보가 아니다.

Planner가 안전한 계획을 만들 수 없다면 compile error다.

---

# 28. SSA

Memory semantics를 분석하기 위한 mutable Place/Value IR과 SSA IR은 분리한다.

개념적 흐름:

```text
HIR
 ↓
TIR
 ↓
memory/effect analysis
 ↓
memory planning
 ↓
SSA lowering
 ↓
optimization
```

정확한 mem2reg, phi, block parameter 세부 설계는 backend 구현 시 확정할 수 있다.

---

# 29. Backend

초기 backend는 LLVM을 사용한다.

Stage 0 compiler는 C++23으로 작성한다.

초기 구조:

```text
Taipan
 ↓
Frontend
 ↓
HIR
 ↓
TIR
 ↓
SSA
 ↓
LLVM IR
 ↓
native object/executable
```

향후 Taipan 전용 native backend를 추가한다.

Native backend는 필요에 따라:

```text
SSA
 ↓
Machine IR
 ↓
Instruction Selection
 ↓
Register Allocation
 ↓
Stack Frame / ABI Lowering
 ↓
Encoding
 ↓
Object
```

구조를 사용한다.

LLVM backend를 제거할 필요는 없다.

LLVM은 high-optimization production backend로 유지하고, native backend는 빠른 compile/debug 또는 Taipan-specific optimization에 사용할 수 있다.

---

# 30. Stage 0 compiler implementation

초기 `taipanc`는 C++23으로 구현한다.

원칙:

- modern C++23 사용
- LLVM C++ API 직접 사용 가능
- arena + IDs 중심 IR
- `unique_ptr` 기반 AST object graph에 의존하지 않음
- CMake 기반 build
- clangd 사용

장기적으로 compiler는 Taipan 자체로 self-host한다.

Stage 0 구현 언어는 영구적인 언어 설계 제약이 아니다.

---

# 31. 현재 고정된 compiler directory architecture

```text
taipan/
├── CMakeLists.txt
├── compiler/
│   ├── CMakeLists.txt
│   └── src/
│       ├── main.cpp
│       ├── driver/
│       │   ├── driver.hpp
│       │   └── driver.cpp
│       ├── support/
│       │   ├── span.hpp
│       │   ├── ids.hpp
│       │   └── diagnostic.hpp
│       ├── syntax/
│       │   ├── token.hpp
│       │   ├── lexer.hpp
│       │   ├── lexer.cpp
│       │   ├── ast.hpp
│       │   ├── parser.hpp
│       │   └── parser.cpp
│       ├── semantic/
│       │   ├── types.hpp
│       │   ├── symbols.hpp
│       │   ├── hir.hpp
│       │   ├── semantic.hpp
│       │   └── semantic.cpp
│       ├── ir/
│       │   ├── tir.hpp
│       │   ├── tir.cpp
│       │   ├── ssa.hpp
│       │   └── lower.cpp
│       ├── analysis/
│       │   ├── memory.hpp
│       │   └── memory.cpp
│       ├── opt/
│       │   └── passes.cpp
│       ├── ffi/
│       │   └── ffi.cpp
│       └── backend/
│           ├── llvm/
│           │   └── llvm.cpp
│           └── native/
├── runtime/
├── std/
├── hiss/
├── tests/
├── examples/
└── docs/
```

이 구조는 특별한 이유 없이 변경하지 않는다.

파일을 지나치게 세분화하지는 않되 semantic layer 자체를 합치지 않는다.

---

# 32. Strong IDs

서로 다른 compiler entity ID는 타입 수준에서 구분한다.

예:

```text
AstExprId
AstStmtId
AstDeclId

HirExprId
HirStmtId
HirFunctionId

SymbolId
TypeId

ValueId
PlaceId
BlockId
```

단순 `uint32_t`를 직접 섞어 쓰지 않는다.

---

# 33. 구현 시 금지되는 shortcut

Stage 0 compiler 구현에서도 다음 shortcut은 허용하지 않는다.

### 금지

- AST에 backend-specific LLVM 값을 저장
- AST에 ownership 결과 직접 저장
- parser가 타입 검사 수행
- semantic analyzer가 physical stack/heap placement 결정
- proto를 단순 문자열 annotation으로 처리
- comptime을 후처리 macro hack으로 구현
- GC fallback
- implicit hidden reference counting fallback
- 모든 변수를 LLVM alloca로 만든 뒤 그것을 언어 메모리 모델로 간주
- straight-line IR를 영구 구조로 두고 나중에 CFG를 얹는 방식
- function name을 계속 문자열로 들고 backend까지 전달
- `class`, `proto`, generic을 동일한 개념으로 뭉개기
- Python decorator semantics를 구현

---

# 34. Codex implementation contract

Codex 또는 다른 코드 생성 도구가 Taipan compiler를 수정할 때 다음 규칙을 지켜야 한다.

1. 이 문서에 명시된 compiler layer를 임의로 제거하거나 합치지 않는다.
2. 언어 의미론이 미확정으로 표시된 항목을 임의로 확정하지 않는다.
3. 새로운 기능을 추가할 때 AST → Semantic → HIR → TIR 중 어느 단계에 속하는지 먼저 판단한다.
4. Backend 편의를 위해 frontend semantics를 변경하지 않는다.
5. LLVM implementation detail을 언어 명세로 승격하지 않는다.
6. `proto`, `generic`, `comptime`, attributes의 semantic slot을 제거하지 않는다.
7. GC나 hidden RC fallback을 추가하지 않는다.
8. 기존 architecture 변경이 필요하다고 판단하면 코드를 수정하기 전에 변경 이유와 영향을 보고한다.
9. diff와 실제 구현 내용이 일치해야 한다.
10. 임시 workaround를 permanent architecture처럼 정착시키지 않는다.

---

# 35. 아직 미확정인 주요 언어 사양

다음은 의도적으로 열어둔다.

- non-Copy assignment가 move인지 alias binding인지
- `let`의 생략 규칙
- call-site `inout` 표기 여부
- call-site `sink` 표기 여부
- lifetime dependency의 최종 표면 문법
- user-defined borrowed/view type의 정확한 syntax
- comptime block/function의 최종 syntax
- user-defined attribute의 정확한 metaprogramming API
- dynamic proto object의 문법 및 ABI
- exception/error handling model
- optional/sum type의 최종 core syntax
- concurrency primitives의 표면 문법
- SIMD intrinsic/abstraction의 구체적 API

이 항목들은 구현 도구가 임의로 결정해서는 안 된다.

---

# 36. 현재 언어의 핵심 요약

Taipan의 core는 다음 조합으로 요약된다.

```text
struct
    concrete data

proto
    behavioral contract

generic
    parameterization

comptime
    compile-time execution

attribute
    declaration-level static semantics

let / inout / sink
    access contracts

compiler memory planner
    deterministic memory strategy

unsafe
    explicit safety escape hatch
```

Taipan은 이 작은 core를 조합하여 고수준 코드와 저수준 시스템 코드를 모두 표현하는 것을 목표로 한다.
