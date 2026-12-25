# Hiss

Hiss는 Go로 작성한 Taipan 개발 도구다. 파일이나 디렉터리를 직접 지정하거나
`Hiss.toml`로 프로젝트를 정의한다. 소스 모듈은 컴파일러가 해석한다.
패키지 설치 기능은 아직 없다.

## 프로젝트 시작

`hiss new`는 새 디렉터리에 실행 예제와 테스트가 포함된 프로젝트를 만든다.
아래 예시는 Hiss가 `PATH`에 있는 환경을 기준으로 한다.

```sh
hiss new hello
cd hello
hiss run
hiss test
hiss build --profile release
```

`hiss run`은 `Hello, world!`를 출력하고 `hiss test`는 예제의 `@test` 함수 하나를 실행한다.

```text
hello/
├── Hiss.toml
├── .gitignore
└── src/
    └── main.tp
```

`Hiss.toml`에 이름과 진입점, ThinLTO를 켠 `release` 프로필을 기록한다.
기본 `dev` 빌드는 `build/dev/hello`, `release` 빌드는 `build/release/hello`에 생긴다.
디렉터리 이름을 프로젝트 이름으로 사용한다. 경로에 공백이 있거나 다른 이름을 원하면
`hiss new "my app" --name demo`처럼 지정한다.

### 기존 소스 가져오기

`hiss init`은 현재 디렉터리, `hiss init 경로`는 지정한 기존 디렉터리에서 실행한다.
상위 프로젝트 안에서도 선택한 디렉터리에 별도의 설정을 만든다.

- `src/main.tp`와 `main.tp` 중 하나가 있으면 그 파일을 그대로 사용한다.
- 두 파일이 모두 있으면 `hiss init --entry main.tp`처럼 선택한다.
- 다른 파일을 사용하려면 처음부터 `hiss init my-app --entry app/start.tp`처럼
  프로젝트 기준 상대 경로를 지정한다. 지정한 파일은 이미 존재해야 한다.
- 기본 진입점이 없고 `--entry`도 생략하면 `src/main.tp`에 새 예제를 만든다.

`new`는 이미 존재하는 디렉터리를 거부한다. `init`은 기존 `Hiss.toml`이나 소스를
덮어쓰지 않는다. 두 명령 모두 `.gitignore`가 없을 때만 빌드·캐시·잠금 파일의 제외 규칙을 만든다.
Git 저장소는 자동 생성하지 않는다. 생성 자체에는 컴파일러가 필요 없으며,
기존 소스의 진입점과 타입은 `hiss check` 및 `hiss run`으로 확인할 수 있다.

## 프로젝트 설정

`src/main.tp`가 있는 프로젝트는 빈 `Hiss.toml`로 시작할 수 있다.
소스 인자를 생략하면 현재 디렉터리부터 상위로 올라가 가장 가까운 파일을 사용한다.
다음은 선택할 수 있는 설정을 모두 보여 주는 예다.

```toml
[project]
name = "demo"
entry = "src/main.tp"
sources = ["src"]

[build]
jobs = 4
threads = 8
target = "native"
lto = "off"
output-dir = "build"
cache-dir = ".hiss/cache"
module-paths = ["lib"]

[profile.release]
lto = "thin"

[test]
timeout = 30

[lint]
deny-warnings = true
allow = ["TP1002"]
```

```sh
hiss config --profile release
hiss build --profile release --explain-cache
hiss run --profile release -- arg1
hiss fmt --check
hiss lint --allow TP1005
hiss explain --function main
```

- `config`는 도구를 실행하거나 디렉터리를 만들지 않고 적용할 설정을 JSON으로 출력한다.
  `jobs`는 상한, `thread_budget`은 전체 스레드 예산이다.
- `build`, `run`, `explain`은 진입 파일을 선택한다. `check`, `test`, `fmt`, `lint`는
  `sources` 전체를 순회한다. 기본값은 진입 파일의 디렉터리다. 테스트를 따로 두면
  `sources = ["src", "tests"]`처럼 두 경로를 넣는다.
