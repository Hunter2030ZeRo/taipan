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

## 2.3 기본 자원 관리 원칙은 컴파일러가 추론하는 RAII다

Taipan은 RAII를 기본 메모리·자원 관리 원칙으로 채택한다. 소유 자원의 성공적인
획득은 해당 자원의 수명에 연결된 해제 책임을 만들고, 컴파일러가 안전한 수명과
정리 경로를 추론하여 해제를 삽입한다. 일반 safe 코드에 수동 할당·해제의 짝이나
별도 ownership/lifetime bookkeeping을 요구하지 않는다.

- 기준은 변수 이름 하나가 아니라 논리적 자원과 살아 있는 binding/alias의 관계다.
- 대입은 기존 읽기 참조·이전 값 보존·mutability 추론을 따른다. 추가적인 독립
  해제 책임이나 암묵적 payload 복사, hidden RC를 만들지 않는다.
- 소유 자원은 유효한 참조보다 먼저 해제할 수 없다. 반환된 소유 자원의 해제 책임은
  호출자에게 전달하고, 빌린 입력은 피호출자가 해제하지 않는다.
- RAII의 논리적 수명과 register/stack/region/heap의 물리적 배치는 구분한다.
- 일반 구조체의 자원 필드에도 같은 원칙을 적용한다. 외부 자원은 기존
  `@resource(해제_함수)`와 unsafe 경계의 계약을 사용한다.
- 자동 정리는 복구 가능한 오류를 호출자에게 전파하는 경로로 사용하지 않는다.
  오류를 처리해야 하는 명시적 완료 작업과 언어의 오류 모델은 별도 설계한다.

현재 구현은 문장/조건식의 임시 값, 블록 종료, 반복문의 각 회차와 `break`·`continue`,
함수의 정상/조기 반환에 정리를 삽입한다. 같은 블록의 binding은 선언 역순으로 정리하되,
바깥 binding이나 반환값이 자원을 공유하면 해당 자원의 해제를 미룬다. 재대입으로
더 이상 유지되지 않는 이전 값도 정리한다. 마지막 읽기가 곧 소멸 시점인 것은 아니다.
범용 필드 소멸 순서·외부 부모/컨텍스트 의존성·부분 초기화·오류 복구·task 취소는
아직 일반적으로 보장하지 않는다. 구체적 보장과 후속 구현 경계는
[memory-management.md](memory-management.md)에 구분한다. 새 소멸자 문법이나
소유권 키워드는 추가하지 않는다.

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

지역 변수는 초기화 식이 있으면 `auto`로 타입 추론을 요청할 수 있다.

```python
count: auto = 1
enabled: auto = True
data: auto = Buffer(4)
```

`auto`는 타입 자리에 사용하는 예약 키워드이며 런타임 타입이 아니다.
초기화 식에서 결정한 구체 타입을 해당 binding의 타입으로 고정한다.
타입이 알려진 변수·필드·함수 및 메서드 반환값은 그 타입을 따르고,
타입 문맥이 없는 정수 리터럴과 정수 리터럴만으로 이루어진 산술식은 `i64`를 사용한다.
이후 사용 위치나 재대입은 처음 추론한 타입을 바꾸지 않는다.
함수 매개변수·반환형·구조체 필드는 계속 구체 타입을 명시한다.
반환값 없는 호출은 변수 초기화에 사용할 수 없다.
타입 추론과 binding의 mutability·수명·접근 권한 추론은 별도로 수행한다.

초기 구현의 `auto`는 정수·bool·구조체·Buffer·str·f32·f64를 대상으로 한다.
문맥 없는 실수 리터럴은 `f64`, 문자열 리터럴은 `str`로 추론한다.

정수 타입은 `i8/u8/i16/u16/i32/u32/i64/u64`이다. 모두 고정폭이고 signed는
2의 보수 표현을 사용한다. 리터럴은 부호까지 포함해 문맥 타입의 범위를 검사한다.
문맥 없는 큰 양수를 자동으로 u64로 바꾸지는 않는다.

```python
byte: u8 = 255
minimum: i8 = -128
maximum: u64 = 18446744073709551615
inferred: auto = u64(18446744073709551615)
```

정수 `+`, `-`, `*`, 일반 값의 단항 `-`는 모든 빌드에서 overflow를 검사한다.
상수로 판별되면 컴파일 진단, 동적이면 소스 위치를 표시하고 종료 코드 1로 종료한다.
Debug/Release 또는 unsafe 여부에 따라 wrap으로 바꾸지 않는다.
타입 이름을 호출하는 `i64(value)` 등의 표기는 수치 값을 변환하는 명시적 캐스팅이다.
정수 간 변환은 항상 대상 범위를 검사한다. 실수에서 정수로 변환할 때에는
소수 부분을 0 방향으로 버린 뒤 범위를 검사하며, NaN과 무한대는 오류다.
정수에서 실수로 변환할 때에는 대상 IEEE 정밀도로 반올림하며 정밀도 손실이 가능하다.
변환 입력은 정수 또는 실수이고 bool/포인터의 비트 재해석은 이 변환에 포함하지 않는다.

