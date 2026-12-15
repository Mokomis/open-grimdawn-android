#ifndef OGD_GUEST_LAYOUT_H
#define OGD_GUEST_LAYOUT_H

/*
 * Verified 32-bit guest struct offsets and export-first symbol anchors for
 * Open Grim Dawn Android.
 *
 * Rules (AGENTS.md):
 * - Never use raw struct offsets in hand-written C code; add verified fields here.
 * - Guest addresses are 32-bit offsets read with ld8/ld32/st32, not C structs.
 * - Unproven fields are named UNKNOWN_<offset>; never guess meanings.
 *
 * Evidence baseline: analysis/Grim-Dawn-PE32-Neon.md (§7).
 * Preferred VA notation: X = Grim Dawn.exe, E = Engine.dll, G = Game.dll,
 * D = Direct3D11.dll, I = DirectInput.dll, S = DS8Sound.dll.
 */

/* -------------------------------------------------------------------------
 * Verified 32-bit Guest Struct Offsets
 * ------------------------------------------------------------------------- */

/* GAME::Engine (Engine.dll) */
#define ENGINE_NORMAL_SETTINGS_PATH     0x0084u /* 24B std::string: E:10008D90 lea eax,[ecx+84], X:40CD53 */
#define ENGINE_GRAPHICS_ENGINE          0x013Cu /* 4B GraphicsEngine*: E:1006792E store, E:10069E80 load */
#define ENGINE_INPUT_DEVICE             0x0140u /* 4B InputDevice*: E:10067C74 store, E:10069EB0 load, E:1006AF82 poll */
#define ENGINE_RESOURCE_LOADER          0x0148u /* 4B ResourceLoader*: E:10067A65 store, E:10067A6E load */
#define ENGINE_SAVE_PATH                0x0160u /* 24B std::string: E:10066BB0 lea eax,[ecx+160], E:10066B96 */

/* GAME::GameEngine (Game.dll) */
#define GAME_ENGINE_CLOUD_STORAGE       0x2925Au /* 1B bool: G:1026B7C0 mov al,[ecx+2925A], G:1026B7D6 store */
#define GAME_ENGINE_INPUT_MODE          0x29330u /* 4B InputMode (0=key,1=mouse,2=joystick): G:10269F50/10269F66 */

/* GAME::Steamworks (Engine.dll) */
#define STEAMWORKS_INITIALIZED          0x0000u /* 1B bool: E:10183E27 mov [ebx],al, E:10183F50 mov al,[ecx] */

/* GAME::GraphicsEngine (Engine.dll) */
#define GRAPHICS_ENGINE_RENDER_DEVICE   0x0038u /* 4B RenderDevice*: E:1008246F/77 store, E:100203C0 getter */
#define GRAPHICS_ENGINE_WIDTH           0x0040u /* 4B uint32_t: E:10083730 getter, E:10085495 store */
#define GRAPHICS_ENGINE_HEIGHT          0x0044u /* 4B uint32_t: E:10037690 getter, E:1008549B store */
#define GRAPHICS_ENGINE_CUSTOM_UI_SCALE 0x013Eu /* 1B bool: E:10083A56 mov [ecx+13E],al, E:1008399F test */

/* GAME::RenderDeviceSettings (Direct3D11.dll) */
#define RENDER_SETTINGS_WIDTH           0x0004u /* 4B uint32_t: D:10003CCC [edi+4] -> [esi+2C] */
#define RENDER_SETTINGS_HEIGHT          0x0008u /* 4B uint32_t: D:10003CD5 [edi+8] -> [esi+30] */
#define RENDER_SETTINGS_FLAGS           0x0014u /* 4B bitfield (bit0=fullscreen, bit1=sync, bit2=buffers): D:10003CA4..3CC9 */
#define RENDER_SETTINGS_SAMPLE_COUNT    0x0018u /* 4B uint32_t: D:10003D0F..16 cmp/cmovg -> [esi+48] */
#define RENDER_SETTINGS_REFRESH_NUM     0x0020u /* 4B uint32_t: D:10003CD8 -> [esi+34] */
#define RENDER_SETTINGS_REFRESH_DEN     0x0024u /* 4B uint32_t: D:10003CE1 -> [esi+38] */