- 파일을 명시하면 기존 단일 파일·디렉터리 방식이 유지된다. 프로젝트 설정도 적용하려면
  `--manifest-path 경로/Hiss.toml` 또는 `--profile 이름`을 함께 쓴다.
- 명령행이 프로필보다 우선하고, 프로필은 `[build]`의 `jobs`, `threads`, `lto`, `target`을
  선택적으로 바꾼다. 기본 프로필은 `dev`다. 나머지 이름은 직접 정의한다.
  `threads`를 생략하면 자동으로 정한다. `run`과 `test`는 native에서 실행한다.
- 설정 파일의 상대 경로는 파일이 있는 디렉터리 기준이고 명령행 경로는 현재 디렉터리 기준이다.
  `module-paths`에는 절대 경로도 허용한다. 명령행의 모듈 경로를 먼저 검색한다.
- 기본 실행 파일은 `build/<프로필>/<이름>`에 생긴다. 이름을 생략하면 진입 파일명을 쓴다.
  크로스 빌드는 프로필 아래에 타깃별 디렉터리를 둔다. `--output-dir DIR`로 최종 디렉터리를
  직접 지정할 수도 있다. 여러 진입점이 같은 출력으로 매핑되면 빌드 전에 거부한다.
- 설정이 실제 컴파일 옵션이나 출력 경로를 변경하면 해당 캐시를 다시 검사한다.
  lint 정책이나 주석만 편집해도 같은 빌드 결과를 재사용할 수 있다.

## 빌드와 사용

저장소 루트에서 기존 CMake 빌드를 실행하면 Go가 있을 때 `build/hiss/hiss`도 생성된다.
Go 1.23 이상이 필요하다. TOML 파서 `github.com/BurntSushi/toml`의 버전과 체크섬은
`go.mod`와 `go.sum`에 고정했다. 오프라인 빌드 전 `hiss/`에서 `go mod download`로 준비한다.

```sh
cmake -S . -B build -G Ninja
cmake --build build
build/hiss/hiss build examples/main.tp -o /tmp/taipan-demo
build/hiss/hiss run examples/main.tp -o /tmp/taipan-demo
build/hiss/hiss check examples/main.tp
build/hiss/hiss explain examples/buffer.tp
build/hiss/hiss test examples/tests.tp
build/hiss/hiss fmt --check examples/tests.tp
build/hiss/hiss lint examples/tests.tp
```

`-DTAIPAN_BUILD_HISS=OFF`로 기존 compiler/frontend 빌드만 사용할 수 있다.
Go가 없으면 Hiss 타깃만 생략하고 나머지 CMake 빌드는 유지한다.
Hiss만 빌드하려면 `hiss/`에서 `go build -buildvcs=false -o bin/hiss ./cmd/hiss`를 실행한다.

Hiss는 LLVM을 링크하지 않는다. `taipanc`와 LLVM 없는 `taipan-tools`를 별도
프로세스로 호출한다. 도구 탐색은 `--compiler`/`--tools`, 환경 변수
`HISS_TAIPANC`/`HISS_FRONTEND_TOOLS`, Hiss 옆의 실행 파일, CMake 빌드 트리,
`PATH` 순서다. 초기 ELF 빌드·실행 검증 대상은 native Linux x86_64다.

`build`에는 여러 소스 파일이나 디렉터리를 지정할 수 있다. 각 파일은 독립된 실행
파일로 빌드하며 고루틴 작업 풀이 `--jobs N`개까지 컴파일러 프로세스를 동시에 실행한다.
디렉터리에서는 `main`이 있는 진입 파일을 선택하고, 라이브러리 `.tp`는 import로 포함한다.
디렉터리 자체도 모듈 검색 루트에 추가한다. `--module-path DIR`로 검색 루트를 더 지정할 수 있다.
`run`에는 소스 파일 하나를 지정한다. 기본 출력은 소스 이름에서 확장자를
제거한 경로이며 단일 소스 빌드에서는 `-o`로 바꿀 수 있다. 실패한 빌드의 기존 바이너리는 실행하지 않는다.
`run`은 표준 입출력과 정상적인 프로세스 종료 코드를 전달하고 `--` 뒤 인자를
실행 프로그램에 넘긴다. 신호로 종료된 자식의 상세 신호 코드는 현재 일반 실패로 처리한다.