## 4.0.1 문자열과 실수의 초기 구현

`str`은 유효한 UTF-8로 표현하는 immutable Unicode 문자열이다. `len(s)`,
`s[index]`, `s[start:stop:step]`의 단위는 Unicode code point이며 음수 인덱스와
음수 간격을 허용한다. 결합 문자나 이모지 묶음 전체를 한 글자로 세는 것은 아니다.
인덱스 범위 초과와 동적인 0 간격은 실행 중 오류로 종료하며, 리터럴 0 간격은 진단한다.

`+`, 정수와의 `*`, `==`, `!=`, `<`, `>`, `<=`, `>=`와 다음 positional 메서드를 지원한다.
`find(needle, start=0, stop=len(s))`, `replace(old, new, count=-1)`,
`strip(chars)`, `strip()`, `upper()`, `lower()`.
여기서 기본 인자는 동작 설명이며 named 인자 문법을 추가하지 않는다.
검색 실패는 `-1`이고 음수 치환 횟수는 전체 치환이다.
대소문자 변환은 ICU의 root locale을 사용하며, 기본 공백 판정도 Unicode를 따른다.
문자열의 NUL은 내용으로 보존된다. 기존 큰따옴표·escape 문법을 유지한다.

문자열 대입과 인자 전달은 immutable 값을 공유한다. 재대입해도 이전 binding의
값은 보존한다. 문자열 결과를 만드는 연산은 새 값을 생성하며 컴파일러가 해제를
삽입한다. GC·hidden RC는 사용하지 않는다. 현재 해제는 carrier 교체 또는 함수
종료에서 수행하며, 일반적인 최종 사용 직후 해제까지 구현한 것은 아니다.
문자열 보간·split/join·일반 iterable·문자열 필드를 가진 구조체는 아직 지원하지 않는다.

`f32`·`f64`는 IEEE 754 연산을 사용한다. 문맥이 있는 리터럴은 그 실수 타입으로
직접 반올림하고 문맥 없는 실수는 `f64`를 사용한다. NaN·무한대·signed zero와
0으로 나누기를 허용하며 fast-math는 기본으로 사용하지 않는다.
`+`, `-`, `*`, `/`, 단항 `-`, `==`, `!=`, `<`, `>`, `<=`, `>=`를 지원한다.
NaN이 피연산자에 있으면 `!=`는 True이고 나머지 비교는 False다.
정수도 여섯 비교 연산자를 지원하며 bool은 `==`와 `!=`를 지원한다.
비교는 bool을 반환한다. 연쇄 비교는 아직 지원하지 않는다.
서로 다른 concrete 수 타입은 `i8(value)`·`u64(value)`·`f32(value)` 등으로 명시 변환한다.
정수 리터럴은 실수 문맥에서 사용할 수 있으나 typed 변수의 암시적 widening은 없다.
`print()`는 모든 정수 타입과 두 실수 타입, `str`을 출력한다.

## 4.0.2 정수 나눗셈과 비트 연산

정수끼리의 `/`는 `f64`를 반환하며 정확한 정수 비율을 nearest-ties-to-even으로
반올림한다. `//`는 음의 무한대 방향 정수 나눗셈, `%`는 그에 맞는 나머지다.
`-7 // 3 == -3`, `-7 % 3 == 2`이며 0이 아닌 나머지는 나누는 수의 부호를 따른다.
`//`·`%`는 모든 정수 타입을 지원하고 결과도 피연산자의 타입이다.
정수 0 나눗셈과 `최솟값 // -1`은 상수로 확인되면 진단하고 그 외에는 실행 중
오류로 종료한다. `최솟값 % -1`은 0이며 정수 `/`는 이 비율을 f64로 표현할 수 있다.
실수 `/`의 IEEE 동작은 기존과 동일하다. 정수 `/` 결과를 f32로 쓸 때에는 명시 변환한다.

비트 연산은 `&`, `|`, `^`, `~`, `<<`, `>>`를 사용한다. bool과 실수에는 적용하지 않는다.
`& | ^`는 동일한 concrete 정수 타입을 요구하며 `~`도 입력 타입을 유지한다.
shift 결과는 왼쪽 타입을 유지하고 횟수에는 지원 정수 타입을 사용할 수 있다.
음수 횟수나 타입 비트 수 이상의 횟수는 상수 진단 또는 실행 중 오류다.
signed `>>`는 부호를 유지하고 unsigned `>>`는 0으로 채운다.
`<<`는 타입 폭 밖의 비트를 버리며, 임의 정밀도 정수를 도입하지 않는다.

낮은 우선순위부터 `or`, `and`, `not`, 비교, `|`, `^`, `&`, shift,
`+ -`, `* / // %`, 단항 `- ~`, 호출·인덱싱 순서다. 이항 연산은 왼쪽 결합이다.

