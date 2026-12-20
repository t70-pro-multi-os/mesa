# T70 Pro K 구성: 하드웨어 영상 디코딩과 Widevine L1 설계

작성 2026-12-02. 기기는 만지지 않았습니다. 소스·빌더·순정 vendor 추출본만 읽고 정리했고, 커널 쪽 첫 단계만 코드로 옮겨 컴파일 확인까지 했습니다. 실기 동작은 하나도 확인하지 않았습니다.

목표(사용자 지정 순서): 1) Widevine L1, 2) 하드웨어 영상 디코딩, 3) Vulkan(다른 작업). K 구성에서 이 기능이 빠지는 것은 "대가"가 아니라 남은 일입니다.

경로 약어
- `KDM` = 빌더 `/home/builder/ubuntu-touch-t70pro/kleaf/kernel_device_modules-6.12` (공유 트리, 읽기만)
- `D` = `KDM/drivers/gpu/drm/mediatek/mediatek_v2/v1` (기기의 `mediatek_drm_v1.ko`)
- `D2` = `KDM/drivers/gpu/drm/mediatek/mediatek_v2` (`mtk_disp_sec.ko` 를 빌드하는 바깥 폴더)
- `VC` = `KDM/drivers/media/platform/mtk-vcodec`
- `WT` = 이번에 만든 작업 트리 `/home/builder/src/wt/kdm-kms-secure` (가지 `t70pro-kms-secure`)
- `V` = 순정 vendor 추출본 `/home/builder/scratch/kms-modules/vendor` (다른 세션의 추출본, 읽기만)
- `MESA` = Mesa 26.0.8 소스(기기와 같은 판, gitlab.freedesktop.org/mesa/mesa 태그 `mesa-26.0.8`, 커밋 `60e95b7`). 읽을 때 쓴 부분 클론은 지웠으므로 다시 볼 때는 같은 태그를 받으면 됨
- `GST` = GStreamer 1.28.2 소스(기기 판, 단일 저장소 태그 `1.28.2`)
- `MIR` = `/home/builder/src/mir` (Mir 2.28.0, 가지 `t70pro-im`)

---

## 1. 결론 먼저

### 1.1 일반 영상(보호 없는 영상)
1. **디코더는 K 구성에서도 그대로 쓸 수 있다.** MT6789 영상 디코더는 커널에 V4L2 메모리-메모리 장치로 이미 올라와 있고(`mtk-vcodec-dec.ko`, `VC/mtk_vcodec_dec_drv.c:618-642`), 실제 디코딩 처리는 안드로이드 컨테이너의 `v3avpud-64b` 데몬이 `/dev/vcu` 로 맡는다(`V/etc/init/v3avpud-64b.rc`, `KDM/drivers/media/platform/mtk-vcu/mtk_vcu.c:66,3282`). GPU 드라이버(kbase)와는 상관이 없다. 컨테이너가 K 구성에서 돌기만 하면(다른 세션 작업) 우분투 쪽에서 `/dev/videoN` 을 바로 열 수 있다.
2. **출력 형식은 MTK 블록 형식(V4L2 `MM21`, 16x32 타일 NV12)이 기본으로 보이며, Mesa 26.0.8 panfrost 가 이것을 그대로 가져온다.** NV12 + `DRM_FORMAT_MOD_MTK_16L_32S_TILE` 를 "외부 전용"으로 알리고, 표본 추출 때 GPU 계산 셰이더로 타일을 풀어 쓴다(`MESA/src/gallium/drivers/panfrost/pan_resource.c:130-170,1731,1841-1842,1916`, `pan_screen.c:448-461`, `pan_mod_conv_cso.h:91-108`, `pan_cmdstream.c:3811`). 기기 라이브러리 `libgallium-26.0.8-1ubuntu0.3.so` 안에도 `panfrost_mtk_detile` 문자열이 있다. CPU 복사는 없다(GPU 쪽 타일 풀기 한 번은 있음).
3. **우분투 앱의 주 경로: GStreamer V4L2 디코더가 `/dev/videoN` 을 직접 쓴다.** 기기의 GStreamer 1.28.2 는 `MM21` 을 `NV12_16L32S` 로 알아보고 `DMA_DRM`(NV12 + MTK 모디파이어) dma-buf 로 내보낸다(3.2절). 하이브리스가 필요 없다.
   - 바로잡을 점: H 구성의 우분투 앱 영상은 gst-droid 가 아니라 **gst-hybris(amc 디코더) + media-hub + 하이브리스 SurfaceTexture** 경로다. Qt6 앱인 `lomiri-mediaplayer-app` 은 H 에서도 FFmpeg 소프트웨어 디코딩이고, 브라우저도 하드웨어 디코딩이 없다(3.1절). K 에서 맞춰야 할 기준은 media-hub 를 쓰는 Qt5 앱과 Waydroid 다.
   - media-hub 에 K 용 백엔드(V4L2 디코더 + dma-buf 내보내기)를 더하고, 앱 쪽 `EglVideoSink` 가 두 평면·모디파이어·외부 텍스처를 받게 고친다.
   - 예비 경로: gst-hybris(하이브리스 libmedia 로 MediaCodec/C2 사용)를 그대로 쓰되 출력 버퍼를 하이브리스 EGL 대신 dma-buf 로 넘긴다. V4L2 직접 경로가 실기에서 막힐 때만 쓴다.
4. **Waydroid 는 지금처럼 호스트 Codec2(C2) 서비스를 호스트 바인더로 쓴다.** K 판 Waydroid 이미지도 코덱 출력 버퍼만큼은 MTK 할당기(호스트 HAL)로 받아야 C2 가 돌아간다. 화면에는 dma-buf 로 넘기고 Lomiri 의 Mesa 가 NV12+MTK 모디파이어로 가져온다. (Waydroid 세션에 요청할 내용은 9절)

### 1.2 Widevine L1(보호 영상)
1. **L1 영상은 GPU 를 거치지 않고 표시 엔진(OVL)의 한 층으로만 화면에 나가야 한다.** K 구성의 길은 다음 다섯 고리다.
   1. 보안 디코더(`c2.mtk.*.decoder.secure`, 호스트 컨테이너)가 MTEE 보안 영역 힙(`mtk_svp_region*`)에 블록 형식으로 디코딩한다(H 와 같음).
   2. **MDP 변환(보안 모드)**: OVL 은 YUYV/UYVY·RGB 같은 한 평면 형식만 읽고 NV12/블록 형식은 못 읽으며, MT6789 에는 표시 경로 안의 MML 도 없다(2.5절). 순정 HWC 도 그래서 `DpAsyncBlitStream2`(`libdpframework.so`)로 MDP 2단계 변환을 한다(2.6절). K 구성에서는 HWC 가 없으므로 같은 일을 하는 작은 안드로이드 쪽 서비스("MDP 변환 서비스")를 새로 둔다. 화면에 나갈 크기로 줄이고 늘리는 일도 여기서 한다(일반 클라이언트에는 화면 엔진 확대·축소가 막혀 있음).
   3. **커널**: 일반 KMS 클라이언트가 보안 버퍼를 PRIME 으로 가져올 수 있어야 한다. 지금은 MTEE 모드에서 힙이 일반 IOMMU 매핑을 거절해 가져오기 자체가 실패한다(2.4절). **이번에 고쳤다**(커밋 `5548bfb`, 10절). 그 뒤의 보안 경로(CRTC 보안 모드 전환, 보안 GCE 로 주소 쓰기)는 원래 커밋 처리 안에서 자동으로 돈다.
   4. **Mir(Lomiri)**: 보호 dma-buf 를 알아보고(내보낸 힙 이름 `exp_name`), EGL 로 가져오지 않고, 평면 0(아래)에 영상을, 평면 1(위)에 투명 구멍이 뚫린 화면(ARGB, 미리 곱한 알파)을 한 번의 원자적 커밋으로 낸다. Mir 2.28 atomic-kms 는 지금 주평면 하나만 쓰므로(2.7절) 새 패치가 필요하다. 구멍 뚫기는 H 구성용 qtmir 패치(`1c86a0da`, `f5c7aaa8`)를 그대로 쓴다.
   5. **Waydroid hwcomposer**: 보호 층을 자기 subsurface 에 linux-dmabuf 로 낸다(H 구성 패치의 구조 그대로, 버퍼 전달만 `android_wlegl` → linux-dmabuf).