`check/explain/test/fmt/lint`에도 여러 파일이나 디렉터리를 지정할 수 있다. 디렉터리는 `.tp` 파일을
찾고 숨김 디렉터리, `build`, `node_modules`를 건너뛴다. 심볼릭 링크를 해석해
중복 작업을 제거한다. 프로젝트에서 찾은 외부 파일 링크는 `fmt`가 수정하지 않는다.

## 언어 서버

저장소 루트에서 C++23 컴파일러, CMake, Go, ICU 및 json-c 개발 패키지로 빌드한다.
기존 전체 빌드에도 같은 타깃이 있다. 아래 명령은 LLVM과 LLD 없이 편집기 도구만 빌드한다.

```sh
cmake -S . -B build-editor -DTAIPAN_BUILD_COMPILER=OFF
cmake --build build-editor --target hiss taipan-fang -j 4
build-editor/hiss/hiss lsp --stdio
```

마지막 명령은 LSP 클라이언트와 표준 입출력으로 통신한다. 일반 터미널에서는 입력을 기다린다.
다른 편집기에도 서버 명령을 `hiss`, 인자를 `["lsp"]`로 지정할 수 있다.
`--server PATH`, `HISS_FANG`, Hiss 옆의 `taipan-fang`, 빌드 트리의 `../frontend/taipan-fang`,
PATH 순서로 찾는다. json-c CMake 패키지가 없거나 `TAIPAN_BUILD_FANG=OFF`이면 서버 빌드를 생략한다.

현재 디렉터리부터 상위로 `Hiss.toml`을 찾아 `[build].module-paths`를 읽는다.
`--manifest-path FILE`과 반복 가능한 `--module-path DIR`도 지원한다.
프로젝트 파일이 없어도 열려 있는 문서와 같은 디렉터리의 모듈을 분석한다.
서버는 열린 문서의 저장 전 내용을 우선한다. 변경된 파일과 이를 가져오는 열린 문서를
다시 분석하며 전체 텍스트 동기화와 UTF-16 위치를 사용한다.

실시간 검사는 프런트엔드의 구문·타입 오류와 lint 경고를 제공한다. 오류가 있으면
첫 오류를 보고하고 해당 줄을 제외한 임시 분석을 한 번 시도한다. 불완전한 코드에서
탐색과 완성은 제한될 수 있다. Fang은 작업 공간의 참조 찾기, 이름 변경과 의미 강조를
지원한다. 이름 변경은 선언 파일과 소스 위치로 대상을 구분하고 변경안을 다시 분석한다.
열린 파일은 문서 버전을 포함한 편집을 지원한다. 분석할 수 없는 선언과 합성된 코드는
탐색에서 빠질 수 있다. 프로토콜 메서드는 요구사항과 @follows 구현, 구체 타입 및 제네릭
호출을 함께 찾고 변경한다. 한 구현이 여러 요구사항을 충족하면 연결된 요구사항의 다른
구현들도 포함한다. 이름만 같은 별도 메서드는 유지한다. 내장 프로토콜의 고정 메서드가
포함되거나 필요한 선언이 작업 범위 밖에 있거나 변경 후 충돌이 발생하면 변경을 거부한다.

VS Code와 VSCodium에서 계약이 있는 함수의 CodeLens를 누르거나 메모리 표시 명령을 실행하면
확장이 저장한 소스로 전체 컴파일러를 호출한다. 터미널에서는 `hiss explain`,
`hiss verify`를 사용한다.

## 메모리 분석 읽기

`hiss explain`은 `taipanc --explain-memory`를 실행하여 현재 libmemprove
검증 엔진, 추론된 access/placement와 RAII 정리 계획을 보여 준다.
형식 증명의 실제 적용 범위는 [libmemprove 문서](../docs/libmemprove.md)에 명시한다.

