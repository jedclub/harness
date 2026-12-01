# 비트 해킹과 SIMD 분기 제거의 원리와 실측 근거

조사일 2026-11-25. **비트 해킹**(bit hacking, bit twiddling)은 정수의 비트 패턴을 이용해 계산하는 기법을 가리킨다. 조건 분기를 값의 선택으로 바꾸는 컴파일러 변환의 학술 용어는 **if-conversion**이다. SIMD에서는 원소별 비교 결과를 **레인 마스크**로 만들어 값을 선택하거나 연산에 참여할 원소를 지정한다. 한 루프에서 세 기법을 함께 쓸 수 있다. 아래 성능 수치는 각 논문의 저자가 해당 머신과 입력에서 측정한 값이다. [Warren, *Hacker’s Delight*, 2판](https://www.informit.com/store/hackers-delight-9780321842688) · [Allen 외, *Conversion of Control Dependence to Data Dependence*, POPL 1983](https://doi.org/10.1145/567067.567085) · [LLVM의 루프 벡터화와 if-conversion](https://llvm.org/docs/Vectorizers.html#if-conversion)

## 비트식이 실제로 줄이는 일

부호 없는 `unsigned` 워드 `x`에서 `x & (x - 1u)`는 가장 오른쪽의 1 하나를 지운다. 예를 들어 하위 8비트가 `10110000`이면 1을 뺀 값은 `10101111`이고, AND 결과는 `10100000`이다. 뺄셈은 가장 낮은 1과 그 아래 비트만 뒤집고, AND는 위쪽을 보존한다. 0에서도 부호 없는 뺄셈 규칙에 따라 결과는 0이다. 이 연산으로 비트를 세는 방법의 계보는 Wegner의 1960년 논문까지 확인된다. 당시 글은 출판 서지를 확인했고, 식과 구현은 Warren의 공개 견본 §2‑1과 Muła 등의 그림 4에서 대조했다. [Wegner, *A Technique for Counting Ones in a Binary Computer*](https://doi.org/10.1145/367236.367286) · [Warren, §2‑1](https://ptgmedia.pearsoncmg.com/images/9780321842688/samplepages/0321842685.pdf#page=18) · [Muła 외, 그림 4](https://arxiv.org/pdf/1611.07612v9#page=3)

이미 만들어진 워드 마스크에서 인덱스가 필요하면, 마스크가 0이 아닐 동안 `std::countr_zero(mask)`로 다음 위치를 얻고 가장 낮은 1을 지운다. 1이 *m*개면 정확히 *m*개를 낮은 인덱스부터 방문한다. 루프 종료 검사는 남는다. 첫 위치만 필요하면 첫 비트에서 끝낼 수 있고, 개수만 필요하면 `std::popcount(mask)`가 의도를 직접 표현한다. 빈 마스크에서 `std::countr_zero`의 반환값은 워드의 비트 수이므로 원소 인덱스로 사용하기 전에 빈 경우를 처리한다. [C++23 최종 작업 초안, 비트 개수 연산](https://timsong-cpp.github.io/cppwp/n4950/bit.count)

값을 선택하는 문제는 계산이 다르다. 이미 계산된 두 `unsigned` 값 `a`, `b`와 `bool p`에 대해 `m = 0u - unsigned(p)`는 전 비트가 1이거나 0인 마스크다. `(a & m) | (b & ~m)`는 `p ? a : b`와 같은 값을 준다. 컴파일러도 조건식을 스칼라 조건부 이동이나 벡터 선택으로 바꿀 수 있다. Allen 등은 이를 제어 의존성을 데이터 의존성으로 바꾸는 과정으로 설명한다. 소스에서 `if`를 지워 얻는 이득은 동일 옵션으로 링크한 호출 루프의 명령과 실행 시간에서 판별할 수 있다. [Allen·Kennedy, *Automatic Translation of FORTRAN Programs to Vector Form*, §6](https://rsim.cs.uiuc.edu/arch/qual_papers/compilers/allen87.pdf) · [LLVM Loop Vectorizer](https://llvm.org/docs/Vectorizers.html#if-conversion)

이 동등성은 **값을 만드는 과정**까지 자동으로 확장되지 않는다. C++ 조건식은 선택한 피연산자만 평가한다. 두 콜백을 먼저 호출하면 부작용이 달라지고, 짧은 버퍼를 벡터 폭만큼 먼저 읽으면 나중에 마스크를 씌워도 이미 범위 밖을 읽었을 수 있다. LLVM의 masked load는 비활성 레인의 메모리 접근을 억제한다. 꼬리 처리는 그 계약을 보장하는 로드나 범위 안의 스칼라 처리로 비교해야 한다. [C++23 최종 작업 초안, 조건 연산자](https://timsong-cpp.github.io/cppwp/n4950/expr.cond) · [LLVM Language Reference, masked load](https://llvm.org/docs/LangRef.html#llvm-masked-load-intrinsics)

## 실험에서 선택이 뒤집힌 조건

### 조건의 성공 확률과 조기 종료

Kenneth A. Ross는 메모리에 있는 레코드에 네 조건을 적용하면서 각 조건이 참일 확률을 바꿨다. 750 MHz Pentium III 실험에서 참이 드물면 첫 실패에서 남은 검사를 생략하는 코드가 빨랐다. 중간 구간에서는 모든 조건을 계산하고 마지막에 한 번 분기한 코드가, 참이 흔한 구간에서는 결과 인덱스를 매번 쓰고 채택된 경우에만 출력 위치를 전진시킨 코드가 빨랐다. 같은 데이터형과 조건식에서도 조기 종료로 절약하는 연산과 무조건 쓰기의 비용이 달라졌다. [Ross, *Selection Conditions in Main Memory*, ACM TODS, 2004, 그림 1](https://www.cs.columbia.edu/~kar/pubsk/selcondsTODS.pdf#page=8)

### 분기 예측과 다음 메모리 접근

Khuong과 Morin은 Core i7‑4790K에서 정렬된 32비트 정수 배열에 균일 무작위 질의 200만 개를 실행했다. 원소 65,536개에서는 측정 하네스 비용을 제외한 조건부 이동(`cmov`) 버전이 분기 버전보다 약 2배 빨랐다. 배열이 2²²개를 넘자 소프트웨어 프리페치가 없는 같은 비교에서 분기 버전이 앞섰다. 저자들은 예측된 경로의 다음 로드를 CPU가 일찍 시작하는 효과를 원인으로 제시하고 프리페치를 추가한 대조 실험으로 조사했다. 조건부 이동은 잘못된 분기 예측을 줄이는 동시에, 비교 결과가 나올 때까지 다음 주소 계산을 기다리게 할 수 있다. [Khuong·Morin, *Array Layouts for Comparison-Based Searching*, ACM JEA, 2017, §3.1.3–3.1.4 및 그림 6–8](https://arxiv.org/pdf/1509.05053v2#page=19)

### 같은 CPU에서 입력 길이로 달라지는 SIMD 손익

Muła·Kurz·Lemire는 Core i7‑4770(Haswell), GCC 5.3, `-O3 -march=native`, 터보 비활성 상태에서 무작위 비트 배열의 전체 1 개수를 셌다. 아래 값은 단일 스레드 500회 중 최솟값이고, 단위는 **64비트 입력 워드당 사이클**이다. AVX2 Muła 구현은 4비트 단위의 1 개수를 레지스터 안의 표에서 셔플로 구해 합산한다. [*Faster Population Counts Using AVX2 Instructions*, The Computer Journal, 2018, §5 및 표 3](https://arxiv.org/pdf/1611.07612v9#page=9)

| 입력 크기 | 스칼라 하드웨어 POPCNT | AVX2 Muła |
| --- | ---: | ---: |
| 256 B | **1.12** | 1.38 |
| 64 kB | 1.01 | **0.69** |

### 실제 파서와 Arm 문자열 처리

Langdale과 Lemire의 simdjson은 64바이트 블록에서 구조 문자 등의 위치를 비트셋으로 표시하고, 그 비트를 인덱스로 풀어낸다. 저자들은 1비트씩 지우는 단순 루프와 여덟 인덱스씩 풀어 쓰고 실제 개수만큼 진행하는 구현을 교체해 파싱 1단계를 측정했다. `twitter` 입력은 **1.14 → 0.90 사이클/입력 바이트**, `github events`는 **0.74 → 0.74**였다. 저자들이 보고한 측정 표준오차는 약 0.02 사이클/바이트다. 이 구현은 미리 확보한 출력 공간에 여분의 인덱스를 쓸 수 있다. 같은 전개를 이벤트 콜백에 쓰려면 실제 항목만 호출하고 순서를 보존해야 한다. [*Parsing Gigabytes of JSON per Second*, The VLDB Journal, 2019, §3.1.4 그림 6](https://arxiv.org/pdf/1902.08318v7#page=9) · [기법 하나만 교체한 표 12](https://arxiv.org/pdf/1902.08318v7#page=20)

Lemire와 Muła는 유효성 검사까지 포함하는 UTF‑8 → UTF‑16 변환을 Arm과 x86에서 비교했다. 한국어 `lipsum` 입력에서 Apple M1의 ICU와 저자 구현은 각각 **0.39와 0.76 Gchar/s**, AMD EPYC 7262에서는 **0.48과 0.97 Gchar/s**였다. Gchar/s는 초당 10억 유니코드 문자다. 이 측정에는 분류·셔플·출력까지 들어간다. 코어와 컴파일러, ICU 버전도 서로 달라 각 머신 안에서 같은 작업을 비교하는 근거로 읽을 수 있다. [*Transcoding Billions of Unicode Characters per Second with SIMD Instructions*, Software: Practice and Experience, 2022, 표 3·6](https://arxiv.org/pdf/2109.10433v3#page=16)

## Lazen의 컨테이너와 ECS에서 확인할 가설

- **청크의 변경 마스크가 이미 있다면** 변경 원소만 순서대로 열거하는 경로와 연속 순회를 비교한다. 변경률 0%와 100%를 양 끝에 두고, 같은 변경률에서도 항목이 몰린 입력과 흩어진 입력을 따로 잰다. 프레임마다 마스크를 새로 만들거나 유지해야 한다면 그 시간과 추가 바이트를 포함한다. 가시성 컬링을 시험할 때는 변경률을 고정하고, 모든 패널이 보이는 장면과 일부 패널의 완전 가림이 입증된 장면에서 각각 켜고 끈다.
- **공개 함수의 호출 비용으로 판정한다.** 같은 출력·순서·조기 종료를 보존한 조건식, 컴파일러 자동 벡터화, 수동 마스크 버전을 같은 입력으로 비교한다. 실제 배포 코어에서 호출당 시간과 사이클을 먼저 재고, 최종 어셈블리와 호출당 분기 예측 실패·L1D 미스·레지스터 spill로 차이를 좁힌다. 짧은 길이와 비정렬 꼬리도 포함한다. [ISA별 마스크·어셈블리·PMU 실무 절차](machine-code-pmu.md#simd-masks)
- **GPU 셰이더에서는 같은 실행 그룹 안의 조건 분포를 본다.** 예를 들어 NVIDIA SIMT에서는 워프 안 스레드들이 서로 다른 경로를 택하면 각 경로의 명령을 실행해야 한다. UI 셰이더의 변경은 실제 백엔드에서 같은 장면의 GPU 패스 시간으로 확인한다. 위 논문의 CPU 수치는 이 프레임 시간의 측정값으로 환산할 수 없다. [NVIDIA CUDA C++ Best Practices Guide, Branching and Divergence](https://docs.nvidia.com/cuda/cuda-c-best-practices-guide/index.html#branching-and-divergence)