2. **보호 표시는 프로토콜 추가 없이 된다.** linux-dmabuf 에는 보호 표시가 없지만, dma-buf 를 만든 힙 이름이 `/proc/self/fdinfo/<fd>` 의 `exp_name` 에 나온다(보안 힙은 힙 이름으로 내보냄, `KDM/drivers/dma-buf/heaps/mtk_sec_heap_main.c:1065-1067,1253`). 보호 여부는 메모리의 성질이므로 Mir 가 직접 읽어 판단하는 편이 Waydroid 와 앞으로의 우분투 쪽 보호 재생 모두에 맞다.
3. **브라우저는 L3 그대로**(데스크톱 리눅스와 같음). L1 소비자는 Waydroid(넷플릭스 등)다.

---

## 2. 확인한 사실과 근거

### 2.1 디코더 하드웨어와 커널 인터페이스
- 모듈: `mtk-vcu.ko`, `mtk-vcodec-common.ko`, `mtk-vcodec-sys-api.ko`, `mtk-vcodec-dec.ko`, `mtk-vcodec-enc.ko`, `vdec-fmt.ko`, `widevine_driver.ko` 가 2단계 목록에 있다(`/home/builder/ubuntu-touch-t70pro/modules/vendor_dlkm.modules.load` 77-81행 등). GPU 모듈과 섞여 있지 않으므로 K 구성 모듈 목록에도 그대로 남아야 한다(모듈 목록 담당 세션에 확인 요청, 9절).
- 장치 트리: `vdec@16000000 compatible = "mediatek,vcodec-dec"` 와 `vcu@16000000`(`KDM/arch/arm64/boot/dts/mediatek/mt6789.dts:5754-5758,5828-5887`).
- V4L2 기능: 다중 평면 M2M + 스트리밍(`VC/mtk_vcodec_dec.c:2699-2700`), 큐 메모리 `VB2_DMABUF | VB2_MMAP`(`:5864,5927`), `VIDIOC_EXPBUF`(`:3293`), 상태 있는 디코더 API 의 필수 요소인 `V4L2_EVENT_SOURCE_CHANGE`·`V4L2_EVENT_EOS`·`V4L2_DEC_CMD_STOP`·`V4L2_CID_MIN_BUFFERS_FOR_CAPTURE`(`:1773,1789,2393-2427,4910`)가 다 있다. 업스트림 크롬북용 mtk-vcodec 에서 갈라져 나온 구조라 GStreamer 의 상태 있는 V4L2 디코더와 맞을 가능성이 높다. 다만 MTK 전용 컨트롤이 수십 개 있고(`:4866-5197`), 꼭 설정해야 하는 것이 있는지는 실기로 확인해야 한다.
- 지원 형식 목록은 커널에 박혀 있지 않고 실행 중 `vpud` 에서 받아 온다(`GET_PARAM_VDEC_CAP_SUPPORTED_FORMATS`, `VC/mtk_vcodec_dec.c:347-380`). 그래서 MT6789 가 어떤 출력 형식(`MM21`, 압축 `MT21C` 류, 선형 `NV12` 여부)을 내는지는 **실기에서 `v4l2-ctl --list-formats` 로 읽어야 한다**(8절 1번).
- MTK 정의 형식 이름: `MM21`(16x32 블록), `MT2T/MT2R`(10비트), `M2CS` 등 압축(UFO) 계열, `MCN8`(NV12 AFBC) 등(`VC/mtk-v4l2-controls.h:37-93`).
- 보안 디코딩은 컨트롤 `V4L2_CID_MTK_VIDEO_SEC_MODE` 로 켜고(`:5070-5089`), MTEE 에서 매핑이 막혀 있으면 보안 전용 메모리 연산을 건다(`:3531-3537,5874-5884`).

### 2.2 순정 C2 HAL 이 하는 일
- 서비스: `android.hardware.media.c2-mediatek-64b`, 코덱 목록 `V/etc/media_codecs_c2.xml`: `c2.mtk.avc/hevc/vp9/vpx/mpeg2/mpeg4/h263/heif.decoder`, 보안판 `c2.mtk.{avc,hevc,vp9}.decoder.secure`(156-251행), 최대 2560x1440.
- `libcodec2_mtk_vdec.so` 는 `/dev/video` 와 `/dev/vdec-fmt` 를 연다. 출력 형식으로 `HAL_PIXEL_FORMAT_NV12_BLK`(블록), `UFO`(압축), `NV12_AFBC` 를 다룬다(문자열). 색 변환("CC") 단계가 있어 디코더 출력을 MDP(`libdpframework.so`, `C2MtkMmlMdpWrapper`)로 다른 형식(`colorConvertPixelFormat`)으로 바꿀 수 있다. AFBC 출력 여부는 `libged` 의 힌트로 정한다("not output AFBC format by ged hint").
- `vdec-fmt` 는 디코더 블록 안의 "작은 MDP"(RDMA/WDMA, `mt6789.dts:5340-5395`)이고, 사용자 공간이 GCE 명령을 만들어 넘기는 구조다(`KDM/drivers/misc/mediatek/vdec_fmt/vdec_fmt_driver.h:200-205`). 보안 GCE 클라이언트도 있다(`:166`). 레지스터 문서가 없으므로 커널 쪽 일반 변환기로 쓰기는 어렵다.

### 2.3 Mesa 26.0.8 panfrost 의 가져오기
- 기본 모디파이어 목록: AFBC 여러 종류, 16x16 u-interleaved, 64K, 선형, AFRC(`MESA/src/panfrost/lib/pan_format.h:20-73`).
- "흉내 모디파이어"로 `DRM_FORMAT_MOD_MTK_16L_32S_TILE` 를 NV12·R8·RG88 에 대해 알리고 늘 외부 전용으로 표시한다(`pan_screen.c:448-461`, `pan_mod_conv_cso.h:91-108`).
- 가져올 때는 선형 이미지로 보고 크기를 타일 기준으로 바꾼다. 피치가 타일 폭(Y 16바이트, UV 16바이트)의 배수가 아니면 거절한다(`pan_resource.c:130-170,386-391`).
- 표본 뷰를 만들 때 `pan_legalize_format` → `pan_resource_modifier_convert` 가 GPU 계산 셰이더로 타일을 풀어 그림자 선형 이미지에 쓴다(`pan_cmdstream.c:4204`, `pan_resource.c:1779-1880,1916-1922`). 가져온 자원은 모디파이어가 고정이라 그림자를 매번 새로 만든다(`:1813-1816,1855-1858`).
- Mir 2.28 은 커밋마다 EGLImage 와 텍스처를 새로 만든다(`MIR/src/platform/graphics/linux_dmabuf.cpp:440-442,966-1004,1504-1523`). 그래서 V4L2 캡처 버퍼를 다시 써도 프레임마다 타일이 새로 풀린다. 그림이 낡을 걱정은 없고, 대신 프레임마다 GPU 복사가 한 번 있다(1440p60 기준 대략 초당 0.7GB 읽기+쓰기).
- 외부 전용 형식은 Mir 가 `GL_TEXTURE_EXTERNAL_OES` 로 받는다(`linux_dmabuf.cpp:261-271,509-549`). 그런데 qtmir 의 Qt5 장면 그래프 노드는 `sampler2D` 로 읽으므로, YUV 텍스처를 바로 그리려면 T70 패치 4005(`ExternalImageTexture`)와 qtmir `21983c65`(`ExternalImageNode`) 가 K 구성 빌드에도 들어가야 한다. 4005 는 dma-buf 텍스처(`DMABufTex`)에도 구현돼야 한다(지금은 하이브리스 버퍼용).