---

## 4.0.3 enum, match와 Optional

`enum`은 variant마다 서로 다른 payload를 가질 수 있는 합 타입이다.
생성자는 `Message.Text("hello")`, payload 없는 variant는 `Message.Closed`로 쓴다.

```python
enum Message:
    Text(value: str)
    Number(value: i64)
    Closed

def show(message: Message) -> None:
    match message:
        case Message.Text(value):
            print(value)
        case Message.Number(value):
            print(value)
        case Message.Closed:
            print("closed")
```

`match/case`는 statement이며 모든 variant를 다루어야 한다. `case _:`는 남은
경우를 처리한다. 중복 case와 도달할 수 없는 case는 진단한다. payload에는
위치순 binding이나 `_`를 사용하며 binding은 해당 case 안에서만 보인다.
bool은 `case True:`·`case False:`로 분기할 수 있다.
초기 구현은 중첩 패턴·guard·정수/문자열 리터럴 패턴·OR 패턴·match 식을 제공하지 않는다.
enum 생성자의 named 인자·메서드·attribute는 별도 과제다. 사용자 정의 제네릭은 8절을 따른다.

`Optional[T]`는 `T` 또는 `None`을 직접 대입·전달·반환한다. 별도 `Some` 생성자는 없다.
`Optional[Optional[T]]`는 `Optional[T]`, `Optional[None]`은 None 값으로 정규화한다.

```python
def increment(value: Optional[i64]) -> Optional[i64]:
    if value is None:
        return None
    return value + 1
```

`value is None`·`value is not None` 검사 후 증명된 경로에서는 지역 변수/매개변수를
내부 `T` 또는 None 값으로 좁혀 읽는다. `not`과 단락 평가 `and/or`에서도 적용하며,
조기 반환 후 살아남은 경로의 사실은 유지한다. 재대입은 이전 사실을 무효화하고,
분기 합류·반복문에서는 보수적으로 판정한다. 필드 자체의 좁히기나 일반 정리 증명은 없다.
Optional의 implicit truthiness나 검사 없는 unwrap은 제공하지 않는다.

```python
match increment(None):
    case None:
        print("absent")
    case value:
        print(value)
```

`case None` 이후의 남은 binding은 내부 `T`를 받는다. 그 이전의 일반 binding은
Optional 전체를 받는다. `None` 값은 `x: auto = None`으로 저장하거나 `print(None)`으로
출력할 수 있다. 기존 `-> None`은 반환값 없는 함수 표기를 유지하며 bare `return`을 쓴다.

초기 enum payload/Optional은 원시 값·값 구조체·다른 enum·immutable `str`을 지원한다.
직접/간접 recursive 값 layout과 Buffer payload는 진단한다. Buffer를 포함하는 일반
합성 타입의 소유·변경 계약은 추후 메모리 설계 범위다. 기존 binding의 값을 보존하고,
문자열 공유는 GC·hidden RC 없이 기존 carrier 해제 경로를 확장해 처리한다.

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

인자는 소괄호로 감싼다. 여러 proto는 `@follows(P, Q)`로 나열한다.
Generic 인자를 나타내는 대괄호는 그대로 유지한다.

```python
@follows(Addable[Vec2])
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


@follows(Eq)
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

## 8.1 초기 사용자 정의 제네릭

`def identity[T](value: T) -> T`, `struct Pair[T]:`, `enum Outcome[T, E]:`,
`proto Addable[Rhs]:` 형태의 타입 매개변수를 지원한다. 함수 인자와 기대 반환 타입,
구조체 생성자의 필드로부터 타입을 추론하고, `identity[i32](10)`, `Pair[i32](1, 2)`,
`Outcome[i64, str].Success(1)`처럼 명시할 수 있다. 문맥 없는 정수는 기존대로 i64다.
typed 숫자 변수의 암시적 widening은 없으며, 모순되거나 부족한 추론은 진단한다.
인자가 없는 enum variant와 사용하지 않는 타입 매개변수는 타입 문맥이나 명시 인자가 필요하다.
제네릭 타입은 불변 관계로 다루며, 서로 다른 인스턴스를 암시적으로 치환하지 않는다.

`T: Proto`는 명시적인 `@follows(Proto)` 준수를 요구한다. 제네릭 proto도
`T: Addable[T]`·`@follows(Addable[Point])`로 쓴다. 추상 T에 대한 메서드 접근,
연산, builtin 호출과 제네릭 함수 간 계약 전달은 선언한 proto 계약을 기준으로 검사한다.
T에 연산자 구현을 자동 연결하는 규칙은 아직 없으므로 `a.add(b)`처럼 proto 메서드를 쓴다.
초기 선언 검사는 보수적이며, 전체 구체 타입 검사와 메모리 증명은 각 인스턴스에서 수행한다.

제네릭은 타입 인자를 받는 기능이며 별도의 소유·복사 규칙을 만들지 않는다. 기본 읽기
binding, 실제 변경의 추론, 이전 논리적 값 보존과 충돌 검사를 동일하게 적용한다.
예를 들어 `identity[str]`은 기존 문자열 공유·해제를 사용한다. 기존 메모리 계획이
지원하지 않는 자원 필드를 `Pair[str]`처럼 인스턴스화하는 경우에는 진단한다.
새로운 Copy/NonCopy proto나 GC·RC fallback을 요구하지 않는다.

실제 사용한 구체 인스턴스만 재사용 가능한 코드로 생성한다. 런타임 boxing이나
dynamic dispatch를 도입하지 않는다. 메서드는 소유 구조체의 타입 매개변수를 사용한다.
메서드 자체의 추가 타입 매개변수, associated type/constant, 타입 기본값,
가변 인자·부분 특수화·comptime 값 매개변수는 아직 지원하지 않는다.
제네릭 테스트는 concrete `@test` wrapper에서 호출한다.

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
@attribute(arguments)
struct Foo:
    ...
```

