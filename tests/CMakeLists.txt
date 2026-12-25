# ---- Helper function to add a unit test ----
function(add_unit_test TEST_NAME TEST_SOURCE)
    add_executable(${TEST_NAME} ${TEST_SOURCE})
    target_link_libraries(${TEST_NAME} PRIVATE
        ImageCompareLib
        Qt6::Test
    )
    add_test(NAME ${TEST_NAME} COMMAND ${TEST_NAME})
    set_tests_properties(${TEST_NAME} PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    )
    if(WIN32)
        set_property(TEST ${TEST_NAME} APPEND PROPERTY
            ENVIRONMENT "QT_FORCE_STDERR_LOGGING=1")
    endif()
endfunction()

# ---- Unit tests ----
add_unit_test(tst_FileUtils tst_FileUtils.cpp)
add_unit_test(tst_ComparisonLink tst_ComparisonLink.cpp)
add_unit_test(tst_ComparisonLinkHandler tst_ComparisonLinkHandler.cpp)
add_unit_test(tst_ImageUtils tst_ImageUtils.cpp)
add_unit_test(tst_SettingsManager tst_SettingsManager.cpp)
add_unit_test(tst_ImageMarkManager tst_ImageMarkManager.cpp)
add_unit_test(tst_CategoryExporter tst_CategoryExporter.cpp)
add_unit_test(tst_VlmAnnotationService tst_VlmAnnotationService.cpp)
add_unit_test(tst_FluentStyle tst_FluentStyle.cpp)
add_unit_test(tst_ImageContextMenu tst_ImageContextMenu.cpp)
add_unit_test(tst_ImageComparer tst_ImageComparer.cpp)
add_unit_test(tst_ImageContentMatcher tst_ImageContentMatcher.cpp)
add_unit_test(tst_ComparisonImageComposer tst_ComparisonImageComposer.cpp)
add_unit_test(tst_FolderModel tst_FolderModel.cpp)
add_unit_test(tst_CompareSession tst_CompareSession.cpp)
add_unit_test(tst_ImageListModel tst_ImageListModel.cpp)
add_unit_test(tst_ZoomableImageWidget tst_ZoomableImageWidget.cpp)
add_unit_test(tst_FlowLayout tst_FlowLayout.cpp)
add_unit_test(tst_BrowsePanel tst_BrowsePanel.cpp)
add_unit_test(tst_ImageLoader tst_ImageLoader.cpp)
add_unit_test(tst_FolderPanel tst_FolderPanel.cpp)
add_unit_test(tst_ComparePanel tst_ComparePanel.cpp)
add_unit_test(tst_MainWindow tst_MainWindow.cpp)
add_unit_test(tst_VideoPage tst_VideoPage.cpp)
add_unit_test(tst_ReleaseUpdater tst_ReleaseUpdater.cpp)
add_unit_test(tst_SettingsDialog tst_SettingsDialog.cpp)
add_unit_test(tst_VlmAnnotationDialog tst_VlmAnnotationDialog.cpp)
add_unit_test(tst_VlmProviderSettingsDialog tst_VlmProviderSettingsDialog.cpp)
add_unit_test(tst_SshTypes tst_SshTypes.cpp)
add_unit_test(tst_SshConfigParser tst_SshConfigParser.cpp)
add_unit_test(tst_SftpProtocol tst_SftpProtocol.cpp)
add_unit_test(tst_SshService tst_SshService.cpp)
add_unit_test(tst_SshServerDialog tst_SshServerDialog.cpp)

# ---- Benchmark (not registered with CTest, run manually) ----
add_executable(bench_ThumbnailPerf bench_ThumbnailPerf.cpp)
target_link_libraries(bench_ThumbnailPerf PRIVATE
    ImageCompareLib
    Qt6::Test
)