### 2.4 화면 드라이버의 보안 경로
- 평면 갱신 때 프레임버퍼의 GEM 객체가 보안이면 `pending.is_sec` 가 서고(`D/mtk_drm_plane.c:676-679`), CRTC 가 보안 모드가 아니면 그 층을 버린다(`:711-714`).
- CRTC 보안 모드는 HWC 전용 ioctl 없이 **커밋 처리에서 자동으로** 정해진다: 평면의 프레임버퍼 중 보안이 하나라도 있으면 켠다(`D/mtk_drm_drv.c:796-838`, 호출 `:1863`). 보안 모드에서는 보안 GCE 클라이언트로 패킷을 만든다(`D/mtk_drm_crtc.c:16938-16951,17078-17135`).
- MT6789 OVL 은 "옛 보안 흐름"을 탄다: 보안 층 주소를 `disp_mtee_cb(DISP_SEC_ENABLE)` 로 보안 GCE 에 넘기고(`CMDQ_IWC_H_2_MVA`, 핸들→주소 변환은 TEE 안에서), 층 영역을 보안 도메인으로 바꾼다(`D/mtk_disp_ovl.c:2452-2521,2710-2775`, `D2/mtk_disp_sec.c:273-297`).
- 이 기기는 SVP 가 MTEE(GenieZone) 위에 있다: `ro.vendor.mtk_svp_on_mtee_support=2`, DT `MTEE` 노드(`KDM/arch/arm64/boot/dts/mediatek/t70pro.dts:57-65`), `disp_mtee_sec`(`mt6789.dts:4793-4800`), `mtk_iommu_pseudo`(`mt6789.dts:5082-5088`).
- **막힌 곳**: 일반 클라이언트는 PRIME 으로만 가져온다. `mtk_gem_prime_import()` → `drm_gem_prime_import_dev()` → `dma_buf_map_attachment` → `mtk_sec_heap_region_map_dma_buf()` 인데, IOMMU 가 MTEE 모드이면(`is_disable_map_sec()`, `KDM/drivers/misc/mediatek/iommu/iommu_pseudo.c:140-150`) `-EINVAL` 을 돌려준다(`KDM/drivers/dma-buf/heaps/mtk_sec_heap_main.c:527-533`). 그래서 보안 버퍼를 아예 평면에 올릴 수 없었다.
- HWC 는 이 길을 쓰지 않는다. 보안 버퍼는 `DRM_IOCTL_MTK_SEC_HND_TO_GEM_HND`(`D/mtk_drm_gem.c` 의 `mtk_drm_sec_hnd_to_gem_hnd`, ioctl 표 `D/mtk_drm_drv.c:11078`)로 넘기고, 이것이 보안 핸들을 GEM 으로 감싼다(`D2/mtk_disp_sec.c` 의 `DISP_SEC_FD_TO_SEC_HDL`). 순정 HWC 문자열에도 이 ioctl 실패 메시지가 있다(`V/lib64/hw/hwcomposer.mtk_common.so`).
- 보안 M4U 초기화는 사용자 공간이 아니라 커널의 신뢰 메모리 모듈이 처음 쓸 때 한다(`KDM/drivers/misc/mediatek/trusted_mem/tee_impl/tee_invoke.c:122`). HWC 가 없어도 빠지는 단계는 없어 보인다(실기 확인 필요).

### 2.5 표시 엔진이 읽을 수 있는 형식
- 평면 형식 목록에는 NV12/NV21/P010 도 있지만(`D/mtk_drm_plane.c:30-43`), OVL 의 형식 변환은 RGB 계열과 `YUYV/UYVY`(한 평면 묶음 형식)만 다룬다(`D/mtk_disp_ovl.c:1667-1720`). NV12 등은 MML(표시 경로 안 MDP)용인데 MT6789 장치 트리에서 `MTK_DRM_OPT_MML_PRIMARY` 가 0 이다(`mt6789.dts:4739,4790`).
- 따라서 디코더의 블록 형식(보안이든 아니든)은 OVL 에 바로 못 올린다. **MDP 변환이 꼭 한 번 필요**하다.
- 일반 클라이언트 모드(HWC 배치 정보 없음)에서는 평면 0·1 만 쓸 수 있고(OVL0_2L 두 층, 커밋 `4e0d04c`), 확대·축소는 거절한다(`D/mtk_drm_plane.c:383-395`). 그래서 MDP 변환이 화면에 나갈 크기까지 맞춰야 한다.
- YUV 층의 색 변환 행렬은 MTK 평면 속성 `DATASPACE` 로 고른다(`D/mtk_drm_plane.c:165`, `D/mtk_disp_ovl.c:2235,2331-2345`). 일반 클라이언트는 이 값을 모르므로 첫 단계는 MDP 가 RGB(XRGB8888)로 내게 하고, 나중에 표준 `COLOR_ENCODING/COLOR_RANGE` 속성을 `DATASPACE` 로 옮기는 커널 패치를 더해 YUYV(대역폭 절반)로 바꾼다.

### 2.6 순정 HWC 의 영상·보안 처리 (K 구성이 대신해야 하는 일)
- `hwcomposer.mtk_common.so` 는 `libdpframework.so` 를 링크하고 `DpAsyncBlitStream2` 로 영상 층을 MDP 로 변환한 뒤 OVL 에 올린다(`AsyncBliterHandler`, `calculateMdpOutSize`, `queryHWSupport ... secure %d`). 보안 층이면 보안 출력 버퍼를 SVP 힙에서 잡는다("#SVP alloc", "Reallocate Slot ... secure").
- `libdpframework.so` 공개 기호: `DpAsyncBlitStream2::setSrcBuffer(int fd, ...)`, `setSrcConfig(..., DpSecure, ...)`, `setDstBuffer(...)`, `setDstConfig(..., DpSecure, ...)`, `setOrientation`, `invalidate`, `queryHWSupport` 등(`nm -D`).
- 이 라이브러리와 `mdp_drv_mt6789.ko`·`cmdq-sec-drv.ko` 는 GPU 와 무관하므로 K 구성에서도 컨테이너에 그대로 있다.

### 2.7 Mir 2.28 과 qtmir (조사 요약)
- atomic-kms 는 주평면 하나만 쓴다(`MIR/src/platforms/atomic-kms/server/kms/atomic_kms_output.h:73-84`, `atomic_kms_output.cpp:302-352,418-479,545-552`). 커서는 옛 ioctl. 원자적 커밋은 동기식이고 TEST_ONLY 도 없다.
- `DisplaySink::overlay()`(`MIR/include/platform/mir/graphics/display_sink.h:36-75`)는 전체 화면 우회 출력만 받는 껍데기다(`atomic-kms/server/kms/display_buffer.cpp:110-136`).
- dma-buf → KMS 프레임버퍼 함수는 이미 있다(`display_buffer.cpp:307-392`, `gbm_bo_import` + `drmModeAddFB2WithModifiers`). 보호 버퍼는 GPU 쪽을 건드리지 않게 `drmPrimeFDToHandle` 로 바꾸는 편이 낫다.
- zpos 는 어디서도 읽지 않는다. GL 출력 표면은 XRGB8888 고정(`gbm-kms/server/buffer_allocator.cpp:528-538`; atomic-kms GBM 할당기는 ARGB8888 도 됨, `atomic-kms/server/gbm_display_allocator.cpp:46`). 아래 깔기(영상이 화면 아래)에는 ARGB 가 필요하다.
- linux-dmabuf v5, 피드백 있음, 외부 전용 허용. 가져오기에 실패하면 `wl_buffer` 가 실패한다(`linux_dmabuf.cpp:447-501,757-876`). 보호 개념은 전혀 없다.
- T70 Mir 패치 4001(`ClientBufferPassthrough`·`ClientBufferPassthroughSink::pass_below`, 보호 버퍼는 EGLImage 없이 1x1 검정), 4002(중첩 출력의 subsurface), 4003(뷰포터), 4004·4005 는 github `t70-pro-multi-os/mir2-packaging` `t70pro`(= `9a79ba8`, 4005 포함)에 있고 빌더 `src/mir2-pkg`(3002 까지)에는 없다. 새 패치는 이 원격 `t70pro` 를 새로 받아 그 위에 얹는다. 4001 의 인터페이스는 K 구성에도 재사용할 수 있다.
- qtmir 구멍 뚫기(`1c86a0da` 보호 구멍, `f5c7aaa8` 크기 바뀐 구멍)는 `ClientBufferPassthrough` 를 보고 투명 노드를 그린 뒤 `swapBuffers` 에서 `pass_below` 를 부른다(`mirsurfaceitem.cpp:264-317,545-560,615-647`, `platformscreen.cpp:535-558`, `screenplatformwindow.cpp:208-216`). 싱크가 이 인터페이스를 안 주면 한 번 기록하고 넘어간다. 즉 **Mir 의 atomic-kms 쪽만 채우면 qtmir 는 거의 그대로 된다.**