```sh
hiss explain --summary examples/buffer.tp
hiss explain --function tail examples/slices.tp
hiss explain --json --function main examples/buffer.tp examples/tasks.tp
```

`--summary`는 변수명, 선언 위치, 변경 가능성, 초기 값 공유와 읽기 참조를 표시한다.
반환값이 빌리는 매개변수, 범위 검사가 필요한 접근, 잠금, Task 합류도 확인할 수 있다.
`--function`은 요약을 켜며 제네릭 기본 이름으로 특수화도 찾는다.
`proven`은 경계가 컴파일 중 증명된 경우, `runtime`은 실행 중 검사하는 경우다.
해제 위치의 수는 정적 계획에 있는 지점 수다. 실제 실행 횟수는 분기와 반복에 따라 달라진다.
인증서가 없는 경로의 guarded RAII는 남은 별칭을 확인하며, Lean 검증 표시는 초기화 규칙에 한정된다.

`taipanc --explain-memory=json`은 버전 1 객체 하나를 출력하고 `hiss explain --json`은
선택된 소스별 객체를 배열로 출력한다. `functions[].bindings`의 `id`, `initial_group`,
`aliases`는 함수 안의 저장 위치 번호를 사용한다. `last_read_instruction`은 TIR 명령 순서다.
소스 위치는 1부터 시작하는 줄과 바이트 열로 표시한다. 잘못된 보고서나 컴파일 실패가 있으면
표준 오류에 원인을 출력하고 부분 JSON은 내보내지 않는다.

## 증분·병렬 빌드

```sh
build/hiss/hiss build app.tp another-app.tp --jobs 4
build/hiss/hiss build apps/ --jobs 4
build/hiss/hiss build app.tp --rebuild
build/hiss/hiss run app.tp --cache-dir /tmp/hiss-cache
build/hiss/hiss run app.tp --explain-cache
```

`build`와 `run`은 성공한 실행 파일의 캐시 기록을 사용한다. 기본 기록 위치는 출력
디렉터리의 `.hiss/cache`이며 `--cache-dir`로 변경할 수 있다. SHA-256으로 소스 내용,
컴파일러 실행 파일, `taipanc --build-inputs`가 보고하는 런타임·CRT·링크 라이브러리와
컴파일러가 로드한 공유 라이브러리, 호스트 OS/아키텍처, 환경 변수, 입력·출력 경로를
확인한다. 내용이 같으면 타임스탬프만 바뀐 소스도 재사용한다. 입력이 바뀌거나 출력이
삭제·변조되거나 캐시 기록이 손상되면 해당 실행 파일을 다시 빌드한다.
Taipan import의 전이 `.tp` 파일도 추적하므로 라이브러리 모듈 변경은 진입 프로그램을 재빌드한다.
외부 헤더 import는 소스별 전이 include·bridge 지원 헤더·Clang/importer와
명시한 목적 파일도 추적한다. `-I/-D/-L/-l/--link-object`를 전달할 수 있으며
컴파일 옵션을 캐시 키에 포함한다. 아직 검색 결과를 완전히 추적하지 못하는
`-L/-l` 빌드는 재사용을 끄고 빌드한다. 자세한 범위는 [interop](../docs/interop.md)를 참고한다.
`--rebuild`는 캐시 일치 여부와 관계없이 재빌드한 뒤 성공 기록을 갱신한다.

`--explain-cache`를 붙이면 각 진입 파일의 캐시 판정을 표준 오류에 출력한다.
재사용할 수 없으면 처음 확인한 사유를 표시한다. 예를 들어 가져온 모듈이 바뀌면
`miss (dependency changed: "/project/geometry.tp")`, 실행 파일까지 일치하면
`hit (inputs and output match)`가 나온다. 소스, 컴파일러, 옵션, 환경, 의존성 목록,
출력 파일, 기록 손상과 강제 빌드도 구분한다. 이 옵션은 캐시 키에 영향을 주지 않는다.