Attribute는 선언에 정적인 의미, 제약 또는 compiler metadata를 부여한다.

예:

```python
@follows(Serializable)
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
@extern("C")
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

이 항목은 별도 결정 전까지 compiler가 임의로 의미론을 고정해서는 안 된다.

---

# 12. Assignment semantics

Non-Copy 값의 직접 이름 대입은 읽기 참조와 이전 값 보존을 따른다.

```python
b: Buffer = a
```

이는 payload를 복사하거나 `a`를 무효화하지 않는다. `b`는 대입 시점의
객체를 읽는 참조다. `a`를 새 객체로 재대입해도 `b`는 이전 객체를 유지한다.
컴파일러는 이전 객체가 살아 있는 참조보다 먼저 해제되지 않도록 한다.

`b`를 통해 해당 객체를 변경할 수 없다. 원본을 통한 제자리 변경도 이후에
읽을 참조와 충돌하면 컴파일 오류다. 참조의 마지막 읽기 이후에는 다른
충돌이 없는 원본 변경을 허용한다. 별개의 객체에 대한 변경은 제한하지 않는다.
참조 바인딩 자체를 새 객체로 재대입하는 것은 해당 객체의 변경과 구분한다.
암묵적 payload 복제, copy-on-write, GC, hidden RC로 충돌을 회피하지 않는다.

첫 구현 타입은 바이트 저장소 `Buffer`다. `Buffer(size: i64)`는 음이 아닌
크기의 0으로 초기화된 저장소를 생성한다. `read(index: i64) -> u32`,
`write(index: i64, value: u32) -> None`, `length() -> i64`를 제공한다.
바이트 값은 0부터 255까지다. 범위 검사는 safe 접근에 포함되며 동적 오류는
진단 메시지와 프로세스 종료 코드 1로 종료한다. 이 API는 raw pointer나
사용자 호출 FFI 경계를 노출하지 않는다.

일반 함수 입력은 읽기 접근을 기본으로 하고, 입력 객체 변경은 컴파일러가
호출 관계에서 추론한다. 소유 반환값은 호출자에게 전달하며, 빌린 입력의
반환은 입력의 어느 자원 필드에서 유래하는지 컴파일러가 추론한다. 일반 구조체의
str·Buffer·외부 자원 필드와 중첩 구조체는 같은 binding 원칙으로 처리한다.
관리 자원 값의 반환과 변경된 receiver 사이의 공유도 추론한다. 컨테이너 내부
view와 ownership consumption 계약은 별도의 후속 구현이 필요하다.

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

## 15.1 초기 raw pointer

영역은 Python식 `unsafe:` 들여쓰기 블록으로 선언한다. 타입은 `T*`, `T**`처럼
타입 뒤에 별을 붙이고, 단항 `&value`로 주소를 얻고 `*pointer`로 역참조한다.
`*pointer = value`는 pointee에 쓰는 동작이다. `p: auto = &value`도 추론한다.
기존 이항 `&`(비트 AND)·`*`(곱셈)는 유지한다.

```python
def write(pointer: i32*, value: i32) -> None:
    unsafe:
        *pointer = value

def main() -> None:
    value: i32 = 10
    saved: auto = value
    unsafe:
        pointer: i32* = &value
        write(pointer, 42)
    print(value)  # 42
    print(saved)  # 10
