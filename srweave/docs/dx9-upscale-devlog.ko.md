# DX9 위빙 업스케일 (SRWeaveDX9) 개발 기록

[English](dx9-upscale-devlog.md) · **한국어**

2026-11-13, Helios3D(4K SR 패널, Windows 배율 200%)에서 개발·시험.

- 코드: 이 저장소의 `srweave/src/dx9.cpp` (커밋 `bf53644`), 설정은 `srweave/src/common.h`·`common.cpp`,
  설명은 `srweave/README.md`·`README.ko.md`.
- 배포: tridef3d-win11-injector v3.4.0, Geo Gaming Hub 0.1.2부터 `Packages\TriDef\sr\x86\SRWeaveDX9.dll`.

## 무엇을 풀었나

SRWeaveDX9는 TriDef 3D가 그린 좌우(SBS) 그림을 게임 프로세스 안에서 Present 직전에 SR SDK로 위빙한다. 예전에는 **게임 백버퍼에
위빙**했기 때문에, 게임 해상도가 패널(3840x2160)보다 낮으면 위빙된 그림을 디스플레이 스케일러가 늘렸다. 렌티큘러 무늬는 패널
픽셀과 1:1이어야 하므로 이러면 3D가 흐리거나 깨진다.

목표는 게임은 낮은 해상도(글자가 읽히는 1080p·1440p)로 그리고, **위빙은 패널 해상도에서** 하는 것이다. geo-11의 `upscaling`과
같은 역할을 TriDef 경로에서 하는 셈이다.

## 동작 구조

1. **장치를 창 모드로 바꿈.** `IDirect3D9::CreateDevice`(vtable 16번)와 `IDirect3DDevice9::Reset`을 MinHook 인라인 훅으로 잡는다.
   TriDef 래퍼 아래에 있는 실제 `d3d9.dll` 함수다. 게임이 전체화면을 요청했고 백버퍼가 모니터보다 작으면
   `Windowed = TRUE`, `FullScreen_RefreshRateInHz = 0`으로 바꿔 넘긴다. 게임에는 원래 값을 돌려주므로(CopyBack) 게임과 TriDef는
   여전히 자기 해상도의 전체화면으로 안다. 창 모드 생성이 실패하면 원래 값으로 다시 시도한다.
2. **패널 크기 스왑체인에 위빙.** Present 때 게임 백버퍼(TriDef SBS)를 `StretchRect`로 SBS 텍스처에 복사한다(MSAA 해제 포함).
   이것을 `IDX9Weaver1::setInputViewTexture(tex, 폭/2, 높이, fmt, srgb)`로 넘긴다. 그다음 `CreateAdditionalSwapChain`으로 만든
   모니터 크기 스왑체인(`D3DSWAPEFFECT_DISCARD`)의 백버퍼를 렌더 타깃으로 `weave()`하고, 그 스왑체인을 Present한다. 게임의 원래
   Present는 부르지 않는다. 위빙을 끈 상태(Ctrl+Alt+W)면 선형 `StretchRect`로 늘려서 내보낸다.
3. **게임 창을 모니터 전체로.** 게임 창을 서브클래싱하고 테두리 없는 `WS_POPUP`으로 모니터 전체 크기에 맞춘다. `SetWindowPos`는
   렌더 스레드에서 직접 부르지 않는다. 등록 메시지를 `PostMessage`로 보내 창 스레드에서 처리해 교착을 피한다. 게임에 가는
   `WM_SIZE`는 게임 해상도로 고쳐 준다.
4. **게임 상태 보존.** 위빙 전후에 `D3DSBT_ALL` 상태 블록과 렌더 타깃·깊이·뷰포트를 저장하고 복원한다. Reset 때는
   `invalidateDeviceObjects` / `restoreDeviceObjects`를 부르고 추가 스왑체인을 다시 만든다.

## 겪은 문제와 결론

### 마우스 (가장 오래 걸린 부분)

- **증상:** 메뉴 클릭이 안 먹고, 캐릭터 생성 화면에서 모델을 잡고 돌리면 두 각도 사이로 깜빡였다.
- **측정 결과:** 게임은 `ClipCursor`로 커서를 자기 해상도(예: 0,0-2560,1440) 안에 가둔다. TriDef는 게임의 `GetClientRect`·
  `GetWindowRect`에 게임 해상도를 돌려준다. 그래서 **실제 커서 좌표가 곧 게임 좌표**다. 화면에 보이는 포인터는 게임이 그림 안에
  그린 것이라 그림과 함께 업스케일된다.
- **원인:** 처음에는 창 메시지와 커서 API 좌표를 모니터→게임 비율로 환산했는데, 이것이 **이중 환산**이었다. 게다가 TriDef가 돌려주는
  가짜 창 크기가 우리 쪽 `GetClientRect`에 걸릴 때와 안 걸릴 때가 섞여, 드래그 중 좌표가 두 값 사이를 오갔다. 이것이 깜빡임이었다.
- **결론:** TriDef가 있으면(`TriDefD3D9.dll` 또는 `TriDefIgnition.dll`이 로드됨) 마우스는 아무것도 건드리지 않는다
  (`upscale_mouse=auto`). TriDef 없는 경로에서는 메시지와 커서 API를 환산하지만, 이 경로는 아직 시험하지 않았다.

### 깜빡임의 다른 원인

