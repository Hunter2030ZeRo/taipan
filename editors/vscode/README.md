# Taipan for VS Code and VSCodium

`.tp` 파일의 구문 강조와 기본 편집, 코드 스니펫, Hiss 작업 템플릿을 제공한다.
구문 강조와 스니펫은 Hiss·LLVM 설치 없이 동작한다. 같은 VSIX를 VS Code와
VSCodium에 설치할 수 있으며 Marketplace나 Open VSX에 게시할 필요가 없다.

## 설치

두 편집기의 Extensions 메뉴에서 **Install from VSIX...**를 선택해
`taipan-0.4.0.vsix`를 설치한다. 또는 다음 중 사용하는 편집기의 명령을 실행한다.

```sh
code --install-extension taipan-0.4.0.vsix
codium --install-extension taipan-0.4.0.vsix
```

확장 ID는 기존과 같은 `taipan-lang.taipan`이다. `.tp` 파일을 열면 언어가
**Taipan**으로 표시된다. 설치 파일은 로컬 배포용이며 레지스트리에 게시하지 않는다.

## 언어 서버

신뢰한 작업 공간에서 로컬 `.tp` 파일을 열면 확장이 `hiss lsp`를 시작한다.
[Hiss와 taipan-fang 빌드](../../hiss/README.md#언어-서버)를 먼저 완료한다.
편집기가 Hiss를 찾지 못하면 설정에서 `taipan.hiss.path`에 실행 파일의 절대 경로를 지정한다.
예를 들어 `/path/to/taipan/build/hiss/hiss`처럼 인자 없이 적는다.

- 저장 전 오류와 lint 경고를 Problems에 표시한다. 호버로 추론 타입과 함수 시그니처를 확인한다.
- F12로 정의 이동, Ctrl+Space로 자동 완성, Format Document로 전체 문서 포매팅을 실행한다.
- 명령 팔레트에서 **Taipan: Restart Language Server**로 재시작한다.
  문제가 생기면 **Output → Taipan**을 확인한다. `taipan.lsp.enabled`로 자동 실행을 끌 수 있다.
- 신뢰하지 않은 작업 공간에서는 서버를 실행하지 않는다. 구문 강조와 스니펫은 계속 동작한다.
  여러 폴더를 한 창에서 열면 첫 폴더를 Hiss 프로젝트 탐색 기준으로 사용한다.

## 참조와 이름 변경

- **Shift+F12**로 참조를 찾고 **F2**로 이름을 변경한다. Fang은 열려 있는 문서의
  최신 내용과 작업 폴더 및 Hiss 프로젝트의 .tp 파일을 분석한다. 숨김 폴더와
  build, node_modules, target은 탐색하지 않는다.
- 같은 이름이어도 선언 위치가 다르면 따로 취급한다. 원본 함수명을 바꿀 때
  from 모듈의 명시적 별칭은 보존한다. 별칭에서 F2를 누르면 해당 파일에서만 바뀐다.
  변경안을 재분석해서 기존 참조가 다른 선언으로 연결되거나 타입 오류가 나면 중단한다.
- 프로토콜 요구사항, 해당 구현 메서드, 호출 중 어디서 **F2**를 눌러도 연결된 선언과
  호출을 한 번에 바꾼다. 제네릭의 프로토콜 제약도 추적한다. 하나의 메서드가 여러
  프로토콜을 충족하면 그 요구사항과 구현을 모두 포함한다. **Shift+F12**로 범위를
  미리 확인할 수 있다. 내장 시퀀스 프로토콜의 고정 메서드는 바꿀 수 없다.
- 테마에서 의미 강조를 지원하면 선언과 변경, 함수와 메서드, 매개변수와 필드 등이 구별된다.
  설정에서 `editor.semanticHighlighting.enabled`를 켜서 사용할 수도 있다.

## 메모리와 계약

전체 도구 체인이 필요하다. Taipan 파일과 Hiss.toml을 저장한 다음 실행한다.
편집하면 표시된 결과를 지운다. 새 결과가 필요할 때 명령을 다시 실행한다.

- 편집기 상단의 **Taipan: Explain Memory**는 현재 파일에 libmemprove 분석을 표시한다.
  함수의 할당 가능성과 정리 지점, 변수의 변경 가능성과 저장 위치, 경계 검사 방식을
  줄 끝에서 확인할 수 있다. 줄 위에 마우스를 올리면 별칭과 해제 계획 등 세부 사항이 보인다.
  **Taipan: Clear Memory Annotations**로 표시를 지운다.
- 계약이 있는 함수 위의 **Verify contract**를 클릭하면 Hiss가 해당 함수만 검증한다.
  PROVED는 증명 성공, FAILED는 반례 발견, EMPTY는 전제조건을 만족하는 입력이 없음,
  UNKNOWN은 판정 불가를 나타낸다. Z3 없이 빌드한 컴파일러도 UNKNOWN을 반환한다.
  반례와 판정 사유는 **Output → Taipan**에서 확인한다. 편집기의 CodeLens를 켜야 한다.

## 편집 기능

현재 Stage 0의 `struct`, `proto`, `enum`, `match/case`, `Optional[T]`, `[T]` 제네릭,
`@follows(...)`와 메모리 계약 attribute, 모듈 import, 정수·실수·문자열·char,
포인터와 `unsafe:` 문법을 강조한다. 주석 토글, 괄호·따옴표 짝 맞추기와
블록 들여쓰기도 제공한다. 서버가 꺼져 있어도 TextMate 규칙으로 구문을 강조한다.

Taipan 파일에서 다음 접두사를 입력한 뒤 **Insert Snippet**을 선택할 수 있다.
Tab 키로 이름·타입·본문을 이동하며 수정한다.

| 접두사 | 내용 |
| --- | --- |
| `tp-main` | `None`을 명시한 진입 함수 |
| `tp-def` | 매개변수와 반환형을 명시한 함수 |
| `tp-struct` | 구조체와 필드 |
| `tp-proto` | 프로토콜 메서드 요구사항 |
| `tp-follows` | `@follows(...)` 구조체 |
| `tp-test` | `@test`와 assert |
| `tp-generic` | `[T]` 제네릭 함수 |
| `tp-for` | range 반복문 |
| `tp-if` | 조건 분기 |

## Hiss 작업

1. Taipan 프로젝트 폴더를 연다.
2. 이 확장의 [templates/tasks.json](templates/tasks.json)을 프로젝트의
   `.vscode/tasks.json`으로 복사하거나 기존 tasks 목록에 병합한다.
3. Hiss가 PATH에 없으면 Settings의 **Taipan: Hiss Path**를 실행 파일의
   절대 경로로 설정한다. Taipan 저장소 자체에서는 예를 들어
   `/home/사용자/taipan/build/hiss/hiss`를 지정한다. 경로에는 인자나 따옴표를 넣지 않는다.
4. 실행할 `.tp` 파일을 저장하고 활성화한 뒤 **Tasks: Run Task**에서 Hiss 작업을 고른다.
   **Tasks: Run Build Task**는 기본 Hiss build 작업을 실행한다.

템플릿에는 `build`, `run`, `check`, `test`, `fmt --check`, `lint`가 있다.
`build/run`은 진입 파일을, `test`는 `@test` 함수가 있는 파일을 선택한다.
작업 템플릿은 현재 파일을 명시적으로 전달한다.
`fmt --check`는 변경 사항을 보여주고 파일을 수정하지 않는다. 실제 포맷을 적용할 때는
템플릿에서 `--check`를 제거하거나 터미널에서 `hiss fmt 경로.tp`를 실행한다.

작업은 현재 **저장된 파일**을 대상으로 Hiss를 별도 프로세스로 호출한다.
쉘 명령 문자열을 만들지 않으므로 공백·세미콜론이 포함된 파일 경로도 개별 인자로 전달한다.
Hiss의 기존 규칙대로 `taipanc`와 `taipan-tools`를 탐색한다. 필요하면 작업의 args에
`--compiler`, `--tools`, `--module-path`, `-I` 등을 추가한다.
`build/run`의 기본 출력은 소스와 같은 위치에서 `.tp`를 제거한 경로다.
작업 템플릿은 자동으로 설치하거나 실행하지 않으며 편집기의 Workspace Trust 규칙을 따른다.

컴파일·프런트엔드 오류와 `warning[TP1001]` 등의 lint 경고는 **Problems**에
파일·줄·메시지로 표시한다. 현재 CLI 열 번호는 UTF-8 바이트 기준이므로 Unicode
코드의 잘못된 열을 표시하지 않도록 줄 위치까지만 연결한다. LSP의 실시간 진단은 UTF-16 열까지 표시한다.
이름 변경, Test Explorer, 디버거 연결은 아직 구현하지 않았다.
Hiss의 실행 파일 생성은 현재 native Linux x86_64 ELF 범위다. 확장의 Windows 경로
처리 테스트가 Windows용 Taipan 컴파일러 지원을 의미하지는 않는다.

## 개발과 검증

개발·패키징 도구에는 Node.js 22 이상이 필요하다.

```sh
cd editors/vscode
npm ci
npm test
npm run package
```

TextMate·Oniguruma를 통한 실제 토큰 강조와 contribution/작업/진단 계약을 검사한다.
저장소의 `build/hiss/hiss`, `build/compiler/taipanc`, `build/frontend/taipan-tools`가
있으면 스니펫 기본 코드와 작업 템플릿을 실제 Hiss로 실행하는 검사도 진행한다.
도구가 없으면 해당 실행 검사 두 개를 건너뛰며 결과에 명시한다. 다른 빌드 트리는
`TAIPAN_REPO_ROOT`로 저장소 루트를 지정할 수 있다.

`npm run package`는 먼저 테스트를 실행한다. 테스트·개발 의존성은 VSIX에 포함하지 않는다.
별도 프로필에서 편집기를 실행해 검토할 수 있다.

```sh
code --new-window --extensionDevelopmentPath "$PWD"
codium --new-window --extensionDevelopmentPath "$PWD"
```

후속 구현 경계는 [DEVELOPING.md](DEVELOPING.md)에 정리했다.
기반은 [공식 contribution API](https://code.visualstudio.com/api/references/contribution-points)와
[Tasks](https://code.visualstudio.com/docs/debugtest/tasks)를 따른다.