```

주소 취득·역참조·역참조 대입은 unsafe 안에서만 허용한다. 포인터 매개변수 또는
포인터 반환을 노출하는 함수 호출도 초기 구현에서는 unsafe를 요구한다. 포인터 값을
전달·저장하는 동작 자체는 역참조와 구별한다. unsafe 블록의 지역 binding은 밖으로
노출되지 않는다. 블록 내부 재대입은 기존 외부 binding에 적용된다.

주소를 얻을 수 있는 대상은 초기화된 local·parameter·구조체 필드다. 주소가 필요한
저장소만 함수 수명 동안 안정적인 주소를 갖고, 나머지는 기존 register/SSA 계획을 쓴다.
호출 관계와 포인터 alias를 따라 실제 쓰기를 분석하며 구조체 receiver 변경도 전달한다.
이전 binding은 이전 논리적 값을 보존한다. raw write나 pointer call 이후에는 기존
좁히기 사실을 보수적으로 무효화한다.

함수-local 저장소의 포인터 반환과 외부 indirect store/call을 통한 유출을 진단한다.
초기 provenance 검사는 흐름을 합쳐 보수적으로 판단하므로 일부 안전한 재대입도 거절할 수 있다.
빌린 pointer parameter를 돌려주는 것은 허용하며 실제 외부 주소의 유효성·정렬·접근
권한은 unsafe 호출자가 책임진다. unsafe가 safe 코드의 충돌을 자동 허용하지는 않는다.

현재 pointee는 원시 값·scalar-only 구조체·값 enum/Optional·다른 pointer다.
str/Buffer 같은 관리 자원의 직접 주소, pointer를 포함하는 구조체·enum·Optional,
포인터 산술·정수 주소 cast·null 표기·함수 포인터·Taipan 수동 할당 API는
후속 범위다. `&*p`와 `(*p).field = ...`는 아직 지원하지 않으며, 구조체 전체를
`*p = replacement`로 쓰거나 local의 필드 주소를 직접 얻을 수 있다.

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

초기 구현은 `import c "header.h" as lib`, `import cpp "header.hpp" as lib`와
본문 없는 `@extern("C")` 함수 선언을 사용한다. 외부 함수 호출은 모두 `unsafe:`가
필요하다. Clang importer/bridge는 별도 실행 파일이며 frontend는 의존하지 않는다.
현재 지원 범위·문자열 literal 변환·C++ 예외 경계·메모리 책임과 미지원 선언은
[interop.md](interop.md)에 기록한다. C struct 값 ABI와 일반 C++ API 전체가
이미 구현되었다는 뜻은 아니다.

## 외부 자원 계약

자원 타입은 `@resource(해제_함수_이름)`으로 선언한다. 해제 함수는 해당 구조체
전체를 인자 하나로 받고 `None`을 반환한다. 핸들·allocator·context 등 해제에
필요한 정보는 구조체에 보관한다. 일반 safe 코드에는 수명·해제 관리용 표기를
요구하지 않는다. 일반적인 대입은 binding 관계를 만들며 소유권 이전이 아니다.

외부 함수의 `@reads(parameter)`, `@writes(parameter)`, `@read_write(parameter)`는
각각 읽기 전용·기존 내용 읽기 없는 쓰기·읽기와 쓰기를 설명한다. 한 대상에는
접근 계약 하나만 둔다. `@noescape(parameter)`는 호출 이후 외부에 참조를 남기지
않는 독립된 계약이다. 쓰기 계약 자체는 전체 초기화·범위·thread safety를
보장하지 않는다. 직접 FFI 호출은 계약 유무와 무관하게 `unsafe:`를 요구한다.

외부 계약은 바인딩 작성자의 보증이고, Taipan 함수의 접근 및 자원 사용은
본문과 호출 관계를 분석해 추론한다. GC·hidden RC·암묵적 payload 복제로
충돌을 회피하지 않는다. 소유권 이전 표기와 `let/inout/sink`의 표면 문법은
계속 미확정이다. 초기 구현의 지원·진단 범위는 [resources.md](resources.md)에 둔다.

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
- optional task scheduling and I/O wake-up support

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

## 18.1 Async, tasks 및 실행 정책 — 합의된 설계 방향

이 절은 구현된 부분과 향후 설계를 함께 기록한다. 현재 지원 범위는
[Executor/Task 구현 문서](executors.md)를 따르며, 전체 async 문법이 구현된 것은 아니다.
비동기, 동시성, OS 멀티스레딩, 실제 병렬 실행을 구분한다.
기본 표면 문법은 `async def`, `await`, `Task` 호출 형태로 확정했다.
실행기 객체를 먼저 생성하고 `Task(calculate, 10, executor=pool)`로 전달하는
방향을 채택한다. 작업 시작 표기는 앞서 선택했던 `spawn calculate(10)`을 대체한다.
`Task`에는 실행할 함수와 인자를 따로 전달한다. `calculate(10)`을 먼저 실행한
결과를 넘기는 형태가 아니다. 실행 방식과 worker 수는 공유 실행기에 설정한다.
아래 형태는 초기 hosted 구현에서 지원한다. 실행기 이름은 `Executor`, 초기 정책은
`local`·`pool`·`thread`이며, 기본값·상속과 고급 설정의 세부 API는 미확정이다.

```python
from std.concurrent import Task, Executor

def calculate(value: i64) -> i64:
    return value * value

def main() -> None:
    pool: auto = Executor(mode="pool", workers=4)
    first: auto = Task(calculate, 10, executor=pool)
    second: auto = Task(calculate, 20, executor=pool)
    print(first.join())
    print(second.join())
