# SRWeave — DX9/DX11 게임 안에서 SR SDK로 직접 위빙

[English](README.md) · **한국어**

이미 좌우(SBS)로 만들어진 게임 화면을 **게임 프로세스 안에서, `Present` 직전에** SR(Simulated Reality / Acer SpatialLabs)
런타임으로 렌티큘러 위빙한다. SBS를 누가 만들었는지는 상관없다 — TriDef 3D, Geo-11/3DMigoto, ReShade SuperDepth3D 모두 된다.
화면을 캡처해서 위빙하는 방식([SRCapture3D](https://github.com/nautymac/SRCapture3D))보다 한 프레임 빠르고,
전체화면 독점 모드도 그대로 된다.

필요한 것: SR/SpatialLabs 런타임이 설치되어 SR Service가 돌고 있는 렌티큘러 3D 패널.

| 파일 | 대상 | 후킹 지점 |
|---|---|---|
| `SRWeaveDX9.dll` (x86/x64) | DirectX 9 | `IDirect3DDevice9::Present` / `Reset`, `IDirect3DSwapChain9::Present`, `upscale`이면 `IDirect3D9::CreateDevice`도 |
| `SRWeaveDX11.dll` (x86/x64) | DirectX 11 | `IDXGISwapChain::Present` / `Present1` / `ResizeBuffers`, `upscale`이면 `GetBuffer` / `GetDesc` / `GetDesc1` / `GetFullscreenDesc` / `SetFullscreenState` / `GetFullscreenState` / `ResizeTarget`와 `IDXGIFactory::CreateSwapChain` / `IDXGIFactory2::CreateSwapChainForHwnd`도 |

산출물은 `bin\x64\`, `bin\x86\`. 게임이 32비트면 x86, 64비트면 x64 DLL을 쓴다.

## 쓰는 법

**A. 주입 (기본)** — [tridef3d-win11-injector](https://github.com/nautymac/tridef3d-win11-injector)의
`Tridef3D_Play_SR.exe`(또는 `Tridef3D_Play.exe --sr`)가 TriDef DLL 다음에 이 DLL을 순서대로 주입한다.
런처 폴더에 `sr\x86\SRWeaveDX9.dll`, `sr\x64\SRWeaveDX11.dll` 등을 둔다. 32비트 게임 → DX9 DLL, 64비트 → DX11 DLL.

**B. 프록시 (파일 복사)** — 게임 폴더에 `SRWeaveDX9.dll`을 `d3d9.dll`로, `SRWeaveDX11.dll`을 `dxgi.dll`(또는 `d3d11.dll`)로
복사한다. 게임이 로드할 때 System32 원본으로 넘겨주면서 훅을 건다. TriDef 주입은 평소대로.

## 설정·로그

DLL 옆의 `SRWeave.ini` (`[SRWeave]` 섹션), 로그는 같은 폴더의 `SRWeave.log`.

| 키 | 기본 | 뜻 |
|---|---|---|
| `weave` | 1 | 위빙 자체 켜고 끄기 |
| `swap_eyes` | 0 | TriDef가 오른눈\|왼눈 순서로 낼 때 1 |
| `srgb` | 0 | 백버퍼를 sRGB로 취급 |
| `test` | 0 | 게임 화면 대신 왼쪽 빨강 / 오른쪽 파랑 (위빙·눈 순서 확인용) |
| `lens` | 1 | 위빙 중 렌티큘러 렌즈 켜기 |
| `latency_frames` | 1 | `setLatencyInFrames` |
| `hook_delay_ms` | 0 | 주입 모드에서 훅을 거는 시점을 늦춘다 |
| `upscale` | 1 | 패널보다 낮은 해상도의 전체 화면으로 도는 게임을 패널 해상도에서 위빙한다. 끄면 4K 패널의 1440p 게임은 1440p로 위빙된 뒤 디스플레이가 늘려서 렌즈 패턴이 어긋난다. 게임이 이미 패널 해상도면 아무것도 하지 않는다. **DX9:** 게임 아래에서 장치를 창 모드로 만들고(게임은 여전히 자기 해상도의 전체 화면으로 안다) 창을 모니터 전체의 테두리 없는 창으로 맞춘 뒤, 매 프레임을 모니터 크기의 추가 스왑체인에 위빙해 내보낸다. **DX11:** 게임의 스왑체인 자체를 모니터 크기 버퍼의 창 모드로 만들고, 게임은 `GetBuffer`로 받은 자기 해상도의 백버퍼에 그리며, `Present` 때 그것을 진짜 버퍼에 위빙한다([DX11 업스케일](#dx11-업스케일) 참고) — 빌드만 했고, 패널보다 낮은 해상도의 전체 화면 게임에서는 아직 시험하지 않았다. 이를 위해 로드 시 프로세스를 DPI 인식으로 만들며, 그래도 Windows가 게임 창을 DPI 가상화하면 프레임을 건드리지 않고 로그에 남긴다. `0` = 끔. |
| `upscale_mouse` | auto | `upscale` 사용 시 무엇을 게임 해상도로 환산할지. `auto` = TriDef 3D가 있으면 아무것도 하지 않고(게임이 커서를 자기 해상도 안에 가두고 포인터는 그림 안에 그려지므로 커서가 이미 게임 좌표다. 한 번 더 환산하면 클릭이 어긋난다 — DX9에서 측정, DX11은 같다고 가정), 없으면 창 메시지와 커서 API를 환산한다. `0` 없음, `1` 메시지, `2` 커서 API, `3` 둘 다. TriDef 없는 경로는 시험하지 않았다. |
| `upscale_dpi` | 1 | `upscale` 사용 시 프로세스가 DPI 인식이 아니면(오래된 게임 대부분) 로드할 때 DPI 인식으로 만든다. 그러지 않으면 Windows가 게임 창의 그림을 화면 배율만큼 늘려 위빙이 패널 픽셀에서 벗어난다. `0` = 그대로 둔다. 이때 DPI 가상화된 게임은 업스케일하지 않는다. |
| `upscale_vsync` | 1 | `upscale` 사용 시 `1` = 수직 동기에 맞춰 출력, `0` = 즉시, `-1` = 게임 스왑체인 값 그대로. 아래에서 창 모드가 된 장치는 그대로 두면 초당 수백 프레임으로 돈다. DX11: 동기 간격 0인 `Present`는 1로 바꾸고 `ALLOW_TEARING`을 뺀다. |
| `diag_input` | 0 | `upscale` 사용 시 게임이 마우스와 창 크기를 읽는 방식, 왼쪽 버튼을 누르는 동안의 프레임 밝기를 로그에 남긴다. |

DX9 업스케일을 어떻게 만들었는지, 도중에 겪은 마우스·깜빡임·DPI 문제와 시험 결과:
[docs/dx9-upscale-devlog.ko.md](docs/dx9-upscale-devlog.ko.md).

단축키(게임 창 포커스): Ctrl+Alt+W 위빙, Ctrl+Alt+S 좌우 바꾸기, Ctrl+Alt+T 테스트 패턴, Ctrl+Alt+L 렌즈.

## TriDef 밑에 들어가는 방법 (핵심)

TriDef는 `d3d9.dll` 내부의 디바이스 생성까지 후킹해서 **모든 디바이스를 완전한 래퍼 객체**로 돌려준다(vtable 전체가
`TriDefD3D9.dll`). 그리고 **진짜 디바이스 객체의 vtable 포인터는 힙 복사본**으로 바꿔 `Present`/`Reset`만 자기 것으로
패치한다. 그래서:

1. 임시 디바이스(래퍼)를 만들고, 그 스왑체인 래퍼의 멤버에서 vtable이 `d3d9.dll` 안에 있는 **진짜 스왑체인**을 찾는다.
2. 진짜 스왑체인의 `GetDevice()`로 **진짜 디바이스**를 얻는다(vtable은 힙 복사본).
3. 그 복사본에서 패치되지 않은 항목들을 지문 삼아 디스크의 `d3d9.dll` 원본 이미지에서 원래 vtable을 찾고,
   거기서 원본 `Present`/`Reset` 주소를 얻는다 (`CleanVtableEntryByFingerprint`).
4. 그 **진짜 함수를 MinHook 인라인 후킹**한다. TriDef 래퍼가 SBS를 다 그리고 원본을 부르면 그 안에서 우리가 위빙한다.

임시 객체는 해제하지 않는다 — TriDef 래퍼를 해제하면 TriDef가 흔들려 게임이 죽었다.
`IDirect3DDevice9Ex::PresentEx`는 아직 안 건다(Ex 디바이스를 만들면 역시 래핑되고 불안정).

위빙 절차(DX9): 백버퍼 → `StretchRect` → SBS 텍스처, `setInputViewTexture(tex, 폭/2, 높이, 포맷)`,
상태 블록 캡처 → RT=백버퍼, 깊이 없음, Z 끔 → `BeginScene`/`weave()`/`EndScene` → 상태 복원 → 원래 `Present`.
`Reset` 전후로 `invalidateDeviceObjects`/`restoreDeviceObjects`.

**DXGI 함수 찾기(DX11).** 순서대로: (1) `%TEMP%\SRWeaveDX11-dxgi-<arch>.txt`에 캐시한 `dxgi.dll` 안 오프셋(`dxgi.dll`의
타임스탬프·크기로 구분). 첫 게임 뒤로는 아무것도 만들 필요가 없다. (2) 임시 디바이스 + 스왑체인. TriDef 래퍼의 멤버에 진짜 스왑체인이
있다(위와 같음, 결과는 캐시에 쓴다). (3) 마지막 수단으로 `rundll32 SRWeaveDX11.dll,ProbeDxgi` — 별도 프로세스에서 스왑체인을 만들어
그 메서드가 `dxgi.dll` 안 어디 있는지 적는다(TriDef가 이 자식 프로세스까지 따라 들어가면 아무것도 못 찾는다). Steam 오버레이가
`Present`/`Present1`/`ResizeBuffers`/`SetFullscreenState`/`CreateSwapChain`/`CreateSwapChainForHwnd`를 먼저 패치해 두는데, MinHook이 그 위에
이어 걸고, 로그에 원래 어디로 점프하던 함수인지 남긴다.

## DX11 업스케일

DXGI에는 DX9 같은 추가 스왑체인이 없고, flip 모델 창에는 스왑체인이 하나만 붙으므로, 게임의 스왑체인 자체를 게임 아래에서
바꾼다(TriDef 래퍼 아래, 진짜 `dxgi.dll` 함수의 훅):

- 모니터보다 낮은 해상도의 독점 전체 화면을 요청하는 `CreateSwapChain` / `CreateSwapChainForHwnd`, 또는 그런 스왑체인의
  `SetFullscreenState(TRUE)`는 **모니터 크기(실제 픽셀) 버퍼의 창 모드 스왑체인**이 된다. 창은 DX9처럼 모니터 전체의 테두리 없는 창으로 맞춘다.
- 게임과 TriDef는 `GetBuffer`에서 자기가 요청한 크기의 **대리(proxy) 백버퍼**를 받는다. `GetDesc` / `GetDesc1` / `GetFullscreenDesc` /
  `GetFullscreenState`는 요청한 대로(전체 화면, 요청 크기·주사율) 답한다. `ResizeBuffers`는 대리 버퍼 크기를 바꾸고 진짜 버퍼는 모니터
  크기로 둔다. `ResizeTarget`은 창을 옮기지 않는다. `SetFullscreenState(FALSE)` 뒤 다음 `ResizeBuffers`에서 끝난다.
- `Present` 때 대리 버퍼의 SBS 그림을 복사(MSAA 해제)해 모니터 크기의 진짜 백버퍼에 위빙한다. 위빙을 끄면(Ctrl+Alt+W) 선형 필터로
  늘려 넣는다.
- `dxgi.dll`, `d3d11.dll` 자신이 부르는 호출은 언제나 진짜 스왑체인을 본다.
- 훅이 걸리기 전에 스왑체인이 만들어졌으면 게임이 `SetFullscreenState(TRUE)`나 `ResizeBuffers`를 부를 때까지 바뀌지 않는다.

다루지 않는 것: 테두리 없는 창에서 모니터보다 낮은 해상도로 그리는 게임(버퍼가 창보다 작아 DXGI가 늘린다) — 전체 화면 요청이 아니므로
예전처럼 게임 해상도로 위빙된다.

## 빌드

```
powershell -ExecutionPolicy Bypass -File setup-deps.ps1 -SrSdkInstaller <win64.exe> -SrSdk32Installer <win32.exe>
powershell -ExecutionPolicy Bypass -File build.ps1
```

MSVC(x86·x64 크로스 툴)와 Windows 10 SDK만 있으면 된다. `build.ps1`은 MSVC와 SDK를 직접 찾아 Ninja로 두 아키텍처를
빌드한다(찾지 못하면 `$env:SRWEAVE_MSVC`, `$env:SRWEAVE_SDK`로 지정). CRT는 정적 링크, SR 런타임 DLL은 지연
로드(SpatialLabs 설치 폴더에서 찾는다), MinHook(BSD-2)은 `third_party\minhook`에 포함.

SR SDK는 재배포하지 않는다 — LeiaSR/SpatialLabs 런타임 설치본에서 `setup-deps.ps1`로 풀어 쓴다. x86 DLL을 빌드하려면
win32 판 SDK도 필요하고, 그것은 win64 설치 파일을 풀면 나오는 `temp\` 폴더 안에 들어 있다.

## 검증 (2026-09-23)

Left 4 Dead (DX9, 32비트) + TriDef 3D: 진짜 `d3d9.dll` 함수에 훅, SR 컨텍스트·위버 생성, `first weaved frame`,
게임 내 해상도 변경(`Reset`) 두 번 통과, 게임 생존.

Binary Domain (DX9, 32비트) + TriDef 3D: 임시 디바이스 래퍼의 `GetSwapChain(0)`이 `0x8876086c`(D3DERR_INVALIDCALL)로
실패해서 처음엔 훅이 하나도 안 걸렸다. 대체 경로 추가 — 스왑체인 대신 **디바이스 래퍼의 멤버에서 진짜 디바이스를 직접 찾는다**
(`FindInnerBySlots`: vtable 119칸 중 80칸 이상이 `d3d9.dll`을 가리키는 객체, `QueryInterface(IDirect3DDevice9)`로 확인).
그 힙 vtable로 지문을 떠 원본 `Present`/`Reset`을 찾는다. 결과: 훅 → SR 컨텍스트 → 위버 → `first weaved frame: 3840x2160`,
패널에서 육안으로 위빙 확인 (2026-09-23). 관리자 권한 없이 `Tridef3D_Play_SR.exe`로 주입해도 된다(게임을 Steam이 일반 권한으로 띄우므로).

Gone Home (DX11, 64비트) + TriDef 3D: TriDef의 DXGI 계층(`TriDefDXGI64.dll`)도 스왑체인을 완전 래퍼로 돌려줘 처음엔 훅이
0개였다. DX9 디바이스와 같은 대체 경로(`FindInnerBySlots`로 래퍼의 1번 필드에서 dxgi.dll vtable을 가진 진짜 스왑체인을 찾고
`QueryInterface(IDXGISwapChain)`으로 확인)로 `Present`/`Present1`/`ResizeBuffers`를 후킹. 결과: 위버 생성 →
`first weaved frame: 3840x2160`, `ResizeBuffers` 두 번 통과, 게임 생존 (2026-09-23).
Left 4 Dead는 같은 빌드로 회귀 확인(스왑체인 경로 그대로 동작).

### 2026-11-13: DX11 업스케일 훅

American Fugitive (DX11, 64비트, Unity 2018.4) + TriDef 3D, Helios3D(4K 패널, 배율 200%), DX11 `upscale` 훅을 넣은 빌드:

- 임시 스왑체인(이번에도 TriDef 래퍼의 1번 필드) 뒤 40 ms 만에 DXGI 훅 12개가 모두 걸렸다. 그중 6개는 이미
  `gameoverlayrenderer64.dll`(Steam 오버레이)로 점프하던 함수였고 그 위에 이어 걸렸다.
- 게임 스왑체인은 훅보다 먼저 만들어져 있었다. `first weaved frame: 3840x2160`, 이어서 `ResizeTarget` / `SetFullscreenState(FALSE)` /
  `ResizeBuffers` 세 번(1920x1080, 3840x2160, 3840x2160)을 지나 게임이 계속 돌았다.
- **업스케일 경로 자체는 돌지 않았다**: 이 게임은 저장 프로필의 화면 설정을 스스로 적용해 3840x2160 테두리 없는 창이 되었고, 독점
  전체 화면을 요청하지 않았다. 그런 DX11 게임에서 아직 시험해야 한다.
- 같은 날 저녁 앞선 실행들: 한 번은 임시 스왑체인이 8초 걸리고 그 래퍼에 스왑체인이 없었고(그래서 캐시와 프로브를 넣었다), 한 번은
  게임 안에서 돌린 프로브가 빈손으로 돌아왔고(자식 프로세스에도 TriDef), 한 번은 훅이 걸리고 1초쯤 뒤 아무 훅도 호출을 남기기 전에
  `TriDefD3D1164.dll` 안에서 게임이 죽었다. 다음 실행에서는 다시 나오지 않았다.

## 라이선스

MIT — 저장소 루트의 `LICENSE`. 포함된 [MinHook](https://github.com/TsudaKageyu/minhook)은 BSD-2
(`third_party\minhook\LICENSE.txt`). SR SDK와 런타임은 포함하지 않는다 — Leia/Acer 것이다.

## 이 폴더의 위치

원래 [SRCapture3D](https://github.com/nautymac/SRCapture3D) 의 `weave\` 였고, 2026-09-27에 이 저장소
(`tridef3d-win11-injector`)의 `srweave\` 로 옮겨 왔다 — `--sr` 로 이 DLL을 주입하는 런처와 늘 같이 쓰이기 때문이다.
히스토리는 그대로 남아 있다.