- **프레임 속도:** 창 모드가 된 장치가 수직 동기 없이 초당 130~480프레임으로 돌았다. 업스케일 스왑체인을
  `D3DPRESENT_INTERVAL_ONE`으로 만든다(`upscale_vsync=1`). 측정상 60프레임으로 고정된다.
- **다른 Present:** 게임이 다른 스왑체인이나 다른 창으로 Present하면(캐릭터 보조 뷰 등) 그것은 화면 그림이 아니므로 건드리지 않는다.

### DPI

- **문제:** DPI 비인식 프로세스면 Windows가 창 그림을 배율만큼 늘려, 위빙이 패널 픽셀에서 벗어난다.
- **처리:** DLL이 로드될 때 프로세스를 DPI 인식으로 만든다(`upscale_dpi=1`). `SetProcessDpiAwarenessContext`로 per-monitor v2,
  per-monitor 순서로 시도하고, 둘 다 안 되면 `SetProcessDPIAware`를 쓴다. 이미 인식이면 건드리지 않는다.
- **판정:** `MonitorPixels`가 `EnumDisplaySettings`(실제 픽셀)와 `GetMonitorInfo`(호출 스레드가 보는 크기)를 비교한다. 다르면
  가상화된 것으로 보고 업스케일하지 않으며, 로그에 남긴다.
- **Dragon Age:** 사용자가 exe 호환성 설정에 `HIGHDPIAWARE`를 넣어 두어 이미 per-monitor 인식이었다(로그: "per-monitor already").

### 시험 도구에서 걸린 함정

- PowerShell 같은 DPI 비인식 프로세스에서 `SetCursorPos`를 부르면 좌표가 200%로 늘어난다. 그러면 게임의 `ClipCursor` 구석
  (2559,1439)에 박혀서 "클릭이 안 된다"처럼 보인다. 자동 시험은 스레드를
  `SetThreadDpiAwarenessContext(PER_MONITOR_AWARE_V2)`로 바꾸고, **게임 좌표 그대로** 커서를 움직여야 한다.
- 사용자가 같은 게임에서 마우스를 쓰는 동안 자동 시험을 돌리면 클릭이 섞인다(로그의 버튼 메시지 좌표로 구별된다).

## 설정 키 (`SRWeave.ini` `[SRWeave]`)

| 키 | 기본 | 뜻 |
|---|---|---|
| `upscale` | 1 | 패널보다 낮은 해상도의 DX9 게임을 패널 해상도로 위빙. 게임이 이미 패널 해상도면 아무것도 안 함 |
| `upscale_mouse` | auto | auto = TriDef면 안 건드림, 아니면 둘 다. `0` 없음, `1` 창 메시지, `2` 커서 API, `3` 둘 다 |
| `upscale_dpi` | 1 | 로드 시 DPI 인식으로 |
| `upscale_vsync` | 1 | `1` 수직 동기, `0` 즉시, `-1` 게임 스왑체인 값 |
| `diag_input` | 0 | 진단 로그: 스레드별 DPI·창/모니터 크기·커서(DiagSpace), 커서 API 호출자, 버튼 메시지 좌표, 왼쪽 버튼을 누른 동안의 프레임 밝기 |

## 시험 결과

Dragon Age: Origins(GOG, 32비트 DX9, TriDef 3D, `HIGHDPIAWARE`)로 시험했다.

- **1440p:** 메뉴 "새로 시작하기"가 첫 클릭에 넘어갔다. 캐릭터 드래그 167프레임 동안 한 프레임 튐이 없었다. 사용자도 눈으로 확인했다.
- **1080p:** 사용자가 확인했다.
- **3840x2160(패널 해상도):** 업스케일하지 않고 기존처럼 게임 백버퍼에 위빙한다.

로그 예:

```
DPI awareness: per-monitor already
upscale: mouse scaling off - under TriDef 3D the cursor is already in the game's resolution
upscale: CreateDevice fullscreen 2560x1440 @60Hz -> windowed (monitor 3840x2160)
upscale: swap chain 3840x2160 fmt 21 interval 0x1 (game's 0x0, swap effect 1, 1 back buffers) for window ... (game renders 2560x1440)
first upscaled frame: 2560x1440 -> 3840x2160 (weaved)
```

## 아직 안 된 것 / 다음에 볼 것 (2026-11-13 기준)

- **TriDef 없는 경로:** `d3d9.dll` 프록시로 쓸 때의 마우스 환산은 시험하지 않았다.
- **Ex 장치:** `IDirect3DDevice9Ex`의 `PresentEx`·`ResetEx`는 훅하지 않는다(기존과 같음).
- **DX11:** 이 기록 시점에 `SRWeaveDX11`에는 업스케일이 없었다. geo-11 경로는 geo-11 자체 `upscaling`을 쓴다. DX11 업스케일은
  뒤에 따로 만들었지만, 게임에서 확인하기 전이라 아직 이 저장소에 올리지 않았다.
- **창 전환:** 업스케일 중 Alt+Tab, 최소화, 다중 모니터는 기본 동작만 고려했다.

## 관련

- SR SDK 헤더: `sr\weaver\dx9weaver.h` (`CreateDX9Weaver`, `IDX9Weaver1::setInputViewTexture`, `weave`,
  `invalidateDeviceObjects`, `restoreDeviceObjects`). SDK 자체는 재배포할 수 없어 이 저장소에 없다.
- 위빙은 패널 픽셀에 1:1, DPI 인식, SR 런타임 지연 로드가 전제다.