```

두 작업은 같은 실행기를 공유하며 제출할 때마다 새 pool을 만들지 않는다.
`Task`와 `Executor`는 `std.concurrent`에서 명시적으로 가져온다.
`job.join()`은 해당 작업이 완료될 때까지 동기적으로 기다리고 함수의 스칼라
반환값을 돌려준다. 함수가 `None`을 반환하면 문장으로 호출한다.
같은 핸들은 실행 경로마다 한 번만 명시적으로 합류할 수 있다. 합류한 작업의
읽기 제약은 그 시점에 끝난다. 다른 작업이 읽는 값에는 해당 제약이 유지된다.
현재 구현은 명시적으로 합류하지 않은 작업을 스코프 종료 시 기다리고 결과를 버린다.
worker 수는 실행기의 처리 용량이며 작업 개수나 함수의 자동 분할을 뜻하지 않는다.
현재 [hosted Executor/Task 구현](executors.md)은 일반 함수의 스칼라 인자와
`Buffer`, `str`, 이들로 구성한 중첩 구조체의 읽기 공유를 지원한다.
자식이 읽을 수 있는 버퍼는 합류 전까지 별칭을 통한 쓰기도 금지한다.
부모가 새 값으로 재대입하면 자식이 참조하는 이전 값은 합류까지 유지한다.
외부 자원의 스레드 안전성은 `@resource`만으로 판단할 수 없어 캡처를 허용하지 않는다.
[플랫폼용 실행기 코어](task-executor.md)도 유지한다. async 프레임 생성·중단·재개는 미구현이다.

- `async`는 함수가 실행 도중 중단·재개될 수 있음을 표현한다.
  async 함수 호출 자체가 독립 task나 OS 스레드를 생성한다는 뜻은 아니다.
- task는 독립적으로 진행할 작업의 실행 단위다. `Task(function, arguments..., executor=...)`
  형태로 시작하며, 일반 함수와 async 함수를 같은 작업 시작 인터페이스로 다루는 방향이다.
  실제 병렬성은 선택한 실행 정책과 플랫폼에 달려 있다.
- `await`는 완료를 기다리며 현재 실행이 중단될 수 있는 지점을 표현한다.
  async 작업과 생성한 task는 일관된 결과 대기 체계를 지향한다.
- 실행기는 runnable task의 배치·스케줄링과 대기·깨우기를 담당한다.
  단일 스레드, 다중 worker, 블로킹 작업용 실행 정책을 공통 인터페이스로 선택한다.
  다중 worker는 병렬 실행을 허용하며 모든 작업의 동시 실행을 보장하지는 않는다.

작업 생성·결과 대기·취소·작업 그룹의 사용자 인터페이스를 공통으로 유지한다.
정책과 worker 수는 실행기 생성 시 설정하고, `Task`는 그 실행기를 전달받는다.
별도의 실행 모드별 키워드를 늘리지 않는다. 실행기의 고급 설정, 작업 그룹의 API와
정책 전파 방식은 미확정이다. 초기 구현은 `Task(..., executor=pool)`만 지원하고
앞서 논의한 `Task(..., mode="pool")` 간편형은 제공하지 않는다. 숨은 전역 pool을
생성하지 않는다.
같은 실행기를 공유해도 각 자식 task의 부모 스코프가 실행기 스코프로 바뀌지는 않는다.
자식 스코프가 끝나도 바깥에서 소유한 공유 실행기를 종료하지는 않는다.
실행기는 자신을 사용하는 모든 작업과 callback/API 호출보다 오래 살아 있어야 한다.
종료 시 작업 완료와 wake 등록 정리를 확인하고, worker의 실행기 접근도 끝난 뒤
실행기 자원을 RAII로 해제한다. 실행기의 수명과 자식의 캡처 수명은 컴파일러가 함께
검증하며 GC나 hidden RC로 이를 보완하지 않는다.
실행 위치(현재 스레드·worker pool·전용 플랫폼 스레드)와 중단 표현
(stackless async·stackful fiber)은 별개의 축이다. 경량 task는 하나의 스레드에서도
여러 worker에서도 실행할 수 있으므로 `lightweight`를 실행 위치의 대안으로 두지 않는다.
일반 함수의 긴 계산이나 블로킹 FFI를 `Task`로 시작한다고 자동으로 중단 가능한
작업이 되지는 않는다. 단일 스레드에서는 지원하는 중단 지점에 도달하기 전까지
다른 작업의 진행을 막을 수 있다.

컴파일러는 task 경계, 캡처한 값의 alias/binding 관계·수명·접근 권한,
중단 지점, 다른 스레드로의 이동·공유 가능성을 분석해야 한다.
동일한 인터페이스에서도 새 실행 정책의 안전성 조건을 만족하지 못하면 진단한다.
단일 스레드에서도 중단 사이에 다른 task가 값을 변경할 수 있으므로 접근 분석이 필요하다.
일반적인 안전한 코드에서 ownership/lifetime bookkeeping은 내부 추론을 기본으로 한다.

공유 변경의 원자적 작업 경계와 동기화 계약을 먼저 정의한다.
임의의 공유 접근에 자동으로 Mutex를 붙여 의도한 원자성까지 추론했다고 간주하지 않는다.
동기화 생성·제거는 정의한 계약과 비용 검수 가능성을 바탕으로 검토한다.

스케줄러와 worker 관리는 런타임, I/O 등록·완료 통지와 채널·동기화 API는
주로 std/플랫폼 계층이 담당한다. 컴파일러는 그 경계의 안전성 의미를 이해해야 한다.
실행 정책의 통일은 stackful과 stackless 중 어느 구현을 선택할지와 별개다.
GC와 hidden RC fallback은 도입하지 않는다. task의 실행 상태와 캡처한 자원에도
정의된 소유·수명·해제 규칙이 필요하다. 이 지원은 사용하는 프로그램에 포함하고,
freestanding 프로그램에 hosted task 실행기를 필수로 요구하지 않는다.

자식 task는 자신을 생성한 부모 스코프가 종료되기 전에 완료해야 한다.
이 구조적 동시성 규칙은 확정 사항이며, 결과를 명시적으로 기다리지 않거나 handle을
사용하지 않더라도 적용한다. 정상적인 블록 종료뿐 아니라 `return`, `break`,
`continue`로 해당 스코프를 나가는 경로에서도 자식 완료를 확인해야 한다.
자식의 실행·wake 등록·진행 중 callback이 부모 저장 공간을 더 이상 접근하지
못하도록 정리한 뒤 부모 자원의 RAII 해제를 수행한다. async 부모의 종료 대기는
worker를 막는 join만으로 구현하지 않고 중단·재개 경로와 연결해야 한다.
스코프 종료 대기는 공유 값의 접근 충돌 분석을 대신하지 않으며, 자식이 완료되지
않으면 부모도 해당 스코프를 종료할 수 없다. 취소 요청은 실제 종료가 아니다.
구체적인 오류·취소 전파와 정리 규칙은 별도 확정한다. 부모 밖으로 독립 작업을
남기는 detach는 이 규칙에 포함되지 않으며 지원이 확정되지 않았다.

아직 미확정인 항목:

- async 호출·결과 객체의 구체적인 실행 규칙
- Task에 전달 가능한 callable의 범위, 인자 전달 세부 규칙과 handle의 공개 타입 표기
- await가 허용되는 문맥, 반복 대기·다중 대기의 규칙
- stackful/stackless, 선점·양보 지점, task의 스레드 이동 정책
- 실행기 고급 설정, 작업 그룹 API, 추가 mode·기본 정책·전파와 블로킹 FFI 처리
- 취소·오류 전파, 종료 대기, detached task, 자원 정리의 세부 규칙
- 동기화·원자적 연산의 메모리 모델과 deadlock 관련 진단 범위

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

## 19.1 Initial Hiss scope

Hiss는 Go로 작성한다. 초기 명령은 `build`, `run`, `check`, `test`, `fmt`, `lint`다.
`explain`은 메모리 관리와 분석이 성숙한 뒤 추가한다. 패키지 관리 명령은 향후
Velocity의 다운로드·설치·동시 실행 기술을 참고해서 설계한다.

초기 테스트는 인자 없는 최상위 `None` 반환 함수에 `@test` attribute를 붙인다.

```python
@test
def arithmetic() -> None:
    assert(2 + 3 == 5)
