cmake_minimum_required(VERSION 3.24)

project(ravel-shell
    VERSION 0.1.0
    DESCRIPTION "Ravel — Composed for Linux (Qt Quick / QML Wayland shell)"
    LANGUAGES C CXX
)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(GNUInstallDirs)

option(RAVEL_BUILD_TESTS
    "Build Ravel shell unit test executables"
    ON)

option(RAVEL_EMBED_DEV_QT_PATHS
    "Embed build-time Qt plugin and QML import fallback paths when runtime env vars are unset (for direct runs outside nix develop)"
    ON)

function(ravel_collect_existing_colon_paths out_var)
    set(_seen "")
    foreach(_raw IN LISTS ARGN)
        if(_raw STREQUAL "")
            continue()
        endif()
        string(REPLACE ":" ";" _entries "${_raw}")
        foreach(_dir IN LISTS _entries)
            if(NOT _dir STREQUAL "" AND IS_DIRECTORY "${_dir}")
                list(FIND _seen "${_dir}" _idx)
                if(_idx EQUAL -1)
                    list(APPEND _seen "${_dir}")
                endif()
            endif()
        endforeach()
    endforeach()
    string(JOIN ":" _joined ${_seen})
    set(${out_var} "${_joined}" PARENT_SCOPE)
endfunction()

set(RAVEL_DEV_QML_IMPORT_PATH "")
set(RAVEL_DEV_QT_PLUGIN_PATH "")
if(RAVEL_EMBED_DEV_QT_PATHS)
    ravel_collect_existing_colon_paths(RAVEL_DEV_QML_IMPORT_PATH
        "$ENV{QML_IMPORT_PATH}"
        "$ENV{QML2_IMPORT_PATH}"
    )
    ravel_collect_existing_colon_paths(RAVEL_DEV_QT_PLUGIN_PATH
        "$ENV{QT_PLUGIN_PATH}"
    )
endif()

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")

find_package(Qt6 6.8 REQUIRED COMPONENTS Core Gui Widgets Qml Quick QuickControls2 ShaderTools Sql Svg)
find_package(Qt6 QUIET COMPONENTS DBus WaylandClient)
find_package(PkgConfig QUIET)
find_package(Vulkan QUIET)

# RAV-57: config.toml is read with toml++ (TOML 1.0, the same language as Rust's `toml` crate that
# raveld and the CLI use). Header-only: only src/config/TomlReader.cpp includes it, with
# TOML_HEADER_ONLY=1, so nothing is linked and no extra library ships. Nix provides it
# (pkgs.tomlplusplus); distros package it as tomlplusplus / toml++.
find_path(RAVEL_TOMLPP_INCLUDE_DIR toml++/toml.hpp REQUIRED)
include_directories(SYSTEM "${RAVEL_TOMLPP_INCLUDE_DIR}")

# RAV-130: AES-256-GCM for the agents' saved logins (src/model/AgentSessionFile.cpp). The engine
# already links the same libcrypto, so no extra library ships. SSL (from the same package) is for the https
# pages of --verify-autofill (RAV-316).
find_package(OpenSSL 3.0 REQUIRED COMPONENTS Crypto SSL)

set(RAVEL_HAS_WAYLAND_DMABUF FALSE)
set(RAVEL_HAS_EGL_DMABUF FALSE)
set(RAVEL_HAS_WAYLAND_CLIENT FALSE)
set(RAVEL_HAS_EXT_BACKGROUND_EFFECT FALSE)
set(RAVEL_WAYLAND_PROTOCOL_SOURCES "")
set(RAVEL_WAYLAND_LINK_LIBS "")
set(RAVEL_EGL_LINK_LIBS "")

if(PkgConfig_FOUND)
    pkg_check_modules(WAYLAND_CLIENT QUIET IMPORTED_TARGET wayland-client)
    pkg_check_modules(WAYLAND_PROTOCOLS QUIET wayland-protocols)
    pkg_check_modules(WAYLAND_SCANNER QUIET wayland-scanner)
    pkg_check_modules(LIBDRM QUIET IMPORTED_TARGET libdrm)
    pkg_check_modules(EGL QUIET IMPORTED_TARGET egl)
    pkg_check_modules(OPENGL QUIET IMPORTED_TARGET gl)

    if(EGL_FOUND AND OPENGL_FOUND AND LIBDRM_FOUND)
        set(RAVEL_HAS_EGL_DMABUF TRUE)
        list(APPEND RAVEL_EGL_LINK_LIBS
            PkgConfig::EGL
            PkgConfig::OPENGL
            PkgConfig::LIBDRM
        )
        message(STATUS "Ravel: zero-copy EGL dma-buf Qt Quick texture import enabled")
    endif()

    if(WAYLAND_CLIENT_FOUND)
        set(RAVEL_HAS_WAYLAND_CLIENT TRUE)
    endif()

    if(Qt6_VERSION VERSION_GREATER_EQUAL 6.10
       AND WAYLAND_CLIENT_FOUND AND WAYLAND_PROTOCOLS_FOUND AND WAYLAND_SCANNER_FOUND AND LIBDRM_FOUND AND Vulkan_FOUND)
        pkg_get_variable(WAYLAND_PROTOCOLS_DATADIR wayland-protocols pkgdatadir)
        pkg_get_variable(WAYLAND_SCANNER_EXECUTABLE wayland-scanner wayland_scanner)

        set(_dmabuf_xml "${WAYLAND_PROTOCOLS_DATADIR}/stable/linux-dmabuf/linux-dmabuf-v1.xml")
        if(NOT EXISTS "${_dmabuf_xml}")
            set(_dmabuf_xml "${WAYLAND_PROTOCOLS_DATADIR}/unstable/linux-dmabuf/linux-dmabuf-unstable-v1.xml")
        endif()
        set(_viewporter_xml "${WAYLAND_PROTOCOLS_DATADIR}/stable/viewporter/viewporter.xml")
        set(_bg_effect_xml "${WAYLAND_PROTOCOLS_DATADIR}/staging/ext-background-effect/ext-background-effect-v1.xml")

        if(EXISTS "${_dmabuf_xml}" AND EXISTS "${_viewporter_xml}" AND EXISTS "${WAYLAND_SCANNER_EXECUTABLE}")
            set(_protocol_dir "${CMAKE_CURRENT_BINARY_DIR}/wayland-protocols")
            file(MAKE_DIRECTORY "${_protocol_dir}")

            set(_dmabuf_header "${_protocol_dir}/linux-dmabuf-v1-client-protocol.h")
            set(_dmabuf_code "${_protocol_dir}/linux-dmabuf-v1-protocol.c")
            add_custom_command(
                OUTPUT "${_dmabuf_header}"
                COMMAND "${WAYLAND_SCANNER_EXECUTABLE}" client-header "${_dmabuf_xml}" "${_dmabuf_header}"
                DEPENDS "${_dmabuf_xml}"
                VERBATIM
            )
            add_custom_command(
                OUTPUT "${_dmabuf_code}"
                COMMAND "${WAYLAND_SCANNER_EXECUTABLE}" private-code "${_dmabuf_xml}" "${_dmabuf_code}"
                DEPENDS "${_dmabuf_xml}"
                VERBATIM
            )

            set(_viewporter_header "${_protocol_dir}/viewporter-client-protocol.h")
            set(_viewporter_code "${_protocol_dir}/viewporter-protocol.c")
            add_custom_command(
                OUTPUT "${_viewporter_header}"
                COMMAND "${WAYLAND_SCANNER_EXECUTABLE}" client-header "${_viewporter_xml}" "${_viewporter_header}"
                DEPENDS "${_viewporter_xml}"
                VERBATIM
            )
            add_custom_command(
                OUTPUT "${_viewporter_code}"
                COMMAND "${WAYLAND_SCANNER_EXECUTABLE}" private-code "${_viewporter_xml}" "${_viewporter_code}"
                DEPENDS "${_viewporter_xml}"
                VERBATIM
            )

            set(_protocol_sources
                "${_dmabuf_header}"
                "${_dmabuf_code}"
                "${_viewporter_header}"
                "${_viewporter_code}"
            )

            if(EXISTS "${_bg_effect_xml}")
                set(_bg_effect_header "${_protocol_dir}/ext-background-effect-v1-client-protocol.h")
                set(_bg_effect_code "${_protocol_dir}/ext-background-effect-v1-protocol.c")
                add_custom_command(
                    OUTPUT "${_bg_effect_header}"
                    COMMAND "${WAYLAND_SCANNER_EXECUTABLE}" client-header "${_bg_effect_xml}" "${_bg_effect_header}"
                    DEPENDS "${_bg_effect_xml}"
                    VERBATIM
                )
                add_custom_command(
                    OUTPUT "${_bg_effect_code}"
                    COMMAND "${WAYLAND_SCANNER_EXECUTABLE}" private-code "${_bg_effect_xml}" "${_bg_effect_code}"
                    DEPENDS "${_bg_effect_xml}"
                    VERBATIM
                )
                list(APPEND _protocol_sources "${_bg_effect_header}" "${_bg_effect_code}")
                set(RAVEL_HAS_EXT_BACKGROUND_EFFECT TRUE)
                message(STATUS "Ravel: ext-background-effect-v1 Wayland blur protocol enabled")
            endif()

            add_library(ravel-wayland-protocols STATIC ${_protocol_sources})
            target_include_directories(ravel-wayland-protocols PUBLIC "${_protocol_dir}")
            target_link_libraries(ravel-wayland-protocols PUBLIC PkgConfig::WAYLAND_CLIENT)

            set(RAVEL_HAS_WAYLAND_DMABUF TRUE)
            list(APPEND RAVEL_WAYLAND_LINK_LIBS
                ravel-wayland-protocols
                PkgConfig::WAYLAND_CLIENT
                PkgConfig::LIBDRM
                Vulkan::Vulkan
            )
            message(STATUS "Ravel: zero-copy Wayland dma-buf presentation enabled")
        endif()
    elseif(WAYLAND_CLIENT_FOUND)
        list(APPEND RAVEL_WAYLAND_LINK_LIBS PkgConfig::WAYLAND_CLIENT)
    endif()
endif()

if(NOT RAVEL_HAS_WAYLAND_DMABUF)
    message(STATUS "Ravel: building without Wayland dma-buf subsurface (using QSGTexture fallback)")
endif()

qt_standard_project_setup(REQUIRES 6.8)

include(RavelLadybird)

qt_add_library(ravel-shaders STATIC)
qt6_add_shaders(ravel-shaders "ravel_shaders"
    BATCHABLE
    PREFIX "/ravel"
    GLSL "300es,150,120"
    FILES
        shaders/rounded_webview.vert
        shaders/rounded_webview.frag
)
qt6_add_shaders(ravel-shaders "ravel_effect_shaders"
    PREFIX "/ravel"
    GLSL "100es,300es,150,120"
    FILES
        shaders/fade_right.frag
        shaders/frosted_backdrop.frag
        shaders/frosted_blur_pass.frag
        shaders/soft_shadow.frag
        shaders/spaceviewport.frag
        shaders/start_page_wash.frag
        shaders/tile.frag
)
# RAV-201: the welcome ribbon. No GLSL ES 1.00: it can't smooth its own edges there.
qt6_add_shaders(ravel-shaders "ravel_ribbon_shaders"
    PREFIX "/ravel"
    GLSL "300es,150,120"
    FILES
        shaders/ribbon_band.vert
        shaders/ribbon_band.frag
        shaders/ribbon_heights.vert
        shaders/ribbon_heights.frag
        shaders/ribbon_shadow.vert
        shaders/ribbon_shadow.frag
)
target_link_libraries(ravel-shaders PRIVATE Qt6::Core Qt6::Gui Qt6::Quick)

set_source_files_properties(qml/Theme.qml
    PROPERTIES
        QT_QML_SINGLETON_TYPE TRUE
        QT_RESOURCE_ALIAS Theme.qml
)

set_source_files_properties(qml/Motion.qml
    PROPERTIES
        QT_QML_SINGLETON_TYPE TRUE
        QT_RESOURCE_ALIAS Motion.qml
)

set_source_files_properties(qml/RavelToolTipStyle.qml
    PROPERTIES
        QT_QML_SINGLETON_TYPE TRUE
        QT_RESOURCE_ALIAS RavelToolTipStyle.qml
)

set_source_files_properties(qml/icons/IconSet.qml
    PROPERTIES
        QT_QML_SINGLETON_TYPE TRUE
        QT_RESOURCE_ALIAS IconSet.qml
)

set_source_files_properties(qml/Main.qml
    PROPERTIES
        QT_RESOURCE_ALIAS Main.qml
)

set_source_files_properties(qml/CoreShortcuts.qml
    PROPERTIES
        QT_RESOURCE_ALIAS CoreShortcuts.qml
)

foreach(_comp
    ActiveRowPill.qml
    AnimatedCloseIcon.qml
    AnimatedCopyIcon.qml
    AnimatedDownloadIcon.qml
    AnimatedDropArrow.qml
    AnimatedFolderIcon.qml
    AnimatedGearIcon.qml
    AnimatedMediaPlayIcon.qml
    AnimatedNavArrow.qml
    AnimatedPlusIcon.qml
    AnimatedReloadIcon.qml
    AnimatedSidebarIcon.qml
    AnimatedSoundIcon.qml
    AnimatedSparkleIcon.qml
    AnimatedThemeIcon.qml
    AppIconPicker.qml
    ArchiveDrawer.qml
    AutofillPopup.qml
    BottomStrip.qml
    CardRowHighlight.qml
    ChromeHost.qml
    CommandPalette.qml
    DraftTabRow.qml
    DragGhost.qml
    DropSlot.qml
    EssentialTile.qml
    EssentialsGrid.qml
    FadeText.qml
    FindBar.qml
    FolderTile.qml
    FolderTileGrid.qml
    FrostedBackdrop.qml
    FullscreenToast.qml
    GlassBackground.qml
    GlassHighlight.qml
    GlassPopup.qml
    HeldClick.qml
    HoverCardAction.qml
    HoverCardSplitLine.qml
    HexColorField.qml
    HistoryPopover.qml
    IconButton.qml
    InfoTip.qml
    LoadingLine.qml
    MicroFolderGlyph.qml
    MicroSplitGlyph.qml
    MediaFunnelShape.qml
    MediaSpaceChip.qml
    MediaStackCard.qml
    MiniMediaPlayer.qml
    MiniRavelButton.qml
    MiniRavelList.qml
    MiniRavels.qml
    NewTabRow.qml
    Ribbon.qml
    Welcome.qml
    WelcomeButton.qml
    WelcomeEnding.qml
    WelcomeOption.qml
    WelcomeRow.qml
    PageProblemCard.qml
    PageDropZone.qml
    PageQuestions.qml
    PagerTabRow.qml
    PaletteResultRow.qml
    PeekContextMenu.qml
    PeekWindow.qml
    PermissionPromptBar.qml
    PipWindow.qml
    PopoverCard.qml
    PopoverMenuRow.qml
    PressSpring.qml
    PopoutGeometry.js
    PopoutTile.qml
    RavelToolTip.qml
    RavelToolTipHost.qml
    ReaderOverlay.qml
    ReaderPalette.js
    ReaderToolbar.qml
    SectionDivider.qml
    SelectPopup.qml
    SettingsAbout.qml
    SettingsAppearance.qml
    SettingsAutomation.qml
    SettingsBoosts.qml
    SettingsBanner.qml
    SettingsCard.qml
    SettingsDomainChips.qml
    SettingsDropdown.qml
    SettingsFallback.qml
    SettingsGeneral.qml
    SettingsHeader.qml
    SettingsHitHighlight.qml
    SettingsImport.qml
    SettingsKeyCaps.qml
    SettingsLicenses.qml
    SettingsMedia.qml
    SettingsPage.qml
    SettingsPasswords.qml
    SettingsPerformance.qml
    SettingsPrivacy.qml
    SettingsRail.qml
    SettingsRow.qml
    SettingsRows.qml
    SettingsSpaceRows.qml
    SettingsGeneralRows.qml
    SettingsTabsRows.qml
    SettingsAppearanceRows.qml
    SettingsMediaRows.qml
    SettingsPrivacyRows.qml
    SettingsFallbackRows.qml
    SettingsPasswordsRows.qml
    SettingsShortcutsRows.qml
    SettingsBoostsRows.qml
    SettingsPerformanceRows.qml
    SettingsAutomationRows.qml
    SettingsRules.qml
    SettingsSaveStatus.qml
    SettingsResetFooter.qml
    SettingsSearchResults.qml
    SettingsSegmented.qml
    SettingsIndex.js
    SettingsShortcutCatalog.js
    SleepMenu.js
    SettingsShortcuts.qml
    SettingsSlider.qml
    SettingsSwatches.qml
    SettingsTabs.qml
    SettingsToggle.qml
    Sidebar.qml
    SidebarList.qml
    SidebarTray.qml
    SiteControlPopover.qml
    SiteControlRow.qml
    SoftShadow.qml
    SpaceMoveConfirmCard.qml
    SpaceOrganizerColumn.qml
    SpacePagerPage.qml
    SpaceStrip.qml
    SpaceSwitcher.qml
    SpaceTintHeader.qml
    SplitTabRow.qml
    SplitPageHandles.qml
    SplitReorder.js
    SplitWords.js
    StackPopover.qml
    StartPage.qml
    StartPageWash.qml
    StartSuggestions.js
    TabGroupSection.qml
    TabHoverPopover.qml
    TabRow.qml
    TileFavicon.qml
    TileReflow.js
    SplitTileMap.qml
    TileStackFavicons.qml
    TileSurface.qml
    ToastBanner.qml
    ToastSpring.qml
    TopUtilityRow.qml
    TravelGhost.qml
    ZoomIndicator.qml
    UrlPill.qml
    VimHintOverlay.qml
    WebCanvasFrame.qml
    WindowControls.qml
    WonderIcon.qml
    ZeroChromeCommandBar.qml
)
    set_source_files_properties("qml/components/${_comp}"
        PROPERTIES
            QT_RESOURCE_ALIAS "components/${_comp}"
    )
