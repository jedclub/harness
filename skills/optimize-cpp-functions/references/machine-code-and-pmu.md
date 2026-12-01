# C++ 함수의 기계어와 PMU 분석

## 최종 호출자에서 병목을 찾는다

1. 실제 빌드의 CPU 모델과 코어 종류, target triple, ISA 옵션, 표준 라이브러리, 최적화·LTO/PGO, 실행 파일 해시를 고정한다. 핫 호출자와 인라인된 본문, hot path·오류·꼬리의 실제 분기 목적지를 찾는다.
2. 기준과 후보를 같은 논리 단위로 나눠 읽는다. 반복당 load/store·바이트·주소 계산·분기·호출·spill/reload를 세고, 호출·선행 피연산자·메모리 의존이 만드는 임계 경로를 표시한다. 기계어 표에는 폭과 레지스터/메모리 피연산자, 주소 모드, µops, 지연, 역처리율, 실행 자원, 다음 의존 명령을 적는다. 실행 빈도가 다른 경로에는 해당 입력 분포를 붙인다.
3. Clang에서는 기존 최적화 플래그에 `-Rpass=loop-vectorize -Rpass-missed=loop-vectorize -Rpass-analysis=loop-vectorize`를 붙여 벡터화·별칭 검사·꼬리 경로를 찾는다. 분석 결과를 최종 링크된 호출자에서 확인한다. [LLVM 벡터화 진단](https://llvm.org/docs/Vectorizers.html#diagnostics)

~~~sh
llvm-nm -n --defined-only "$release_exe"
llvm-objdump -d --demangle --disassemble-symbols="$mangled_symbol" "$release_exe"
llvm-mca -mtriple="$target_triple" -mcpu="$cpu_model" -iterations=100 \
  -instruction-info -resource-pressure -timeline "$hot_block_asm"
~~~

`hot_block_asm`에는 같은 Release의 기계어로 확인한 반복 블록을 넣는다. 여러 후보의 블록당 처리 원소 수를 맞춰 cycles/op 추정치로 환산한다. `Block RThroughput`은 반복 간 의존을 제외한 자원 모델이다. 모델이 예측한 병목은 실제 실행 구간에서 확인한다. [LLVM 머신 코드 분석기](https://llvm.org/docs/CommandGuide/llvm-mca.html)

## 실행을 겹치고 레지스터 수를 맞춘다

- **의존과 자원.** 반복 간 의존 고리의 지연을 독립 블록 수로 나눈 시간과, 각 실행 자원의 블록당 수요를 사이클당 용량으로 나눈 시간을 비교한다. 정수·벡터 경로가 주소 생성, load/store, 셔플 또는 프런트엔드를 공유하면 수요를 합산한다. 여러 포트가 한 명령을 실행할 수 있으면 배분을 고려한다.
- **블록 깊이.** 한 누산 의존의 지연이 4사이클이고 새 블록을 2사이클마다 시작할 수 있다는 가설이라면 독립 누산기 두 개부터 비교한다. 같은 연산량과 벡터 폭의 대조군을 두고, 더 깊은 언롤 후보에 생긴 스택 접근·코드 크기·꼬리 시간까지 잰다. 부동소수점 누산의 결합 순서와 FMA 사용은 호출 계약에 맞춘다.
- **스칼라와 SIMD.** 현재 블록의 SIMD 마스크를 스칼라로 소비하는 동안 독립 주소의 다음 블록을 로드·비교할 수 있는지 본다. 같은 작업량의 순차 배치와 대조하고, 인라이닝 후 스칼라로 쓴 코드가 실제로 어느 실행 자원을 사용하는지 확인한다. 검증 실패로 조기 반환하거나 콜백이 뒷부분을 바꿀 수 있으면 선행 로드의 범위·시점도 계약에 포함한다.
- **전체 호출.** 기준 호출 시간 중 변경 범위의 비율이 `f`, 범위 가속이 `s`라면 나머지 작업이 동일할 때 예상 시간 비율은 `(1 − f) + f/s`다. 디스패치·입력 준비·변환·결과 병합의 추가 시간을 기준 호출 시간으로 나눠 더하고, 전체 호출의 실측 시간 비율과 대조한다.

## 조건과 ISA를 해당 CPU에 맞춘다

두 값이 이미 계산됐거나 두 경로를 모두 계산해도 부작용·실패·조기 종료 계약이 유지될 때 조건부 이동·마스크 선택을 비교한다. 첫 위치는 비어 있지 않은 마스크에서 가장 낮은 비트를 찾고, 개수는 popcount를 쓴다. 희소 순회는 unsigned 마스크에서 최하위 설정 비트를 한 번씩 제거한다. 선행 범위 검사·0으로 나누기 방지·예외·콜백 순서가 관찰되면 필요한 조건을 유지한다. 데이터 분포를 고정하고 마스크 명령과 앞당긴 작업이 분기 실패 감소를 상쇄하는지 잰다.

| 대상 | 최종 호출 루프에서 비교할 것 |
| --- | --- |
| x86-64 SSE2·AVX2 | 실제 CPU별 로드·스토어와 셔플 자원을 확인한다. AVX2 `VPSHUFB`의 128비트 단위 셔플, 벡터에서 스칼라로 넘기는 마스크, gather의 주소 분산과 비용을 확인한다. 꼬리와 호환 경로까지 포함한다. [Clang AVX2 인트린식](https://clang.llvm.org/doxygen/avx2intrin_8h.html) · [AMD Family 17h 최적화 가이드](https://docs.amd.com/v/u/en-US/55723_3.01_PUB) |
| x86-64 AVX-512 | 필요한 하위 확장과 OS 벡터 상태를 확인한다. 선택한 명령의 마스크 로드·스토어 범위, 실제 처리 폭과 주파수의 영향을 AVX2 경로와 비교한다. [Intel 최적화 매뉴얼](https://www.intel.com/content/www/us/en/developer/articles/technical/intel64-and-ia32-architectures-optimization.html) |
| Arm64 NEON·SVE | NEON 고정 폭에서 연속 로드·재배열을 비교한다. SVE는 활성 벡터 길이와 유효 lane predicate로 루프와 꼬리를 처리하고 실제 실행 코어에서 잰다. [Arm ACLE](https://arm-software.github.io/acle/main/acle.html) |
| Wasm SIMD128 | 제품 엔진·버전에서 생성한 호스트 코드를 확인하고 load·shuffle·벡터 및 스칼라 경계 비용을 비교한다. [WebAssembly 벡터 명령 명세](https://webassembly.github.io/spec/core/syntax/instructions.html#syntax-instr-vec) |

정렬은 할당뿐 아니라 부분 범위 시작 주소와 다음 반복 stride로 증명한다. `std::assume_aligned`는 보장된 포인터에만 사용하고 반환한 포인터에서 로드한다. 완전하지 않은 블록은 유효한 범위의 스칼라 꼬리 또는 해당 명령이 실제 메모리 접근을 억제하는 마스크로 처리한다. 캐시라인·페이지 경계를 교차하는 경우와 작은 비정렬 입력을 포함한다. [C++ 포인터 정렬 전제](https://eel.is/c++draft/ptr.align)

지원 ISA는 기존 빌드 설정이나 백엔드별 타깃 속성으로 한정한다. 정적 정책은 타입·기능 매크로로 선택하고 필수 ISA 옵션의 충돌을 빌드에서 검출한다. 런타임 디스패치는 CPU·OS가 실행할 수 있는 백엔드를 선택한다. 별도 번역 단위와 LTO를 포함해 최종 링크에서 기본 경로, 선택 지점, 함수 경계의 명령과 호출 규약을 검사한다. 각 경로에 같은 정상·경계·실패 입력을 준다.

## 하드웨어 계수기를 같은 구간에서 비교한다

| 지표 | 근거 연결 |
| --- | --- |
| 실행 시간, cycles/op, instructions/op | 같은 성공·실패를 포함한 논리 연산 수로 정규화한다. 평균과 분포 또는 유효한 paired 비교를 저장한다. |
| IPC | 같은 범위와 패스에서 수집한 retired instructions/cycles를 사용한다. 명령 수와 시간 변화도 확인한다. |
| Branch miss와 적중률 | 같은 패스의 branches와 branch misses를 사용하고 miss/op와 함께 본다. 분기 제거 비용과 실제 조기 종료 이득을 시간으로 확인한다. |
| L1D, L1I, TLB | 가능하면 miss·refill·walk/op를 따로 기록한다. 대응하는 access와 miss가 같은 모집단일 때 해당 적중률을 계산한다. MPKI는 같은 패스의 miss와 instructions를 사용한다. |

같은 코어·입력·실행 파일·본문 창에서 분리한 묶음을 수집한다. 스레드 범위, 이벤트 정의, 스케줄된 비율, multiplexing, 본문 길이를 확인한다. 실행률이 낮으면 분자·분모를 한 묶음에 두고 동시 이벤트 수만 줄인다. 짧은 본문은 계약이 허용하는 경우 한 계측 창 안의 반복을 늘려 완료 연산 수를 다시 검증한다. 명령 주소에 귀속하는 결론에는 해당 주소를 지원하는 샘플 이벤트와 표본 범위를 명시한다. [Linux perf 계수기 스케줄링](https://www.man7.org/linux/man-pages/man2/perf_event_open.2.html#DESCRIPTION)