### 2.8 우분투 쪽 재생 프로그램 (조사 요약)
- 루트 파일시스템(`/home/builder/out/rootfs/ubuntu-touch-android9plus-rootfs-arm64.tar.gz.manifest`)에는 `gst-hybris`(`libgsthybris.so`, `libgsthybrissink.so`), `media-hub 4.7`, `qtubuntu-media`(Qt5 `libaalmediaplayer.so`), `qtvideonode-plugin` 이 있고 gst-droid 는 없다.
- GStreamer 는 1.28.2. `libgstvideo4linux2.so`, `libgstv4l2codecs.so`, `libgstwaylandsink.so`, `libgstkms.so` 는 있고, `gstreamer1.0-gl`(`libgstopengl.so`)과 Qt 용 qml 싱크는 없다.
- gst-hybris 는 하이브리스 `libmedia` 의 `media_codec_*` 로 MediaCodec 을 쓰고 SurfaceTexture 로 그린다(gst-hybris `874e0cf`: `plugin/src/hybris/gstamchybris.c:162-175,675`, `gsthybrissink.c:74-84`). 하이브리스 EGL 에 묶여 있어 K 에서 그대로는 못 쓴다.
- media-hub 백엔드 선택은 플러그인 파일이 있느냐로 정한다: `libgsthybris.so` 가 있으면 hybris, `libgstmirsink.so` 가 있으면 mir(media-hub `f5e8d38`: `src/service/backend.cpp:37-66`, 싱크 `playbin.cpp:461-475`, 환경 변수 `CORE_MEDIA_SERVICE_VIDEO_SINK_NAME`).
- mir 백엔드에는 이미 dma-buf 를 앱에 넘기는 길이 있다: 서버가 `buffer-export-data{fd,width,height,fourcc,stride,offset}` 를 소켓으로 넘기고(`playbin.cpp:331-349`, `socket_types.h:25-32`), 앱 쪽 `EglVideoSink` 가 `EGL_LINUX_DMA_BUF_EXT` 로 가져온다(`src/lib/MediaHub/egl_video_sink.cpp:229-258`). 다만 한 평면뿐이고, 모디파이어가 없고, `GL_TEXTURE_2D` 로 묶는다. 화면 쪽 `qtvideo-node` 는 이미 `samplerExternalOES` 로 그린다(`shadervideoshader.cpp:38,87`).
- Qt6 Multimedia 6.10.2 는 FFmpeg 백엔드(`libffmpegmediaplugin.so`, 하드웨어 가속은 VAAPI 만)뿐이다.
- droidmedia 는 Halium 16 system.img 에 들어 있다(`/home/builder/halium-16/vendor/halium/droidmedia` `3a9d2f8`). 디코딩 결과는 자기 BufferQueue 로 받고(`private.cpp:75-91,153-175`), 공개 API 로 원래 핸들(`droid_media_buffer_get_handle`, `droidmediabuffer.cpp:264-267`)은 주지만 fd·평면 위치·DRM 형식·모디파이어를 주는 함수는 없다.

### 2.9 GStreamer 1.28.2 의 V4L2·dma-buf 처리 (조사 요약)
- `GST/subprojects/gst-plugins-good/sys/v4l2/gstv4l2object.c:234`: `MM21` → `NV12_16L32S`.
- `GST/subprojects/gst-plugins-base/gst-libs/gst/video/video-info-dma.c:548`: `NV12_16L32S` ↔ `DRM_FORMAT_NV12` + `DRM_FORMAT_MOD_MTK_16L_32S_TILE`(값 `0x0b00000000000001`, `drm_fourcc.h` 의 `DRM_FORMAT_MOD_VENDOR_MTK = 0x0b`).
- V4L2 디코더는 `memory:DMABuf, format=DMA_DRM, drm-format=...` 출력 틀을 갖고 있고 이를 먼저 고른다(`gstv4l2object.c:1751-1757,1898-1905`, `gstv4l2videodec.c:455-506`).
- `glupload` 는 외부 전용 모디파이어를 `GL_TEXTURE_EXTERNAL_OES` 로 바로 가져온다(`gst-libs/gst/gl/gstglupload.c:1907-1925,1957-1959,2027-2039`, `egl/gsteglimage.c:758-796`). `waylandsink` 는 `DMA_DRM` 을 받아 모디파이어까지 linux-dmabuf 로 넘긴다(`ext/wayland/gstwaylandsink.c:78,785`, `gst-libs/gst/wayland/gstwllinuxdmabuf.c:153-166`).

---

## 3. 일반 영상(보호 없음) 설계

### 3.1 기준선: H 구성에서 실제로 되는 것
| 소비자 | H 구성 경로 | 하드웨어 디코딩 |
|---|---|---|
| Qt5 앱(QtMultimedia5 → qtubuntu-media → media-hub) | media-hub 의 hybris 백엔드, gst-hybris amc 디코더 → MTK C2 → 하이브리스 SurfaceTexture | 됨 |
| `lomiri-mediaplayer-app`(Qt6) | Qt6 Multimedia FFmpeg | 안 됨(소프트웨어) |
| 브라우저(Morph, Firefox, Chromium) | 각자 FFmpeg 등 | 안 됨 |
| Waydroid 앱 | 호스트 C2(`c2.mtk.*`)를 호스트 바인더로 | 됨 |

K 구성은 최소한 첫째·넷째 줄을 맞추고, 할 수 있으면 둘째 줄도 넘는다(아래 3.2 의 Qt6 항목).

### 3.2 우분투 앱: V4L2 디코더 직접 사용 (주 경로)
흐름: `파일/스트림 → 파서 → v4l2h264dec(등) [/dev/videoN, 컨테이너의 vpud 가 처리] → DMA_DRM NV12:0x0b00000000000001 dma-buf → (media-hub 소켓 / waylandsink / glupload) → panfrost 가 외부 텍스처로 가져와 GPU 가 타일을 풀어 그림`