출력 잠금을 얻은 뒤 기존 의존성 그래프와 빌드 입력을 검증한다. 변경이 없으면
`taipanc --build-inputs`를 호출하지 않고 실행 파일을 재사용한다. 이때
`--explain-cache`에는 `GRAPH …: hit`와 `CACHE …: hit`가 함께 표시된다.
디렉터리 빌드는 검증된 진입 파일을 재사용하고, 아직 진입 파일로 확인되지 않은
소스는 컴파일러에 조회한다.

그래프에는 각 import가 선택한 파일과 그보다 먼저 검색했으나 찾지 못한 후보도
포함한다. 예를 들어 `--module-path lib`에서 찾은 `geometry.tp`가 진입 파일 옆에
새로 생기면 모듈을 다시 찾는다. 심볼릭 링크를 바꿔 전체 파일 목록이 같아도
import의 연결이 달라지면 다시 빌드한다. 재빌드 전후에는 컴파일러로 그래프를
다시 확인한다. C/C++ 헤더 import, `--link-object`, 별도 동적 로더 검색 경로,
그래프 정보가 없는 이전 컴파일러는 기존 조회 방식을 사용한다.

프로젝트 캐시에는 그래프 해시만 추가한다. 실제 입력 경로와 모듈 검색 결과는
Linux 사용자 전용 캐시(`$XDG_CACHE_HOME/hiss/graphs-v1`, 기본
`~/.cache/hiss/graphs-v1`)에 저장한다. 이 정보가 없거나 손상되었거나 저장할 수
없는 환경에서는 컴파일러에 직접 조회한다. `--rebuild`는 저장한 그래프도 무시한다.

진입 소스, 가져온 모듈, 헤더, 목적 파일과 캐시 적중 후보의 실행 파일은 내용을
직접 확인한다. Linux에서는
128 KiB 이상인 컴파일러와 라이브러리(`.a`, `.so`, `.so.숫자`)의 SHA-256을 재사용한다.
장치, inode, 크기, 수정 시각과 상태 변경 시각이 모두 일치해야 하며, 파일 상태가
너무 최근에 바뀌었거나 변경 시각에 초 미만 정보가 없으면 다시 읽는다. 병렬 빌드와
서로 다른 경로로 참조하는 같은 라이브러리도 한 번 계산한 해시를 공유한다.

빌드 후에는 결과를 교체하기 전에 의존성 목록과 입력을 다시 검사한다. 기록 형식 2에
선택 항목으로 파일 상태와 내용의 해시를 저장하며 경로, 환경 변수와 옵션 원문은
저장하지 않는다. 기존 형식 2 기록은 재컴파일 없이 갱신할 수 있다. 파일 상태 정보를
신뢰할 수 없는 파일 시스템에서는 `--rebuild`로 저장된 해시를 무시할 수 있다.

빌드 상태 `BUILD`/`FRESH`는 표준 오류로 출력한다. 병렬 작업의 진단은 파일 순서로
모아서 출력한다. `run`의 표준 출력은 실행 프로그램의 출력에 사용한다.
빌드 결과는 출력 디렉터리의 임시 파일에 생성해 성공 후 교체한다. 실패·취소 또는
빌드 도중 입력 변경이 감지되면 기존 출력과 캐시를 갱신하지 않는다.
Linux 파일 잠금으로 같은 출력에 대한 Hiss 실행을 직렬화하며, 종료 시 잠금은
자동 해제된다. 출력 옆의 `.hiss-lock` 파일은 잠금 이름을 유지하기 위해 남긴다.

Linux에서 일반 실행 파일을 다시 빌드할 때도 `taipanc`는 모듈별 파싱 결과와
함수별 초기화·값 정의 검증 결과를 재사용한다. 스칼라 연산과 직접 호출로 구성된
함수는 본문의 의미 분석 결과, TIR, LLVM IR도 재사용할 수 있다.

`Buffer`, `Vec`, 구조체, Task와 외부 자원의 소유권 분석은 함수 호출, Task 대상,
`@resource` 해제 함수와 타입 배치에 의존한다. 포인터의 반환·쓰기·해제·간접 저장 경로,
Slice가 빌린 매개변수, 잠금 중 실행을 중단할 수 있는 동작도 추적한다.
본문이 바뀐 함수는 다시 분석하고, 호출자에게 보이는 메모리 계약이 같으면
호출자의 기존 증명을 재사용한다. 상호 재귀 함수는 한 묶음으로 처리한다.
백엔드는 코드 생성 전에 잠금 수명과 전체 증명 자료를 다시 검증한다. TIR 함수가 두 개 이상이면
모듈·함수별 목적 파일 캐시도 자동으로 사용한다.