```

`assert`는 bool 인자 하나를 받고 `None`을 반환하는 내장함수다.
조건이 False이면 진단을 출력하고 해당 실행 프로세스를 실패로 종료한다.
Hiss는 테스트를 별도 프로세스에서 실행하고 성공·실패를 집계한다.
일반 프로그램의 `main() -> None` 규칙은 테스트 함수의 반환값과 동일하다.

초기 포맷은 4칸 들여쓰기와 공백·개행을 정리하면서 주석·문자열·평가 순서를
보존한다. `fmt --check`는 파일을 변경하지 않는다. 초기 lint는 읽히지 않는
지역 변수와 매개변수를 경고하고, `_`로 시작하는 이름은 의도적인 미사용으로 본다.
이 도구 규칙을 새로운 ownership 또는 mutability 규칙으로 해석하지 않는다.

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
AST + SemanticModel
  ↓
TIR (shared lowering library)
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

SemanticModel:
resolved SymbolId #12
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

# 24. Semantic representation

AST와 별도의 semantic annotation을 사용한다. 독립된 HIR은 만들지 않는다.

각 expression은 확정된 `TypeId`를 가진다.

Name은 이미 resolve된다.

예:

```text
AST
BinaryExpr
 ├─ NameExpr("a")
 └─ IntegerExpr(1)

↓