바꿀 것:
1. **media-hub**(Qt5 앱의 기준 경로)
   - K 구성에서 `hybris` 대신 새 백엔드 `v4l2`(이름 예시)를 고른다. 선택 조건은 플러그인 파일 유무 대신 `/run/t70pro/gfx-mode`(= `kms`) 로 한다(`backend.cpp:37-66`).
   - playbin 의 비디오 싱크로 dma-buf 를 그대로 내보내는 작은 싱크를 쓴다. mir 백엔드의 `buffer-export-data` 를 두 평면·모디파이어·평면별 위치·피치로 넓힌다(`socket_types.h:25-32`, `playbin.cpp:331-349`).
   - K 에서는 `decoding_service_init`(하이브리스 IGBP)과 `HybrisVideoSink` 를 건너뛴다(`server.cpp:69-86`, `video_sink.cpp:57-63`).
   - 앱 쪽 `EglVideoSink`: `EGL_DMA_BUF_PLANE1_*`, `EGL_DMA_BUF_PLANE0_MODIFIER_LO/HI_EXT` 를 넣고 `GL_TEXTURE_EXTERNAL_OES` 로 묶는다(`egl_video_sink.cpp:229-258`). `qtvideo-node` 는 이미 외부 텍스처를 읽으므로 거기는 손대지 않아도 된다.
2. **GStreamer 플러그인 꾸러미**: `gstreamer1.0-gl` 을 더한다(시험용 `glimagesink`, 앞으로 Qt6 싱크용). `waylandsink` 는 이미 있으므로 첫 실기 시험은 이것으로 한다.
3. **Qt6 앱(선택, H 를 넘는 부분)**: Qt6 Multimedia 의 GStreamer 백엔드 꾸러미를 넣고 K 구성에서 `QT_MEDIA_BACKEND=gstreamer` 로 두면 `lomiri-mediaplayer-app` 도 하드웨어 디코딩이 된다. Ubuntu 26.04 에 그 꾸러미가 있는지는 확인하지 못했다.
4. **브라우저**: H 와 같이 소프트웨어로 둔다(이번 범위 밖). Firefox/FFmpeg 의 `v4l2m2m` 은 `MM21` 을 모르므로 쓰려면 별도 작업이다.

### 3.3 예비 경로: gst-hybris 를 dma-buf 로
V4L2 직접 경로가 실기에서 막히면(예: `vpud` 가 안드로이드 밖 클라이언트를 거절, 꼭 필요한 MTK 전용 컨트롤) 다음으로 간다.
- gst-hybris 의 amc 디코더는 그대로 MediaCodec(→ MTK C2)을 쓰고, 출력은 SurfaceTexture 대신 자기 BufferQueue 로 받는다(droidmedia 의 `private.cpp:75-91` 과 같은 구조).
- 버퍼마다 핸들의 fd 와 매퍼 정보(Android 16 `GraphicBufferMapper::getPlaneLayouts/getPixelFormatFourCC/getPixelFormatModifier`, `frameworks/native/libs/ui/include/ui/GraphicBufferMapper.h:137-156`)로 dma-buf 설명을 만든다. 매퍼가 `NV12_BLK` 에 MTK 모디파이어를 안 주면 HAL 형식 → DRM 형식 표를 둔다(`NV12_BLK` → NV12 + MTK 모디파이어, `NV12` → 선형). 압축 `UFO` 는 GPU 가 못 읽으므로 거절하고 C2 의 색 변환 출력을 강제한다(후보 속성 `vendor.mtk.c2.vdec.force.output.cc`, 미확인).
- 이 경로는 하이브리스 libmedia 를 Mesa EGL 과 같은 프로세스에 싣는다. 하이브리스 EGL 을 건드리지 않게 `libEGL` 을 부르지 않는지 확인해야 한다.

### 3.4 Waydroid 일반 영상
- 디코딩은 지금처럼 호스트 C2. 출력 버퍼는 Waydroid 의 BufferQueue 가 할당하므로, **K 판 Waydroid 이미지도 영상 버퍼만큼은 MTK 할당기로 받아야** C2 가 그 버퍼를 다룰 수 있다(minigbm 핸들은 MTK C2 가 모름).
- 화면: Waydroid 의 SurfaceFlinger 가 GPU 로 합성하든(Waydroid 쪽 Mesa 가 NV12+MTK 모디파이어로 가져옴), hwcomposer 가 영상 층을 subsurface 로 Lomiri 에 넘기든(Lomiri 의 Mesa 가 가져옴), 같은 형식 정보(fd, 평면 위치·피치, NV12, MTK 모디파이어)가 필요하다. MTK 매퍼가 이 값을 표준 메타데이터로 주는지가 첫 확인 항목이다(8절).

### 3.5 화면 합성
- 기본은 GPU 합성: Lomiri(qtmir)가 외부 텍스처로 그린다. 이를 위해 T70 Mir 패치 4005(`ExternalImageTexture`)가 dma-buf 텍스처(`linux_dmabuf.cpp` 의 `DMABufTex`)에도 구현돼야 하고, qtmir `21983c65`(`ExternalImageNode`) 가 K 빌드에 들어가야 한다. 지금 상태로는 Qt5 장면 그래프가 외부 텍스처를 `sampler2D` 로 읽어 그림이 틀린다.
- 비용: 프레임마다 panfrost 가 타일 풀기를 한 번 한다(2.3절). 1440p60 에서 감당할 만하다고 보지만 실기로 잰다.
- 나중(선택): 전력 절약을 위해 영상이 가려지지 않을 때 L1 과 같은 덧평면 경로(MDP 변환 → 평면 0)를 일반 영상에도 쓴다. H 구성의 HWC 가 하던 방식과 같다.

---

## 4. Widevine L1 설계

### 4.1 흐름
```
[Waydroid 넷플릭스]
  MediaDrm/MediaCrypto ─호스트 바인더→ [Halium 컨테이너] Widevine HAL(OEMCrypto L1, TrustKernel TA)   ← H 와 같음
  MediaCodec(secure) ─호스트 바인더→ c2.mtk.avc.decoder.secure → mtk_svp_region-aligned 버퍼(NV12 블록, 보안)
  Waydroid SurfaceFlinger: 보호 층은 GPU 합성에서 빼고 hwcomposer 로
  Waydroid hwcomposer: 보호 층 → 자기 subsurface(SF 프레임 아래) → linux-dmabuf wl_buffer
[Lomiri = qtmir + Mir 2.28 atomic-kms]
  linux-dmabuf: fd 의 exp_name 이 보안 힙 → 보호 버퍼, EGL 가져오기 안 함(1x1 투명 텍스처)
  qtmir: 그 자리에 투명 구멍(혼합 없이), swapBuffers 때 pass_below(보호 버퍼, 화면 위치)
  Mir atomic-kms: MDP 변환 서비스에 (원본 보안 버퍼, 화면 크기·회전) 요청 → 보안 XRGB/YUYV 버퍼 + 펜스
                  PRIME 가져오기(커널 5548bfb 로 됨) → AddFB2 → 한 원자적 커밋에
                  평면 0 = 영상(화면 위치), 평면 1 = Lomiri 화면(ARGB, 미리 곱한 알파)
[커널 mediatek_drm_v1]
  보안 프레임버퍼 → CRTC 보안 모드 자동 → 보안 GCE 로 층 주소(핸들→주소는 TEE 안) → OVL0_2L 층 0
```

### 4.2 커널 (`mediatek_drm_v1`, `mtk_disp_sec`)
- **했음**(10절): 보안 버퍼 PRIME 가져오기(`5548bfb`), 평면 쌓임 순서를 zpos 로 알림(`323271c`), 일반 클라이언트가 평면 두 개를 쓸 때 대역폭 예약(`4f1b2bc`).
- 남은 일:
  1. 표준 `COLOR_ENCODING`/`COLOR_RANGE` 평면 속성을 만들고, 일반 클라이언트 모드에서 MTK `DATASPACE` 가 0 이면 이것으로 YUV 행렬을 고르게 한다(`D/mtk_disp_ovl.c:2331-2345`). 그때 MDP 출력을 XRGB(4바이트) → YUYV(2바이트)로 바꿔 대역폭을 반으로 줄인다.
  2. (선택) 일반 클라이언트 모드에서 한 평면의 RSZ 확대·축소(RPO). 지금은 MDP 가 크기를 맞추므로 필수는 아니다.
  3. 실기 확인 뒤: 보안 모드에서도 F3(블로킹 커밋 대기)의 GCE 완료 콜백이 오는지(보안 GCE 스레드로 바뀜, `D/mtk_drm_crtc.c:17078-17083`).