/* GAME::Direct3DDevice11 (Direct3D11.dll) */
#define D3D11_DEV_DEVICE                0x0020u /* 4B ID3D11Device*: D:100062F1 -> D:1000631D output */
#define D3D11_DEV_IMMEDIATE_CONTEXT     0x0024u /* 4B ID3D11DeviceContext*: D:100062FE -> D:1000631D output */
#define D3D11_DEV_PRIMARY_SWAPCHAIN     0x0028u /* 4B IDXGISwapChain*: D:10003DBD out, D:1000733B mov eax,[esi+28] */
#define D3D11_DEV_SWAPCHAIN_DESC        0x002Cu /* 60B DXGI_SWAP_CHAIN_DESC: D:10003DC1 lea edx,[esi+2C] */
#define D3D11_DEV_PRESENT_SYNC_INTERVAL 0x00A8u /* 4B UINT: D:10003CB0 store, D:1000732D push [esi+A8] */

/* GAME::DirectInputDevice (DirectInput.dll) */
#define DINPUT_DEV_POLL_REARM_TIME      0x02D8u /* 4B uint32_t: I:10003870 sub ecx,[edi+2D8], I:10003882 store */
#define DINPUT_DEV_XINPUT_POLL_GATE     0x02DCu /* 1B bool: I:1000385F cmp, I:10003888 set, I:100040C8 clear */

/* GAME::SoundManager (Engine.dll) */
#define SOUND_MGR_CREATE_FN             0x0004u /* 4B CreateSoundSystem fn ptr: E:10176B60 */
#define SOUND_MGR_DESTROY_FN            0x0008u /* 4B DestroySoundSystem fn ptr: E:10176B68 */
#define SOUND_MGR_INSTANCE              0x000Cu /* 4B SoundSystem*: E:10176B7D */

/* Unproven event payload fields (Grim Dawn.exe input receiver) */
#define MOUSE_EVENT_UNKNOWN_04          0x0004u /* 4B float tested nonzero (ucomiss): X:4A341D */
#define MOUSE_EVENT_UNKNOWN_08          0x0008u /* 4B float tested nonzero (ucomiss): X:4A342B */
#define JOYSTICK_EVENT_UNKNOWN_00       0x0000u /* 4B code compared against 1, 2, 3: X:4A3657 */
#define JOYSTICK_EVENT_UNKNOWN_04       0x0004u /* 4B float tested nonzero (ucomiss): X:4A3668 */
#define JOYSTICK_EVENT_UNKNOWN_08       0x0008u /* 4B float tested nonzero (ucomiss): X:4A3676 */

/* -------------------------------------------------------------------------
 * Patch-Resilient Export-First Symbol Anchors (§7)
 * ------------------------------------------------------------------------- */

