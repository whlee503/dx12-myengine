# dx12-myengine

![Sponza: 디퍼드 PBR, RT 섀도우, GGX RT 반사와 디노이즈, TAA](docs/captures/v0.1/2026-12-05_readme-hero_sponza-rt-full_c0.jpg)

<sub>Sponza 시점 0, 1080p. 반사를 보이려고 바닥 거칠기를 0.1로 덮어쓰고 빛을 기울였다.</sub>

![myengine_game: Sponza 1층에서 달리고 뛰며 아이템을 모으는 플레이](docs/captures/M11/2026-12-16_game-play.gif)

UE의 구조(씬 프록시, render graph, 렌더 스레드)를 참조해 직접 설계한 DX12 렌더러와, 그 위에서 도는 작은 3인칭 수집 게임이다.
프레임 동기화, 리소스 수명, 배리어를 라이브러리에 맡기지 않고 직접 만들었고, 선택지가 갈리는 곳은 측정해서 골랐다.

## 직접 만든 것

- **프레임과 리소스 수명**: frames-in-flight, 펜스 값 기준 지연 삭제, 업로드 링, bindless 디스크립터 할당기
- **스레드**: 게임/렌더 스레드 분리, 바뀐 것만 보내는 씬 프록시
- **Render graph**: 리소스 사용 선언으로 배리어 자동 삽입, transient 메모리 aliasing, 안 쓰는 패스 제거
- **라이팅**: 디퍼드 PBR, 캐스케이드 섀도우맵, TAA
- **레이트레이싱 (DXR 1.1 inline)**: BLAS/TLAS 관리, RT 섀도우, RT 반사와 디노이즈
- **게임 루프**: 120 Hz 고정 스텝과 렌더 보간, 입력 기록·재생으로 결정론 검증, AABB 충돌 캐릭터, 3인칭 카메라
- **스켈레탈 애니메이션**: compute 스키닝 한 번으로 G-buffer·그림자·모션 벡터·RT가 같은 정점을 읽음, 애니메이션 상태 머신과 블렌딩

라이브러리에 맡긴 것: D3D12MA(메모리 블록), DXC, Dear ImGui, Tracy, cgltf, doctest(테스트).

설계와 이유는 [설계 요약](docs/design.md)에 정리했다.

## 핵심 수치

| 항목 | 값 |
| --- | --- |
| GPU 프레임 (Sponza 1080p) | 기본 0.44 ms, RT 섀도우 + 반사 + 디노이즈 0.65 ms |
| frames-in-flight 1 → 2 | 프레임 간격 8.7 → 4.8 ms (CPU·GPU가 각 4 ms대인 부하) |
| transient aliasing | 임시 리소스 메모리 −43 % (리소스 9개 합성 그래프) |
| BLAS compaction | Sponza BLAS 메모리 17.5 → 7.8 MiB (−55 %) |
| compute 스키닝 | 캐릭터 16개: CPU 경로는 렌더 스레드 스키닝 4.2 ms + GPU 업로드 복사 1.2 ms, compute 스키닝은 GPU 0.05 ms |
| 게임 결정론 | 같은 입력 기록을 vsync·frames-in-flight·렌더 스레드 12조합으로 재생해 상태 해시 모두 일치 |

측정 환경: Intel Core i5-14600K, RTX 4070 Ti SUPER, release 빌드. 시간은 1000프레임 중앙값, 메모리는 할당 크기다.

## 구조

```
[게임 스레드]  App / Game     시뮬레이션, 씬 원본 소유
                  │  씬 프록시로 복제          (UE: FPrimitiveSceneProxy)
[렌더 스레드]  Renderer       스키닝, 섀도우, G-buffer, 라이팅, RT, 디노이즈, TAA
                  │  패스와 리소스 선언
               RenderGraph    배리어 자동 삽입, transient aliasing, pass culling  (UE: RDG)
                  │
               RHI            device, 큐, 디스크립터 할당기, 업로드 링, 지연 삭제 큐
```

검증: debug layer와 GPU-based validation을 켠 실행에서 경고나 누수가 하나라도 있으면 실패로 끝난다. 단위 테스트 280개(`ctest`)와 게임 결정론 검사([`tools/game-determinism.ps1`](tools/game-determinism.ps1))도 돌린다.

## 빌드와 실행

Windows 10/11 x64, Visual Studio 2022(C++, CMake), Shader Model 6.6 GPU(RT는 DXR 1.1)가 필요하다. 외부 라이브러리는 첫 configure 때 받는다.

"x64 Native Tools Command Prompt for VS 2022"에서:

```bat
cmake --preset release
cmake --build --preset release
ctest --test-dir build\release --output-on-failure

powershell -ExecutionPolicy Bypass -File tools\fetch-sponza.ps1
powershell -ExecutionPolicy Bypass -File tools\fetch-mannequiny.ps1

build\release\bin\myengine_game.exe --shadow-method rt --reflections rt
build\release\bin\myengine.exe --scene sponza --shadow-method rt --reflections rt
```

- `myengine_game`: 제한 시간 안에 아이템 7개를 모으는 게임. Enter 시작, W/A/S/D 이동, Shift 달리기, Space 점프, 마우스와 Q/E 카메라 회전, R 재시작, Esc 종료.
- `myengine`: 렌더러 데모와 측정. F1 통계 패널, `V` 시점 전환.

## 알려진 한계

- 게임 충돌은 보이는 물체를 근사한 축 정렬 상자라 삼각형 단위 충돌이 아니다. 경사, 계단, 발 IK는 없다.
- 반사 디노이즈는 카메라 움직임만 재투영에 쓰고, 물체 움직임은 쓰지 않는다.
- Sponza는 이 GPU에서 가벼운 장면이라, GPU-driven 렌더링(GPU culling, `ExecuteIndirect`)이 필요한 무거운 장면은 다루지 않았다.

## 출처와 라이선스

- 코드와 문서: [MIT](LICENSE)
- Sponza: Khronos [glTF-Sample-Assets](https://github.com/KhronosGroup/glTF-Sample-Assets) (CC BY 3.0, Crytek, Frank Meinl). 저장소에 포함하지 않고 `tools/fetch-sponza.ps1`로 받는다.
- 캐릭터 Mannequiny 0.3.0: GDQuest [godot-3d-mannequin](https://github.com/GDQuest/godot-3d-mannequin) (CC BY 4.0, GDQuest and contributors). 저장소에 포함하지 않고 `tools/fetch-mannequiny.ps1`로 받는다.
- 외부 라이브러리의 버전과 출처: [cmake/Dependencies.cmake](cmake/Dependencies.cmake), [cmake/AssetDependencies.cmake](cmake/AssetDependencies.cmake)

---

개발은 비공개 저장소에서 진행했고, 이 저장소는 그중 코드와 문서를 고른 공개용 정리본이다.