### 4.3 MDP 변환 서비스 (새 구성요소, 안드로이드 쪽)
- 왜: OVL 이 블록 형식을 못 읽고(2.5절), 일반 클라이언트에는 화면 엔진의 확대·축소가 막혀 있다. 순정에서 이 일을 하는 것은 HWC 안의 `DpAsyncBlitStream2` 다(2.6절). K 구성에는 HWC 가 없으므로 그 부분만 떼어 작은 서비스로 둔다.
- 어디서: Halium 컨테이너의 vendor 프로세스(벤더 `libdpframework.so`, `libdmabufheap.so` 를 써야 하므로). halium-16 트리의 기기 저장소에 넣어 빌드하고, K 구성에서만 켠다(`init` 의 K 전용 rc).
- 하는 일: 입력(dma-buf fd, 크기, 피치, HAL 형식, 자르기, 색 정보, 보안 여부) → 출력 버퍼(서비스가 보안이면 `mtk_svp_region-aligned`, 아니면 `mtk_mm` 힙에서 잡아 서너 장 돌려 씀) → 출력 크기·회전·형식(XRGB8888, 나중 YUYV) → 끝 펜스. `DpAsyncBlitStream2::setSrcConfig(..., DpSecure, ...)`/`setDstConfig(..., DpSecure, ...)` 로 보안 포트를 쓴다.
- 부르는 쪽: Mir(호스트)가 libgbinder 로 컨테이너의 바인더 서비스를 부른다(Waydroid 가 이미 호스트 바인더로 컨테이너 서비스를 쓰는 것과 같은 길). 장치마다 다른 코드가 Mir 에 들어가지 않게, Mir 쪽에는 "보호 버퍼 변환기" 인터페이스만 두고 T70 구현은 따로 싣는 모듈로 한다.
- 헤더 문제: MTK `DpAsyncBlitStream2.h` 공개본이 이 라이브러리 판과 맞는지 확인해야 한다(객체 크기). 안 맞으면 기호를 `dlsym` 으로 부르는 얇은 층을 쓴다. 이 부분이 가장 큰 불확실성이다.
- 대안(먼저 시도할 값싼 길): MTK C2 의 색 변환 단계(`colorConvertPixelFormat`)가 보안 모드에서 OVL 이 읽는 형식(YUYV)을 직접 내게 할 수 있으면 서비스 없이도 되지만, 그래도 화면 크기 맞추기는 남는다. 실기에서 C2 기록을 보고 판단한다(8절).
- 장기 대안: 커널의 MML V4L2 M2M 드라이버(`KDM/drivers/gpu/drm/mediatek/mml/mtk-mml-m2m-adaptor.c`)는 표준 변환 장치지만 MT6789 에는 MML 하드웨어 노드가 없다(MT6789 MDP 는 옛 구조). 이식은 큰 연구라 지금은 하지 않는다.

### 4.4 Mir 2.28 패치 (mir2-packaging `t70pro` 에 4006~4008 로 제안)
1. **4006 linux-dmabuf: 보호 버퍼 알아보기**
   - `create`/`create_immed` 에서 각 평면 fd 의 `/proc/self/fdinfo/<fd>` 의 `exp_name` 을 읽는다. `mtk_svp_region`, `mtk_svp_region-aligned`, `mtk_prot_region*`, `mtk_wfd_region*`, `mtk_svp_page*`, `mtk_sec*` 이면 보호.
   - 보호 버퍼는 EGL 가져오기 확인(`validate_import`)과 EGL 형식 목록 검사(`validate_params`, `linux_dmabuf.cpp:757-782`)를 건너뛰고, `DmabufTexBuffer` 대신 EGLImage 없는 새 버퍼(투명 1x1 텍스처)를 만든다(`:966-1004,1062-1089,1504-1523`).
   - 이 버퍼는 4001 의 `ClientBufferPassthrough` 를 구현한다(`is_protected() = true`). 4001 의 `Description` 은 gralloc 전용이므로 dma-buf 판(평면 fd·위치·피치·DRM 형식·모디파이어)을 더한다.
2. **4007 atomic-kms: 아래 깔기 평면**
   - `ClientBufferPassthroughSink`(4001)를 atomic-kms 싱크에 구현한다(`display_buffer.cpp:394-422` 의 할당기 선택, `post()` `:158-207`).
   - `pass_below` 로 받은 보호 버퍼를 "보호 버퍼 변환기"로 화면 크기 버퍼로 바꾸고, `drmPrimeFDToHandle` + `drmModeAddFB2WithModifiers` 로 프레임버퍼를 만든다(GPU 쪽 `gbm_bo_import` 는 쓰지 않음).
   - `page_flip`/`set_crtc`(`atomic_kms_output.cpp:302-352,418-479`)이 평면 두 개를 한 커밋에 싣게 한다: zpos 가 더 큰 평면(=평면 1)에 GL 화면(ARGB, `pixel blend mode` = 미리 곱함), 주평면(=평면 0)에 영상. 평면 찾기는 `kms_connector.cpp:93-257` 에 zpos 를 읽는 함수를 더한다. 먼저 `DRM_MODE_ATOMIC_TEST_ONLY` 로 시험하고, 안 되면 영상 없이(검정 구멍) 화면만 낸다.
   - 보호 영상이 없으면 예전처럼 화면을 주평면 하나로 낸다(대역폭 절약). `reset`/`clear_crtc`(`:231-267,366-416`)가 평면 1 을 끈다.
   - 변환 출력 버퍼와 원본 wl_buffer 는 다음 화면 전환이 끝날 때까지 붙잡는다(`display_sink.h:130-132` 의 수명 관리 옆에).
3. **4008 출력 표면 ARGB**: K 구성에서 GL 출력 표면을 ARGB8888 로 만든다(atomic-kms GBM 할당기는 이미 지원, `gbm_display_allocator.cpp:46`). 주평면에 낼 때는 `pixel blend mode` 를 "None" 으로 두어 지금과 같게 보인다.
- 화면 회전: `DisplaySink::transformation()` 이 단위 변환이 아니면 MDP 변환에서 같이 돌린다(평면 회전 속성은 쓰지 않음).
- 시험 순서: 보호가 아닌 XRGB/YUYV 시험 클라이언트로 평면 순서·구멍·혼합을 먼저 확인하고(변환기 없이 통과), 그다음 보안 버퍼로 간다.

### 4.5 qtmir
- `1c86a0da`(보호 구멍), `f5c7aaa8`(크기 바뀐 구멍)을 그대로 쓴다. 바꿀 것은 (1) `canPassThrough` 가 dma-buf 판 `ClientBufferPassthrough` 도 받게, (2) 창 픽셀 → 출력 좌표 변환을 atomic-kms 싱크 기준으로 맞추는 것, (3) `consumed()` 를 atomic-kms 쪽 화면 전환 뒤에 부르는 것 정도다.
- 이 패치들은 빌더 `src/qtmir`(`80a83c72`)에는 없고 github `t70-pro-multi-os/qtmir` `t70pro`(= `087f7fac`, 구멍·외부 텍스처·K 용 D-Bus 서비스 포함)에 있다. K 빌드가 이 가지를 쓰는지 확인해야 한다.

### 4.6 Waydroid (K 판 이미지)
- 보호 층 처리 구조는 H 패치(`hardware-waydroid-hwcomposer-protected-overlay.patch`)와 같다: 보호 층은 SurfaceFlinger GPU 합성에서 빼고 자기 subsurface 에, SF 프레임 아래에 둔다.
- 다른 점: 버퍼를 `android_wlegl` 이 아니라 linux-dmabuf 로 넘긴다. fd 는 핸들의 fd, 평면 위치·피치·DRM 형식·모디파이어는 매퍼에서. 보호 표시는 따로 보낼 필요가 없다(Mir 가 `exp_name` 으로 앎). CPU 로 읽거나 GPU 로 가져오려는 시도를 하면 안 된다(실패하거나 오류).
- Widevine 자체는 H 와 같다(`WIDEVINE.md`): 호스트 HAL 을 호스트 바인더로, `persist.waydroid.widevine_l1=true`.