/* Engine.dll */
#define OGD_SYM_ENGINE_SET_NORMAL_SETTINGS_PATH "?SetNormalSettingsPath@Engine@GAME@@QAEXABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@@Z"
#define OGD_SYM_RENDER_DEVICE_LOST              "?DeviceLost@RenderDevice@GAME@@UAE_NXZ"
#define OGD_SYM_GFX_GET_RENDER_DEVICE           "?GetRenderDevice@GraphicsEngine@GAME@@QAEPAVRenderDevice@2@XZ"
#define OGD_SYM_ENGINE_GET_BASE_DATA_PATH       "?GetBaseDataPathFromOptions@Engine@GAME@@QAEXAAV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@_N@Z"
#define OGD_SYM_ENGINE_SET_SAVE_PATH            "?SetSavePath@Engine@GAME@@QAEXABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@@Z"
#define OGD_SYM_ENGINE_GET_SAVE_PATH            "?GetSavePath@Engine@GAME@@QBEABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@XZ"
#define OGD_SYM_ENGINE_INITIALIZE               "?Initialize@Engine@GAME@@UAEXPAVEWindow@2@ABVGraphicsEngineSettings@2@_NPAVFileSystem@2@ABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@_N54555@Z"
#define OGD_SYM_ENGINE_UPDATE                   "?Update@Engine@GAME@@QAEXPBVSphere@2@PBVWorldFrustum@2@_N1@Z"
#define OGD_SYM_ENGINE_RENDER                   "?Render@Engine@GAME@@QAEXXZ"
#define OGD_SYM_ENGINE_PRESENT_SURFACE          "?PresentSurface@Engine@GAME@@QAEXXZ"
#define OGD_SYM_ENGINE_GET_GRAPHICS_ENGINE      "?GetGraphicsEngine@Engine@GAME@@QBEPAVGraphicsEngine@2@XZ"
#define OGD_SYM_ENGINE_GET_INPUT_DEVICE         "?GetInputDevice@Engine@GAME@@QAEPAVInputDevice@2@XZ"
#define OGD_SYM_ENGINE_PROCESS_USER_INPUT       "?ProcessUserInput@Engine@GAME@@QAEXXZ"
#define OGD_SYM_GFX_CREATE_DEVICE_BY_NAME       "?CreateDevice@GraphicsEngine@GAME@@QAE_NABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@_N@Z"
#define OGD_SYM_GFX_CREATE_DEVICE               "?CreateDevice@GraphicsEngine@GAME@@QAE_NPAVEWindow@2@ABVGraphicsEngineSettings@2@@Z"
#define OGD_SYM_GFX_GET_UI_SCALE_FACTOR         "?GetUIScaleFactor@GraphicsEngine@GAME@@QBEMXZ"
#define OGD_SYM_GFX_ENABLE_CUSTOM_UI_SCALING    "?EnableCustomUIScaling@GraphicsEngine@GAME@@QAEX_N@Z"
#define OGD_SYM_GFX_UPDATE_FROM_OPTIONS         "?UpdateFromOptions@GraphicsEngine@GAME@@QAE_NXZ"
#define OGD_SYM_GFX_SET_RESOLUTION              "?SetResolution@GraphicsEngine@GAME@@QAEXII@Z"
#define OGD_SYM_CANVAS_SET_VIEWPORT             "?SetViewport@GraphicsCanvas@GAME@@QAEXABVViewport@2@@Z"
#define OGD_SYM_SCENE_SET_VIEWPORT              "?SetViewport@GraphicsScene@GAME@@QAEXABVViewport@2@@Z"
#define OGD_SYM_SHADER2_INITIALIZE              "?Initialize@GraphicsShader2@GAME@@UAE?AW4InitResult@Resource@2@ABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@PBXH@Z"
#define OGD_SYM_INPUT_DEVICE_CREATE             "?Create@InputDevice@GAME@@SAPAV12@XZ"
#define OGD_SYM_RENDER_DEVICE_CREATE            "?Create@RenderDevice@GAME@@SAPAV12@PBD_N@Z"
#define OGD_SYM_SOUND_MANAGER_INITIALIZE        "?Initialize@SoundManager@GAME@@QAE_NPAVEWindow@2@ABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@@Z"
#define OGD_SYM_STEAMWORKS_INITIALIZE           "?Initialize@Steamworks@GAME@@QAE_NXZ"
#define OGD_SYM_STEAMWORKS_IS_INITIALIZED       "?IsInitialized@Steamworks@GAME@@QBE_NXZ"
#define OGD_SYM_STEAMWORKS_UPDATE               "?Update@Steamworks@GAME@@QAEXH@Z"
#define OGD_SYM_STEAMWORKS_SHUTDOWN             "?Shutdown@Steamworks@GAME@@QAEXXZ"
#define OGD_SYM_STEAMWORKS_IS_IN_OFFLINE_MODE   "?IsInOfflineMode@Steamworks@GAME@@QAE_NXZ"
#define OGD_SYM_STEAMWORKS_CLOUD_WRITE          "?CloudWrite@Steamworks@GAME@@QBE_NABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@PBXI_N@Z"
#define OGD_SYM_STEAMWORKS_CLOUD_READ           "?CloudRead@Steamworks@GAME@@QBE_NABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@PAXI@Z"
#define OGD_SYM_WINWINDOW_PROCESS_MESSAGES      "?ProcessMessages@WinWindow@GAME@@UAE_NXZ"
#define OGD_SYM_WINWINDOW_WINDOW_PROC           "?WindowProc@WinWindow@GAME@@CGJPAUHWND__@@IIJ@Z"

