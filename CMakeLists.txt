cmake_minimum_required(VERSION 3.21)
project(SOFIT VERSION 9.0.0 LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
if(MSVC)
    add_compile_options(/utf-8)
endif()
find_package(Qt6 6.4 REQUIRED COMPONENTS Widgets Network)

add_library(sofit_core STATIC
    src/core/BodiceDraft.cpp
    src/core/NeckFinish.cpp
    src/core/FittingBlocks.cpp
    src/core/ContourModeling.cpp
    src/core/SizeCutHistory.cpp
    src/core/EntityPath.cpp
    src/core/Modeling.cpp
    src/core/ModelingHistory.cpp
    src/core/PatternPdf.cpp
    src/core/PatternPlot.cpp
    src/core/ProductInformation.cpp
    src/core/Production.cpp
    src/core/SeamLinks.cpp
    src/core/PieceMarkings.cpp
    src/core/PatternDxf.cpp
    src/core/DxfImport.cpp
    src/core/DraftTools.cpp
    src/core/GradeRuleExchange.cpp
    src/core/ParametricDraft.cpp
    src/core/PatternTemplates.cpp
    src/core/ProjectRecovery.cpp
    src/core/PatternDocument.cpp
    src/core/PatternDocument.h
    src/core/PieceGeometry.cpp
    src/core/PieceGeometry.h
)
target_link_libraries(sofit_core PUBLIC Qt6::Gui PRIVATE Qt6::Network)
target_include_directories(sofit_core PUBLIC src/core)

add_library(sofit_widgets STATIC
    src/ui/ParametricDialog.cpp
    src/ui/TemplateWizard.cpp
    src/ui/Workflow.cpp
    src/ui/Language.cpp
    src/ui/InterfacePalette.cpp
    src/ui/DialogLayout.cpp
    src/ui/MainWindow.cpp
    src/ui/DxfImportDialog.cpp
    src/ui/ProductionDialogs.cpp
    src/ui/MainWindow.h
    src/ui/PatternView.cpp
    src/ui/PatternView.h
)
target_link_libraries(sofit_widgets PUBLIC sofit_core Qt6::Widgets)
target_include_directories(sofit_widgets PUBLIC src/ui)

qt_add_executable(sofit src/app/main.cpp)
target_link_libraries(sofit PRIVATE sofit_widgets)
qt_add_resources(sofit "app_icon" PREFIX "/" BASE src/app/assets FILES src/app/assets/sofit.png)
# lrelease is a host tool and can come from a separate Qt Linguist installation.
find_package(Qt6 QUIET COMPONENTS LinguistTools)
if(TARGET Qt6::lrelease)
    set(SOFIT_LRELEASE Qt6::lrelease)
else()
    find_program(SOFIT_LRELEASE NAMES lrelease lrelease-qt6
        HINTS "${Qt6_DIR}/../../../bin" "${Qt6_DIR}/../../../libexec" /usr/lib/qt6/bin REQUIRED)
endif()
set(SOFIT_QM_FILES)
foreach(locale IN ITEMS en ru)
    set(ts "${CMAKE_CURRENT_SOURCE_DIR}/translations/sofit_${locale}.ts")
    set(qm "${CMAKE_CURRENT_BINARY_DIR}/i18n/sofit_${locale}.qm")
    add_custom_command(OUTPUT "${qm}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/i18n"
        COMMAND ${SOFIT_LRELEASE} -nounfinished "${ts}" -qm "${qm}"
        DEPENDS "${ts}" VERBATIM)
    list(APPEND SOFIT_QM_FILES "${qm}")
endforeach()
find_file(SOFIT_QTBASE_RU qtbase_ru.qm
    HINTS "${Qt6_DIR}/../../../translations" /usr/share/qt6/translations REQUIRED)
configure_file("${SOFIT_QTBASE_RU}" "${CMAKE_CURRENT_BINARY_DIR}/i18n/qtbase_ru.qm" COPYONLY)
list(APPEND SOFIT_QM_FILES "${CMAKE_CURRENT_BINARY_DIR}/i18n/qtbase_ru.qm")
qt_add_resources(sofit "sofit_catalogs" PREFIX "/i18n"
    BASE "${CMAKE_CURRENT_BINARY_DIR}/i18n" FILES ${SOFIT_QM_FILES})
if(WIN32)
    enable_language(RC)
    target_sources(sofit PRIVATE src/app/Sofit.rc)
    target_include_directories(sofit PRIVATE src/app/assets)
    target_compile_definitions(sofit PRIVATE
        SOFIT_VERSION_COMPONENTS=${PROJECT_VERSION_MAJOR},${PROJECT_VERSION_MINOR},${PROJECT_VERSION_PATCH},0)
endif()
target_compile_definitions(sofit PRIVATE SOFIT_VERSION="${PROJECT_VERSION}")
set_target_properties(sofit PROPERTIES WIN32_EXECUTABLE TRUE MACOSX_BUNDLE TRUE
    MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
    MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}")
install(TARGETS sofit BUNDLE DESTINATION . RUNTIME DESTINATION bin)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    install(FILES LICENSE-NOTICE.txt README.md DESTINATION share/doc/sofit)
    install(FILES docs/SOFIT-format.md docs/GRAFIS-26-audit.md docs/GRAFIS-26-file-exchange.md docs/SOFIT-7-GRAFIS-audit.md DESTINATION share/doc/sofit/docs)
    install(DIRECTORY examples DESTINATION share/doc/sofit)
    set(CPACK_GENERATOR TGZ)
    set(CPACK_PACKAGE_CHECKSUM SHA256)
    include(CPack)
endif()

include(CTest)
if(BUILD_TESTING)
    if(NOT WIN32)
        add_test(NAME sofit_version COMMAND sofit --version)
        set_tests_properties(sofit_version PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
            PASS_REGULAR_EXPRESSION "SOFIT ${PROJECT_VERSION}")
    endif()
    add_executable(sofit_project_tests tests/ProjectPersistenceTest.cpp)
    target_link_libraries(sofit_project_tests PRIVATE sofit_core)
    add_test(NAME sofit_project_persistence COMMAND sofit_project_tests "${CMAKE_CURRENT_SOURCE_DIR}/examples")
    set_tests_properties(sofit_project_persistence PROPERTIES TIMEOUT 30)

    add_executable(sofit_dxf_tests tests/DxfImportTest.cpp)
    target_link_libraries(sofit_dxf_tests PRIVATE sofit_core Qt6::Network)
    add_test(NAME sofit_dxf_import COMMAND sofit_dxf_tests "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")

    add_executable(sofit_core_tests tests/PieceGeometryTest.cpp)
    target_link_libraries(sofit_core_tests PRIVATE sofit_core)
    add_test(NAME sofit_core COMMAND sofit_core_tests)

    add_executable(sofit_production_tests tests/ProductionTest.cpp)
    target_link_libraries(sofit_production_tests PRIVATE sofit_core)
    add_test(NAME sofit_production COMMAND sofit_production_tests)
    set_tests_properties(sofit_production PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

    add_executable(sofit_parametric_tests tests/ParametricDraftTest.cpp)
    target_link_libraries(sofit_parametric_tests PRIVATE sofit_core)
    add_test(NAME sofit_parametric COMMAND sofit_parametric_tests)

    add_executable(sofit_professional_tests tests/ProfessionalModelingTest.cpp)
    target_link_libraries(sofit_professional_tests PRIVATE sofit_core)
    add_test(NAME sofit_professional_modeling COMMAND sofit_professional_tests)
    set_tests_properties(sofit_professional_modeling PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

    add_test(NAME sofit_production_automation COMMAND ${CMAKE_COMMAND}
        "-DSOFIT=$<TARGET_FILE:sofit>"
        "-DEXAMPLES=${CMAKE_CURRENT_SOURCE_DIR}/examples"
        "-DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/automation-test"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/ProductionAutomation.cmake")
    set_tests_properties(sofit_production_automation PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 30)

    add_executable(sofit_language_tests tests/LanguageTest.cpp)
    target_link_libraries(sofit_language_tests PRIVATE sofit_widgets)
    target_compile_definitions(sofit_language_tests PRIVATE SOFIT_VERSION="${PROJECT_VERSION}")
    qt_add_resources(sofit_language_tests "language_test_catalogs" PREFIX "/i18n"
        BASE "${CMAKE_CURRENT_BINARY_DIR}/i18n" FILES ${SOFIT_QM_FILES})
    foreach(scale IN ITEMS 1.0 1.25 1.5 2.0)
        add_test(NAME sofit_language_${scale} COMMAND sofit_language_tests
            "${CMAKE_CURRENT_SOURCE_DIR}/translations")
        set_tests_properties(sofit_language_${scale} PROPERTIES
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_SCALE_FACTOR=${scale}")
    endforeach()
    add_executable(sofit_ui_tests tests/PatternWorkflowTest.cpp)
    target_link_libraries(sofit_ui_tests PRIVATE sofit_widgets)
    add_test(NAME sofit_pattern_workflow COMMAND sofit_ui_tests "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
    set_tests_properties(sofit_pattern_workflow PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 20)
endif()
