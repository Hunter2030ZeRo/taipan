# Taipan Core Language Specification
## Draft 0.1 · 2026-12-13

Taipan은 Python의 익숙한 문법으로 네이티브 시스템 프로그램을 작성하는 정적 타입 언어다.
처음 쓰는 사람도 소유권 표기부터 배우지 않고 안전하게 시작할 수 있어야 한다.
컴파일러가 수명과 정리를 추론하고, 안전하지 않은 접근은 이유를 설명하며 거부한다.
성능과 관련된 대기·할당·복사 결정은 개발자가 확인할 수 있어야 한다.

이 파일을 언어 규칙과 설계 결정의 기준으로 삼는다. **구현**은 Stage 0에서 사용할 수 있는 범위,
**방향**은 채택한 원칙 중 구현이 남은 부분, **검토**는 선택이 열려 있는 제안이다.
검토 항목의 표기나 예시는 문법으로 확정하지 않는다. 각 절의 제한도 규칙의 일부다.
기능별 문서는 테스트와 구현 세부 사항을 설명한다.

### 빠른 참조

| 질문 | 지금 쓸 수 있는 기능 | 경계와 다음 결정 |
| --- | --- | --- |
| [어떻게 시작하는가](#entry) | `def main() -> None:`, `x: auto = …`, 들여쓰기, `import` | 실행문은 함수 안에 둔다. Python 소스나 객체 모델과의 호환은 목표에 포함하지 않는다. |
| [어떤 값이 있는가](#values) | 고정폭 수, `isize`·`usize`, `bool`, `char`, `str`, `Buffer`, `Array`, `Slice`, [`Vec`](#vec) | 키-값 저장소는 `std.collections`의 `HashMap`을 쓴다. 임의 정밀도 정수는 미지원이다. |
| [여러 경우를 어떻게 표현하는가](#variants) | `enum`, `match/case`, `Optional[T]`, `is None` | 누락된 경우를 검사한다. 중첩 패턴과 guard는 미지원이다. |
| [실패에서 어떻게 복구하는가](#errors) | `Result[T, E]`, `match`, `try read()` | `try`는 실패 시 현재 함수에서 같은 오류를 반환한다. |
| [객체와 공통 동작을 어떻게 정의하는가](#objects) | `struct`, `proto`, `@follows(P)`, 타입 제네릭 | `class`와 구현 상속은 두지 않는다. |
| [짧은 함수를 어떻게 쓰는가](#closures) | `lambda x: x + offset`, 외부 값 읽기 캡처 | 선언 시점의 값을 보존한다. 호출 범위를 벗어나는 클로저는 미지원이다. |
| [무엇을 import 없이 쓰는가](#builtins) | `print`, `len`, `sum`, `int` 등 내장 호출 | `comptime`은 수치·문자열·배열·구조체와 메서드 호출 등을 평가한다. 사용자 매크로 문법은 없다. |
| [파일, 경로, 난수와 시간은 어떻게 다루는가](#hosted) | `std.io`, `std.fs`, `std.path`, `std.random`, `std.time` | `Result`로 입출력 오류를 처리한다. |
| [수학 함수는 어디에 있는가](#math) | `std.math`의 함수와 상수, [`std.statistics`](#statistics)의 통계 연산 | 호스트는 필요할 때 `libm`을 링크한다. |
| [대입하면 복사되는가](#bindings) | 이전 논리적 값 보존, 변경 추론, 충돌 검사, RAII | 표현에 필요한 저장 공간은 컴파일러가 선택한다. GC와 숨은 RC는 금지한다. |
| [여러 작업이 같은 값을 바꾸려면](#sync) | `std.sync`의 `Mutex[T]`, `RwLock[T]` | `with` 블록을 나갈 때 잠금을 해제한다. |
| [작업은 언제 끝나는가](#tasks) | `std.concurrent`, `job.join()`, 자동 합류 경고 | 스코프를 나가기 전에 합류한다. [채널](#channels)은 설계 단계다. |
| [어디에서 실행할 수 있는가](#targets) | `--list-targets`, `--target`, Linux ELF | x86-64 호스트에서 AArch64·RISC-V 64용 정적 ELF를 만들 수 있다. 크로스 런타임은 제한적이다. |

언어와 툴체인은 1–20절, 컴파일러 구조와 검증 범위는 21–34절, [미결정 사항](#open-decisions)은 35절에 모았다.

---


# 1. 설계 목표

## 네 가지 핵심 설계 원칙

1. **안전한 코드의 메모리 관리는 컴파일러에 맡긴다.** 일반 코드에서는 바인딩의 사용 방식으로 변경 권한, 수명, 정리를 추론한다.
2. **가장 작은 명세로 가장 광범위한 프로그램을 구축할 수 있어야 한다.** 독립적인 기능을 추가하기 전에 기존 기능의 조합을 검토한다.
3. **작은 언어, 강력한 컴파일러, 풍부한 표준 라이브러리.** 자료형과 알고리즘은 가능한 한 Taipan으로 작성한다. 컴파일러는 사용자 코드와 표준 라이브러리에 같은 메모리 계약을 적용한다.
4. **개발자가 필요한 동작의 정확성을 명시하고 컴파일러가 가능한 한 자동으로 증명한다.** 검증이 필요한 함수와 자료구조에 계약을 선택적으로 적용한다. 전체 프로그램에 대한 증명을 요구하지 않는다. 일반 safe 코드의 메모리 안전성 규칙은 항상 적용한다.

네 번째 원칙에서 속성 기반 테스트는 반례를 찾는 수단이다. 검사한 입력에서의 성공과 모든 허용 입력에 대한 증명을 구분한다. 일반 함수의 계약은 속성 테스트와 선택적 정적 증명에서 공유한다.

세 번째 원칙은 구현의 방향이다. Stage 0에서는 저장소 할당과 해제, 일부 컨테이너 연산 및 플랫폼 연동을 컴파일러와 런타임이 계속 담당한다.

## 세부 목표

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

새 기능은 세 가지 질문으로 검토한다.

1. 처음 쓰는 사람이 안전한 기본 동작을 예측할 수 있는가?
2. 기존 타입·프로토콜·함수의 조합으로 표현할 수 있는가?
3. 할당, 대기, 외부 호출처럼 비용이나 책임이 생기는 지점을 확인할 수 있는가?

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

<a id="entry"></a>

# 3. 기본 문법과 진입점

**구현** · `.tp` 파일에 선언을 두고 들여쓰기로 블록을 구분한다. 주석은 `#`로 시작한다.
실행 파일의 진입 모듈에는 매개변수가 없는 `def main() -> None:`을 둔다.
일반 함수도 반환형을 명시한다. `-> None` 함수는 값 없는 `return`이나 블록 끝으로 종료한다.
정상 종료 시 네이티브 진입 코드가 프로세스 종료 코드 0을 반환한다.

```taipan
def square(x: i64) -> i64:
    return x * x

def main() -> None:
    total: auto = 0
    for i in range(1, 4):
        total = total + square(i)
    print(total)  # 14
```

`x: T = expr`는 지역 선언, `x = expr`는 기존 바인딩의 재대입이다.
값이 없는 호출도 한 문장이 된다. 지역 변수의 타입 추론과 변경 가능성 추론은 독립적이다.

## 3.1 제어 흐름

- `if / elif / else`와 `while`의 조건은 `bool`이다. `and`와 `or`는 단락 평가하고 `not`은 부정을 나타낸다. 숫자나 문자열을 조건으로 바꾸려면 `bool(x)`를 쓴다.
- `for x in range(stop)`, `range(start, stop)`, `range(start, stop, step)`은 끝값을 제외한다. 인자를 왼쪽부터 한 번 평가한다. 기본 시작값은 0, 간격은 1이다. 음수 간격은 부호 있는 정수를 쓴다. 간격 0은 정적으로 확인되면 컴파일 오류, 그 외에는 실행 중 오류다.
- `for`는 `Array`, `Slice`와 `Vec`도 순회한다. 순회 시작 시의 논리적 값을 사용한다. 반복 변수에 새 값을 대입해도 원래 원소는 바뀌지 않는다.
- `break`는 가장 안쪽 반복문을 끝내고 `continue`는 다음 회차로 넘어간다. `while`과 `for`의 `else`는 0회 실행을 포함해 정상적으로 반복을 마쳤을 때 실행한다. `break`나 `return`으로 나가면 실행하지 않는다.
- 값을 반환하는 함수는 모든 경로에서 값을 반환해야 한다. 반복문의 실행만으로 반환을 보장했다고 판정하지 않는다.

## 3.2 소스 모듈

`import geometry`, `import pkg.geometry as geo`, `from geometry import Point`를 지원한다.
`pkg.geometry`는 `pkg/geometry.tp`에 대응한다. 진입 파일 디렉터리부터 찾고
`--module-path DIR`로 추가한 경로를 순서대로 검색한다. 한 파일은 여러 경로로
불러와도 한 번만 분석한다. 가져온 모듈의 `main`은 일반 함수다.
순환 import는 진단한다. 상대·와일드카드 import와 패키지 초기화 코드는 미지원이다.
`std.concurrent`, `std.sync`, `std.math`, `std.bits`, `std.statistics`, `std.io`, `std.fs`, `std.path`,
`std.random`, `std.time`, [`core.ptr`, `core.mem`, `alloc`](#core-alloc)은 컴파일러가 제공하는 모듈이다. 외부 헤더는 17절을 따른다.

---

<a id="values"></a>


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

문맥 없는 실수는 `f64`, 문자와 문자열은 각각 `char`와 `str`이다.
`auto`는 구체 타입이 정해지는 배열·슬라이스·사용자 정의 타입과 실행기·작업 핸들에도 쓴다.

| 분류 | 표기 | 의미 |
| --- | --- | --- |
| 수 | `i8`, `i16`, `i32`, `i64`, `u8`, `u16`, `u32`, `u64`, `f32`, `f64` | 폭이 고정된다. `int`와 `float`는 변환 함수 이름이다. |
| 논리·부재 | `bool`, `None`, `Optional[T]` | `True`와 `False`를 쓴다. 부재와 함수의 반환값 없음은 문맥으로 구분한다. |
| 텍스트 | `char`, `str` | 유니코드 스칼라 하나와 불변 UTF-8 문자열이다. |
| 연속 데이터 | `Array[T, N]`, `Slice[T]`, `Vec[T]`, `Buffer` | 고정 길이 배열, 읽기 전용 뷰, 동적 벡터, 바이트 저장소다. |
| 사용자 정의 | `struct`, `enum` | 필드를 함께 갖는 값과 여러 경우 중 하나를 갖는 값이다. `proto`는 타입이 충족할 계약이다. |
| 힙 소유 | `Box[T]` | `alloc`에서 가져온다. 값 하나를 소유하며 컴파일러가 해제한다. |
| 저수준 | `T*` | 주소 취득과 역참조는 `unsafe:` 안에서 수행한다. |

`usize`와 `isize`는 각각 포인터 폭의 부호 없는 정수와 부호 있는 정수다.
현재 x86-64, AArch64, RV64 타깃에서 모두 64비트이며 LLVM의 포인터 폭과 일치해야 한다.
`u64`·`i64`와 타입을 구별한다. 산술과 명시적 변환에는 다른 정수와 같은 범위 검사를
적용한다. `len(xs)`의 반환형은 기존 `i64`다. 필요하면 `usize(len(xs))`로 변환한다.
`i128/u128`, `f16/bf16`과 더 작은 부동소수점 형식은 아직 지원하지 않는다.

`Buffer(n)`은 실행 중 길이를 정할 수 있지만 생성 후 길이는 고정되며 바이트만 저장한다.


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
정수 변환에는 `char`의 스칼라 값도 사용할 수 있다. 포인터의 비트 재해석은 수치 변환에 포함하지 않는다.

## 4.0.1 문자·문자열과 실수

`'가'`는 32비트 유니코드 스칼라 `char`, `"가"`는 `str`이다. 서로 암시적으로 변환하지 않는다.
`char(44032)`와 `char("가")`는 같은 문자다. 서로게이트와 U+10FFFF를 넘는 값은 허용하지 않는다.
문자 리터럴은 정확히 한 스칼라를 담는다. `\0`, `\n`, `\r`, `\t`, `\\`, `\"`를 지원하며
문자에서는 `\'`도 쓸 수 있다. `"가"[0]`과 `chr(44032)`의 결과는 길이 1인 `str`이다.

`str`은 유효한 UTF-8로 표현하는 immutable Unicode 문자열이다. `len(s)`,
`s[index]`, `s[start:stop:step]`의 단위는 Unicode code point이며 음수 인덱스와
음수 간격을 허용한다. 결합 문자나 이모지 묶음 전체를 한 글자로 세는 것은 아니다.
인덱스 범위 초과와 동적인 0 간격은 실행 중 오류로 종료하며, 리터럴 0 간격은 진단한다.

`+`, 정수와의 `*`, `==`, `!=`, `<`, `>`, `<=`, `>=`와 다음 메서드를 지원한다. 별도 표시가 없으면 인자는 위치로 전달한다.

| 메서드 | 결과와 경계 조건 |
| --- | --- |
| `find(sub)`, `rfind(sub)`, `startswith(sub)`, `endswith(sub)`, `count(sub)` | 뒤에 `start`, `stop`을 위치 인자로 추가할 수 있다. 시작을 포함하고 끝을 제외한다. 음수는 끝에서 센다. |
| `split(sep=None, maxsplit=-1)`, `rsplit(sep=None, maxsplit=-1)` | 왼쪽 또는 오른쪽부터 나누어 `Vec[str]`을 반환한다. `sep`·`maxsplit`은 이름으로도 전달한다. 음수 제한은 횟수 제한이 없다. |
| `splitlines(keepends=False)` | 줄 경계를 따라 `Vec[str]`을 만든다. `\r\n`은 한 경계이며 맨 끝 줄바꿈은 별도의 빈 줄을 만들지 않는다. `keepends=True`는 줄바꿈을 보존한다. |
| `sep.join(parts)` | `Vec[str]` 또는 `Slice[str]`의 각 원소 사이에 구분자를 넣어 연결한다. 빈 입력의 결과는 `""`다. |
| `replace(old, new, count)` | 횟수 생략 또는 음수이면 모두 바꾼다. |
| `remove(sub)` | 왼쪽부터 겹치지 않는 모든 일치를 지운 새 문자열을 반환한다. `replace(sub, "")`와 같다. 빈 문자열을 넘기면 내용이 유지된다. |
| `strip()`, `lstrip()`, `rstrip()` | 각각 양쪽·왼쪽·오른쪽 공백을 지운다. `chars`를 전달하면 그 안의 각 문자를 제거 대상으로 삼는다. |
| `upper()`, `lower()`, `casefold()` | 대문자·소문자 또는 대소문자를 무시하는 비교용 문자열을 만든다. `"Straße".casefold()`는 `"strasse"`다. |
| `isalpha()`, `isalnum()`, `isspace()` | 모두 문자, 모두 문자 또는 수, 모두 공백인지 검사한다. |
| `isdecimal()`, `isdigit()`, `isnumeric()` | 십진 숫자, 위첨자 등을 포함한 숫자, 분수 등을 포함한 수 문자인지 검사한다. `"²"`는 뒤의 두 검사만 통과하고 `"⅓"`은 마지막만 통과한다. |
| `islower()`, `isupper()`, `istitle()` | 대소문자가 구분되는 문자가 하나 이상 있고, 소문자·대문자·단어 첫 글자 대문자 규칙을 따르는지 검사한다. |
| `isascii()`, `isprintable()` | 모든 문자가 ASCII인지, 출력 가능한 문자인지 검사한다. 빈 문자열에서 이 두 검사만 참이다. |

구분자를 생략하거나 `None`을 주면 연속한 공백을 묶고 양 끝의 공백을 건너뛴다.
명시한 구분자는 일치할 때마다 나누고 빈 항목도 보존한다. 빈 구분자는 오류다.
`rsplit`도 결과 항목은 원래 순서대로 돌려준다.

```taipan
def main() -> None:
    path: auto = "src/parser.test.tp"
    print(path.rsplit(".", maxsplit=1)[0])   # src/parser.test
    if path.endswith(".tp"):
        print(path[:-3])                    # src/parser.test
    print("01-23-45".remove("-"))           # 012345
    fields: auto = "name,,city".split(",")
    print("|".join(fields[::-1]))           # city||name
```

`find`는 첫 일치, `rfind`는 마지막 일치의 시작 인덱스를 돌려준다. 둘 다 실패하면 `-1`이다. `startswith`·`endswith`는 `bool`을 반환하고, `count`는
겹치지 않는 일치 횟수를 `i64`로 돌려준다. `"aaa".count("aa")`는 1이고
`"가나".count("")`는 3이다. `"aabb".remove("ab")`는 `"ab"`다. 지운 뒤 새로 생긴 일치는 다시 지우지 않는다.
앞이나 뒤의 한 번만 지울 때는 `startswith`나 `endswith`로 확인한 뒤 슬라이싱한다.
기존 `removeprefix`와 `removesuffix`는 제거했다. `remove`는 Taipan에서 추가한 편의 메서드다.
대소문자 변환은 ICU의 root locale을 사용하며, 기본 공백 판정도 Unicode를 따른다.
문자열 판정 메서드는 인자를 받지 않고 `bool`을 반환한다. `casefold()`는 Unicode
기본 매핑을 사용하며 정규화는 수행하지 않는다.
문자열의 NUL은 내용으로 보존된다. 기존 큰따옴표·escape 문법을 유지한다.

문자열 대입과 인자 전달은 immutable 값을 공유한다. 재대입해도 이전 binding의
값은 보존한다. 문자열 결과를 만드는 연산은 새 값을 생성하며 컴파일러가 해제를
삽입한다. GC·hidden RC는 사용하지 않는다. 현재 해제는 carrier 교체 또는 함수
종료에서 수행하며, 일반적인 최종 사용 직후 해제까지 구현한 것은 아니다.
문자열 필드는 일반 구조체와 제네릭 구조체에서 지원한다. 문자열 보간, `split`·`join`, 일반 iterable은 아직 지원하지 않는다.

`f32`·`f64`는 IEEE 754 연산을 사용한다. 문맥이 있는 리터럴은 그 실수 타입으로
직접 반올림하고 문맥 없는 실수는 `f64`를 사용한다. NaN·무한대·signed zero와
0으로 나누기를 허용하며 fast-math는 기본으로 사용하지 않는다.
`+`, `-`, `*`, `/`, 단항 `-`, `==`, `!=`, `<`, `>`, `<=`, `>=`를 지원한다.
NaN이 피연산자에 있으면 `!=`는 True이고 나머지 비교는 False다.
정수도 여섯 비교 연산자를 지원하며 bool은 `==`와 `!=`를 지원한다.
비교는 bool을 반환한다. 연쇄 비교는 아직 지원하지 않는다.
서로 다른 concrete 수 타입은 `i8(value)`·`u64(value)`·`f32(value)` 등으로 명시 변환한다.
정수 리터럴은 실수 문맥에서 사용할 수 있으나 typed 변수의 암시적 widening은 없다.
`print(value)`가 받는 타입과 명시적 변환은 9.1절에 정리한다.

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

<a id="bits"></a>

**구현** · [`std.bits`](../examples/bits.tp)는 부호를 포함한 고정 폭 정수의 비트열을
직접 다룬다. `i8`부터 `u64`까지의 정수와 `isize`, `usize`에서 사용할 수 있다.
`bool`, `char`, 실수는 받지 않는다. 모든 연산은 힙 할당과 별도 런타임 호출 없이
LLVM 내장 연산으로 내려가며 `@no_alloc`에서도 쓸 수 있다.

| 호출 | 동작 | 반환형 |
|---|---|---|
| `count_ones(x)` | 1인 비트 수를 센다. | `i64` |
| `leading_zeros(x)`, `trailing_zeros(x)` | 각각 최상위 또는 최하위 비트부터 연속된 0을 센다. 입력이 0이면 타입의 비트 폭이다. | `i64` |
| `reverse_bits(x)` | 전체 비트 순서를 뒤집는다. | `x`와 같은 타입 |
| `swap_bytes(x)` | 바이트 순서를 뒤집는다. 8비트 입력은 그대로 반환한다. | `x`와 같은 타입 |
| `rotate_left(x, n)`, `rotate_right(x, n)` | 왼쪽 또는 오른쪽으로 밀려난 비트를 반대쪽 끝에 다시 넣는다. | `x`와 같은 타입 |

회전 횟수 `n`은 임의의 정수 타입이며 `x`의 비트 폭으로 나눈 나머지를 사용한다.
예를 들어 `rotate_left(u8(1), -1)`은 `rotate_right(u8(1), 1)`과 같은 `128`이다.
`count_ones(i8(-1))`은 `8`이고 `count_ones(-1)`은 기본 정수 타입이 `i64`이므로 `64`다.

---

<a id="variants"></a>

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

`enum`, `Optional`, `Result`에는 원시 값, 구조체, 다른 열거형, 불변 `str`과
`Buffer`, `Vec`, `Box`, `@resource`를 담을 수 있다. 컴파일러는 각 경우의 필드별로
참조와 소유권을 추적하고 활성 상태인 값만 정리한다. 포인터, `Slice`, 잠금을 직접
담거나 크기가 무한한 재귀 값을 선언하면 거부한다.
일반 구조체의 필드로 허용되는 타입이 모든 컨테이너에서 허용되는 것은 아니다.

## 4.0.4 배열, 슬라이스, 벡터와 바이트 저장소

- `Array[T, N]`의 길이는 컴파일 시점에 0 이상 2⁶³−1 이하로 결정되는 정수다. 원소로 수·`bool`·`char`·지원되는 값 구조체·중첩 배열을 쓴다. 빈 배열은 원소 문맥이 필요하다. 관리 자원 중에는 `Buffer`를 직접 원소로 쓸 수 있다. 포인터, enum, Optional, 관리 자원을 담은 구조체 원소는 미지원이다.
- `Array[Buffer, N]`은 원소별로 별칭을 추적한다. `old: auto = a[0]` 이후 `a[0] = Buffer(16)`은 이전 버퍼를 보존한다. `old`를 다시 읽을 때 `a[0].write(...)`로 같은 버퍼를 변경하면 진단한다. 인덱스가 실행 중에 정해지면 접근 가능한 모든 원소를 고려한다.
- `a[i]`는 음수 인덱스를 허용한다. `a[i] = x`는 배열의 논리적 값을 갱신한다. 범위를 확인할 수 없는 인덱스는 접근 전에 실행 중 검사한다.
- `Slice[T]`는 `a[start:stop:step]`로 얻는 읽기 전용 뷰다. 경계 생략, 음수 항목, 역방향 순회를 지원한다. 간격 0은 오류다. 뷰를 만든 뒤 원본 바인딩을 갱신해도 이전 내용이 유지된다. 컴파일러는 그 값을 보존하기 위해 저장 공간을 만들 수 있다.
- `Slice` 입력뿐 아니라 매개변수와 `self`의 `Buffer`·`Vec[T]` 필드에서 만든 뷰도 반환할 수 있다. `Buffer`의 슬라이싱 결과는 `Slice[u8]`이다. 함수 내부에서 할당한 저장소와 값으로 전달된 `Array`의 지역 사본은 반환 뷰의 원본이 될 수 없다. 외부 자원이나 빌린 뷰를 담은 벡터는 호출자가 먼저 슬라이싱하여 `Slice`로 넘긴다.
- [관리 컨테이너 예제](../examples/managed-containers.tp)처럼 구조체에도 `Slice` 필드를 둘 수 있다. 구조체를 중첩하거나 메서드로 부분 뷰를 반환해도 필드별로 원본을 추적한다. 지역 저장소를 가리키는 뷰를 구조체에 넣어 반환하거나 잠금 범위 밖에서 쓰면 거부한다.
- `Buffer(n)`은 바이트 저장소를 만든다. 같은 저장소를 직접 바꿀 때의 제약과 `read`·`write`는 12절을 따른다.

```taipan
def main() -> None:
    values: Array[i32, 3] = [10, 20, 30]
    view: Slice[i32] = values[::-1]
    values[2] = 99
    print(view[0])    # 30
    print(values[-1]) # 99
```

<a id="vec"></a>

### 가변 길이 벡터

빈 벡터는 `Vec[T]()`로 만든다. `append(value)`로 끝에 원소를 추가하고
`pop()`으로 마지막 원소를 제거해 반환한다. `len`은 원소 수를 돌려주고
`bool`은 비어 있으면 `False`다. `v[i]`와 `v[i] = x`는 정수 인덱스를 받는다.
`-1`은 마지막 원소다. 빈 벡터의 `pop()`과 범위 밖 접근은 실행 중 오류다.

```taipan
def main() -> None:
    values: auto = Vec[usize]()
    for i in range(3):
        values.append(usize(i))
    values[-1] = 42
    print(values.pop())  # 42
    print(len(values))   # 2
```

- 원소는 수, `bool`, `char`, `str`, 관리 자원이 없는 값 구조체와 고정 배열,
  `Buffer`, `Box[T]`, 다른 `Vec`를 지원한다.
  `Vec[Vec[i32]]`의 각 행은 길이가 달라도 된다.
- `Vec[Op]`에 서로 다른 payload를 가진 enum을 직접 저장할 수 있다. 예를 들어
  `Op.Add(42)`와 `Op.Ret`을 같은 벡터에 넣고 순회하면서 `match`로 구분한다.
  문자열과 Buffer 같은 관리 필드는 활성 variant에서만 복제하고 해제한다.
  외부 자원이나 빌린 슬라이스가 포함된 enum은 벡터 원소로 사용할 수 없다.
- `Vec[Packet]`처럼 구조체에 `str`, `Buffer`, `Array[Buffer, N]`, `Vec`, 순수 데이터를 담은 `Box`와 이를 포함하는 구조체를 넣을 수 있다. 삽입·교체·인덱스 읽기·순회에서는 관리 필드를 독립적으로 복제하고, `pop()`은 해당 원소의 소유권을 넘긴다. `rows[i].bytes.write(0, 7)`은 변경한 원소를 다시 저장한다. 잠금과 관리 자원을 담은 `Box`는 원소에 넣을 수 없다.
- `@resource` 자체나 이를 포함한 구조체를 저장할 때는 외부 핸들마다 소유권을 이전한다.
  삽입과 교체는 원본과 그 별칭의 마지막 사용이어야 한다. 같은 핸들을 두 필드에 넘기거나,
  함수 인자로 빌린 핸들을 저장할 수 없다. 인덱스 읽기와 순회는 핸들을 읽기 전용으로 빌린다.
  빌린 핸들을 다시 읽을 동안에는 벡터를 변경할 수 없다. 핸들을 변경하거나 독립적으로
  반환하려면 `pop()`으로 꺼낸다. 교체된 원소와 벡터에 남은 원소는 각각 해제한다.
- 구조체의 `Slice` 필드는 원본을 계속 빌린다. `pop()`으로 꺼내도 이 관계는 유지된다.
  `Vec[View]`를 함수에서 반환하려면 모든 뷰가 호출자의 입력을 통해 반환 가능한 저장소를 빌려야 한다.
  같은 필드의 가능한 원본은 합쳐서 추적하므로 교체나 삭제 후에도 이전 원본에 대한 변경을
  보수적으로 거부할 수 있다. 잠금 없이 이런 원소를 저장할 때는 함수 안에서 소유하는 벡터 변수를 쓴다.
- 두 종류의 필드를 한 구조체에 함께 넣을 수 있다. `rows[::-1]`과 `grid[0][:]`는
  원본 저장소를 빌린다. 인덱스와 순회로 읽은 외부 핸들은 읽기 전용이고,
  원소 안의 뷰는 슬라이싱 전과 같은 원본을 가리킨다.
- `Vec[Vec[Row]]`에서 외부 자원을 포함하는 안쪽 벡터는 마지막 사용에만 저장하거나
  교체할 수 있다. `grid[i]`를 바인딩하면 안쪽 벡터를 빌리고 `grid.pop()`은 소유권을 넘긴다.
  외부 핸들 없이 뷰만 포함한 안쪽 벡터는 일반 중첩 벡터처럼 독립된 저장소를 사용한다.
  뷰의 원본까지 복사하지는 않는다. 두 종류 모두 중첩 경로의 대여 충돌은 바깥 벡터 단위로 검사한다.
- 두 종류 모두 `Box[Vec[Row]]`, `Mutex[Vec[Row]]`, `RwLock[Vec[Vec[Row]]]`처럼
  벡터 전체를 직접 감쌀 수 있다. 생성할 때 소유권을 옮기며, 원소의 뷰는 계속 원본을 빌린다.
  외부 핸들이 있는 벡터를 담은 `Box`를 Task에 넘기면 합류할 때까지 독점 대여한다.
- 벡터 자체를 대입하면 같은 저장소를 읽는 바인딩을 만든다. 다시 읽을 별칭이나
  반복 중인 읽기와 충돌하는 제자리 변경은 거부한다. 원래 변수를 새 벡터로
  재대입하면 이전 값을 보존한다.
- 원소 저장 공간이 커져도 벡터 핸들은 유지한다. 원소 주소를 프로그램에 노출하지 않는다.
  컴파일러가 마지막 소유 경로에서 저장소를 해제한다. `Vec[str]`은 삽입·교체와
  인덱스 읽기에서 문자열을 복사한다. `pop()`은 제거한 문자열의 소유권을 넘긴다.
- 힙이 필요한 기능으로 현재 Linux 네이티브 hosted 실행 환경에서 지원한다.

```taipan
def main() -> None:
    rows: auto = Vec[Vec[i32]]()
    rows.append(Vec[i32]())
    rows[0].append(10)
    saved: auto = rows[0]
    rows[0][0] = 20
    rows[0].append(30)
    view: Slice[i32] = rows[0][::-1]
    print(view[0])   # 30
    print(saved[0])  # 10
    rows[0].append(40)
```

- `rows[i][j]`, `len(rows[i])`와 직접 연결한 인덱스 경로는 행을 따로 복제하지 않는다.
  `rows[i][j] = x`, `rows[i].append(x)`, `rows[i].pop()`은 저장된 행을 변경한다.
- 벡터를 다른 벡터에 삽입·교체하거나 행 전체를 별도 값으로 읽으면 그 행의 내용을 재귀적으로 복사한다.
  `rows.pop()`은 행의 소유권을 넘긴다. 행을 변경하는 함수에 `rows[i]`를 바로 넘기면 진단한다.
  이때는 행을 변수에 받아 변경하고 `rows[i] = row`로 다시 저장한다.
- `Vec[Buffer]`와 `Vec[Box[T]]`도 원소별로 저장소를 소유한다. 삽입·교체, 독립적인
  인덱스 읽기, 슬라이스에서 꺼내기와 순회는 내용의 복사본을 만든다. `pop()`은 소유권을
  넘긴다. `packets[i].write(j, byte)`와 `*boxes[i] = value`는 해당 원소를 갱신한다.
  Stage 0는 인덱스를 한 번 평가하고 복사본을 변경해 다시 저장하므로 이 연산도 할당할 수 있다.
  벡터 원소로 쓰는 `Box[T]`의 T에는 관리 자원을 담을 수 없다.
- `v[1::2]`, `rows[i][:]`는 원소를 복사하지 않는 읽기 전용 뷰다. `Slice[str]`, `Slice[Vec[T]]`도
  지원한다. 문자열과 행을 뷰에서 개별 값으로 읽으면 벡터에서 읽을 때와 같은 복사 규칙을 따른다.
  뷰를 통해 중첩 원소를 변경할 수 없다.
- `libmemprove`는 재슬라이싱과 호출을 거친 뷰도 추적한다. 마지막 읽기 전에 원본을 수정하면
  진단한다. 현재 중첩 벡터는 바깥 벡터 전체를 빌린 것으로 본다. 새 벡터를 원래 이름에
  재대입할 수 있고, 이전 뷰의 저장소는 유지된다. 각 슬라이스 생성 위치에서 보관한 핸들은
  해당 위치의 다음 실행 또는 함수 종료 때 정리한다. 반복 중 같은 위치에서 만든 이전 뷰가
  다음 뷰 생성 이후에도 필요하면 진단한다.

### 초기화 범위를 관리하는 `alloc.Storage[T]`

**구현** · `from alloc import Storage`로 가져온다. `Storage[T](n)`은 원소 n개를 위한 공간을
확보한다. n은 `i64`이고 생략하면 0이다. 처음에 읽을 수 있는 원소 수는 0이다.
항상 `0 <= len(s) <= s.capacity()`가 성립한다. 사용 가능한 범위는 앞에서부터 연속된
`[0, len(s))`이며 남은 공간에는 초기화한 값이 없다.

| 연산 | 메모리 계약 |
| --- | --- |
| `s.capacity()` | 현재 확보한 원소 칸 수를 반환한다. |
| `s.reallocate(n)` | 초기화한 원소를 보존하며 용량을 정확히 n으로 바꾼다. 음수, 길이 미만, 바이트 크기 초과는 오류다. |
| `s.initialize(x)` | 여유 공간 한 칸에 x를 저장한 **후** 길이를 1 늘린다. 공간이 꽉 차면 오류다. |
| `s[i]`, `s[i] = x`, `s[:]` | 초기화한 범위에서 읽기, 기존 원소 교체, 읽기 전용 뷰 생성을 수행한다. 원소의 복제·이전 규칙은 내장 벡터와 같다. |
| `s.take()` | 마지막 원소의 소유권을 넘기고 길이를 1 줄인다. 빈 상태에서는 오류다. |
| `s.release()` | 남은 원소를 정리하고 할당 공간을 해제한다. 길이와 용량이 0이 되며 재할당할 수 있다. 여러 번 호출해도 원소를 중복 해제하지 않는다. |

```taipan
from alloc import Storage

def main() -> None:
    s: auto = Storage[i32](1)
    s.initialize(42)
    s.reallocate(8)
    print(s.take())     # 42
    print(len(s))       # 0
    print(s.capacity()) # 8
```

자동 정리는 안정적인 핸들과 그때 남아 있는 원소·저장 공간을 맡는다. 조기 반납이 필요할 때
`release()`를 호출할 수 있다. 살아 있는 뷰나 Task 읽기와 충돌하는 재할당·초기화·교체·꺼내기·해제는
컴파일 오류다. 단일 기본 블록 안에서 새로 만든 저장소의 길이와 용량을 확정할 수 있으면
잘못된 접근도 컴파일할 때 진단한다. 호출·분기 등으로 수치를 모를 때는 실행 중 검사한다.

### 시퀀스 프로토콜과 표준 벡터

**구현** · [표준 프로토콜](../std/sequence.tp)은 기본으로 사용할 수 있다. 구조체가
`@follows(...)`로 명시한 기능만 활성화한다. 메서드 이름만 같으면 일반 메서드로 남는다.

| 프로토콜 | 필수 메서드 | 사용 |
|---|---|---|
| `Sized` | `length(self) -> i64` | `len(x)` |
| `Indexable[T]` | `get(self, index: i64) -> T` | `x[i]` |
| `MutableIndexable[T]` | `set(self, index: i64, value: T) -> None` | `x[i] = value` |
| `Iterable[T]` | 위의 `length`와 `get` | `for item in x:` |

```taipan
@follows(Sized, Indexable[i32], MutableIndexable[i32], Iterable[i32])
struct Scores:
    data: Array[i32, 2]

    def length(self) -> i64:
        return 2

    def get(self, index: i64) -> i32:
        return self.data[index]

    def set(self, index: i64, value: i32) -> None:
        self.data[index] = value

def main() -> None:
    scores: auto = Scores([10, 20])
    scores[0] = 22
    values: auto = Vec[i32]()
    for score in scores:
        values.append(score)
    assert(len(scores) == 2 and values[0] == 22)
```

`length`와 `get`은 수신자를 읽기 전용으로 사용한다. 순회 대상과 길이는 루프 진입 때
각각 한 번 평가한다. 인덱스는 0부터 길이 직전까지 증가하며, `break`, `continue`,
`else`는 배열과 같은 규칙을 따른다. 일반 구조체에서 음수 인덱스 해석과 경계 검사는
`get`과 `set`이 담당한다. 위 예제는 배열의 검사를 그대로 이용한다.
[제네릭 예제](../tests/native-sequence.tp)처럼 `def total[S: Iterable[i32]](items: S) -> i32`에
직접 만든 타입과 `Vec[i32]`를 모두 넘길 수 있다.

[표준 Vec](../std/vec.tp)는 `Storage[T]` 한 필드를 감싼 Taipan 제네릭 구조체다.
`Vec[T]()`는 import 없이 쓴다. `from std.vec import Vec, vector`로 가져온 이름과 기존
`vector[T]()`도 같은 타입을 만든다. `append`는 빈 저장소에 4칸을 마련하고 가득 차면
용량을 두 배로 늘린다. `reserve(n)`은 최소 n칸을 확보하고 `shrink_to_fit()`은 길이에 맞춘다.
`view()`는 전체 읽기 전용 슬라이스를 반환하고 `release()`는 원소와 저장 공간을 비운다.

Stage 0는 두 표준 소스를 빌드에 포함하고 실행 코드의 벡터 메서드를 호출 위치의 TIR로
펼친다. 벡터의 타입 식별과 생성, 슬라이스, 중첩 경로, 원소별 복제·이전·해제는 컴파일러가
계속 담당한다. 컴파일 시점에는 표준 벡터와 사용자 정의 구조체 모두 Taipan 메서드 본문을
평가한다. 따라서 용량을 늘리는 정책은 각 자료형이 정한다.

[사용자 정의 시퀀스 예제](../examples/comptime-sequence.tp)의 `Bag[T]`는 저장소가 가득 찰 때마다
세 칸씩 늘린다. `len(xs)`, `xs[i]`, `xs[i] = x`, `for x in xs`는 컴파일 시점에도 각
표준 프로토콜의 선언과 메서드를 사용한다. `Indexable`과 `MutableIndexable`을 함께 따르고
`get`과 `set`이 같은 `Storage` 또는 `Vec` 필드의 같은 인덱스를 그대로 읽고 쓰면,
`xs[i].write(0, 42)` 같은 중첩 변경을 해당 필드에 대한 변경으로 추적한다. 계산된
인덱스나 부수 효과가 있는 메서드는 일반 호출로 처리한다. 이때는 원소를 꺼내 변경한 뒤
`xs[i] = x`로 저장한다.

<a id="errors"></a>

### 해시 맵과 집합

**구현** · `std.collections`의 `HashMap[K, V]`와 `Set[K]`은 빈 상태로 생성한다.

```taipan
from std.collections import HashMap, Set

def main() -> None:
    symbols: auto = HashMap[str, i32]()
    seen: auto = Set[str]()
    symbols["entry"] = 42
    seen.add("entry")
    value: auto = symbols.get("entry")
    if value is not None:
        print(value)
    print(seen.contains("entry"))
```

- 키는 정수, `bool`, `char`, `str`을 지원한다. 문자열 키는 NUL도 포함해 바이트 전체를 비교한다.
  값은 수, 논리값, 문자, 순수 데이터 구조체와 배열, 복사 가능한 enum, `str`을 지원한다.
- 두 컬렉션 모두 `len`, `contains(key)`, `remove(key)`를 제공한다. 삭제하면 `True`,
  키가 없으면 `False`를 반환한다. 집합에 같은 키를 다시 추가해도 크기는 변하지 않는다.
- `m[key] = value`는 삽입하거나 교체한다. `m.get(key)`는 `Optional[V]`를 반환하고
  `m[key]`는 키가 없으면 실행 중 오류로 종료한다. 읽은 문자열은 교체·삭제 후에도 유효하다.
- 컬렉션의 별칭은 같은 저장소를 읽는다. 이후에도 읽는 별칭과 충돌하는 변경은 컴파일 오류다.
  현재 컬렉션의 직접 순회는 지원하지 않는다.

## 4.0.5 오류와 예외 처리

값의 부재만 나타내려면 `Optional[T]`를 쓴다. 실패 이유를 구분해야 할 때는
별도 import 없이 표준 열거형 `Result[T, E]`를 사용한다. `Result.Ok(value)`는
`T`, `Result.Err(error)`는 `E`를 담는다. `E`에도 서로 다른 데이터를 담는
열거형을 쓸 수 있다. [포트 번호 예제](../examples/result.tp)를 참고한다.

```taipan
def port(n: i64) -> Result[u16, str]:
    if n < 0 or n > 65535:
        return Result.Err("invalid port")
    return Result.Ok(u16(n))

def enabled(n: i64) -> Result[bool, str]:
    number: auto = try port(n)
    return Result.Ok(number > 0)

def main() -> None:
    match enabled(-1):
        case Result.Ok(value):
            print(value)
        case Result.Err(reason):
            print(reason)  # invalid port
```

`try expression`은 단항식이다. 피연산자를 한 번 평가하고 `Ok`이면 내부 값으로
계산을 계속한다. `Err`이면 나머지 계산을 건너뛰고 현재 함수에서 `Result.Err(error)`를
반환한다. `try read() + 1`은 성공값에 1을 더한다. 성공값에 메서드를 호출할 때는
`(try read()).upper()`처럼 묶는다. 단락 평가로 건너뛴 식은 전파도 일으키지 않는다.

- 현재 함수의 반환형은 `Result[U, E]`여야 한다. 두 성공 타입은 달라도 되지만
  오류 타입은 일치해야 한다. 오류를 바꾸거나 복구하려면 `match`로 분기한다.
- 성공값이 필요 없으면 `Result[None, E]`와 `Result.Ok(None)`을 쓴다. 생성자의
  타입 인자를 문맥에서 알 수 없으면 `Result[i64, str].Ok(42)`처럼 명시한다.
- 실패 경로는 일반 조기 반환과 마찬가지로 자식 작업 합류와 자원 정리를 거친다.
  명시적 합류를 건너뛰는 경로에도 자동 합류 경고가 적용된다.
- 같은 모양의 사용자 정의 열거형에 `try`를 적용할 수 없다. 표준 결과 타입도
  일반 열거형의 payload 제약을 따른다.

| 상황 | 현재 동작 |
| --- | --- |
| 컴파일 시 확인한 타입 오류, 정수 범위 초과, 무효한 상수 인덱스 등 | 소스 위치와 함께 컴파일을 거부한다. |
| 확인하지 못한 정수 오버플로, 범위 밖 접근, 잘못된 동적 숫자 변환, 실패한 `assert` 등 | hosted 실행 중 오류로 종료한다. 이 경로에서 일반 반환처럼 RAII 정리가 실행된다고 가정할 수 없다. |
| `Result.Err(error)` | `match`로 복구하거나 `try`로 실패를 반환한다. |
| 가져온 C++ 함수의 예외가 생성된 브리지까지 도달 | 브리지가 진단 후 프로세스를 중단한다. 예외가 Taipan 프레임을 통과하지 않는다. |

`try/except/finally` 블록, `raise`와 예외 기반 스택 풀기는 구현하지 않았다.
`try`는 위 표의 실행 중 오류나 외부 예외를 잡지 않는다. `match`의 누락된 분기 검사와
반환값의 사용 여부 검사는 별개다.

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

<a id="objects"></a>

# 5. 데이터와 객체 · `struct`

**구현** · 객체는 이름을 가진 구체 타입의 값이다. `struct`는 필드와 메서드를 함께
정의한다. 런타임에 임의의 필드를 추가할 수 없다. `class`나 구현 상속을 두지 않는다.
필드 순서에 맞춘 `Point(1, 2)`와 이름을 지정한 `Point(y=2, x=1)`을 지원한다.

```taipan
proto Measured:
    def value(self) -> i64

@follows(Measured)
struct Counter:
    count: i64

    def value(self) -> i64:
        return self.count

    def advance(self) -> None:
        self.count = self.count + 1

def main() -> None:
    current: auto = Counter(count=3)
    saved: auto = current
    current.advance()
    print(saved.value())    # 3
    print(current.value())  # 4
```

`self`가 있는 메서드는 인스턴스를 받는다. `self`가 없는 연관 함수는 타입으로 호출한다.
컴파일러는 `self`나 필드를 변경하는 메서드를 추론하고 변경된 값을 호출한 곳에 반영한다.
`saved`는 변경 전 값을 보존한다. 수신자의 변경과 인자의 변경이 겹쳐 갱신을 잃을 수 있으면 진단한다.

일반 구조체와 제네릭 구조체 모두 `str`·`Buffer`·`Vec`·`@resource` 필드와 이를 담은 중첩 구조체를
가질 수 있다. 필드의 핸들을 새 값으로 교체하는 것과 그 핸들이 가리키는 저장소에 쓰는 것은
다르다. 후자에는 12절의 공유 접근 검사를 적용한다. 일반 `struct`의 표현이 외부 C 구조체와
동일하다고 가정할 수 없다.

<a id="closures"></a>

## 5.1 함수 값, 람다와 클로저

Python식 `lambda 매개변수: 표현식`을 직접 호출하거나 함수 안의 새 `auto` 이름에
연결한다. 매개변수가 없으면 `lambda: 42`처럼 쓴다.

```taipan
def main() -> None:
    square: auto = lambda x: x * x
    add: auto = lambda x, y: x + y
    print(square(6))
    print(add(2, 3))
    print((lambda text: text.upper())("taipan"))
```

외부 지역 변수는 자동으로 읽기 캡처한다. 지역 이름에 연결된 람다는 선언 시점,
즉시 호출하는 람다는 호출 인자를 평가하기 전의 논리적 값을 보존한다.

```taipan
def main() -> None:
    offset: auto = 3
    shifted: auto = lambda x: x + offset
    offset = 10
    print(shifted(4))  # 7
```

람다의 자유 변수는 람다를 만드는 순간의 바인딩을 읽는다. 위 예제에서 이후에
`offset`을 바꿔도 캡처한 값은 3이다. 호출마다 달라져야 하는 값은 매개변수로 넘긴다.
컴파일러는 캡처를 내부 바인딩과 함수 인자로 변환한다. 별도의 힙 환경이나 숨은 참조
카운팅을 사용하지 않는다. 호출 인자로 본문과 결과 타입을 추론하고 일반 함수 호출로
내린다. 본문에서 수행하는 문자열 연산 등에는 통상적인 비용이 든다.

- 수, 문자, 문자열, 배열, 지원되는 구조체와 열거형을 캡처할 수 있다. `Buffer`와
  `Vec`는 읽기 전용으로 빌린다. 마지막 사용까지 저장소가 살아 있어야 한다.
  캡처를 통한 직접 변경, 변경하는 함수 호출과 가변 저장소를 빌린 채 반환하는 동작을 거부한다.
- 포인터, 슬라이스, `@resource`, 실행기·작업 핸들과 다른 람다의 캡처는 미지원이다.
  람다는 위치 인자만 받는다. 재대입, 반환, 다른 함수나 `Task`로의 전달, 중첩 람다와
  제네릭 선언 내부의 람다도 지원하지 않는다.

---

# 6. 동작 계약 · `proto`

**구현** · `proto`에는 5절의 `Measured`처럼 본문과 콜론 없이 메서드 또는
연관 함수의 시그니처를 쓴다. 필드의 존재나 물리적인 배치를 요구하지 않는다.
`Self`는 구현하는 구체 타입을 가리킨다. `proto`는 제네릭 제약으로 쓸 수 있지만
직접 인스턴스화할 수 없다. 기본 호출 대상은 컴파일 시 결정한다.

**검토** · 속성 요구사항, 연관 타입·상수, 기본 메서드 구현과 런타임 동적 디스패치는
현재 지원 범위 밖이다. 이들의 표기나 ABI는 정하지 않았다.

---

# 7. 프로토콜 준수 · `@follows`

**구현** · 구조체 선언에 `@follows(Measured)`를 붙인다. 여러 계약은 `@follows(P, Q)`,
제네릭 계약은 `@follows(Addable[Point])`처럼 쓴다. 준수 선언의 인자는 소괄호,
타입 인자는 대괄호로 감싼다.

컴파일러는 이름, 수신자 유무, 매개변수와 반환 타입을 검사한다. 매개변수 이름은 달라도 된다.
추가 메서드는 허용하고 누락·불일치·중복 준수는 진단한다. 구현이나 데이터를 복사하지 않는다.
준수 관계는 구체 타입과 프로토콜 사이의 별도 의미 정보로 기록한다.

## 7.1 프로토콜 간 요구사항

**검토** · 예를 들어 순서 비교 계약에서 동등성 비교 계약까지 요구하는 기능이다.
현재 `proto` 선언에 `@follows`를 붙이면 진단한다. 구체 구조체가 두 계약을 직접 선언할 수 있다.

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

제네릭은 타입과 값 인자를 받으며 기존 소유·복사 규칙을 따른다. 기본 읽기
binding, 실제 변경의 추론, 이전 논리적 값 보존과 충돌 검사를 동일하게 적용한다.
예를 들어 `identity[str]`과 `Pair[str]`은 일반 문자열과 같은 공유·해제 규칙을 따른다.
구체 타입이 해당 컨테이너의 원소·필드 제약을 어기면 인스턴스화 시 진단한다.
새로운 Copy/NonCopy proto나 GC·RC fallback을 요구하지 않는다.

실제 사용한 구체 인스턴스만 재사용 가능한 코드로 생성한다. 런타임 boxing이나
dynamic dispatch를 도입하지 않는다. 메서드는 소유 구조체의 타입 매개변수를 사용한다.
메서드 자체의 추가 타입 매개변수, associated type/constant, 타입 기본값,
가변 인자·부분 특수화는 아직 지원하지 않는다.
제네릭 테스트는 concrete `@test` wrapper에서 호출한다.

---

## 8.2 값 매개변수

함수, 구조체, 열거형과 프로토콜의 매개변수 목록에 `comptime N: i64`처럼 값의
타입을 명시한다. 정수(`isize`·`usize` 포함), `bool`, `char`를 지원한다.
`T: Proto`는 기존대로 타입 매개변수의 제약을 나타낸다.

```python
struct Vector[T, comptime N: i64]:
    data: Array[T, N]

def width[T, comptime N: i64](xs: Array[T, N]) -> i64:
    return N

def main() -> None:
    v: Vector[i32, 4] = Vector([1, 2, 3, 4])
    print(width(v.data))
    print(width[i32, 2 + 2](v.data))
```

두 호출 모두 `width[i32,4]`를 사용한다. 구체화 키에는 식의 평가 결과가 들어간다.
`Vector[i32, 3]`과 `Vector[i32, 4]`는 서로 다른 타입이다. 값 매개변수는 읽기 전용이고
추가 런타임 필드나 인자를 차지하지 않는다.

- 인자 또는 기대 결과 타입의 `Array[T, N]`에서 `N`을 직접 추론한다. 두 위치에서
  서로 다른 길이를 요구하면 호출을 거부한다.
- `Array[T, N + 1]`은 다른 위치나 명시적 인자로 `N`을 확정한 뒤 길이를 검사한다.
  식을 역산하지 않는다. 명시할 때는 모든 제네릭 인자를 순서대로 전달한다.
- 길이 0은 유효하다. 원소 타입과 길이가 정해지면 기존 배열의 원소 제약, 인덱스
  검사와 수명 규칙을 그대로 적용한다.

---

# 9. `comptime`

`comptime`은 평가 시점을 지정한다. 모듈 또는 함수에서 값을 선언하거나 블록을
실행한다. 일반 `def`의 호출은 컴파일 시점과 실행 시점에 모두 사용할 수 있다.

```python
def square(n: i64) -> i64:
    return n * n

comptime Width: auto = square(2)

def main() -> None:
    comptime:
        assert(Width == 4)
    values: Array[i32, Width] = [10, 20, 30, 40]
    print(values[-1])
```

`Width`는 타입이 `i64`인 불변 값이다. `auto` 대신 구체 타입을 적을 수도 있다.
컴파일러는 선언과 블록을 평가하고 런타임에 필요한 결과만 타입이 지정된 값으로
남긴다. 일반 함수 자체는 런타임에 별도로 호출할 수 있다. 모듈 상수는 의존 모듈부터
선언 순서로 계산한다. 블록 내부의 일반 지역 변수는 변경할 수 있고 블록을 벗어나지
않는다. 런타임 변수로부터 값을 가져오거나 바깥으로 제어를 넘길 수 없다.

제네릭 본문의 블록은 구체화할 때 실행한다. 예를 들어 `comptime:` 안의
`assert(N > 0)`은 길이 0인 인스턴스를 컴파일 시점에 거부한다. 일반 `if`의 두
분기는 계속 기존 타입 검사를 받는다. 별도 `comptime def`와 `comptime if` 문법은 없다.

**Stage 0의 범위**

- 정수, `f32`·`f64`, 논리값, 유니코드 문자, 문자열, 고정 길이 배열과 값 구조체를
  평가한다. 정수의 오버플로, `//`·`%`, 비트 연산과 인덱스 검사는 기존 규칙을 따른다.
  정수끼리의 `/`는 `f64`다. 실수는 각 연산에서 해당 정밀도로 반올림하며 IEEE 754의
  부호 있는 0, 무한대와 NaN 비교를 따른다. 문맥 없는 실수 리터럴은 `f64`다.
- 문자열은 NUL을 보존한다. 연결·반복·비교, 유니코드 스칼라 기준 길이·인덱스·슬라이스,
  검색·계수·치환, `strip` 계열, 대소문자 변환과 문자 분류를 지원한다. ICU가 없는
  독립 프런트엔드에서는 대소문자 변환, 기본 공백 판정과 `isascii` 이외의 유니코드
  분류가 필요한 호출에 진단을 낸다.
- 지역 대입, 필드·원소 변경, `if`, `while`, `for`와 `range`·배열 순회, 반복문의
  `break`·`continue`·`else`, 일반 함수의 직접 호출과 재귀를 지원한다.
- 구조체의 인스턴스 메서드와 연관 함수를 호출할 수 있다. `self`를 변경하면 호출한
  일반 지역 변수·매개변수 또는 그 필드가 갱신된다. 이전에 저장한 값은 보존된다.
  상수나 임시 값의 변경과 인자 계산 중 같은 수신자의 중첩 변경은 진단한다.
- 제네릭 함수의 타입과 값 인자를 추론하거나 명시할 수 있다. 예를 들어
  `def measure[T: Measured](x: T) -> f64`를 컴파일 시점에만 호출해도 구체 타입의
  `@follows(Measured)`와 요구 메서드 시그니처를 검사한다. 문자열과 실수는
  함수 인자와 결과, 타입 인자에 쓸 수 있다. 제네릭의 값 매개변수는 정수·`bool`·`char`로 한정한다.
- `assert`, `len`, `abs`·`min`·`max`·`sum`·`all`·`any`, 수치 변환, `int`·`float` 문자열 파싱,
  `bool`·`str`·`char`·`ord`·`chr`, `core.mem`의 `size_of[T]()`·`align_of[T]()`를
  지원한다. 레이아웃 질의에는 기존 대상 ABI와 순수 데이터 제약을 적용한다.
- 일반·제네릭 `enum`의 인자 없는 원소와 데이터를 담은 원소를 생성할 수 있다.
  `match`는 `enum`, `Result`, `Optional`, `bool`, `None`을 한 번 평가하고 모든 패턴의
  소속·인자 수·중복·도달 가능성·완전성을 검사한다. 일치하는 분기의 본문만 실행하며
  패턴으로 꺼낸 이름은 해당 분기에서만 유효하다. `case None` 다음의 이름 패턴은
  `Optional`의 내부 값을 받는다. 표준 `Result`를 반환하는 일반 함수에서는 `try`로 오류를 전파할 수 있다.
- `split`·`rsplit`·`splitlines`의 결과는 `Vec[str]`이다. `join`은 이 벡터와
  `Slice[str]`을 받는다. 명명 인자, 음수 인덱스, 역순 슬라이스, 길이와 순회를 지원한다.
  구분자를 생략하거나 `None`으로 지정하는 공백 분할에는 ICU가 필요하다.
- `Buffer(n)`은 0으로 채운 n바이트를 생성한다. `read`, `write`, `length`, `len`,
  `bool`을 지원하며 음수 크기, 범위 밖 인덱스, 255를 넘는 바이트는 컴파일 오류다.
  `from alloc import Box`로 가져온 `Box[T](value)`는 `*box`로 읽고 `*box = value`로 갱신한다.
  같은 저장소의 별칭은 읽기 전용이다.
- `Storage[T]`의 생성·용량 변경·초기화·꺼내기·해제와 이를 필드로 갖는 구조체를 평가한다.
  초기화한 길이보다 작게 줄이거나, 빈 저장소에서 꺼내거나, 남는 칸 없이 초기화하면 진단한다.
  일반 함수에 지역 변수나 필드를 넘기면 원래 저장소에 대한 제자리 변경이 호출자에게 반영된다.
  인자 이름을 새 값에 연결해도 호출자의 이름은 유지된다. 한 호출에서 같은 저장소를 여러
  인자로 넘기거나 임시 값을 넘기면 읽기만 허용한다. 제자리 변경 후 같은 매개변수의
  저장소를 교체하는 경우에는 아직 컴파일 시간 평가를 지원하지 않는다.
- 컴파일 시간의 `Vec[T]()`는 실행 코드의 원소 제약과 컴파일 시점 값의 제약을 함께 적용한다.
  수, `bool`, `char`, `str`, 값 구조체와 고정 배열, `Buffer`, `Box[T]`, 다른 벡터를 지원한다. `append`, `pop`, 인덱스 읽기와 대입,
  슬라이싱, 순회를 지원한다. `sum(xs, start=…)`, `min`, `max`, `all`, `any`는
  배열·벡터·슬라이스에 같은 원소 타입 규칙을 적용한다.
- `rows[i].append(x)`와 `rows[i][j] = x`는 저장된 행을 바꾼다. 행 전체를 꺼내거나
  다른 벡터에 저장하면 독립된 값이 된다. `rows[i][:]`는 바깥 벡터를 빌리는 읽기 전용 뷰다.
  순회 중인 저장소의 변경, 읽기 전용 별칭을 통한 변경,
  원본 변경 전의 별칭이나 슬라이스를 다시 읽는 동작은 진단한다.
- 컴파일 중에만 쓰는 저장소는 평가기가 보관한다. `Buffer`, `Box`, `Vec`, `Storage`와
  이를 포함한 구조체 상수를 런타임에서 읽으면 읽는 지점마다 새 저장소를 만든다.
  시퀀스는 용량과 초기화된 원소를 보존하며 기존 자동 해제
  규칙을 적용한다. `Buffer`는 NUL과 유효한 UTF-8이 아닌 바이트도 그대로 보존한다.
- 평가 중에는 FFI, `unsafe`, 외부 입출력, 시간·난수, 잠금, Task와 수동 메모리 할당을
  실행할 수 없다. 원시 포인터와 외부 자원은 컴파일 시점 값으로 사용할 수 없다.
- 평가에 실패하면 진단을 낸다. 런타임으로 미루지 않는다. 현재 평가기 하나당
  연산과 값 복사 등에 합계 1,000,000 단위, 중첩 표현식 256단계의 한도를 둔다.
  이 수치는 Stage 0의 빌드 자원 제한이다.

[배열과 값 제네릭 예제](../examples/comptime.tp) · [문자열·실수와 프로토콜 메서드 예제](../examples/comptime-values.tp) · [문자열 분할과 열거형 매칭 예제](../examples/comptime-match.tp) · [중첩 벡터로 파스칼 삼각형 만들기](../examples/comptime-vec.tp) · [Buffer와 Box를 담은 벡터](../examples/comptime-storage.tp)

---

<a id="builtins"></a>

## 9.1 내장 함수와 매크로

**구현** · 아래 호출에는 import가 필요 없다. 이름과 인자의 정적 타입을 검사한다.
같은 이름을 가진 사용자 함수나 구조체가 있으면 기존 이름 해석 규칙이 우선한다.

| 호출 | 인자와 결과 |
| --- | --- |
| `print(x)`, `Print(x)` | 정수·실수·`bool`·`char`·`str`·`None` 중 하나를 출력한다. 반환값은 없다. |
| `assert(condition)` | `bool`을 받아 거짓이면 실행을 실패로 끝낸다. |
| `range(...)` | `for` 전용이다. 3.1절의 한두 개 또는 세 개의 정수 인자를 받는다. |
| `len(x)` | `str`의 스칼라 수, `Array`·`Slice`·`Vec`의 원소 수, `Buffer`의 바이트 수를 `i64`로 반환한다. |
| `abs(x)` | 같은 수 타입의 절댓값이다. 부호 있는 정수 최솟값에는 오버플로가 발생한다. |
| `min`, `max` | 동일 타입의 수 또는 문자 두 개 이상, 혹은 해당 원소의 배열·슬라이스·벡터 하나를 받는다. 빈 입력 시퀀스는 오류다. |
| `sum(xs, start=…)` | 수 배열·슬라이스·벡터를 순서대로 더한다. 원소 타입을 유지한다. 시작값을 생략하면 0이다. |
| `all(xs)`, `any(xs)` | 수·문자·논리값 배열·슬라이스·벡터를 검사한다. 빈 입력에서는 각각 `True`, `False`다. |
| `bool(x)` | 수·논리값·문자·`None`·문자열·배열·슬라이스·벡터·버퍼를 명시적으로 판정한다. `bool()`은 `False`다. |
| `int(x)`, `int(text, base=…)` | `i64`로 변환한다. 문자열의 기본 진법은 10, 지정 가능한 값은 2–36과 접두사 판별용 0이다. |
| `float(x)` | 수·논리값·십진 문자열 등을 `f64`로 변환한다. `int()`와 `float()`은 각 타입의 0이다. |
| `i8(x)` … `u64(x)`, `isize(x)`, `usize(x)`, `f32(x)`, `f64(x)` | 4절의 명시적 수치 변환이다. |
| `char(x)` | 스칼라 값이나 한 글자 문자열에서 문자를 만든다. |
| `str()`, `str(x)` | 빈 문자열 또는 수·논리값·문자·문자열·`None`을 나타내는 문자열이다. |
| `bin(n)`, `oct(n)`, `hex(n)` | 정수를 각각 `0b`, `0o`, `0x` 접두사가 있는 소문자 문자열로 만든다. `hex(-42)`는 `"-0x2a"`다. |
| `ord(x)`, `chr(n)` | 문자 또는 한 스칼라 문자열에서 `i64`를 얻고, 정수에서 한 스칼라 문자열을 만든다. |
| `Buffer(n)` | 0으로 채운 바이트 저장소를 만든다. |

`int("ff", base=16)`은 255, `float("1_000.5")`는 1000.5다. 잘못된 입력을 정적으로 확인하면
컴파일 시 진단하고 동적 입력이면 실행 중 오류가 된다. `int`는 임의 정밀도 정수가 아니다.
실수의 `str` 변환은 `print`와 같은 유효 자릿수(`f32` 최대 9자리, `f64` 최대 17자리)를
사용한다. 정수처럼 표시될 수도 있다. 예를 들어 `str(2.0)`은 `"2"`, `str(-0.0)`은 `"-0"`이다.
`str()`, `str(None)`, 논리값 변환은 고정 문자열을 사용한다. `str(s)`에서 s가 문자열이면
기존 값을 그대로 사용한다. 벡터 집계는 원소를 복사하지 않고 벡터를 읽는다.

일반 iterable, 가변 인자 출력, `key=` 콜백, 사용자 정의 변환 훅은 아직 제공하지 않는다.

**방향** · 타입 검사나 컴파일러의 직접 지원이 필요한 연산을 내장 기능으로 두고
일반 함수로 표현할 수 있는 기능은 표준 라이브러리에 두는 기준을 검토한다.
Taipan 소스에서 사용자 매크로를 정의하거나 토큰을 치환하는 기능은 없다.
C 헤더의 일부 정수 리터럴 매크로를 상수로 가져오는 기능은 17절의 FFI에 속한다.

---

<a id="math"></a>

## 9.2 수학 표준 모듈

**구현** · `import std.math as math` 또는 `from std.math import sqrt`로 가져온다.
상수는 `pi`, `tau`, `e`, `inf`, `nan`이다. 실수 리터럴과 마찬가지로 별도 문맥이 없으면
`f64`이며 `f32` 문맥에서는 해당 정밀도를 사용한다.

```taipan
import std.math as math
from std.math import hypot

def main() -> None:
    radius: auto = hypot(3, 4)
    print(math.pi * radius * radius)
    print(math.floor(-2.5))       # -3
    print(math.isnan(math.sqrt(-1.0)))  # True
```

| 함수 | 결과 |
| --- | --- |
| `sqrt(x)`, `cbrt(x)`, `pow(x, y)`, `hypot(x, y)` | 제곱근, 세제곱근, 거듭제곱, 두 좌표의 유클리드 거리 |
| `exp(x)`, `expm1(x)`, `log(x)`, `log(x, base)`, `log2(x)`, `log10(x)`, `log1p(x)` | 지수와 로그. `log`의 기본 밑은 e이며 `log1p(x)`는 1+x의 자연로그다. |
| `sin(x)`, `cos(x)`, `tan(x)`, `asin(x)`, `acos(x)`, `atan(x)`, `atan2(y, x)` | 삼각함수와 역삼각함수. 각도 단위는 라디안이다. |
| `exp2(x)`, `nextafter(x, y)` | 2의 x제곱과 x에서 y 쪽으로 한 단계 이동한 표현 가능한 값 |
| `sinh(x)`, `cosh(x)`, `tanh(x)`, `asinh(x)`, `acosh(x)`, `atanh(x)` | 쌍곡함수와 역쌍곡함수 |
| `erf(x)`, `erfc(x)` | 오차 함수와 여오차 함수 |
| `degrees(x)`, `radians(x)` | 라디안을 도로, 도를 라디안으로 바꾼다. |
| `fabs(x)`, `copysign(x, y)` | 절댓값, y의 부호를 적용한 x의 크기 |
| `fmod(x, y)`, `remainder(x, y)` | 몫을 0 방향으로 자르거나 가장 가까운 정수로 반올림해 구한 나머지. 후자는 동점일 때 짝수 몫을 택한다. |
| `floor(x)`, `ceil(x)`, `trunc(x)` | 각각 내림, 올림, 0 방향 버림 후 `i64` |
| `isfinite(x)`, `isinf(x)`, `isnan(x)` | 유한수, 무한대, NaN 여부를 `bool`로 반환한다. |
| `isclose(a, b, rel_tol=1e-9, abs_tol=0.0)` | 두 값이 상대 또는 절대 허용 오차 이내인지 `bool`로 반환한다. |

- `isclose`의 허용 오차는 이름으로만 지정하며 음수는 오류다. 유한한 값에서는
  `abs(a - b)`가 `abs_tol` 또는 `rel_tol * max(abs(a), abs(b))` 이하면 참이다.
  NaN과의 비교는 항상 거짓이며, 무한대는 같은 부호의 무한대와만 일치한다.
- 정수와 `f32`·`f64`를 위치 인자로 받는다. 마지막 세 행을 제외한 결과는 `f64`다.
  대부분의 연산은 `f64`로 변환하므로 큰 정수의 하위 비트가 반올림될 수 있다.
  `floor`·`ceil`·`trunc`에 정수를 넘기면 정수 상태에서 범위를 검사해 정밀도를 보존한다.
- 실수 연산은 기존 IEEE 754 규칙을 따른다. `sqrt(-1.0)`은 NaN, `log(0.0)`은 음의 무한대다.
  `log(x, base)`는 `log(x) / log(base)`로 계산한다. 정수 결과로 변환할 때 비유한 값과
  `i64` 범위 초과는 오류다. 수학 함수 호출 자체는 힙을 할당하지 않는다.
- 호스트 ELF에서는 필요한 수학 연산에 시스템 `libm`을 사용한다. 일반 목적 파일을 직접
  링크할 때는 필요에 따라 `-lm`을 붙인다. 크로스 타깃은 그 타깃의 제공 범위를 검사한다.
  예를 들어 `sqrt`는 LLVM으로 내릴 수 있고 현재의 크로스 런타임에는 `sin`이 없다.

---

<a id="statistics"></a>

## 9.3 통계 표준 모듈

**구현** · `std.statistics`는 정수 또는 실수 원소를 가진 `Array`, `Slice`, `Vec` 하나를
받아 `f64`를 돌려준다. 슬라이스의 방향과 간격을 보존하고 원래 시퀀스를 수정하지 않는다.

```taipan
import std.statistics as stats
from std.math import isclose

def main() -> None:
    xs: Array[i32, 4] = [1, 2, 3, 4]
    print(stats.mean(xs))             # 2.5
    print(stats.median(xs[::-1]))     # 2.5
    print(stats.pvariance(xs))        # 1.25
    assert(isclose(stats.variance(xs), 5.0 / 3.0))
```

| 호출 | 의미 | 최소 원소 수 |
| --- | --- | --- |
| `mean(xs)` | 산술평균 | 1 |
| `median(xs)` | 정렬 순서의 가운데 값. 짝수 개면 가운데 두 값의 평균 | 1 |
| `pvariance(xs)`, `pstdev(xs)` | 모집단 분산과 표준편차. 편차 제곱의 합을 n으로 나눈다. | 1 |
| `variance(xs)`, `stdev(xs)` | 표본 분산과 표준편차. 편차 제곱의 합을 n−1로 나눈다. | 2 |

원소 수 부족이 정적으로 확인되면 컴파일할 때 진단한다. 실행 중에야 길이를 알 수 있으면
호출 지점에서 오류로 종료한다. NaN이 있으면 결과도 NaN이다. 무한대가 포함된
분산·표준편차는 NaN이며 평균·중앙값의 실수 연산에는 IEEE 754 규칙을 적용한다.

호스트 런타임은 평균에 보정 합산을 사용한다. 분산은 첫 원소를 기준으로 좌표를 옮겨
평균을 구한 뒤 편차 제곱을 더한다. 중간 계산의 정밀도는 호스트의 `long double`을 따른다.
`median`은 임시 배열을 정렬하고 반환 전에 해제하므로 `@no_alloc`에서 호출할 수 없다.
나머지 다섯 함수는 입력이 이미 준비되어 있으면 추가 힙 할당 없이 동작한다.
현재 통계 모듈의 실행에는 호스트 제공자가 필요하다.

<a id="hosted"></a>

## 9.4 입출력, 파일과 경로

**구현** · 호스트에서 제공하는 표준 모듈이다. `import std.fs as fs`와
`from std.fs import read_text`처럼 가져온다. 여러 단어로 된 새 이름은
`read_text`나 `is_file`처럼 밑줄로 구분한다. 기존 문자열 메서드인
`islower()`, `isalpha()`의 표기는 유지한다.

`std.io`와 `std.fs`의 실패 가능한 작업은 `Result[T, i32]`를 반환한다.
성공하면 `Result.Ok(value)`, 실패하면 `Result.Err(code)`이고 `code`는 호스트의
오류 번호다. 아래 표의 성공 값이 `None`인 경우도 `try`로 오류를 전달할 수 있다.

```taipan
import std.io as io
import std.fs as fs
from std.path import join

def show(folder: str, name: str) -> Result[None, i32]:
    text: auto = try fs.read_text(join(folder, name))
    try io.write(text)
    return io.flush()
```

| 호출 | 성공 값 | 동작 |
|---|---|---|
| `io.read_line()` | `str` | 표준 입력에서 한 줄을 읽는다. 줄바꿈을 보존해 빈 줄 `"\n"`과 입력 끝 `""`을 구별한다. |
| `io.read_all()` | `str` | 표준 입력의 남은 내용을 끝까지 읽는다. |
| `io.write(text)`, `io.write_line(text)` | `None` | 표준 출력에 쓴다. `write_line`은 끝에 LF 하나를 추가한다. |
| `io.write_error(text)`, `io.flush()` | `None` | 각각 표준 오류에 그대로 쓰거나 표준 출력의 버퍼를 비운다. |
| `fs.current_dir()`, `fs.read_text(path)` | `str` | 현재 작업 디렉터리 또는 파일 전체를 읽는다. |
| `fs.write_text(path, text)`, `fs.append_text(path, text)` | `None` | 파일을 덮어쓰거나 끝에 덧붙인다. 파일이 없으면 생성한다. |
| `fs.read_bytes(path)` | `Buffer` | UTF-8 검사 없이 모든 바이트를 읽는다. 빈 파일은 길이가 0이다. |
| `fs.write_bytes(path, data)`, `fs.append_bytes(path, data)` | `None` | `Buffer` 전체를 덮어쓰거나 끝에 덧붙인다. |
| `fs.file_size(path)` | `i64` | 바이트 단위 크기를 얻는다. |
| `fs.make_dir(path)`, `fs.remove_dir(path)` | `None` | 디렉터리 한 단계만 생성하거나 빈 디렉터리를 삭제한다. |
| `fs.rename(src, dst)`, `fs.remove_file(path)` | `None` | POSIX 규칙에 따라 경로를 변경하거나 파일을 삭제한다. |

`fs.exists(path)`, `fs.is_file(path)`, `fs.is_dir(path)`는 `bool`을 직접 반환한다.
심볼릭 링크를 따라가며 조회에 실패하면 `False`다. 텍스트는 UTF-8이고 데이터 안의
NUL은 보존한다. 잘못된 UTF-8을 읽으면 `EILSEQ`, 파일 시스템 경로에 NUL을 넣으면
`EINVAL`로 실패한다. 입출력은 동기식이므로 `local` 실행기에서도 호출 스레드가
대기할 수 있다. 쓰기가 실패하면 일부 데이터가 이미 기록되었을 수 있다.

`std.path`는 파일 시스템에 접근하지 않고 POSIX 경로 문자열만 다룬다.

- `join(first, second, ...)`은 두 개 이상의 경로를 연결한다. 중간에 절대 경로가 나오면
  그 앞의 경로는 버린다. `is_absolute(path)`는 첫 글자가 `/`인지 검사한다.
- `base_name(path)`과 `dir_name(path)`은 마지막 구성 요소와 그 앞의 디렉터리를 반환한다.
  `base_name("src/")`는 빈 문자열이다.
- `stem(path)`과 `extension(path)`은 마지막 이름에서 확장자를 분리한다.
  `"a/b.tar.gz"`에서는 `"b.tar"`와 `".gz"`가 나온다. `".env"`의 확장자는 비어 있다.
- `normalize(path)`는 중복 구분자와 `.`, `..`를 정리한다. 빈 경로는 `"."`로 바꾼다.
  심볼릭 링크는 해석하지 않는다.

## 9.5 난수와 시간

**구현** · `std.random`은 OS 스레드마다 SplitMix64 상태 하나를 두고 첫 사용 시
자동으로 초기화한다. 같은 스레드의 Task들은 이 상태를 공유한다. 암호 용도로 쓸 수 없다.

| 호출 | 반환형 | 동작 |
|---|---|---|
| `seed(n)` | `None` | 현재 스레드의 수열을 다시 시작한다. 같은 시드와 호출 순서로 재현할 수 있다. |
| `random()` | `f64` | 0 이상 1 미만의 균등 난수 |
| `uniform(a, b)` | `f64` | 두 수 사이에서 실수 하나를 뽑는다. 반올림으로 끝점이 나올 수 있다. |
| `randint(a, b)` | `i64` | 양 끝을 모두 포함해 정수 하나를 뽑는다. |
| `randrange(stop)`, `randrange(start, stop[, step])` | `i64` | `range`와 같은 수열에서 정수 하나를 뽑는다. 끝값은 제외하며 음수 간격도 허용한다. |

정수 인자는 `i64` 범위에서 받는다. 빈 범위와 0인 간격은 상수로 판별 가능하면
컴파일할 때 진단하고, 그 외에는 실행 중 호출 지점에서 오류로 종료한다.

`std.time`의 시계는 기본적으로 초 단위 `f64`를 반환한다.
`time_ns()`, `monotonic_ns()`, `perf_counter_ns()`, `process_time_ns()`는
같은 시각을 나노초 단위 `i64`로 표현한다.

- `time()`은 Unix 기준 시각이다. 시스템 시계 조정의 영향을 받는다.
- `monotonic()`과 `perf_counter()`는 경과 시간 측정용 단조 시계를 사용한다.
- `process_time()`은 프로세스가 소비한 CPU 시간이다.
- `sleep(seconds)`는 유한한 0 이상의 초를 받는다. 소수점 이하도 허용한다.
- `sleep_ms(delay)`는 0 이상의 `i64` 밀리초를 받는다.

두 함수 모두 `local` 실행기에서 대기 중 다른 Task에 실행 기회를 준다. 0이면 즉시 양보한다.
`libmemprove`는 대기 함수와 호출자의 중단 가능성을 추적해 `--explain-memory`에
`suspend=1`로 표시한다. 대기 자체는 힙 할당이 없어 `@no_alloc`에서도 쓸 수 있다.

다섯 모듈을 함께 사용하는 [실행 예제](../examples/stdlib.tp)는 파일을 생성하지 않고
임의의 파일 경로와 경과 시간을 출력한다.

---

# 10. 선언 속성 · attributes

**구현** · `@`는 선언의 의미와 제약을 지정한다. 함수 객체를 받아 대체하는
Python 데코레이터처럼 실행되지 않는다.

| 표기 | 대상과 효과 |
| --- | --- |
| `@follows(P)` | 구조체의 프로토콜 준수 검사 |
| `@test` | 인자가 없고 `None`을 반환하는 최상위 테스트 함수 |
| `@property` | 계약 없이 사용할 때는 입력을 자동 생성할 수 있는 매개변수를 하나 이상 받고 `None`을 반환하는 최상위 테스트 함수 |
| `@requires(condition)` | 허용 입력을 정하는 함수의 사전조건 |
| `@ensures(condition)` | 정상 반환 시 성립해야 하는 사후조건 |
| `@no_alloc` | 함수의 할당 가능성 검사 또는 외부 선언의 신뢰 계약 |
| `@extern("C")` | 본문이 없는 외부 C ABI 함수 선언 |
| `@resource(release)` | 외부 자원을 감싼 구조체의 해제 함수 지정 |
| `@reads(p)`, `@writes(p)`, `@read_write(p)`, `@noescape(p)` | 외부 함수의 인자별 접근·보존 계약 |

파서는 속성 문법을 읽고 의미 분석에서 지원 대상과 인자를 검사한다.
사용자 정의 속성의 구현 API와 최적화 힌트의 표기는 미확정이다.

---


# 11. 접근 계약

**구현** · 일반 함수에서는 본문과 호출 관계를 보고 읽기와 변경을 추론한다.
외부 함수처럼 본문을 볼 수 없는 경우에는 17절의 계약이 필요할 수 있다.

**검토** · 읽기, 일시적인 배타적 변경, 소유권 이전의 세 역할을 구분한다.
`let`·`inout`·`sink`는 논의에 쓰는 후보 이름이다. 이 표기를 선언부나 호출부에
요구할지, 추론만으로 충분할지는 정하지 않았다.

---

<a id="bindings"></a>

# 12. 대입과 변경

**구현** · 초기화하면 바인딩은 논리적 값을 가리킨다. 재대입 또는 변경이 있는
바인딩만 변경 가능하다고 추론한다. 초기 값이 같았다는 사실만으로 이후의 독립적인
재대입을 금지하지 않는다. 충돌은 **같은 저장소에서 살아 있는 접근**을 기준으로 검사한다.

```taipan
def main() -> None:
    a: auto = Buffer(1)
    a.write(0, 7)
    b: auto = a
    a = Buffer(1)
    a.write(0, 9)
    print(b.read(0))  # 7
    print(a.read(0))  # 9
```

`b: auto = a`는 바이트를 복제하지 않는다. `b`는 그때의 저장소를 읽는 참조다.
`a = Buffer(1)`을 지우면 `a.write(0, 9)`가 아직 `b`로 읽을 저장소를 바꾸므로
컴파일 오류가 된다. 마지막 읽기가 끝나고 다른 충돌이 없다면 원본을 변경할 수 있다.
읽기 참조를 통해 같은 저장소를 직접 변경할 수는 없다.
컴파일러는 참조가 살아 있는 동안 원래 값을 유지하며 GC·숨은 RC·암묵적 payload 복제로
제자리 변경의 충돌을 피하지 않는다.


첫 구현 타입은 바이트 저장소 `Buffer`다. `Buffer(size: i64)`는 음이 아닌
크기의 0으로 초기화된 저장소를 생성한다. `read(index: i64) -> u32`,
`write(index: i64, value: u32) -> None`, `length() -> i64`를 제공한다.
읽기 전용 `buffer[start:stop:step]`은 `Slice[u8]`을 만든다. 바이트 값은 0부터 255까지다. 범위 검사는 safe 접근에 포함되며 동적 오류는
진단 메시지와 프로세스 종료 코드 1로 종료한다. 이 API는 raw pointer나
사용자 호출 FFI 경계를 노출하지 않는다.

`libmemprove`는 함수 안에서 정수의 범위와 각 `Buffer`의 길이를 추적한다.
모든 도달 경로에서 인덱스가 유효하고 쓸 값이 바이트 범위에 있으면 LLVM이 바로
한 바이트를 읽거나 쓴다. 그 밖의 접근에는 런타임 검사를 유지한다. 쓰기 권한과
수명에 대한 검사는 별도로 수행한다.

```taipan
def main() -> None:
    data: auto = Buffer(4)
    for i in range(data.length()):
        data.write(i, 255)
    print(data.read(3))
```

위 예제는 `taipanc --explain-memory`에서 `Buffer bounds: proven=2; runtime checks=0`으로
표시된다. 숫자는 소스에서 생성한 TIR의 접근 지점 수다. 반복 횟수는 세지 않는다.

일반 함수 입력은 읽기 접근을 기본으로 하고, 입력 객체 변경은 컴파일러가
호출 관계에서 추론한다. 소유 반환값은 호출자에게 전달하며, 빌린 입력의
반환은 입력의 어느 자원 필드에서 유래하는지 컴파일러가 추론한다. 일반 구조체의
str·Buffer·외부 자원 필드와 중첩 구조체는 같은 binding 원칙으로 처리한다.
관리 자원 값의 반환과 변경된 receiver 사이의 공유도 추론한다. 구조체 안의
`Slice`는 매개변수의 어느 필드에서 유래했는지 추론한다. 외부 자원의 소유권 이전 계약은 미확정이다.

---

# 13. 수명과 반환값

**구현** · 함수가 새로 만든 자원을 반환하면 호출자가 이후의 정리를 맡는다.
입력에서 빌려 반환하면 어떤 인자와 필드가 결과를 지탱하는지 추론한다.
여러 경로에서 기원이 달라지면 가능한 기원을 함께 고려한다. 예를 들어
`Slice[T]`를 반환할 때는 뷰를 통해 읽을 수 있는 저장소가 호출 후에도 살아 있어야 한다.

## 13.1 표준 라이브러리와 사용자 타입의 메모리 계약

**구현** · [저장소 계약 예제](../examples/storage-contracts.tp)의 `List[T]`와 `Packet`은 일반 Taipan 구조체다.
컴파일러는 저장소 생성·읽기·쓰기와 원소 접근·삽입·꺼내기 연산을 기준으로
함수와 메서드의 접근 경로, 변경 경로, 결과와 변경된 수신자의 원본 경로를 추론한다.
다른 함수를 호출하면 해당 계약의 매개변수를 실제 인자의 필드 경로로 치환한다.
라이브러리 작성자가 타입 이름을 컴파일러에 등록하거나 수명을 적을 필요가 없다.

```taipan
struct Packet:
    data: Buffer
    scratch: Buffer

    def payload(self) -> Slice[u8]:
        return self.data[1:]
```

`packet.payload()`를 나중에 읽는 동안 `packet.scratch.write(...)`는 허용한다.
`packet.data.write(...)`는 뷰의 마지막 사용 뒤에 허용한다. 호출 시 임시 객체나
재대입 전의 인자가 원본이라면 현재 구현은 해당 인자 슬롯을 함수 정리 시점까지
유지할 수 있다. 따라서 같은 구조체의 다른 자원도 더 오래 남을 수 있다.
반복문이 그 슬롯을 다시 쓰는 시점에 이전 뷰가 필요하면 진단한다.

`taipanc 파일.tp --explain-memory=json`의 각 함수에서 `memory_contract`를 확인할 수 있다.
`accesses`와 `writes`는 접근·변경 가능한 입력 경로다. `outputs`는 결과나 수신자의 각 경로가
입력을 빌리는 뷰(`view`), 같은 자원(`alias`), 새로 생성한 값(`fresh`) 중 어디에서 왔는지 나타낸다.
매개변수와 필드 번호는 0부터 시작한다. 빈 경로는 값 자체를 뜻한다.
`payload`의 결과는 0번 인자 `self`의 `[0]` 필드 `data`를 빌린다.
계약이 여러 원본을 가리키면 모두 검사한다. 잠금 안에서만 유효한 뷰는 블록 밖으로 내보낼 수 없다.

입력 저장소에 대한 `storage_changes`에는 `reallocate`, `initialize`, `replace`, `take`,
`release` 중 발생할 수 있는 연산과 인자·필드 경로를 기록한다. 실행 순서와 횟수를 보증하는 목록은 아니다.
예를 들어 `std.vec`의 `append`는 같은 필드에 대해 재할당과 초기화가 모두 가능하다.
계약이 바뀌면 호출자의 이전 증명을 무효화한다. Lean의 `Containers.Storage`는 초기화 범위의
불변식, 초기화와 꺼내기에 따른 범위 변화, 반복 해제의 결과를 모델에서 증명한다.
실제 메모리 할당기와 LLVM 코드 생성의 정확성은 이 증명의 범위 밖이다.

**검토** · 추론으로 표현할 수 없는 사용자 정의 뷰에 대해 입력과 결과의 수명 관계를
명시할 방법을 검토한다. `let`이나 `from`을 조합한 수명 표기는 확정하지 않았다.

---

# 14. 재귀 타입과 간접 참조

**구현** · 자기 자신을 직접 또는 간접적으로 무한히 포함하는 값 레이아웃을 거부한다.
재귀 필드를 `Optional[Node]`로 감싸는 것만으로 저장 크기 문제가 해결되지 않는다.

[리스트와 트리 예제](../examples/ownership.tp)처럼 `Box`를 통해 재귀 경로를 끊으면
각 노드의 크기가 정해진다. `Optional[Box[Node]]`의 `None`은 리스트의 끝을 나타낸다.
하나의 자원을 두 자식이 동시에 소유할 수 없고 소유권 순환은 지원하지 않는다.

**검토** · 유한한 표현을 위해 컴파일러가 간접 참조를 선택하는 방안이 있다.
저장소의 위치, 순환 구조의 소유권, 할당 금지 함수에서의 처리와 해제 순서를 정해야 한다.
간접 참조가 곧 힙 할당을 의미하지는 않는다.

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

원시 포인터의 주소 취득·역참조·역참조 대입은 `unsafe:` 안에서만 허용한다. 포인터 매개변수 또는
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
정수 주소 cast·함수 포인터는 후속 범위다. `&*p`와 `(*p).field = ...`는 아직 지원하지 않으며, 구조체 전체를
`*p = replacement`로 쓰거나 local의 필드 주소를 직접 얻을 수 있다.

<a id="core-alloc"></a>

## 15.2 `core`와 `alloc`

**구현** · [실행 예제](../examples/allocation.tp)에서 두 종류의 저장소를 함께 사용한다.
`from core import ptr, mem`과 `import core.ptr as ptr`, `from core.mem import size_of` 등을 지원한다.

```taipan
from alloc import Box

def main() -> None:
    box: Box[i32] = Box[i32](42)
    previous: i32 = *box
    *box = 7
    print(previous)  # 42
    print(*box)      # 7
```

`Box[T](value)`는 힙에 값 하나를 소유한다. `*box`로 그 시점의 T 값을 읽고
관리 자원이 없는 T는 `*box = value`로 같은 저장소에 쓴다. 두 연산은 `unsafe:`나 추가 할당 없이 사용할 수 있다.
구조체의 필드를 읽을 때는 `(*box).field`로 쓴다.
`other: auto = box`는 같은 저장소에 대한 읽기 전용 바인딩이다. 이후 `other`가 읽힐 동안
`*box = ...`는 거부한다. `box = Box[i32](7)`처럼 새 객체를 대입하면
`other`는 기존 객체를 계속 읽을 수 있다. 컴파일러가 반환·재대입·스코프 종료에 맞춰
정리하며, 사용자가 직접 해제하거나 참조 횟수를 관리하지 않는다.

`Box[T]`에는 원시 데이터, 고정 배열, `Buffer`, 지원되는 `Vec`, 다른 `Box`와 이를 조합한
구조체·열거형·`Optional`을 담을 수 있다. 직접적인 `str`, 외부 자원, 포인터, 슬라이스,
잠금은 제외한다. T가 관리 자원을 포함하면 다음 규칙을 적용한다.

- 생성 시 마지막 사용이 확인된 자원만 옮긴다. 같은 자원을 두 필드에 넣을 수 없다.
- `*box`로 읽은 자원은 기본적으로 읽기 참조다. `box`를 새 객체로 바꿔도 기존 참조는
  이전 값을 읽는다. 내용물 전체를 바꾸려면 새 `Box`를 대입한다.
- 반환하거나 다른 `Box`에 넣어 원본보다 오래 살아야 한다면, 컴파일러가 지역 소유자와
  살아 있는 별칭을 확인한 뒤 내용물을 옮긴다. 빌린 매개변수에서는 꺼내 반환할 수 없다.
  한 바인딩이 경로에 따라 소유와 대여를 오가면 보수적으로 거부한다.

수동 할당과 `mem.copy`의 T는 정수·실수·`bool`·`char`와 이들로만 구성된 구조체·고정 배열이다.
`Box`를 필드로 갖는 구조체를 배열 원소로 쓸 수는 없다.

| 호출 | 결과와 계약 |
| --- | --- |
| `mem.size_of[T]()`, `mem.align_of[T]()` | 대상 ABI의 크기와 정렬을 바이트 단위 `usize`로 반환한다. 패딩을 반영하며 포인터 타입도 조회할 수 있다. |
| `ptr.null[T]()`, `ptr.is_null(p)` | 타입이 있는 널 포인터 `T*`를 만들거나 널인지 검사한다. |
| `ptr.equal(p, q)` | 같은 타입의 두 포인터 주소가 같으면 `True`다. |
| `ptr.offset(p, n)` | T 원소 단위로 n만큼 이동한 주소를 반환한다. 음수도 허용한다. |
| `mem.copy(dst, src, n)` | 같은 T의 원소 n개를 복사한다. 영역이 겹쳐도 된다. |
| `mem.fill(dst, byte, n)` | `u8*`에 바이트 n개를 채운다. |
| `alloc.allocate[T](n)` | 0으로 초기화한 T 원소 n개의 시작 주소를 반환한다. n을 생략하면 한 개다. |
| `alloc.deallocate(p)` | 수동 할당의 시작 주소를 해제한다. 널이면 아무 일도 하지 않는다. |

표의 두 레이아웃 조회를 제외한 호출은 모두 `unsafe:` 안에서만 허용한다.
`copy`·`fill`·`allocate`의 음수 길이나 크기 오버플로는 오류다. 할당 실패 시 실행을 종료한다.
길이 0인 할당도 해제해야 하며 역참조할 수 없다. `core`는 할당자를 요구하지 않는다.
`alloc`은 현재 호스트 런타임이 필요하다.

컴파일러는 `ptr.offset`과 함수 호출을 거친 지역 주소의 반환·수동 해제를 검사한다.
실제 할당 범위, 정렬, 역참조 가능 여부, 해제 후 접근 방지, 원래 시작 주소를
정확히 한 번 해제할 책임은 수동 메모리를 쓰는 호출자에게 있다.
`Box`의 주소는 이 API로 노출되지 않는다.

---

# 16. `@no_alloc`

**구현** · 이 속성이 있는 함수가 직접 또는 호출을 통해 할당할 수 있다고 판단되면
컴파일러가 진단한다. `unsafe:` 안에서도 제약이 유지된다. 외부 선언에 붙이면
바인딩 작성자가 보증하는 계약이다. `Box`·`Buffer`·`Storage`·실행기 생성과 `Storage.reallocate`, `alloc.allocate`, 수 또는 문자의 `str` 변환,
`bin`·`oct`·`hex`, `casefold`, `std.statistics.median`, 문자열에서 실수로의 변환은
할당 가능성이 있는 연산이다. `std.io`의 모든 호출과 파일 내용 읽기·쓰기, `fs.current_dir()`,
새 문자열을 만드는 `std.path` 함수도 이 제약을 받는다.

```taipan
@no_alloc
def twice(value: i64) -> i64:
    return value * 2

def main() -> None:
    print(twice(21))  # 42
```

이 검사는 할당에 관한 제약이다. 무한 대기나 정수 오버플로가 없다는 보장,
특정 시간 안에 처리를 마친다는 보장은 별도의 문제다.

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
Clang이 해석한 정수·실수·논리값·포인터와 반환값 없음의 표현을 사용한다.
C의 `char`는 Taipan의 32비트 `char`와 다르다. 헤더에서 정수 리터럴로 표현한
일부 객체형 매크로와 열거 상수는 가져올 수 있다. 함수형 매크로에는 어댑터가 필요하다.
C++은 오버로드되지 않은 자유 함수와 네임스페이스를 우선 지원한다. 이름 장식과
C++ 호출 규약은 Clang이 처리한다. 생성된 브리지의 예외 경계는 4.0.5절을 따른다.
구조체 값 ABI, C++ 생성자·멤버·템플릿·STL 값과 함수 포인터는 미지원이다.
가져온 `const char*` 매개변수에는 `unsafe:` 안에서 동적 `str`을 전달할 수 있다.
컴파일러가 UTF-8 데이터 뒤에 NUL을 붙인 임시 복사본을 만들고 호출 직후 해제한다.
동적 문자열에 NUL이 들어 있으면 호출 전에 실행 중 오류로 종료한다. 직접 전달한
문자열 리터럴은 기존처럼 정적 저장소를 쓰며 C에서는 첫 NUL까지만 보인다.
포인터를 보관하거나 인자 내부를 가리키는 주소를 돌려주는 함수에는 임시 변환을 사용하지 않는다.
쓰기 가능한 `char*`에는 이 변환을 제공하지 않는다.

자세한 헤더·링커 사용법은 [interop.md](interop.md)에 있다.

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

소유권과 수명은 컴파일러에서 검증한다. 인덱스나 정수 범위처럼 입력에 따라
달라지는 조건은 필요한 경우 런타임에 검사한다.

Freestanding target에서는 hosted runtime, libc 등을 거의 또는 완전히 제거할 수 있어야 한다.

`runtime/`과 `std/`는 별개다.

```text
runtime/
    compiler/platform support

std/
    user-facing standard library
```

---

<a id="tasks"></a>

## 18.1 작업, 실행기, 비동기

**구현** · `std.concurrent`에서 `Task`와 `Executor`를 가져온다.
`Task`에는 함수와 인자를 따로 전달하고 실행 방식과 스레드 수는 공유 실행기에서 정한다.
아래 두 작업은 첫 대기 전에 모두 제출된다. 어느 쪽이 먼저 끝나도 100, 400 순서로 출력한다.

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
`job.join()`은 해당 작업이 완료될 때까지 동기적으로 기다리고 함수의 스칼라
반환값을 돌려준다. 함수가 `None`을 반환하면 문장으로 호출한다.
같은 핸들은 실행 경로마다 한 번만 명시적으로 합류할 수 있다. 합류한 작업의
읽기 제약은 그 시점에 끝난다. 다른 작업이 읽는 값에는 해당 제약이 유지된다.
명시적으로 합류하지 않은 작업은 스코프를 나갈 때 기다리고 결과를 버린다.
스코프를 나가는 경로가 하나라도 이 대기에 의존하면 `taipanc`가 작업을 생성한 곳에
**경고**를 출력한다. 단독 `Task(...)` 문장도 해당한다. 20절에 판정 예시를 둔다.

| 실행기 | 실행 위치 | 인자 |
| --- | --- | --- |
| `Executor(mode="local")` | 제출한 스레드가 합류 시 작업을 실행하고 양보·타이머·I/O 대기에서 다른 작업으로 전환한다. | `workers`를 받지 않는다. |
| `Executor(mode="pool", workers=2)` | 고정된 수의 OS 스레드를 공유한다. | 양의 정수 `workers`가 필요하다. |
| `Executor(mode="thread")` | 작업마다 전용 OS 스레드를 만든다. | `workers`를 받지 않는다. |

작업 대상은 직접 지정한 일반 비제네릭 함수다. 핸들은 새 지역 `auto` 바인딩에 둔다.
다른 바인딩으로의 복사, 재대입, 매개변수 전달, 반환, 구조체 필드 저장은 지원하지 않는다.
`join()`에 인자를 넣을 수 없다. 관리 자원 반환과 변경 가능한 캡처도 지원하지 않는다.
worker 수는 실행기의 처리 용량이며 작업 개수나 함수의 자동 분할을 뜻하지 않는다.
현재 [hosted Executor/Task 구현](executors.md)은 일반 함수의 스칼라 인자와
`Buffer`, `Vec`, `str`, 이들로 구성한 중첩 구조체의 읽기 공유를 지원한다.
[잠금](#sync)은 작업에 전달해 같은 보호 대상에 접근할 수 있다.
자식이 읽을 수 있는 버퍼와 벡터는 합류 전까지 별칭을 통한 쓰기도 금지한다.
부모가 새 값으로 재대입하면 자식이 참조하는 이전 값은 합류까지 유지한다.
관리 자원 구조체의 벡터와 해당 벡터의 슬라이스도 작업에 전달할 수 있다.
`Slice` 필드의 원본은 모든 대여 작업이 합류할 때까지 변경할 수 없다.
`@resource`가 들어 있으면 `local`·`pool`·`thread` 모두 독점 대여한다.
자식은 읽기만 할 수 있고 부모와 다른 작업은 합류 전까지 별칭을 통한 읽기도 금지된다.
독점 대여는 Taipan이 추적하는 접근을 제한한다. 특정 스레드에서만 쓸 수 있는 외부 핸들은
바인딩 작성자가 실행기 선택에 주의해야 한다. 단독 `@resource` 핸들의 직접 캡처는 지원하지 않는다.
[슬라이싱·중첩 저장·작업 예제](../tests/native-nested-loans.tp)를 참고한다.
[플랫폼용 실행기 코어](task-executor.md)도 유지한다.

### 단일 스레드와 비동기 I/O

시간 대기는 `from std.time import sleep, sleep_ms`로 가져온다. 실행기가 없어도 쓸 수 있다.
`local` 작업 안에서는 해당 작업만 대기하고, 그 밖에서는 호출한 OS 스레드가 대기한다.
이전 `std.timer` 모듈과 `std.concurrent.sleep_ms`의 사용에는 `std.time`으로 옮기라는 진단을 낸다.

나머지 함수는 `std.concurrent`에서 가져온다. `local`은 합류 대기 중 현재 스레드에서
실행 가능한 작업을 처리한다. 작업이 양보하거나 I/O·타이머를 기다리면 실행 상태를
보관하고 다른 작업을 진행한다. 준비된 작업이 없으면 `poll`로 이벤트나 가장 가까운
타이머를 기다린다. 깨어난 작업은 중단한 호출 위치에서 계속한다.

| 호출 | 동작 |
| --- | --- |
| `yield_now()` | 다른 작업에 실행 기회를 넘긴다. |
| `sleep(seconds)` | 소수점 이하를 허용하는 초 단위 대기다. 0이면 양보한다. |
| `sleep_ms(delay)` | `i64` 밀리초 단위로 대기한다. 0은 양보, 음수는 오류다. |
| `wait_readable(fd)`, `wait_writable(fd)` | `i32` 파일 디스크립터의 읽기·쓰기 준비 또는 종료·오류 이벤트를 기다린다. 준비 상태는 다른 작업이 먼저 소비할 수 있다. |
| `read_byte(fd)` | 한 바이트를 `i32`로 반환한다. 스트림이 끝나면 `-1`이다. |
| `write_byte(fd, byte)` | `u8` 한 바이트를 쓴다. |

```taipan
from std.concurrent import Executor, Task, yield_now

def first() -> None:
    print(1)
    yield_now()
    print(3)

def second() -> None:
    print(2)

def main() -> None:
    local: auto = Executor(mode="local")
    a: auto = Task(first, executor=local)
    b: auto = Task(second, executor=local)
    a.join()
    b.join()
```

`local`의 바이트 함수에는 `O_NONBLOCK`을 설정한 파이프나 스트림 소켓 등을 전달한다.
`EAGAIN`이면 준비 상태를 다시 기다린다. 디스크립터의 소유자는 사용하는 작업이
합류할 때까지 닫거나 재사용하지 않아야 한다. 잘못된 디스크립터, 블로킹 모드의
바이트 호출, 복구할 수 없는 읽기·쓰기 오류는 실행 중 오류다.

일반 함수의 긴 계산, 임의의 블로킹 FFI와 일반 파일의 디스크 I/O는 같은 스레드를
막을 수 있다. `local`은 선점하지 않는다. `pool`·`thread` 및 실행기 바깥의 대기는
해당 OS 스레드를 사용한다. `async def`와 `await`는 추가하지 않았다.
현재 Linux hosted 구현은 시작한 `local` 작업마다 보호 페이지를 둔 1 MiB 가상 스택을
예약하고 완료 시 해제한다. 실행기 코드는 사용하는 프로그램에만 링크한다.

<a id="sync"></a>

### 잠금으로 보호하는 공유 값

**구현** · `std.sync`에서 `Mutex`와 `RwLock`을 가져온다.
`Mutex`는 한 번에 한 작업만 진입할 수 있다. `RwLock`은 여러 작업이 함께 읽거나
한 작업이 단독으로 쓸 수 있다. [두 작업으로 카운터를 증가시키는 예제](../examples/sync.tp)도 참고한다.

```python
from std.sync import Mutex, RwLock

def main() -> None:
    counter: auto = Mutex[i32](0)
    with counter.lock() as value:
        value = value + 1

    data: auto = RwLock[i32](0)
    with data.write() as value:
        value = 42
    with data.read() as value:
        print(value)
```

- `T`는 수, `bool`, `char`와 이들로만 구성한 고정 길이 배열·일반 구조체 또는
  `Buffer`, `Vec[T]`, 관리 자원을 담지 않은 `Box[T]` 중 하나다.
  포인터, 슬라이스, `@resource`, 관리 자원을 담은 구조체는 직접 보호할 수 없다.
- 잠금 변수를 대입하거나 작업에 전달하면 같은 잠금을 공유한다. 진입할 때 대상은 한 번만
  평가한다. 블록 안에서 원래 변수에 다른 잠금을 대입해도 진입한 잠금이 유지된다.
- `read()`에서는 보호된 값을 바꿀 수 없다. `lock()`과 `write()`에서는 일반 값의
  최종 상태를 블록을 나가기 직전에 반영한다. 관리 자원은 블록 안에서 직접 변경한다.
  블록을 벗어나는 `return`, `break`, `continue`, `try` 실패 때도 잠금을 해제한다.
  오류 전파가 그동안의 변경을 되돌리지는 않는다.
- 잠금을 보유한 동안 다른 잠금 획득, 실행기 생성, 작업 제출·합류, 양보와 타이머 대기 등
  작업 전환이 가능한 연산을 금지한다. 컴파일러는 호출한 Taipan 함수까지 검사한다.
  임의의 외부 함수가 블로킹하는지는 판단하지 못한다.
- 현재 hosted 구현은 pthread를 사용하며 획득 대기는 OS 스레드를 막을 수 있다.
  잠금은 힙에 생성하고 마지막 사용자와 작업이 끝나면 자동 해제한다.

#### 관리 자원의 소유권과 수명

```python
from std.sync import RwLock

def main() -> None:
    source: auto = Vec[i32]()
    source.append(10)
    data: auto = RwLock[Vec[i32]](source)
    with data.write() as items:
        items.append(20)
        previous: auto = items[:]
        items = Vec[i32]()
        items.append(previous[0] + previous[1])
    with data.read() as items:
        print(items[0])  # 30
```

생성자는 새로 만든 자원이나 마지막 사용이 확인된 자원의 소유권을 복사 없이 넘겨받는다.
위 예제에서 생성 이후에 `source`나 그 별칭으로 이전 벡터를 다시 읽으면 컴파일 오류다.
이전에 만든 슬라이스를 나중에 읽는 경우, 합류 전인 작업이 자원을 보유한 경우,
호출자에게서 빌린 매개변수를 넘기는 경우도 거부한다. 사용이 끝난 별칭은 허용한다.
`source = Vec[i32]()`처럼 새 자원에 다시 바인딩할 수 있다.

`lock()`과 `write()`에서는 `buf.write(0, 7)`, `items.append(20)`, `*box = 42`처럼
내용을 바꾸거나 `buf = Buffer(256)`, `items = Vec[i32]()`, `box = Box[i32](42)`처럼
보호 대상 자체를 교체할 수 있다. 오른쪽 값을 먼저 평가하고 생성자와 같은 소유권 이전
규칙을 적용한다. 잠금은 계속 유지된다. 교체한 뒤 `try`가 실패해도 변경은 유지된다.
`read()`에서는 변경과 교체 모두 금지한다. 외부 핸들을 소유한 벡터는 해제 함수만으로
동시 읽기가 안전한지 알 수 없으므로 `RwLock.read()`도 한 번에 한 작업만 허용한다.
외부 핸들 없이 뷰만 담은 벡터는 동시 읽기를 허용한다.

함수 인자로 받은 `Mutex`와 `RwLock`에도 호출자가 제공한 `Slice`를 저장할 수 있다.
컴파일러가 어느 인자의 어느 필드를 잠금에 저장했는지 추론한다. 호출자는 그 잠금을
통해 뷰를 다시 읽을 동안 원본 저장소를 변경할 수 없다.

```python
from std.sync import Mutex

struct View:
    data: Slice[i32]

def save(lock: Mutex[Vec[View]], data: Slice[i32]) -> None:
    with lock.lock() as rows:
        rows.append(View(data))

def main() -> None:
    xs: auto = Vec[i32]()
    xs.append(42)
    lock: auto = Mutex[Vec[View]](Vec[View]())
    save(lock, xs[:])
    # 여기서 xs.append(7)을 호출하면 아래의 읽기와 충돌한다.
    with lock.lock() as rows:
        print(rows[0].data[0])
    xs.append(7)
```

행 추가, 인덱스 교체, 벡터 전체 교체에 같은 규칙을 적용한다. 중간 함수와 재귀 호출을
거쳐도 원본을 추적한다. 교체하거나 조건부로 저장한 뒤에는 이전 원본도 남아 있다고
보수적으로 판단한다. [중첩 벡터와 재귀 호출 예제](../tests/native-lock-borrows.tp)를 참고한다.

잠금을 직접 넘기거나 구조체 필드와 별칭을 통해 사용할 수 있다.
`alias: auto = obj.locks.left` 이후에 `save(alias, xs[:])`를 호출하면
`obj.locks.left`도 같은 원본을 빌린다. 별칭 하나를 다른 잠금으로 바꿔도
이전 잠금에 남아 있는 뷰의 수명은 유지된다.

Task가 `obj.locks.right`만 읽는 동안 `left`에 새 뷰를 저장해도 된다. 두 필드가
같은 잠금을 가리키고 아직 합류하지 않은 Task가 그 잠금에 접근할 수 있으면 저장을
거부한다. 명시적 합류와 스코프 종료에 따른 자동 합류 모두 이 제한을 끝낸다.
Task도 전달받은 원본에서 빌린 뷰를 잠금 안에 저장할 수 있다. 합류한 뒤에도
잠금에 저장된 뷰를 다시 읽을 동안에는 원본을 변경할 수 없다.
[중첩 필드·별칭·Task 예제](../tests/native-lock-aliases.tp)를 참고한다.

함수 안에서 지역 배열이나 벡터를 슬라이싱해 호출자의
잠금에 남길 수 없다. 이 경우 호출자에서 슬라이싱한 뒤 뷰를 인자로 넘긴다.
잠금 안에서 빌린 핸들 자체도 블록 밖으로 빼낼 수 없다.
`pop()`으로 꺼낸 외부 자원은 소유권을 얻는다. 보호 대상에서 빌린 뷰는 여전히 블록 안에서만 쓴다.
[실행 예제](../tests/native-guard-loans.tp)에서 세 가지 조합을 볼 수 있다.

보호한 벡터와 중첩 행의 슬라이스는 잠금 안에서 읽거나 함수에 전달할 수 있다.
`previous`처럼 교체 전의 슬라이스를 계속 쓰면 이전 벡터도 보존한다. 같은 벡터의
슬라이스를 나중에 다시 읽는다면 그전에 원소를 덮어쓰거나 `append`·`pop`할 수 없다.
마지막으로 읽은 뒤에는 변경할 수 있다. 슬라이스를 다른 변수에 대입하거나 함수에서
다시 받아도 잠금을 해제한 뒤에 쓰거나 블록 밖으로 반환할 수 없다. 사용 범위는
변수의 선언 위치가 아닌 실제 접근 경로로 판단한다.

보호된 핸들 자체를 반환하거나 다른 바인딩·구조체에 저장하거나 작업에 캡처할 수 없다.
독립적인 값은 꺼내서 반환할 수 있다. 이전 자원은 마지막 참조가 끝나면 자동 정리하고
최종 자원은 잠금의 마지막 사용과 작업 합류가 끝난 뒤 해제한다.

[제네릭 함수와 잠금 안의 슬라이스 예제](../examples/sync-slices.tp)

[관리 자원을 두 작업에서 갱신하는 예제](../examples/sync-managed.tp) ·
[수명 추론과 검증 규칙](libmemprove.md#managed-locks)

<a id="channels"></a>

### 작업 간 메시지와 채널

**방향** · 독립적인 작업은 메시지로 통신한다. 같은 데이터를 여러 작업이 읽기만 할 때는
`libmemprove`가 합류 시점까지 수명을 보장하고 충돌하는 쓰기를 거부한다. 쓰기 권한은 한 번에
한 작업만 갖는다. 공유 변경이 필요하면 명시적인 동기화 계약을 사용한다. 작업마다 힙 전체를
분리하거나 모든 읽기 인자를 복사할 필요는 없다. 단일 결과는 기존 `job.join()`으로 받는다.

**검토** · 아래는 여러 번 값을 주고받는 채널의 첫 설계안이다. 아직 컴파일되지 않는다.
`Task`에 숨은 수신함을 만들지 않고 `std.concurrent`에 타입이 있는 채널을 둔다.

```text
from std.concurrent import Channel, Executor, Task

def produce(out: Channel[i32]) -> None:
    for i in range(10):
        if not out.send(i32(i)):
            return
    out.close()

def main() -> None:
    local: auto = Executor(mode="local")
    numbers: auto = Channel[i32](capacity=2)
    producer: auto = Task(produce, numbers, executor=local)
    while True:
        value: auto = numbers.receive()
        if value is None:
            break
        print(value)
    producer.join()
```

| 연산 | 열려 있을 때 | 닫힌 뒤 |
| --- | --- | --- |
| `q.send(value) -> bool` | 빈 칸이 생길 때까지 기다린다. 큐가 값을 인수하면 `True`다. | 새 값을 받지 않는다. 대기하던 송신도 `False`로 끝난다. |
| `q.receive() -> Optional[T]` | 메시지가 없으면 기다린다. 있으면 가장 먼저 들어온 값 하나를 꺼낸다. | 남은 값을 모두 꺼낸 뒤에만 `None`이다. |
| `q.close() -> None` | 추가 송신을 차단하고 대기 중인 송수신자를 깨운다. | 다시 닫아도 결과가 같다. |

- **용량과 순서**. 첫 구현은 양의 정수 용량을 명시하는 유한 FIFO다. 여러 작업이 송수신할 수
  있고 각 메시지는 한 수신자만 받는다. 동시 송신 순서는 큐가 인수한 순서로 정한다.
  송신 성공은 수신자의 처리 완료를 보장하지 않는다. 용량 0의 직접 전달, 무제한 큐,
  `select`와 시간 제한은 별도로 검토한다.
- **소유권**. 채널은 생성 스코프가 소유하고 자식은 합류까지 송수신 권한을 빌린다.
  채널 핸들의 반환·전역 저장·메시지 안에 넣기는 허용하지 않는다. 첫 대상은 수, `bool`,
  `char`와 이들만 담은 값 구조체다. 성공 시 큐에 독립적인 값을 저장하고 수신 시 꺼낸다.
  `None`·`Optional`·포인터·빌린 뷰는 첫 대상에서 제외한다. `Buffer`, `Vec`, `str`,
  `@resource`는 전송 성공 시 소유권 이전과 실패 시 원래 값 보존을 표현한 뒤 확대한다.
  숨은 참조 카운팅이나 GC를 추가하지 않는다.
- **닫기와 합류**. 송신자가 하나면 마지막 송신 뒤 닫는다. 여러 송신자가 있다면 조정자가
  수신과 병행해 송신자 완료를 확인한 다음 닫는다. 큐가 찬 상태에서 유일한 수신자가
  생산자에게 먼저 `join()`하면 진행이 멈출 수 있다. 소비자는 닫힌 큐까지 비운 후 합류한다.
- **스코프 종료**. 정상 경로에서 전달할 메시지는 명시적으로 끝까지 처리한다. 채널 소유
  스코프를 빠져나갈 때 아직 열린 채널이 있으면 그 스코프 소유의 채널을 모두 닫아
  대기를 해제한 뒤 자식에 합류한다. 합류와 대기 등록 해제가 끝나면 미수신 값과 큐를
  해제한다. `return`·`try` 실패·`break`·`continue`도 빠져나가는 스코프에 같은 순서를
  적용한다. 빌린 바깥 채널은 자동으로 닫지 않는다. 자동 합류 경고는 유지한다.
  채널을 닫는 것과 작업을 취소하는 것은 별개다.
- **실행기**. `local`은 작업의 송수신 대기 중 해당 작업을 중단하고, 부모의 채널 대기
  중에도 준비된 작업을 실행해야 한다. 다른 스레드가 보낸 메시지는 이벤트 대기도 깨워야
  한다. `pool`은 작업자 하나에서도 대기 작업을 중단하고 다음 작업을 실행할 수 있어야 한다.
  `thread`에서는 해당 OS 스레드가 대기할 수 있다. 큐 조건 확인과 대기 등록을 동기화하고
  깨어난 뒤 조건을 다시 확인한다. 메시지 저장은 해당 값을 읽는 수신보다 먼저 완료된다.
- **검증 기준**. `libmemprove`는 송신·수신·닫기 효과와 채널의 수명을 추적한다. 일반 공유
  값의 쓰기 규칙은 완화하지 않는다. 용량 1에서 송신자·수신자를 각각 먼저 실행하는 경우,
  복수 생산자에서 중복·누락 없는 전달, 가득 찼거나 비어 있을 때의 닫기, 조기 반환,
  대기 등록과 닫기가 겹치는 경우를 검증한다. 이 규칙은 임의의 순환 대기까지 막아주지는 않는다.

### 이후 설계 범위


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
못하도록 정리한 뒤 부모 자원의 RAII 해제를 수행한다. `try` 실패 경로도 같은 규칙을 따른다.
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

# 19. 툴체인과 컴파일 대상

## 19.1 Hiss와 taipanc

**구현** · `taipanc`는 단일 진입 소스의 모듈을 해석하고 검사·코드 생성·링크를 수행한다.
`hiss`는 Go로 작성한 툴체인이다. `hiss new 경로`로 새 프로젝트를 만들고,
`hiss init [경로]`로 기존 디렉터리를 초기화한다. 경로를 생략한 `init`은 현재 디렉터리를 사용한다.
생성할 때 `--name`으로 프로젝트 이름을 지정할 수 있다. `init`은 기존 `src/main.tp` 또는
`main.tp`를 재사용하며 `--entry 파일.tp`로 다른 진입점을 지정할 수도 있다.
새 소스가 필요한 경우에만 `src/main.tp`에 실행 예제와 테스트 하나를 생성한다.
`build`, `run`, `check`, `explain`, `test`, `fmt`, `lint`에서 소스를 생략하면
가장 가까운 [Hiss.toml](../hiss/README.md)에서 진입점과 소스 경로를 읽는다.
빌드 설정은 명령행 옵션, 선택한 프로필, 프로젝트 기본값 순으로 우선한다.
`hiss config`로 선택한 설정과 출력 경로를 확인한다.
`hiss explain`과 `taipanc --explain-memory`로 메모리 계획과 작업 합류 지점을 확인할 수 있다.
`hiss explain --summary`는 소스 위치와 연결된 정적 판정을 보여 준다.
`--function 이름`은 함수별 조회, `--json`은 도구 연동에 사용한다.
Hiss는 독립 진입 파일의 빌드와 테스트를 병렬로 실행하고 입력이 같은 실행 파일을 재사용한다.
컴파일러 내부 분석의 병렬화와 ThinLTO는 별도의 기능이다.

**방향** · 패키지 관리, `doc`, `add`, `remove`, `update`, `install`,
`uninstall` 등은 향후 범위다. 패키지 다운로드와 설치에는 Velocity의 동시 실행 설계를 참고한다.

단위 테스트는 인자 없는 최상위 `None` 반환 함수에 `@test`를 붙인다.

```python
@test
def arithmetic() -> None:
    assert(2 + 3 == 5)
```

`assert`는 bool 인자 하나를 받고 `None`을 반환하는 내장함수다.
조건이 False이면 진단을 출력하고 해당 실행 프로세스를 실패로 종료한다.
Hiss는 테스트를 별도 프로세스에서 실행하고 성공·실패를 집계한다.
일반 프로그램의 `main() -> None` 규칙은 테스트 함수의 반환값과 동일하다.

[속성 기반 테스트](../examples/properties.tp)는 입력마다 성립해야 하는 조건을 `assert`로 작성한다.

```python
@property
def append_pop(xs: Vec[i32], value: i32) -> None:
    before: auto = len(xs)
    xs.append(value)
    assert(xs.pop() == value)
    assert(len(xs) == before)
```

`@property`는 일반 최상위 함수에만 붙인다. `main`, 메서드, 외부 선언, 제네릭 함수와
`@test`를 함께 쓰는 경우는 거부한다. 제네릭 코드는 구체적인 타입을 받는 속성 함수에서
호출한다. 첫 입력 범위는 `bool`, 모든 정수 타입과 이들을 원소로 갖는 1차원 `Vec[T]`다.

`hiss test`는 단위 테스트와 속성 테스트를 모두 실행한다. `--property`로 속성만 선택한다.
Hiss는 속성별로 한 번 컴파일하고 입력마다 새 프로세스를 실행한다. 기본 100개 입력에
경계값과 의사 난수 입력을 포함한다. 실패하면 시드와 최초 입력을 표시하고 같은 실패가
재현될 때 입력을 축소한다. 반례는 [Hiss의 재현 명령](../hiss/README.md#테스트)으로
다시 검사할 수 있다. 테스트가 통과해도 검사하지 않은 입력에 대한 보장은 없다.

### 함수 계약

[계약 예제](../examples/contracts.tp)의 함수는 일반 코드에서도 호출할 수 있다.

```tp
@requires(lo <= hi)
@ensures(lo <= result and result <= hi)
def midpoint(lo: u32, hi: u32) -> u32:
    return lo + (hi - lo) // 2
```

- 하나 이상의 계약을 붙이면 Hiss가 속성으로 발견한다. `@property`를 함께 적어도 한 번만 실행한다.
  입력 범위는 속성 테스트와 같고 반환형은 정수, `bool`, `None`이다.
- 호출 전 `@requires`를 위에서부터 검사한다. 하나라도 거짓이면 함수를 호출하지 않는다.
  호출이 정상적으로 끝나면 `@ensures`를 위에서부터 검사한다. 매개변수는 입력값을 뜻한다.
  반환값이 있는 함수의 사후조건에서만 `result`를 쓸 수 있고 계약이 있는 함수의 매개변수 이름으로는 쓸 수 없다.
- 각 조건은 부작용 없는 `bool` 식 하나다. 입력과 반환값, 정수와 불리언 리터럴, 정수 연산,
  비교와 논리 연산, 내장 `len`, `abs`, `min`, `max`를 사용할 수 있다. 조건의 계산 자체가
  오버플로 등으로 실패해도 계약 검사 실패다.
- `hiss test`와 `hiss verify`는 같은 TIR에서 사전조건, 원래 함수 호출, 사후조건을 검사한다.
  일반 빌드에서는 계약식을 타입 검사만 한다. 각 호출 지점에서 사전조건을 따로 증명하거나
  런타임 검사를 삽입하지 않는다. 컴파일러는 검증되지 않은 계약을 최적화의 전제로 쓰지 않는다.
- 정적 검증은 정수와 `bool` 입력의 실제 비트 폭과 부호를 사용한다. 분기와 단락 평가,
  지역 변수 재대입, 지원되는 함수 호출은 실제 본문을 따라간다. 허용된 입력 범위가 비어 있지 않고
  모든 실패 경로가 불가능할 때만 `PROVED`다. 이 결과의 범위는 선택한 함수의 TIR이다.
  명령과 결과 해석은 [Hiss 계약 검사](../hiss/README.md#함수-계약-검사)를 참고한다.

초기 포맷은 4칸 들여쓰기와 공백·개행을 정리하면서 주석·문자열·평가 순서를
보존한다. `fmt --check`는 파일을 변경하지 않는다. lint는 읽히지 않는
지역 변수와 매개변수를 경고하고, `_`로 시작하는 이름은 의도적인 미사용으로 본다.
자기 대입, 버린 식의 값, 불필요한 불리언 비교와 무시한 표준 `Result`도 검사한다.
이 도구 규칙을 새로운 ownership 또는 mutability 규칙으로 해석하지 않는다.

<a id="targets"></a>

## 19.2 네이티브 빌드와 크로스 컴파일

`taipanc app.tp`의 기본 타깃은 `native`다. 실행 파일은 원본 옆에 `app`으로
생성하며 `-o`로 경로를 바꿀 수 있다. 현재 빌드에서 선택할 수 있는 타깃은
`taipanc --list-targets`로 확인한다. LLVM과 Clang이 지원하는 크로스 타깃만 표시한다.

| 타깃 | 실행 환경과 지원 범위 |
| --- | --- |
| `native`, `x86_64-linux-gnu` | Linux x86-64 호스트에서 기존 네이티브 런타임과 LLD를 사용한다. |
| `aarch64-linux-gnu` | 64비트 ARM Linux용 정적 ELF를 만든다. |
| `riscv64-linux-gnu` | RV64GC Linux용 정적 ELF를 만든다. 호출 규약은 LP64D다. |

```sh
taipanc --list-targets
taipanc --target aarch64-linux-gnu --check app.tp
taipanc --target aarch64-linux-gnu --emit-llvm app.tp
taipanc --target aarch64-linux-gnu --emit-object app.tp -o arm.o
taipanc --target aarch64-linux-gnu app.tp -o app-arm64
hiss build app.tp --target riscv64-linux-gnu -o app-rv64
```

`--target=이름`도 허용한다. Hiss는 `build`·`check`·`explain`에서 옵션을 전달하고
타깃과 런타임을 빌드 캐시에 반영한다. `hiss run`이 다른 CPU의 코드를 대신 실행하지 않는다.
Linux 사용자 모드 QEMU가 설치된 호스트에서는 `qemu-aarch64 ./app-arm64` 또는
`qemu-riscv64 ./app-rv64`로 확인할 수 있다.

크로스 타깃은 타깃용 시작 코드와 작은 런타임을 정적으로 링크한다. 정수 연산,
배열·슬라이스, `assert`, 정수·논리값·문자·문자열 리터럴 출력 등을 지원한다.
ThinLTO도 사용할 수 있다. 부동소수점 출력, 힙 할당, 동적 문자열 조작, `Task`,
외부 함수와 C/C++ 헤더, 호스트 라이브러리 연결은 지원하지 않는다. 지원하지 않는
기능은 `--check` 단계에서도 진단한다. 임의의 sysroot나 다른 OS의 ABI 선택은 미구현이다.

크로스 컴파일은 실행할 CPU·운영체제·ABI의 선택이다. 프리스탠딩은 호스트 런타임에
대한 의존성의 선택이다. 위 크로스 실행 파일은 Linux 시스템 호출을 사용한다.

---

# 20. Compiler diagnostics

컴파일러는 원인과 수정 방향을 함께 알린다. 안전을 보장할 수 없는 접근은 오류로
거부한다. 안전하게 처리할 수 있지만 대기 비용을 놓치기 쉬운 동작은 경고로 알린다.

## 20.1 자동 합류 경고

`libmemprove`가 제어 흐름을 따라 각 작업이 합류 전인지 확인한다.
`taipanc`는 정리 지점에 아직 합류하지 않은 경로가 있으면 `Task(...)` 생성 위치의
파일명·행·열과 `warning:`을 표준 오류에 출력한다. `--check`에서도 동작한다.
작업이 실제로 오래 걸릴지 예측하는 경고는 아니다. 대기 시간은 0일 수도 있다.

| 제어 흐름 | 판정 |
| --- | --- |
| 모든 경로에서 명시적으로 한 번 합류 | 경고 없음. 스코프 정리 때 다시 합류하지 않는다. |
| 일부 분기만 합류하거나 조기 `return`으로 합류를 건너뜀 | 해당 생성 위치에 한 번 경고하고 남은 경로에서 자동 합류한다. |
| 작업 핸들을 저장하지 않거나 반복문 본문에서 자동 합류 | 생성 위치마다 한 번 경고한다. 반복마다 작업 완료를 기다리므로 병렬성이 줄어들 수 있다. |
| 같은 경로에서 두 번째 `join()`을 시도 | 컴파일 오류다. |
| 합류 전에 자식이 읽는 저장소를 변경 | 컴파일 오류다. 자동 합류는 이미 발생할 수 있는 데이터 레이스를 막지 못한다. |

경고는 빌드를 실패시키지 않는다. 대기 시점을 직접 고르려면 `job: auto = Task(...)`로
핸들을 보관하고 모든 종료 경로에서 `job.join()`을 호출한다. 여러 작업을 겹쳐 실행하려면
먼저 제출을 끝낸 뒤 필요한 순서로 합류한다. 실행기 생성만으로는 이 경고가 발생하지 않는다.

## 20.2 진단 정보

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
Comptime Evaluation (향후)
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

선언별로 붙일 수 있는 속성은 10절의 제약을 따른다. 위 C++ 예시는 AST 설계를 설명하기 위한 일부다.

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
- 컴파일 시점에 평가한 값의 구체 타입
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

<a id="open-decisions"></a>

# 35. 아직 미확정인 주요 언어 사양

다음 항목은 검토 중이다. 기존에 채택한 표기와 구분하고, 예시만으로 구현 규칙을 확정하지 않는다.

| 분야 | 남은 결정 | 판단 기준 |
| --- | --- | --- |
| 오류 처리 | 오류 타입 변환, 결과 사용 검사, 예외와 스택 풀기 도입 여부 | 성공·실패 경로의 가독성, RAII와 자식 합류, 외부 ABI 및 실행 비용 |
| 함수 값 | 함수 타입, 변경 캡처와 스코프 밖으로 전달하는 클로저 | 수명 추론, 동시 호출 안전성, 할당 여부를 설명할 수 있는가 |
| 열거형과 패턴 | guard, 중첩 패턴, `match` 식 확장 | 빠진 경우와 도달 불가능한 분기를 계속 진단할 수 있는가 |
| 객체와 프로토콜 | 속성 요구사항, 연관 타입, 계약 간 관계, 동적 호출의 문법과 ABI | 저장 방식의 독립성, 구체화 비용과 호출 비용 |
| 자원 | 접근 계약의 이름과 생략 규칙, 사용자 정의 뷰, 명시적 이전과 수명 의존성 | 일반 코드에서 소유권 표기를 얼마나 줄일 수 있는가 |
| 메타프로그래밍 | `comptime`의 추가 평가 대상과 허용 효과, 사용자 정의 속성 API | 런타임과의 일관성, 재현 가능한 빌드와 진단 |
| 작업과 비동기 | 18.1절의 취소, 추가 I/O, 동기화, 오류 전파와 실행 정책 | 자식 수명 보장, 대기 비용의 가시성, 런타임 크기 |
| 코드 생성 | 타깃별 sysroot와 도구 배포, SIMD API, 추가 수치 형식 | 타깃 ABI 일치, 소프트웨어 대체 경로와 검증 가능한 비용 |

---

# 36. 현재 언어의 핵심 요약

- 값의 모양과 경우는 `struct`와 `enum`, 동작의 계약은 `proto`, 재사용은 제네릭으로 표현한다.
- 선언 속성으로 제약과 외부 계약을 기록한다. 컴파일 시점 계산은 `comptime`으로 통합한다.
- 컴파일러가 논리적 값의 공유와 변경을 추적하고 수명과 정리를 계획한다. 위험한 접근과 외부 호출은 `unsafe:` 경계에서 책임을 명시한다.
- 병렬 작업은 `std.concurrent`에서 시작한다. 자식의 수명은 부모 스코프에 묶이고 자동 대기 가능성은 컴파일러가 알려 준다.

새 결정은 해당 절에 사용 예와 제한을 함께 적고, 첫머리의 빠른 참조와 35절의 미결정 항목을 같은 변경에서 갱신한다.