/* Game.dll */
#define OGD_SYM_GAME_GET_ROOT_SAVE_PATH         "?GetRootSavePath@GameEngine@GAME@@SA?AV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@XZ"
#define OGD_SYM_GAME_UPDATE                     "?Update@GameEngine@GAME@@QAEXH@Z"
#define OGD_SYM_GAME_INITIALIZE                 "?Initialize@GameEngine@GAME@@QAEXXZ"
#define OGD_SYM_GAME_GET_BASE_FOLDER            "?GetBaseFolder@GameEngine@GAME@@SA?AV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@XZ"
#define OGD_SYM_GAME_GET_USER_SETTINGS_FOLDER   "?GetUserSettingsFolder@GameEngine@GAME@@SA?AV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@XZ"
#define OGD_SYM_GAME_GET_GAME_SETTINGS_FOLDER   "?GetGameSettingsFolder@GameEngine@GAME@@SA?AV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@XZ"
#define OGD_SYM_GAME_GET_USER_SAVE_DATA_FOLDER  "?GetUserSaveDataFolder@GameEngine@GAME@@QBE?AV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@XZ"
#define OGD_SYM_GAME_GET_FULL_SAVE_FOLDER       "?GetFullSaveFolder@GameEngine@GAME@@QBE?AV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@PAVPlayer@2@@Z"
#define OGD_SYM_GAME_GET_INPUT_MODE             "?GetInputMode@GameEngine@GAME@@QBE?AW4InputMode@2@XZ"
#define OGD_SYM_GAME_SET_INPUT_MODE             "?SetInputMode@GameEngine@GAME@@QAEXW4InputMode@2@@Z"
#define OGD_SYM_GAME_GET_CLOUD_STORAGE          "?GetCloudStorage@GameEngine@GAME@@QBE_NXZ"
#define OGD_SYM_GAME_SET_CLOUD_STORAGE          "?SetCloudStorage@GameEngine@GAME@@QAEX_N@Z"
#define OGD_SYM_GAME_INITIALIZE_OBJECTS         "InitializeObjects"

/* Direct3D11.dll */
#define OGD_SYM_D3D11_CREATE_SWAP_CHAIN         "?CreateSwapChain@Direct3DDevice11@GAME@@AAEXABURenderDeviceSettings@2@@Z"
#define OGD_SYM_D3D11_INITIALIZE                "?Initialize@Direct3DDevice11@GAME@@UAE_NXZ"
#define OGD_SYM_D3D11_CREATE_PRIMARY_SURFACE    "?CreatePrimarySurface@Direct3DDevice11@GAME@@UAEPAVRenderSurface@2@PAVEWindow@2@ABURenderDeviceSettings@2@@Z"
#define OGD_SYM_D3D11_PRESENT_SURFACE           "?PresentSurface@Direct3DDevice11@GAME@@UAEXPAVRenderSurface@2@@Z"
#define OGD_SYM_D3D11_CREATE_VERTEX_SHADER      "?CreateVertexShader@Direct3DDevice11@GAME@@UAEPAVRenderVertexShader@2@ABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@PBXI@Z"
#define OGD_SYM_D3D11_CREATE_PIXEL_SHADER       "?CreatePixelShader@Direct3DDevice11@GAME@@UAEPAVRenderPixelShader@2@ABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@PBXI@Z"
#define OGD_SYM_D3D11_RESET_DEVICE              "?ResetDevice@Direct3DDevice11@GAME@@UAE_NABURenderDeviceSettings@2@@Z"
#define OGD_SYM_D3D11_VFTABLE_WIN_EVENT         "??_7Direct3DDevice11@GAME@@6BWindowEventHandler@1@@"
#define OGD_SYM_D3D11_VFTABLE_RENDER_DEVICE     "??_7Direct3DDevice11@GAME@@6BRenderDevice@1@@"

/* DirectInput.dll */
#define OGD_SYM_DINPUT_INITIALIZE               "?Initialize@DirectInputDevice@GAME@@UAE_NPAVEWindow@2@HH@Z"
#define OGD_SYM_DINPUT_UPDATE                   "?Update@DirectInputDevice@GAME@@UAEXXZ"
#define OGD_SYM_DINPUT_PROCESS_KEY_EVENTS       "?ProcessKeyEvents@DirectInputDevice@GAME@@AAEXXZ"
#define OGD_SYM_DINPUT_PROCESS_JOYSTICK_EVENTS  "?ProcessJoystickEvents@DirectInputDevice@GAME@@AAEXXZ"

/* DS8Sound.dll */
#define OGD_SYM_DS8_UPDATE_STREAMS              "?UpdateStreams@DS8SoundSystem@GAME@@AAE_NXZ"
#define OGD_SYM_DS8_INITIALIZE                  "?Initialize@DS8SoundSystem@GAME@@UAE_NPAVEWindow@2@IHHH@Z"
#define OGD_SYM_DS8_INITIALIZE_CAPTURE          "?InitializeCapture@DS8SoundSystem@GAME@@UAE_NI@Z"
#define OGD_SYM_DS8_CREATE_STREAM_NAMED         "?CreateStream@DS8SoundSystem@GAME@@UAEPAVSoundStream@2@ABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@_N@Z"
#define OGD_SYM_DS8_CREATE_STREAM               "?CreateStream@DS8SoundSystem@GAME@@UAEPAVSoundStream@2@XZ"

#endif /* OGD_GUEST_LAYOUT_H */
