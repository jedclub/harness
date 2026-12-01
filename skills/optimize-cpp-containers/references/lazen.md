# Lazen의 함수별 STD 비교와 승격

경로는 작업 중인 Lazen 체크아웃의 루트 기준이다. 현재 `AGENTS.md`, 해당 소스의 하위 지침, `docs/reference/performance-profiling-release-gates.md`의 **컨테이너 제품 런타임 승격 게이트**를 기준으로 삼는다. 반복 수집과 비교식은 `docs/plans/refactoring/93-core-container-policy-optimization/04-validation-promotion.md`의 V1~V3에서 확인한다.

1. **앞선 결정을 복원한다.** 문제 ID, 정책·오버로드·입력, 마지막 검증 구현, 커밋 diff, 기존 실행 기록을 대조한다. 기본 `LString<>::TryPopBack()`과 packed 정책의 동명 함수, `ToStdString()` 새 반환과 `ToStdString(out)` 재사용에는 각각의 결과가 필요하다. 이전 시도까지 합산해 저장소의 복구 예산을 지킨다.
2. **측정 전에 공식 비교 자격을 확인한다.** 기존 벤치 STEP의 두 참가자 본문을 읽어 실제 API, 성공 판정, 준비·소비 경계를 확인한다. 비교 ID의 provenance와 최종 비교 역할은 플랫폼의 `*_asm_diff_pairs.json`과 `build/scripts/container-optimization-triage.mjs`에서 확인한다. 여러 함수를 묶은 실행 시간은 묶음에만 귀속한다. 함수가 진단용 참가자로만 측정됐다면 함수 실측과 공식 승격 자격을 각각 기록한다.
3. **Release 측정과 인덱스를 같은 실행에 결속한다.** 기존 프로젝트 명령과 STEP 필터로 정확성·대표 비교를 실행한다. ISA별 소스·의존성·실행 파일·측정 JSON·빌드 문맥의 지문을 보존하고 해당 실행의 `container_benchmark_index.json`과 대조한다. 관련 입력이 dirty이면 실제 측정한 frozen snapshot의 검증 가능한 receipt를 사용한다. Linux 기록 생성·보호 조회는 `tools/HeapTrace/README.md`의 `record_retention.py run`과 `use --run`을 따른다. 보관소에 쓰기 전 전체 용량과 만료 예정을 점검하고, 재생성할 수 있는 큰 빌드 트리가 기존 근거를 밀어내지 않게 출력 범위를 잡는다.
4. **같은 계약의 paired 비율로 판정한다.** 안정성 판정기를 통과한 반복의 `r = mean(후보ᵢ / stdᵢ)`로 계산한다. 최초 승격은 유효 쌍 5개 이상, 같은 checksum, 제품 비교 자격, 검증된 Release 지문과 `100 × (1 − r) ≥ 5%`를 요구한다. 같은 비교 키에 기존 승자가 있으면 `100 × (1 − r / r_incumbent) ≥ 5%`도 확인한다. PMU·ASM의 누락이나 반대 방향은 진단에 표시한다. 정식 런타임 판정은 저장소 도구의 결과를 사용한다.
5. **대상 실행을 지정해 공식 판정기를 읽는다.** 아래는 해당 checkout, 플랫폼, 측정 JSON, 인덱스와 비교 보고서의 경로가 확인된 경우의 조회다. `pair_report`는 분석기가 생성한 해당 실행의 ASM 비교 보고서다. 판정이 막히면 실제 blocker, 빠진 지문, 표본 수, 비교 역할을 적는다. 승격 가능 여부 조회, 원장 기록, 제품 구현 반영은 각각 실제 결과로 답한다.

```sh
bun build/scripts/container-performance-promotion.mjs --platform "$platform" \
  --latest "$latest_json" --index "$index_json" --asm-diff "$pair_report" \
  --dry-run --summary
```