endforeach()

foreach(_license_txt ladybird.txt qt.txt inter.txt lucide.txt tomlplusplus.txt easylist.txt)
    set_source_files_properties("qml/licenses/${_license_txt}"
        PROPERTIES
            QT_RESOURCE_ALIAS "licenses/${_license_txt}"
    )
endforeach()

set_source_files_properties(qml/icons/settings-tab.svg
    PROPERTIES
        QT_RESOURCE_ALIAS icons/settings-tab.svg
)

set_source_files_properties(qml/icons/ravel.svg
    PROPERTIES
        QT_RESOURCE_ALIAS icons/ravel.svg
)

set_source_files_properties(qml/icons/ravel-64.png
    PROPERTIES
        QT_RESOURCE_ALIAS icons/ravel-64.png
)

set_source_files_properties(qml/icons/ravel-256.png
    PROPERTIES
        QT_RESOURCE_ALIAS icons/ravel-256.png
)

foreach(_variant_png
    ravel-vapor-64.png
    ravel-vapor-256.png
    ravel-slate-64.png
    ravel-slate-256.png
    ravel-indigo-64.png
    ravel-indigo-256.png
)
    set_source_files_properties("qml/icons/variants/${_variant_png}"
        PROPERTIES
            QT_RESOURCE_ALIAS "icons/variants/${_variant_png}"
    )
endforeach()

set_source_files_properties(qml/icons/wonder/WonderPaths.js
    PROPERTIES
        QT_RESOURCE_ALIAS icons/wonder/WonderPaths.js
)

# RAV-77: extracted built-in --verify-* / --smoke-test harness sources (kept in one block
# to avoid merge friction with feature branches editing QML or src/motion/).
set(RAVEL_VERIFY_SOURCES
    src/verify/LoopbackVerifyHttpServer.h
    src/verify/RowHighlightCheck.h
    src/verify/LoopbackVerifyHttpServer.cpp
    src/verify/VerifyAgentBridge.cpp
    src/verify/VerifyAuthRead.cpp
    src/verify/VerifyAgentLogins.cpp
    src/verify/FakeSecretService.h
    src/verify/FakeSecretService.cpp
    src/verify/VerifyAutofill.cpp
    src/verify/VerifyClipboard.cpp
    src/verify/VerifyContext.h
    src/verify/VerifyContext.cpp
    src/verify/VerifyContextActions.cpp
    src/verify/VerifyEssentials.cpp
    src/verify/VerifyGates.h
    src/verify/VerifyGlass.cpp
    src/verify/VerifyIcons.cpp
    src/verify/VerifyImport.cpp
    src/verify/VerifyLifecycle.cpp
    src/verify/VerifyLinkRouting.cpp
    src/verify/VerifyPalette.cpp
    src/verify/VerifyPeek.cpp
    src/verify/MiniRavelFixture.h
    src/verify/VerifyMiniRavelMove.cpp
    src/verify/VerifyMiniRavels.cpp
    src/verify/VerifyPopouts.cpp
    src/verify/VerifyPrivateSession.cpp
    src/verify/VerifyScreenShare.cpp
    src/verify/VerifyReader.cpp
    src/verify/VerifyRenderCheck.cpp
    src/verify/VerifyRicingOnboarding.cpp
    src/verify/VerifyMiniRavelStart.cpp
    src/verify/VerifySessionCookies.cpp
    src/verify/VerifySettings.cpp
    src/verify/VerifySmoke.cpp
    src/verify/VerifySpaceOrganizer.cpp
    src/verify/VerifyTabDrag.cpp
    src/verify/VerifySplitView.cpp
    src/verify/VerifyThemeSync.cpp
    src/verify/VerifyTileFolders.cpp
    src/verify/VerifyWelcome.cpp
    src/verify/VerifyZoom.cpp
    src/verify/ReadmeShots.h
    src/verify/ReadmeShots.cpp
)

# RAV-77: TabManager partial implementation files (shared by ravel-shell and test targets).
set(RAVEL_TABMANAGER_SOURCES
    src/model/SplitLayout.h
    src/model/SplitLayout.cpp
    src/model/TabManager.cpp
    src/model/TabManagerAgent.cpp
    src/model/TabManagerClose.cpp
    src/model/TabManagerFolders.cpp
    src/model/TabManagerImport.cpp
    src/model/TabManagerInternal.h
    src/model/TabManagerReader.cpp
    src/model/TabManagerSession.cpp
    src/model/TabManagerSettings.cpp
    src/model/TabManagerMiniRavel.cpp
    src/model/TabManagerMiniRavelList.cpp
    src/model/TabManagerSleep.cpp
    src/model/TabManagerSpaces.cpp
    src/model/TabManagerSplit.cpp
    src/model/TabManagerStacks.cpp
    src/model/TabManagerStartPage.cpp
    src/model/TabManagerToday.cpp
    src/model/TabManagerWebView.cpp
)

# RAV-221: RavelWebViewItem and its partial implementation files (shared by ravel-shell and test targets).
set(RAVEL_WEBVIEWITEM_SOURCES
    src/engine/RavelWebViewItem.h
    src/engine/RavelPageView.h
    src/engine/RavelWebViewItem.cpp
    src/engine/RavelWebViewItemAutofill.cpp
    src/engine/RavelWebViewItemClose.cpp
    src/engine/RavelWebViewItemContextMenu.cpp
    src/engine/RavelWebViewItemDialogs.cpp
    src/engine/RavelWebViewItemFindZoom.cpp
    src/engine/RavelWebViewItemInput.cpp
    src/engine/RavelWebViewItemInternal.h
    src/engine/RavelWebViewItemLinks.cpp
    src/engine/RavelWebViewItemNavigation.cpp
    src/engine/RavelWebViewItemPage.cpp
    src/engine/RavelWebViewItemPresentation.cpp
    src/engine/RavelWebViewItemProblems.cpp
    src/engine/RavelWebViewItemScripts.cpp
    src/engine/RavelWebViewItemSleep.cpp
    src/engine/RavelWebViewItemViewport.cpp
)

# RAV-254: RavelConfig and its partial implementation files (shared by ravel-shell and test targets).
set(RAVEL_CONFIG_SOURCES
    src/config/RavelConfig.h
    src/config/RavelConfig.cpp
    src/config/RavelConfigAddressBar.cpp
    src/config/RavelConfigAppearance.cpp
    src/config/RavelConfigAutomation.cpp
    src/config/RavelConfigBrowsing.cpp
    src/config/RavelConfigGeneral.cpp
    src/config/RavelConfigInternal.h
    src/config/RavelConfigLoad.cpp
    src/config/RavelConfigRead.cpp
    src/config/RavelConfigReset.cpp
    src/config/RavelConfigSave.cpp
    src/config/RavelConfigSites.cpp
    src/config/RavelConfigSleep.cpp
    src/config/RavelConfigTabs.cpp
)

qt_add_executable(ravel-shell
    src/main.cpp
    ${RAVEL_VERIFY_SOURCES}
    src/automation/AgentBridgeService.h
    src/automation/AgentBridgeService.cpp
    src/automation/AuthReadPolicy.h
    src/automation/AuthReadPolicy.cpp
    src/automation/UploadPolicy.h
    src/automation/UploadPolicy.cpp
    src/automation/AuthReadService.h
    src/automation/AuthReadService.cpp
    src/automation/AutomationServer.h
    src/automation/AutomationServer.cpp
    src/engine/BackingStoreRelease.h
    src/engine/ContentBlockerBridge.h
    src/engine/ContentBlockerBridge.cpp
    src/engine/DisplayMetadata.h
    src/engine/DmaBufTextureImporter.h
    src/engine/DmaBufTextureImporter.cpp
    src/engine/EmbeddedMetadata.h
    src/engine/EmbeddedMetadata.cpp
    src/engine/EventLoopManagerQt.h
    src/engine/EventLoopManagerQt.cpp
    src/engine/FaviconPalette.h
    src/engine/FaviconPalette.cpp
    src/engine/GlassBridge.h
    src/engine/GlassBridge.cpp
    src/engine/HeadlessRunner.h
    src/engine/HeadlessRunner.cpp
    src/engine/HoverOverlayRenderer.h
    src/engine/HoverOverlayRenderer.cpp
    src/engine/PageExtractScripts.h
    src/engine/PrivateSessionKeeper.h
    src/engine/PrivateSessionKeeper.cpp
    src/engine/RavelWebApplication.h
    src/engine/HelperLauncherDir.cpp
    src/engine/RavelWebApplication.cpp
    src/engine/RoundedWebViewNode.h
    src/engine/RoundedWebViewNode.cpp
    src/engine/StringUtils.h
    src/engine/ViewportResizeCoalescer.h
    src/engine/WaylandGpu.h
    src/engine/WaylandGpu.cpp
    src/engine/WaylandPageSurface.h
    src/engine/WaylandPageSurface.cpp
    src/engine/WheelInput.h
    src/engine/WheelInput.cpp
    src/ipc/ShellHandoff.h
    src/ipc/ShellHandoff.cpp
    src/ipc/StuckRavelNotice.h
    src/ipc/StuckRavelNotice.cpp
    src/motion/FixedStepAnimationDriver.h
    src/motion/FixedStepAnimationDriver.cpp
    src/motion/MotionHarness.h
    src/motion/MotionHarness.cpp
)

