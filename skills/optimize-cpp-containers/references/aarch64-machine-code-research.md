# AArch64 머신 코드 최적화 연구

2026-11-25. C++23 컨테이너·문자열·ECS를 대상으로 조건 분기, SIMD 마스크, 레지스터 보존, 캐시 배치와 원자 연산을 조사했다. 같은 ARMv8-A 바이트 탐색에서 Clang과 GCC는 서로 다른 명령을 선택했다. 같은 `CSEL` 명령도 Cortex-A55와 Neoverse N2에서 처리율이 달랐다. 제품 판단에는 배포할 ISA, 실제 코어, 컴파일러, 호출자가 요구하는 결과를 함께 지정해야 한다. [재현용 C++ 소스](aarch64-codegen-probe.cpp) · [Arm Cortex-A55 가이드 v3.0, p.15](https://documentation-service.arm.com/static/5f1fe66bbb903e39c84d7d75#page=15) · [Arm Neoverse N2 가이드 r0p0, issue 3.0, p.17](https://documentation-service.arm.com/static/60ad18a5982fc7708ac1cde8#page=17)

## 실행 가능한 명령과 최적화할 코어

| 배포 대상 | 실행 시 확인할 사실 | 머신 코드에 주는 의미 |
| --- | --- | --- |
| Android `arm64-v8a` | Android의 64비트 Arm 기기는 모두 NEON을 지원한다. 같은 SoC에서도 실제 스레드가 실행된 코어와 주파수를 기록한다. | 128비트 NEON을 기본 경로로 사용할 수 있다. 추가 ISA를 사용하는 구현은 그 기능의 가용성을 확인한 뒤 호출한다. [Android NDK의 NEON 지원 범위](https://developer.android.com/ndk/guides/cpu-arm-neon) |
| AArch64 Linux | `getauxval(AT_HWCAP)`의 `HWCAP_SVE`, `AT_HWCAP2`의 `HWCAP2_SVE2`와 `HWCAP2_CSSC`는 각각 다른 기능이다. 현재 스레드의 SVE 길이(바이트)는 `prctl(PR_SVE_GET_VL) & PR_SVE_VL_LEN_MASK`로 얻는다. 먼저 호출 성공을 확인한다. | 공통 객체와 확장 전용 객체를 분리하고 기존 디스패치 경계에서 선택한다. SVE 지원 여부는 한 번 선택할 수 있고, 벡터 길이는 스레드별 설정을 따른다. [Linux ELF hwcaps](https://docs.kernel.org/arch/arm64/elf_hwcaps.html) · [Linux SVE ABI](https://docs.kernel.org/arch/arm64/sve.html) |
| Apple Silicon | Mach-O와 Darwin arm64 호출 규약을 따른다. 예를 들어 Apple은 `x18`을 예약하고 좁은 정수 인자의 확장을 호출자에게 맡긴다. 성능 코어와 효율 코어의 클록과 실행 특성도 다르다. | 배포 OS와 CPU를 지정해 Darwin용 바이너리를 검사한다. 기기 실행에서는 Instruments로 작업이 실행된 CPU와 병목을 확인한다. [Apple arm64 ABI](https://developer.apple.com/documentation/xcode/writing-arm64-code-for-apple-platforms) · [Apple WWDC25의 CPU 프로파일링 실습](https://developer.apple.com/videos/play/wwdc2025/308/) |

`-march`는 생성할 수 있는 명령 집합을, `-mtune`은 주어진 집합 안에서 비용·스케줄 선택에 쓸 코어 모델을 지정한다. `-mcpu`는 두 선택에 모두 영향을 준다. 아래 SVE 예제는 `-march=armv8-a+sve -mtune=neoverse-n2 -msve-vector-bits=scalable`로 빌드했다. Neoverse N2 자체의 SVE 길이는 128비트다. 같은 바이너리를 더 긴 벡터 길이에서 확인한 결과는 다른 SVE 구성에서의 기능 호환성을 보여준다. [GCC AArch64 옵션](https://gcc.gnu.org/onlinedocs/gcc/AArch64-Options.html) · [Arm N2 가이드, p.12](https://documentation-service.arm.com/static/60ad18a5982fc7708ac1cde8#page=12) · [Stephens 외, *The ARM Scalable Vector Extension*, IEEE Micro, 2017](https://arxiv.org/pdf/1803.06185v1)

## 조건식과 비트 해킹이 만들어 낸 명령

아래는 이 환경에서 C++23, `-O3 -fno-lto`로 컴파일한 **객체의 역어셈블리**다. 표는 반환 명령과 정렬 패딩을 제외하고, 실제 피연산자 순서가 결론에 영향이 없는 곳은 명령 이름만 표시한다. 선택 함수의 입력은 이미 계산한 두 `unsigned` 값과 `bool`이다. [조건식과 마스크의 원문](aarch64-codegen-probe.cpp)

| 입력과 타깃 | 조건식 `take_a ? a : b` | 같은 값을 선택하는 수동 비트 마스크 |
| --- | --- | --- |
| Clang 23.1.4, Linux ARMv8-A | `TST → CSEL` | `TST → CSEL` |
| GCC 16.2.0, Linux ARMv8-A | `TST → CSEL` | `AND → SUB → AND → MUL → ORR` |
| Clang 23.1.4, Darwin `apple-m1` | `CMP → CSEL` | `CMP → CSEL` |

Clang의 Linux `cortex-a55`, `cortex-a76`, `neoverse-n2` 타깃에서도 두 함수는 첫 명령부터 `RET`까지 같은 기계 바이트였다. GCC의 수동식은 분기 없이 실행되지만 연산과 의존 경로가 바뀌었다. 콜백, 널 검사, 범위 밖 로드를 건너뛰는 조건에는 선택되지 않은 경로의 평가 여부까지 계약에 들어간다. 정수 두 개를 고른 이 결과를 그 경로에 적용하려면 평가 시점도 보존해야 한다. [비트 연산과 if-conversion의 원리·반례](bit-hacks-and-simd-research.md)

**지연과 처리율을 서로 다른 질문에 사용한다.** 다음 표의 첫 두 열은 Arm의 코어별 가이드 값이다. 마지막 열은 이 환경에서 LLVM 23.1.4 `llvm-mca`로 계산했다. 같은 플래그와 입력 `x0, x1`을 읽고 서로 다른 목적지 `x4…x7`에 쓰는 독립 `CSEL` 네 개를 100번 반복한 모델이다. 연속된 선택의 결과가 다음 주소 입력이 되면 결과 지연이 누적되고, 독립 작업이 충분하면 처리율이 중요해진다. [Cortex-A55 명령 표](https://documentation-service.arm.com/static/5f1fe66bbb903e39c84d7d75#page=15) · [Neoverse N2 명령 표](https://documentation-service.arm.com/static/60ad18a5982fc7708ac1cde8#page=17) · [LLVM MCA의 모델과 한계](https://llvm.org/docs/CommandGuide/llvm-mca.html)

| 코어 | `CSEL` 결과 지연(사이클) | 독립 `CSEL` 처리율(명령/사이클) | LLVM 모델(사이클/4명령 블록) |
| --- | ---: | ---: | ---: |
| Cortex-A55 | 1 | 2 | 2.0 |
| Neoverse N2 | 1 | 4 | 1.0 |

Cortex-A55는 정수 명령을 순서대로 발행하고, 두 명령을 한 사이클에 발행할 수 있는 조합에도 제약이 있다. N2는 피연산자가 준비된 마이크로연산을 순서 밖에서 발행할 수 있다. 로드 결과를 바로 소비하는 루프라면 독립된 다음 원소의 주소 계산을 사이에 넣은 경우와 원래 순서를 비교한다. 언롤이 유효했는지는 해당 코어의 호출당 사이클과 실제 spill에서 확인한다. [A55 발행 규칙, pp.8–9](https://documentation-service.arm.com/static/5f1fe66bbb903e39c84d7d75#page=8) · [N2 발행 구조, p.13](https://documentation-service.arm.com/static/60ad18a5982fc7708ac1cde8#page=13)

**첫 비트 위치**도 ISA에 따라 달라졌다. 64비트 입력에서 0이면 64를 반환하는 함수가 ARMv8-A에서는 `RBIT X → CLZ X`, `-march=armv8-a+cssc`에서는 `CTZ X` 한 개로 컴파일됐다. 같은 Clang으로 Linux의 `std::countr_zero(unsigned long long)`도 두 설정에서 같은 명령열이 됨을 확인했다. 별도 인트린식 없이 표준 연산으로 의도와 0 입력 계약을 표현할 수 있는 사례다. [C++23 비트 계수 연산](https://timsong-cpp.github.io/cppwp/n4950/bit.count) · [Linux의 CSSC 기능 식별자](https://docs.kernel.org/arch/arm64/elf_hwcaps.html)

## NEON과 SVE에서는 반환값이 루프를 결정한다

**바이트가 하나라도 있는지** 묻는 예제에서 NEON은 16바이트를 `CMEQ`로 비교한다. 같은 `vmaxvq_u8(matches) != 0`를 Clang은 `ADDP → FMOV → CBNZ`로, GCC는 `UMAXV → UMOV → TST`와 조건 분기로 내렸다. Clang은 비교 결과의 각 바이트가 0 또는 255이고 최종 소비자가 참/거짓만 관찰한다는 성질을 활용할 수 있다. 임의 바이트 벡터의 최댓값 자체를 반환하는 함수는 그 값을 온전히 보존해야 한다. 같은 입력 로드에서도 Clang은 후위 증가 주소 지정인 `LDR Q1, [X0], #16`을, GCC는 `LDR Q31, [X0]`과 별도 주소 증가를 생성했다. 다음 연산이 벡터 선택이면 비교 결과를 벡터 레지스터에서 소비하고, 존재 여부만 반환하면 16개의 스칼라 위치 비트를 만드는 비용을 생략할 수 있다. [Arm NEON 인트린식 명세](https://arm-software.github.io/acle/neon_intrinsics/advsimd.html) · [두 컴파일러에 사용한 소스](aarch64-codegen-probe.cpp)

**첫 위치**가 필요하면 위치 복원 비용이 추가된다. Arm의 실제 `memchr` 구현은 32바이트 루프에서 두 비교를 합쳐 빠르게 일치 여부를 검사한 다음, 종료 블록에서 위치 정보를 만들고 `RBIT`·`CLZ`로 첫 바이트를 찾는다. 이 구현은 시작 주소를 정렬 경계로 내리는 라이브러리 전용 메모리 접근도 사용한다. C++ 부분 범위에 옮길 때는 제공된 읽기 가능 범위를 지켜야 한다. 위치가 `m`개 필요하면 마스크 생성, 벡터→스칼라 이동, `m`개 열거, 콜백 순서까지 함께 비교한다. [Arm optimized-routines의 고정 리비전, memchr.S](https://github.com/ARM-software/optimized-routines/blob/41e5ae54ce6eac3411cd7c51eb40068fbf187601/string/aarch64/memchr.S#L91-L136)

**SVE의 마지막 블록**에서는 남은 바이트로 활성 레인을 만들고 그 조건을 로드와 비교에 그대로 전달한다. 예제의 부호 없는 비교는 `WHILELO`, 로드는 `LD1B …, P0/Z`, 비교는 `CMPEQ`가 됐다. `svptest_any`를 쓴 소스에서 Clang은 `CMPEQ`가 설정한 조건 플래그를 재사용해 그 자리에 별도 `PTEST`를 생성하지 않았다. 포인터는 다음 블록이 있을 때만 벡터 길이만큼 전진한다. NEON 예제는 16바이트가 온전히 남은 구간을 처리한 뒤 스칼라로 마무리한다. [Arm SVE ACLE](https://arm-software.github.io/acle/main/acle.html) · [검사한 두 루프](aarch64-codegen-probe.cpp)

## 캐시 배치, 레지스터 압박과 공유 쓰기

**연속 접근과 gather의 가격.** Alappat 등은 Fujitsu A64FX에서 512비트 SVE로 배정밀도 값을 읽을 때 아래 역처리율을 보고했다. 단위는 사이클/명령이고 작을수록 많은 독립 명령을 처리할 수 있다. 여기서 단순 gather는 stride 0·1·2, 복합 gather는 더 큰 stride나 불규칙 패턴을 가리킨다. 별도의 연속 로드로 인덱스를 가져온 뒤 gather를 수행한 조합은 각각 3.5와 5.5사이클이었다. 인덱스 로드와 gather 사이에 주소 의존성이 생기므로 각 명령의 독립 처리율만 합치면 비용을 과소평가할 수 있다. [Alappat 외, *ECM Modeling and Performance Tuning of SpMV and Lattice QCD on A64FX*, §3.1 표 2](https://arxiv.org/pdf/2103.03013v2#page=5)

| A64FX SVE `LD1D` 형태 | 역처리율(사이클/명령) | 결과 지연(사이클) |
| --- | ---: | ---: |
| 연속 로드 | 0.5 | 11 |
| 단순 gather | 2.0 | ≥ 11 |
| 복합 gather | 4.0 | ≥ 11 |

**ECS 배치의 계산 예.** 캐시라인 64 B, 시작 주소 정렬, 엔티티 1,024개, stride 64 B를 가정하면 객체마다 플래그 1 B를 읽을 때 서로 다른 라인 1,024개(64 KiB)를 건드린다. 플래그만 연속된 바이트 열은 16라인(1 KiB), 이미 유효한 비트맵은 2라인(128 B)이다. 이는 해당 필드 접근이 건드리는 라인 수다. 실제 DRAM 전송량은 캐시 상태, 프리페치, 이어서 읽는 필드에 달렸다. 기존 AoS 필드도 같은 패스에서 소비하면 한 라인을 재사용할 수 있고, 비트맵에는 생성·갱신·무효화 비용이 든다. 실제 기기의 라인 크기, 부분 범위의 시작 오프셋, 프레임 내 재사용을 넣어 계산한다. [배치·정렬 대조 절차](machine-code-pmu.md#alignment-registers)

**레지스터에 남기는 값.** AAPCS64 기본 규약에서 `x19–x28`은 호출받은 함수가 보존하는 범용 레지스터이고, 기본 SIMD 규약에서 `v8–v15`는 하위 64비트만 보존하면 된다. 확장 벡터·predicate 인자나 반환값이 있는 SVE 호출에는 별도 보존 규칙이 적용된다. NEON 마스크나 누산기가 콜백을 가로질러 살아 있으면 호출자의 저장·재로드가 생길 수 있다. 최종 링크된 호출자의 `BL` 앞뒤와 `SP` 상대 로드를 확인하고, 언롤 전후의 독립 누산기 수·spill·코드 크기를 함께 센다. 콜백이 저장소를 변경하는 API에서는 포인터·길이가 유효한 구간만 재사용한다. [Arm AAPCS64, 범용·SIMD·확장 벡터 레지스터](https://github.com/ARM-software/abi-aa/blob/main/aapcs64/aapcs64.rst)

**여러 작업자가 같은 워드를 갱신할 때.** 별도 C++23 예제로 `std::atomic<unsigned>& w`에서 `return w.fetch_add(1u, std::memory_order_relaxed);`를 Clang 23.1.4로 컴파일했다. ARMv8-A에서 `-mno-outline-atomics`는 `LDXR → ADD → STXR`와 실패 시 재시도 분기를, `-moutline-atomics`는 `__aarch64_ldadd4_relax` 호출을 생성했다. `-march=armv8.1-a+lse`는 `LDADD`를 생성했다. 같은 캐시라인을 여러 코어가 쓰는 비용은 LSE에서도 남는다. ECS의 마스크가 그 상황이라면 작업자별 소유 범위와 합치는 비용을 비교한다. 이 예제의 `relaxed`는 카운터 자체만 다루는 계약이다. 상태 게시에 필요한 동기화는 원래 API 계약을 따른다. [GCC AArch64의 outline atomics 설명](https://gcc.gnu.org/onlinedocs/gcc/AArch64-Options.html#index-moutline-atomics)

## 실제 시스템에서 확인된 사례

- **Apple Silicon의 이진 탐색.** Apple의 WWDC25 실습에서 분기를 없앤 Swift 이진 탐색은 직전 분기 버전보다 약 2배 빨랐다. 그다음 같은 탐색 트리의 상단 노드를 연속 배치한 Eytzinger 버전은 분기 제거 버전보다 다시 약 2배 빨랐다. 대신 정렬 순서 전체 순회에는 불리한 배치다. 탐색만 빠르게 만든 뒤에도 실제 호출자가 순회·재구축에 쓰는 시간을 포함해야 하는 사례다. [Apple Instruments 실습, 이진 탐색의 메모리 배치와 대조 측정](https://developer.apple.com/videos/play/wwdc2025/308/?time=1767)
- **같은 128비트 NEON에서의 차이.** Afroozeh와 Boncz는 FastLanes의 정수 비트패킹 해제를 Apple M1과 AWS Graviton2(Neoverse N1) 등에서 비교했다. 같은 128비트 NEON을 쓰는 두 코어도 자료형과 비트 폭에 따라 처리량이 달랐고, 저자들은 M1이 노출된 독립 연산을 더 많이 겹쳐 실행한다고 해석했다. 논문의 입력 배치는 1,024개 값의 블록이다. HUD의 짧은 청크에 적용할 때는 끝 블록과 호출 고정비가 차지하는 비율을 다시 재야 한다. [Afroozeh·Boncz, *The FastLanes Compression Layout*, 2023, §3.1 그림 8](https://ir.cwi.nl/pub/32992/32992.pdf#page=8)

## 게임 프레임에서의 판정

1. 게임 화면과 HUD 입력을 고정하고, 엔티티 수·변경률·가시율·배치 순서를 기록한다. 변경률을 고정한 채 모든 패널이 보이는 장면과 완전 가림이 입증된 장면을 측정한다. 가시율을 고정한 채 변경이 몰리거나 흩어진 입력도 측정한다. 마스크 갱신, CPU 추출, 렌더 제출의 시간을 각각 기록하고 GPU 패스 타임스탬프와 전체 프레임 p50·p95를 보존한다. CPU와 GPU가 겹치는 프레임에서는 개별 시간의 합이 실제 프레임 시간과 다를 수 있다.
2. 같은 코어·빌드·입력의 기준과 후보를 교대로 잰다. Linux와 Android는 실제 코어와 사용 가능한 PMU 이벤트를 확인한 뒤 `cycles/op`, `instructions/op`, 분기 예측 실패/op, `L1D_CACHE_REFILL/op`를 비교한다. refill 하나만으로 L1 적중률을 계산할 수 없으며, 서로 다른 클러스터의 원시 계수기를 합산하면 코어별 결과를 잃는다. Apple은 Instruments의 CPU Profiler와 지원 기기의 CPU Bottlenecks로 실제 호출 스택과 병목을 연결한다. [Arm의 PMU 분석 안내](https://learn.arm.com/learning-paths/servers-and-cloud-computing/profiling-for-neoverse/performance-analysis-concepts/) · [Android simpleperf 명령](https://android.googlesource.com/platform/system/extras/+/refs/heads/main/simpleperf/doc/executable_commands_reference.md) · [Apple Instruments 실습](https://developer.apple.com/videos/play/wwdc2025/308/)
3. 모바일은 코어 종류, 클록·열 상태, 워밍업, 측정 지속 시간을 함께 기록한다. Android 고정 성능 모드는 변동을 줄이지만 열적 지속성을 보장하지 않는다. 짧은 커널 대조와 열이 안정된 실제 게임 세션을 따로 기록하면 순간적인 이득이 프레임 지연이나 소비 전력 개선으로 이어졌는지 판별할 수 있다. 에너지를 계측할 수 있는 기기에서는 같은 장면의 mJ/frame도 남긴다. [Android 고정 성능 모드의 조건](https://developer.android.com/games/optimize/adpf/fixed-performance-mode)

## 재현 명령과 검증 범위

2026-11-25의 x86-64 Linux 호스트에서 Clang/LLVM 23.1.4, AArch64 대상 GCC 16.2.0, QEMU 11.1.3을 사용했다. 아래 Bash 명령은 설치한 스킬의 예제를 임시 디렉터리에 빌드한다. Apple 대상은 SDK 독립적인 Mach-O 객체까지, Linux 대상은 ELF와 기능 실행까지 확인했다. 물리 Arm 기기의 시간·PMU·전력과 Lazen 게임 프레임은 이번 조사에서 미측정이다. [전체 C++ 예제와 페이지 경계 검사](aarch64-codegen-probe.cpp)

```bash
src="$HOME/.codex/skills/optimize-cpp-containers/references/aarch64-codegen-probe.cpp"
cd "$(mktemp -d)" || exit 1
opts=(-std=c++23 -O3 -ffreestanding -fno-lto)
linux_cc=(clang++ --target=aarch64-linux-gnu)
"${linux_cc[@]}" "${opts[@]}" -march=armv8-a -c "$src" -o v8.o
aarch64-linux-gnu-g++ "${opts[@]}" -march=armv8-a -c "$src" -o gcc-v8.o
"${linux_cc[@]}" "${opts[@]}" -march=armv8-a+cssc -c "$src" -o cssc.o
"${linux_cc[@]}" "${opts[@]}" -march=armv8-a+sve -mtune=neoverse-n2 \
    -msve-vector-bits=scalable -c "$src" -o sve.o
clang++ --target=arm64-apple-macos11 "${opts[@]}" -mcpu=apple-m1 -c "$src" -o m1.o
llvm-objdump -d --no-show-raw-insn v8.o gcc-v8.o cssc.o sve.o m1.o
for cpu in cortex-a55 neoverse-n2
do
    printf 'csel x%s, x0, x1, eq\n' 4 5 6 7 | llvm-mca -mtriple=aarch64 -mcpu="$cpu" -iterations=100
done

driver=(aarch64-linux-gnu-g++ -std=c++23 -O2 -static -march=armv8-a -DA64_RESEARCH_CHECK)
"${driver[@]}" "$src" v8.o -o verify-v8
"${driver[@]}" "$src" gcc-v8.o -o verify-gcc
"${driver[@]}" "$src" cssc.o -o verify-cssc
"${driver[@]}" -DA64_RESEARCH_SVE "$src" sve.o -o verify-sve
qemu-aarch64 -cpu cortex-a53 ./verify-v8
qemu-aarch64 -cpu cortex-a53 ./verify-gcc
qemu-aarch64 -cpu max ./verify-cssc
for vq in 1 2 4
do
    qemu-aarch64 -cpu "max,sve-max-vq=$vq" ./verify-sve
done
```

각 실행에서 조건 선택 32건, 0을 포함한 비트 위치 65건을 검사했다. 탐색 입력은 끝을 읽기 금지 페이지에 붙이고 길이 0–257마다 미발견과 모든 단일 일치 위치를 검사한 **33,411건**, 별도로 16바이트 블록의 모든 일치 패턴 **65,536개**다. SVE 실행은 같은 ELF에서 실제 스레드 길이 16·32·64바이트를 각각 확인했다. 이 검사는 해당 입력의 반환값과 버퍼 끝을 넘어 보호 페이지를 읽는 오류를 확인한다. 코어별 속도 비교에는 위의 실기기 측정이 필요하다.
