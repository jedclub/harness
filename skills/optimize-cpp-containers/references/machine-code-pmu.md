# 머신 코드와 PMU로 병목 판별하기

## 링크된 루프에서 명령 비용을 구한다

1. CPU 모델·마이크로아키텍처, ISA, 타깃 triple, 컴파일러와 표준 라이브러리 버전, 최적화·LTO·PGO 설정, 실행 파일 해시를 남긴다. 실제 호출이 인라인되면 벤치마크 참가자나 제품 호출자의 역어셈블리에서 루프 시작·종료와 빠른 경로·폴백을 찾는다. 아래 명령에서 변수는 그 빌드의 실제 값으로 채운다.

   ```sh
   llvm-nm -n "$bench_exe"
   llvm-objdump -d --disassemble-symbols="$caller_symbol" "$bench_exe"
   ```

2. 기준과 후보의 **반복당** 작업을 나란히 적는다. 예컨대 `owner → payload 포인터 → 바이트`는 두 번째 로드가 첫 번째 결과를 기다린다. 카운터 갱신, 주소 계산, 종료 조건, 불필요한 store/load, 나머지 원소 처리와 호출 경계의 spill/reload를 찾는다. 분기마다 실제로 방문하는 블록과 처리하는 원소 수가 다르면 따로 센다.
3. 중요한 명령은 CPU 모델과 **정확한 명령 형태**(폭, 레지스터/메모리 피연산자, 주소 모드)를 맞춰 표로 작성한다. 열은 `명령·피연산자 | µops | 의존 지연(cycles) | 역처리율(cycles/instruction) | 사용 자원 | 다음 의존 명령`이면 충분하다. 지연은 의존 결과가 준비되는 시간이고 역처리율은 독립 명령을 연속 발행할 때의 비용이다. 루프의 하한은 반복 간 의존 사슬과 프런트엔드·실행 포트·load/store 대역폭 중 가장 긴 제한으로 추정한다. 같은 x86 명령도 CPU가 바뀌면 해당 CPU의 측정값을 다시 찾는다. [uops.info 측정 자료](https://uops.info/)
4. 지원되는 CPU 모델이면 같은 컴파일 옵션으로 얻은 어셈블리에서 관심 블록을 추출해 `llvm-mca`에 넣는다. 추출한 명령·피연산자·순서를 최종 바이너리와 대조한다. `Block RThroughput`, 타임라인, 자원 사용량은 **모델 추정치**로 기록한다. 캐시 계층, 실제 주소와 분기 예측 효과는 하드웨어에서 측정한다. [LLVM llvm-mca 설명서](https://llvm.org/docs/CommandGuide/llvm-mca.html)

   ```sh
   llvm-mca -mtriple="$target_triple" -mcpu="$cpu_model" -iterations=100 \
     -instruction-info -timeline -resource-pressure "$loop_asm"
   ```

<a id="pipeline-overlap"></a>

## 한 코어에서 독립된 블록의 실행을 겹친다

제네릭 C++은 소스 표현이다. 컴파일러는 같은 식을 스칼라 정수, SIMD 또는 둘 사이의 이동으로 구현할 수 있다. 예를 들어 `unsigned` 인자에 `std::popcount`를 적용하는 함수를 Clang 23.1.4, C++23 `-O3`로 역어셈블했다. x86-64 `-mpopcnt`는 정수 `POPCNT`, AArch64 `-march=armv8-a`는 `FMOV → CNT V0.8B, V0.8B → ADDV → FMOV`, `-march=armv8-a+cssc`는 정수 `CNT W0, W0`를 생성했다. 인라인 후에는 입력과 결과가 머무는 레지스터가 달라질 수 있으므로 실제 호출자에서 어느 자원을 쓰는지 다시 본다.

1. **겹칠 수 있는 작업을 찾는다.** 블록 하나의 `로드 → 벡터 비교 → 마스크 추출 → 스칼라 소비`에서 각 결과의 사용처를 표시한다. 레지스터 리네이밍으로 이름 재사용에 따른 의존을 풀어도 같은 블록의 소비는 추출을 기다린다. 다음 블록의 주소·비교가 독립이면 이전 소비와 겹칠 수 있다. 제조사 코어 가이드에서 스칼라 ALU, 벡터 정수 ALU, FP/FMA, 셔플, AGU, load/store, 해당하는 행렬 유닛과 프런트엔드 중 두 코드 경로가 공유하는 자원을 찾는다. 언롤 전후의 디코드 병목과 spill/reload를 확인한다. 제네릭 기본 경로를 대조군으로 두고 선택한 백엔드가 각 원소를 한 번 처리하도록 구성한다. [Intel 최적화 매뉴얼](https://www.intel.com/content/www/us/en/developer/articles/technical/intel64-and-ia32-architectures-optimization.html) · [AMD Family 17h 가이드](https://docs.amd.com/v/u/en-US/55723_3.01_PUB) · [Arm Neoverse N2 명령 특성 표](https://documentation-service.arm.com/static/60ad18a5982fc7708ac1cde8#page=15)
2. **블록을 몇 개 동시에 진행할지 계산한다.** 같은 크기의 블록 하나를 기준으로, 각 반복 의존 고리의 총 지연을 그 고리가 걸치는 블록 수로 나눈다. 각 자원도 블록당 수요를 사이클당 용량으로 나눈다. 같은 포트를 공유하는 수요는 합산하고, 여러 포트 중 하나를 쓸 수 있는 작업은 가장 바쁜 포트의 부하가 최소가 되도록 한 번씩 배분한다. 의존과 자원 비용 중 가장 큰 값이 정상 상태에서 새 블록을 시작할 간격의 낙관적 하한(사이클/블록)이다. 블록당 누산 갱신이 한 번이고 독립 누산기로 결과를 합쳐도 계약이 같다면, 갱신 지연 `L`을 목표 간격 `I`로 가리는 데 적어도 `ceil(L/I)`개가 필요하다. 예컨대 4사이클 지연에 2사이클/블록이 목표면 두 개부터 시험한다. 메모리 대역폭이 이미 한계면 블록당 이동 바이트를 줄이는 쪽을 먼저 검토한다. [LLVM의 부분 언롤 비용 모델](https://llvm.org/docs/Vectorizers.html#partial-unrolling-during-vectorization)
3. **시작·반복·마무리 비용을 모두 포함한다.** 아래는 일치 바이트의 *개수*를 구할 때 완전한 블록만 세는 C++23 후보다. `mask_at(i)`는 범위 안의 독립 블록을 읽고 원소당 한 비트인 unsigned 정수 마스크를 돌려준다. 첫 마스크를 준비하고, 반복에서는 다음 마스크 생성과 이전 마스크 소비를 함께 노출한다. 마지막 마스크를 소비한 뒤 호출자가 남은 바이트를 한 번 처리한다. 블록 사이의 상태는 지역 값으로 전달하고, 최종 코드에서 호출·중간 저장·재로드가 남는지 확인한다. 임시 배열이 필요한 후보는 그 배열을 쓰고 읽는 바이트까지 비용에 넣는다.

```cpp
#include <bit>
#include <cstddef>

constexpr std::size_t count_full_blocks(std::size_t blocks, const auto& mask_at)
{
    if (blocks == 0)
        return 0;

    auto pending = mask_at(std::size_t{0});
    std::size_t matches = 0;
    for (std::size_t i = 1; i < blocks; ++i) {
        const auto next = mask_at(i);
        matches += static_cast<std::size_t>(std::popcount(pending));
        pending = next;
    }
    return matches + static_cast<std::size_t>(std::popcount(pending));
}
```

첫 일치에서 끝나거나 콜백이 입력을 바꿀 수 있는 API는 읽기 시점·반환 순서·부작용까지 보존할 수 있는 작업만 앞당긴다. 부분 범위의 끝, 입력과 출력의 별칭, 재결합으로 부동소수점 반올림이 달라지는 누산도 같은 기준으로 판단한다.

**같은 연산을 서로 다른 입력에 배분하는 방법도 시험한다.** 두 경로가 같은 결과 계약을 구현하고 독립 실행 자원이 남는 코어라면, 한 반복 안에서 겹치지 않는 연속 입력 구간을 SIMD와 제네릭 스칼라 코드에 각각 맡길 수 있다. 같은 입력·클록에서 단독 처리율이 각각 `Rv`, `Rs`(원소/사이클)이고 공유 자원 경합이 없다고 가정하면, `nv + ns = n`개를 처리하는 정상 상태 시간은 `max(nv/Rv, ns/Rs)`사이클로 추정한다. 두 완료 시간을 맞추는 `nv:ns ≈ Rv:Rs`를 벡터 폭에 맞춰 반올림한 배분부터 비교한다. 최종 루프에서 제네릭 구간이 자동 벡터화되어 같은 포트를 쓰는지 확인하고, 결과 병합·순서 복원·꼬리 비용을 포함한다. 실행 코어가 보장되면 루프 밖에서 그 코어의 배분을 선택하고, 코어 이동이 가능한 스레드는 배포 코어의 대표 분포에서 검증한 정책을 쓴다.

**순서의 효과와 제품 이득을 각각 측정한다.** 순서만 비교할 때는 입력, 각 경로의 작업량, 블록 폭, 언롤 수, 연산·로드 수와 꼬리가 같은 자연스러운 순차 루프를 사용한다. 양쪽 모두 컴파일러 스케줄링과 코어의 비순차 실행을 허용한다. 제품 비교에는 기존 최선의 제네릭·자동 벡터화 또는 ISA 전용 경로를 포함한다. 개수만 필요하면 끝까지 벡터에서 누산하는 구현도 유효한 대조군이다. 제품의 최종 루프와 배치까지 같으면 동일 코드로 판정한다.

빈 입력, 완전한 블록 1개·2개와 그 전후 길이, 긴 입력의 캐시 상주·비상주 조건에서 같은 코어로 교대 측정한다. 전체 호출의 ns/op와 cycles/입력 바이트(빈 입력은 ns/op), spill/reload와 코드 크기를 대조한다. `llvm-mca`의 `Block RThroughput`은 반복 간 의존을 제외한 자원 모델 값이다. 타임라인에서 피연산자를 기다리는 구간을 찾고, 해당 코어가 제공하는 실행 유닛·프런트엔드·메모리 정체 PMU 이벤트로 실제 병목을 좁힌다. 파이프라인 깊이를 늘려도 전체 호출 이득이 측정 잡음 안이거나 짧은 입력의 회귀 기준을 넘으면 마지막으로 검증한 단순한 구성을 유지한다. [LLVM 머신 코드 분석기](https://llvm.org/docs/CommandGuide/llvm-mca.html)

## 원인에 맞는 대조군을 고른다

예를 들어 첫 불일치 바이트를 찾는 AVX2 후보라면 32바이트가 온전히 남은 구간에서 벡터 비교로 일치 마스크를 만든다. 불일치 마스크가 있으면 가장 낮은 비트 위치로 결과를 복원한다. 대소문자를 무시하는 계약이면 양쪽 구현에 같은 문자 접기 규칙을 적용한다. 남은 바이트는 유효 범위 안에서 처리한다. 길이 31·32·33바이트, 첫 바이트·마지막 바이트 불일치, 완전 일치를 각각 재면 벡터 준비비·꼬리 처리·조기 종료의 영향을 구별할 수 있다.

| 가설 | 같게 유지할 조건 | 바꿀 조건과 관찰값 |
| --- | --- | --- |
| 포인터 추적·레이아웃이 L1D 비용을 높인다 | 원소 수·내용, 방문 순서, 실제 수행 동작 | 같게 패딩한 stride에서 주소 획득 방식만 바꾸거나 같은 로드 경로에서 stride만 바꾼다. L1D misses/op, cycles/op와 작업 집합이 캐시를 넘어가는 지점을 본다. 64바이트 객체가 캐시라인 하나에 들어가는지는 실제 라인 크기, 시작 주소, 걸치는 라인 수로 확인한다. |
| 마스크가 데이터 의존 분기를 줄인다 | 입력 바이트·순서, 조기 반환·검증 규칙, 출력 소비 | 같은 입력을 분기·마스크 두 구현에 준다. 편향/균등 분포, 첫 불일치/마지막 불일치를 각각 비교한다. branch misses/op가 줄더라도 추가 SIMD 명령, 전체 스캔, 짧은 입력 tail에서 늘어난 시간까지 포함한다. |
| 인라이닝·레지스터 재사용이 루프를 줄인다 | ABI·가시성·LTO 설정과 호출자의 작업 | 호출자에서 실제 call, reload, stack spill, 코드 크기를 대조한다. 명령 수가 줄어도 긴 의존 사슬이나 코드 팽창이 있으면 cycles/op와 실행 시간을 우선한다. |
| 상수 표나 비트 패킹이 이득이다 | 같은 값 집합, 동일한 소유·갱신 의미와 접근 분포 | 표 생성·디코딩 위치를 표시하고 작은 hot set과 재사용 간격이 긴 경우를 잰다. 배열 축소량, 라인 접근 수, 마스크·시프트와 부분 쓰기 비용을 기록한다. |

캐시 오염이 의심되면 같은 hot set을 먼저 예열한다. 한쪽에서만 중간 버퍼를 순회하거나 쓰고, 직후 원래 hot set을 다시 읽는 비용과 L1D 이벤트를 양쪽에서 잰다. 최초 순회의 필수 미스와 후속 재사용 시의 축출 비용을 구별할 수 있다.

<a id="width-and-dispatch"></a>

## 벡터 폭과 런타임 디스패치를 검증한다

- **x86-64.** 마스크 열거에 쓰는 BMI와 내적에 쓰는 VNNI 등 실제 명령의 CPUID 확장을 확인한다. AVX 계열은 OSXSAVE가 있을 때 `XGETBV(0)`으로 XMM·YMM 상태를 검사한다. AVX-512는 추가 opmask·ZMM 상태와 연산별 하위 확장이 필요하다. MMX는 x87 상태 공유와 복귀 비용을, legacy SSE와 AVX 혼용은 실제 호출 경계의 전환 비용을 포함한다. [Intel 기본 아키텍처 매뉴얼](https://cdrdv2-public.intel.com/843827/253665-sdm-vol-1-dec-24.pdf)
- **ARM64.** Linux는 `getauxval`로 `AT_HWCAP`·`AT_HWCAP2`를 읽는다. 예를 들어 Advanced SIMD 정수 내적은 `HWCAP_ASIMDDP`, 해당 I8MM 행렬곱은 `HWCAP2_I8MM`을 검사한다. 다른 OS는 플랫폼 기능 조회 API를 쓴다. SVE/SVE2는 현재 스레드의 VL과 유효 lane으로 꼬리를 처리한다. DotProd·I8MM·SME 후보는 부호·누산 폭·패킹을 맞추고, SME는 스트리밍 벡터 길이(SVL), 모드 전환과 ZA 상태의 호출 비용을 포함한다. [Linux ARM64 HWCAP](https://docs.kernel.org/arch/arm64/elf_hwcaps.html) · [Linux SVE ABI](https://docs.kernel.org/arch/arm64/sve.html) · [Linux SME ABI](https://docs.kernel.org/arch/arm64/sme.html)
- **오버로드별 선택.** 인라인 저장소·힙·부분 범위에서 같은 유효 바이트와 종료 위치를 주고 폭에 따른 내부 분할 실행, 마스크 추출, 라인·페이지 경계 접근을 비교한다. 짧은 호출의 디스패치 비용과 긴 반복의 실효 클록·온도·전력 변화를 측정한다. LTO 후 기본 진입점과 폴백의 명령 범위를 확인하고, 지원 기능을 제한해 하위 경로에서도 같은 결과·반환 위치·메모리 경계를 검증한다.

<a id="simd-masks"></a>

## ISA와 반환값에 맞는 마스크를 고른다

결과를 다음 벡터 연산이 쓰면 비교 결과를 벡터나 조건 마스크 레지스터에 유지한다. 첫 위치나 개수를 스칼라로 반환하는 경로에서는 추출 비용까지 잰다. 아래에서 실제 배포 대상에 해당하는 행을 사용한다.

| 대상 | 바이트 비교 루프에서 시험할 표현 |
| --- | --- |
| x86 SSE2·AVX2 | 동등 비교가 만든 바이트별 `0xff/0x00`에서 `movemask`로 16·32개의 lane 비트를 얻는다. AVX2의 `_mm256_movemask_epi8` 반환값을 `std::uint32_t`로 받아 최상위 비트까지 보존한다. [Clang AVX2 인트린식](https://clang.llvm.org/doxygen/avx2intrin_8h.html) |
| x86 AVX-512 | 64바이트를 비교하는 AVX-512BW의 `_mm512_cmpeq_epi8_mask`는 64비트 마스크를 반환한다. 후속 마스크 연산과 스칼라 추출을 용도에 맞게 비교하고, 선택한 명령의 하위 확장까지 디스패치에서 확인한다. [Clang AVX-512BW 인트린식](https://clang.llvm.org/doxygen/avx512bwintrin_8h.html) |
| Arm NEON | `vceqq_u8`의 벡터 마스크를 값 선택에는 `vbslq_u8`로 바로 소비한다. 위치가 필요하면 일치가 있는 블록만 좁혀 찾는 경로와 lane 비트를 스칼라로 모으는 경로의 비용을 비교한다. [Arm NEON 인트린식](https://arm-software.github.io/acle/neon_intrinsics/advsimd.html) |
| Arm SVE | 바이트 루프는 `svcntb()`로 실행 시 벡터 길이를 얻고 `svwhilelt_b8`로 유효한 lane을 표시한다. 이 predicate로 꼬리 로드와 비교를 제한하고, 존재 여부만 필요하면 `svptest_any`로 소비한다. [Arm SVE ACLE](https://arm-software.github.io/acle/main/acle.html) |
| Wasm SIMD128 | `i8x16.eq` 결과로 값 선택은 `v128.bitselect`, 바이트 위치 추출은 `i8x16.bitmask`를 시험한다. 배포 엔진·버전과 호스트 CPU를 함께 기록한다. [WebAssembly 벡터 명령](https://webassembly.github.io/spec/core/syntax/instructions.html#syntax-instr-vec) |
| RISC-V V를 배포하는 경우 | 남은 원소 수로 설정한 실제 `vl`만큼 전진한다. 활성 원소의 첫 위치는 `vfirst.m`, 개수는 `vcpop.m`으로 구하는 후보를 비교한다. `vfirst.m`의 미발견 결과 −1은 인덱스로 사용하기 전에 처리한다. [RISC-V 벡터 명세](https://docs.riscv.org/reference/isa/v20240411/_attachments/riscv-unprivileged.pdf) |

이미 계산된 두 정수 중 하나를 고르는 경우에는 아래 `select_bits`를 `choose_b ? b : a`와 같은 호출자에서 비교한다. 두 표현이 같은 기계어가 되면 읽기 쉬운 쪽을 유지한다. 원래 조건이 범위를 벗어난 로드, 0으로 나누기, 부작용 있는 호출을 건너뛰면 단락 평가를 보존해야 한다.

```cpp
#include <bit>
#include <cstdint>

constexpr std::uint32_t select_bits(bool choose_b, std::uint32_t a, std::uint32_t b) noexcept
{
    const std::uint32_t mask = std::uint32_t{0} - static_cast<std::uint32_t>(choose_b);
    return (a & ~mask) | (b & mask);
}

constexpr void visit_mismatches(std::uint32_t equal_lanes, std::uint32_t valid_lanes, auto&& visit)
{
    std::uint32_t pending = valid_lanes & ~equal_lanes;
    while (pending != 0u)
    {
        visit(std::countr_zero(pending));
        pending &= pending - 1u;
    }
}
```

`visit_mismatches`는 비트 0이 첫 원소인 32-lane 마스크에서 유효한 불일치만 입력 순서로 열거한다. 첫 위치만 필요하면 비어 있지 않은 `pending`에서 `std::countr_zero` 한 번으로 끝내고, 개수만 필요하면 `std::popcount`를 쓴다. `std::countr_zero(0u)`는 해당 타입의 비트 폭을 돌려준다. 전체 폭의 유효 마스크는 해당 unsigned 타입의 최댓값으로 만들고 시프트 횟수를 타입 폭 미만으로 유지한다. [C++ 비트 계수 연산](https://eel.is/c++draft/bit.count)

선택 비율이 같아도 일치가 연속된 입력과 무작위로 섞인 입력을 따로 비교한다. 희소·조밀한 마스크, 첫 lane·마지막 lane·일치 없음에서 결과 순서, 방문 원소 수, branch misses/op, ns/op를 기록한다. 콜백이 뒤 원소를 수정할 수 있는 API는 그 원소를 읽는 시점까지 보존한다. 분기 미스가 줄어도 추가 연산이나 조기 종료 손실로 실행 시간의 수락 기준을 충족하지 못하면 해당 입력의 기존 경로를 유지한다.

<a id="alignment-registers"></a>

## 실제 접근 주소와 레지스터 재사용을 검증한다

- **접근 순서.** 안쪽 루프가 큰 stride로 원소를 건너뛰면 연속 원소를 먼저 방문하는 순서로 바꿔 본다. 같은 값과 작업량에서 라인당 실제 사용 바이트와 L1D misses/op를 비교한다. 순회 순서가 콜백이나 반환 순서에 드러나는 API는 그 순서를 보존하는 배치를 시험한다.
- **시작 주소와 stride.** 힙 할당, 인라인 저장소, 부분 범위에서 첫 접근 주소를 각각 구한다. 예를 들어 32바이트 경계에서 시작하는 `uint32_t` 배열도 `subspan(1)`은 4바이트 뒤에서 시작한다. 다음 반복의 stride도 정렬을 보존하는지 확인한다. `std::assume_aligned<N>`은 할당·오프셋으로 전제를 보장한 경로에서 반환 포인터를 실제 로드에 사용한다. [C++ 정렬 전제](https://timsong-cpp.github.io/cppwp/n4950/ptr.align)
- **비정렬 대조.** 같은 길이·내용을 보관한 입력에서 시작 오프셋만 바꾼다. SIMD 폭에 맞는 주소, 원소 하나만큼 어긋난 주소, 캐시라인을 가로지르는 주소에서 비정렬 로드와 스칼라 앞부분 처리 후 정렬 로드를 비교한다. 정렬 복사가 필요한 후보는 복사·패딩·꼬리까지 포함한다. 페이지 끝에서는 읽을 수 있는 범위를 지키는 스칼라 꼬리 또는 비활성 lane의 메모리 접근을 억제하는 명령을 쓴다. 전체 벡터를 읽고 결과만 마스킹하면 이미 수행한 로드는 남는다.
- **반복 로드와 레지스터 압박.** 예컨대 데이터 포인터·끝 주소·검색값의 벡터 복제가 반복되는지 최종 호출자의 루프에서 확인한다. 불변 구간을 확정해 밖으로 옮긴 단일 변경에서 사라진 로드와 생긴 스택 저장·재로드를 센다. 별칭 쓰기나 재할당 뒤에는 값을 다시 구한다. 언롤·복수 누산기는 별도 대조로 시험하고 결과 순서, 동시에 살아 있는 값, 의존 사슬, 코드 크기와 cycles/op를 함께 확인한다.

## 실제 실행 구간에서 계수기를 읽는다

기존 하네스가 제공하는 참가자별 계측 구간을 우선한다. Linux의 `perf stat` 명령 예시는 한 프로세스에 한 참가자를 격리할 수 있을 때 사용한다. `participant_args`는 해당 하네스에서 확인한 인자의 Bash 배열이다. 프로세스 전체를 계측하면 준비·해제·검증이 포함된다. 본문이 짧으면 하네스의 구간 시작/종료 기능을 사용하거나 전체 실행 비용으로 보고한다. 같은 코어·입력·반복 수에서 두 구현을 교대로 측정한다. [perf stat 설명서](https://man7.org/linux/man-pages/man1/perf-stat.1.html)

```bash
perf list --details
perf stat -e '{cycles,instructions}' -- "$bench_exe" "${participant_args[@]}"
perf stat -e '{branches,branch-misses}' -- "$bench_exe" "${participant_args[@]}"
```

| 지표 | 분모와 해석 |
| --- | --- |
| ns/op, cycles/op, instructions/op | 같은 구간에 완료한 논리 연산 수로 나눈다. 성공·실패가 섞인 경우 비교 계약에 맞는 분모를 함께 기록한다. |
| IPC·CPI, 지연·처리량 | 같은 구간·스레드에서 함께 센 retired instructions/cycles와 그 역수를 구한다. 단일 조회의 지연과 독립 입력을 연속 처리한 원소/s를 각각 기록한다. 조기 종료는 호출 수와 실제 방문 원소 수도 남긴다. |
| 실행 유닛 | 코어가 제공하는 포트 발행량(μops/cycle)이나 유닛 활성 사이클 비율(%)을 이벤트 정의·분모와 함께 기록한다. 해당 이벤트가 없으면 활용률은 `unavailable`로 둔다. |
| 분기 | 동일 그룹의 branch misses / branches와 branch misses/op를 함께 본다. 실제 ASM에서 데이터 분기와 루프 종료 분기를 구분한다. |
| L1D | CPU가 제공하는 load access, miss, refill의 이벤트명·범위·단위를 기록한다. 서로 대응하는 요청과 미스일 때만 `1 − misses/accesses`로 적중률을 구한다. refill/op 또는 전체 cache-misses만 얻었으면 그 이름·단위로 보고한다. |
| 메모리 효율 | 유효 바이트와 측정한 계층의 전송 바이트를 같은 구간에서 비교한다. 의존 인덱스를 따라가는 조회 지연과 연속 스캔의 GB/s를 작업 집합별로 확인한다. |
| 전성비 | 같은 주파수 정책·전력 제한에서 열이 안정된 뒤 실제 클록과 온도를 기록한다. 동일 도메인의 에너지 차이로 J/호출, 원소/J, 평균 전력(W)을 구한다. 센서가 패키지 전체를 계측하면 그 범위와 동시 부하를 적는다. [Linux 에너지 계수기](https://docs.kernel.org/power/powercap/powercap.html) |

이벤트 그룹의 실제 실행 비율(time running / time enabled), multiplexing, 스레드 범위, 코어 이동과 SMT 경합을 확인한다. 제한된 카운터 슬롯은 관련된 분자·분모를 묶고 그룹을 나눠 수집한다. 권한 부족·미지원은 원인과 `unavailable`로 남긴다. 하드웨어 계수기는 원인 가설을 좁히고, 제품 판단에는 같은 조건의 실행 시간과 정확성 결과를 사용한다.