### 4.7 컨테이너(호스트 안드로이드) 쪽 전제
K 구성에서도 다음이 돌아야 한다. 모두 GPU 와 무관하지만 K 의 컨테이너 기동 방식(다른 세션)이 빼지 않는지 확인해야 한다.
- `teed`, `tkcore*.ko`, `gz_*.ko`, `trusted_mem.ko`, `mtk_sec_heap.ko`, `iommu_gz.ko`, `cmdq-sec-drv.ko`, `mtk_disp_sec.ko`, `widevine_driver.ko`
- `v3avpud-64b`, `mtk-vcu/vcodec*.ko`, `vdec-fmt.ko`, `mdp_drv_mt6789.ko`
- C2 서비스, Widevine HAL, MTK 할당기·매퍼(`android.hardware.graphics.allocator-V2-service-mediatek`). 할당기·매퍼는 `libged`·`libgpud`·`libmtk_mali_user` 를 링크한다(`readelf -d`). kbase·`ged.ko` 없이 할당이 되는지는 실기 확인이 필요하다. 안 되면 Waydroid 영상과 예비 경로가 모두 막힌다.

---

## 5. 구성요소별 변경 목록

| 구성요소 | 변경 | 맡을 곳 | 상태 |
|---|---|---|---|
| 커널 `mediatek_drm_v1`/`mtk_disp_sec` | 보안 PRIME 가져오기, zpos, 두 평면 대역폭 | 이 작업 | 커밋 3개, 컴파일 확인 |
| 커널 | `COLOR_ENCODING/RANGE` → `DATASPACE`, (선택) 일반 모드 RSZ | 다음 단계 | 안 함 |
| 커널 모듈 목록(K) | 2.1·4.7 의 모듈 유지 | 모듈 목록 세션 | 확인 요청 |
| 컨테이너 K 기동 | vpud·C2·TEE·할당기·MDP 유지, HWC·PQ 끔 | 컨테이너 세션 | 확인 요청 |
| MDP 변환 서비스 | 새 vendor 서비스 + 호스트 libgbinder 클라이언트 | 다음 단계 | 설계만 |
| Mir 2.28 | 4006 보호 dma-buf, 4007 아래 깔기 평면, 4008 ARGB 출력, 4005 를 `DMABufTex` 에도 | 다음 단계 | 설계만 |
| qtmir | 구멍 패치 재사용 + dma-buf 판 허용 + 좌표 | 다음 단계 | 설계만 |
| media-hub / qtubuntu-media 쪽 | K 백엔드(V4L2 + dma-buf), `EglVideoSink` 두 평면·모디파이어·외부 텍스처 | 다음 단계 | 설계만 |
| GStreamer 꾸러미 | `gstreamer1.0-gl` 추가, (선택) Qt6 GStreamer 백엔드 | 루트 파일시스템 레시피 | 안 함 |
| gst-hybris | (예비) dma-buf 출력 | V4L2 실패 시 | 안 함 |
| Mesa | 변경 없음(26.0.8 이 MTK 타일 가져오기 지원) | - | - |
| Waydroid 이미지 | MTK 할당기 유지 + Mesa 의 MTK 메타데이터 가져오기, hwcomposer linux-dmabuf(여러 평면, 보호 층 subsurface) | Waydroid 세션 | 요청(9절) |

---

## 6. 순서와 실기 점검 (실기 한 번에 한 묶음, 모든 단계가 기록을 남기게)

| 순서 | 내용 | 실기 | 통과 기준 |
|---|---|---|---|
| 0 | 커널 커밋 3개(했음) | - | 컴파일 확인 |
| R1 | **H 구성 그대로(평소 부팅), 읽기만 하는 조사 스크립트 한 번**: 8절 1~6번 | 1회 | 기록 파일만 남김, 아무것도 쓰지 않음 |
| 1 | R1 결과로 결정: V4L2 직접 가능 여부, C2 출력 형식, 매퍼 메타데이터, `is_disable_map_sec` | - | - |
| 2 | Mir 4006~4008 + 시험용 변환기(통과만) 작성, 빌더의 QEMU 가상 시험(`vmtest`)으로 평면 두 개 대신 GL 경로 회귀만 확인 | - | 기존 화면 회귀 없음 |
| 3 | MDP 변환 서비스 작성·빌드(halium-16) | - | 빌드 |
| 4 | media-hub K 백엔드 + `EglVideoSink` | - | 빌드 |
| R2 | **K 구성 한 번(panfrost-once)**: 커널(3커밋 포함)·Mir·서비스 넣은 RC. 순서대로 (a) `modetest` 로 zpos·평면 1 ARGB 혼합·구멍, (b) 보안 시험 버퍼(보안 힙에서 직접 잡은 버퍼)를 PRIME 으로 가져와 평면 0 에 올림 → `dmesg` 의 보안 GCE 기록, (c) `gst-launch-1.0 ... v4l2h264dec ! waylandsink` 를 Lomiri 안에서, (d) media-hub 로 Qt5 앱 재생 | 1회 | 각 항목 기록, 패닉 없이 kbase 로 되돌아옴 |
| 5 | Waydroid K 이미지(Waydroid 세션) | - | - |
| R3 | **K 구성: Waydroid 넷플릭스 L1**(`l1-device-round.sh` 의 K 판) | 1회 | `dumpsys media.drm` L1, 화면에 영상, 캡처는 검정(보호 정상) |
| 6 | L1 을 K 기본으로, YUYV 출력·`COLOR_ENCODING` | - | - |

- R2(b)는 디코더 없이 커널 보안 경로만 따로 본다. 화면이 멈추면 kbase 부팅으로 돌아가므로(panfrost-once) 기기는 안전하다.
- 각 실기 스크립트는 기기 명령 규칙에 따라 스크립트 파일로 만들고, 결과는 `/var/log/t70pro-gpu/latest/` 같은 남는 곳에 쓴다.

---

## 7. 위험
1. **MDP 서비스의 헤더·ABI**: `libdpframework` 의 C++ 클래스를 바깥에서 부르는 일이라 판이 안 맞으면 죽는다. 공개 헤더와 기호를 맞춰 보고, 안 되면 `dlsym` 층. L1 일정에서 가장 큰 위험.
2. **보안 GCE·MTEE 경로를 HWC 없이 쓰는 것은 처음**: 커널이 자동으로 한다고 읽었지만, TEE 쪽이 HWC 가 미리 해 두던 무엇(세션 등)을 기대할 수 있다. R2(b)에서 따로 본다.
3. **`is_disable_map_sec()` 가 거짓이면** 일반 가져오기가 원래 길로 가는데, 그때 보안 버퍼의 IOVA 매핑이 화면 장치에 되는지, OVL 이 그 주소로 읽는지 다시 봐야 한다(이번 패치는 MTEE 일 때만 작동).
4. **OVL 두 층 대역폭**: 이번 커밋으로 예약은 늘렸지만 MMDVFS 가 실제로 따라오는지 실기로 본다(밑돌면 화면 깨짐, `DSI_UNDERRUN`).
5. **블로킹 커밋 대기(F3)와 보안 GCE**: 보안 모드에서 완료 콜백이 오지 않으면 Mir 가 프레임마다 100ms 기다린다.
6. **MTK 할당기·매퍼가 kbase 없이 도는지**(4.7절). 안 되면 Waydroid 영상 전체가 막힌다.
7. **V4L2 직접 경로의 MTK 특이점**: 필수 전용 컨트롤, 해상도 바뀜 처리, `vpud` 의 클라이언트 확인. 막히면 3.3 예비 경로.
8. **프레임마다의 GPU 타일 풀기 비용**(2.3절). 4K 는 하드웨어 한계(2560x1440) 밖이라 해당 없음.
9. **qtmir Qt5 외부 텍스처**: 4005 가 `DMABufTex` 에 없으면 YUV 가 틀리게 보인다(3.5절).
10. **화면 회전**: 회전 상태에서 평면 좌표·MDP 회전 맞추기. 처음에는 기본 방향만 지원하고 회전 중에는 GPU 쪽 검정 구멍으로 물러난다.