qt_add_qml_module(ravel-shell
    URI Ravel.Shell
    VERSION 1.0
    SOURCES
        src/actions/ContextActionParser.h
        src/actions/ContextActionParser.cpp
        src/actions/ContextActionsManager.h
        src/actions/ContextActionsManager.cpp
        src/boosts/BoostsManager.h
        src/boosts/BoostsManager.cpp
        src/config/AppIconManager.h
        src/config/AppIconManager.cpp
        src/config/AppIconOverride.h
        src/config/AppIconOverride.cpp
        src/config/BrowserDiscovery.h
        src/config/BrowserDiscovery.cpp
        src/config/ChromeResolver.h
        src/config/ChromeResolver.cpp
        src/config/ConfigTomlEditor.h
        src/config/ConfigTomlEditor.cpp
        src/config/FallbackLauncher.h
        src/config/FallbackLauncher.cpp
        src/config/OnboardingManager.h
        src/config/OnboardingManager.cpp
        ${RAVEL_CONFIG_SOURCES}
        src/config/SafeFileRead.h
        src/config/SafeFileRead.cpp
        src/config/SystemThemeBridge.h
        src/config/SystemThemeBridge.cpp
        src/config/TomlLite.h
        src/config/TomlReader.h
        src/config/TomlReader.cpp
        src/config/UpdateWatcher.h
        src/config/UpdateWatcher.cpp
        src/config/UiFont.h
        src/config/UiFont.cpp
        src/config/BuildInfo.h
        src/config/BuildInfo.cpp
        src/credentials/CredentialBackends.h
        src/credentials/CredentialBackends.cpp
        src/credentials/CredentialManager.h
        src/credentials/CredentialManager.cpp
        src/credentials/CredentialMatcher.h
        src/credentials/CredentialMatcher.cpp
        src/credentials/CredentialTypes.h
        src/credentials/SecretServiceClient.h
        src/credentials/SecretServiceClient.cpp
        src/engine/CrashDiagnostics.h
        src/engine/CrashDiagnostics.cpp
        src/engine/CrashLogStore.h
        src/engine/CrashLogStore.cpp
        ${RAVEL_WEBVIEWITEM_SOURCES}
        src/model/DownloadGate.h
        src/model/DownloadGate.cpp
        src/model/DownloadGuard.h
        src/model/DownloadGuard.cpp
        src/engine/WindowPointerTracker.h
        src/engine/WindowPointerTracker.cpp
        src/importer/BookmarkParsers.h
        src/importer/BookmarkParsers.cpp
        src/importer/BrowserImportService.h
        src/importer/BrowserImportService.cpp
        src/importer/BrowserProfileDiscovery.h
        src/importer/BrowserProfileDiscovery.cpp
        src/importer/ImportPlanner.h
        src/importer/ImportPlanner.cpp
        src/importer/ImportSafety.h
        src/importer/ImportSafety.cpp
        src/importer/ImportTypes.h
        src/importer/ProfileSnapshot.h
        src/importer/ProfileSnapshot.cpp
        src/lifecycle/CgroupFreezer.h
        src/lifecycle/CgroupFreezer.cpp
        src/lifecycle/DiscardBlockers.h
        src/lifecycle/DiscardSnapshot.h
        src/lifecycle/DiscardSnapshot.cpp
        src/lifecycle/DiscardBridge.h
        src/lifecycle/DiscardBridge.cpp
        src/lifecycle/SleepUiVerify.h
        src/lifecycle/SleepUiVerify.cpp
        src/media/MediaSpacesVerify.cpp
        src/lifecycle/SmartResumeVerify.h
        src/lifecycle/SmartResumeVerify.cpp
        src/engine/PageProblemVerify.h
        src/engine/PageProblemVerify.cpp
        src/engine/SelectDropdownVerify.h
        src/engine/SelectDropdownVerify.cpp
        src/engine/ContentBlockerVerify.h
        src/engine/ContentBlockerVerify.cpp
        src/engine/DownloadFloodVerify.h
        src/engine/DownloadFloodVerify.cpp
        src/engine/AddressRetryVerify.h
        src/engine/AddressRetryVerify.cpp
        src/engine/LoginFrameVerify.h
        src/engine/LoginFrameVerify.cpp
        src/engine/FailedHostLookups.h
        src/engine/FailedHostLookups.cpp
        src/engine/BeforeUnloadVerify.h
        src/engine/BeforeUnloadVerify.cpp
        src/lifecycle/SleepPolicy.h
        src/lifecycle/SleepPolicy.cpp
        src/lifecycle/PsiMemoryMonitor.h
        src/lifecycle/PsiMemoryMonitor.cpp
        src/lifecycle/TabLifecycleManager.h
        src/lifecycle/TabLifecycleManager.cpp
        src/lifecycle/TabMemorySampler.h
        src/lifecycle/TabMemorySampler.cpp
        src/media/HyprlandPipPlacement.h
        src/media/HyprlandPipPlacement.cpp
        src/media/MediaController.h
        src/media/MediaController.cpp
        src/media/MprisService.h
        src/media/MprisService.cpp
        src/media/PipGeometryStore.h
        src/media/PipGeometryStore.cpp
        src/model/DownloadsManager.h
        src/model/DownloadsManager.cpp
        src/model/EssentialsModel.h
        src/model/EssentialsModel.cpp
        src/model/HistoryStore.h
        src/model/HistoryStore.cpp
        src/model/PeekGeometryStore.h
        src/model/PeekGeometryStore.cpp
        src/model/WindowSight.h
        src/model/WindowSight.cpp
        src/model/SessionCookiesStore.h
        src/model/AgentSessionFile.h
        src/model/AgentSessionFile.cpp
        src/model/AgentSessionStore.h
        src/model/AgentSessionStore.cpp
        src/model/SessionCookiesStore.cpp
        src/model/SessionStore.h
        src/model/SessionStore.cpp
        src/model/OpenFileLimit.h
        src/model/OpenFileLimit.cpp
        src/model/SidebarListModel.h
        src/model/SidebarListModel.cpp
        src/model/SitePrefsStore.h
        src/model/SitePrefsStore.cpp
        src/model/StartPageController.h
        src/model/StartPageController.cpp
        src/model/StartPageVerify.h
        src/model/StartPageVerify.cpp
        src/engine/StartPageWashItem.h
        src/engine/StartPageWashItem.cpp
        src/model/TabManager.h
        ${RAVEL_TABMANAGER_SOURCES}
        src/model/WorkspacesModel.h
        src/model/WorkspacesModel.cpp
        src/palette/LauncherDiscovery.h
        src/palette/LauncherDiscovery.cpp
        src/palette/PaletteProvider.h
        src/palette/PaletteProvider.cpp
        src/palette/PaletteServer.h
        src/palette/PaletteServer.cpp
        src/palette/LauncherHookup.h
        src/palette/LauncherHookup.cpp
        src/reader/ReaderArticleModel.h
        src/reader/ReaderArticleModel.cpp
        src/reader/ReaderExtractor.h
        src/reader/ReaderExtractor.cpp
        src/reader/ReaderText.h
        src/reader/ReaderText.cpp
        src/ribbon/RibbonItem.h
        src/ribbon/RibbonItem.cpp
        src/ribbon/RibbonLayer.h
        src/ribbon/RibbonLayer.cpp
        src/ribbon/RibbonMesh.h
        src/ribbon/RibbonMesh.cpp
        src/ribbon/RibbonMotion.h
        src/ribbon/RibbonMotion.cpp
        src/ribbon/RibbonLook.h
        src/ribbon/RibbonLook.cpp
        src/ribbon/RibbonTrack.h
        src/ribbon/RibbonTrack.cpp
        src/rules/RuleApprovals.h
        src/rules/RuleApprovals.cpp
        src/rules/RulesFile.h
        src/rules/RulesFile.cpp
        src/rules/RulesManager.h
        src/rules/RulesManager.cpp
        src/vim/VimHintController.h
        src/vim/VimHintController.cpp
    QML_FILES
        qml/Theme.qml
        qml/Motion.qml
        qml/RavelToolTipStyle.qml
        qml/icons/IconSet.qml
        qml/CoreShortcuts.qml
        qml/Main.qml
        qml/components/ActiveRowPill.qml
        qml/components/AnimatedCloseIcon.qml
        qml/components/AnimatedCopyIcon.qml
        qml/components/AnimatedDownloadIcon.qml
        qml/components/AnimatedDropArrow.qml
        qml/components/AnimatedFolderIcon.qml
        qml/components/AnimatedGearIcon.qml
        qml/components/AnimatedMediaPlayIcon.qml
        qml/components/AnimatedNavArrow.qml
        qml/components/AnimatedPlusIcon.qml
        qml/components/AnimatedReloadIcon.qml
        qml/components/AnimatedSidebarIcon.qml
        qml/components/AnimatedSoundIcon.qml
        qml/components/AnimatedSparkleIcon.qml
        qml/components/AnimatedThemeIcon.qml
        qml/components/AppIconPicker.qml
        qml/components/ArchiveDrawer.qml
        qml/components/AutofillPopup.qml
        qml/components/BottomStrip.qml
        qml/components/CardRowHighlight.qml
        qml/components/ChromeHost.qml
        qml/components/CommandPalette.qml
        qml/components/DraftTabRow.qml
        qml/components/DragGhost.qml
        qml/components/DropSlot.qml
        qml/components/EssentialTile.qml
        qml/components/EssentialsGrid.qml
        qml/components/FadeText.qml
        qml/components/FindBar.qml
        qml/components/FolderTile.qml
        qml/components/FolderTileGrid.qml
        qml/components/FrostedBackdrop.qml
        qml/components/FullscreenToast.qml
        qml/components/GlassBackground.qml
        qml/components/GlassHighlight.qml
        qml/components/GlassPopup.qml
        qml/components/HeldClick.qml
        qml/components/HoverCardAction.qml
        qml/components/HoverCardSplitLine.qml
        qml/components/HexColorField.qml
        qml/components/HistoryPopover.qml
        qml/components/IconButton.qml
        qml/components/InfoTip.qml
        qml/components/LoadingLine.qml
        qml/components/MicroFolderGlyph.qml
        qml/components/MicroSplitGlyph.qml
        qml/components/MediaFunnelShape.qml
        qml/components/MediaSpaceChip.qml
        qml/components/MediaStackCard.qml
        qml/components/MiniMediaPlayer.qml
        qml/components/MiniRavelButton.qml
        qml/components/MiniRavelList.qml
        qml/components/MiniRavels.qml
        qml/components/NewTabRow.qml
        qml/components/Ribbon.qml
        qml/components/Welcome.qml
        qml/components/WelcomeButton.qml
        qml/components/WelcomeEnding.qml
        qml/components/WelcomeOption.qml
        qml/components/WelcomeRow.qml
        qml/components/PaletteResultRow.qml
        qml/components/PeekContextMenu.qml
        qml/components/PeekWindow.qml
        qml/components/PermissionPromptBar.qml
        qml/components/PipWindow.qml
        qml/components/PopoverCard.qml
        qml/components/PopoverMenuRow.qml
        qml/components/PressSpring.qml
        qml/components/PopoutTile.qml
        qml/components/RavelToolTip.qml
        qml/components/RavelToolTipHost.qml
        qml/components/ReaderOverlay.qml
        qml/components/ReaderToolbar.qml
        qml/components/SectionDivider.qml
        qml/components/SelectPopup.qml
        qml/components/SettingsAbout.qml
        qml/components/SettingsAppearance.qml
        qml/components/SettingsAutomation.qml
        qml/components/SettingsBoosts.qml
        qml/components/SettingsBanner.qml
        qml/components/SettingsCard.qml
        qml/components/SettingsDomainChips.qml
        qml/components/SettingsDropdown.qml
        qml/components/SettingsFallback.qml
        qml/components/SettingsGeneral.qml
        qml/components/SettingsHeader.qml
        qml/components/SettingsHitHighlight.qml
        qml/components/SettingsImport.qml
        qml/components/SettingsKeyCaps.qml
        qml/components/SettingsLicenses.qml
        qml/components/SettingsMedia.qml
        qml/components/SettingsPage.qml
        qml/components/SettingsPasswords.qml
        qml/components/SettingsPerformance.qml
        qml/components/SettingsPrivacy.qml
        qml/components/SettingsRail.qml
        qml/components/SettingsRow.qml
        qml/components/SettingsRows.qml
        qml/components/SettingsSpaceRows.qml
        qml/components/SettingsGeneralRows.qml
        qml/components/SettingsTabsRows.qml
        qml/components/SettingsAppearanceRows.qml
        qml/components/SettingsMediaRows.qml
        qml/components/SettingsPrivacyRows.qml
        qml/components/SettingsFallbackRows.qml
        qml/components/SettingsPasswordsRows.qml
        qml/components/SettingsShortcutsRows.qml
        qml/components/SettingsBoostsRows.qml
        qml/components/SettingsPerformanceRows.qml
        qml/components/SettingsAutomationRows.qml
        qml/components/SettingsRules.qml
        qml/components/SettingsSaveStatus.qml
        qml/components/SettingsResetFooter.qml
        qml/components/SettingsSearchResults.qml
        qml/components/SettingsSegmented.qml
        qml/components/SettingsShortcuts.qml
        qml/components/SettingsSlider.qml
        qml/components/SettingsSwatches.qml
        qml/components/SettingsTabs.qml
        qml/components/SettingsToggle.qml
        qml/components/Sidebar.qml
        qml/components/SidebarList.qml
        qml/components/SidebarTray.qml
        qml/components/SiteControlPopover.qml
        qml/components/SiteControlRow.qml
        qml/components/SoftShadow.qml
        qml/components/PageProblemCard.qml
        qml/components/PageDropZone.qml
        qml/components/PageQuestions.qml
        qml/components/PagerTabRow.qml
        qml/components/SpaceMoveConfirmCard.qml
        qml/components/SpaceOrganizerColumn.qml
        qml/components/SpacePagerPage.qml
        qml/components/SpaceStrip.qml
        qml/components/SpaceSwitcher.qml
        qml/components/SpaceTintHeader.qml
        qml/components/SplitTabRow.qml
        qml/components/SplitPageHandles.qml
        qml/components/StackPopover.qml
        qml/components/StartPage.qml
        qml/components/StartPageWash.qml
        qml/components/TabGroupSection.qml
        qml/components/TabHoverPopover.qml
        qml/components/TabRow.qml
        qml/components/TileFavicon.qml
        qml/components/SplitTileMap.qml
        qml/components/TileStackFavicons.qml
        qml/components/TileSurface.qml
        qml/components/ToastBanner.qml
        qml/components/ToastSpring.qml
        qml/components/TopUtilityRow.qml
        qml/components/TravelGhost.qml
        qml/components/ZoomIndicator.qml
        qml/components/UrlPill.qml
        qml/components/VimHintOverlay.qml
        qml/components/WebCanvasFrame.qml
        qml/components/WindowControls.qml
        qml/components/WonderIcon.qml
        qml/components/ZeroChromeCommandBar.qml
    RESOURCES
        qml/icons/settings-tab.svg
        qml/icons/ravel.svg
        qml/icons/ravel-64.png
        qml/icons/ravel-256.png
        qml/icons/variants/ravel-vapor-64.png
        qml/icons/variants/ravel-vapor-256.png
        qml/icons/variants/ravel-slate-64.png
        qml/icons/variants/ravel-slate-256.png
        qml/icons/variants/ravel-indigo-64.png
        qml/icons/variants/ravel-indigo-256.png
        qml/icons/wonder/WonderPaths.js
        qml/components/PopoutGeometry.js
        qml/components/ReaderPalette.js
        qml/components/SettingsShortcutCatalog.js
        qml/components/SettingsIndex.js
        qml/components/SleepMenu.js
        qml/components/StartSuggestions.js
        qml/components/TileReflow.js
        qml/components/SplitReorder.js
        qml/components/SplitWords.js
        qml/licenses/ladybird.txt
        qml/licenses/qt.txt
        qml/licenses/inter.txt
        qml/licenses/lucide.txt
        qml/licenses/tomlplusplus.txt
        qml/licenses/easylist.txt
)

# RAV-195: Inter, the font of Ravel's own text, inside the program so that every install has it
# (src/config/UiFont.cpp, fonts/README.md). Uncompressed: it is then used straight from the program
# file, without unpacking it or holding a second copy in memory.
function(ravel_add_ui_font target)
    set(_faces Regular Medium SemiBold Bold Italic BoldItalic)
    list(TRANSFORM _faces REPLACE "(.+)" "fonts/RavelInter-\\1.ttf")
    qt_add_resources(${target} "ravel_ui_font"
        PREFIX "/ravel/fonts"
        BASE fonts
        OPTIONS --no-compress
        FILES ${_faces}
    )
endfunction()
ravel_add_ui_font(ravel-shell)
install(FILES fonts/Inter-LICENSE.txt DESTINATION "${CMAKE_INSTALL_DATADIR}/ravel/licenses")

# RAV-48 step 5: the commented starter rules.toml ("Create rules.toml" in Settings → Rules).
qt_add_resources(ravel-shell "ravel_rules_starter"
    PREFIX "/ravel/rules"
    BASE src/rules
    FILES
        src/rules/rules-starter.toml
)

target_include_directories(ravel-shell PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/actions"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/automation"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/boosts"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/config"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/credentials"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/engine"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/importer"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/ipc"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/lifecycle"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/media"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/model"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/palette"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/reader"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/ribbon"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/rules"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/verify"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/vim"
    "${CMAKE_CURRENT_BINARY_DIR}/generated"
)

# RAV-51 §7 / RAV-72: About page build facts. Static facts (channel, Ladybird pin, build system)
# are configured here; the source commit timestamp/hash are generated at build time into
# RavelBuildStamp.h (included only by BuildInfo.cpp) so a new commit recompiles one object.
set(RAVEL_CHANNEL "Development" CACHE STRING "Release channel shown in Settings > About (Development, Nightly, Stable)")
set(RAVEL_LADYBIRD_REV "" CACHE STRING "Pinned Ladybird commit shown in Settings > About")
set(RAVEL_LADYBIRD_DATE "" CACHE STRING "Pinned Ladybird commit date shown in Settings > About")
set(RAVEL_BUILD_TIMESTAMP "" CACHE STRING "Optional override for source commit timestamp (Unix epoch seconds)")
set(RAVEL_BUILD_REV "" CACHE STRING "Optional override for source commit short hash")
set(RAVEL_BUILD_VERSION "" CACHE STRING "Optional override for display version string (e.g. 0.1.0-nightly.6)")
if(DEFINED ENV{IN_NIX_SHELL})
    set(_ravel_built_with_default "Nix")
else()
    set(_ravel_built_with_default "CMake")
endif()
set(RAVEL_BUILT_WITH "${_ravel_built_with_default}" CACHE STRING "Build system shown in Settings > About (Nix, CMake, ...)")
set(_ravel_pin_file "${CMAKE_CURRENT_SOURCE_DIR}/../pins/ladybird.json")
set(_ravel_lb_rev "${RAVEL_LADYBIRD_REV}")
set(_ravel_lb_date "${RAVEL_LADYBIRD_DATE}")
if(EXISTS "${_ravel_pin_file}")
    file(READ "${_ravel_pin_file}" _ravel_pin_json)
    if(_ravel_lb_rev STREQUAL "")
        string(JSON _ravel_lb_rev ERROR_VARIABLE _ravel_pin_err GET "${_ravel_pin_json}" rev)
    endif()
    if(_ravel_lb_date STREQUAL "")
        string(JSON _ravel_lb_date ERROR_VARIABLE _ravel_pin_err GET "${_ravel_pin_json}" commit_date)
    endif()
    set(RAVEL_PIN_FILE_FOR_VERIFY "${_ravel_pin_file}")
else()
    set(RAVEL_PIN_FILE_FOR_VERIFY "")
endif()
if(_ravel_lb_rev MATCHES "NOTFOUND")
    set(_ravel_lb_rev "")
endif()
if(_ravel_lb_date MATCHES "NOTFOUND")
    set(_ravel_lb_date "")
endif()

set(_ravel_build_stamp_dir "${CMAKE_CURRENT_BINARY_DIR}/generated")
set(_ravel_build_stamp_header "${_ravel_build_stamp_dir}/RavelBuildStamp.h")
add_custom_command(
    OUTPUT "${_ravel_build_stamp_header}" "${_ravel_build_stamp_dir}/_always_check_build_stamp"
    COMMAND "${CMAKE_COMMAND}"
        "-DOUTPUT=${_ravel_build_stamp_header}"
        "-DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DBASE_VERSION=${PROJECT_VERSION}"
        "-DOVERRIDE_VERSION=${RAVEL_BUILD_VERSION}"
        "-DOVERRIDE_TIMESTAMP=${RAVEL_BUILD_TIMESTAMP}"
        "-DOVERRIDE_REV=${RAVEL_BUILD_REV}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/GenerateBuildStamp.cmake"
    COMMENT "Checking Ravel build stamp"
    VERBATIM
)
add_custom_target(ravel-build-stamp DEPENDS "${_ravel_build_stamp_header}")
add_dependencies(ravel-shell ravel-build-stamp)

set(_ravel_build_info_defs
    "RAVEL_SHELL_VERSION=\"${PROJECT_VERSION}\""
    "RAVEL_CHANNEL=\"${RAVEL_CHANNEL}\""
    "RAVEL_LADYBIRD_REV=\"${_ravel_lb_rev}\""
    "RAVEL_LADYBIRD_DATE=\"${_ravel_lb_date}\""
    "RAVEL_BUILT_WITH=\"${RAVEL_BUILT_WITH}\""
)

target_compile_definitions(ravel-shell PRIVATE
    ${_ravel_build_info_defs}
    "RAVEL_PIN_FILE_FOR_VERIFY=\"${RAVEL_PIN_FILE_FOR_VERIFY}\""
)
if(RAVEL_EMBED_DEV_QT_PATHS)
    if(NOT RAVEL_DEV_QML_IMPORT_PATH STREQUAL "")
        target_compile_definitions(ravel-shell PRIVATE
            "RAVEL_DEFAULT_QML_IMPORT_PATH=\"${RAVEL_DEV_QML_IMPORT_PATH}\""
        )
    endif()
    if(NOT RAVEL_DEV_QT_PLUGIN_PATH STREQUAL "")
        target_compile_definitions(ravel-shell PRIVATE
            "RAVEL_DEFAULT_QT_PLUGIN_PATH=\"${RAVEL_DEV_QT_PLUGIN_PATH}\""
        )
    endif()
endif()

target_compile_options(ravel-shell PRIVATE
    -Wall
    -Wextra
)

target_link_libraries(ravel-shell PRIVATE
    OpenSSL::Crypto
    OpenSSL::SSL
    Qt6::Core
    Qt6::Gui
    Qt6::Widgets
    Qt6::Qml
    Qt6::Quick
    Qt6::QuickControls2
    Qt6::Sql
    Qt6::Svg
    Ravel::Ladybird
    ravel-shaders
    ${RAVEL_WAYLAND_LINK_LIBS}
    ${RAVEL_EGL_LINK_LIBS}
)

if(Qt6DBus_FOUND)
    target_link_libraries(ravel-shell PRIVATE Qt6::DBus)
    target_compile_definitions(ravel-shell PRIVATE RAVEL_HAS_QT_DBUS=1)
endif()