SemanticModel
BinaryExpr의 type = i64
NameExpr의 resolved symbol = SymbolId #3
IntegerExpr의 type = i64
```

SemanticModel에서 다룰 것:

- resolved symbols
- concrete types
- generic substitutions
- proto conformances
- comptime results
- access contracts
- lifetime dependency metadata

---

# 25. TIR — Taipan IR

AST와 SemanticModel을 Taipan 전용 IR인 TIR로 변환한다.
TIR은 LLVM IR 이전의 유일한 중간 IR이다.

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

미들엔드는 LLVM에 의존하지 않는 독립 라이브러리 `libmemprove`가 담당한다.
함수형 추론과 기계 검증 가능한 형식 모델을 기반으로 메모리 관리 계획의
정당성과 개별 비용 성질을 증명한다. 추론 결과와 독립된 검증기를 사용하며,
증명이 완성되지 않은 영역은 기계 검증됐다고 표시하지 않는다.

초기 구현은 기존 C++23 추론/계획을 보존하며, Lean 4에서 형식화한 초기화 규칙으로
C++23 인증서 검사기를 실행한다. 관리 대상 carrier의 정의·사용·정리와 CFG
경계의 가용성도 검증하며, Buffer 쓰기는 추론된 읽기 전용 및 alias 충돌 사실을
형식 권한 모델로 확인한다. 증명 활성화 빌드에서 규칙표의 일치를 검증한다.
모든 TIR 값의 정의 선행 여부, Task/Executor의 활성 상태와 종료 순서,
Array 논리 버전의 저장소 공유, 마지막 alias 해제 조건도 검증한다.
Buffer와 관리형 구조체의 필드별 origin·alias·liveness 및 함수 간 접근·쓰기·
반환 요약을 인증서로 보존하고, CFG 전이와 호출 요약의 의무를 확인한다.
검증 가능한 함수에서는 Buffer와 `@resource`의 물리적 수명도 필드별로 추적한다.
함수에 전달된 원래 자원은 호출이 끝날 때까지 보존한다. 반환값과 변경된
수신자가 같은 새 자원을 공유하면 호출자는 하나의 해제 의무를 이어받는다.
호출 결과가 입력 자원과 같을 때는 호출자의 기존 자원과 연결한다.
각 경로의 해제 결정이 다르거나 분석 범위를 벗어나면 기존 실행 시 검사를 유지한다.
일반 alias 추론 자체와 물리적 할당의 동일성 및 완전한 해제·누수 방지
증명은 아직 구현되지 않았다.
자세한 보장과 신뢰 경계는
[libmemprove 구현 문서](libmemprove.md)를 따른다.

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

# 28. LLVM SSA lowering

TIR의 mutable Place/Value 표현에서 LLVM의 SSA로 직접 변환한다.
별도의 Taipan SSA IR을 추가하지 않는다.

개념적 흐름:

```text
AST + SemanticModel
 ↓
TIR
 ↓
libmemprove memory/effect analysis
 ↓
memory planning + certificate check
 ↓
LLVM SSA lowering
 ↓
optimization
```

정확한 mem2reg, phi, block parameter 세부 설계는 backend 구현 시 확정할 수 있다.

---

# 29. Backend

초기 backend는 LLVM을 사용한다.

Stage 0의 프런트엔드, TIR, 추론·계획·인증서 검사기 및 백엔드는 C++23으로 작성한다.
`libmemprove`의 형식 의미론과 정리 증명은 Lean 4가 담당하며, 증명 활성화 빌드 시 증명과
네이티브 규칙표의 일치를 검증한다. 컴파일러 실행 시 Lean 런타임을 요구하지 않는다.

초기 구조:

```text
Taipan
 ↓
taipan_frontend (AST + SemanticModel)
 ↓
TIR
 ↓
libmemprove (analysis / MemoryPlan / proof checks)
 ↓
taipan_backend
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
├── frontend/
│   ├── CMakeLists.txt
│   ├── include/taipan/
│   │   ├── syntax/
│   │   ├── semantic/
│   │   └── support/
│   └── src/
│       ├── syntax/
│       └── semantic/
├── tir/
│   ├── CMakeLists.txt
│   ├── include/ir/
│   │   ├── ids.hpp
│   │   └── tir.hpp
│   └── src/tir.cpp
├── libmemprove/
│   ├── CMakeLists.txt
│   ├── include/analysis/memory.hpp
│   ├── src/analysis/
│   ├── proof/
│   │   ├── Initialization.lean
│   │   ├── Permissions.lean
│   │   └── bridge.c
│   └── tests/
├── backend/
│   ├── CMakeLists.txt
│   └── src/backend/llvm/
│       ├── llvm.hpp
│       └── llvm.cpp
├── compiler/
│   ├── CMakeLists.txt
│   └── src/
│       ├── main.cpp
│       └── driver/
├── interop/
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

AstFunctionId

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
3. 새로운 기능을 추가할 때 AST → Semantic → TIR → libmemprove → backend 중 어느 단계에 속하는지 먼저 판단한다.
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
- async/task 실행·취소·동기화의 세부 계약은 18.1의 미확정 항목을 따른다.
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