---

## 8. 실기로 읽어야 할 것 (R1, H 구성에서 읽기만)
1. 디코더 노드와 형식: `v4l2-ctl --list-devices`, 디코더 노드마다 `v4l2-ctl -d /dev/videoN --all --list-formats-out --list-formats --list-ctrls-menus`(출력 형식을 H264 로 설정한 뒤 캡처 형식도). `MM21` 만인지, 선형 `NV12` 도 있는지.
2. GStreamer: `gst-inspect-1.0 video4linux2` 로 생기는 디코더 이름, `GST_DEBUG=v4l2*:5 gst-launch-1.0 filesrc location=<짧은 H.264 파일> ! qtdemux ! h264parse ! v4l2h264dec ! fakesink` 의 협상 결과(`DMA_DRM` 여부)와 성공 여부. vpud 기록(`logcat -s vpud`).
3. 보안 매핑: `dmesg | grep -i "iommu_sec_pa_mode\|mtee\|pseudo"`, `ls -l /dev/dma_heap/`.
4. C2 출력 형식: 일반·보안 재생 때 C2 기록의 `format:%d(%s) ... secureMode=%d, useFmt: %d outAfbc: %d` 줄과 `CC output`/`colorConvertPixelFormat` 줄(L1 라운드 스크립트에 이 grep 을 더함).
5. 매퍼 메타데이터: `NV12_BLK` 버퍼에 대해 MTK 매퍼가 주는 DRM fourcc·모디파이어·평면 배치(작은 안드로이드 쪽 시험 프로그램, 또는 Waydroid 세션의 hwcomposer 기록).
6. HWC 의 보안 처리 순서: H 구성에서 L1 재생 중 `dmesg | grep -i "svp\|sec_on\|sec_hnd\|mtee"` 와 HWC 기록(`#SVP`, `secure`) — K 에서 무엇을 대신해야 하는지 대조용.
7. (K 구성 R2 에서) 할당기·매퍼가 kbase 없이 도는지: `logcat` 의 allocator 오류, `dumpsys SurfaceFlinger` 대신 `lshal`/`service list` 로 확인.

---

## 9. 다른 세션에 요청할 것
### Waydroid 세션
1. K 판 이미지에서 **영상 버퍼(일반·보호)는 MTK 할당기**로 받아야 호스트 C2 가 돈다. Mesa(panfrost)는 MTK 매퍼의 표준 메타데이터로 버퍼를 가져와야 한다(Mesa 의 u_gralloc IMapper 경로). minigbm 으로 바꾸면 하드웨어 디코딩과 L1 이 모두 빠진다.
2. hwcomposer 의 linux-dmabuf 경로가 **여러 평면**(NV12: 평면 1 위치·피치)과 **모디파이어**(`NV12_BLK` → `0x0b00000000000001`)를 보내게 해 달라. 지금은 평면 0 만 보낸다(`gralloc_handler.cpp:191`).
3. **보호 층**: H 패치와 같이 자기 subsurface(SF 프레임 아래)에 두되 linux-dmabuf 로 보내고, 그 버퍼는 CPU 로 읽거나 GPU 로 가져오지 말 것. 보호 표시는 따로 필요 없다(Lomiri 가 dma-buf 를 만든 힙 이름으로 판단). 만약 Waydroid 쪽에서 명시 표시가 더 편하면 알려 달라(작은 사설 프로토콜로 바꿀 수 있음).
4. 8절 5번(매퍼가 `NV12_BLK`·`UFO` 에 주는 메타데이터)을 hwcomposer 기록으로 남겨 주면 R1 을 줄일 수 있다.
5. `persist.waydroid.widevine_l1=true` 는 K 판에서도 그대로.

### 모듈 목록 세션 / 컨테이너 세션
- 4.7절 목록이 K 구성에서도 올라오는지. 특히 `mtk_disp_sec.ko` 는 이번 커널 변경과 짝이므로 `mediatek_drm_v1.ko` 와 같은 빌드의 것을 함께 넣어야 한다.
- K 에서 HWC·PQ 를 끄더라도 `v3avpud-64b`, C2, Widevine HAL, `teed`, 할당기는 남길 것.

---

## 10. 이번에 한 일

작업 트리 `WT` = `/home/builder/src/wt/kdm-kms-secure`, 가지 `t70pro-kms-secure`(기준 `t70pro` `7a0cb7a`). 푸시하지 않음.

| 커밋 | 내용 |
|---|---|
| `5548bfb` | 일반 KMS 클라이언트가 MTEE 보안 영상 버퍼를 PRIME 으로 가져옴. HWC 배치 정보가 없고 SVP 가 MTEE 일 때 `mtk_gem_prime_import()` 가 보안 힙 dma-buf 를 알아보고(`DISP_SEC_CHECK`), HWC 의 `MTK_SEC_HND_TO_GEM_HND` 와 같은 GEM(보안 핸들 주소, `sec_id`)을 만든다(`D/mtk_drm_gem.c:577-656`). 새 이벤트 `DISP_SEC_DMABUF_TO_SEC_HDL`(`D2/mtk_disp_sec.c:387-445`, 열거형 끝에 추가). 객체는 살아 있는 동안 dma-buf 참조를 따로 쥔다(`sec_dma_buf`, 두 헤더 사본의 구조체 끝). H 구성은 그대로. |
| `323271c` | 모든 평면에 고정 zpos(= CRTC 안 평면 번호)를 붙이고 재설정 때 상태에 채움(`D/mtk_drm_plane.c:200-208,880-895`). HWC 는 zpos 를 읽지 않음. |
| `4f1b2bc` | 일반 클라이언트가 평면 여러 개를 켜면 평면마다 한 층(400)씩 대역폭 예약(`D/mtk_drm_crtc.c:8750-8790`). 평면 하나면 예전과 같음. |

컴파일 확인(실기 아님): kleaf 의 `modules_prepare_outdir.tar.gz` 위에 DDK 가 만든 Kbuild·cflags 를 그대로 써서 `mtk_drm_gem.o`, `mtk_drm_fb.o`, `mtk_drm_plane.o`, `mtk_drm_crtc.o`, `mtk_disp_sec.o` 를 만들었다. 모듈 빌드가 꺼 둔 `implicit-function-declaration` 을 오류로 켜서도 통과(`mtk_drm_crtc.o` 는 원래부터 있던 int 변환 경고 두 개 때문에 그 항목만 뺌). 링크·modpost 는 하지 않았다. 새로 쓰는 커널 기호 `drm_plane_create_zpos_immutable_property`, `drm_gem_private_object_init`, `dma_buf_put` 는 모두 허용 목록(`abi_symbollist.raw`)에 있다.

기기에 넣으려면: kleaf 로 `mediatek_drm_v1.ko` 와 `mtk_disp_sec.ko` 를 함께 빌드해 두 모듈을 같이 바꿔야 한다(구조체 끝 칸과 새 이벤트 번호를 둘이 같이 씀). 다른 KMS 작업 가지(`t70pro-kms-flip`, `t70pro-kms-modules`)와 겹치는 파일은 `mtk_drm_crtc.c`·`mtk_drm_plane.c` 일 수 있으니 합칠 때 확인한다.