target_compile_definitions(ravel-shell PRIVATE RAVEL_SHELL_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")

if(Qt6WaylandClient_FOUND)
    target_compile_definitions(ravel-shell PRIVATE RAVEL_HAS_QT_WAYLAND=1)
endif()

if(RAVEL_HAS_WAYLAND_CLIENT)
    target_compile_definitions(ravel-shell PRIVATE RAVEL_HAS_WAYLAND_CLIENT=1)
endif()

if(RAVEL_HAS_WAYLAND_DMABUF)
    target_compile_definitions(ravel-shell PRIVATE RAVEL_HAS_WAYLAND_DMABUF=1)
endif()

if(RAVEL_HAS_EGL_DMABUF)
    target_compile_definitions(ravel-shell PRIVATE RAVEL_HAS_EGL_DMABUF=1)
endif()

if(RAVEL_HAS_EXT_BACKGROUND_EFFECT)
    target_compile_definitions(ravel-shell PRIVATE RAVEL_HAS_EXT_BACKGROUND_EFFECT=1)
endif()

set_property(TARGET ravel-shell APPEND PROPERTY INSTALL_RPATH "${_ravel_ladybird_runtime_lib}")
if(RAVEL_LADYBIRD_RUNTIME_PREFIX)
    set_property(TARGET ravel-shell PROPERTY INSTALL_RPATH_USE_LINK_PATH FALSE)
else()
    set_property(TARGET ravel-shell PROPERTY INSTALL_RPATH_USE_LINK_PATH TRUE)
endif()

install(TARGETS ravel-shell
    RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
)

# RAV-48: renderers, media and video helpers start as this launcher, which waits until the shell has
# put it into its tab's cgroup scope and then runs the real helper (src/engine/HelperLauncherDir.h).
# Plain C and libc only: it must touch next to no memory before the helper runs.
add_executable(ravel-helper-launcher tools/ravel-helper-launcher.c)
target_compile_options(ravel-helper-launcher PRIVATE -O2 -Wall -Wextra)
# RAV-384: ravel-shell looks for ravel-helper-launcher beside itself at runtime (HelperLauncherDir.cpp),
# so building only ravel-shell must also build the helper.
add_dependencies(ravel-shell ravel-helper-launcher)
# In lib/ravel, not libexec: the Nix package's wrapQtAppsHook wraps everything in bin and libexec, and a
# wrapped launcher would hand the Qt wrapper's environment to every renderer.
install(TARGETS ravel-helper-launcher
    RUNTIME DESTINATION "${CMAKE_INSTALL_LIBDIR}/ravel"
)

if(RAVEL_BUILD_TESTS)
enable_testing()

# RAV-101: test-only slowdown hooks so --verify-motion and --verify-palette can prove that real
# slowdowns still fail their budgets. Compiled only into test builds (off in shipped .#ravel) and
# inactive unless the corresponding RAVEL_TEST_* env var is set.
set_source_files_properties(
    src/main.cpp
    src/palette/PaletteServer.cpp
    PROPERTIES COMPILE_DEFINITIONS RAVEL_TIMING_FAULT_INJECTION=1
)

# RAV-161: test-only loopback YouTube host hook for --verify-media-wake (omitted in release .#ravel).
set_source_files_properties(
    src/lifecycle/DiscardSnapshot.cpp
    src/lifecycle/SmartResumeVerify.cpp
    PROPERTIES COMPILE_DEFINITIONS RAVEL_MEDIA_WAKE_TEST_HOOK=1
)

# RAV-48 step 3: the --verify-resume fixture video (100 s, 64x36 VP8, ~59 KB).
# RAV-30: resume-wake.webm (100 s, 640x360 flat colour VP8, ~40 KB) for the media-wake steps.
qt_add_resources(ravel-shell "ravel_verify_fixtures"
    PREFIX "/ravel/verify"
    BASE tests/fixtures
    FILES
        tests/fixtures/resume-fixture.webm
        tests/fixtures/resume-wake.webm
)

add_executable(ravel-url-tests
    tests/test_url_parsing.cpp
)

target_include_directories(ravel-url-tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/engine"
)

target_compile_options(ravel-url-tests PRIVATE
    -Wall
    -Wextra
)

target_link_libraries(ravel-url-tests PRIVATE
    Qt6::Core
    Ravel::Ladybird
)

add_test(NAME ravel-url-tests COMMAND ravel-url-tests)

add_executable(ravel-wonder-icons-tests
    tests/test_wonder_icons.cpp
)

target_compile_definitions(ravel-wonder-icons-tests PRIVATE
    "RAVEL_SHELL_SOURCE_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}\""
)

target_compile_options(ravel-wonder-icons-tests PRIVATE
    -Wall
    -Wextra
)

target_link_libraries(ravel-wonder-icons-tests PRIVATE
    Qt6::Core
    Qt6::Qml
)

add_test(NAME ravel-wonder-icons-tests COMMAND ravel-wonder-icons-tests)

add_executable(ravel-presentation-tests
    tests/test_wayland_presentation.cpp
    src/actions/ContextActionParser.h
    src/actions/ContextActionParser.cpp
    src/actions/ContextActionsManager.h
    src/actions/ContextActionsManager.cpp
    src/boosts/BoostsManager.h
    src/boosts/BoostsManager.cpp
    src/config/AppIconManager.h
    src/config/AppIconManager.cpp
    src/config/AppIconOverride.h
    src/config/AppIconOverride.cpp
    src/config/BrowserDiscovery.h
    src/config/BrowserDiscovery.cpp
    src/config/ChromeResolver.h
    src/config/ChromeResolver.cpp
    src/config/ConfigTomlEditor.h
    src/config/ConfigTomlEditor.cpp
    src/config/FallbackLauncher.h
    src/config/FallbackLauncher.cpp
    src/config/OnboardingManager.h
    src/config/OnboardingManager.cpp
    ${RAVEL_CONFIG_SOURCES}
    src/config/SafeFileRead.h
    src/config/SafeFileRead.cpp
    src/config/SystemThemeBridge.h
    src/config/SystemThemeBridge.cpp
    src/config/TomlLite.h
    src/config/TomlReader.h
    src/config/TomlReader.cpp
    src/config/UpdateWatcher.h
    src/config/BuildInfo.h
    src/config/BuildInfo.cpp
    src/config/UpdateWatcher.cpp
    src/credentials/CredentialBackends.h
    src/credentials/CredentialBackends.cpp
    src/credentials/CredentialManager.h
    src/credentials/CredentialManager.cpp
    src/credentials/CredentialMatcher.h
    src/credentials/CredentialMatcher.cpp
    src/credentials/CredentialTypes.h
    src/credentials/SecretServiceClient.h
    src/credentials/SecretServiceClient.cpp
    src/engine/BackingStoreRelease.h
    src/engine/ContentBlockerBridge.h
    src/engine/ContentBlockerBridge.cpp
    src/engine/DisplayMetadata.h
    src/engine/DmaBufTextureImporter.h
    src/engine/DmaBufTextureImporter.cpp
    src/engine/EmbeddedMetadata.h
    src/engine/EmbeddedMetadata.cpp
    src/engine/EventLoopManagerQt.h
    src/engine/EventLoopManagerQt.cpp
    src/engine/FaviconPalette.h
    src/engine/FaviconPalette.cpp
    src/engine/GlassBridge.h
    src/engine/GlassBridge.cpp
    src/engine/HoverOverlayRenderer.h
    src/engine/HoverOverlayRenderer.cpp
    src/engine/RavelWebApplication.h
    src/engine/RavelWebApplication.cpp
    src/engine/CrashDiagnostics.h
    src/engine/CrashDiagnostics.cpp
    src/engine/CrashLogStore.h
    src/engine/CrashLogStore.cpp
    src/automation/UploadPolicy.h
    src/automation/UploadPolicy.cpp
    ${RAVEL_WEBVIEWITEM_SOURCES}
    src/engine/FailedHostLookups.cpp
    src/model/DownloadGate.h
    src/model/DownloadGate.cpp
    src/model/DownloadGuard.h
    src/model/DownloadGuard.cpp
    src/vim/VimHintController.h
    src/vim/VimHintController.cpp
    src/engine/RoundedWebViewNode.h
    src/engine/RoundedWebViewNode.cpp
    src/engine/ViewportResizeCoalescer.h
    src/engine/WaylandGpu.h
    src/engine/WaylandGpu.cpp
    src/engine/WaylandPageSurface.h
    src/engine/WaylandPageSurface.cpp
    src/engine/WheelInput.h
    src/engine/WheelInput.cpp
    src/engine/WindowPointerTracker.h
    src/engine/WindowPointerTracker.cpp
    src/model/WindowSight.h
    src/model/WindowSight.cpp
    src/importer/BookmarkParsers.h
    src/importer/BookmarkParsers.cpp
    src/importer/BrowserImportService.h
    src/importer/BrowserImportService.cpp
    src/importer/BrowserProfileDiscovery.h
    src/importer/BrowserProfileDiscovery.cpp
    src/importer/ImportPlanner.h
    src/importer/ImportPlanner.cpp
    src/importer/ImportSafety.h
    src/importer/ImportSafety.cpp
    src/importer/ImportTypes.h
    src/importer/ProfileSnapshot.h
    src/importer/ProfileSnapshot.cpp
    src/ipc/ShellHandoff.h
    src/ipc/ShellHandoff.cpp
    src/lifecycle/CgroupFreezer.h
    src/lifecycle/CgroupFreezer.cpp
    src/lifecycle/DiscardBlockers.h
    src/lifecycle/DiscardSnapshot.h
    src/lifecycle/DiscardSnapshot.cpp
    src/lifecycle/DiscardBridge.h
    src/lifecycle/DiscardBridge.cpp
    src/lifecycle/SleepPolicy.h
    src/lifecycle/SleepPolicy.cpp
    src/lifecycle/PsiMemoryMonitor.h
    src/lifecycle/PsiMemoryMonitor.cpp
    src/lifecycle/TabLifecycleManager.h
    src/lifecycle/TabLifecycleManager.cpp
    src/lifecycle/TabMemorySampler.h
    src/lifecycle/TabMemorySampler.cpp
    src/media/HyprlandPipPlacement.h
    src/media/HyprlandPipPlacement.cpp
    src/media/MediaController.h
    src/media/MediaController.cpp
    src/media/MprisService.h
    src/media/MprisService.cpp
    src/media/PipGeometryStore.h
    src/media/PipGeometryStore.cpp
    src/model/DownloadsManager.h
    src/model/DownloadsManager.cpp
    src/model/EssentialsModel.h
    src/model/EssentialsModel.cpp
    src/model/HistoryStore.h
    src/model/HistoryStore.cpp
    src/model/PeekGeometryStore.h
    src/model/PeekGeometryStore.cpp
    src/model/SessionCookiesStore.h
    src/model/AgentSessionFile.h
    src/model/AgentSessionFile.cpp
    src/model/AgentSessionStore.h
    src/model/AgentSessionStore.cpp
    src/model/SessionCookiesStore.cpp
    src/model/SessionStore.h
    src/model/SessionStore.cpp
    src/model/OpenFileLimit.h
    src/model/OpenFileLimit.cpp
    src/model/SidebarListModel.h
    src/model/SidebarListModel.cpp
    src/model/SitePrefsStore.h
    src/model/SitePrefsStore.cpp
    src/model/StartPageController.h
    src/model/StartPageController.cpp
    src/engine/StartPageWashItem.h
    src/engine/StartPageWashItem.cpp
    src/model/TabManager.h
    ${RAVEL_TABMANAGER_SOURCES}
    src/model/WorkspacesModel.h
    src/model/WorkspacesModel.cpp
    src/palette/LauncherDiscovery.h
    src/palette/LauncherDiscovery.cpp
    src/palette/PaletteProvider.h
    src/palette/PaletteProvider.cpp
    src/palette/PaletteServer.h
    src/palette/PaletteServer.cpp
    src/reader/ReaderArticleModel.h
    src/reader/ReaderArticleModel.cpp
    src/reader/ReaderExtractor.h
    src/reader/ReaderExtractor.cpp
    src/reader/ReaderText.h
    src/reader/ReaderText.cpp
    src/rules/RuleApprovals.h
    src/rules/RuleApprovals.cpp
    src/rules/RulesFile.h
    src/rules/RulesFile.cpp
    src/rules/RulesManager.h
    src/rules/RulesManager.cpp
)

set_target_properties(ravel-presentation-tests PROPERTIES
    AUTOMOC ON
)

qt_add_resources(ravel-presentation-tests "ravel_presentation_icons"
    PREFIX "/qt/qml/Ravel/Shell"
    FILES
        qml/icons/settings-tab.svg
        qml/icons/ravel.svg
        qml/icons/ravel-64.png
        qml/icons/ravel-256.png
        qml/icons/variants/ravel-vapor-64.png
        qml/icons/variants/ravel-vapor-256.png
        qml/icons/variants/ravel-slate-64.png
        qml/icons/variants/ravel-slate-256.png
        qml/icons/variants/ravel-indigo-64.png
        qml/icons/variants/ravel-indigo-256.png
)

target_include_directories(ravel-presentation-tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/actions"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/boosts"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/config"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/credentials"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/engine"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/importer"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/ipc"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/lifecycle"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/media"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/model"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/palette"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/reader"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/vim"
    "${_ravel_build_stamp_dir}"
)
add_dependencies(ravel-presentation-tests ravel-build-stamp)

target_compile_definitions(ravel-presentation-tests PRIVATE
    "RAVEL_SHELL_SOURCE_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}\""
    ${_ravel_build_info_defs}
)
if(RAVEL_EMBED_DEV_QT_PATHS)
    if(NOT RAVEL_DEV_QML_IMPORT_PATH STREQUAL "")
        target_compile_definitions(ravel-presentation-tests PRIVATE
            "RAVEL_DEFAULT_QML_IMPORT_PATH=\"${RAVEL_DEV_QML_IMPORT_PATH}\""
        )
    endif()
    if(NOT RAVEL_DEV_QT_PLUGIN_PATH STREQUAL "")
        target_compile_definitions(ravel-presentation-tests PRIVATE
            "RAVEL_DEFAULT_QT_PLUGIN_PATH=\"${RAVEL_DEV_QT_PLUGIN_PATH}\""
        )
    endif()
endif()

target_compile_options(ravel-presentation-tests PRIVATE
    -Wall
    -Wextra
)

target_link_libraries(ravel-presentation-tests PRIVATE
    OpenSSL::Crypto
    Qt6::Core
    Qt6::Gui
    Qt6::Widgets
    Qt6::Qml
    Qt6::Quick
    Qt6::QuickControls2
    Qt6::Sql
    Qt6::Svg
    Ravel::Ladybird
    ravel-shaders
    ${RAVEL_WAYLAND_LINK_LIBS}
    ${RAVEL_EGL_LINK_LIBS}
)

if(Qt6DBus_FOUND)
    target_link_libraries(ravel-presentation-tests PRIVATE Qt6::DBus)
    target_compile_definitions(ravel-presentation-tests PRIVATE RAVEL_HAS_QT_DBUS=1)
endif()

if(Qt6WaylandClient_FOUND)
    target_compile_definitions(ravel-presentation-tests PRIVATE RAVEL_HAS_QT_WAYLAND=1)
endif()

if(RAVEL_HAS_WAYLAND_CLIENT)
    target_compile_definitions(ravel-presentation-tests PRIVATE RAVEL_HAS_WAYLAND_CLIENT=1)
endif()

if(RAVEL_HAS_WAYLAND_DMABUF)
    target_compile_definitions(ravel-presentation-tests PRIVATE RAVEL_HAS_WAYLAND_DMABUF=1)
endif()

if(RAVEL_HAS_EGL_DMABUF)
    target_compile_definitions(ravel-presentation-tests PRIVATE RAVEL_HAS_EGL_DMABUF=1)
endif()

if(RAVEL_HAS_EXT_BACKGROUND_EFFECT)
    target_compile_definitions(ravel-presentation-tests PRIVATE RAVEL_HAS_EXT_BACKGROUND_EFFECT=1)
endif()

add_test(NAME ravel-presentation-tests COMMAND ravel-presentation-tests)

add_executable(ravel-tabmodel-tests
    tests/test_tab_model.cpp
    src/config/BrowserDiscovery.h
    src/config/BrowserDiscovery.cpp
    src/config/ChromeResolver.h
    src/config/ChromeResolver.cpp
    src/config/ConfigTomlEditor.h
    src/config/ConfigTomlEditor.cpp
    src/config/FallbackLauncher.h
    src/config/FallbackLauncher.cpp
    ${RAVEL_CONFIG_SOURCES}
    src/config/SafeFileRead.h
    src/config/SafeFileRead.cpp
    src/config/SystemThemeBridge.h
    src/config/SystemThemeBridge.cpp
    src/config/TomlLite.h
    src/config/TomlReader.h
    src/config/TomlReader.cpp
    src/config/UpdateWatcher.h
    src/config/UpdateWatcher.cpp
    src/credentials/CredentialBackends.h
    src/credentials/CredentialBackends.cpp
    src/credentials/CredentialManager.h
    src/credentials/CredentialManager.cpp
    src/credentials/CredentialMatcher.h
    src/credentials/CredentialMatcher.cpp
    src/credentials/CredentialTypes.h
    src/credentials/SecretServiceClient.h
    src/credentials/SecretServiceClient.cpp
    src/engine/BackingStoreRelease.h
    src/engine/ContentBlockerBridge.h
    src/engine/ContentBlockerBridge.cpp
    src/engine/DisplayMetadata.h
    src/engine/DmaBufTextureImporter.h
    src/engine/DmaBufTextureImporter.cpp
    src/engine/EmbeddedMetadata.h
    src/engine/EmbeddedMetadata.cpp
    src/engine/EventLoopManagerQt.h
    src/engine/EventLoopManagerQt.cpp
    src/engine/FaviconPalette.h
    src/engine/FaviconPalette.cpp
    src/engine/GlassBridge.h
    src/engine/GlassBridge.cpp
    src/engine/HoverOverlayRenderer.h
    src/engine/HoverOverlayRenderer.cpp
    src/engine/RavelWebApplication.h
    src/engine/RavelWebApplication.cpp
    src/engine/CrashDiagnostics.h
    src/engine/CrashDiagnostics.cpp
    src/engine/CrashLogStore.h
    src/engine/CrashLogStore.cpp
    src/automation/UploadPolicy.h
    src/automation/UploadPolicy.cpp
    ${RAVEL_WEBVIEWITEM_SOURCES}
    src/engine/FailedHostLookups.cpp
    src/model/DownloadGate.h
    src/model/DownloadGate.cpp
    src/model/DownloadGuard.h
    src/model/DownloadGuard.cpp
    src/vim/VimHintController.h
    src/vim/VimHintController.cpp
    src/engine/RoundedWebViewNode.h
    src/engine/RoundedWebViewNode.cpp
    src/engine/ViewportResizeCoalescer.h
    src/engine/WaylandGpu.h
    src/engine/WaylandGpu.cpp
    src/engine/WaylandPageSurface.h
    src/engine/WaylandPageSurface.cpp
    src/engine/WheelInput.h
    src/engine/WheelInput.cpp
    src/engine/WindowPointerTracker.h
    src/engine/WindowPointerTracker.cpp
    src/importer/BookmarkParsers.h
    src/importer/BookmarkParsers.cpp
    src/importer/BrowserImportService.h
    src/importer/BrowserImportService.cpp
    src/importer/BrowserProfileDiscovery.h
    src/importer/BrowserProfileDiscovery.cpp
    src/importer/ImportPlanner.h
    src/importer/ImportPlanner.cpp
    src/importer/ImportSafety.h
    src/importer/ImportSafety.cpp
    src/importer/ImportTypes.h
    src/importer/ProfileSnapshot.h
    src/importer/ProfileSnapshot.cpp
    src/ipc/ShellHandoff.h
    src/ipc/ShellHandoff.cpp
    src/lifecycle/CgroupFreezer.h
    src/lifecycle/CgroupFreezer.cpp
    src/lifecycle/DiscardBlockers.h
    src/lifecycle/DiscardSnapshot.h
    src/lifecycle/DiscardSnapshot.cpp
    src/lifecycle/DiscardBridge.h
    src/lifecycle/DiscardBridge.cpp
    src/lifecycle/SleepPolicy.h
    src/lifecycle/SleepPolicy.cpp
    src/lifecycle/PsiMemoryMonitor.h
    src/lifecycle/PsiMemoryMonitor.cpp
    src/lifecycle/TabLifecycleManager.h
    src/lifecycle/TabLifecycleManager.cpp
    src/media/HyprlandPipPlacement.h
    src/media/HyprlandPipPlacement.cpp
    src/media/MediaController.h
    src/media/MediaController.cpp
    src/media/MprisService.h
    src/media/MprisService.cpp
    src/media/PipGeometryStore.h
    src/media/PipGeometryStore.cpp
    src/model/DownloadsManager.h
    src/model/DownloadsManager.cpp
    src/model/EssentialsModel.h
    src/model/EssentialsModel.cpp
    src/model/HistoryStore.h
    src/model/HistoryStore.cpp
    src/model/PeekGeometryStore.h
    src/model/PeekGeometryStore.cpp
    src/model/SessionCookiesStore.h
    src/model/AgentSessionFile.h
    src/model/AgentSessionFile.cpp
    src/model/AgentSessionStore.h
    src/model/AgentSessionStore.cpp
    src/model/SessionCookiesStore.cpp
    src/model/SessionStore.h
    src/model/SessionStore.cpp
    src/model/OpenFileLimit.h
    src/model/OpenFileLimit.cpp
    src/model/SidebarListModel.h
    src/model/SidebarListModel.cpp
    src/model/SitePrefsStore.h
    src/model/SitePrefsStore.cpp
    src/model/StartPageController.h
    src/model/StartPageController.cpp
    src/engine/StartPageWashItem.h
    src/engine/StartPageWashItem.cpp
    src/model/TabManager.h
    ${RAVEL_TABMANAGER_SOURCES}
    src/model/WorkspacesModel.h
    src/model/WorkspacesModel.cpp
    src/palette/LauncherDiscovery.h
    src/palette/LauncherDiscovery.cpp
    src/palette/PaletteProvider.h
    src/palette/PaletteProvider.cpp
    src/palette/PaletteServer.h
    src/palette/PaletteServer.cpp
    src/reader/ReaderArticleModel.h
    src/reader/ReaderArticleModel.cpp
    src/reader/ReaderExtractor.h
    src/reader/ReaderExtractor.cpp
    src/reader/ReaderText.h
    src/reader/ReaderText.cpp
)

set_target_properties(ravel-tabmodel-tests PROPERTIES
    AUTOMOC ON
)

target_include_directories(ravel-tabmodel-tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/config"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/engine"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/importer"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/ipc"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/lifecycle"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/media"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/model"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/palette"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/reader"
)

target_compile_definitions(ravel-tabmodel-tests PRIVATE
    "RAVEL_REPO_ROOT_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}/..\""
)

target_compile_options(ravel-tabmodel-tests PRIVATE
    -Wall
    -Wextra
)

target_link_libraries(ravel-tabmodel-tests PRIVATE
    OpenSSL::Crypto
    Qt6::Core
    Qt6::Gui
    Qt6::Widgets
    Qt6::Qml
    Qt6::Quick
    Qt6::QuickControls2
    Qt6::Sql
    Qt6::Svg
    Ravel::Ladybird
    ravel-shaders
    ${RAVEL_WAYLAND_LINK_LIBS}
    ${RAVEL_EGL_LINK_LIBS}
)

if(Qt6DBus_FOUND)
    target_link_libraries(ravel-tabmodel-tests PRIVATE Qt6::DBus)
    target_compile_definitions(ravel-tabmodel-tests PRIVATE RAVEL_HAS_QT_DBUS=1)
endif()

if(Qt6WaylandClient_FOUND)
    target_compile_definitions(ravel-tabmodel-tests PRIVATE RAVEL_HAS_QT_WAYLAND=1)
endif()

if(RAVEL_HAS_WAYLAND_CLIENT)
    target_compile_definitions(ravel-tabmodel-tests PRIVATE RAVEL_HAS_WAYLAND_CLIENT=1)
endif()

if(RAVEL_HAS_WAYLAND_DMABUF)
    target_compile_definitions(ravel-tabmodel-tests PRIVATE RAVEL_HAS_WAYLAND_DMABUF=1)
endif()

if(RAVEL_HAS_EGL_DMABUF)
    target_compile_definitions(ravel-tabmodel-tests PRIVATE RAVEL_HAS_EGL_DMABUF=1)
endif()

if(RAVEL_HAS_EXT_BACKGROUND_EFFECT)
    target_compile_definitions(ravel-tabmodel-tests PRIVATE RAVEL_HAS_EXT_BACKGROUND_EFFECT=1)
endif()

add_test(NAME ravel-tabmodel-tests COMMAND ravel-tabmodel-tests)

add_executable(ravel-config-writer-tests
    tests/test_config_writer.cpp
    src/config/ConfigTomlEditor.h
    src/config/ConfigTomlEditor.cpp
    ${RAVEL_CONFIG_SOURCES}
    src/config/SafeFileRead.h
    src/config/SafeFileRead.cpp
    src/config/TomlLite.h
    src/config/TomlReader.h
    src/config/TomlReader.cpp
    src/engine/GlassBridge.h
    src/engine/GlassBridge.cpp
    src/engine/EmbeddedMetadata.h
    src/engine/EmbeddedMetadata.cpp
    src/engine/WaylandGpu.h
    src/engine/WaylandGpu.cpp
)

set_target_properties(ravel-config-writer-tests PROPERTIES
    AUTOMOC ON
)

target_include_directories(ravel-config-writer-tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/config"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/engine"
)

target_compile_definitions(ravel-config-writer-tests PRIVATE
    "RAVEL_REPO_ROOT_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}/..\""
)

target_compile_options(ravel-config-writer-tests PRIVATE
    -Wall
    -Wextra
)

target_link_libraries(ravel-config-writer-tests PRIVATE
    Qt6::Core
    Qt6::Gui
    Qt6::Qml
    Qt6::Quick
    Ravel::Ladybird
    ${RAVEL_WAYLAND_LINK_LIBS}
)

if(Qt6WaylandClient_FOUND)
    target_compile_definitions(ravel-config-writer-tests PRIVATE RAVEL_HAS_QT_WAYLAND=1)
endif()

if(RAVEL_HAS_WAYLAND_CLIENT)
    target_compile_definitions(ravel-config-writer-tests PRIVATE RAVEL_HAS_WAYLAND_CLIENT=1)
endif()

if(RAVEL_HAS_EXT_BACKGROUND_EFFECT)
    target_compile_definitions(ravel-config-writer-tests PRIVATE RAVEL_HAS_EXT_BACKGROUND_EFFECT=1)
endif()

add_test(NAME ravel-config-writer-tests COMMAND ravel-config-writer-tests)

# RAV-57 M2: shell vs Rust config.toml parity on tests/fixtures/config-parity (+ fuzz corpus).
add_executable(ravel-config-parity-tests
    tests/test_config_parity.cpp
    src/config/ConfigTomlEditor.h
    src/config/ConfigTomlEditor.cpp
    ${RAVEL_CONFIG_SOURCES}
    src/config/SafeFileRead.h
    src/config/SafeFileRead.cpp
    src/config/TomlLite.h
    src/config/TomlReader.h
    src/config/TomlReader.cpp
    src/engine/GlassBridge.h
    src/engine/GlassBridge.cpp
    src/engine/EmbeddedMetadata.h
    src/engine/EmbeddedMetadata.cpp
    src/engine/WaylandGpu.h
    src/engine/WaylandGpu.cpp
)

set_target_properties(ravel-config-parity-tests PROPERTIES
    AUTOMOC ON
)

target_include_directories(ravel-config-parity-tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/config"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/engine"
)

target_compile_definitions(ravel-config-parity-tests PRIVATE
    "RAVEL_REPO_ROOT_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}/..\""
)

target_compile_options(ravel-config-parity-tests PRIVATE
    -Wall
    -Wextra
)

target_link_libraries(ravel-config-parity-tests PRIVATE
    Qt6::Core
    Qt6::Gui
    Qt6::Qml
    Qt6::Quick
    Ravel::Ladybird
    ${RAVEL_WAYLAND_LINK_LIBS}
)

if(Qt6WaylandClient_FOUND)
    target_compile_definitions(ravel-config-parity-tests PRIVATE RAVEL_HAS_QT_WAYLAND=1)
endif()

if(RAVEL_HAS_WAYLAND_CLIENT)
    target_compile_definitions(ravel-config-parity-tests PRIVATE RAVEL_HAS_WAYLAND_CLIENT=1)
endif()

if(RAVEL_HAS_EXT_BACKGROUND_EFFECT)
    target_compile_definitions(ravel-config-parity-tests PRIVATE RAVEL_HAS_EXT_BACKGROUND_EFFECT=1)
endif()

add_test(NAME ravel-config-parity-tests COMMAND ravel-config-parity-tests)

add_executable(ravel-browser-discovery-tests
    tests/test_browser_discovery.cpp
    src/config/BrowserDiscovery.h
    src/config/BrowserDiscovery.cpp
    src/config/ConfigTomlEditor.h
    src/config/ConfigTomlEditor.cpp
    src/config/FallbackLauncher.h
    src/config/FallbackLauncher.cpp
    ${RAVEL_CONFIG_SOURCES}
    src/config/SafeFileRead.h
    src/config/SafeFileRead.cpp
    src/config/TomlLite.h
    src/config/TomlReader.h
    src/config/TomlReader.cpp
    src/engine/GlassBridge.h
    src/engine/GlassBridge.cpp
    src/engine/EmbeddedMetadata.h
    src/engine/EmbeddedMetadata.cpp
    src/engine/WaylandGpu.h
    src/engine/WaylandGpu.cpp
)

set_target_properties(ravel-browser-discovery-tests PROPERTIES
    AUTOMOC ON
)

target_include_directories(ravel-browser-discovery-tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/config"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/engine"
)

target_compile_options(ravel-browser-discovery-tests PRIVATE
    -Wall
    -Wextra
)

target_link_libraries(ravel-browser-discovery-tests PRIVATE
    Qt6::Core
    Qt6::Gui
    Qt6::Qml
    Qt6::Quick
    Ravel::Ladybird
    ${RAVEL_WAYLAND_LINK_LIBS}
)

if(Qt6WaylandClient_FOUND)
    target_compile_definitions(ravel-browser-discovery-tests PRIVATE RAVEL_HAS_QT_WAYLAND=1)
endif()

if(RAVEL_HAS_WAYLAND_CLIENT)
    target_compile_definitions(ravel-browser-discovery-tests PRIVATE RAVEL_HAS_WAYLAND_CLIENT=1)
endif()

if(RAVEL_HAS_EXT_BACKGROUND_EFFECT)
    target_compile_definitions(ravel-browser-discovery-tests PRIVATE RAVEL_HAS_EXT_BACKGROUND_EFFECT=1)
endif()

add_test(NAME ravel-browser-discovery-tests COMMAND ravel-browser-discovery-tests)

add_executable(ravel-lifecycle-tests
    tests/test_lifecycle.cpp
    src/config/BrowserDiscovery.h
    src/config/BrowserDiscovery.cpp
    src/config/ConfigTomlEditor.h
    src/config/ConfigTomlEditor.cpp
    src/config/FallbackLauncher.h
    src/config/FallbackLauncher.cpp
    ${RAVEL_CONFIG_SOURCES}
    src/config/SafeFileRead.h
    src/config/SafeFileRead.cpp
    src/config/TomlLite.h
    src/config/TomlReader.h
    src/config/TomlReader.cpp
    src/credentials/CredentialBackends.h
    src/credentials/CredentialBackends.cpp
    src/credentials/CredentialManager.h
    src/credentials/CredentialManager.cpp
    src/credentials/CredentialMatcher.h
    src/credentials/CredentialMatcher.cpp
    src/credentials/CredentialTypes.h
    src/credentials/SecretServiceClient.h
    src/credentials/SecretServiceClient.cpp
    src/engine/BackingStoreRelease.h
    src/engine/ContentBlockerBridge.h
    src/engine/ContentBlockerBridge.cpp
    src/engine/DisplayMetadata.h
    src/engine/DmaBufTextureImporter.h
    src/engine/DmaBufTextureImporter.cpp
    src/engine/EmbeddedMetadata.h
    src/engine/EmbeddedMetadata.cpp
    src/engine/EventLoopManagerQt.h
    src/engine/EventLoopManagerQt.cpp
    src/engine/FaviconPalette.h
    src/engine/FaviconPalette.cpp
    src/engine/GlassBridge.h
    src/engine/GlassBridge.cpp
    src/engine/HelperLauncherDir.h
    src/engine/HelperLauncherDir.cpp
    src/engine/HoverOverlayRenderer.h
    src/engine/HoverOverlayRenderer.cpp
    src/engine/RavelWebApplication.h
    src/engine/RavelWebApplication.cpp
    src/engine/CrashDiagnostics.h
    src/engine/CrashDiagnostics.cpp
    src/engine/CrashLogStore.h
    src/engine/CrashLogStore.cpp
    src/automation/UploadPolicy.h
    src/automation/UploadPolicy.cpp
    ${RAVEL_WEBVIEWITEM_SOURCES}
    src/engine/FailedHostLookups.cpp
    src/model/DownloadGate.h
    src/model/DownloadGate.cpp
    src/model/DownloadGuard.h
    src/model/DownloadGuard.cpp
    src/vim/VimHintController.h
    src/vim/VimHintController.cpp
    src/engine/RoundedWebViewNode.h
    src/engine/RoundedWebViewNode.cpp
    src/engine/ViewportResizeCoalescer.h
    src/engine/WaylandGpu.h
    src/engine/WaylandGpu.cpp
    src/engine/WaylandPageSurface.h
    src/engine/WaylandPageSurface.cpp
    src/engine/WheelInput.h
    src/engine/WheelInput.cpp
    src/lifecycle/CgroupFreezer.h
    src/lifecycle/CgroupFreezer.cpp
    src/lifecycle/DiscardBlockers.h
    src/lifecycle/DiscardSnapshot.h
    src/lifecycle/DiscardSnapshot.cpp
    src/lifecycle/DiscardBridge.h
    src/lifecycle/DiscardBridge.cpp
    src/lifecycle/SleepPolicy.h
    src/lifecycle/SleepPolicy.cpp
    src/lifecycle/PsiMemoryMonitor.h
    src/lifecycle/PsiMemoryMonitor.cpp
    src/lifecycle/TabLifecycleManager.h
    src/lifecycle/TabLifecycleManager.cpp
    src/lifecycle/TabMemorySampler.h
    src/lifecycle/TabMemorySampler.cpp
    src/media/MediaController.h
    src/media/MediaController.cpp
    src/media/MprisService.h
    src/media/MprisService.cpp
    src/model/HistoryStore.h
    src/model/HistoryStore.cpp
    src/model/SessionStore.h
    src/model/SessionStore.cpp
    src/model/OpenFileLimit.h
    src/model/OpenFileLimit.cpp
    src/importer/ImportSafety.h
    src/importer/ImportSafety.cpp
    src/importer/ImportTypes.h
    src/model/TabManager.h
    ${RAVEL_TABMANAGER_SOURCES}
    src/reader/ReaderArticleModel.h
    src/reader/ReaderArticleModel.cpp
    src/reader/ReaderExtractor.h
    src/reader/ReaderExtractor.cpp
    src/reader/ReaderText.h
    src/reader/ReaderText.cpp
)

set_target_properties(ravel-lifecycle-tests PROPERTIES
    AUTOMOC ON
)

target_include_directories(ravel-lifecycle-tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/config"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/engine"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/lifecycle"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/media"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/model"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/palette"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/reader"
)

target_compile_options(ravel-lifecycle-tests PRIVATE
    -Wall
    -Wextra
)

target_link_libraries(ravel-lifecycle-tests PRIVATE
    Qt6::Core
    Qt6::Gui
    Qt6::Widgets
    Qt6::Qml
    Qt6::Quick
    Qt6::QuickControls2
    Qt6::Sql
    Qt6::Svg
    Ravel::Ladybird
    ravel-shaders
    ${RAVEL_WAYLAND_LINK_LIBS}
    ${RAVEL_EGL_LINK_LIBS}
)

if(Qt6DBus_FOUND)
    target_link_libraries(ravel-lifecycle-tests PRIVATE Qt6::DBus)
    target_compile_definitions(ravel-lifecycle-tests PRIVATE RAVEL_HAS_QT_DBUS=1)
    # RAV-75: a session bus and a stand-in service manager that arrive after Ravel.
    find_program(RAVEL_TEST_DBUS_DAEMON dbus-daemon)
    if(RAVEL_TEST_DBUS_DAEMON)
        target_compile_definitions(ravel-lifecycle-tests PRIVATE "RAVEL_TEST_DBUS_DAEMON=\"${RAVEL_TEST_DBUS_DAEMON}\"")
    endif()
endif()

if(Qt6WaylandClient_FOUND)
    target_compile_definitions(ravel-lifecycle-tests PRIVATE RAVEL_HAS_QT_WAYLAND=1)
endif()

if(RAVEL_HAS_WAYLAND_CLIENT)
    target_compile_definitions(ravel-lifecycle-tests PRIVATE RAVEL_HAS_WAYLAND_CLIENT=1)
endif()

if(RAVEL_HAS_WAYLAND_DMABUF)
    target_compile_definitions(ravel-lifecycle-tests PRIVATE RAVEL_HAS_WAYLAND_DMABUF=1)
endif()

if(RAVEL_HAS_EGL_DMABUF)
    target_compile_definitions(ravel-lifecycle-tests PRIVATE RAVEL_HAS_EGL_DMABUF=1)
endif()

if(RAVEL_HAS_EXT_BACKGROUND_EFFECT)
    target_compile_definitions(ravel-lifecycle-tests PRIVATE RAVEL_HAS_EXT_BACKGROUND_EFFECT=1)
endif()

add_test(NAME ravel-lifecycle-tests COMMAND ravel-lifecycle-tests)
add_dependencies(ravel-lifecycle-tests ravel-helper-launcher)

# RAV-48 step 5: the rules file. Same sources as the lifecycle tests (RulesManager reads tabs from
# TabManager), plus the rules parser, manager and the starter template.
get_target_property(_ravel_rules_test_sources ravel-lifecycle-tests SOURCES)
list(REMOVE_ITEM _ravel_rules_test_sources tests/test_lifecycle.cpp)
add_executable(ravel-rules-tests
    tests/test_rules.cpp
    ${_ravel_rules_test_sources}
    src/rules/RuleApprovals.h
    src/rules/RuleApprovals.cpp
    src/rules/RulesFile.h
    src/rules/RulesFile.cpp
    src/rules/RulesManager.h
    src/rules/RulesManager.cpp
)

qt_add_resources(ravel-rules-tests "ravel_rules_test_starter"
    PREFIX "/ravel/rules"
    BASE src/rules
    FILES
        src/rules/rules-starter.toml
)

set_target_properties(ravel-rules-tests PROPERTIES
    AUTOMOC ON
)

get_target_property(_ravel_rules_test_includes ravel-lifecycle-tests INCLUDE_DIRECTORIES)
target_include_directories(ravel-rules-tests PRIVATE ${_ravel_rules_test_includes})

get_target_property(_ravel_rules_test_defs ravel-lifecycle-tests COMPILE_DEFINITIONS)
if(_ravel_rules_test_defs)
    target_compile_definitions(ravel-rules-tests PRIVATE ${_ravel_rules_test_defs})
endif()
# Written like the tabmodel and config-writer tests, so the flake's .#ravel-tests points it at a
# store copy of tests/fixtures (the shared Rust/C++ rules fixtures live in tests/fixtures/rules).
target_compile_definitions(ravel-rules-tests PRIVATE
    "RAVEL_REPO_ROOT_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}/..\""
)

target_compile_options(ravel-rules-tests PRIVATE
    -Wall
    -Wextra
)

get_target_property(_ravel_rules_test_libs ravel-lifecycle-tests LINK_LIBRARIES)
target_link_libraries(ravel-rules-tests PRIVATE ${_ravel_rules_test_libs})

add_test(NAME ravel-rules-tests COMMAND ravel-rules-tests)

add_executable(ravel-palette-tests
    tests/test_palette.cpp
    src/config/BrowserDiscovery.h
    src/config/BrowserDiscovery.cpp
    src/config/ConfigTomlEditor.h
    src/config/ConfigTomlEditor.cpp
    src/config/FallbackLauncher.h
    src/config/FallbackLauncher.cpp
    ${RAVEL_CONFIG_SOURCES}
    src/config/SafeFileRead.h
    src/config/SafeFileRead.cpp
    src/config/TomlLite.h
    src/config/TomlReader.h
    src/config/TomlReader.cpp
    src/credentials/CredentialBackends.h
    src/credentials/CredentialBackends.cpp
    src/credentials/CredentialManager.h
    src/credentials/CredentialManager.cpp
    src/credentials/CredentialMatcher.h
    src/credentials/CredentialMatcher.cpp
    src/credentials/CredentialTypes.h
    src/credentials/SecretServiceClient.h
    src/credentials/SecretServiceClient.cpp
    src/engine/BackingStoreRelease.h
    src/engine/ContentBlockerBridge.h
    src/engine/ContentBlockerBridge.cpp
    src/engine/DisplayMetadata.h
    src/engine/DmaBufTextureImporter.h
    src/engine/DmaBufTextureImporter.cpp
    src/engine/EmbeddedMetadata.h
    src/engine/EmbeddedMetadata.cpp
    src/engine/EventLoopManagerQt.h
    src/engine/EventLoopManagerQt.cpp
    src/engine/FaviconPalette.h
    src/engine/FaviconPalette.cpp
    src/engine/GlassBridge.h
    src/engine/GlassBridge.cpp
    src/engine/HoverOverlayRenderer.h
    src/engine/HoverOverlayRenderer.cpp
    src/engine/RavelWebApplication.h
    src/engine/RavelWebApplication.cpp
    src/engine/CrashDiagnostics.h
    src/engine/CrashDiagnostics.cpp
    src/engine/CrashLogStore.h
    src/engine/CrashLogStore.cpp
    src/automation/UploadPolicy.h
    src/automation/UploadPolicy.cpp
    ${RAVEL_WEBVIEWITEM_SOURCES}
    src/engine/FailedHostLookups.cpp
    src/model/DownloadGate.h
    src/model/DownloadGate.cpp
    src/model/DownloadGuard.h
    src/model/DownloadGuard.cpp
    src/vim/VimHintController.h
    src/vim/VimHintController.cpp
    src/engine/RoundedWebViewNode.h
    src/engine/RoundedWebViewNode.cpp
    src/engine/ViewportResizeCoalescer.h
    src/engine/WaylandGpu.h
    src/engine/WaylandGpu.cpp
    src/engine/WaylandPageSurface.h
    src/engine/WaylandPageSurface.cpp
    src/engine/WheelInput.h
    src/engine/WheelInput.cpp
    src/lifecycle/CgroupFreezer.h
    src/lifecycle/CgroupFreezer.cpp
    src/lifecycle/DiscardBlockers.h
    src/lifecycle/DiscardSnapshot.h
    src/lifecycle/DiscardSnapshot.cpp
    src/lifecycle/DiscardBridge.h
    src/lifecycle/DiscardBridge.cpp
    src/lifecycle/SleepPolicy.h
    src/lifecycle/SleepPolicy.cpp
    src/lifecycle/PsiMemoryMonitor.h
    src/lifecycle/PsiMemoryMonitor.cpp
    src/lifecycle/TabLifecycleManager.h
    src/lifecycle/TabLifecycleManager.cpp
    src/media/MediaController.h
    src/media/MediaController.cpp
    src/model/HistoryStore.h
    src/model/HistoryStore.cpp
    src/model/SessionStore.h
    src/model/SessionStore.cpp
    src/model/OpenFileLimit.h
    src/model/OpenFileLimit.cpp
    src/importer/ImportSafety.h
    src/importer/ImportSafety.cpp
    src/importer/ImportTypes.h
    src/model/TabManager.h
    ${RAVEL_TABMANAGER_SOURCES}
    src/model/WorkspacesModel.h
    src/model/WorkspacesModel.cpp
    src/palette/LauncherDiscovery.h
    src/palette/LauncherDiscovery.cpp
    src/palette/PaletteProvider.h
    src/palette/PaletteProvider.cpp
    src/palette/PaletteServer.h
    src/palette/PaletteServer.cpp
    src/reader/ReaderArticleModel.h
    src/reader/ReaderArticleModel.cpp
    src/reader/ReaderExtractor.h
    src/reader/ReaderExtractor.cpp
    src/reader/ReaderText.h
    src/reader/ReaderText.cpp
)

set_target_properties(ravel-palette-tests PROPERTIES
    AUTOMOC ON
)

target_include_directories(ravel-palette-tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/config"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/engine"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/lifecycle"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/media"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/model"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/palette"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/reader"
)

target_compile_options(ravel-palette-tests PRIVATE
    -Wall
    -Wextra
)

target_link_libraries(ravel-palette-tests PRIVATE
    Qt6::Core
    Qt6::Gui
    Qt6::Widgets
    Qt6::Qml
    Qt6::Quick
    Qt6::QuickControls2
    Qt6::Sql
    Qt6::Svg
    Ravel::Ladybird
    ravel-shaders
    ${RAVEL_WAYLAND_LINK_LIBS}
    ${RAVEL_EGL_LINK_LIBS}
)

if(Qt6DBus_FOUND)
    target_link_libraries(ravel-palette-tests PRIVATE Qt6::DBus)
    target_compile_definitions(ravel-palette-tests PRIVATE RAVEL_HAS_QT_DBUS=1)
endif()

if(Qt6WaylandClient_FOUND)
    target_compile_definitions(ravel-palette-tests PRIVATE RAVEL_HAS_QT_WAYLAND=1)
endif()

if(RAVEL_HAS_WAYLAND_CLIENT)
    target_compile_definitions(ravel-palette-tests PRIVATE RAVEL_HAS_WAYLAND_CLIENT=1)
endif()

if(RAVEL_HAS_WAYLAND_DMABUF)
    target_compile_definitions(ravel-palette-tests PRIVATE RAVEL_HAS_WAYLAND_DMABUF=1)
endif()

if(RAVEL_HAS_EGL_DMABUF)
    target_compile_definitions(ravel-palette-tests PRIVATE RAVEL_HAS_EGL_DMABUF=1)
endif()

if(RAVEL_HAS_EXT_BACKGROUND_EFFECT)
    target_compile_definitions(ravel-palette-tests PRIVATE RAVEL_HAS_EXT_BACKGROUND_EFFECT=1)
endif()

add_test(NAME ravel-palette-tests COMMAND ravel-palette-tests)

add_executable(ravel-actions-tests
    tests/test_context_actions.cpp
    src/actions/ContextActionParser.h
    src/actions/ContextActionParser.cpp
    src/actions/ContextActionsManager.h
    src/actions/ContextActionsManager.cpp
    src/config/BrowserDiscovery.h
    src/config/BrowserDiscovery.cpp
    src/config/ConfigTomlEditor.h
    src/config/ConfigTomlEditor.cpp
    src/config/FallbackLauncher.h
    src/config/FallbackLauncher.cpp
    ${RAVEL_CONFIG_SOURCES}
    src/config/SafeFileRead.h
    src/config/SafeFileRead.cpp
    src/config/TomlLite.h
    src/config/TomlReader.h
    src/config/TomlReader.cpp
    src/engine/GlassBridge.h
    src/engine/GlassBridge.cpp
    src/engine/EmbeddedMetadata.h
    src/engine/EmbeddedMetadata.cpp
    src/engine/WaylandGpu.h
    src/engine/WaylandGpu.cpp
    src/palette/LauncherDiscovery.h
    src/palette/LauncherDiscovery.cpp
)

set_target_properties(ravel-actions-tests PROPERTIES
    AUTOMOC ON
)

target_include_directories(ravel-actions-tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/actions"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/boosts"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/config"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/credentials"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/engine"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/palette"
)

target_compile_options(ravel-actions-tests PRIVATE
    -Wall
    -Wextra
)

target_link_libraries(ravel-actions-tests PRIVATE
    Qt6::Core
    Qt6::Gui
    Qt6::Qml
    Qt6::Quick
    Ravel::Ladybird
    ${RAVEL_WAYLAND_LINK_LIBS}
)

if(Qt6WaylandClient_FOUND)
    target_compile_definitions(ravel-actions-tests PRIVATE RAVEL_HAS_QT_WAYLAND=1)
endif()

if(RAVEL_HAS_WAYLAND_CLIENT)
    target_compile_definitions(ravel-actions-tests PRIVATE RAVEL_HAS_WAYLAND_CLIENT=1)
endif()

if(RAVEL_HAS_EXT_BACKGROUND_EFFECT)
    target_compile_definitions(ravel-actions-tests PRIVATE RAVEL_HAS_EXT_BACKGROUND_EFFECT=1)
endif()

# RAV-58: testEverySpawnPathUsesHostEnvironment scans shell/src and shell/qml.
target_compile_definitions(ravel-actions-tests PRIVATE
    "RAVEL_SHELL_SOURCE_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}\""
)
# RAV-58: HostEnvironment::openUrl's portal step is tested against a stub portal on a private bus.
if(Qt6DBus_FOUND)
    target_link_libraries(ravel-actions-tests PRIVATE Qt6::DBus)
    target_compile_definitions(ravel-actions-tests PRIVATE RAVEL_HAS_QT_DBUS=1)
    find_program(RAVEL_TEST_DBUS_DAEMON dbus-daemon)
    if(RAVEL_TEST_DBUS_DAEMON)
        target_compile_definitions(ravel-actions-tests PRIVATE "RAVEL_TEST_DBUS_DAEMON=\"${RAVEL_TEST_DBUS_DAEMON}\"")
    endif()
endif()

add_test(NAME ravel-actions-tests COMMAND ravel-actions-tests)

add_executable(ravel-credentials-tests
    tests/test_credentials.cpp
    src/config/ConfigTomlEditor.h
    src/config/ConfigTomlEditor.cpp
    ${RAVEL_CONFIG_SOURCES}
    src/config/SafeFileRead.h
    src/config/SafeFileRead.cpp
    src/config/TomlLite.h
    src/config/TomlReader.h
    src/config/TomlReader.cpp
    src/credentials/CredentialBackends.h
    src/credentials/CredentialBackends.cpp
    src/credentials/CredentialManager.h
    src/credentials/CredentialManager.cpp
    src/credentials/CredentialMatcher.h
    src/credentials/CredentialMatcher.cpp
    src/credentials/CredentialTypes.h
    src/credentials/SecretServiceClient.h
    src/credentials/SecretServiceClient.cpp
    src/engine/GlassBridge.h
    src/engine/GlassBridge.cpp
    src/engine/EmbeddedMetadata.h
    src/engine/EmbeddedMetadata.cpp
    src/engine/WaylandGpu.h
    src/engine/WaylandGpu.cpp
)

set_target_properties(ravel-credentials-tests PROPERTIES
    AUTOMOC ON
)

target_include_directories(ravel-credentials-tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/config"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/credentials"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/engine"
)

target_compile_options(ravel-credentials-tests PRIVATE
    -Wall
    -Wextra
)

target_link_libraries(ravel-credentials-tests PRIVATE
    Qt6::Core
    Qt6::Gui
    Qt6::Qml
    Qt6::Quick
    Ravel::Ladybird
    ${RAVEL_WAYLAND_LINK_LIBS}
)

if(Qt6DBus_FOUND)
    target_link_libraries(ravel-credentials-tests PRIVATE Qt6::DBus)
    target_compile_definitions(ravel-credentials-tests PRIVATE RAVEL_HAS_QT_DBUS=1)
endif()

if(Qt6WaylandClient_FOUND)
    target_compile_definitions(ravel-credentials-tests PRIVATE RAVEL_HAS_QT_WAYLAND=1)
endif()

if(RAVEL_HAS_WAYLAND_CLIENT)
    target_compile_definitions(ravel-credentials-tests PRIVATE RAVEL_HAS_WAYLAND_CLIENT=1)
endif()

if(RAVEL_HAS_EXT_BACKGROUND_EFFECT)
    target_compile_definitions(ravel-credentials-tests PRIVATE RAVEL_HAS_EXT_BACKGROUND_EFFECT=1)
endif()

add_test(NAME ravel-credentials-tests COMMAND ravel-credentials-tests)

add_executable(ravel-essentials-tests
    tests/test_essentials.cpp
    src/config/BrowserDiscovery.h
    src/config/BrowserDiscovery.cpp
    src/config/ConfigTomlEditor.h
    src/config/ConfigTomlEditor.cpp
    src/config/FallbackLauncher.h
    src/config/FallbackLauncher.cpp
    ${RAVEL_CONFIG_SOURCES}
    src/config/SafeFileRead.h
    src/config/SafeFileRead.cpp
    src/config/TomlLite.h
    src/config/TomlReader.h
    src/config/TomlReader.cpp
    src/credentials/CredentialBackends.h
    src/credentials/CredentialBackends.cpp
    src/credentials/CredentialManager.h
    src/credentials/CredentialManager.cpp
    src/credentials/CredentialMatcher.h
    src/credentials/CredentialMatcher.cpp
    src/credentials/CredentialTypes.h
    src/credentials/SecretServiceClient.h
    src/credentials/SecretServiceClient.cpp
    src/engine/BackingStoreRelease.h
    src/engine/ContentBlockerBridge.h
    src/engine/ContentBlockerBridge.cpp
    src/engine/DisplayMetadata.h
    src/engine/DmaBufTextureImporter.h
    src/engine/DmaBufTextureImporter.cpp
    src/engine/EmbeddedMetadata.h
    src/engine/EmbeddedMetadata.cpp
    src/engine/EventLoopManagerQt.h
    src/engine/EventLoopManagerQt.cpp
    src/engine/FaviconPalette.h
    src/engine/FaviconPalette.cpp
    src/engine/GlassBridge.h
    src/engine/GlassBridge.cpp
    src/engine/HoverOverlayRenderer.h
    src/engine/HoverOverlayRenderer.cpp
    src/engine/RavelWebApplication.h
    src/engine/RavelWebApplication.cpp
    src/engine/CrashDiagnostics.h
    src/engine/CrashDiagnostics.cpp
    src/engine/CrashLogStore.h
    src/engine/CrashLogStore.cpp
    src/automation/UploadPolicy.h
    src/automation/UploadPolicy.cpp
    ${RAVEL_WEBVIEWITEM_SOURCES}
    src/engine/FailedHostLookups.cpp
    src/model/DownloadGate.h
    src/model/DownloadGate.cpp
    src/model/DownloadGuard.h
    src/model/DownloadGuard.cpp
    src/vim/VimHintController.h
    src/vim/VimHintController.cpp
    src/engine/RoundedWebViewNode.h
    src/engine/RoundedWebViewNode.cpp
    src/engine/ViewportResizeCoalescer.h
    src/engine/WaylandGpu.h
    src/engine/WaylandGpu.cpp
    src/engine/WaylandPageSurface.h
    src/engine/WaylandPageSurface.cpp
    src/engine/WheelInput.h
    src/engine/WheelInput.cpp
    src/lifecycle/DiscardBlockers.h
    src/lifecycle/DiscardSnapshot.h
    src/lifecycle/DiscardSnapshot.cpp
    src/lifecycle/DiscardBridge.h
    src/lifecycle/DiscardBridge.cpp
    src/lifecycle/SleepPolicy.h
    src/lifecycle/SleepPolicy.cpp
    src/model/DownloadsManager.h
    src/model/DownloadsManager.cpp
    src/model/HistoryStore.h
    src/model/HistoryStore.cpp
    src/model/SessionStore.h
    src/model/SessionStore.cpp
    src/model/OpenFileLimit.h
    src/model/OpenFileLimit.cpp
    src/model/SitePrefsStore.h
    src/model/SitePrefsStore.cpp
    src/importer/ImportSafety.h
    src/importer/ImportSafety.cpp
    src/importer/ImportTypes.h
    src/model/TabManager.h
    ${RAVEL_TABMANAGER_SOURCES}
    src/palette/LauncherDiscovery.h
    src/palette/LauncherDiscovery.cpp
    src/reader/ReaderArticleModel.h
    src/reader/ReaderArticleModel.cpp
    src/reader/ReaderExtractor.h
    src/reader/ReaderExtractor.cpp
    src/reader/ReaderText.h
    src/reader/ReaderText.cpp
)

set_target_properties(ravel-essentials-tests PROPERTIES
    AUTOMOC ON
)

target_include_directories(ravel-essentials-tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/config"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/credentials"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/engine"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/model"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/palette"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/reader"
)

target_compile_options(ravel-essentials-tests PRIVATE
    -Wall
    -Wextra
)

target_link_libraries(ravel-essentials-tests PRIVATE
    Qt6::Core
    Qt6::Gui
    Qt6::Widgets
    Qt6::Qml
    Qt6::Quick
    Qt6::QuickControls2
    Qt6::Sql
    Qt6::Svg
    Ravel::Ladybird
    ravel-shaders
    ${RAVEL_WAYLAND_LINK_LIBS}
    ${RAVEL_EGL_LINK_LIBS}
)

if(Qt6DBus_FOUND)
    target_link_libraries(ravel-essentials-tests PRIVATE Qt6::DBus)
    target_compile_definitions(ravel-essentials-tests PRIVATE RAVEL_HAS_QT_DBUS=1)
endif()

if(Qt6WaylandClient_FOUND)
    target_compile_definitions(ravel-essentials-tests PRIVATE RAVEL_HAS_QT_WAYLAND=1)
endif()

if(RAVEL_HAS_WAYLAND_CLIENT)
    target_compile_definitions(ravel-essentials-tests PRIVATE RAVEL_HAS_WAYLAND_CLIENT=1)
endif()

if(RAVEL_HAS_WAYLAND_DMABUF)
    target_compile_definitions(ravel-essentials-tests PRIVATE RAVEL_HAS_WAYLAND_DMABUF=1)
endif()

if(RAVEL_HAS_EGL_DMABUF)
    target_compile_definitions(ravel-essentials-tests PRIVATE RAVEL_HAS_EGL_DMABUF=1)
endif()

if(RAVEL_HAS_EXT_BACKGROUND_EFFECT)
    target_compile_definitions(ravel-essentials-tests PRIVATE RAVEL_HAS_EXT_BACKGROUND_EFFECT=1)
endif()

add_test(NAME ravel-essentials-tests COMMAND ravel-essentials-tests)

# RAV-57 M6: the multiple-downloads gate (DownloadGate, fake clock) and its shell glue
# (DownloadGuard with a SitePrefsStore and fake views). Same sources and settings as
# ravel-essentials-tests, so the two never drift apart.
get_target_property(_ravel_download_gate_sources ravel-essentials-tests SOURCES)
list(REMOVE_ITEM _ravel_download_gate_sources tests/test_essentials.cpp)
add_executable(ravel-download-gate-tests tests/test_download_gate.cpp ${_ravel_download_gate_sources})
set_target_properties(ravel-download-gate-tests PROPERTIES AUTOMOC ON)
foreach(_ravel_prop INCLUDE_DIRECTORIES COMPILE_DEFINITIONS COMPILE_OPTIONS LINK_LIBRARIES)
    get_target_property(_ravel_value ravel-essentials-tests ${_ravel_prop})
    if(_ravel_value)
        set_property(TARGET ravel-download-gate-tests PROPERTY ${_ravel_prop} "${_ravel_value}")
    endif()
endforeach()
add_test(NAME ravel-download-gate-tests COMMAND ravel-download-gate-tests)

add_executable(ravel-auth-read-tests
    tests/test_auth_read.cpp
    src/automation/AuthReadPolicy.h
    src/automation/AuthReadPolicy.cpp
    src/automation/AutomationServer.h
    src/automation/AutomationServer.cpp
    src/config/ConfigTomlEditor.h
    src/config/ConfigTomlEditor.cpp
    ${RAVEL_CONFIG_SOURCES}
    src/config/SafeFileRead.h
    src/config/SafeFileRead.cpp
    src/config/TomlLite.h
    src/config/TomlReader.h
    src/config/TomlReader.cpp
    src/engine/GlassBridge.h
    src/engine/GlassBridge.cpp
    src/engine/EmbeddedMetadata.h
    src/engine/EmbeddedMetadata.cpp
    src/engine/WaylandGpu.h
    src/engine/WaylandGpu.cpp
)

set_target_properties(ravel-auth-read-tests PROPERTIES
    AUTOMOC ON
)

target_include_directories(ravel-auth-read-tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/automation"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/config"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/engine"
)

target_compile_options(ravel-auth-read-tests PRIVATE
    -Wall
    -Wextra
)

target_link_libraries(ravel-auth-read-tests PRIVATE
    Qt6::Core
    Qt6::Gui
    Qt6::Qml
    Qt6::Quick
    Ravel::Ladybird
    ${RAVEL_WAYLAND_LINK_LIBS}
)

if(Qt6WaylandClient_FOUND)
    target_compile_definitions(ravel-auth-read-tests PRIVATE RAVEL_HAS_QT_WAYLAND=1)
endif()

if(RAVEL_HAS_WAYLAND_CLIENT)
    target_compile_definitions(ravel-auth-read-tests PRIVATE RAVEL_HAS_WAYLAND_CLIENT=1)
endif()

if(RAVEL_HAS_EXT_BACKGROUND_EFFECT)
    target_compile_definitions(ravel-auth-read-tests PRIVATE RAVEL_HAS_EXT_BACKGROUND_EFFECT=1)
endif()

add_test(NAME ravel-auth-read-tests COMMAND ravel-auth-read-tests)

add_executable(ravel-upload-policy-tests
    tests/test_upload_policy.cpp
    src/automation/UploadPolicy.h
    src/automation/UploadPolicy.cpp
)

target_include_directories(ravel-upload-policy-tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/automation"
)

target_compile_options(ravel-upload-policy-tests PRIVATE
    -Wall
    -Wextra
)

target_link_libraries(ravel-upload-policy-tests PRIVATE
    Qt6::Core
)

add_test(NAME ravel-upload-policy-tests COMMAND ravel-upload-policy-tests)

add_executable(ravel-boosts-vim-tests
    tests/test_boosts_vim.cpp
    src/boosts/BoostsManager.h
    src/boosts/BoostsManager.cpp
    src/config/AppIconManager.h
    src/config/AppIconManager.cpp
    src/config/AppIconOverride.h
    src/config/AppIconOverride.cpp
    src/config/BrowserDiscovery.h
    src/config/BrowserDiscovery.cpp
    src/config/ConfigTomlEditor.h
    src/config/ConfigTomlEditor.cpp
    src/config/FallbackLauncher.h
    src/config/FallbackLauncher.cpp
    src/config/OnboardingManager.h
    src/config/OnboardingManager.cpp
    ${RAVEL_CONFIG_SOURCES}
    src/config/SafeFileRead.h
    src/config/SafeFileRead.cpp
    src/config/TomlLite.h
    src/config/TomlReader.h
    src/config/TomlReader.cpp
    src/credentials/CredentialBackends.h
    src/credentials/CredentialBackends.cpp
    src/credentials/CredentialManager.h
    src/credentials/CredentialManager.cpp
    src/credentials/CredentialMatcher.h
    src/credentials/CredentialMatcher.cpp
    src/credentials/CredentialTypes.h
    src/credentials/SecretServiceClient.h
    src/credentials/SecretServiceClient.cpp
    src/engine/BackingStoreRelease.h
    src/engine/ContentBlockerBridge.h
    src/engine/ContentBlockerBridge.cpp
    src/engine/DisplayMetadata.h
    src/engine/DmaBufTextureImporter.h
    src/engine/DmaBufTextureImporter.cpp
    src/engine/EmbeddedMetadata.h
    src/engine/EmbeddedMetadata.cpp
    src/engine/EventLoopManagerQt.h
    src/engine/EventLoopManagerQt.cpp
    src/engine/FaviconPalette.h
    src/engine/FaviconPalette.cpp
    src/engine/GlassBridge.h
    src/engine/GlassBridge.cpp
    src/engine/HoverOverlayRenderer.h
    src/engine/HoverOverlayRenderer.cpp
    src/engine/RavelWebApplication.h
    src/engine/RavelWebApplication.cpp
    src/engine/CrashDiagnostics.h
    src/engine/CrashDiagnostics.cpp
    src/engine/CrashLogStore.h
    src/engine/CrashLogStore.cpp
    src/automation/UploadPolicy.h
    src/automation/UploadPolicy.cpp
    ${RAVEL_WEBVIEWITEM_SOURCES}
    src/engine/FailedHostLookups.cpp
    src/model/DownloadGate.h
    src/model/DownloadGate.cpp
    src/model/DownloadGuard.h
    src/model/DownloadGuard.cpp
    src/engine/RoundedWebViewNode.h
    src/engine/RoundedWebViewNode.cpp
    src/engine/ViewportResizeCoalescer.h
    src/engine/WaylandGpu.h
    src/engine/WaylandGpu.cpp
    src/engine/WaylandPageSurface.h
    src/engine/WaylandPageSurface.cpp
    src/engine/WheelInput.h
    src/engine/WheelInput.cpp
    src/lifecycle/DiscardBlockers.h
    src/lifecycle/DiscardSnapshot.h
    src/lifecycle/DiscardSnapshot.cpp
    src/lifecycle/DiscardBridge.h
    src/lifecycle/DiscardBridge.cpp
    src/lifecycle/SleepPolicy.h
    src/lifecycle/SleepPolicy.cpp
    src/model/SessionStore.h
    src/model/SessionStore.cpp
    src/model/OpenFileLimit.h
    src/model/OpenFileLimit.cpp
    src/importer/ImportSafety.h
    src/importer/ImportSafety.cpp
    src/importer/ImportTypes.h
    src/model/TabManager.h
    ${RAVEL_TABMANAGER_SOURCES}
    src/palette/LauncherDiscovery.h
    src/palette/LauncherDiscovery.cpp
    src/reader/ReaderArticleModel.h
    src/reader/ReaderArticleModel.cpp
    src/reader/ReaderExtractor.h
    src/reader/ReaderExtractor.cpp
    src/reader/ReaderText.h
    src/reader/ReaderText.cpp
    src/vim/VimHintController.h
    src/vim/VimHintController.cpp
)

set_target_properties(ravel-boosts-vim-tests PROPERTIES
    AUTOMOC ON
)

target_include_directories(ravel-boosts-vim-tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/boosts"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/config"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/credentials"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/engine"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/lifecycle"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/model"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/palette"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/reader"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/vim"
)

target_compile_options(ravel-boosts-vim-tests PRIVATE
    -Wall
    -Wextra
)

target_link_libraries(ravel-boosts-vim-tests PRIVATE
    Qt6::Core
    Qt6::Gui
    Qt6::Widgets
    Qt6::Qml
    Qt6::Quick
    Qt6::QuickControls2
    Qt6::Sql
    Qt6::Svg
    Ravel::Ladybird
    ravel-shaders
    ${RAVEL_WAYLAND_LINK_LIBS}
    ${RAVEL_EGL_LINK_LIBS}
)

if(Qt6DBus_FOUND)
    target_link_libraries(ravel-boosts-vim-tests PRIVATE Qt6::DBus)
    target_compile_definitions(ravel-boosts-vim-tests PRIVATE RAVEL_HAS_QT_DBUS=1)
endif()

if(Qt6WaylandClient_FOUND)
    target_compile_definitions(ravel-boosts-vim-tests PRIVATE RAVEL_HAS_QT_WAYLAND=1)
endif()

if(RAVEL_HAS_WAYLAND_CLIENT)
    target_compile_definitions(ravel-boosts-vim-tests PRIVATE RAVEL_HAS_WAYLAND_CLIENT=1)
endif()

if(RAVEL_HAS_WAYLAND_DMABUF)
    target_compile_definitions(ravel-boosts-vim-tests PRIVATE RAVEL_HAS_WAYLAND_DMABUF=1)
endif()

if(RAVEL_HAS_EGL_DMABUF)
    target_compile_definitions(ravel-boosts-vim-tests PRIVATE RAVEL_HAS_EGL_DMABUF=1)
endif()

if(RAVEL_HAS_EXT_BACKGROUND_EFFECT)
    target_compile_definitions(ravel-boosts-vim-tests PRIVATE RAVEL_HAS_EXT_BACKGROUND_EFFECT=1)
endif()

add_test(NAME ravel-boosts-vim-tests COMMAND ravel-boosts-vim-tests)

add_executable(ravel-importer-tests
    tests/test_importer.cpp
    src/config/SafeFileRead.h
    src/config/SafeFileRead.cpp
    src/importer/BookmarkParsers.h
    src/importer/BookmarkParsers.cpp
    src/importer/BrowserProfileDiscovery.h
    src/importer/BrowserProfileDiscovery.cpp
    src/importer/ImportPlanner.h
    src/importer/ImportPlanner.cpp
    src/importer/ImportSafety.h
    src/importer/ImportSafety.cpp
    src/importer/ImportTypes.h
    src/importer/ProfileSnapshot.h
    src/importer/ProfileSnapshot.cpp
)

target_include_directories(ravel-importer-tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/config"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/importer"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/model"
)

target_compile_options(ravel-importer-tests PRIVATE
    -Wall
    -Wextra
)

target_link_libraries(ravel-importer-tests PRIVATE
    Qt6::Core
    Qt6::Sql
)

add_test(NAME ravel-importer-tests COMMAND ravel-importer-tests)

add_executable(ravel-reader-tests
    tests/test_reader_extractor.cpp
    src/engine/EmbeddedMetadata.h
    src/engine/EmbeddedMetadata.cpp
    src/reader/ReaderArticleModel.h
    src/reader/ReaderArticleModel.cpp
    src/reader/ReaderExtractor.h
    src/reader/ReaderExtractor.cpp
)

set_target_properties(ravel-reader-tests PROPERTIES
    AUTOMOC ON
)

target_include_directories(ravel-reader-tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/engine"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/reader"
)

target_compile_options(ravel-reader-tests PRIVATE
    -Wall
    -Wextra
)

target_link_libraries(ravel-reader-tests PRIVATE
    Qt6::Core
    Qt6::Gui
    Qt6::Qml
)

add_test(NAME ravel-reader-tests COMMAND ravel-reader-tests)

add_executable(ravel-app-icon-tests
    tests/test_app_icon.cpp
    src/config/AppIconOverride.h
    src/config/AppIconOverride.cpp
)

target_include_directories(ravel-app-icon-tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/config"
)

target_compile_options(ravel-app-icon-tests PRIVATE
    -Wall
    -Wextra
)

target_link_libraries(ravel-app-icon-tests PRIVATE
    Qt6::Core
    Qt6::Gui
)

add_test(NAME ravel-app-icon-tests COMMAND ravel-app-icon-tests)

add_executable(ravel-update-watcher-tests
    tests/test_update_watcher.cpp
    src/config/ConfigTomlEditor.h
    src/config/ConfigTomlEditor.cpp
    ${RAVEL_CONFIG_SOURCES}
    src/config/SafeFileRead.h
    src/config/SafeFileRead.cpp
    src/config/TomlLite.h
    src/config/TomlReader.h
    src/config/TomlReader.cpp
    src/config/UpdateWatcher.h
    src/config/UpdateWatcher.cpp
    src/engine/GlassBridge.h
    src/engine/GlassBridge.cpp
    src/engine/EmbeddedMetadata.h
    src/engine/EmbeddedMetadata.cpp
    src/engine/WaylandGpu.h
    src/engine/WaylandGpu.cpp
)

set_target_properties(ravel-update-watcher-tests PROPERTIES
    AUTOMOC ON
)

target_include_directories(ravel-update-watcher-tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/config"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/engine"
)

target_compile_options(ravel-update-watcher-tests PRIVATE
    -Wall
    -Wextra
)

target_link_libraries(ravel-update-watcher-tests PRIVATE
    Qt6::Core
    Qt6::Gui
    Qt6::Qml
    Qt6::Quick
    Ravel::Ladybird
    ${RAVEL_WAYLAND_LINK_LIBS}
)

if(Qt6WaylandClient_FOUND)
    target_compile_definitions(ravel-update-watcher-tests PRIVATE RAVEL_HAS_QT_WAYLAND=1)
endif()

if(RAVEL_HAS_WAYLAND_CLIENT)
    target_compile_definitions(ravel-update-watcher-tests PRIVATE RAVEL_HAS_WAYLAND_CLIENT=1)
endif()

if(RAVEL_HAS_EXT_BACKGROUND_EFFECT)
    target_compile_definitions(ravel-update-watcher-tests PRIVATE RAVEL_HAS_EXT_BACKGROUND_EFFECT=1)
endif()

add_test(NAME ravel-update-watcher-tests COMMAND ravel-update-watcher-tests)

add_executable(ravel-build-info-tests
    tests/test_build_info.cpp
    src/config/BuildInfo.h
    src/config/BuildInfo.cpp
)

set_target_properties(ravel-build-info-tests PROPERTIES
    AUTOMOC ON
)

target_include_directories(ravel-build-info-tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/config"
    "${_ravel_build_stamp_dir}"
)
add_dependencies(ravel-build-info-tests ravel-build-stamp)

target_compile_definitions(ravel-build-info-tests PRIVATE
    ${_ravel_build_info_defs}
)

target_compile_options(ravel-build-info-tests PRIVATE
    -Wall
    -Wextra
)

target_link_libraries(ravel-build-info-tests PRIVATE
    Qt6::Core
    Qt6::Gui
    Qt6::Qml
    Qt6::Quick
)

add_test(NAME ravel-build-info-tests COMMAND ravel-build-info-tests)

# RAV-56: known-bug repros (expected-fail). The binary exits 0 while every listed bug still
# reproduces and fails on an unexpected pass, so a fix moves its check into the real suite.
# `--fuzz N` runs the seeded TabManager structure fuzzer; ravel-tabmodel-fuzz runs 3000 sessions
# of 200 steps and fails on any model invariant break.
# Same sources and settings as ravel-tabmodel-tests, so the two never drift apart.
get_target_property(_ravel_known_bugs_sources ravel-tabmodel-tests SOURCES)
list(REMOVE_ITEM _ravel_known_bugs_sources tests/test_tab_model.cpp)
add_executable(ravel-known-bugs-tests tests/test_known_bugs.cpp ${_ravel_known_bugs_sources})
foreach(_ravel_prop INCLUDE_DIRECTORIES COMPILE_DEFINITIONS COMPILE_OPTIONS LINK_LIBRARIES)
    get_target_property(_ravel_value ravel-tabmodel-tests ${_ravel_prop})
    if(_ravel_value)
        set_property(TARGET ravel-known-bugs-tests PROPERTY ${_ravel_prop} "${_ravel_value}")
    endif()
endforeach()
add_test(NAME ravel-known-bugs-tests COMMAND ravel-known-bugs-tests)
add_test(NAME ravel-tabmodel-fuzz COMMAND ravel-known-bugs-tests --fuzz 3000 --steps 200)
set_tests_properties(ravel-tabmodel-fuzz PROPERTIES TIMEOUT 300)

add_executable(ravel-session-cookies-tests tests/test_session_cookies.cpp ${_ravel_known_bugs_sources})
set_target_properties(ravel-session-cookies-tests PROPERTIES AUTOMOC ON)
foreach(_ravel_prop INCLUDE_DIRECTORIES COMPILE_DEFINITIONS COMPILE_OPTIONS LINK_LIBRARIES)
    get_target_property(_ravel_value ravel-tabmodel-tests ${_ravel_prop})
    if(_ravel_value)
        set_property(TARGET ravel-session-cookies-tests PROPERTY ${_ravel_prop} "${_ravel_value}")
    endif()
endforeach()
add_dependencies(ravel-session-cookies-tests ravel-build-stamp)
add_test(NAME ravel-session-cookies-tests COMMAND ravel-session-cookies-tests)

# RAV-383: Ladybird's settings through engine/EngineSettings.h: what is saved, and that crash reports, update checks and
# list downloads stay off on a profile that allows them. Its own lookup server stands in for the network.
add_executable(ravel-engine-settings-tests tests/test_engine_settings.cpp ${_ravel_known_bugs_sources})
set_target_properties(ravel-engine-settings-tests PROPERTIES AUTOMOC ON)
foreach(_ravel_prop INCLUDE_DIRECTORIES COMPILE_DEFINITIONS COMPILE_OPTIONS LINK_LIBRARIES)
    get_target_property(_ravel_value ravel-tabmodel-tests ${_ravel_prop})
    if(_ravel_value)
        set_property(TARGET ravel-engine-settings-tests PROPERTY ${_ravel_prop} "${_ravel_value}")
    endif()
endforeach()
add_dependencies(ravel-engine-settings-tests ravel-build-stamp)
add_test(NAME ravel-engine-settings-tests COMMAND ravel-engine-settings-tests)

# RAV-130: the encrypted file and the keyring client, against a fake keyring on a private D-Bus.
add_executable(ravel-agent-session-tests
    tests/test_agent_session.cpp
    src/verify/FakeSecretService.h
    src/verify/FakeSecretService.cpp
    ${_ravel_known_bugs_sources})
set_target_properties(ravel-agent-session-tests PROPERTIES AUTOMOC ON)
foreach(_ravel_prop INCLUDE_DIRECTORIES COMPILE_DEFINITIONS COMPILE_OPTIONS LINK_LIBRARIES)
    get_target_property(_ravel_value ravel-tabmodel-tests ${_ravel_prop})
    if(_ravel_value)
        set_property(TARGET ravel-agent-session-tests PROPERTY ${_ravel_prop} "${_ravel_value}")
    endif()
endforeach()
add_dependencies(ravel-agent-session-tests ravel-build-stamp)
add_test(NAME ravel-agent-session-tests COMMAND ravel-agent-session-tests)

# RAV-194: everything Ravel saves, on an account with an empty home folder.
add_executable(ravel-fresh-account-tests tests/test_fresh_account.cpp ${_ravel_known_bugs_sources}
    src/boosts/BoostsManager.h
    src/boosts/BoostsManager.cpp
    src/config/OnboardingManager.h
    src/config/OnboardingManager.cpp
    src/config/PrivateFolders.h
    src/rules/RuleApprovals.h
    src/rules/RuleApprovals.cpp
    src/rules/RulesFile.h
    src/rules/RulesFile.cpp
)
set_target_properties(ravel-fresh-account-tests PROPERTIES AUTOMOC ON)
foreach(_ravel_prop INCLUDE_DIRECTORIES COMPILE_DEFINITIONS COMPILE_OPTIONS LINK_LIBRARIES)
    get_target_property(_ravel_value ravel-tabmodel-tests ${_ravel_prop})
    if(_ravel_value)
        set_property(TARGET ravel-fresh-account-tests PROPERTY ${_ravel_prop} "${_ravel_value}")
    endif()
endforeach()
add_test(NAME ravel-fresh-account-tests COMMAND ravel-fresh-account-tests)

# RAV-195: Ravel's own text on systems without Inter. The test brings its own fonts, so it doesn't
# depend on the machine's.
add_executable(ravel-ui-font-tests tests/test_ui_font.cpp src/config/UiFont.h src/config/UiFont.cpp)
ravel_add_ui_font(ravel-ui-font-tests)
qt_add_resources(ravel-ui-font-tests "ravel_test_fonts"
    PREFIX "/test-fonts"
    BASE tests/fonts
    FILES tests/fonts/TestText.ttf tests/fonts/TestSerif.ttf tests/fonts/TestTypewriter.ttf)
target_include_directories(ravel-ui-font-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_options(ravel-ui-font-tests PRIVATE -Wall -Wextra)
target_link_libraries(ravel-ui-font-tests PRIVATE Qt6::Core Qt6::Gui)
add_test(NAME ravel-ui-font-tests COMMAND ravel-ui-font-tests)

# RAV-56 bug 1: a second plain launch raises the running browser and exits 0 (fully sandboxed:
# throwaway HOME/XDG dirs, offscreen, no D-Bus/Wayland/X).
add_test(NAME ravel-second-launch-test
    COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/tests/second-launch-raises-running-browser.py $<TARGET_FILE:ravel-shell>)
set_tests_properties(ravel-second-launch-test PROPERTIES TIMEOUT 300)

# RAV-252: a second launch waits for a first one that is still starting or busy (sandboxed like the
# test above).
add_test(NAME ravel-second-launch-waits-test
    COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/tests/second-launch-waits-for-starting-browser.py $<TARGET_FILE:ravel-shell>)
set_tests_properties(ravel-second-launch-waits-test PROPERTIES TIMEOUT 300)

# RAV-224: XDG folder variables that aren't full paths are ignored (sandboxed like the test above).
add_test(NAME ravel-relative-xdg-folders-test
    COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/tests/relative-xdg-folders-are-ignored.sh $<TARGET_FILE:ravel-shell>)
set_tests_properties(ravel-relative-xdg-folders-test PROPERTIES TIMEOUT 300)

# RAV-69: wheel input calculation (upstream UI/Qt/WheelInput.cpp parity) & touchpad scroll momentum.
add_executable(ravel-wheel-input-tests
    tests/test_wheel_input.cpp
    src/engine/EventLoopManagerQt.h
    src/engine/EventLoopManagerQt.cpp
    src/engine/RavelWebApplication.h
    src/engine/RavelWebApplication.cpp
    src/engine/WaylandGpu.h
    src/engine/WaylandGpu.cpp
    src/engine/WheelInput.h
    src/engine/WheelInput.cpp
)

set_target_properties(ravel-wheel-input-tests PROPERTIES
    AUTOMOC ON
)

target_include_directories(ravel-wheel-input-tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/engine"
)

target_compile_options(ravel-wheel-input-tests PRIVATE
    -Wall
    -Wextra
)

target_link_libraries(ravel-wheel-input-tests PRIVATE
    Qt6::Core
    Qt6::Gui
    Qt6::Widgets
    Ravel::Ladybird
    ${RAVEL_WAYLAND_LINK_LIBS}
)

if(Qt6WaylandClient_FOUND)
    target_compile_definitions(ravel-wheel-input-tests PRIVATE RAVEL_HAS_QT_WAYLAND=1)
endif()

if(RAVEL_HAS_WAYLAND_CLIENT)
    target_compile_definitions(ravel-wheel-input-tests PRIVATE RAVEL_HAS_WAYLAND_CLIENT=1)
endif()

if(RAVEL_HAS_WAYLAND_DMABUF)
    target_compile_definitions(ravel-wheel-input-tests PRIVATE RAVEL_HAS_WAYLAND_DMABUF=1)
endif()

add_test(NAME ravel-wheel-input-tests COMMAND ravel-wheel-input-tests)

# RAV-69: MediaController probe early-out (skip whole-page '*' walk when light-DOM media exists).
add_executable(ravel-media-probe-tests
    tests/test_media_probe.cpp
    src/media/MediaProbeScript.h
)

target_include_directories(ravel-media-probe-tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/media"
)

target_compile_options(ravel-media-probe-tests PRIVATE
    -Wall
    -Wextra
)

target_link_libraries(ravel-media-probe-tests PRIVATE
    Qt6::Core
    Qt6::Qml
)

add_test(NAME ravel-media-probe-tests COMMAND ravel-media-probe-tests)

# RAV-84: SettingsIndex search flat indices, plain value labels, and no internal keys in details.
add_executable(ravel-settings-search-tests
    tests/test_settings_search.cpp
)

target_compile_definitions(ravel-settings-search-tests PRIVATE
    "RAVEL_SHELL_SOURCE_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}\""
)

target_compile_options(ravel-settings-search-tests PRIVATE
    -Wall
    -Wextra
)

target_link_libraries(ravel-settings-search-tests PRIVATE
    Qt6::Core
    Qt6::Qml
)

add_test(NAME ravel-settings-search-tests COMMAND ravel-settings-search-tests)

# RAV-144 / RAV-148: renderer crash diagnostics, local crash log store, URL redaction, and PID isolation.
add_executable(ravel-crash-diagnostics-tests
    tests/test_crash_diagnostics.cpp
    src/engine/CrashDiagnostics.h
    src/engine/CrashDiagnostics.cpp
    src/engine/CrashLogStore.h
    src/engine/CrashLogStore.cpp
)
set_target_properties(ravel-crash-diagnostics-tests PROPERTIES AUTOMOC ON)

target_include_directories(ravel-crash-diagnostics-tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

target_compile_options(ravel-crash-diagnostics-tests PRIVATE
    -Wall
    -Wextra
)

target_link_libraries(ravel-crash-diagnostics-tests PRIVATE
    Qt6::Core
    Qt6::Gui
    Qt6::Qml
)

add_test(NAME ravel-crash-diagnostics-tests COMMAND ravel-crash-diagnostics-tests)

# RAV-69: per-screen display metadata (refresh rate, display_id, scale, PiP/Peek, sleeping tab safety).
get_target_property(_ravel_display_metadata_sources ravel-presentation-tests SOURCES)
list(REMOVE_ITEM _ravel_display_metadata_sources tests/test_wayland_presentation.cpp)
add_executable(ravel-display-metadata-tests tests/test_display_metadata.cpp ${_ravel_display_metadata_sources})
set_target_properties(ravel-display-metadata-tests PROPERTIES AUTOMOC ON)
add_dependencies(ravel-display-metadata-tests ravel-build-stamp)
foreach(_ravel_prop INCLUDE_DIRECTORIES COMPILE_DEFINITIONS COMPILE_OPTIONS LINK_LIBRARIES)
    get_target_property(_ravel_value ravel-presentation-tests ${_ravel_prop})
    if(_ravel_value)
        set_property(TARGET ravel-display-metadata-tests PROPERTY ${_ravel_prop} "${_ravel_value}")
    endif()
endforeach()
add_test(NAME ravel-display-metadata-tests COMMAND ravel-display-metadata-tests)
set_tests_properties(ravel-display-metadata-tests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 120)

# RAV-182, RAV-201: the road and the run of the ribbon in the welcome's ending.
add_executable(ravel-welcome-ribbon-tests
    tests/test_welcome_ribbon.cpp
    src/ribbon/RibbonTrack.cpp
    src/ribbon/RibbonMotion.cpp
    src/ribbon/RibbonMesh.cpp
    src/ribbon/RibbonLook.cpp
)
target_include_directories(ravel-welcome-ribbon-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_options(ravel-welcome-ribbon-tests PRIVATE -Wall -Wextra)
target_compile_definitions(ravel-welcome-ribbon-tests PRIVATE
    "RAVEL_SHELL_SOURCE_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}\""
)
target_link_libraries(ravel-welcome-ribbon-tests PRIVATE Qt6::Core Qt6::Gui Qt6::Svg)
add_test(NAME ravel-welcome-ribbon-tests COMMAND ravel-welcome-ribbon-tests)
set_tests_properties(ravel-welcome-ribbon-tests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 120)

# RAV-69: test-only in-process scroll benchmark harness (not part of shipping ravel-shell, not a ctest
# unit test, and EXCLUDE_FROM_ALL so default RAVEL_BUILD_TESTS=ON / ravel-tests builds skip it; build
# on demand via `cmake --build build/shell --target ravel-scroll-bench`).
get_target_property(_ravel_scroll_bench_sources ravel-presentation-tests SOURCES)
list(REMOVE_ITEM _ravel_scroll_bench_sources tests/test_wayland_presentation.cpp)
add_executable(ravel-scroll-bench EXCLUDE_FROM_ALL tests/scroll_bench_main.cpp ${_ravel_scroll_bench_sources})
set_target_properties(ravel-scroll-bench PROPERTIES AUTOMOC ON)
add_dependencies(ravel-scroll-bench ravel-build-stamp)
foreach(_ravel_prop INCLUDE_DIRECTORIES COMPILE_DEFINITIONS COMPILE_OPTIONS LINK_LIBRARIES)
    get_target_property(_ravel_value ravel-presentation-tests ${_ravel_prop})
    if(_ravel_value)
        set_property(TARGET ravel-scroll-bench PROPERTY ${_ravel_prop} "${_ravel_value}")
    endif()
endforeach()
target_compile_definitions(ravel-scroll-bench PRIVATE RAVEL_SCROLL_BENCH=1)
endif()