`hiss build --time-report`에서 실제 컴파일이 일어나면 `parse_hits`, `semantic_hits`,
`tir_hits`, `local_proof_hits`, `llvm_ir_hits`와 목적 파일의 `module_hits`,
`function_hits`를 확인할 수 있다. `ownership_hits`와 `ownership_misses`는 소유권 분석을
재사용하거나 다시 계산한 함수 수다. `managed_proof_hits`, `buffer_lifetime_hits`,
`execution_hits`는 각각 관리 자원의 별칭·반환 관계, 물리적 수명, Task·Executor 상태를
재사용한 함수 수다. `pointer_hits`, `slice_hits`, `lock_hits`는 포인터 분석,
Slice 분석, 잠금 검사를 재사용한 함수 수다. 한 함수가 여러 항목에 포함될 수 있다.
`--rebuild`는 이를 지원하는 컴파일러에서
모든 단계의 캐시를 건너뛴다. ThinLTO는 기존 방식으로 빌드한다.
자세한 범위와 캐시 위치는 [증분 컴파일 안내](../docs/parallel-build.md#incremental-executable-builds)를 참고한다.

실행 파일의 진입 소스에는 `main`이 필요하다. 컴파일러가 빌드 입력
목록을 제공하지 못하면 결과 재사용을 끄고 빌드한다. C/C++ 목적 파일의 자체
소스 빌드는 아직 해당 파일을 만든 외부 빌드 시스템이 담당한다.

## 컴파일러 내부 병렬화와 ThinLTO

```sh
build/hiss/hiss build app.tp --threads 4 --lto thin
build/hiss/hiss build apps/ --jobs 4 --threads 8
build/hiss/hiss run app.tp --lto thin --time-report
```

`--jobs`는 동시에 실행할 프로세스 수의 상한이고, `--threads`는 활성 compiler 작업에
나눠 줄 전체 CPU 예산이다. 기본 auto 예산은 최대 8이다. 작업이 작으면 `taipanc`가
할당받은 상한보다 적은 스레드를 사용하며, 작은 단일 프로그램은 한 스레드로 처리한다.
ThinLTO는 명시한 경우 활성화하며 기본값은 off다. Hiss 캐시 키에는 LTO 모드와
실제로 전달한 스레드 상한을 포함한다. `fmt/lint`는 이 compiler 옵션을 받지 않는다.
상세 동작·제약·측정 방법은 [parallel-build.md](../docs/parallel-build.md)를 참고한다.

## 테스트

```python
@test
def arithmetic() -> None:
    assert(2 + 3 == 5)
```

`@test`는 인자 없는 최상위 `None` 반환 함수에만 붙일 수 있다.
`assert`는 bool 인자 하나를 받으며 반환값은 `None`이다. False이면 소스의 바이트
위치를 표준 오류에 출력하고 종료 코드 1로 프로세스를 종료한다. 성공 경로와 실패
출력에는 힙 할당이 없어 `@no_alloc` 함수에서도 사용할 수 있다. 다른 내장함수와
마찬가지로 사용자 정의 함수가 `assert` 이름을 가릴 수 있다.

각 테스트는 컴파일러의 `--test name` 옵션으로 생성한 별도 ELF에서 실행한다.
소스의 일반 `main`은 실행하지 않는다. 현재는 케이스별로 컴파일하므로 큰 테스트
파일의 빌드 공유·캐시는 후속 작업이다. 일반 빌드에서도 테스트 함수를 컴파일하며,
테스트가 하나도 없으면 실패로 보고한다.

`--jobs N`으로 병렬 작업 수를 지정한다. 기본값은 최대 4이고 결과는 소스·발견
순서로 모아서 출력한다. Ctrl+C는 진행 중인 명령을 취소한다. 테스트의 기본 제한
시간은 컴파일을 포함해 케이스별 30초이며 `--timeout SECONDS`로 바꿀 수 있다.

### 속성 기반 테스트

`hiss test`는 `@test`와 `@property`를 함께 실행한다. [속성 예제](../examples/properties.tp)에서
정수의 중간값 계산과 벡터에 원소를 추가했다가 꺼내는 동작을 확인할 수 있다.

```sh
hiss test --property --cases 200 --seed 7 examples/properties.tp
hiss test examples/properties.tp --function append_pop --replay '[[1,-2],42]'
```

- `--property`는 속성만 실행한다. `--function NAME`은 이름이 일치하는 테스트를 선택한다.
- `--cases N`은 각 속성의 입력 개수다. 기본 100개이며 1부터 1,000,000까지 지정한다.
  `--seed N`은 부호 없는 64비트 정수다. 생략하면 Hiss가 각 속성에 시드를 생성해 출력한다.
  같은 버전에서 함수 이름과 시드가 같으면 병렬 실행 순서와 무관하게 같은 입력열을 만든다.
- 입력은 정수, `bool`, 이들의 1차원 `Vec`이다. 0, 1, 정수 경계, 빈 벡터 등으로 시작하고
  이후 의사 난수로 탐색한다. 생성하는 벡터의 최대 길이는 32다.
- 실패 시 같은 입력을 한 번 더 실행한다. 종료 코드와 표준 오류가 같은 경우에만 벡터 구간
  삭제와 수치 축소를 최대 192회 시도한다. 더 작은 반례가 남을 수 있다. 테스트가 외부 파일을
  수정하면 그 효과도 반복되므로 재실행해도 안전한 속성을 작성한다.
- `--replay`는 `--function`으로 선택한 속성 하나에 JSON 배열의 값을 선언 순서대로 전달한다.
  벡터는 최대 1,024개의 원소를 받는다. 재현할 때는 생성과 축소를 건너뛴다. 원래 명령에
  별도 모듈 경로나 링크 옵션이 필요했다면 재현 명령에도 같은 옵션을 지정한다.
- 속성 하나의 컴파일, 입력 실행, 축소 전체에 `--timeout`이 적용된다. 요약은 함수 단위다.
  테스트 통과는 해당 입력에 대한 관찰이고 수학적 증명은 아니다.

### 함수 계약 검사

```sh
hiss test examples/contracts.tp --cases 100 --seed 9
hiss verify examples/contracts.tp
hiss verify examples/contracts.tp --function midpoint
hiss verify --json examples/contracts.tp --function midpoint
taipanc --verify=midpoint examples/contracts.tp
```

[`@requires`와 `@ensures`](../docs/specification.md#함수-계약)를 붙인 일반 함수도
`hiss test --property`가 발견한다. 실행할 때 사전조건을 만족하는 입력만 `--cases`에 센다.
버린 입력이 100개와 요청 수의 10배 중 큰 값에 이르면 입력 부족으로 실패한다.
반례 축소 중에도 같은 사전조건을 적용한다. 재현 입력이 사전조건을 위반하면 이유를 출력한다.

JSON 모드는 소스별 보고서 배열을 출력한다. 각 보고서에 version 1, source, contracts를 담는다.
계약마다 name, status, message, path, line, column과 반례가 있으면 counterexample을 제공한다.
반례는 큰 정수를 정확히 보존하는 JSON 문자열이다. FAILED, EMPTY, UNKNOWN도 보고서를 출력하며
종료 코드는 1이다. 컴파일 오류나 일치하는 계약이 없으면 표준 오류를 확인한다.

`hiss verify`는 선택한 소스의 계약을 실행 파일 생성 없이 검사한다. CMake가 Z3의
`z3::libz3` 타깃을 찾으면 정적 검증을 빌드한다. Z3 없이도 실행 테스트는 쓸 수 있다.
생성한 프로그램에는 Z3가 필요하지 않다.

| 결과 | 의미 |
| --- | --- |
| `PROVED` | 허용 입력이 존재하며 모든 허용 입력에서 계약과 지원되는 산술 안전 검사가 성립한다. |
| `FAILED` | 조건 위반이나 산술 오류 등을 일으키는 구체적인 입력을 찾았다. |
| `EMPTY` | 사전조건을 모두 만족하는 입력이 없다. |
| `UNKNOWN` | 벡터, 반복문, 지원하지 않는 호출, 탐색 한도, 질의당 5초 제한, Z3 미설치 등으로 결론을 내리지 못했다. |

선택된 계약이 하나 이상이고 모두 `PROVED`일 때만 성공한다. 검증기는 호출한 함수의 계약을
가정하지 않고 본문을 따라간다. `FAILED`에 나온 JSON 배열은 그대로 재현 입력으로 쓸 수 있다.
예를 들어 중간값 구현을 `(lo + hi) // 2`로 바꾸면 다음 입력에서 덧셈이 넘친다.

```sh
hiss test examples/contracts.tp --function midpoint --replay '[1479553057,3635418752]'
```

## 포맷과 lint

`fmt`는 현재 parser가 지원하는 문법을 대상으로 한다. 블록 들여쓰기는 4칸,
개행은 LF, 마지막 개행과 공백·쉼표·연산자 배치를 정리한다. 주석과 문자열의
내용, 식의 순서와 token/block 구조를 보존한다. 주석 끝의 불필요한 공백은 제거한다.
여러 줄 호출의 키워드 인자와 연산자, 슬라이스, 포인터 타입, 단독 주석의 들여쓰기를 정리한다.
앞뒤 빈 줄은 없애고 본문에서 연속한 빈 줄은 하나로 줄인다.
타입 검사에 실패하는 코드도 구문이 유효하면 포맷할 수 있다.

`fmt --check`는 파일을 수정하지 않고 변경 내용을 diff로 표시하며 종료 코드 1을 반환한다.
일반 `fmt`는 같은 디렉터리의 임시 파일을 사용해 교체하고 권한을 보존한다.
포맷 중 원본 내용이 달라진 것을 발견하면 덮어쓰지 않는다.

`lint`는 frontend의 실제 symbol 분석을 이용한다. `TP1001`은 읽히지 않는 지역
변수·반복 변수, `TP1002`는 읽히지 않는 매개변수다. `_`로 시작하는 이름과
receiver인 `self`는 제외한다. 초기 검사는 binding 단위이며 CFG에 따른 dead-store
분석은 하지 않는다. 경고만 있으면 성공하고 `--deny-warnings`로 실패 처리할 수 있다.
`--no-deny-warnings`는 프로젝트의 실패 정책을 해제한다. `--allow TP1002`처럼
규칙을 지정하면 프로젝트의 허용 목록에 추가된다.

| 코드 | 검사 대상 |
| --- | --- |
| TP1003 | 같은 바인딩에 자기 자신을 다시 대입 |
| TP1004 | 사용하지 않은 식의 결과와 문자열 변환 결과 |
| TP1005 | 불리언 이름과 True 또는 False의 불필요한 비교 |
| TP1006 | 처리하거나 전달하지 않고 버린 표준 Result |

실패를 의도적으로 무시하면 `_ignored: auto = io.write_error(message)`처럼 명시할 수 있다.
컴파일러의 메모리·유효성 검사를 실행하려면 별도로 `hiss check`를 사용한다.

## 검증

```sh
cd hiss
go test ./...
go test -race ./...
go vet ./...
```

전체 CMake 테스트에는 실제 compiler/frontend 도구를 사용하는 `hiss_native`가
포함된다. build/run/check, 테스트 성공·실패·시간 제한, stale 실행 방지,
공백·세미콜론 경로, 증분·병렬 빌드와 출력 재사용, fmt의 검사·멱등성·실패 시 원본 보존,
lint 종료 상태를 검증한다. Go 테스트는 컴파일 프로세스의 실제 실행 구간 중첩,
순차 실행, 입력·런타임·컴파일러·출력 변조에 따른 무효화, 동시 빌드의 잠금과 취소를 검증한다.
